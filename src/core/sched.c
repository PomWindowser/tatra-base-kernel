/*
 * sched.c - Preemptive round-robin scheduling for ring-0 kernel tasks.
 *
 * A task consists of a saved interrupt frame and a private kernel stack. The
 * timer interrupt selects the next runnable task and the assembly ISR returns
 * through that task's saved frame. All tasks currently execute in ring 0.
 *
 * Tasks can be reaped at runtime (bye); their slot is removed from the active
 * list and their stack and image buffer are returned to the heap. Forced shell
 * termination builds a fresh shell task before the old stack is released.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

#define MAX_TASKS   12
#define KSTACK_SIZE 16384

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
    u32 id;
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

static u32 build_frame(u32 top, u32 entry)
{
    u32 *sp = (u32 *)top;

    *--sp = 0x202u;       /* EFLAGS: interrupts enabled when task starts */
    *--sp = 0x08u;        /* Kernel code selector */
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
    *--sp = 0x10u;        /* DS */
    *--sp = 0x10u;        /* ES */
    *--sp = 0x10u;        /* FS */
    *--sp = 0x10u;        /* GS */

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

/*
 * The current kernel registers two named service slots (krnl.tat and
 * tbdg.to). Until those components expose task-specific callbacks, these
 * slots sleep and yield normally instead of spinning or drawing debug text.
 */
void sched_service_entry(void)
{
    for (;;)
        sleep_until_interrupt();
}

static void sched_hello_entry(void)
{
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
    next_task_id = 1;
    kmemset(tasks, 0, sizeof(tasks));
}

static struct task *task_add_full(const char *name, void (*entry)(void),
                                  const char *kind, int runnable,
                                  u32 image_base, u32 image_size)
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
    t->image_base = image_base;
    t->image_size = image_size;
    t->id = next_task_id++;
    if (next_task_id == 0)
        next_task_id = 1;
    kstrncpy(t->name, name, sizeof(t->name));

    if (runnable) {
        t->kstack_base = kbase;
        t->kstack_top = kbase + KSTACK_SIZE;
        t->esp = build_frame(t->kstack_top, (u32)entry);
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

u32 schedule_from_irq(struct regs *r)
{
    int start;
    int next;

    if (!r || !sched_ready || panic_mode || !sched_resched_pending())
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
    return 0;
}

u32 sched_tick_count(void)
{
    return timer_ticks();
}

void sched_print_tasks(void)
{
    int i;

    console_printf("%-10s %-5s %-8s %s\n", "task", "ring", "quanta", "kind");
    for (i = 0; i < task_count; i++) {
        if (tasks[i].alive != TASK_ALIVE)
            continue;
        console_printf("%-10s %-5u %-8u %s%s\n", tasks[i].name, 0u,
                       tasks[i].ticks, tasks[i].kind,
                       i == current_index ? " *" : "");
    }
}

static void task_free_resources(int i)
{
    if (tasks[i].kstack_base) {
        heap_free((void *)tasks[i].kstack_base);
        tasks[i].kstack_base = 0;
    }
    if (tasks[i].image_base) {
        heap_free((void *)tasks[i].image_base);
        tasks[i].image_base = 0;
    }
    tasks[i].image_size = 0;
    tasks[i].kstack_top = 0;
    tasks[i].esp = 0;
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
        kstrncpy(out, "hello", cap);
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
    kstrncpy(out, "hello", cap);
}

static u32 resolve_task_file(const char *input, char *out, u32 cap)
{
    char candidate[TAT_PATH_MAX];
    u32 size;
    int rooted;

    if (!input || !input[0])
        return 0;
    rooted = (input[0] == 'C' || input[0] == 'c') && input[1] == ':';
    if (rooted || input[0] == '/') {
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
        return 0;
    }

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
    ksnprintf(candidate, sizeof(candidate), "C:/%s", input);
    size = vfs_file_size(candidate);
    if (size) {
        kstrncpy(out, candidate, cap);
        return size;
    }
    ksnprintf(candidate, sizeof(candidate), "C:/%s.tat", input);
    size = vfs_file_size(candidate);
    if (size) {
        kstrncpy(out, candidate, cap);
        return size;
    }
    return 0;
}

static int tat1_image_valid(const u8 *image, u32 size)
{
    u32 limit;
    u32 i;

    if (size < 8u || size >= 0xF000u)
        return 0;
    if (image[0] == 'T' && image[1] == 'A' &&
        image[2] == 'T' && image[3] == '1')
        return 1;
    /* Existing flat tools carry the fixed API-table check in their entry. */
    limit = size < 64u ? size : 64u;
    for (i = 0; i + 3u < limit; i++) {
        if (image[i] == 0x00u && image[i + 1] == 0x00u &&
            image[i + 2] == 0x09u && image[i + 3] == 0x00u)
            return 1;
    }
    return 0;
}

int sched_spawn_task(const char *path, char *name_out, u32 name_cap)
{
    char resolved[TAT_PATH_MAX];
    char name[16];
    u32 size;
    u32 image;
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

    image = heap_alloc(size, 16);
    if (!image)
        return -4;
    read_result = vfs_read_file(resolved, (void *)image, size);
    if (read_result <= 0 || (u32)read_result != size ||
        !tat1_image_valid((const u8 *)image, size)) {
        heap_free((void *)image);
        return -2;
    }

    unique_task_name(resolved, name, sizeof(name));
    task = task_add_full(name, sched_hello_entry, "ring0 hello", 1,
                         image, size);
    if (!task) {
        heap_free((void *)image);
        return -4;
    }
    if (name_out && name_cap) {
        kstrncpy(name_out, task->name, name_cap);
    }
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

    if (old_image)
        heap_free((void *)old_image);
    tasks[old].alive = TASK_DEAD;
    tasks[old].runnable = 0;
    tasks[old].kstack_base = 0;
    tasks[old].image_base = 0;
    for (i = old; i + 1 < task_count; i++)
        tasks[i] = tasks[i + 1];
    task_count--;
    kmemset(&tasks[task_count], 0, sizeof(tasks[0]));
    current_index = task_count ? (old < task_count ? old : 0) : 0;

    replacement = task_create("shell", shell_main);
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

/* The shell, kernel and display service tasks stay protected unless forced. */
int sched_task_stop(const char *name)
{
    u32 flags;
    int i;
    int result = -1;

    if (!name || !name[0])
        return -1;
    if (kstrcmp(name, "krnl.tat") == 0 || kstrcmp(name, "shell") == 0 ||
        kstrcmp(name, "tbdg.to") == 0)
        return -2;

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
    if (kstrcmp(name, "krnl.tat") == 0) {
        kernel_panic("krnl.tat force-terminated by bye -f", 0);
        return -1;
    }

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

    if (kstrcmp(tasks[found].name, "tbdg.to") == 0)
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
        if (!task_create("shell", shell_main)) {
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
