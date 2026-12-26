/*
 * sched.c - Preemptive round-robin scheduling with Ring 3 tool processes.
 *
 * Every task owns a private 16 KiB kernel stack and one saved register frame.
 * Ring 0 tasks are kernel threads; Ring 3 tasks are .tat images copied into the
 * tool window at 0x80000. A Ring 3 task enters through iret with CS=0x23 and
 * returns through the TOOL_EXIT syscall.
 *
 * A tool may run synchronously inside the shell (user_run_tool) or as a
 * spawned process. Synchronous runs keep the shell's continuation frame below
 * the syscall stack on the same kernel stack: user_call saves that frame and
 * stores its address in tool_exit_esp, the syscall dispatcher publishes a stack
 * area below it through TSS.esp0, and user_leave restores it. The scheduler
 * therefore never switches stacks underneath a frame that is already saved,
 * and the tool-exit address travels with the task that owns it.
 *
 * Protected tasks are the shell, the kernel service, the tool host and the
 * display service; stopping them needs administrator or sudo authority.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define MAX_TASKS   12
#define KSTACK_SIZE 16384u
#define TOOL_STACK_SLACK 0x2000u

enum task_state {
    TASK_DEAD = 0,
    TASK_ALIVE = 1,
};

struct task {
    u32 esp;
    u32 kstack_top;
    u32 kstack_base;
    u32 image_base;
    u32 image_size;
    u32 user_stack;
    u32 exit_esp;
    u32 id;
    u32 ring;
    int alive;
    int runnable;
    char name[16];
    u32 ticks;
    const char *kind;
};

static struct task tasks[MAX_TASKS];
static int task_count;
static int current_index;
static int sched_ready;
static int panic_mode;
static volatile int shell_exit_request;
static u32 next_task_id;

/* Non-zero while the running Ring 3 program has a kernel continuation frame
 * waiting in user_leave(). The assembly writes it; syscall_dispatch reads it. */
u32 tool_exit_esp;

static u32 build_frame(u32 top, u32 entry, u32 ring, u32 user_stack)
{
    u32 *sp = (u32 *)top;
    u32 data_sel = (ring == 3) ? SEL_UDATA : SEL_KDATA;

    if (ring == 3) {
        *--sp = SEL_UDATA;   /* user SS */
        *--sp = user_stack;  /* user ESP popped by iret after EFLAGS */
    }
    *--sp = 0x202u;       /* EFLAGS: interrupts enabled when task starts */
    *--sp = ring == 3 ? SEL_UCODE : SEL_KCODE;
    *--sp = entry;        /* Initial EIP */
    *--sp = 0;            /* Error code */
    *--sp = 0;            /* Interrupt vector */

    /* Layout expected by the common ISR restore path. */
    *--sp = 0;            /* EAX */
    *--sp = 0;            /* ECX */
    *--sp = 0;            /* EDX */
    *--sp = 0;            /* EBX */
    *--sp = 0;            /* ESP (ignored by popal) */
    *--sp = 0;            /* EBP */
    *--sp = 0;            /* ESI */
    *--sp = 0;            /* EDI */
    *--sp = data_sel;     /* DS */
    *--sp = data_sel;     /* ES */
    *--sp = data_sel;     /* FS */
    *--sp = data_sel;     /* GS */

    return (u32)sp;
}

static void sleep_until_interrupt(void)
{
    __asm__ volatile("sti; hlt" ::: "memory");
}

void sched_worker0_entry(void)
{
    for (;;)
        sleep_until_interrupt();
}

void sched_worker1_entry(void)
{
    for (;;)
        sleep_until_interrupt();
}

void sched_service_entry(void)
{
    for (;;)
        sleep_until_interrupt();
}

void userspace_ring3_entry(void)
{
    /* Spawned tools enter the tool window directly; this hook keeps a named
     * entry for kernel code that wants to park in Ring 3. */
    for (;;)
        sleep_until_interrupt();
}

void sched_idle_entry(void)
{
    u32 last_second = 0xFFFFFFFFu;

    for (;;) {
        u32 now = timer_ticks();
        u32 second = now / 1000u;

        if (second != last_second) {
            last_second = second;
            driver_tick(now);
        }
        sleep_until_interrupt();
    }
}

void sched_init(void)
{
    task_count = 0;
    current_index = 0;
    sched_ready = 0;
    panic_mode = 0;
    shell_exit_request = 0;
    tool_exit_esp = 0;
    next_task_id = 1;
    kmemset(tasks, 0, sizeof(tasks));
}

static struct task *task_add_ring(const char *name, void (*entry)(void),
                                  const char *kind, int runnable,
                                  u32 image_base, u32 image_size, u32 ring);

static struct task *task_add_full(const char *name, void (*entry)(void),
                                  const char *kind, int runnable,
                                  u32 image_base, u32 image_size)
{
    return task_add_ring(name, entry, kind, runnable, image_base, image_size, 0);
}

static struct task *task_add_ring(const char *name, void (*entry)(void),
                                  const char *kind, int runnable,
                                  u32 image_base, u32 image_size, u32 ring)
{
    struct task *t;
    u32 kbase = 0;

    if (!name || !name[0] || task_count >= MAX_TASKS)
        return 0;
    if (runnable && !entry)
        return 0;
    if (runnable) {
        kbase = heap_alloc(KSTACK_SIZE, 16);
        if (!kbase)
            return 0;
    }

    t = &tasks[task_count];
    kmemset(t, 0, sizeof(*t));
    t->alive = TASK_ALIVE;
    t->runnable = runnable ? 1 : 0;
    t->kind = kind ? kind : "ring0 kernel";
    t->ring = ring;
    t->image_base = image_base;
    t->image_size = image_size;
    t->id = next_task_id++;
    if (next_task_id == 0)
        next_task_id = 1;
    kstrncpy(t->name, name, sizeof(t->name));

    if (runnable) {
        t->kstack_base = kbase;
        t->kstack_top = kbase + KSTACK_SIZE;
        if (ring == 3) {
            t->user_stack = image_base == TOOL_ADDR ? TAT_TOOL_STACK
                                                    : TAT_SHELL_STACK;
            *(u32 *)t->user_stack = TAT_USER_RETURN;
        } else {
            t->user_stack = 0;
        }
        t->esp = build_frame(t->kstack_top, (u32)entry, ring, t->user_stack);
    } else {
        t->esp = 0;
        t->kstack_top = 0;
    }
    task_count++;
    return t;
}

struct task *task_create(const char *name, void (*entry)(void))
{
    return task_add_full(name, entry, "ring0 kernel", 1, 0, 0);
}

struct task *task_register(const char *name, const char *kind)
{
    return task_add_full(name, 0, kind, 0, 0, 0);
}

void sched_start(void)
{
    if (task_count == 0)
        kernel_panic("scheduler has no tasks", 0);

    sched_ready = 1;
    current_index = 0;
    tasks[0].ticks++;
    tss_set_kernel_stack(tasks[0].kstack_top);
    sched_enter(tasks[0].esp);
}

/* Called from the ISR path with the live interrupt frame. A task suspended at
 * a privilege change carries its saved frame across a reschedule by removing
 * the frame set back to the TSS stack of the next task: the CPU has already
 * pushed SS/ESP for Ring 3, and the plain Ring 0 restore path in isr_common
 * needs that frame removed so the next interrupt builds a fresh one. */
u32 schedule_from_irq(struct regs *r)
{
    int start;
    int next;

    if (!r || !sched_ready || panic_mode || !sched_resched_pending())
        return (u32)r;
    /* A synchronous tool owns TOOL_ADDR and its kernel continuation stack until
     * user_leave runs, so the timer keeps the current task instead of moving
     * the live interrupt frame into another task. The pending request stays
     * queued and is served by the next interrupt after the tool returns. */
    if (tool_exit_esp)
        return (u32)r;
    if (task_count <= 0 || current_index < 0 || current_index >= task_count)
        return (u32)r;

    tasks[current_index].esp = (u32)r;
    start = current_index;
    next = current_index;

    do {
        next = (next + 1) % task_count;
    } while (next != start && (!tasks[next].alive || !tasks[next].runnable));

    if (!tasks[next].alive || !tasks[next].runnable)
        return (u32)r;

    current_index = next;
    tasks[next].ticks++;
    tss_set_kernel_stack(tasks[next].kstack_top);
    return tasks[next].esp;
}

struct task *current_task(void)
{
    if (!sched_ready)
        return 0;
    return &tasks[current_index];
}

u32 sched_task_count(void)
{
    return (u32)task_count;
}

const char *sched_current_name(void)
{
    if (!sched_ready || current_index < 0 || current_index >= task_count)
        return "boot";
    return tasks[current_index].name;
}

u32 sched_current_ring(void)
{
    if (!sched_ready || current_index < 0 || current_index >= task_count)
        return 0;
    return tasks[current_index].ring;
}

u32 sched_current_kernel_top(void)
{
    if (!sched_ready || current_index < 0 || current_index >= task_count)
        return 0;
    return tasks[current_index].kstack_top;
}

u32 sched_tick_count(void)
{
    return timer_ticks();
}

/* Publish the continuation frame of the running user call. Ring 3 entry only
 * needs the frame address; the syscall stack is carved below it by
 * user_call itself, and this keeps the value with the task for diagnostics. */
void sched_user_saved_esp(u32 saved_esp)
{
    if (sched_ready && current_index >= 0 && current_index < task_count)
        tasks[current_index].exit_esp = saved_esp;
}

void sched_set_tool_exit(u32 saved_esp)
{
    tool_exit_esp = saved_esp;
    sched_user_saved_esp(saved_esp);
}

u32 sched_tool_exit(void)
{
    return tool_exit_esp;
}

/* Called from user_leave before the kernel frame is restored. A nested tool call
 * (an alias running the real account tool) restores the frame of the tool that
 * called it, so the exit address is only cleared when the outermost call ends. */
void user_leave_hook(u32 saved_esp)
{
    if (saved_esp == tool_exit_esp) {
        tool_exit_esp = 0;
        sched_user_saved_esp(0);
        sched_restore_entry_tss();
    }
}

void sched_print_tasks(void)
{
    int i;

    console_printf("%-10s %-5s %-8s %s\n", "task", "ring", "quanta", "kind");
    for (i = 0; i < task_count; i++) {
        u32 ring;
        if (tasks[i].alive != TASK_ALIVE)
            continue;
        ring = tasks[i].ring;
        console_printf("%-10s %-5u %-8u ring%u %s%s\n", tasks[i].name, ring,
                       tasks[i].ticks, ring == 3 ? "user process" : "kernel",
                       i == current_index ? " *" : "");
    }
}

static void task_free_resources(int i)
{
    if (tasks[i].kstack_base) {
        heap_free((void *)tasks[i].kstack_base);
        tasks[i].kstack_base = 0;
    }
    if (tasks[i].image_base && tasks[i].image_base != TOOL_ADDR &&
        tasks[i].image_base != TAT_SHELL_ADDR) {
        heap_free((void *)tasks[i].image_base);
        tasks[i].image_base = 0;
    }
    tasks[i].image_size = 0;
    tasks[i].kstack_top = 0;
    tasks[i].esp = 0;
    tasks[i].exit_esp = 0;
    tasks[i].alive = TASK_DEAD;
    tasks[i].runnable = 0;
    tasks[i].ticks = 0;
    tasks[i].name[0] = '\0';
}

static void task_remove_index(int i)
{
    int j;

    if (i < 0 || i >= task_count)
        return;
    task_free_resources(i);
    for (j = i; j + 1 < task_count; j++)
        tasks[j] = tasks[j + 1];
    task_count--;
    kmemset(&tasks[task_count], 0, sizeof(tasks[0]));
    if (i < current_index)
        current_index--;
    else if (current_index >= task_count && task_count > 0)
        current_index = task_count - 1;
}

static int task_name_exists(const char *name)
{
    int i;

    for (i = 0; i < task_count; i++) {
        if (tasks[i].alive == TASK_ALIVE &&
            kstrcmp(tasks[i].name, name) == 0)
            return 1;
    }
    return 0;
}

static void task_basename(const char *path, char *out, u32 cap)
{
    const char *base = path ? path : "";
    const char *p;
    u32 n = 0;

    for (p = base; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == ':')
            base = p + 1;
    }
    while (base[n] && base[n] != '.' && n + 1u < cap) {
        char c = base[n];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-')
            out[n++] = c;
        else
            out[n++] = '_';
    }
    out[n] = '\0';
    if (!out[0])
        kstrncpy(out, "tool", cap);
}

static void unique_task_name(const char *path, char *out, u32 cap)
{
    char base[16];
    char trimmed[16];
    char suffix[12];
    u32 attempt;

    task_basename(path, base, sizeof(base));
    if (!task_name_exists(base)) {
        kstrncpy(out, base, cap);
        return;
    }
    for (attempt = 2; attempt < 10000u; attempt++) {
        u32 blen = kstrlen(base);
        u32 slen;
        u32 maxbase;

        ksnprintf(suffix, sizeof(suffix), "-%u", attempt);
        slen = kstrlen(suffix);
        maxbase = (cap > slen + 1u) ? (cap - 1u - slen) : 0u;
        if (blen > maxbase)
            blen = maxbase;
        kmemcpy(trimmed, base, blen);
        trimmed[blen] = '\0';
        ksnprintf(out, cap, "%s%s", trimmed, suffix);
        if (!task_name_exists(out))
            return;
    }
    kstrncpy(out, "tool", cap);
}

/* Commands without a path are looked up in the current folder first, then in
 * C:/norm/tools, with the .tat suffix optional. */
static u32 resolve_task_file(const char *input, char *out, u32 cap)
{
    char candidate[TAT_PATH_MAX];
    u32 size;

    if (!input || !input[0])
        return 0;
    size = vfs_file_size(input);
    if (size) {
        kstrncpy(out, input, cap);
        return size;
    }
    ksnprintf(candidate, sizeof(candidate), "%s.tat", input);
    size = vfs_file_size(candidate);
    if (size) {
        kstrncpy(out, candidate, cap);
        return size;
    }
    ksnprintf(candidate, sizeof(candidate), "%s/%s",
              boot_config_tools_dir(), input);
    size = vfs_file_size(candidate);
    if (size) {
        kstrncpy(out, candidate, cap);
        return size;
    }
    ksnprintf(candidate, sizeof(candidate), "%s/%s.tat",
              boot_config_tools_dir(), input);
    size = vfs_file_size(candidate);
    if (size) {
        kstrncpy(out, candidate, cap);
        return size;
    }
    return 0;
}

/* Flat tools open with the fixed API-table check in _start, so the first
 * bytes carry 0x00090000 as an immediate. */
static int tool_image_valid(const u8 *image, u32 size)
{
    u32 limit;
    u32 i;

    if (size < 8u || size >= 0xF000u)
        return 0;
    limit = size < 64u ? size : 64u;
    for (i = 0; i + 3u < limit; i++) {
        if (image[i] == 0x00u && image[i + 1] == 0x00u &&
            image[i + 2] == 0x09u && image[i + 3] == 0x00u)
            return 1;
    }
    return 0;
}

/* Load the resident Ring 3 shell image from C:/sys/shell.tat into its own
 * user-accessible window. The shell has a dedicated image/stack region so it
 * stays resident while nested tools use the separate tool window and stack. */
struct task *sched_create_shell_task(void)
{
    const char *path = boot_config_shell_path();
    u32 size;
    int read_result;

    if (!vfs_ready() || !path || !path[0])
        return 0;
    size = vfs_file_size(path);
    if (!size || size >= TAT_SHELL_WINDOW)
        return 0;
    kmemset((void *)TAT_SHELL_ADDR, 0, TAT_SHELL_WINDOW);
    read_result = vfs_read_file(path, (void *)TAT_SHELL_ADDR,
                                TAT_SHELL_WINDOW);
    if (read_result <= 0 || (u32)read_result != size ||
        !tool_image_valid((const u8 *)TAT_SHELL_ADDR, size)) {
        kmemset((void *)TAT_SHELL_ADDR, 0, TAT_SHELL_WINDOW);
        return 0;
    }
    return task_add_ring("shell", (void (*)(void))TAT_SHELL_ADDR,
                         "ring3 user process", 1, TAT_SHELL_ADDR, size, 3);
}

int sched_spawn_task(const char *path, char *name_out, u32 name_cap)
{
    char resolved[TAT_PATH_MAX];
    char name[16];
    u32 size;
    struct task *task;
    int read_result;

    if (!path || !path[0])
        return -1;
    size = resolve_task_file(path, resolved, sizeof(resolved));
    if (!size)
        return -1;
    if (size < 8u || size >= 0xF000u)
        return -2;
    if (task_count >= MAX_TASKS)
        return -3;

    unique_task_name(resolved, name, sizeof(name));
    /* The tool window is shared by every tool image, so only one Ring 3 tool
     * may be resident in it at a time. The shell lives at TAT_SHELL_ADDR and
     * its Ring 3 residency never blocks spawning a tool. */
    {
        int i;
        for (i = 0; i < task_count; i++) {
            if (tasks[i].alive == TASK_ALIVE && tasks[i].ring == 3 &&
                tasks[i].image_base == TOOL_ADDR)
                return -5;
        }
    }

    kmemset((void *)TOOL_ADDR, 0, TOOL_WINDOW);
    read_result = vfs_read_file(resolved, (void *)TOOL_ADDR, 0xF000u);
    if (read_result <= 0 || (u32)read_result != size ||
        !tool_image_valid((const u8 *)TOOL_ADDR, size)) {
        kmemset((void *)TOOL_ADDR, 0, TOOL_WINDOW);
        return -2;
    }

    *(u32 *)TAT_TOOL_STACK = TAT_USER_RETURN;
    task = task_add_ring(name, (void (*)(void))TOOL_ADDR, "ring3 user process",
                         1, TOOL_ADDR, size, 3);
    if (!task)
        return -4;
    task->exit_esp = 0;
    if (name_out && name_cap)
        kstrncpy(name_out, task->name, name_cap);
    return (int)task->id;
}

static void task_respawn_shell_current(void)
{
    int old = current_index;
    u32 old_kbase = tasks[old].kstack_base;
    u32 old_image = tasks[old].image_base;
    struct task *replacement;
    int replacement_index;
    int i;

    if (old_image && old_image != TOOL_ADDR &&
        old_image != TAT_SHELL_ADDR)
        heap_free((void *)old_image);
    tool_exit_esp = 0;
    tasks[old].alive = TASK_DEAD;
    tasks[old].runnable = 0;
    tasks[old].kstack_base = 0;
    tasks[old].image_base = 0;
    for (i = old; i + 1 < task_count; i++)
        tasks[i] = tasks[i + 1];
    task_count--;
    kmemset(&tasks[task_count], 0, sizeof(tasks[0]));
    current_index = task_count ? (old < task_count ? old : 0) : 0;

    replacement = sched_create_shell_task();
    if (!replacement)
        kernel_panic("cannot respawn shell task", 0);
    replacement_index = (int)(replacement - tasks);
    if (old_kbase)
        heap_free((void *)old_kbase);

    current_index = replacement_index;
    tasks[replacement_index].ticks++;
    tss_set_kernel_stack(tasks[replacement_index].kstack_top);
    sched_enter(tasks[replacement_index].esp);
}

/* Ring 0 has no saved continuation to jump to, so the current task is removed
 * and the CPU waits for any other runnable task. The caller arranges for the
 * shell to be respawned when this returns for the shell task. */
void sched_exit_current(u32 result)
{
    u32 flags;
    int i;

    (void)result;
    i = current_index;
    if (i >= 0 && i < task_count && tasks[i].alive == TASK_ALIVE &&
        kstrcmp(tasks[i].name, "shell") == 0)
        task_respawn_shell_current();
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    if (i >= 0 && i < task_count) {
        task_free_resources(i);
        task_count--;
        kmemset(&tasks[task_count], 0, sizeof(tasks[0]));
        if (current_index >= task_count)
            current_index = task_count ? 0 : 0;
    }
    tool_exit_esp = 0;
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
    for (;;) {
        if (task_count > 0 && current_index < task_count)
            tss_set_kernel_stack(tasks[current_index].kstack_top);
        sleep_until_interrupt();
    }
}

/* Restore TSS.esp0 after a user call so later interrupts use the top of the
 * current kernel stack again. */
void sched_restore_entry_tss(void)
{
    u32 top = sched_current_kernel_top();
    if (top)
        tss_set_kernel_stack(top);
}

static const char *cfg_leaf(const char *path)
{
    const char *leaf = path ? path : "";
    const char *p;
    for (p = leaf; *p; p++)
        if (*p == '/' || *p == '\\')
            leaf = p + 1;
    return leaf;
}

static int name_protected(const char *name)
{
    return kstrcmp(name, cfg_leaf(boot_config_kernel_path())) == 0 ||
           kstrcmp(name, "shell") == 0 ||
           kstrcmp(name, cfg_leaf(boot_config_display_path())) == 0 ||
           kstrcmp(name, "bye") == 0 || kstrcmp(name, "bye.tat") == 0 ||
           kstrcmp(name, "toolhost") == 0;
}

int sched_task_stop(const char *name)
{
    u32 flags;
    int i;
    int result = -1;

    if (!name || !name[0])
        return -1;
    if (name_protected(name)) {
        if (!users_is_admin() && !users_sudo_active())
            return -3;
        return -2;
    }

    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    for (i = 0; i < task_count; i++) {
        if (tasks[i].alive != TASK_ALIVE || kstrcmp(tasks[i].name, name) != 0)
            continue;
        if (i == current_index) {
            result = -2;
            break;
        }
        task_remove_index(i);
        result = 0;
        break;
    }
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
    return result;
}

int sched_task_stop_force(const char *name)
{
    u32 flags;
    int i;
    int found = -1;
    int stopping_shell;

    if (!name || !name[0])
        return -1;
    if (kstrcmp(name, cfg_leaf(boot_config_kernel_path())) == 0 &&
        !users_is_admin() && !users_sudo_active())
        return -3;
    if (kstrcmp(name, cfg_leaf(boot_config_kernel_path())) == 0)
        kernel_panic("kernel task force-terminated by bye -f", 0);
    if (name_protected(name) && !users_is_admin() && !users_sudo_active())
        return -3;

    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    for (i = 0; i < task_count; i++) {
        if (tasks[i].alive != TASK_ALIVE || kstrcmp(tasks[i].name, name) != 0)
            continue;
        found = i;
        break;
    }
    if (found < 0) {
        __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
        return -1;
    }

    if (kstrcmp(tasks[found].name, cfg_leaf(boot_config_display_path())) == 0)
        driver_unload();

    if (found == current_index) {
        if (kstrcmp(tasks[found].name, "shell") == 0)
            task_respawn_shell_current();
        __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
        return -1;
    }

    stopping_shell = kstrcmp(tasks[found].name, "shell") == 0;
    task_remove_index(found);
    if (stopping_shell) {
        if (!sched_create_shell_task()) {
            __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
            kernel_panic("cannot respawn shell task", 0);
        }
    }
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory");
    return 0;
}

int sched_current_alive(void)
{
    if (!sched_ready || current_index < 0 || current_index >= task_count)
        return 1;
    return tasks[current_index].alive == TASK_ALIVE;
}

void sched_set_shell_exit(int value)
{
    shell_exit_request = value ? 1 : 0;
}

int sched_shell_exit(void)
{
    return shell_exit_request;
}

void sched_set_panic(int on)
{
    panic_mode = on ? 1 : 0;
}

/* Secondary processors remain halted; the BSP owns the timer and run queue. */
void ap_entry(void)
{
    __asm__ volatile("cli" ::: "memory");
    smp_online_add();
    for (;;)
        __asm__ volatile("hlt" ::: "memory");
}
