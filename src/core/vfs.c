/*
 * vfs.c - The C:/ tree, its hidden-folder rules and the recovery mirror.
 *
 * The on-disk archive is read into RAM at boot. The root tree lives in the
 * heap, so mkdir/rm/mdir work without a writable disk driver; files are
 * immutable blobs that point either into the archive or, for the kernel and
 * stage-2, at their resident load addresses. C:/rf is a real second copy of the
 * small system files, which is what makes Auto Repair meaningful.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

struct vnode {
    char name[32];
    u8 type;
    u8 hidden;
    u16 pad;
    u32 size;
    u32 crc;
    const u8 *data;
    struct vnode *parent;
    struct vnode *child;
    struct vnode *next;
};

struct ar_header {
    u8 magic[8];
    u32 version;
    u32 count;
    u32 total;
    u32 reserved;
} __attribute__((packed));

struct ar_entry {
    char path[96];
    u32 type;
    u32 hidden;
    u32 offset;
    u32 size;
    u32 crc;
} __attribute__((packed));

static struct vnode root_node;
static struct vnode *root = &root_node;
static char cwd[TAT_PATH_MAX] = "C:/";
static u32 ls_mode = TAT_LS_MODE_VISIBLE;
static int hidden_unlocked;
static int recovery_mode;
static u32 node_count;

static const char *required_dirs[] = {
    "boot", "sys", "sys/api", "sys/drivers", "norm", "norm/tools",
    "Fonts", "rf", "rf/boot", "rf/sys", "rf/sys/api", "rf/sys/drivers",
    "rf/norm", "rf/norm/tools", "rf/Fonts",
};

static const char *required_tools[] = {
    "mem.tat", "i.tat", "cd.tat", "mkdir.tat", "mdir.tat", "rm.tat", "ls.tat",
    "nohideplease.tat", "yeshideplease.tat", "tasks.tat", "hello.tat",
    "bye.tat", "say.tat",
    "mode.tat", "panic.tat", "reboot.tat", "shutdown.tat", "help.tat",
    "recovery.tat", "time.tat", "res.tat", "color.tat",
    "drivertest.tat", "displaytest.tat",
};

/* Core files whose absence triggers the recovery menu */
static const char *core_files[] = {
    "boot/tboot.tat", "boot/config.tat", "sys/krnl.tat",
    "sys/api/tat_api.tat", "sys/api/to_api.tat", "sys/drivers/tbdg.to",
    "rf/boot/tboot.tat", "rf/boot/config.tat", "rf/sys/krnl.tat",
    "rf/sys/api/tat_api.tat", "rf/sys/api/to_api.tat",
    "rf/sys/drivers/tbdg.to",
};

static int ci_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a;
        char cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return *a == *b;
}

static struct vnode *node_new(const char *name, u8 type)
{
    struct vnode *node = (struct vnode *)heap_alloc(sizeof(struct vnode), 4);
    if (!node)
        return 0;
    kstrncpy(node->name, name, sizeof(node->name));
    node->type = type;
    node_count++;
    return node;
}

static void node_append(struct vnode *parent, struct vnode *node)
{
    node->parent = parent;
    if (!parent->child) {
        parent->child = node;
        return;
    }
    struct vnode *it = parent->child;
    while (it->next)
        it = it->next;
    it->next = node;
}

static struct vnode *find_child(struct vnode *parent, const char *name)
{
    struct vnode *it = parent->child;
    while (it) {
        if (ci_equal(it->name, name))
            return it;
        it = it->next;
    }
    return 0;
}

/* Build a canonical absolute path ("C:/..."). Relative input is anchored at
 * cwd and "."/".." are resolved. Returns -1 on null input, an overlong
 * component, or if the result would not fit in out. */
static int make_abs(const char *path, char *out, u32 cap)
{
    char raw[256];
    char token[32];
    u32 len = 0;
    u32 olen = 2;

    if (!out || cap < 4)
        return -1;
    out[0] = '\0';
    if (!path)
        return -1;

    if ((path[0] == 'C' || path[0] == 'c') && path[1] == ':')
        kstrncpy(raw, path + 2, sizeof(raw));
    else if (path[0] == '/')
        kstrncpy(raw, path, sizeof(raw));
    else
        ksnprintf(raw, sizeof(raw), "%s/%s", cwd + 2, path);
    raw[sizeof(raw) - 1] = '\0';
    out[0] = 'C';
    out[1] = ':';

    while (raw[len]) {
        u32 tlen = 0;
        while (raw[len] == '/')
            len++;
        if (!raw[len])
            break;
        while (raw[len] && raw[len] != '/') {
            if (tlen >= 31)
                return -1;
            token[tlen++] = raw[len++];
        }
        token[tlen] = '\0';
        if (!token[0] || kstrcmp(token, ".") == 0 || kstrcmp(token, "C:") == 0)
            continue;
        if (kstrcmp(token, "..") == 0) {
            while (olen > 2 && out[olen - 1] != '/')
                olen--;
            if (olen > 2)
                olen--;
            continue;
        }
        if (olen + 1u + tlen >= cap)
            return -1;
        out[olen++] = '/';
        for (u32 i = 0; i < tlen; i++)
            out[olen++] = token[i];
    }
    if (olen == 2) {
        if (olen + 1u >= cap)
            return -1;
        out[olen++] = '/';
    }
    out[olen] = '\0';
    return 0;
}

static struct vnode *walk_abs(const char *path)
{
    struct vnode *node = root;
    u32 i = 0;
    char token[32];

    if (!path)
        return 0;
    while (path[i]) {
        u32 tlen = 0;
        while (path[i] == '/')
            i++;
        if (!path[i])
            break;
        while (path[i] && path[i] != '/') {
            if (tlen >= 31)
                return 0;
            token[tlen++] = path[i++];
        }
        token[tlen] = '\0';
        if (!token[0] || kstrcmp(token, ".") == 0 || kstrcmp(token, "C:") == 0)
            continue;
        if (kstrcmp(token, "..") == 0) {
            if (node->parent)
                node = node->parent;
            continue;
        }
        node = find_child(node, token);
        if (!node)
            return 0;
    }
    return node;
}

/* Internal archive and recovery paths always start at C:/ regardless of the
 * shell's current directory. User paths use make_abs, so "cd C:/sys" followed
 * by "rm drivers" still refers to C:/sys/drivers. */
static void root_path(const char *path, char *out, u32 cap)
{
    if (!out || !cap)
        return;
    if (!path || !path[0]) {
        kstrncpy(out, "C:/", cap);
        return;
    }
    if ((path[0] == 'C' || path[0] == 'c') && path[1] == ':')
        kstrncpy(out, path, cap);
    else if (path[0] == '/')
        ksnprintf(out, cap, "C:%s", path);
    else
        ksnprintf(out, cap, "C:/%s", path);
}

static struct vnode *lookup_root(const char *path)
{
    char abs[TAT_PATH_MAX];
    root_path(path, abs, sizeof(abs));
    return walk_abs(abs);
}

struct vnode *vfs_lookup(const char *path)
{
    char abs[TAT_PATH_MAX];
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return 0;
    return walk_abs(abs);
}

struct vnode *vfs_lookup_at(struct vnode *start, const char *path)
{
    (void)start;
    return vfs_lookup(path);
}

static int split_parent(const char *path, struct vnode **parent_out, char *leaf, u32 cap)
{
    char abs[TAT_PATH_MAX];
    char dir[TAT_PATH_MAX];
    int i;
    int last = -1;

    if (!parent_out || !leaf || !cap)
        return -1;
    *parent_out = 0;
    leaf[0] = '\0';
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    for (i = 0; abs[i]; i++)
        if (abs[i] == '/')
            last = i;
    if (last < 0)
        return -1;
    kstrncpy(leaf, abs + last + 1, cap);
    if (!leaf[0])
        return -1;
    kstrncpy(dir, abs, sizeof(dir));
    dir[last] = '\0';
    *parent_out = walk_abs(dir);
    return *parent_out ? 0 : -1;
}

static struct vnode *ensure_dir(const char *path, int hidden)
{
    char abs[TAT_PATH_MAX];
    char token[32];
    struct vnode *node = root;
    int i = 0;
    int last_start = -1;

    root_path(path, abs, sizeof(abs));
    while (abs[i]) {
        int tlen = 0;
        while (abs[i] == '/')
            i++;
        if (!abs[i])
            break;
        last_start = i;
        while (abs[i] && abs[i] != '/' && tlen < 31)
            token[tlen++] = abs[i++];
        token[tlen] = '\0';
        if (!token[0] || kstrcmp(token, "C:") == 0 || kstrcmp(token, ".") == 0)
            continue;
        if (kstrcmp(token, "..") == 0) {
            if (node->parent)
                node = node->parent;
            continue;
        }
        struct vnode *child = find_child(node, token);
        if (child) {
            if (child->type != VFS_DIR)
                return 0;
            node = child;
            continue;
        }
        child = node_new(token, VFS_DIR);
        if (!child)
            return 0;
        /* The system folders are hidden unless the caller explicitly creates
         * a normal folder inside them. */
        child->hidden = (node == root && (ci_equal(token, "boot") || ci_equal(token, "rf"))) ? 1 : 0;
        if (i >= (int)kstrlen(abs) && hidden)
            child->hidden = 1;
        node_append(node, child);
        node = child;
    }
    (void)last_start;
    if (hidden && node != root)
        node->hidden = 1;
    return node;
}

static struct vnode *add_file(const char *path, const u8 *data, u32 size, u32 crc)
{
    struct vnode *parent;
    char leaf[32];
    char full[TAT_PATH_MAX];

    root_path(path, full, sizeof(full));
    if (split_parent(full, &parent, leaf, sizeof(leaf)) < 0)
        return 0;
    if (find_child(parent, leaf))
        return find_child(parent, leaf);
    struct vnode *node = node_new(leaf, VFS_FILE);
    if (!node)
        return 0;
    node->data = data;
    node->size = size;
    node->crc = crc;
    node_append(parent, node);
    return node;
}

static int file_ok(struct vnode *node)
{
    if (!node || node->type != VFS_FILE || node->size == 0 || !node->data)
        return 0;
    if (!node->crc)
        return 1;
    return kcrc32(node->data, node->size) == node->crc;
}

static void add_synthetic_files(const struct boot_info *bi)
{
    u32 kernel_crc = kcrc32((const void *)0x00100000u, bi->kernel_size);
    u32 boot_crc = kcrc32((const void *)0x00007E00u, bi->boot_size);

    ensure_dir("boot", 1);
    ensure_dir("sys", 0);
    ensure_dir("rf", 1);
    ensure_dir("rf/boot", 0);
    ensure_dir("rf/sys", 0);

    /* The kernel and stage-2 are already resident, so both the live copy and
     * the recovery copy reference those bytes instead of wasting archive
     * space on duplicate images. */
    if (!lookup_root("boot/tboot.tat"))
        add_file("boot/tboot.tat", (const u8 *)0x00007E00u, bi->boot_size, boot_crc);
    if (!lookup_root("sys/krnl.tat"))
        add_file("sys/krnl.tat", (const u8 *)0x00100000u, bi->kernel_size, kernel_crc);
    if (!lookup_root("rf/boot/tboot.tat"))
        add_file("rf/boot/tboot.tat", (const u8 *)0x00007E00u, bi->boot_size, boot_crc);
    if (!lookup_root("rf/sys/krnl.tat"))
        add_file("rf/sys/krnl.tat", (const u8 *)0x00100000u, bi->kernel_size, kernel_crc);
}

void vfs_mount(void)
{
    const struct ar_header *header = (const struct ar_header *)BOOT_ARCHIVE_ADDR;
    const struct ar_entry *entries = (const struct ar_entry *)(BOOT_ARCHIVE_ADDR + sizeof(*header));
    const struct boot_info *bi = boot_info_get();
    u32 i;

    kmemset(root, 0, sizeof(*root));
    kstrncpy(root->name, "C:", sizeof(root->name));
    root->type = VFS_DIR;
    node_count = 1;
    hidden_unlocked = 0;
    recovery_mode = 0;
    ls_mode = TAT_LS_MODE_VISIBLE;
    kstrncpy(cwd, "C:/", sizeof(cwd));

    if (kstrncmp((const char *)header->magic, "TATAR1", 6) != 0 ||
        header->version != 1 || header->count > 512 || header->total > 0x400000u ||
        header->total < sizeof(*header) + header->count * sizeof(*entries)) {
        log_msg("ERROR", "ram archive header is invalid");
        return;
    }

    /* Directories first so their hidden bits win before files attach. */
    for (i = 0; i < header->count; i++) {
        const struct ar_entry *e = &entries[i];
        char path[96];
        if (e->type != VFS_DIR)
            continue;
        kmemcpy(path, e->path, sizeof(path));
        path[sizeof(path) - 1] = '\0';
        ensure_dir(path, e->hidden ? 1 : 0);
    }
    for (i = 0; i < header->count; i++) {
        const struct ar_entry *e = &entries[i];
        char path[96];
        if (e->type != VFS_FILE)
            continue;
        if (e->offset > header->total || e->size > header->total - e->offset)
            continue;
        kmemcpy(path, e->path, sizeof(path));
        path[sizeof(path) - 1] = '\0';
        const u8 *data = (const u8 *)(BOOT_ARCHIVE_ADDR + e->offset);
        add_file(path, data, e->size, e->crc);
    }

    add_synthetic_files(bi);
    log_msg("OK", "mounted C:/ with %u nodes", node_count);
}

struct vnode *vfs_root(void)
{
    return root;
}

void vfs_getcwd(char *out, u32 cap)
{
    if (!out || !cap)
        return;
    kstrncpy(out, cwd, cap);
}

int vfs_chdir(const char *path)
{
    char abs[TAT_PATH_MAX];
    struct vnode *node;
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    node = walk_abs(abs);
    if (!node || node->type != VFS_DIR)
        return -1;
    kstrncpy(cwd, abs, sizeof(cwd));
    return 0;
}

int vfs_exists(const char *path)
{
    return vfs_lookup(path) != 0;
}

u32 vfs_file_size(const char *path)
{
    struct vnode *node = vfs_lookup(path);
    if (!node || node->type != VFS_FILE)
        return 0;
    return node->size;
}

int vfs_read_file(const char *path, void *buffer, u32 cap)
{
    struct vnode *node = vfs_lookup(path);
    if (!node || node->type != VFS_FILE || !buffer)
        return -1;
    u32 n = node->size < cap ? node->size : cap;
    if (n)
        kmemcpy(buffer, node->data, n);
    return (int)n;
}

int vfs_mkdir(const char *path, int hidden)
{
    struct vnode *parent;
    char leaf[32];
    if (!path || split_parent(path, &parent, leaf, sizeof(leaf)) < 0)
        return -1;
    if (find_child(parent, leaf))
        return -1;
    struct vnode *node = node_new(leaf, VFS_DIR);
    if (!node)
        return -1;
    node->hidden = hidden ? 1 : 0;
    node_append(parent, node);
    return 0;
}

int vfs_set_hidden(const char *path, int hidden)
{
    struct vnode *node = vfs_lookup(path);
    if (!node || node == root || node->type != VFS_DIR)
        return -1;
    node->hidden = hidden ? 1 : 0;
    return 0;
}

static int node_is_ancestor(struct vnode *maybe_parent, struct vnode *node)
{
    struct vnode *it = node;
    while (it) {
        if (it == maybe_parent)
            return 1;
        it = it->parent;
    }
    return 0;
}

static int detach(struct vnode *node)
{
    if (!node || !node->parent)
        return -1;
    struct vnode **link = &node->parent->child;
    while (*link) {
        if (*link == node) {
            *link = node->next;
            node->next = 0;
            node->parent = 0;
            node_count--;
            return 0;
        }
        link = &(*link)->next;
    }
    return -1;
}

static void remove_tree(struct vnode *node)
{
    if (!node)
        return;
    while (node->child)
        remove_tree(node->child);
    detach(node);
}

int vfs_remove(const char *path, u32 flags)
{
    struct vnode *cwd_node = vfs_lookup(cwd);

    if (flags & TAT_RM_ALL) {
        struct vnode *dir = path ? vfs_lookup(path) : cwd_node;
        if (!dir || dir == root || dir->type != VFS_DIR)
            return -1;
        if (node_is_ancestor(dir, cwd_node) && dir != cwd_node)
            return -1;
        int removed = 0;
        struct vnode *it = dir->child;
        while (it) {
            struct vnode *next = it->next;
            int want = 0;
            if (it->type == VFS_DIR) {
                if ((flags & TAT_RM_HIDDEN) && (flags & TAT_RM_VISIBLE))
                    want = 1;
                else if (flags & TAT_RM_HIDDEN)
                    want = it->hidden ? 1 : 0;
                else if (flags & TAT_RM_VISIBLE)
                    want = it->hidden ? 0 : 1;
                else
                    want = 1;
            }
            if (want && !node_is_ancestor(it, cwd_node)) {
                remove_tree(it);
                removed++;
            }
            it = next;
        }
        return removed ? 0 : -1;
    }

    struct vnode *node = vfs_lookup(path);
    if (!node || node == root)
        return -1;
    if (node_is_ancestor(node, cwd_node))
        return -1;
    if (node->hidden && !(flags & TAT_RM_FORCE) && !hidden_unlocked && !recovery_mode)
        return -1;
    if (node->type == VFS_DIR && node->child && !(flags & TAT_RM_FORCE))
        return -1;
    if (node->type == VFS_DIR)
        remove_tree(node);
    else
        detach(node);
    return 0;
}

static void list_node(struct vnode *node)
{
    if (node->type == VFS_DIR)
        console_printf("%-4s %s%s\n", "DIR", node->name, node->hidden ? "  [hidden]" : "");
    else
        console_printf("%-4s %-24s %u bytes\n", "FILE", node->name, node->size);
}

int vfs_list(const char *path, u32 flags)
{
    struct vnode *node = (path && path[0]) ? vfs_lookup(path) : vfs_lookup(cwd);
    if (!node)
        return -1;
    if (node->type == VFS_FILE) {
        list_node(node);
        return 0;
    }

    int want_hidden = (flags & TAT_LS_HIDDEN) ? 1 : 0;
    int want_visible = (flags & TAT_LS_VISIBLE) ? 1 : 0;
    if (!want_hidden && !want_visible) {
        if (hidden_unlocked || recovery_mode) {
            want_hidden = 1;
            want_visible = 1;
        } else if (ls_mode == TAT_LS_MODE_HIDDEN) {
            want_hidden = 1;
        } else if (ls_mode == TAT_LS_MODE_BOTH) {
            want_hidden = 1;
            want_visible = 1;
        } else {
            want_visible = 1;
        }
    }

    char listing[TAT_PATH_MAX];
    if (path && path[0]) {
        if (make_abs(path, listing, sizeof(listing)) != 0)
            return -1;
    } else {
        kstrncpy(listing, cwd, sizeof(listing));
    }
    console_printf("%s\n", listing);
    int shown = 0;
    for (struct vnode *it = node->child; it; it = it->next) {
        if (it->type == VFS_DIR) {
            int show = (it->hidden && want_hidden) || (!it->hidden && want_visible);
            if (!show)
                continue;
        } else if (!want_visible) {
            continue;
        }
        list_node(it);
        shown++;
    }
    if (!shown)
        console_printf("(empty)\n");
    return 0;
}

void vfs_set_ls_mode(u32 mode)
{
    if (mode <= TAT_LS_MODE_BOTH)
        ls_mode = mode;
}

u32 vfs_get_ls_mode(void)
{
    return ls_mode;
}

u32 vfs_hidden_unlocked(void)
{
    return hidden_unlocked ? 1u : 0u;
}

void vfs_set_hidden_unlocked(int unlocked)
{
    hidden_unlocked = unlocked ? 1 : 0;
}

/* Recovery shell visibility is stronger than nohideplease: while the menu is
 * open every hidden folder is reachable without user action. */
void vfs_set_recovery(int on)
{
    recovery_mode = on ? 1 : 0;
}

const char *vfs_node_name(struct vnode *node)
{
    return node ? node->name : "";
}

int vfs_node_is_dir(struct vnode *node)
{
    return node && node->type == VFS_DIR;
}

u32 vfs_node_count(void)
{
    return node_count;
}

static int check_path(const char *path, int want_dir)
{
    struct vnode *node = lookup_root(path);
    if (!node)
        return 0;
    if (want_dir)
        return node->type == VFS_DIR;
    return file_ok(node);
}

int vfs_integrity_check(char *first_bad, u32 cap)
{
    u32 i;

    if (first_bad && cap)
        first_bad[0] = '\0';
    
    /* Check required directories first */
    for (i = 0; i < ARRAY_SIZE(required_dirs); i++) {
        if (!check_path(required_dirs[i], 1)) {
            if (first_bad)
                kstrncpy(first_bad, required_dirs[i], cap);
            return -1;
        }
    }
    
    /* Check core files - their absence triggers recovery menu */
    for (i = 0; i < ARRAY_SIZE(core_files); i++) {
        if (!check_path(core_files[i], 0)) {
            if (first_bad)
                kstrncpy(first_bad, core_files[i], cap);
            return -1;
        }
    }
    
    return 0;
}

int vfs_check_optional_tools(void)
{
    u32 i;
    int missing = 0;
    
    for (i = 0; i < ARRAY_SIZE(required_tools); i++) {
        char path[96];
        ksnprintf(path, sizeof(path), "C:/norm/tools/%s", required_tools[i]);
        if (!check_path(path, 0)) {
            log_msg("WARN", "missing tool: %s", required_tools[i]);
            missing++;
        }
    }
    return missing;
}

int vfs_auto_repair(void)
{
    u32 i;
    int failures = 0;

    for (i = 0; i < ARRAY_SIZE(required_dirs); i++)
        ensure_dir(required_dirs[i], kstrcmp(required_dirs[i], "rf") == 0 ||
                                    kstrcmp(required_dirs[i], "boot") == 0);

    /* Repair core files from the recovery mirror. Mirror entries in
     * core_files (the "rf/..." names) are covered by their live pairs. */
    for (i = 0; i < ARRAY_SIZE(core_files); i++) {
        const char *live = core_files[i];
        char mirror[96];
        if (kstrncmp(live, "rf/", 3) == 0)
            continue;
        ksnprintf(mirror, sizeof(mirror), "rf/%s", live);
        struct vnode *l = lookup_root(live);
        struct vnode *m = lookup_root(mirror);
        int lok = file_ok(l);
        int mok = file_ok(m);
        if (!lok && mok) {
            if (l)
                detach(l);
            add_file(live, m->data, m->size, m->crc);
        } else if (lok && !mok) {
            if (m)
                detach(m);
            add_file(mirror, l->data, l->size, l->crc);
        } else if (!lok && !mok) {
            failures++;
        }
    }
    
    /* Repair optional tools from the recovery mirror */
    for (i = 0; i < ARRAY_SIZE(required_tools); i++) {
        char live[96];
        char mirror[96];
        ksnprintf(live, sizeof(live), "norm/tools/%s", required_tools[i]);
        ksnprintf(mirror, sizeof(mirror), "rf/norm/tools/%s", required_tools[i]);
        struct vnode *l = lookup_root(live);
        struct vnode *m = lookup_root(mirror);
        int lok = file_ok(l);
        int mok = file_ok(m);
        if (!lok && mok) {
            if (l)
                detach(l);
            add_file(live, m->data, m->size, m->crc);
        } else if (lok && !mok) {
            if (m)
                detach(m);
            add_file(mirror, l->data, l->size, l->crc);
        }
    }
    return failures ? -1 : 0;
}
