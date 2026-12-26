/*
 * vfs.c - Drive roots, the cached folder tree and the recovery mirror.
 *
 * Every attached FAT32 volume gets one root node named after its drive letter
 * ("C:", "R:", "D:", ...). The folder tree of each root is cached in the heap
 * and backed by the FAT32 code; file contents are read on demand. Mutators
 * update the real FAT tables and directory entries, so the disk stays the
 * source of truth and the recovery mirror survives reboots.
 *
 * Three access levels:
 *   - normal callers only see visible, accessible drives and hidden folders
 *     stay hidden until nohideplease unlocks them;
 *   - the recovery shell sees hidden folders and reaches R: because the
 *     recovery menu publishes it, exactly like modifydrive -nh does;
 *   - kernel services (integrity check, auto repair, account and drive
 *     databases) set the internal flag, which bypasses hiding, locking and the
 *     protected-path checks they are responsible for.
 *
 * Protected paths are the kernel, stage 2, the API headers, the display driver,
 * the boot configuration, the system folders that hold them, the account and
 * drive databases and everything on R:. Editing or deleting them needs
 * administrator or sudo authority.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

struct vnode {
    char name[32];
    u8 type;
    u8 hidden;
    u8 on_disk;
    u8 is_root;
    int volume;
    u32 size;
    u32 crc;
    const u8 *data;
    u32 parent_cluster;
    u32 first_cluster;
    struct vnode *parent;
    struct vnode *child;
    struct vnode *next;
};

#define VFS_MAX_ROOTS DRIVE_MAX

static struct vnode roots[VFS_MAX_ROOTS];
static struct vnode *root = 0;
static char cwd[TAT_PATH_MAX] = "C:/";
static u32 ls_mode = TAT_LS_MODE_VISIBLE;
static int hidden_unlocked;
static int recovery_mode;
static int internal_mode;
static int mounted;
static u32 node_count;

#define MANIFEST_MAX 12288u
#define MANIFEST_ENTRIES 160u
#define MANIFEST_PATH_LEN 90u

struct manifest_entry {
    char path[MANIFEST_PATH_LEN];
    u32 size;
    u32 crc;
};

static int manifest_verify_and_repair(int repair, char *out, u32 cap,
                                      u32 *used);
static int select_node(struct vnode *node);
static int select_parent(struct vnode *node);
static struct manifest_entry manifest[MANIFEST_ENTRIES];
static u32 manifest_count;

/* Base folders used only when formatting a blank volume. Installed images
 * get their folder tree from the archive and manifest. */
static const char *volume_dirs[] = {
    "boot", "sys", "sys/api", "sys/drivers", "norm", "norm/tools", "norm/users",
    "Fonts", "videos", "data",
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

static int ci_n_equal(const char *a, const char *b, u32 n)
{
    u32 i;
    for (i = 0; i < n; i++) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
    }
    return 1;
}

static struct vnode *node_new(const char *name, u8 type)
{
    struct vnode *node = (struct vnode *)heap_alloc(sizeof(struct vnode), 4);
    if (!node)
        return 0;
    kmemset(node, 0, sizeof(*node));
    kstrncpy(node->name, name, sizeof(node->name));
    node->type = type;
    node->volume = -1;
    node_count++;
    return node;
}

/* fat32.c keeps one active volume, so every disk operation first points it at
 * the volume the node belongs to. The volume is inherited from the parent when
 * a node is created so a write never lands on whichever drive was touched last. */
static int node_volume(struct vnode *node)
{
    return node ? node->volume : -1;
}

static int select_node(struct vnode *node)
{
    return fat32_select_volume(node_volume(node));
}

static int select_parent(struct vnode *node)
{
    return node && node->parent ? fat32_select_volume(node->parent->volume) : -1;
}

static void node_append(struct vnode *parent, struct vnode *node)
{
    node->parent = parent;
    if (!parent->child) {
        parent->child = node;
        return;
    }
    {
        struct vnode *it = parent->child;
        while (it->next)
            it = it->next;
        it->next = node;
    }
}

static struct vnode *find_child(struct vnode *parent, const char *name)
{
    struct vnode *it = parent ? parent->child : 0;
    while (it) {
        if (ci_equal(it->name, name))
            return it;
        it = it->next;
    }
    return 0;
}

static struct vnode *drive_root(char letter)
{
    int i;
    if (letter >= 'a' && letter <= 'z')
        letter = (char)(letter - 'a' + 'A');
    for (i = 0; i < VFS_MAX_ROOTS; i++) {
        if (roots[i].name[0] == letter && roots[i].name[1] == ':' &&
            roots[i].on_disk)
            return &roots[i];
    }
    return 0;
}

static int drive_visible(char letter)
{
    if (internal_mode || recovery_mode)
        return 1;
    return drives_letter_accessible(letter);
}

/* Canonical absolute path with a drive letter in front. Relative input is
 * anchored at the current folder, "." and ".." are resolved and a lone drive
 * reference ("C:") means its root folder. */
static int make_abs(const char *path, char *out, u32 cap)
{
    char raw[256];
    char token[40];
    u32 len = 0;
    u32 olen = 0;
    char drive;

    if (!out || cap < 4)
        return -1;
    out[0] = '\0';
    if (!path)
        return -1;

    if (path[0] && path[1] == ':') {
        drive = path[0];
        if (drive >= 'a' && drive <= 'z')
            drive = (char)(drive - 'a' + 'A');
        kstrncpy(raw, path + 2, sizeof(raw));
    } else if (path[0] == '/') {
        drive = cwd[0];
        kstrncpy(raw, path, sizeof(raw));
    } else {
        drive = cwd[0];
        ksnprintf(raw, sizeof(raw), "%s/%s", cwd + 2, path);
    }
    raw[sizeof(raw) - 1] = '\0';
    out[olen++] = drive;
    out[olen++] = ':';

    for (;;) {
        u32 tlen = 0;
        while (raw[len] == '/')
            len++;
        if (!raw[len])
            break;
        while (raw[len] && raw[len] != '/') {
            if (tlen >= 31u)
                return -1;
            token[tlen++] = raw[len++];
        }
        token[tlen] = '\0';
        if (token[0] && token[1] == ':' && tlen == 2) {
            /* A drive token inside the path switches the volume. */
            char d = token[0];
            if (d >= 'a' && d <= 'z')
                d = (char)(d - 'a' + 'A');
            out[0] = d;
            olen = 2;
            continue;
        }
        if (kstrcmp(token, ".") == 0)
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

/* Walk a normalised path without any visibility checks; callers decide what a
 * missing or hidden node means. */
static struct vnode *walk_abs(const char *abs)
{
    struct vnode *node;
    u32 i = 0;
    char token[32];

    if (!abs || !abs[0] || abs[1] != ':')
        return 0;
    node = drive_root(abs[0]);
    if (!node)
        return 0;
    i = 2;
    while (abs[i]) {
        u32 tlen = 0;
        while (abs[i] == '/')
            i++;
        if (!abs[i])
            break;
        while (abs[i] && abs[i] != '/') {
            if (tlen >= 31u)
                return 0;
            token[tlen++] = abs[i++];
        }
        token[tlen] = '\0';
        if (!token[0] || kstrcmp(token, ".") == 0)
            continue;
        if (kstrcmp(token, "..") == 0) {
            if (node->parent)
                node = node->parent;
            continue;
        }
        /* Length in bytes, not characters: the token buffer bounds it. */
        node = find_child(node, token);
        if (!node)
            return 0;
    }
    return node;
}

static struct vnode *lookup_raw(const char *path)
{
    char abs[TAT_PATH_MAX];
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return 0;
    return walk_abs(abs);
}

static int node_accessible(struct vnode *node)
{
    struct vnode *it;

    if (!node || internal_mode)
        return 1;
    for (it = node; it; it = it->parent) {
        if (it->is_root && !drive_visible(it->name[0]))
            return 0;
        if (it->hidden && !hidden_unlocked && !recovery_mode)
            return 0;
    }
    return 1;
}

struct vnode *vfs_lookup(const char *path)
{
    struct vnode *node = lookup_raw(path);
    return node_accessible(node) ? node : 0;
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

/* Path used by the repair and mirror code: always relative to C: or R:,
 * independent of the shell's current folder. */
static void root_path(const char *path, char *out, u32 cap)
{
    if (!out || !cap)
        return;
    if (!path || !path[0]) {
        kstrncpy(out, "C:/", cap);
        return;
    }
    if (path[1] == ':')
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

static int path_within(const char *path, const char *parent)
{
    u32 plen = (u32)kstrlen(parent);
    if (!plen || !ci_n_equal(path, parent, plen))
        return 0;
    if (parent[plen - 1u] == '/')
        return 1;
    return path[plen] == '\0' || path[plen] == '/';
}

static void manifest_rel_path(char *out, u32 cap)
{
    const char *p = boot_config_manifest_path();
    if (!out || !cap)
        return;
    out[0] = '\0';
    if (!p || !p[0])
        return;
    if (p[0] && p[1] == ':' && (p[2] == '/' || p[2] == '\\'))
        p += 3;
    while (*p == '/' || *p == '\\')
        p++;
    kstrncpy(out, p, cap);
}

static int critical_config_path(const char *abs, const char *cfg_path,
                                int volume_relative)
{
    char full[TAT_PATH_MAX];
    if (!cfg_path || !cfg_path[0])
        return 0;
    if (volume_relative)
        ksnprintf(full, sizeof(full), "C:/%s", cfg_path);
    else
        kstrncpy(full, cfg_path, sizeof(full));
    return ci_equal(abs, full);
}

static int is_critical_file(const char *abs)
{
    char rel[MANIFEST_PATH_LEN];
    if (!abs || abs[1] != ':')
        return 0;
    manifest_rel_path(rel, sizeof(rel));
    if (rel[0]) {
        char full[TAT_PATH_MAX];
        ksnprintf(full, sizeof(full), "C:/%s", rel);
        if (ci_equal(abs, full))
            return 1;
    }
    if (critical_config_path(abs, boot_config_kernel_path(), 0) ||
        critical_config_path(abs, boot_config_shell_path(), 0) ||
        critical_config_path(abs, boot_config_display_path(), 0) ||
        critical_config_path(abs, boot_config_tat_api_path(), 0) ||
        critical_config_path(abs, boot_config_to_api_path(), 0) ||
        critical_config_path(abs, boot_config_users_path(), 0) ||
        critical_config_path(abs, boot_config_drives_path(), 0))
        return 1;
    return 0;
}

/* The account and drive databases describe the system, so account commands can
 * update them without the shell holding sudo. */
static int internal_data_path(const char *abs)
{
    return critical_config_path(abs, boot_config_users_path(), 0) ||
           critical_config_path(abs, boot_config_drives_path(), 0);
}

int vfs_path_protected(const char *path)
{
    char abs[TAT_PATH_MAX];
    u32 i;

    if (!path || make_abs(path, abs, sizeof(abs)) != 0)
        return 1;
    if (abs[0] == 'R')
        return 1;
    if (abs[0] != 'C')
        return 0;
    for (i = 0; i < manifest_count; i++) {
        char full[TAT_PATH_MAX];
        ksnprintf(full, sizeof(full), "C:/%s", manifest[i].path);
        if (ci_equal(abs, full) || path_within(full, abs))
            return 1;
    }
    return is_critical_file(abs);
}

/* Returns 0 when the caller may change the path, -2 when it needs sudo. */
static int authority_check(const char *abs, int erase)
{
    if (internal_mode)
        return 0;
    if (!erase && internal_data_path(abs))
        return 0;
    if (vfs_path_protected(abs))
        return (users_is_admin() || users_sudo_active()) ? 0 : -2;
    return 0;
}

static struct vnode *ensure_dir(const char *path, int hidden)
{
    char abs[TAT_PATH_MAX];
    char token[32];
    struct vnode *node;
    u32 i = 0;
    int first = 1;

    root_path(path, abs, sizeof(abs));
    if (abs[1] != ':')
        return 0;
    node = drive_root(abs[0]);
    if (!node) {
        /* The volume has no FAT32 structures yet; nothing to create. */
        return 0;
    }
    i = 2;
    while (abs[i]) {
        u32 tlen = 0;
        struct vnode *child;
        u32 cluster = 0;
        int child_hidden;
        while (abs[i] == '/')
            i++;
        if (!abs[i])
            break;
        while (abs[i] && abs[i] != '/' && tlen < 31u)
            token[tlen++] = abs[i++];
        token[tlen] = '\0';
        if (!token[0])
            continue;
        child = find_child(node, token);
        if (child) {
            if (child->type != VFS_DIR)
                return 0;
            node = child;
            first = 0;
            continue;
        }
        child_hidden = (first && hidden) ? 1 : 0;
        if (!abs[i] && hidden)
            child_hidden = 1;
        if (node->on_disk) {
            if (select_node(node) != 0)
                return 0;
            if (fat32_mkdir(node->first_cluster, token, child_hidden,
                            &cluster) != 0)
                return 0;
        }
        child = node_new(token, VFS_DIR);
        if (!child) {
            if (node->on_disk && select_node(node) == 0)
                fat32_delete(node->first_cluster, token, cluster, 1);
            return 0;
        }
        child->hidden = (u8)child_hidden;
        child->volume = node->volume;
        if (node->on_disk) {
            child->on_disk = 1;
            child->parent_cluster = node->first_cluster;
            child->first_cluster = cluster;
        }
        node_append(node, child);
        node = child;
        first = 0;
    }
    if (hidden && node && !node->is_root)
        node->hidden = 1;
    return node;
}

static int file_ok(struct vnode *node)
{
    if (!node || node->type != VFS_FILE || node->size == 0)
        return 0;
    if (node->data)
        return !node->crc || kcrc32(node->data, node->size) == node->crc;
    if (node->on_disk) {
        u8 *temp = (u8 *)heap_alloc(node->size, 4);
        int ok;
        if (!temp)
            return 0;
        if (select_node(node) != 0 ||
            fat32_read_file_data(node->first_cluster, node->size, temp) !=
            (int)node->size) {
            heap_free(temp);
            return 0;
        }
        ok = !node->crc || kcrc32(temp, node->size) == node->crc;
        heap_free(temp);
        return ok;
    }
    return 0;
}

struct disk_load_ctx {
    struct vnode *parent;
};

static int disk_load_cb(const struct fat32_entry *entry, void *ctx)
{
    struct disk_load_ctx *lc = (struct disk_load_ctx *)ctx;
    struct vnode *parent = lc->parent;
    u8 type = (entry->attr & FAT32_ATTR_DIR) ? VFS_DIR : VFS_FILE;
    struct vnode *node = node_new(entry->name, type);

    if (!node)
        return -1;
    node->hidden = (entry->attr & FAT32_ATTR_HIDDEN) ? 1 : 0;
    node->on_disk = 1;
    node->volume = parent->volume;
    node->parent_cluster = parent->first_cluster;
    node->first_cluster = entry->first_cluster;
    node->size = (type == VFS_FILE) ? entry->size : 0;
    node->crc = (type == VFS_FILE) ? entry->crc : 0;
    node_append(parent, node);
    if (type == VFS_DIR && entry->first_cluster) {
        struct disk_load_ctx child;
        child.parent = node;
        if (select_node(node) != 0 ||
            fat32_list_dir(entry->first_cluster, disk_load_cb, &child) != 0)
            return -1;
    }
    return 0;
}

static int mount_volume(int index)
{
    struct drive_info *d = drives_get(index);
    struct vnode *node;
    struct disk_load_ctx ctx;
    char name[4];

    if (!d || !d->present || !d->part_lba || !d->part_sectors)
        return -1;
    if (d->ata_device < 0)
        return -1;

    node = &roots[d->fat_volume];
    kmemset(node, 0, sizeof(*node));
    name[0] = d->letter;
    name[1] = ':';
    name[2] = '\0';
    kstrncpy(node->name, name, sizeof(node->name));
    node->type = VFS_DIR;
    node->is_root = 1;
    node->volume = d->fat_volume;

    if (fat32_mount_volume(d->fat_volume, d->ata_device, d->part_lba,
                           d->part_sectors) != 0) {
        log_msg("WARN", "%s: FAT32 structures not readable; volume skipped",
                node->name);
        node->name[0] = '\0';
        d->mounted = 0;
        return -1;
    }
    ata_select_device(d->ata_device);
    node->on_disk = 1;
    node->first_cluster = fat32_root_cluster();
    ctx.parent = node;
    node_count++;
    if (fat32_list_dir(node->first_cluster, disk_load_cb, &ctx) != 0) {
        log_msg("ERROR", "%s: FAT32 directory scan incomplete; mount rejected",
                node->name);
        node->child = 0;
        node->on_disk = 0;
        node->first_cluster = 0;
        d->mounted = 0;
        return -1;
    }
    d->mounted = 1;
    if (node->name[0] == 'C' || !root)
        root = node;
    log_msg("OK", "mounted %s/ from disk %d LBA %u", node->name,
            d->ata_device, d->part_lba);
    return 0;
}

/* Stage 2 creates the boot tree before the kernel starts; this pass fills in
 * whatever a new or repaired volume still needs. It runs with internal access
 * because it writes the very paths the checks protect. */
static void scaffold_volume(struct vnode *r)
{
    u32 i;
    char path[TAT_PATH_MAX];
    /* C: and R: carry the OS tree. Any further volume keeps whatever folders
     * it already has, so the kernel does not invent a layout for it. */
    if (r->name[0] != 'C' && r->name[0] != 'R')
        return;

    for (i = 0; i < (u32)ARRAY_SIZE(volume_dirs); i++) {
        /* r->name already ends in ':' ("C:"), so the path separator must not
         * be written as another colon: "C::/sys" used to create a literal
         * ":" folder in the root listing on every mount. */
        ksnprintf(path, sizeof(path), "%s/%s", r->name, volume_dirs[i]);
        if (!lookup_root(path))
            ensure_dir(path, 0);
    }
}

void vfs_mount(void)
{
    int i;
    int mounted_volumes = 0;

    kmemset(roots, 0, sizeof(roots));
    root = 0;
    node_count = 0;
    mounted = 0;
    hidden_unlocked = 0;
    recovery_mode = 0;
    internal_mode = 0;
    ls_mode = TAT_LS_MODE_VISIBLE;
    kstrncpy(cwd, "C:/", sizeof(cwd));

    for (i = 0; i < VFS_MAX_ROOTS; i++)
        roots[i].name[0] = '\0';

    for (i = 0; i < drives_count(); i++) {
        struct drive_info *d = drives_get(i);
        if (!d || !d->present || d->ata_device < 0)
            continue;
        if (d->letter == 'A')
            continue;
        d->fat_volume = i;
        d->mounted = 0;
    }

    internal_mode = 1;
    for (i = 0; i < drives_count(); i++) {
        struct drive_info *d = drives_get(i);
        if (!d || !d->present || d->fat_volume < 0)
            continue;
        d->mounted = 0;
        if (mount_volume(i) == 0) {
            scaffold_volume(&roots[d->fat_volume]);
            mounted_volumes++;
        }
    }
    internal_mode = 0;

    if (!root) {
        log_msg("ERROR", "no FAT32 volume could be mounted");
        return;
    }
    mounted = 1;
    /* C: is the home volume; other letters stay available for their own trees. */
    if (!drive_root('C'))
        log_msg("WARN", "C:/ is missing; drive-based paths are unavailable");
    log_msg("OK", "vfs online: %d volume(s), %u nodes", mounted_volumes,
            node_count);
}

void vfs_set_internal(int on)
{
    internal_mode = on ? 1 : 0;
}

int vfs_internal_mode(void)
{
    return internal_mode;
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
    if (!path)
        return -1;
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    node = walk_abs(abs);
    if (!node || node->type != VFS_DIR || !node_accessible(node))
        return -1;
    kstrncpy(cwd, abs, sizeof(cwd));
    return 0;
}

int vfs_exists(const char *path)
{
    return vfs_lookup(path) != 0;
}

int vfs_ready(void)
{
    return mounted;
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
    {
        u32 n = node->size < cap ? node->size : cap;
        if (n) {
            if (node->data) {
                kmemcpy(buffer, node->data, n);
            } else if (node->on_disk) {
                if (select_node(node) != 0 ||
                    fat32_read_file_data(node->first_cluster, n, buffer) != (int)n)
                    return -1;
            } else {
                return -1;
            }
        }
        return (int)n;
    }
}

int vfs_read_at(const char *path, u32 offset, void *buffer, u32 cap)
{
    struct vnode *node = vfs_lookup(path);
    if (!node || node->type != VFS_FILE || !buffer)
        return -1;
    if (offset >= node->size)
        return offset == node->size ? 0 : -1;
    {
        u32 n = node->size - offset;
        if (n > cap)
            n = cap;
        if (!n)
            return 0;
        if (node->data) {
            kmemcpy(buffer, node->data + offset, n);
            return (int)n;
        }
        if (node->on_disk) {
            int rc;
            if (select_node(node) != 0)
                return -1;
            rc = fat32_read_file_data_at(node->first_cluster, node->size,
                                         offset, n, buffer);
            return (rc == (int)n) ? (int)n : -1;
        }
        return -1;
    }
}

int vfs_mkdir(const char *path, int hidden)
{
    struct vnode *parent;
    char leaf[32];
    char abs[TAT_PATH_MAX];
    u32 cluster = 0;
    struct vnode *node;
    int rc;

    if (!path || split_parent(path, &parent, leaf, sizeof(leaf)) < 0)
        return -1;
    if (!node_accessible(parent))
        return -1;
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    rc = authority_check(abs, 0);
    if (rc != 0)
        return rc;
    if (find_child(parent, leaf))
        return -1;
    if (parent->on_disk) {
        if (select_node(parent) != 0)
            return -1;
        if (fat32_mkdir(parent->first_cluster, leaf, hidden ? 1 : 0,
                        &cluster) != 0)
            return -1;
    }
    node = node_new(leaf, VFS_DIR);
    if (!node) {
        if (parent->on_disk && select_node(parent) == 0)
            fat32_delete(parent->first_cluster, leaf, cluster, 1);
        return -1;
    }
    node->hidden = hidden ? 1 : 0;
    node->volume = parent->volume;
    if (parent->on_disk) {
        node->on_disk = 1;
        node->parent_cluster = parent->first_cluster;
        node->first_cluster = cluster;
    }
    node_append(parent, node);
    return 0;
}

int vfs_set_hidden(const char *path, int hidden)
{
    struct vnode *node = vfs_lookup(path);
    char abs[TAT_PATH_MAX];
    int rc;

    if (!node || node->is_root)
        return -1;
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    rc = authority_check(abs, 0);
    if (rc != 0)
        return rc;
    if (node->on_disk && node->parent && node->parent->on_disk) {
        if (select_node(node->parent) != 0)
            return -1;
        if (fat32_set_hidden(node->parent->first_cluster, node->name,
                             hidden ? 1 : 0) != 0)
            return -1;
    }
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
    struct vnode **link;
    if (!node || !node->parent)
        return -1;
    link = &node->parent->child;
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

static int disk_delete_node(struct vnode *node)
{
    if (!node || !node->on_disk)
        return 0;
    if (!node->parent || !node->parent->on_disk)
        return 0;
    if (select_node(node->parent) != 0)
        return -1;
    return fat32_delete(node->parent->first_cluster, node->name,
                        node->first_cluster, node->type == VFS_DIR ? 1 : 0);
}

/* A subtree that contains a protected path stays in place, so "rm -a" on a
 * system folder cannot remove the kernel even when the folder itself is the
 * permitted target. */
static int tree_has_protected(struct vnode *dir, const char *base)
{
    struct vnode *it;
    for (it = dir->child; it; it = it->next) {
        char child[TAT_PATH_MAX];
        u32 len = (u32)kstrlen(base);
        ksnprintf(child, sizeof(child), "%s%s%s", base,
                  base[len - 1u] == '/' ? "" : "/", it->name);
        if (vfs_path_protected(child))
            return 1;
        if (it->type == VFS_DIR && tree_has_protected(it, child))
            return 1;
    }
    return 0;
}

int vfs_remove(const char *path, u32 flags)
{
    struct vnode *cwd_node = vfs_lookup(cwd);
    char abs[TAT_PATH_MAX];

    if (!mounted || !path)
        return -1;
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;

    if (flags & TAT_RM_ALL) {
        struct vnode *dir = vfs_lookup(path);
        int removed = 0;
        struct vnode *it;

        if (!dir || dir->is_root || dir->type != VFS_DIR)
            return -1;
        if (node_is_ancestor(dir, cwd_node) && dir != cwd_node)
            return -1;
        if (!internal_mode && tree_has_protected(dir, abs))
            return authority_check(abs, 1);
        it = dir->child;
        while (it) {
            struct vnode *next = it->next;
            int want = 0;
            if (it->hidden && !hidden_unlocked && !recovery_mode && !internal_mode)
                want = 0;
            else if (it->type == VFS_DIR) {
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
                if (disk_delete_node(it) != 0) {
                    log_msg("WARN", "cannot remove %s from FAT32", it->name);
                } else {
                    remove_tree(it);
                    removed++;
                }
            }
            it = next;
        }
        return removed ? 0 : -1;
    }

    {
        struct vnode *node = vfs_lookup(path);
        int rc;
        if (!node || node->is_root)
            return -1;
        if (node_is_ancestor(node, cwd_node))
            return -1;
        rc = authority_check(abs, 1);
        if (rc != 0)
            return rc;
        if (node->type == VFS_DIR && node->child && !(flags & TAT_RM_FORCE)) {
            /* Forced folder removal still refuses to drop protected content. */
            if (!(users_is_admin() || users_sudo_active()))
                return -1;
        }
        if (node->type == VFS_DIR && tree_has_protected(node, abs) &&
            !(users_is_admin() || users_sudo_active()))
            return -2;
        if (disk_delete_node(node) != 0)
            return -1;
        if (node->type == VFS_DIR)
            remove_tree(node);
        else
            detach(node);
    }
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
    int want_hidden;
    int want_visible;
    char listing[TAT_PATH_MAX];
    int shown = 0;
    struct vnode *it;

    if (!node)
        return -1;
    if (node->type == VFS_FILE) {
        list_node(node);
        return 0;
    }

    want_hidden = (flags & TAT_LS_HIDDEN) ? 1 : 0;
    want_visible = (flags & TAT_LS_VISIBLE) ? 1 : 0;
    if (!want_hidden && !want_visible) {
        if (hidden_unlocked || recovery_mode || internal_mode) {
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

    if (path && path[0]) {
        if (make_abs(path, listing, sizeof(listing)) != 0)
            return -1;
    } else {
        kstrncpy(listing, cwd, sizeof(listing));
    }
    console_printf("%s\n", listing);
    for (it = node->child; it; it = it->next) {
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

/* Recovery visibility is stronger than nohideplease: while the menu is open
 * hidden folders are reachable and R: is published until the menu returns. */
void vfs_set_recovery(int on)
{
    recovery_mode = on ? 1 : 0;
    if (on)
        drives_set_recovery_visible(1);
    else
        drives_set_recovery_visible(0);
}

int vfs_recovery_mode(void)
{
    return recovery_mode ? 1 : 0;
}

const char *vfs_node_name(struct vnode *node)
{
    return node ? node->name : "";
}

int vfs_node_is_dir(struct vnode *node)
{
    return node && node->type == VFS_DIR;
}

int vfs_node_is_hidden(struct vnode *node)
{
    return node && node->hidden;
}

struct vnode *vfs_node_first_child(struct vnode *node)
{
    return node ? node->child : 0;
}

struct vnode *vfs_node_next(struct vnode *node)
{
    return node ? node->next : 0;
}

int vfs_resolve_path(const char *path, char *out, u32 cap)
{
    return make_abs(path, out, cap);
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

static int missing_has(const char *out, u32 used, const char *path)
{
    u32 pos = 0;
    u32 plen = (u32)kstrlen(path);
    while (pos < used) {
        u32 start = pos;
        while (pos < used && out[pos] == ' ')
            pos++;
        if (pos + plen <= used && ci_n_equal(out + pos, path, plen) &&
            (pos + plen == used || out[pos + plen] == '\n'))
            return 1;
        pos = start;
        while (pos < used && out[pos] != '\n')
            pos++;
        if (pos < used)
            pos++;
    }
    return 0;
}

static void missing_add(char *out, u32 cap, u32 *used, const char *path)
{
    int n;
    if (!out || !cap || *used + 1u >= cap)
        return;
    if (missing_has(out, *used, path))
        return;
    n = ksnprintf(out + *used, cap - *used, "  %s\n", path);
    if (n < 0)
        return;
    if ((u32)n >= cap - *used)
        *used = cap - 1u;
    else
        *used += (u32)n;
}

/* Public form used by the boot gate for paths it derives from disk at run
 * time (the boot config and the release manifest). */
void vfs_note_missing(char *out, u32 cap, u32 *used, const char *path)
{
    u32 dummy = 0;
    if (!used)
        used = &dummy;
    missing_add(out, cap, used, path);
}

int vfs_integrity_check(char *first_bad, u32 cap)
{
    char list[512];
    int bad;

    if (first_bad && cap)
        first_bad[0] = '\0';
    bad = vfs_collect_missing(list, sizeof(list));
    if (bad && first_bad) {
        const char *p = list;
        while (*p == ' ' || *p == '\n')
            p++;
        kstrncpy(first_bad, p, cap);
        {
            char *nl = first_bad;
            while (*nl && *nl != '\n')
                nl++;
            *nl = '\0';
        }
    }
    return bad ? -1 : 0;
}

/* Missing and damaged entries on C: and R:. C: anything reported here blocks
 * a normal boot; R: damage means auto repair has no source to restore from. */
int vfs_collect_missing(char *out, u32 cap)
{
    u32 used = 0;
    int broken = 0;
    char rel[MANIFEST_PATH_LEN];
    char path[TAT_PATH_MAX];

    if (out && cap)
        out[0] = '\0';
    manifest_rel_path(rel, sizeof(rel));
    if (!rel[0]) {
        const char *boot = boot_config_bootstrap_path();
        ksnprintf(path, sizeof(path), "%s", boot);
        missing_add(out, cap, &used, path);
        if (boot[0] && boot[1] == ':')
            ksnprintf(path, sizeof(path), "R:%s", boot + 2);
        else
            kstrncpy(path, boot, sizeof(path));
        missing_add(out, cap, &used, path);
        return 2;
    }
    ksnprintf(path, sizeof(path), "C:/%s", rel);
    if (!check_path(path, 0)) {
        broken++;
        missing_add(out, cap, &used, path);
    }
    ksnprintf(path, sizeof(path), "R:/%s", rel);
    if (!check_path(path, 0)) {
        broken++;
        missing_add(out, cap, &used, path);
    }
    if (!manifest_count) {
        ksnprintf(path, sizeof(path), "C:/%s", rel);
        if (!missing_has(out, used, path)) {
            missing_add(out, cap, &used, path);
            broken++;
        }
        ksnprintf(path, sizeof(path), "R:/%s", rel);
        if (!missing_has(out, used, path)) {
            missing_add(out, cap, &used, path);
            broken++;
        }
        return broken;
    }
    broken += manifest_verify_and_repair(0, out, cap, &used);
    return broken;
}

int vfs_manifest_present(char drive)
{
    char rel[MANIFEST_PATH_LEN];
    char path[TAT_PATH_MAX];
    manifest_rel_path(rel, sizeof(rel));
    if (!rel[0])
        return 0;
    ksnprintf(path, sizeof(path), "%c:/%s", drive, rel);
    return check_path(path, 0);
}

int vfs_check_optional_tools(void)
{
    const char *tools = boot_config_tools_dir();
    const char *rel_tools = tools;
    char prefix[TAT_PATH_MAX];
    char path[TAT_PATH_MAX];
    u32 plen;
    u32 i;
    int missing = 0;

    if (!tools || !tools[0])
        return 0;
    if (tools[0] && tools[1] == ':' && tools[2] == '/')
        rel_tools = tools + 3;
    ksnprintf(prefix, sizeof(prefix), "%s/", rel_tools);
    plen = (u32)kstrlen(prefix);
    for (i = 0; i < manifest_count; i++) {
        if (!ci_n_equal(manifest[i].path, prefix, plen))
            continue;
        ksnprintf(path, sizeof(path), "C:/%s", manifest[i].path);
        if (!check_path(path, 0)) {
            log_msg("WARN", "missing tool: %s", manifest[i].path + plen);
            missing++;
        }
    }
    return missing;
}

static int node_read_data(struct vnode *node, const u8 **data, int *owned)
{
    *data = 0;
    *owned = 0;
    if (!node || node->type != VFS_FILE || !node->size)
        return -1;
    if (node->data) {
        *data = node->data;
        return 0;
    }
    if (!node->on_disk)
        return -1;
    {
        u8 *temp = (u8 *)heap_alloc(node->size, 4);
        if (!temp)
            return -1;
        if (select_node(node) != 0 ||
            fat32_read_file_data(node->first_cluster, node->size, temp) !=
            (int)node->size) {
            heap_free(temp);
            return -1;
        }
        *data = temp;
        *owned = 1;
        return 0;
    }
}

static int read_node_bytes(struct vnode *node, u8 *out)
{
    if (!out)
        return -1;
    if (node->data) {
        kmemcpy(out, node->data, node->size);
        return (int)node->size;
    }
    if (!node->on_disk || select_node(node) != 0)
        return -1;
    return fat32_read_file_data(node->first_cluster, node->size, out);
}

static int write_file_from_data(const char *path, const u8 *data, u32 size,
                                u32 crc, int hidden)
{
    char full[TAT_PATH_MAX];
    char leaf[32];
    struct vnode *parent;
    struct vnode *node;
    u32 cluster = 0;

    root_path(path, full, sizeof(full));
    if (split_parent(full, &parent, leaf, sizeof(leaf)) < 0)
        return -1;
    if (!parent->on_disk || parent->type != VFS_DIR)
        return -1;
    if (select_node(parent) != 0)
        return -1;
    node = find_child(parent, leaf);
    if (node) {
        if (node->type != VFS_FILE)
            return -1;
        if (node->on_disk) {
            if (fat32_delete(parent->first_cluster, node->name,
                             node->first_cluster, 0) != 0)
                return -1;
        }
    }
    if (fat32_create_file(parent->first_cluster, leaf, data, size,
                          &cluster) != 0) {
        if (node && node->on_disk) {
            node->on_disk = 0;
            node->first_cluster = 0;
            node->size = 0;
        }
        return -1;
    }
    if (hidden && fat32_set_hidden(parent->first_cluster, leaf, 1) != 0) {
        fat32_delete(parent->first_cluster, leaf, cluster, 0);
        if (node && node->on_disk) {
            node->on_disk = 0;
            node->first_cluster = 0;
            node->size = 0;
        }
        return -1;
    }
    if (!node) {
        node = node_new(leaf, VFS_FILE);
        if (!node) {
            fat32_delete(parent->first_cluster, leaf, cluster, 0);
            return -1;
        }
        node_append(parent, node);
    }
    kstrncpy(node->name, leaf, sizeof(node->name));
    node->hidden = hidden ? 1 : 0;
    node->on_disk = 1;
    node->volume = parent->volume;
    node->parent_cluster = parent->first_cluster;
    node->first_cluster = cluster;
    node->size = size;
    node->crc = crc;
    node->data = 0;
    return 0;
}

int vfs_write_file(const char *path, const void *data, u32 size, int hidden)
{
    const u8 *bytes = (const u8 *)data;
    char abs[TAT_PATH_MAX];
    struct vnode *stale;
    int rc;

    if (!mounted || !path || (!bytes && size))
        return -1;
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    stale = walk_abs(abs);
    if (stale && !node_accessible(stale))
        return -1;
    rc = authority_check(abs, 0);
    if (rc != 0)
        return rc;
    {
        struct vnode *parent = 0;
        char leaf[32];
        if (stale) {
            if (stale->type != VFS_FILE)
                return -1;
        } else if (split_parent(abs, &parent, leaf, sizeof(leaf)) == 0) {
            if (!node_accessible(parent))
                return -1;
        }
    }
    return write_file_from_data(abs, bytes, size, kcrc32(bytes, size),
                                hidden ? 1 : 0);
}

static void join_abs(const char *base, const char *name, char *out, u32 cap)
{
    u32 len = (u32)kstrlen(base);
    if (len > 0 && base[len - 1u] == '/')
        ksnprintf(out, cap, "%s%s", base, name);
    else
        ksnprintf(out, cap, "%s/%s", base, name);
}

static struct vnode *ensure_dir_internal(const char *abs)
{
    char partial[TAT_PATH_MAX];
    u32 i;
    u32 out = 0;

    if (!abs || abs[1] != ':')
        return 0;
    partial[out++] = abs[0];
    partial[out++] = ':';
    partial[out] = '\0';
    i = 2;
    while (abs[i]) {
        char token[40];
        u32 tlen = 0;
        while (abs[i] == '/')
            i++;
        if (!abs[i])
            break;
        while (abs[i] && abs[i] != '/') {
            if (tlen >= 31u)
                return 0;
            token[tlen++] = abs[i++];
        }
        token[tlen] = '\0';
        if (!token[0])
            continue;
        if (out + 1u + tlen >= sizeof(partial))
            return 0;
        partial[out++] = '/';
        for (u32 k = 0; k < tlen; k++)
            partial[out++] = token[k];
        partial[out] = '\0';
        if (!walk_abs(partial) && !ensure_dir(partial, 0))
            return 0;
    }
    return walk_abs(abs);
}

static int ensure_parent_dirs(const char *abs)
{
    char dir[TAT_PATH_MAX];
    char *last = 0;
    char *p;

    kstrncpy(dir, abs, sizeof(dir));
    for (p = dir; *p; p++)
        if (*p == '/')
            last = p;
    if (!last)
        return -1;
    if (last == dir + 2)
        last[1] = '\0';
    else
        *last = '\0';
    return ensure_dir_internal(dir) ? 0 : -1;
}

int vfs_ensure_dirs(const char *path)
{
    char abs[TAT_PATH_MAX];
    if (make_abs(path, abs, sizeof(abs)) != 0)
        return -1;
    return ensure_dir_internal(abs) ? 0 : -1;
}

static int copy_node_exact(struct vnode *src, const char *src_abs,
                           const char *dst_abs, int overwrite)
{
    struct vnode *existing;

    if (!src)
        return -1;
    existing = walk_abs(dst_abs);
    if (src->type == VFS_FILE) {
        const u8 *data = (const u8 *)"";
        int owned = 0;
        u32 size = src->size;
        int rc;

        if (ensure_parent_dirs(dst_abs) != 0)
            return -1;
        if (existing && existing->type == VFS_DIR) {
            if (!overwrite || vfs_remove(dst_abs, TAT_RM_FORCE) != 0)
                return -1;
        } else if (existing && !overwrite) {
            return -1;
        }
        if (size) {
            if (node_read_data(src, &data, &owned) != 0)
                return -1;
        }
        rc = write_file_from_data(dst_abs, data, size, kcrc32(data, size),
                                  src->hidden ? 1 : 0);
        if (owned)
            heap_free((void *)data);
        return rc;
    }

    if (path_within(dst_abs, src_abs))
        return -1;
    if (existing) {
        if (existing->type != VFS_DIR) {
            if (!overwrite || vfs_remove(dst_abs, TAT_RM_FORCE) != 0)
                return -1;
            if (!ensure_dir_internal(dst_abs))
                return -1;
        }
    } else {
        if (ensure_parent_dirs(dst_abs) != 0)
            return -1;
        if (!vfs_mkdir(dst_abs, src->hidden ? 1 : 0)) {
            /* The mutator may refuse a protected target; the caller already
             * cleared authority, so the internal creator finishes the job. */
            if (!ensure_dir_internal(dst_abs))
                return -1;
        }
    }
    {
        struct vnode *child;
        for (child = src->child; child; child = child->next) {
            char child_src[TAT_PATH_MAX];
            char child_dst[TAT_PATH_MAX];
            join_abs(src_abs, child->name, child_src, sizeof(child_src));
            join_abs(dst_abs, child->name, child_dst, sizeof(child_dst));
            if (copy_node_exact(child, child_src, child_dst, overwrite) != 0)
                return -1;
        }
    }
    return 0;
}

int vfs_copy_exact(const char *src, const char *dst, int overwrite)
{
    char src_abs[TAT_PATH_MAX];
    char dst_abs[TAT_PATH_MAX];
    struct vnode *src_node;
    int rc;

    if (!mounted || !src || !dst)
        return -1;
    if (make_abs(src, src_abs, sizeof(src_abs)) != 0)
        return -1;
    if (make_abs(dst, dst_abs, sizeof(dst_abs)) != 0)
        return -1;
    src_node = vfs_lookup(src_abs);
    if (!src_node || src_node->is_root)
        return -1;
    if (ci_equal(src_abs, dst_abs))
        return 0;
    rc = authority_check(dst_abs, 0);
    if (rc != 0)
        return rc;
    return copy_node_exact(src_node, src_abs, dst_abs, overwrite);
}

static int repair_file_pair(const char *live_path, const char *mirror_path)
{
    struct vnode *l = lookup_root(live_path);
    struct vnode *m = lookup_root(mirror_path);
    int lok = file_ok(l);
    int mok = file_ok(m);
    const u8 *data = 0;
    int owned = 0;
    struct vnode *source;
    const char *target_path;
    int rc;

    if (!lok && !mok)
        return -1;
    if (lok && mok)
        return 0;
    if (!lok && mok) {
        source = m;
        target_path = live_path;
    } else {
        source = l;
        target_path = mirror_path;
    }
    {
        /* Node reads switch the active FAT32 volume, the mirror is written
         * through write_file_from_data, so the source bytes are copied out
         * first. */
        u8 *copy = (u8 *)heap_alloc(source->size ? source->size : 1u, 4);
        if (!copy)
            return -1;
        if (source->data) {
            kmemcpy(copy, source->data, source->size);
        } else if (source->on_disk) {
            if (select_node(source) != 0) {
                heap_free(copy);
                return -1;
            }
            if (fat32_read_file_data(source->first_cluster, source->size, copy) !=
                (int)source->size) {
                heap_free(copy);
                return -1;
            }
        } else {
            heap_free(copy);
            return -1;
        }
        {
            char dir[TAT_PATH_MAX];
            char *last = 0;
            char *p;
            root_path(target_path, dir, sizeof(dir));
            for (p = dir; *p; p++)
                if (*p == '/')
                    last = p;
            if (last) {
                if (last == dir + 2)
                    last[1] = '\0';
                else
                    *last = '\0';
                if (!ensure_dir_internal(dir)) {
                    heap_free(copy);
                    return -1;
                }
            }
        }
        rc = write_file_from_data(target_path, copy, source->size, source->crc, 0);
        heap_free(copy);
    }
    (void)data;
    (void)owned;
    return rc;
}

/* ------------------------------------------------------------- manifest --- */
static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int parse_hex(const char *s, u32 digits, u32 *out)
{
    u32 i;
    u32 v = 0;
    for (i = 0; i < digits; i++) {
        int d = hex_value(s[i]);
        if (d < 0)
            return -1;
        v = (v << 4) | (u32)d;
    }
    *out = v;
    return 0;
}

/* Drives a relative release path to the file behind it on the selected
 * volume. The recovery volume mirrors the same layout, so one path serves
 * both. */
static struct vnode *manifest_node(char drive, const char *rel)
{
    char full[TAT_PATH_MAX];
    ksnprintf(full, sizeof(full), "%c:/%s", drive, rel);
    return walk_abs(full);
}

static int manifest_file_ok(struct vnode *node, u32 size, u32 crc)
{
    const u8 *data = 0;
    int owned = 0;
    int ok;

    if (!node || node->type != VFS_FILE || node->size != size)
        return 0;
    if (node_read_data(node, &data, &owned) != 0)
        return 0;
    ok = (kcrc32(data, size) == crc);
    if (owned)
        heap_free((void *)data);
    return ok;
}

int vfs_load_manifest(void)
{
    u8 *text;
    u32 used = 0;
    u32 pos = 0;
    char rel[MANIFEST_PATH_LEN];
    struct vnode *node;

    manifest_count = 0;
    manifest_rel_path(rel, sizeof(rel));
    if (!rel[0])
        return -1;
    {
        node = manifest_node('C', rel);
        if (!node || node->size == 0 || node->size > MANIFEST_MAX) {
            node = manifest_node('R', rel);
            if (node)
                log_msg("WARN", "manifest: using the R: mirror (%s missing on C:)", rel);
        }
        if (!node || node->size == 0 || node->size > MANIFEST_MAX)
            return -1;
        text = (u8 *)heap_alloc(node->size + 1u, 4);
        if (!text)
            return -1;
        if (read_node_bytes(node, text) != (int)node->size) {
            heap_free(text);
            return -1;
        }
        used = node->size;
        text[used] = '\0';
    }

    while (pos < used && manifest_count < MANIFEST_ENTRIES) {
        char line[MANIFEST_PATH_LEN + 32u];
        u32 len = 0;
        int truncated = 0;

        while (pos < used && (text[pos] == ' ' || text[pos] == '\t'))
            pos++;
        if (pos >= used)
            break;
        if (text[pos] == '#' || text[pos] == '\r' || text[pos] == '\n') {
            while (pos < used && text[pos] != '\n')
                pos++;
            pos++;
            continue;
        }
        while (pos < used && text[pos] != '\n') {
            if (len + 1u < sizeof(line))
                line[len++] = (char)text[pos];
            else
                truncated = 1;
            pos++;
        }
        if (pos < used)
            pos++;
        line[len] = '\0';
        if (truncated)
            continue;
        while (len && (line[len - 1u] == '\r' || line[len - 1u] == ' ' ||
                       line[len - 1u] == '\t'))
            line[--len] = '\0';
        if (len < 10u)
            continue;
        {
            char *p = line;
            struct manifest_entry *ent = &manifest[manifest_count];
            u32 size;
            u32 crc;

            if (parse_hex(p, 8u, &crc) != 0 || (p[8] != ' ' && p[8] != '\t'))
                continue;
            p += 9;
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p < '0' || *p > '9')
                continue;
            size = kstrtoul(p);
            while (*p >= '0' && *p <= '9')
                p++;
            if (!size || (*p != ' ' && *p != '\t'))
                continue;
            p++;
            while (*p == ' ' || *p == '\t')
                p++;
            if (!*p || kstrlen(p) >= sizeof(ent->path))
                continue;
            {
                u32 k;
                for (k = 0; k < manifest_count; k++)
                    if (ci_equal(manifest[k].path, p))
                        break;
                if (k < manifest_count)
                    continue;
            }
            kstrncpy(ent->path, p, sizeof(ent->path));
            ent->size = size;
            ent->crc = crc;
            manifest_count++;
        }
    }
    heap_free(text);
    if (manifest_count)
        log_msg("OK", "manifest loaded: %u immutable release files", manifest_count);
    return manifest_count ? 0 : -1;
}

/* True when the release file is intact on the volume. */
static int manifest_copy_ok(char drive, const struct manifest_entry *ent)
{
    return manifest_file_ok(manifest_node(drive, ent->path), ent->size, ent->crc);
}

/* Copies one release file from a healthy volume to the damaged one. The bytes
 * are read out before the target is rewritten because every read switches the
 * active FAT32 volume. */
static int manifest_restore(char *from_drive, char *to_drive,
                            const struct manifest_entry *ent)
{
    struct vnode *src = manifest_node(*from_drive, ent->path);
    struct vnode *dst;
    const u8 *data = 0;
    int owned = 0;
    char abs[TAT_PATH_MAX];
    int rc;

    if (node_read_data(src, &data, &owned) != 0)
        return -1;
    ksnprintf(abs, sizeof(abs), "%c:/%s", *to_drive, ent->path);
    dst = walk_abs(abs);
    if (dst) {
        if (dst->type != VFS_FILE) {
            if (owned)
                heap_free((void *)data);
            return -1;
        }
        if (dst->on_disk && select_parent(dst) == 0) {
            if (fat32_delete(dst->parent->first_cluster, dst->name,
                             dst->first_cluster, 0) != 0) {
                if (owned)
                    heap_free((void *)data);
                return -1;
            }
            dst->on_disk = 0;
            dst->first_cluster = 0;
            dst->size = 0;
        }
    }
    if (ensure_parent_dirs(abs) != 0) {
        if (owned)
            heap_free((void *)data);
        return -1;
    }
    rc = write_file_from_data(abs, data, ent->size, ent->crc, 0);
    if (owned)
        heap_free((void *)data);
    return rc;
}

/* Checks both volumes against the manifest. Entries whose copies differ get
 * repaired from the healthy side; entries damaged everywhere are counted as
 * failures. Returns the number of files no volume could provide. */
static int manifest_verify_and_repair(int repair, char *out, u32 cap,
                                      u32 *used)
{
    u32 i;
    int failures = 0;

    for (i = 0; i < manifest_count; i++) {
        struct manifest_entry *ent = &manifest[i];
        int c_ok = manifest_copy_ok('C', ent);
        int r_ok = manifest_copy_ok('R', ent);

        if (c_ok && r_ok)
            continue;
        if (!repair) {
            log_msg("WARN", "manifest: %s damaged (%c%s)",
                    ent->path, c_ok ? 'R' : 'C', c_ok ? ":" : ":");
            if (out && used) {
                char path[TAT_PATH_MAX];
                if (!c_ok) {
                    ksnprintf(path, sizeof(path), "C:/%s", ent->path);
                    missing_add(out, cap, used, path);
                }
                if (!r_ok) {
                    ksnprintf(path, sizeof(path), "R:/%s", ent->path);
                    missing_add(out, cap, used, path);
                }
            }
            failures++;
            continue;
        }
        if (r_ok && !c_ok) {
            char from = 'R';
            char to = 'C';
            if (manifest_restore(&from, &to, ent) != 0) {
                failures++;
                continue;
            }
            log_msg("OK", "manifest: restored C:/%s from R:", ent->path);
        } else if (c_ok && !r_ok) {
            char from = 'C';
            char to = 'R';
            if (manifest_restore(&from, &to, ent) != 0) {
                failures++;
                continue;
            }
            log_msg("OK", "manifest: refreshed R:/%s from C:", ent->path);
        } else {
            log_msg("ERROR", "manifest: %s is damaged on C: and R:", ent->path);
            failures++;
        }
    }
    return failures;
}

/* Restores C: from the R: mirror and refreshes stale mirror copies from a
 * healthy live file. Tools are mirrored as well so a repaired installation
 * keeps the complete tool set. Reports -1 when some entry could not be
 * recovered because both copies are damaged. */
int vfs_auto_repair(void)
{
    u32 i;
    int failures = 0;
    int saved_internal = internal_mode;
    char rel[MANIFEST_PATH_LEN];
    char manifest_c[TAT_PATH_MAX];
    char manifest_r[TAT_PATH_MAX];

    internal_mode = 1;
    manifest_rel_path(rel, sizeof(rel));
    if (rel[0]) {
        ksnprintf(manifest_c, sizeof(manifest_c), "C:/%s", rel);
        ksnprintf(manifest_r, sizeof(manifest_r), "R:/%s", rel);
        repair_file_pair(manifest_c, manifest_r);
    }
    for (i = 0; i < manifest_count; i++) {
        char live[TAT_PATH_MAX];
        char mirror[TAT_PATH_MAX];
        char dir[TAT_PATH_MAX];
        ksnprintf(live, sizeof(live), "C:/%s", manifest[i].path);
        ksnprintf(mirror, sizeof(mirror), "R:/%s", manifest[i].path);
        kstrncpy(dir, live, sizeof(dir));
        {
            char *slash = dir + kstrlen(dir);
            while (slash > dir && *slash != '/')
                slash--;
            if (*slash == '/')
                *slash = '\0';
        }
        if (!ensure_dir_internal(dir))
            failures++;
        kstrncpy(dir, mirror, sizeof(dir));
        {
            char *slash = dir + kstrlen(dir);
            while (slash > dir && *slash != '/')
                slash--;
            if (*slash == '/')
                *slash = '\0';
        }
        if (!ensure_dir_internal(dir))
            failures++;
    }
    if (manifest_count)
        failures += manifest_verify_and_repair(1, 0, 0, 0);
    internal_mode = saved_internal;
    return failures ? -1 : 0;
}

int vfs_refresh_drive(const char *letter)
{
    struct drive_info *d;
    char ch;
    struct vnode *r;
    int index;

    if (!letter || !letter[0])
        return -1;
    ch = letter[0];
    if (ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 'a' + 'A');
    d = drives_find_letter(ch);
    if (!d || d->fat_volume < 0)
        return -1;
    index = d->fat_volume;
    r = &roots[index];
    r->child = 0;
    node_count = 1;
    if (select_node(r) != 0)
        return -1;
    {
        struct disk_load_ctx ctx;
        ctx.parent = r;
        if (fat32_list_dir(r->first_cluster, disk_load_cb, &ctx) != 0)
            return -1;
    }
    log_msg("OK", "%c:/ rescanned", ch);
    return 0;
}

/* Rebuild C: or another volume after its FAT32 structures were replaced: the
 * cached nodes are dropped and rebuilt. The drive keeps its letter and the
 * recovery volume comes back hidden and locked. */
int vfs_format_drive_volume(int volume)
{
    struct drive_info *d = 0;
    struct vnode *r;
    int i;
    int rc;
    int saved_internal;

    for (i = 0; i < drives_count(); i++) {
        struct drive_info *cand = drives_get(i);
        if (cand && cand->fat_volume == volume && cand->present) {
            d = cand;
            break;
        }
    }
    if (!d)
        return -1;
    saved_internal = internal_mode;
    internal_mode = 1;
    if (fat32_format_volume(volume, d->ata_device, d->part_lba,
                            d->part_sectors, (const u8 *)0x00000600u) != 0) {
        internal_mode = saved_internal;
        return -1;
    }
    r = &roots[volume];
    r->child = 0;
    r->volume = volume;
    if (!r->on_disk) {
        r->on_disk = 1;
        node_count++;
    }
    if (select_node(r) != 0) {
        internal_mode = saved_internal;
        return -1;
    }
    r->first_cluster = fat32_root_cluster();
    scaffold_volume(r);
    if (d->letter == 'C') {
        /* The account database does not survive a wipe, so the guest account is
         * seeded again and the next boot asks for a new administrator. */
        users_init();
        users_save();
    }
    if (d->letter == 'R' || (d->flags & TAT_DRIVE_RECOVERY)) {
        drives_set_flag(d->letter, TAT_DRIVE_HIDDEN | TAT_DRIVE_LOCKED |
                        TAT_DRIVE_CRITICAL | TAT_DRIVE_RECOVERY, 1);
        drives_set_recovery_visible(0);
        drives_save_policy();
    }
    internal_mode = saved_internal;
    rc = 0;
    log_msg("OK", "%c:/ formatted", d->letter);
    return rc;
}

void vfs_drop_node(int volume)
{
    if (volume < 0 || volume >= VFS_MAX_ROOTS)
        return;
    roots[volume].child = 0;
}
