/*
 * users.c - Tatra user accounts, passwords, sessions and the first-boot wizard.
 *
 * The account database lives at C:/sys/users.db, hidden and protected by the
 * VFS, and stores one "name:fnv1a-hash:admin" line per account. A default
 * non-privileged guest account always exists; the first account created by the
 * setup wizard becomes the first Administrator and owns the home folder
 * C:/norm/users/<name>. Every later account needs administrator or sudo
 * authority, and so does every delete.
 *
 * Accounts are immutable identities: they can be added, given a new password
 * and deleted, but never renamed. Renaming would orphan a home folder and the
 * password hash (which is salted with the name), so the design keeps names
 * fixed instead of carrying a rename path.
 *
 * Author: PomWindowser, 2026
 */

#include "kernel.h"

struct user_record {
    char name[USER_NAME_MAX];
    u32 hash;
    int admin;
    int used;
};

static struct user_record users[USERS_MAX];
static int user_count;
static char session_name[USER_NAME_MAX];
static int session_admin;
static int sudo_granted;

u32 khash_password(const char *name, const char *password)
{
    const char *salt = "Tatra-OS-0.2.0-Krivan-Preview";
    u32 h = 2166136261u;
    const char *parts[3];
    int p;

    parts[0] = salt;
    parts[1] = name ? name : "";
    parts[2] = password ? password : "";
    for (p = 0; p < 3; p++) {
        const char *s = parts[p];
        if (p == 1)
            h = (h ^ (u32)':') * 16777619u;
        while (*s) {
            h = (h ^ (u8)*s++) * 16777619u;
        }
    }
    return h;
}

static int valid_name(const char *name)
{
    u32 i;
    u32 len;
    if (!name || !name[0])
        return 0;
    len = (u32)kstrlen(name);
    if (len >= USER_NAME_MAX)
        return 0;
    for (i = 0; i < len; i++) {
        char c = name[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok)
            return 0;
    }
    return 1;
}

static int ci_eq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
    }
    return *a == *b;
}

static struct user_record *find_user(const char *name)
{
    int i;
    if (!name)
        return 0;
    for (i = 0; i < user_count; i++)
        if (users[i].used && ci_eq(users[i].name, name))
            return &users[i];
    return 0;
}

static int admin_count(void)
{
    int i;
    int count = 0;
    for (i = 0; i < user_count; i++)
        if (users[i].used && users[i].admin)
            count++;
    return count;
}

static int privileged(void)
{
    return session_admin || sudo_granted;
}

static int parse_u32_hex(const char *s, u32 *out)
{
    u32 value = 0;
    int digits = 0;
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9')
            d = *s - '0';
        else if (*s >= 'a' && *s <= 'f')
            d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F')
            d = *s - 'A' + 10;
        else
            break;
        value = (value << 4) | (u32)d;
        digits++;
        s++;
    }
    if (!digits)
        return 0;
    *out = value;
    return 1;
}

static int parse_u32_dec(const char *s, u32 *out)
{
    u32 value = 0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') {
        value = value * 10u + (u32)(*s - '0');
        digits++;
        s++;
    }
    if (!digits)
        return 0;
    *out = value;
    return 1;
}

static const char *users_db_path(void)
{
    const char *path = boot_config_users_path();
    return (path && path[0]) ? path : "";
}

int users_save(void)
{
    char buf[2048];
    u32 pos = 0;
    int i;
    int rc;
    int saved_internal = vfs_internal_mode();
    const char *path = users_db_path();

    if (!path[0])
        return -1;
    for (i = 0; i < user_count; i++) {
        if (!users[i].used)
            continue;
        pos += (u32)ksnprintf(buf + pos, sizeof(buf) - pos, "%s:%08x:%u\n",
                              users[i].name, users[i].hash,
                              users[i].admin ? 1u : 0u);
    }
    vfs_set_internal(1);
    rc = vfs_write_file(path, buf, pos, 1);
    vfs_set_internal(saved_internal);
    return rc;
}

static void seed_guest(void)
{
    struct user_record *guest = find_user("guest");
    if (guest)
        return;
    if (user_count >= USERS_MAX)
        return;
    guest = &users[user_count++];
    kstrncpy(guest->name, "guest", sizeof(guest->name));
    guest->hash = khash_password("guest", "guest");
    guest->admin = 0;
    guest->used = 1;
}

static void load_db(void)
{
    char buf[2049];
    int got;
    int pos = 0;
    int saved_internal = vfs_internal_mode();

    kmemset(users, 0, sizeof(users));
    user_count = 0;
    vfs_set_internal(1);
    got = users_db_path()[0] ? vfs_read_file(users_db_path(), buf, sizeof(buf) - 1) : -1;
    vfs_set_internal(saved_internal);
    if (got > 0) {
        buf[got] = '\0';
        while (pos < got && user_count < USERS_MAX) {
            char line[128];
            u32 llen = 0;
            char *p1;
            char *p2;
            u32 hash;
            u32 admin;
            while (pos < got && (buf[pos] == '\n' || buf[pos] == '\r'))
                pos++;
            while (pos < got && buf[pos] != '\n' && buf[pos] != '\r' &&
                   llen + 1u < sizeof(line))
                line[llen++] = buf[pos++];
            line[llen] = '\0';
            if (!llen)
                continue;
            p1 = line;
            p2 = p1;
            while (*p2 && *p2 != ':')
                p2++;
            if (!*p2)
                continue;
            *p2++ = '\0';
            {
                char *p3 = p2;
                while (*p3 && *p3 != ':')
                    p3++;
                if (!*p3)
                    continue;
                *p3++ = '\0';
                if (!valid_name(p1) || !parse_u32_hex(p2, &hash) ||
                    !parse_u32_dec(p3, &admin))
                    continue;
            }
            if (find_user(p1))
                continue;
            {
                struct user_record *u = &users[user_count++];
                kstrncpy(u->name, p1, sizeof(u->name));
                u->hash = hash;
                u->admin = admin ? 1 : 0;
                u->used = 1;
            }
        }
    }
    seed_guest();
}

int users_first_boot_needed(void)
{
    return admin_count() == 0;
}

static void read_secret(const char *prompt, char *out, u32 cap)
{
    console_puts(prompt);
    if (console_read_line(out, cap, 1) < 0)
        out[0] = '\0';
}

static int create_home(const char *name)
{
    char home[96];
    int rc;
    int saved_internal = vfs_internal_mode();

    vfs_set_internal(1);
    vfs_ensure_dirs(USER_HOME_ROOT);
    ksnprintf(home, sizeof(home), USER_HOME_ROOT "/%s", name);
    rc = vfs_ensure_dirs(home);
    vfs_set_internal(saved_internal);
    return rc;
}

int users_setup_wizard(void)
{
    char name[USER_NAME_MAX];
    char pw[40];
    char confirm[40];
    struct user_record *u;

    if (!users_first_boot_needed())
        return 0;

    console_set_color(0x00FFFFFFu, 0x00000000u);
    console_clear();
    console_puts("Tatra OS 0.2.0-Krivan-Preview\n");
    console_puts("First boot setup\n\n");
    console_puts("Create new Tatra User\n");
    console_puts("This first account will be an Administrator.\n\n");
    for (;;) {
        console_puts("Username: ");
        if (console_read_line(name, sizeof(name), 0) < 0)
            continue;
        if (!valid_name(name)) {
            console_puts("Use 1-19 letters, digits, _ or -.\n");
            continue;
        }
        if (ci_eq(name, "guest")) {
            console_puts("guest is reserved for the default account.\n");
            continue;
        }
        break;
    }
    for (;;) {
        read_secret("Password: ", pw, sizeof(pw));
        if (!pw[0]) {
            console_puts("Password cannot be empty.\n");
            continue;
        }
        read_secret("Confirm password: ", confirm, sizeof(confirm));
        if (!kstrcmp(pw, confirm))
            break;
        console_puts("Passwords do not match.\n");
    }

    if (user_count >= USERS_MAX)
        return -1;
    u = &users[user_count++];
    kstrncpy(u->name, name, sizeof(u->name));
    u->hash = khash_password(name, pw);
    u->admin = 1;
    u->used = 1;
    create_home(name);
    users_save();
    kstrncpy(session_name, name, sizeof(session_name));
    session_admin = 1;
    sudo_granted = 0;
    log_msg("OK", "created first administrator account '%s'", name);
    return 0;
}

void users_init(void)
{
    load_db();
    kstrncpy(session_name, "guest", sizeof(session_name));
    session_admin = 0;
    sudo_granted = 0;
    log_msg("OK", "user database loaded: %d account(s), session guest",
            user_count);
}

void users_set_session_guest(void)
{
    kstrncpy(session_name, "guest", sizeof(session_name));
    session_admin = 0;
    sudo_granted = 0;
}

const char *users_current(void)
{
    return session_name;
}

int users_is_admin(void)
{
    return session_admin ? 1 : 0;
}

int users_sudo_active(void)
{
    return sudo_granted ? 1 : 0;
}

void users_sudo_clear(void)
{
    sudo_granted = 0;
}

int users_count(void)
{
    return user_count;
}

int users_get(int index, char *name, u32 cap, int *admin)
{
    if (index < 0 || index >= user_count || !users[index].used ||
        !name || !cap || !admin)
        return -1;
    kstrncpy(name, users[index].name, cap);
    *admin = users[index].admin ? 1 : 0;
    return 0;
}

/* Creating an account is privileged, except for the very first account of a
 * fresh installation, which the wizard creates as Administrator. */
int users_add(const char *name, const char *password, int admin)
{
    struct user_record *u;
    int first_boot;

    if (!valid_name(name) || ci_eq(name, "guest") || !password || !password[0])
        return -1;
    if (find_user(name))
        return -1;
    if (user_count >= USERS_MAX)
        return -3;
    first_boot = users_first_boot_needed();
    if (first_boot)
        admin = 1;
    else if (!privileged())
        return -2;
    u = &users[user_count++];
    kstrncpy(u->name, name, sizeof(u->name));
    u->hash = khash_password(name, password);
    u->admin = admin ? 1 : 0;
    u->used = 1;
    create_home(u->name);
    users_save();
    if (first_boot) {
        kstrncpy(session_name, u->name, sizeof(session_name));
        session_admin = 1;
        sudo_granted = 0;
    }
    return 0;
}

int users_delete(const char *name)
{
    int i;
    struct user_record *u;
    char home[96];
    int saved_internal;

    if (!privileged())
        return -2;
    if (!name || ci_eq(name, "guest"))
        return -1;
    if (ci_eq(name, session_name))
        return -1;
    u = find_user(name);
    if (!u)
        return -1;
    if (u->admin && admin_count() <= 1)
        return -3;
    ksnprintf(home, sizeof(home), USER_HOME_ROOT "/%s", u->name);
    for (i = 0; i < user_count; i++) {
        if (&users[i] == u) {
            int j;
            for (j = i; j + 1 < user_count; j++)
                users[j] = users[j + 1];
            user_count--;
            kmemset(&users[user_count], 0, sizeof(users[0]));
            break;
        }
    }
    /* The home folder is the account's own data, so it goes with the account.
     * The VFS mutator needs elevated rights and the path is user data, not a
     * protected system path. */
    saved_internal = vfs_internal_mode();
    vfs_set_internal(1);
    if (vfs_exists(home))
        vfs_remove(home, TAT_RM_FORCE | TAT_RM_ALL);
    vfs_set_internal(saved_internal);
    users_save();
    return 0;
}

int users_passwd(const char *name, const char *old_password,
                 const char *new_password)
{
    struct user_record *u;

    if (!name || !new_password || !new_password[0])
        return -1;
    u = find_user(name);
    if (!u)
        return -1;
    if (privileged()) {
        /* Administrators and sudo sessions may set any password, including a
         * reset of somebody else's, without knowing the previous one. */
    } else {
        if (!ci_eq(name, session_name))
            return -2;
        if (!old_password || khash_password(u->name, old_password) != u->hash)
            return -1;
    }
    u->hash = khash_password(u->name, new_password);
    users_save();
    return 0;
}

int users_sudo(const char *password)
{
    struct user_record *u;
    if (!password)
        return -1;
    u = find_user(session_name);
    if (!u || !u->admin)
        return -2;
    if (khash_password(u->name, password) != u->hash)
        return -1;
    sudo_granted = 1;
    return 0;
}

int users_login(const char *name, const char *password)
{
    struct user_record *u;
    if (!name || !password)
        return -1;
    u = find_user(name);
    if (!u || (!ci_eq(name, "guest") &&
               khash_password(u->name, password) != u->hash) ||
        (ci_eq(name, "guest") && password[0]))
        return -1;
    kstrncpy(session_name, u->name, sizeof(session_name));
    session_admin = u->admin;
    sudo_granted = 0;
    return 0;
}

void users_logout(void)
{
    users_set_session_guest();
}
