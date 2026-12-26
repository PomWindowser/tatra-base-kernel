/* bootcfg.c - reads the boot configuration from disk. */
#include "kernel.h"

#define BOOTCFG_PATH   "C:/boot/config.inf"
#define BOOTCFG_MIRROR "R:/boot/config.inf"
#define BOOTCFG_MAX    1024
#define BOOTCFG_LEN    96

struct boot_config_state {
    char version[BOOTCFG_LEN];
    char kernel[BOOTCFG_LEN];
    char shell[BOOTCFG_LEN];
    char display[BOOTCFG_LEN];
    char tools[BOOTCFG_LEN];
    char manifest[BOOTCFG_LEN];
    char users[BOOTCFG_LEN];
    char drives[BOOTCFG_LEN];
    char tat_api[BOOTCFG_LEN];
    char to_api[BOOTCFG_LEN];
    char recovery[BOOTCFG_LEN];
    char mode[16];
    char source[BOOTCFG_LEN];
    int loaded;
    int warnings;
};

static struct boot_config_state cfg;

static void cfg_set(char *dst, usize cap, const char *src)
{
    kstrncpy(dst, src ? src : "", cap);
}

static void cfg_reset(void)
{
    kmemset(&cfg, 0, sizeof(cfg));
}

static char *cfg_trim(char *s)
{
    char *end;
    while (*s == ' ' || *s == '\t')
        s++;
    end = s + kstrlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
                       end[-1] == '\r' || end[-1] == '\n'))
        end--;
    *end = '\0';
    return s;
}

static void cfg_apply(char *key, char *value)
{
    key = cfg_trim(key);
    value = cfg_trim(value);
    if (kstrcmp(key, "version") == 0)
        cfg_set(cfg.version, sizeof(cfg.version), value);
    else if (kstrcmp(key, "kernel") == 0)
        cfg_set(cfg.kernel, sizeof(cfg.kernel), value);
    else if (kstrcmp(key, "shell") == 0)
        cfg_set(cfg.shell, sizeof(cfg.shell), value);
    else if (kstrcmp(key, "display") == 0)
        cfg_set(cfg.display, sizeof(cfg.display), value);
    else if (kstrcmp(key, "tools") == 0)
        cfg_set(cfg.tools, sizeof(cfg.tools), value);
    else if (kstrcmp(key, "manifest") == 0)
        cfg_set(cfg.manifest, sizeof(cfg.manifest), value);
    else if (kstrcmp(key, "users") == 0)
        cfg_set(cfg.users, sizeof(cfg.users), value);
    else if (kstrcmp(key, "drives") == 0)
        cfg_set(cfg.drives, sizeof(cfg.drives), value);
    else if (kstrcmp(key, "tat_api") == 0)
        cfg_set(cfg.tat_api, sizeof(cfg.tat_api), value);
    else if (kstrcmp(key, "to_api") == 0)
        cfg_set(cfg.to_api, sizeof(cfg.to_api), value);
    else if (kstrcmp(key, "recovery") == 0)
        cfg_set(cfg.recovery, sizeof(cfg.recovery), value);
    else if (kstrcmp(key, "mode") == 0)
        cfg_set(cfg.mode, sizeof(cfg.mode), value);
    else if (key[0] && kstrcmp(key, "install") != 0)
        cfg.warnings++;
}

static void cfg_parse(char *text)
{
    char *line = text;
    while (*line) {
        char *next = line;
        char *eq;
        while (*next && *next != '\n')
            next++;
        if (*next == '\n')
            *next++ = '\0';
        line = cfg_trim(line);
        if (*line && *line != '#' && *line != ';') {
            eq = line;
            while (*eq && *eq != '=')
                eq++;
            if (*eq == '=') {
                *eq = '\0';
                cfg_apply(line, eq + 1);
            } else {
                cfg.warnings++;
            }
        }
        line = next;
    }
}

static int cfg_read(const char *path, char *buf, u32 cap)
{
    int got;
    int saved = vfs_internal_mode();
    vfs_set_internal(1);
    got = vfs_read_file(path, buf, cap);
    vfs_set_internal(saved);
    return got;
}

static int cfg_present(const char *path)
{
    struct vnode *node;
    int saved = vfs_internal_mode();
    int ok = 0;
    if (!path || !path[0])
        return 0;
    vfs_set_internal(1);
    node = vfs_lookup(path);
    if (node)
        ok = !vfs_node_is_dir(node);
    vfs_set_internal(saved);
    return ok;
}

static int cfg_required_ok(void)
{
    static const char *const keys[] = {
        "kernel", "shell", "display", "tools", "manifest", "users",
        "drives", "tat_api", "to_api", "recovery", "mode", "version",
    };
    const char *values[] = {
        cfg.kernel, cfg.shell, cfg.display, cfg.tools, cfg.manifest,
        cfg.users, cfg.drives, cfg.tat_api, cfg.to_api, cfg.recovery,
        cfg.mode, cfg.version,
    };
    u32 i;
    for (i = 0; i < ARRAY_SIZE(keys); i++) {
        if (!values[i][0]) {
            log_msg("ERROR", "boot config: missing required key '%s'", keys[i]);
            return 0;
        }
    }
    return 1;
}

void boot_config_load(void)
{
    char buf[BOOTCFG_MAX];
    int got;

    cfg_reset();
    got = cfg_read(BOOTCFG_PATH, buf, sizeof(buf) - 1);
    if (got > 0)
        cfg_set(cfg.source, sizeof(cfg.source), BOOTCFG_PATH);
    if (got <= 0) {
        got = cfg_read(BOOTCFG_MIRROR, buf, sizeof(buf) - 1);
        if (got > 0)
            cfg_set(cfg.source, sizeof(cfg.source), BOOTCFG_MIRROR);
    }
    if (got <= 0) {
        log_msg("ERROR", "%s is missing or unreadable", BOOTCFG_PATH);
        return;
    }
    buf[got] = '\0';
    cfg_parse(buf);
    if (!cfg_required_ok()) {
        log_msg("ERROR", "boot config %s is incomplete", cfg.source);
        return;
    }
    cfg.loaded = 1;
    if (cfg.warnings)
        log_msg("WARN", "boot config: %d unknown or malformed line(s) ignored",
                cfg.warnings);
    if (kstrcmp(cfg.version, KERNEL_VERSION) != 0)
        log_msg("WARN", "boot config version '%s' differs from kernel '%s'",
                cfg.version, KERNEL_VERSION);
    if (!cfg_present(cfg.kernel))
        log_msg("WARN", "boot config: kernel image %s is missing", cfg.kernel);
    if (!cfg_present(cfg.display))
        log_msg("WARN", "boot config: display component %s is missing", cfg.display);
    if (!cfg_present(cfg.tools))
        log_msg("WARN", "boot config: tool folder %s is missing", cfg.tools);
    if (!cfg_present(cfg.recovery))
        log_msg("WARN", "boot config: recovery component %s is missing", cfg.recovery);
    log_msg("OK", "boot config %s: shell=%s display=%s tools=%s recovery=%s",
            cfg.source, cfg.shell, cfg.display, cfg.tools, cfg.recovery);
}

int boot_config_loaded(void) { return cfg.loaded; }
const char *boot_config_path(void) { return cfg.source; }
const char *boot_config_bootstrap_path(void) { return BOOTCFG_PATH; }
const char *boot_config_version(void) { return cfg.version; }
const char *boot_config_kernel_path(void) { return cfg.kernel; }
const char *boot_config_shell_path(void) { return cfg.shell; }
const char *boot_config_display_path(void) { return cfg.display; }
const char *boot_config_tools_dir(void) { return cfg.tools; }
const char *boot_config_manifest_path(void) { return cfg.manifest; }
const char *boot_config_users_path(void) { return cfg.users; }
const char *boot_config_drives_path(void) { return cfg.drives; }
const char *boot_config_tat_api_path(void) { return cfg.tat_api; }
const char *boot_config_to_api_path(void) { return cfg.to_api; }
const char *boot_config_recovery_path(void) { return cfg.recovery; }
const char *boot_config_mode(void) { return cfg.mode; }
