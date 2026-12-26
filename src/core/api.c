/* api.c - Builds the Ring 3 syscall table and dispatches `int 0x80`.
 *
 * The table at TAT_API_ADDR is readable by user programs, but every entry is
 * a ten-byte user-mode thunk (`mov eax, number; int 0x80; ret`) in the thunk
 * page at TAT_THUNK_ADDR. The CPL 3 interrupt gate at vector 0x80 switches to
 * the kernel stack through the TSS, where syscall_dispatch validates every
 * pointer, copies strings across the boundary and returns the result in EAX.
 *
 * The contract itself is a compiled binary module at C:/sys/api/tat_api.tat.
 * api_init() reads and validates that artifact before publishing anything;
 * a missing or damaged module leaves the API table zeroed and no tool can run.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"
#include "tat_api.h"
#include "api_module.h"

#define USER_ARGV_AREA  0x00099000u
#define USER_ARGV_SIZE  0x00006000u
#define TOOL_IMAGE_MAX  0x0000F000u
#define USER_STR_AREA   0x0009F000u
#define USER_STR_SLOT   256u
#define USER_STR_SLOTS  8u
#define USER_HEAP_BASE  TAT_USER_BASE
#define USER_HEAP_LIMIT TAT_USER_HEAP_LIMIT

struct uheap_block {
    u32 size;
    u32 free;
};

#define TAT_API_MODULE_MAX  512u

static u8 api_module_image[TAT_API_MODULE_MAX];

static u32 heap_initialized;
static u32 str_slot;
static int api_ready_flag;

static int api_module_load_validate(void)
{
    const struct tat_api_module *mod;
    const struct tat_api_module_header *h;
    const char *path = boot_config_tat_api_path();
    u32 size;
    u32 i;
    int got;

    if (!path || !path[0])
        return -1;
    size = vfs_file_size(path);
    if (size < sizeof(struct tat_api_module) || size > sizeof(api_module_image))
        return -1;
    kmemset(api_module_image, 0, sizeof(api_module_image));
    got = vfs_read_file(path, api_module_image, size);
    if (got != (int)size)
        return -1;
    mod = (const struct tat_api_module *)api_module_image;
    h = &mod->header;
    if (h->magic != TAT_API_MODULE_MAGIC ||
        h->version != API_MODULE_VERSION ||
        h->abi != TAT_API_ABI ||
        h->table_size != (unsigned int)sizeof(struct tat_api) ||
        h->word_count != (unsigned int)(sizeof(struct tat_api) / 4u) ||
        h->last_syscall != TAT_SYS_REQUEST_RECOVERY ||
        h->header_size != (unsigned int)sizeof(*h) ||
        h->reserved != 0u)
        return -1;
    if (mod->thunk[0] != 0xB8 || mod->thunk[5] != 0xCD ||
        mod->thunk[6] != 0x80 || mod->thunk[7] != 0xC3)
        return -1;
    for (i = 0; i < TAT_API_MODULE_THUNKS; i++) {
        if (mod->syscalls[i] == 0 || mod->syscalls[i] > h->last_syscall)
            return -1;
    }
    return 0;
}

int api_is_ready(void)
{
    return api_ready_flag;
}

static int sys_run_tool(struct regs *r);
static u32 tool_instance_save(void);
static void tool_instance_restore(u32 saved);

static void user_heap_reset(void)
{
    struct uheap_block *first = (struct uheap_block *)USER_HEAP_BASE;

    first->size = USER_HEAP_LIMIT - USER_HEAP_BASE - sizeof(struct uheap_block);
    first->free = 1;
    heap_initialized = 1;
}

static void user_heap_merge(void)
{
    struct uheap_block *b = (struct uheap_block *)USER_HEAP_BASE;
    u32 end = USER_HEAP_LIMIT;
    while ((u32)b + sizeof(*b) <= end) {
        u32 next_addr = (u32)b + sizeof(*b) + b->size;
        if (next_addr + sizeof(struct uheap_block) > end)
            break;
        struct uheap_block *next = (struct uheap_block *)next_addr;
        if (b->free && next->free) {
            b->size += sizeof(struct uheap_block) + next->size;
            continue;
        }
        b = next;
    }
}

static void *user_heap_alloc(u32 size)
{
    struct uheap_block *b;
    u32 need;
    u32 end = USER_HEAP_LIMIT;

    if (!heap_initialized)
        user_heap_reset();
    if (!size || size > 0x40000000u)
        return 0;
    need = (size + 7u) & ~7u;
    b = (struct uheap_block *)USER_HEAP_BASE;
    while ((u32)b + sizeof(*b) <= end) {
        u32 next_addr = (u32)b + sizeof(*b) + b->size;
        if (b->free && b->size >= need) {
            if (b->size >= need + sizeof(struct uheap_block) + 16u) {
                struct uheap_block *rest =
                    (struct uheap_block *)((u8 *)(b + 1) + need);
                rest->size = b->size - need - sizeof(struct uheap_block);
                rest->free = 1;
                b->size = need;
            }
            b->free = 0;
            return (void *)(b + 1);
        }
        if (next_addr + sizeof(struct uheap_block) > end)
            break;
        b = (struct uheap_block *)next_addr;
    }
    return 0;
}

static void user_heap_free(void *ptr)
{
    struct uheap_block *b;
    if (!ptr)
        return;
    if ((u32)ptr < USER_HEAP_BASE + sizeof(struct uheap_block) ||
        (u32)ptr >= USER_HEAP_LIMIT)
        return;
    b = ((struct uheap_block *)ptr) - 1;
    if ((u32)b < USER_HEAP_BASE ||
        (u32)b + sizeof(*b) + b->size > USER_HEAP_LIMIT)
        return;
    b->free = 1;
    user_heap_merge();
}

int user_ptr_ok(u32 addr, u32 len)
{
    if (addr < TAT_USER_BASE || addr >= TAT_USER_LIMIT)
        return 0;
    if (len > TAT_USER_LIMIT - addr)
        return 0;
    return 1;
}

int user_copy_string(char *dst, u32 src, u32 cap)
{
    u32 i = 0;
    if (!dst || !cap)
        return -1;
    dst[0] = '\0';
    if (!src) {
        return 0;
    }
    while (i + 1u < cap) {
        if (!user_ptr_ok(src + i, 1))
            return -1;
        dst[i] = *(const char *)(src + i);
        if (!dst[i])
            return 0;
        i++;
    }
    dst[cap - 1u] = '\0';
    return -1;
}

int user_copy_in(void *dst, u32 src, u32 len)
{
    if (!dst)
        return -1;
    if (!len)
        return 0;
    if (!user_ptr_ok(src, len))
        return -1;
    kmemcpy(dst, (const void *)src, len);
    return 0;
}

int user_copy_out(u32 dst, const void *src, u32 len)
{
    if (!len)
        return 0;
    if (!src || !user_ptr_ok(dst, len))
        return -1;
    kmemcpy((void *)dst, src, len);
    return 0;
}

static const char *user_return_string(const char *text)
{
    char *slot = (char *)(USER_STR_AREA + (str_slot % USER_STR_SLOTS) * USER_STR_SLOT);
    str_slot++;
    if (!text)
        text = "";
    kstrncpy(slot, text, USER_STR_SLOT);
    slot[USER_STR_SLOT - 1u] = '\0';
    return slot;
}

static u32 sys_arg(struct regs *r, u32 index)
{
    u32 addr;
    if (!r || !user_ptr_ok(r->useresp, 4))
        return 0;
    addr = r->useresp + 4u + index * 4u;
    if (!user_ptr_ok(addr, 4))
        return 0;
    return *(const u32 *)addr;
}

static int get_arg_string(struct regs *r, u32 index, char *out, u32 cap)
{
    return user_copy_string(out, sys_arg(r, index), cap);
}

static void field_string(struct regs *r, u32 index, char *out, u32 cap)
{
    if (get_arg_string(r, index, out, cap) != 0)
        out[0] = '\0';
}

static int sys_print(struct regs *r)
{
    char buf[TAT_PATH_MAX * 2];
    if (get_arg_string(r, 0, buf, sizeof(buf)) == 0)
        console_puts(buf);
    return 0;
}

static int sys_get_cwd(struct regs *r)
{
    char buf[TAT_PATH_MAX];
    u32 out = sys_arg(r, 0);
    u32 cap = sys_arg(r, 1);
    if (!cap || !user_ptr_ok(out, cap))
        return -1;
    vfs_getcwd(buf, sizeof(buf));
    buf[sizeof(buf) - 1u] = '\0';
    return user_copy_out(out, buf, (u32)kstrlen(buf) + 1u);
}

static int sys_list(struct regs *r)
{
    char path[TAT_PATH_MAX];
    u32 p = sys_arg(r, 0);
    u32 flags = sys_arg(r, 1);
    if (p == 0)
        path[0] = '\0';
    else if (user_copy_string(path, p, sizeof(path)) != 0)
        return -1;
    return vfs_list(path[0] ? path : 0, flags);
}

static int sys_spawn_task(struct regs *r)
{
    char path[TAT_PATH_MAX];
    char name[16];
    u32 out = sys_arg(r, 1);
    u32 cap = sys_arg(r, 2);
    int rc;
    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    name[0] = '\0';
    rc = sched_spawn_task(path, name, sizeof(name));
    if (rc > 0 && out && cap)
        user_copy_out(out, name, (u32)kstrlen(name) + 1u);
    return rc;
}

static int sys_read_file(struct regs *r)
{
    char path[TAT_PATH_MAX];
    u32 buf = sys_arg(r, 1);
    u32 cap = sys_arg(r, 2);
    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    if (cap && !user_ptr_ok(buf, cap))
        return -1;
    return vfs_read_file(path, (void *)buf, cap);
}

static int sys_write_file(struct regs *r)
{
    char path[TAT_PATH_MAX];
    u32 data = sys_arg(r, 1);
    u32 size = sys_arg(r, 2);
    u32 hidden = sys_arg(r, 3);
    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    if (size && !user_ptr_ok(data, size))
        return -1;
    return vfs_write_file(path, (const void *)data, size, hidden ? 1 : 0);
}

static int sys_read_at(struct regs *r)
{
    char path[TAT_PATH_MAX];
    u32 offset = sys_arg(r, 1);
    u32 buf = sys_arg(r, 2);
    u32 cap = sys_arg(r, 3);
    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    if (cap && !user_ptr_ok(buf, cap))
        return -1;
    return vfs_read_at(path, offset, (void *)buf, cap);
}

static int sys_screen_info(struct regs *r)
{
    unsigned int w = 0, h = 0, bpp = 0, pitch = 0;
    int rc;
    rc = api_get_screen_info(&w, &h, &bpp, &pitch);
    if (rc != 0)
        return rc;
    user_copy_out(sys_arg(r, 0), &w, sizeof(w));
    user_copy_out(sys_arg(r, 1), &h, sizeof(h));
    user_copy_out(sys_arg(r, 2), &bpp, sizeof(bpp));
    user_copy_out(sys_arg(r, 3), &pitch, sizeof(pitch));
    return 0;
}

static int sys_video_mode_info(struct regs *r)
{
    unsigned int w = 0, h = 0, bpp = 0;
    int rc = api_video_mode_info(sys_arg(r, 0), &w, &h, &bpp);
    if (rc != 0)
        return rc;
    user_copy_out(sys_arg(r, 1), &w, sizeof(w));
    user_copy_out(sys_arg(r, 2), &h, sizeof(h));
    user_copy_out(sys_arg(r, 3), &bpp, sizeof(bpp));
    return 0;
}

static int sys_users_add(struct regs *r)
{
    char name[USER_NAME_MAX];
    char pass[64];
    if (get_arg_string(r, 0, name, sizeof(name)) != 0 ||
        get_arg_string(r, 1, pass, sizeof(pass)) != 0)
        return -1;
    return users_add(name, pass, sys_arg(r, 2) ? 1 : 0);
}

static int sys_users_delete(struct regs *r)
{
    char name[USER_NAME_MAX];
    if (get_arg_string(r, 0, name, sizeof(name)) != 0)
        return -1;
    return users_delete(name);
}

static int sys_users_passwd(struct regs *r)
{
    char name[USER_NAME_MAX];
    char oldpw[64];
    char newpw[64];
    if (get_arg_string(r, 0, name, sizeof(name)) != 0 ||
        get_arg_string(r, 1, oldpw, sizeof(oldpw)) != 0 ||
        get_arg_string(r, 2, newpw, sizeof(newpw)) != 0)
        return -1;
    return users_passwd(name, oldpw, newpw);
}

static int sys_users_sudo(struct regs *r)
{
    char pass[64];
    if (get_arg_string(r, 0, pass, sizeof(pass)) != 0)
        return -1;
    return users_sudo(pass);
}

/* Accounts are kernel state; a user process asks the kernel to verify the
 * credentials and change the session, never to read the password database. */
static int sys_login(struct regs *r)
{
    char name[USER_NAME_MAX];
    char pass[64];
    if (get_arg_string(r, 0, name, sizeof(name)) != 0 ||
        get_arg_string(r, 1, pass, sizeof(pass)) != 0)
        return -1;
    if (!name[0])
        return -1;
    return users_login(name, pass);
}

static int sys_users_get(struct regs *r)
{
    char name[USER_NAME_MAX];
    int admin;
    u32 out = sys_arg(r, 1);
    u32 cap = sys_arg(r, 2);
    u32 admin_out = sys_arg(r, 3);
    int rc;

    if (!out || !cap || !user_ptr_ok(out, cap) ||
        !user_ptr_ok(admin_out, sizeof(admin)))
        return -1;
    rc = users_get((int)sys_arg(r, 0), name, sizeof(name), &admin);
    if (rc != 0)
        return rc;
    if (cap < kstrlen(name) + 1u)
        return -1;
    if (user_copy_out(out, name, (u32)kstrlen(name) + 1u) != 0 ||
        user_copy_out(admin_out, &admin, sizeof(admin)) != 0)
        return -1;
    return 0;
}

static int sys_console_cursor_x(struct regs *r)
{
    (void)r;
    return console_cursor_x();
}

static int sys_console_cursor_y(struct regs *r)
{
    (void)r;
    return console_cursor_y();
}

static int sys_console_cols(struct regs *r)
{
    (void)r;
    return console_cols();
}

static int sys_console_rows(struct regs *r)
{
    (void)r;
    return console_rows();
}

static int sys_console_gotoxy(struct regs *r)
{
    console_gotoxy((int)sys_arg(r, 0), (int)sys_arg(r, 1));
    return 0;
}

static int sys_set_console_color(struct regs *r)
{
    console_set_color(sys_arg(r, 0), sys_arg(r, 1));
    return 0;
}

static int sys_wait_key(struct regs *r)
{
    (void)r;
    return kbd_wait();
}

static int sys_recovery_mode(struct regs *r)
{
    (void)r;
    return vfs_recovery_mode();
}

static int sys_recovery_menu(struct regs *r)
{
    (void)r;
    return recovery_shell_menu();
}

static int sys_resolve_path(struct regs *r)
{
    char path[TAT_PATH_MAX];
    char out[TAT_PATH_MAX];
    u32 dst = sys_arg(r, 1);
    u32 cap = sys_arg(r, 2);
    u32 len;

    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    if (!dst || !cap || !user_ptr_ok(dst, cap))
        return -1;
    if (vfs_resolve_path(path, out, sizeof(out)) != 0)
        return -1;
    len = (u32)kstrlen(out) + 1u;
    if (len > cap)
        return -1;
    return user_copy_out(dst, out, len);
}

static int sys_ensure_dirs(struct regs *r)
{
    char path[TAT_PATH_MAX];
    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    return vfs_ensure_dirs(path);
}

static int sys_is_dir(struct regs *r)
{
    char path[TAT_PATH_MAX];
    struct vnode *node;
    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return 0;
    node = vfs_lookup(path);
    return vfs_node_is_dir(node) ? 1 : 0;
}

static int sys_copy_exact(struct regs *r)
{
    char src[TAT_PATH_MAX];
    char dst[TAT_PATH_MAX];
    if (get_arg_string(r, 0, src, sizeof(src)) != 0 ||
        get_arg_string(r, 1, dst, sizeof(dst)) != 0)
        return -1;
    return vfs_copy_exact(src, dst, sys_arg(r, 2) ? 1 : 0);
}

static int sys_dir_child_name(struct regs *r)
{
    char path[TAT_PATH_MAX];
    u32 index = sys_arg(r, 1);
    u32 include_hidden = sys_arg(r, 2);
    u32 out = sys_arg(r, 3);
    u32 cap = sys_arg(r, 4);
    struct vnode *dir;
    struct vnode *it;
    u32 count = 0;

    if (get_arg_string(r, 0, path, sizeof(path)) != 0)
        return -1;
    if (!out || !cap || !user_ptr_ok(out, cap))
        return -1;
    dir = vfs_lookup(path);
    if (!dir || !vfs_node_is_dir(dir))
        return -1;
    for (it = vfs_node_first_child(dir); it; it = vfs_node_next(it)) {
        const char *name;
        u32 len;
        if (!include_hidden && vfs_node_is_hidden(it))
            continue;
        if (count == index) {
            name = vfs_node_name(it);
            len = (u32)kstrlen(name) + 1u;
            if (len > cap)
                return -1;
            return user_copy_out(out, name, len) != 0 ? -1 : 1;
        }
        count++;
    }
    return 0;
}

static int sys_users_sudo_clear(struct regs *r)
{
    (void)r;
    users_sudo_clear();
    return 0;
}

static int sys_shell_exit_pending(struct regs *r)
{
    (void)r;
    return sched_shell_exit();
}

static int sys_shell_exit_clear(struct regs *r)
{
    (void)r;
    sched_set_shell_exit(0);
    return 0;
}

static unsigned char rtc_cmos_read(unsigned char reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static void rtc_cmos_write(unsigned char reg, unsigned char value)
{
    outb(0x70, reg);
    outb(0x71, value);
}

static int rtc_wait_uip(void)
{
    u32 guard = 1000000u;

    while ((rtc_cmos_read(0x0A) & 0x80u) != 0) {
        if (--guard == 0)
            return -1;
    }
    return 0;
}

static int rtc_bcd_valid(unsigned char value)
{
    return (value & 0x0Fu) <= 9u && ((value >> 4) & 0x0Fu) <= 9u;
}

static unsigned int rtc_bcd_to_bin(unsigned char value)
{
    return (unsigned int)((value >> 4) * 10u + (value & 0x0Fu));
}

static unsigned char rtc_bin_to_bcd(unsigned int value)
{
    return (unsigned char)(((value / 10u) << 4) | (value % 10u));
}

static int rtc_read(struct tat_rtc_time *out)
{
    unsigned char status_b;
    unsigned char sec, min, day, month, year, century;
    unsigned char raw_hour;
    unsigned int h, pm;
    unsigned int cent;

    if (!out || rtc_wait_uip() != 0)
        return -1;
    status_b = rtc_cmos_read(0x0B);

    sec = rtc_cmos_read(0x00);
    min = rtc_cmos_read(0x02);
    raw_hour = rtc_cmos_read(0x04);
    day = rtc_cmos_read(0x07);
    month = rtc_cmos_read(0x08);
    year = rtc_cmos_read(0x09);
    century = rtc_cmos_read(0x32);

    for (;;) {
        unsigned char check;
        if (rtc_wait_uip() != 0)
            return -1;
        check = rtc_cmos_read(0x00);
        if (check == sec)
            break;
        sec = check;
        min = rtc_cmos_read(0x02);
        raw_hour = rtc_cmos_read(0x04);
        day = rtc_cmos_read(0x07);
        month = rtc_cmos_read(0x08);
        year = rtc_cmos_read(0x09);
        century = rtc_cmos_read(0x32);
    }

    if ((status_b & 0x04u) == 0) {
        unsigned char hour_low = raw_hour & 0x7Fu;
        if (!rtc_bcd_valid(sec) || !rtc_bcd_valid(min) ||
            !rtc_bcd_valid(hour_low) || !rtc_bcd_valid(day) ||
            !rtc_bcd_valid(month) || !rtc_bcd_valid(year))
            return -1;
        out->second = rtc_bcd_to_bin(sec);
        out->minute = rtc_bcd_to_bin(min);
        out->day = rtc_bcd_to_bin(day);
        out->month = rtc_bcd_to_bin(month);
        h = rtc_bcd_to_bin(hour_low);
        if (century && rtc_bcd_valid(century))
            cent = rtc_bcd_to_bin(century);
        else
            cent = 0;
        out->year = rtc_bcd_to_bin(year);
    } else {
        out->second = sec;
        out->minute = min;
        out->day = day;
        out->month = month;
        h = raw_hour & 0x7Fu;
        cent = century;
        out->year = year;
    }

    if ((status_b & 0x02u) == 0) {
        pm = (raw_hour & 0x80u) != 0;
        if (h == 12u)
            h = 0u;
        if (pm)
            h += 12u;
    }
    if (h > 23u || out->minute > 59u || out->second > 59u)
        return -1;
    if (out->month < 1u || out->month > 12u || out->day < 1u || out->day > 31u)
        return -1;
    if (out->year > 99u)
        return -1;
    if (cent < 19u || cent > 99u)
        cent = 20u;
    out->hour = h;
    out->year += cent * 100u;
    return 0;
}

static int rtc_write(const struct tat_rtc_time *in)
{
    unsigned char status_b;
    unsigned char sec, min, hour, day, month, year, century;
    int bcd;

    if (!in || rtc_wait_uip() != 0)
        return -1;
    if (in->year < 1970u || in->year > 9999u || in->month < 1u ||
        in->month > 12u || in->day < 1u || in->day > 31u ||
        in->hour > 23u || in->minute > 59u || in->second > 59u)
        return -1;

    status_b = rtc_cmos_read(0x0B);
    bcd = (status_b & 0x04u) == 0;
    century = (unsigned char)(in->year / 100u);
    year = (unsigned char)(in->year % 100u);
    if (bcd) {
        sec = rtc_bin_to_bcd(in->second);
        min = rtc_bin_to_bcd(in->minute);
        hour = rtc_bin_to_bcd(in->hour);
        day = rtc_bin_to_bcd(in->day);
        month = rtc_bin_to_bcd(in->month);
        year = rtc_bin_to_bcd(year);
        century = rtc_bin_to_bcd(century);
    } else {
        sec = (unsigned char)in->second;
        min = (unsigned char)in->minute;
        hour = (unsigned char)in->hour;
        day = (unsigned char)in->day;
        month = (unsigned char)in->month;
    }

    rtc_cmos_write(0x0B, (unsigned char)(status_b | 0x80u | 0x02u));
    rtc_cmos_write(0x00, sec);
    rtc_cmos_write(0x02, min);
    rtc_cmos_write(0x04, hour);
    rtc_cmos_write(0x07, day);
    rtc_cmos_write(0x08, month);
    rtc_cmos_write(0x09, year);
    rtc_cmos_write(0x32, century);
    rtc_cmos_write(0x0B, (unsigned char)((status_b | 0x02u) & 0x7Fu));
    return 0;
}

static int sys_rtc_read(struct regs *r)
{
    struct tat_rtc_time out;

    if (rtc_read(&out) != 0)
        return -1;
    return user_copy_out(sys_arg(r, 0), &out, sizeof(out));
}

static int sys_rtc_write(struct regs *r)
{
    struct tat_rtc_time in;

    if (user_copy_in(&in, sys_arg(r, 0), sizeof(in)) != 0)
        return -1;
    return rtc_write(&in);
}

static int sys_drive_list(struct regs *r)
{
    struct tat_drive_info out[DRIVE_MAX];
    u32 dst = sys_arg(r, 0);
    u32 max = sys_arg(r, 1);
    u32 count = 0;
    int i;

    if (max > DRIVE_MAX)
        max = DRIVE_MAX;
    for (i = 0; i < drives_count() && count < max; i++) {
        struct drive_info *d = drives_get(i);
        if (!d || !d->present)
            continue;
        if ((d->flags & (TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED)) &&
            !drives_letter_accessible(d->letter))
            continue;
        kmemset(&out[count], 0, sizeof(out[count]));
        out[count].letter = d->letter;
        kstrncpy(out[count].kind, d->kind, sizeof(out[count].kind));
        kstrncpy(out[count].label, d->label, sizeof(out[count].label));
        out[count].sectors = d->sectors;
        out[count].flags = d->flags;
        out[count].partition_lba = d->part_lba;
        count++;
    }
    if (count && user_copy_out(dst, out, count * sizeof(out[0])) != 0)
        return -1;
    return (int)count;
}

static int sys_drive_modify(struct regs *r)
{
    char letter[8];
    char confirm[32];
    u32 op = sys_arg(r, 1);
    u32 letter_ch;
    struct drive_info *d;

    if (get_arg_string(r, 0, letter, sizeof(letter)) != 0)
        return -1;
    if (!letter[0])
        return -1;
    letter_ch = (u32)(u8)letter[0];
    if (letter_ch >= 'a' && letter_ch <= 'z')
        letter_ch = letter_ch - 'a' + 'A';
    d = drives_find_letter((char)letter_ch);
    if (!d)
        return -1;

    if (op == TAT_DRIVE_UNHIDE) {
        if (d->flags & TAT_DRIVE_CRITICAL) {
            /* System and recovery volumes need administrator approval. */
            if (!(users_is_admin() || users_sudo_active()))
                return -2;
        }
        drives_set_flag((char)letter_ch, TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED, 0);
        drives_set_recovery_visible(1);
        drives_save_policy();
        return 0;
    }
    if (op == TAT_DRIVE_HIDE) {
        if (drives_is_critical((char)letter_ch) &&
            !(users_is_admin() || users_sudo_active()))
            return -2;
        drives_set_flag((char)letter_ch, TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED, 1);
        if (letter_ch == 'R')
            drives_set_recovery_visible(0);
        drives_save_policy();
        return 0;
    }
    if (op == TAT_DRIVE_WIPE) {
        if (drives_is_critical((char)letter_ch) &&
            !(users_is_admin() || users_sudo_active()))
            return -2;
        if (get_arg_string(r, 2, confirm, sizeof(confirm)) != 0)
            return -1;
        if (!confirm[0])
            return -1;
        return drives_wipe((char)letter_ch);
    }
    return -1;
}

int syscall_dispatch(struct regs *r)
{
    u32 sys;
    int rc = 0;

    if (!r)
        return 0;
    sys = r->eax;
    switch (sys) {
    case TAT_SYS_PRINT: rc = sys_print(r); break;
    case TAT_SYS_PUTCHAR: console_putc((char)sys_arg(r, 0)); break;
    case TAT_SYS_CLEAR: console_clear(); break;
    case TAT_SYS_GET_CWD: rc = sys_get_cwd(r); break;
    case TAT_SYS_CHDIR: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); rc = vfs_chdir(p); } break;
    case TAT_SYS_MKDIR: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); rc = vfs_mkdir(p, sys_arg(r,1)?1:0); } break;
    case TAT_SYS_SET_HIDDEN: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); rc = vfs_set_hidden(p, sys_arg(r,1)?1:0); } break;
    case TAT_SYS_REMOVE: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); rc = vfs_remove(p, sys_arg(r,1)); } break;
    case TAT_SYS_LIST: rc = sys_list(r); break;
    case TAT_SYS_SET_LS_MODE: vfs_set_ls_mode(sys_arg(r,0)); break;
    case TAT_SYS_GET_LS_MODE: rc = (int)vfs_get_ls_mode(); break;
    case TAT_SYS_UNLOCK_HIDDEN: vfs_set_hidden_unlocked(sys_arg(r,0)?1:0); break;
    case TAT_SYS_HIDDEN_UNLOCKED: rc = (int)vfs_hidden_unlocked(); break;
    case TAT_SYS_EXISTS: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); rc = vfs_exists(p); } break;
    case TAT_SYS_TICKS: rc = (int)timer_ticks(); break;
    case TAT_SYS_HEAP_USED: rc = (int)heap_used(); break;
    case TAT_SYS_HEAP_TOTAL: rc = (int)heap_total(); break;
    case TAT_SYS_MMAP_COUNT: rc = (int)boot_mmap_count(); break;
    case TAT_SYS_MEMORY_KB: rc = (int)boot_memory_kb(); break;
    case TAT_SYS_CPU_MODE: rc = (int)user_return_string(cpu_mode()); break;
    case TAT_SYS_CPU_COUNT: rc = (int)smp_cpu_count(); break;
    case TAT_SYS_CORE_ID: rc = (int)smp_core_id(); break;
    case TAT_SYS_CURRENT_RING: rc = (int)sched_current_ring(); break;
    case TAT_SYS_CURRENT_TASK: rc = (int)user_return_string(sched_current_name()); break;
    case TAT_SYS_PRINT_TASKS: sched_print_tasks(); break;
    case TAT_SYS_SHUTDOWN: power_shutdown(); break;
    case TAT_SYS_REBOOT: power_reboot(); break;
    case TAT_SYS_REQUEST_RECOVERY:
        outb(0x70, 0x34);
        outb(0x71, 0x52);
        power_reboot();
        break;
    case TAT_SYS_PANIC: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); kernel_panic(p, sys_arg(r,1)?1:0); } break;
    case TAT_SYS_SHELL_EXIT: sched_set_shell_exit(1); break;
    case TAT_SYS_STOP_TASK: { char n[32]; field_string(r,0,n,sizeof(n)); rc = sched_task_stop(n); } break;
    case TAT_SYS_STOP_TASK_FORCE: { char n[32]; field_string(r,0,n,sizeof(n)); rc = sched_task_stop_force(n); } break;
    case TAT_SYS_SPAWN_TASK: rc = sys_spawn_task(r); break;
    case TAT_SYS_VERSION: rc = (int)user_return_string(KERNEL_VERSION); break;
    case TAT_SYS_GET_SCREEN_INFO: rc = sys_screen_info(r); break;
    case TAT_SYS_SET_PIXEL: api_set_pixel(sys_arg(r,0), sys_arg(r,1), sys_arg(r,2)); break;
    case TAT_SYS_FILL_RECT: api_fill_rect(sys_arg(r,0), sys_arg(r,1), sys_arg(r,2), sys_arg(r,3), sys_arg(r,4)); break;
    case TAT_SYS_DRAW_GLYPH: rc = api_draw_glyph(sys_arg(r,0), sys_arg(r,1), (char)sys_arg(r,2), sys_arg(r,3), sys_arg(r,4)); break;
    case TAT_SYS_SET_COLOR_MODE: rc = api_set_color_mode(sys_arg(r,0)); break;
    case TAT_SYS_SET_RESOLUTION: rc = api_set_resolution(sys_arg(r,0), sys_arg(r,1), sys_arg(r,2)); break;
    case TAT_SYS_READ_KEY: rc = (int)api_read_key(); break;
    case TAT_SYS_FRAMEBUFFER_ADDR: rc = (int)api_framebuffer_addr(); break;
    case TAT_SYS_VIDEO_MODE_COUNT: rc = api_video_mode_count(); break;
    case TAT_SYS_VIDEO_MODE_INFO: rc = sys_video_mode_info(r); break;
    case TAT_SYS_READ_FILE: rc = sys_read_file(r); break;
    case TAT_SYS_WRITE_FILE: rc = sys_write_file(r); break;
    case TAT_SYS_FILE_SIZE: { char p[TAT_PATH_MAX]; field_string(r,0,p,sizeof(p)); rc = (int)vfs_file_size(p); } break;
    case TAT_SYS_READ_AT: rc = sys_read_at(r); break;
    case TAT_SYS_ALLOC: rc = (int)user_heap_alloc(sys_arg(r,0)); break;
    case TAT_SYS_FREE: user_heap_free((void *)sys_arg(r,0)); break;
    case TAT_SYS_USERS_ADD: rc = sys_users_add(r); break;
    case TAT_SYS_USERS_DELETE: rc = sys_users_delete(r); break;
    case TAT_SYS_USERS_PASSWD: rc = sys_users_passwd(r); break;
    case TAT_SYS_USERS_SUDO: rc = sys_users_sudo(r); break;
    case TAT_SYS_USERS_LOGOUT: users_logout(); break;
    case TAT_SYS_IS_ADMIN: rc = users_is_admin(); break;
    case TAT_SYS_CURRENT_USER: rc = (int)user_return_string(users_current()); break;
    case TAT_SYS_LOGIN: rc = sys_login(r); break;
    case TAT_SYS_SUDO_ACTIVE: rc = users_sudo_active(); break;
    case TAT_SYS_DRIVE_LIST: rc = sys_drive_list(r); break;
    case TAT_SYS_DRIVE_MODIFY: rc = sys_drive_modify(r); break;
    case TAT_SYS_RUN_TOOL: rc = sys_run_tool(r); break;
    case TAT_SYS_CONSOLE_CURSOR_X: rc = sys_console_cursor_x(r); break;
    case TAT_SYS_CONSOLE_CURSOR_Y: rc = sys_console_cursor_y(r); break;
    case TAT_SYS_CONSOLE_COLS: rc = sys_console_cols(r); break;
    case TAT_SYS_CONSOLE_ROWS: rc = sys_console_rows(r); break;
    case TAT_SYS_CONSOLE_GOTOXY: rc = sys_console_gotoxy(r); break;
    case TAT_SYS_SET_CONSOLE_COLOR: rc = sys_set_console_color(r); break;
    case TAT_SYS_WAIT_KEY: rc = sys_wait_key(r); break;
    case TAT_SYS_RECOVERY_MODE: rc = sys_recovery_mode(r); break;
    case TAT_SYS_RECOVERY_MENU: rc = sys_recovery_menu(r); break;
    case TAT_SYS_RESOLVE_PATH: rc = sys_resolve_path(r); break;
    case TAT_SYS_ENSURE_DIRS: rc = sys_ensure_dirs(r); break;
    case TAT_SYS_IS_DIR: rc = sys_is_dir(r); break;
    case TAT_SYS_COPY_EXACT: rc = sys_copy_exact(r); break;
    case TAT_SYS_DIR_CHILD_NAME: rc = sys_dir_child_name(r); break;
    case TAT_SYS_USERS_SUDO_CLEAR: rc = sys_users_sudo_clear(r); break;
    case TAT_SYS_SHELL_EXIT_PENDING: rc = sys_shell_exit_pending(r); break;
    case TAT_SYS_SHELL_EXIT_CLEAR: rc = sys_shell_exit_clear(r); break;
    case TAT_SYS_RTC_READ: rc = sys_rtc_read(r); break;
    case TAT_SYS_RTC_WRITE: rc = sys_rtc_write(r); break;
    case TAT_SYS_USERS_GET: rc = sys_users_get(r); break;
    case TAT_SYS_TOOL_EXIT: {
        /* The returning thunk leaves the tool result in EBX. A synchronous
         * tool has a kernel continuation frame; a spawned Ring 3 task has
         * none and is removed from the run queue instead. */
        u32 saved = sched_tool_exit();
        if (saved)
            user_leave(saved, (int)r->ebx);
        sched_exit_current((u32)r->ebx);
        break;
    }
    default: rc = -1; break;
    }
    r->eax = (u32)rc;
    return 0;
}

void api_init(void)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;
    const struct tat_api_module *mod = (const struct tat_api_module *)api_module_image;
    u32 thunk = TAT_THUNK_ADDR;
    u32 slot = 0;

    api_ready_flag = 0;
    kmemset((void *)TAT_API_ADDR, 0, 0x1000u);
    kmemset((void *)TAT_THUNK_ADDR, 0x90, 0x800u);
    kmemset((void *)TAT_USER_RETURN, 0x90, 16u);
    if (api_module_load_validate() != 0) {
        kmemset((void *)TAT_API_ADDR, 0, 0x1000u);
        kmemset((void *)TAT_THUNK_ADDR, 0x90, 0x800u);
        kmemset((void *)TAT_USER_RETURN, 0x90, 16u);
        log_msg("ERROR", "tat_api.tat missing or invalid: .tat applications disabled");
        console_printf("TAT API: missing or invalid %s; .tat applications disabled\n",
                       boot_config_tat_api_path()[0] ? boot_config_tat_api_path()
                                                     : "tat_api.tat");
        return;
    }
    {
        u8 *ret = (u8 *)TAT_USER_RETURN;
        ret[0] = 0x89; ret[1] = 0xC3;             /* mov ebx, eax */
        ret[2] = 0xB8; ret[3] = 0xFA; ret[4] = 0; ret[5] = 0; ret[6] = 0;
        ret[7] = 0xCD; ret[8] = 0x80;             /* int 0x80 */
    }

    api->abi = TAT_API_ABI;
    api->size = sizeof(*api);

#define THUNK(field) do { \
        u32 syscall_number = mod->syscalls[slot++]; \
        u8 *code = (u8 *)thunk; \
        kmemcpy(code, mod->thunk, sizeof(mod->thunk)); \
        code[1] = (u8)(syscall_number & 0xFFu); \
        code[2] = (u8)((syscall_number >> 8) & 0xFFu); \
        code[3] = (u8)((syscall_number >> 16) & 0xFFu); \
        code[4] = (u8)((syscall_number >> 24) & 0xFFu); \
        api->field = (void *)thunk; \
        thunk += 10u; \
    } while (0)

    THUNK(print);
    THUNK(putchar);
    THUNK(clear);
    THUNK(get_cwd);
    THUNK(chdir);
    THUNK(mkdir);
    THUNK(set_hidden);
    THUNK(remove);
    THUNK(list);
    THUNK(set_ls_mode);
    THUNK(get_ls_mode);
    THUNK(unlock_hidden);
    THUNK(hidden_unlocked);
    THUNK(exists);
    THUNK(ticks);
    THUNK(heap_used);
    THUNK(heap_total);
    THUNK(mmap_count);
    THUNK(memory_kb);
    THUNK(cpu_mode);
    THUNK(cpu_count);
    THUNK(core_id);
    THUNK(current_ring);
    THUNK(current_task);
    THUNK(print_tasks);
    THUNK(shutdown);
    THUNK(reboot);
    THUNK(panic);
    THUNK(shell_exit);
    THUNK(stop_task);
    THUNK(version);
    THUNK(get_screen_info);
    THUNK(set_pixel);
    THUNK(fill_rect);
    THUNK(draw_glyph);
    THUNK(set_color_mode);
    THUNK(set_resolution);
    THUNK(read_key);
    THUNK(framebuffer_addr);
    THUNK(video_mode_count);
    THUNK(video_mode_info);
    THUNK(stop_task_force);
    THUNK(spawn_task);
    THUNK(read_file);
    THUNK(write_file);
    THUNK(file_size);
    THUNK(read_at);
    THUNK(alloc);
    THUNK(free);
    THUNK(users_add);
    THUNK(users_delete);
    THUNK(users_passwd);
    THUNK(users_sudo);
    THUNK(users_logout);
    THUNK(is_admin);
    THUNK(current_user);
    THUNK(login);
    THUNK(sudo_active);
    THUNK(drive_list);
    THUNK(drive_modify);
    THUNK(run_tool);
    THUNK(request_recovery);
    THUNK(console_cursor_x);
    THUNK(console_cursor_y);
    THUNK(console_cols);
    THUNK(console_rows);
    THUNK(console_gotoxy);
    THUNK(set_console_color);
    THUNK(wait_key);
    THUNK(recovery_mode);
    THUNK(recovery_menu);
    THUNK(resolve_path);
    THUNK(ensure_dirs);
    THUNK(is_dir);
    THUNK(copy_exact);
    THUNK(dir_child_name);
    THUNK(users_sudo_clear);
    THUNK(shell_exit_pending);
    THUNK(shell_exit_clear);
    THUNK(rtc_read);
    THUNK(rtc_write);
    THUNK(users_get);
#undef THUNK
    if (slot != TAT_API_MODULE_THUNKS) {
        kmemset((void *)TAT_API_ADDR, 0, 0x1000u);
        kmemset((void *)TAT_THUNK_ADDR, 0x90, 0x800u);
        log_msg("ERROR", "tat_api.tat table has the wrong number of thunks");
        return;
    }

    user_heap_reset();
    str_slot = 0;
    api_ready_flag = 1;
    log_msg("OK", "tat_api.tat loaded (ABI %u, %u bytes), syscalls at 0x80",
            TAT_API_ABI, api->size);
}

void api_set_args(int argc, char **argv)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;
    int i;
    (void)argv;
    api->argc = argc;
    for (i = 0; i < TAT_MAX_ARGS; i++)
        api->argv[i] = 0;
}

/* Published by the syscall side for the scheduler after a user call. */
void user_leave_hook(u32 saved_esp);

int user_run_tool(const char *path, int argc, char **argv);
int user_run_tool(const char *path, int argc, char **argv)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;
    u32 size;
    u32 pos = 0;
    u32 saved = 0;
    u32 saved_instance;
    u32 restore_exit;
    int i;
    int rc;
    char resolved[TAT_PATH_MAX];

    if (!api_ready_flag || !path || !path[0])
        return -1;
    size = vfs_file_size(path);
    if (!size) {
        ksnprintf(resolved, sizeof(resolved), "%s.tat", path);
        size = vfs_file_size(resolved);
        if (size)
            path = resolved;
    }
    if (!size || size >= 0xF000u)
        return -1;
    /* A tool may start another tool (the account aliases do). The caller's
     * image at TOOL_ADDR and continuation frame survive the nested call, so
     * both are copied aside first and put back when the nested tool returns. */
    saved_instance = tool_instance_save();
    restore_exit = tool_exit_esp;
    kmemset((void *)TOOL_ADDR, 0, TOOL_WINDOW);
    if (vfs_read_file(path, (void *)TOOL_ADDR, 0xF000u) != (int)size) {
        tool_instance_restore(saved_instance);
        return -1;
    }

    user_heap_reset();
    kmemset((void *)USER_ARGV_AREA, 0, USER_ARGV_SIZE);
    api->argc = argc < TAT_MAX_ARGS ? argc : TAT_MAX_ARGS;
    for (i = 0; i < TAT_MAX_ARGS; i++) {
        if (i < api->argc && argv && argv[i]) {
            u32 len = (u32)kstrlen(argv[i]);
            if (pos + len + 1u >= USER_ARGV_SIZE)
                len = USER_ARGV_SIZE - pos - 1u;
            kmemcpy((void *)(USER_ARGV_AREA + pos), argv[i], len);
            *((char *)(USER_ARGV_AREA + pos + len)) = '\0';
            api->argv[i] = (char *)(USER_ARGV_AREA + pos);
            pos += len + 1u;
        } else {
            api->argv[i] = 0;
        }
    }
    *(u32 *)TAT_TOOL_STACK = TAT_USER_RETURN;

    /* The call drops to Ring 3 and only returns through user_leave(), which
     * writes the tool result into the saved EAX slot. */
    rc = user_call(TOOL_ADDR, TAT_TOOL_STACK, &saved);
    if (restore_exit) {
        tool_exit_esp = restore_exit;
    } else {
        tool_exit_esp = 0;
        sched_restore_entry_tss();
    }
    tool_instance_restore(saved_instance);
    return rc;
}

/* Copies the live tool image and its argument block out of the user window so
 * a tool-to-tool call can reuse the same addresses. Only one nested level is
 * kept; the account aliases forward exactly once. */
struct tool_instance {
    u8 image[TOOL_IMAGE_MAX];
    u8 args[USER_ARGV_SIZE];
    u32 gaps[TAT_MAX_ARGS];
    int argc;
    int valid;
};

static struct tool_instance instance;

static u32 tool_instance_save(void)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;
    int i;

    if (instance.valid)
        return 0;
    /* The window is a fixed memory block, so the whole image is copied rather
     * than measured: a tool may legitimately end in zero bytes. */
    kmemcpy(instance.image, (const void *)TOOL_ADDR, TOOL_IMAGE_MAX);
    kmemcpy(instance.args, (const void *)USER_ARGV_AREA, USER_ARGV_SIZE);
    instance.argc = api->argc;
    for (i = 0; i < TAT_MAX_ARGS; i++) {
        u32 p = (u32)api->argv[i];
        instance.gaps[i] = (p >= USER_ARGV_AREA &&
                            p < USER_ARGV_AREA + USER_ARGV_SIZE)
                               ? p - USER_ARGV_AREA
                               : 0xFFFFFFFFu;
    }
    instance.valid = 1;
    return 1;
}

static void tool_instance_restore(u32 saved)
{
    struct tat_api *api = (struct tat_api *)TAT_API_ADDR;
    int i;

    if (!saved || !instance.valid)
        return;
    kmemcpy((void *)TOOL_ADDR, instance.image, TOOL_IMAGE_MAX);
    kmemcpy((void *)USER_ARGV_AREA, instance.args, USER_ARGV_SIZE);
    api->argc = instance.argc;
    for (i = 0; i < TAT_MAX_ARGS; i++) {
        api->argv[i] = instance.gaps[i] == 0xFFFFFFFFu
                           ? 0
                           : (char *)(USER_ARGV_AREA + instance.gaps[i]);
    }
    instance.valid = 0;
}

/* run_tool(path, argc, argv) - start another .tat and return its exit code.
 * Arguments are copied into the user window before the nested call, because
 * the request itself sits in that window. */
static int sys_run_tool(struct regs *r)
{
    char path[TAT_PATH_MAX];
    char names[TAT_MAX_ARGS][TAT_PATH_MAX];
    char *argv[TAT_MAX_ARGS];
    u32 pointers[TAT_MAX_ARGS];
    u32 argv_addr;
    int argc = 0;
    int i;
    u32 count;

    field_string(r, 0, path, sizeof(path));
    count = sys_arg(r, 1);
    if (count > TAT_MAX_ARGS)
        count = TAT_MAX_ARGS;
    argv_addr = sys_arg(r, 2);
    if (count && (!user_ptr_ok(argv_addr, count * sizeof(pointers[0])) ||
                  user_copy_in(pointers, argv_addr,
                               count * sizeof(pointers[0])) != 0))
        return -1;
    for (i = 0; i < (int)count; i++) {
        if (!pointers[i])
            names[i][0] = '\0';
        else if (user_copy_string(names[i], pointers[i], sizeof(names[i])) != 0)
            return -1;
        argv[i] = names[i];
        argc = i + 1;
    }
    if (!path[0])
        return -1;
    return user_run_tool(path, argc, argv);
}

struct tat_api *api_table(void)
{
    return (struct tat_api *)TAT_API_ADDR;
}
