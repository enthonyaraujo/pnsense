#define _POSIX_C_SOURCE 200809L

#include "backend.h"
#include "gpu-profile.h"

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PNSENSE_MOD_BASE "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi"
#define OPENSENSE_MOD_BASE "/sys/module/opensense/drivers/platform:acer-wmi/acer-wmi"
#define LINUWU_MOD_BASE "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi"
#define PLATFORM_DEV_BASE "/sys/bus/platform/devices/acer-wmi"
#define LEGACY_PROFILE "/sys/firmware/acpi/platform_profile"
#define LEGACY_CHOICES "/sys/firmware/acpi/platform_profile_choices"

typedef struct {
    unsigned int gpu;
    unsigned int memory;
} NvmlUtilization;

static char g_root[512] = "";
static char g_helper_path[512] = "";
static gboolean g_polkit_allowed = FALSE;

void sense_set_root(const char *root) {
    if (!root || !*root || !strcmp(root, "/")) {
        g_root[0] = '\0';
        return;
    }
    g_strlcpy(g_root, root, sizeof(g_root));
    size_t len = strlen(g_root);
    while (len > 1 && g_root[len - 1] == '/') {
        g_root[--len] = '\0';
    }
}

const char *sense_get_root(void) {
    return g_root[0] ? g_root : "/";
}

void sense_set_polkit_helper(const char *helper_path, gboolean allow) {
    g_polkit_allowed = allow;
    if (helper_path && *helper_path) {
        g_strlcpy(g_helper_path, helper_path, sizeof(g_helper_path));
    } else {
        g_helper_path[0] = '\0';
    }
}

gboolean sense_polkit_available(void) {
    if (!g_polkit_allowed || !g_helper_path[0])
        return FALSE;
    if (access(g_helper_path, X_OK) != 0)
        return FALSE;
    g_autofree char *pkexec = g_find_program_in_path("pkexec");
    return pkexec != NULL;
}

static char *sys_path(const char *abs_path) {
    if (!g_root[0])
        return g_strdup(abs_path);
    return g_strconcat(g_root, abs_path, NULL);
}

static char *read_text_raw(const char *path) {
    char *v = NULL;
    if (!path || !g_file_get_contents(path, &v, NULL, NULL))
        return NULL;
    return g_strstrip(v);
}

static char *read_sys_text(const char *abs_path) {
    g_autofree char *full = sys_path(abs_path);
    return read_text_raw(full);
}

static int parse_int_range(const char *text, int min_v, int max_v) {
    if (!text || !*text)
        return SENSE_UNKNOWN;
    char *end = NULL;
    errno = 0;
    gint64 x = g_ascii_strtoll(text, &end, 10);
    if (errno || end == text || *end != '\0' || x < min_v || x > max_v)
        return SENSE_UNKNOWN;
    return (int)x;
}

static int read_int_raw(const char *path) {
    g_autofree char *v = read_text_raw(path);
    return parse_int_range(v, 0, G_MAXINT);
}

static int read_int_signed_raw(const char *path, gboolean *ok) {
    g_autofree char *v = read_text_raw(path);
    if (ok)
        *ok = FALSE;
    if (!v || !*v)
        return 0;
    char *end = NULL;
    errno = 0;
    gint64 x = g_ascii_strtoll(v, &end, 10);
    if (errno || end == v || *end != '\0' || x < G_MININT || x > G_MAXINT)
        return 0;
    if (ok)
        *ok = TRUE;
    return (int)x;
}

static int in_dir_int(const char *dir, const char *name) {
    g_autofree char *p = g_build_filename(dir, name, NULL);
    return read_int_raw(p);
}

static gboolean sys_is_dir(const char *abs_path) {
    g_autofree char *full = sys_path(abs_path);
    return g_file_test(full, G_FILE_TEST_IS_DIR);
}

static gboolean path_writable(const char *path) {
    return path && access(path, W_OK) == 0;
}

/* An upgrade may leave the old module running until reboot. */
static char *driver_base_dir(void) {
    gboolean current = sys_is_dir("/sys/module/pnsense");
    gboolean previous = sys_is_dir("/sys/module/opensense");
    if (!current && !previous && !sys_is_dir("/sys/module/linuwu_sense"))
        return NULL;

    g_autofree char *p1 = sys_path(current ? PNSENSE_MOD_BASE : previous ? OPENSENSE_MOD_BASE : LINUWU_MOD_BASE);
    if (g_file_test(p1, G_FILE_TEST_IS_DIR))
        return g_steal_pointer(&p1);

    g_autofree char *p2 = sys_path(PLATFORM_DEV_BASE);
    if (g_file_test(p2, G_FILE_TEST_IS_DIR))
        return g_steal_pointer(&p2);

    return NULL;
}

static char *find_sense_dir(char *family_out, size_t family_sz) {
    if (family_out && family_sz > 0)
        family_out[0] = '\0';

    g_autofree char *base = driver_base_dir();
    if (!base)
        return NULL;

    const char *subdirs[] = {"nitro_sense", "predator_sense", NULL};
    for (int i = 0; subdirs[i]; i++) {
        char *dir = g_build_filename(base, subdirs[i], NULL);
        if (g_file_test(dir, G_FILE_TEST_IS_DIR)) {
            if (family_out && family_sz > 0)
                g_strlcpy(family_out, subdirs[i], family_sz);
            return dir;
        }
        g_free(dir);
    }
    return NULL;
}

gboolean sense_is_predator(void) {
    g_autofree char *vendor = read_sys_text("/sys/class/dmi/id/sys_vendor");
    if (vendor && *vendor && g_ascii_strncasecmp(vendor, "acer", 4) != 0)
        return FALSE;

    g_autofree char *product = read_sys_text("/sys/class/dmi/id/product_name");
    g_autofree char *family = read_sys_text("/sys/class/dmi/id/product_family");
    g_autofree char *identity = g_strjoin(" ", product ? product : "", family ? family : "", NULL);
    g_autofree char *lowercase = g_ascii_strdown(identity, -1);
    if (strstr(lowercase, "predator"))
        return TRUE;
    if (strstr(lowercase, "nitro"))
        return FALSE;

    char driver_family[32];
    g_autofree char *dir = find_sense_dir(driver_family, sizeof(driver_family));
    return dir && g_str_equal(driver_family, "predator_sense");
}

static char *sense_attribute_path(const char *name) {
    g_autofree char *dir = find_sense_dir(NULL, 0);
    if (!dir)
        return NULL;
    char *p = g_build_filename(dir, name, NULL);
    if (g_file_test(p, G_FILE_TEST_EXISTS))
        return p;
    g_free(p);
    return NULL;
}

static char *four_zone_attribute_path(const char *name) {
    g_autofree char *base = driver_base_dir();
    if (!base)
        return NULL;
    char *p = g_build_filename(base, "four_zoned_kb", name, NULL);
    if (g_file_test(p, G_FILE_TEST_EXISTS))
        return p;
    g_free(p);
    return NULL;
}

static char *turbo_state_path(void) {
    g_autofree char *base = driver_base_dir();
    if (!base)
        return NULL;
    char *p = g_build_filename(base, "turbo_sense", "turbo_state", NULL);
    if (g_file_test(p, G_FILE_TEST_EXISTS))
        return p;
    g_free(p);
    return NULL;
}

static gboolean write_via_polkit(const char *key, const char *value_trimmed, GError **error) {
    if (!sense_polkit_available())
        return FALSE;

    g_autofree char *pkexec = g_find_program_in_path("pkexec");
    if (!pkexec)
        return FALSE;

    char *argv[] = {
        pkexec,
        g_helper_path,
        "write",
        (char *)key,
        (char *)value_trimmed,
        NULL
    };

    g_autofree char *stdout_buf = NULL;
    g_autofree char *stderr_buf = NULL;
    int wait_status = 0;

    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL,
                      &stdout_buf, &stderr_buf, &wait_status, error)) {
        return FALSE;
    }

    if (!g_spawn_check_wait_status(wait_status, error)) {
        if (stderr_buf && *g_strstrip(stderr_buf)) {
            g_clear_error(error);
            g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_ACCES,
                        "Authorization or write failed: %s", stderr_buf);
        }
        return FALSE;
    }
    return TRUE;
}

static gboolean write_sysfs_value(const char *path, const char *polkit_key,
                                  const char *value, GError **error) {
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
                            "Hardware control attribute is unavailable on this system.");
        return FALSE;
    }
    if (geteuid() == 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_ACCES,
                            "Do not run PNSense as root.");
        return FALSE;
    }

    if (!path_writable(path)) {
        if (polkit_key && sense_polkit_available()) {
            g_autofree char *trimmed = g_strdup(value);
            g_strstrip(trimmed);
            return write_via_polkit(polkit_key, trimmed, error);
        }
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_ACCES,
                            "Permission denied. Configure PNSense Driver permissions or use Driver setup.");
        return FALSE;
    }

    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Cannot open control: %s", g_strerror(errno));
        return FALSE;
    }

    size_t len = strlen(value);
    ssize_t n;
    do {
        n = write(fd, value, len);
    } while (n < 0 && errno == EINTR);
    int saved = errno;
    close(fd);

    if (n != (ssize_t)len) {
        g_set_error(error, G_FILE_ERROR,
                    n < 0 ? g_file_error_from_errno(saved) : G_FILE_ERROR_FAILED,
                    "Write failed: %s", n < 0 ? g_strerror(saved) : "short write");
        return FALSE;
    }
    return TRUE;
}

/* --- Platform profile discovery (modern /sys/class/platform-profile + legacy ACPI) --- */

gboolean sense_find_platform_profile(char *profile_path, size_t profile_sz,
                                     char *choices_path, size_t choices_sz,
                                     gboolean *is_modern) {
    if (profile_path && profile_sz > 0)
        profile_path[0] = '\0';
    if (choices_path && choices_sz > 0)
        choices_path[0] = '\0';
    if (is_modern)
        *is_modern = FALSE;

    /* 1. Prefer modern kernel 6.14+ /sys/class/platform-profile/platform-profile-* */
    g_autofree char *class_dir = sys_path("/sys/class/platform-profile");
    GDir *dir = g_dir_open(class_dir, 0, NULL);
    if (dir) {
        g_autofree char *fallback_prof = NULL;
        g_autofree char *fallback_choices = NULL;
        const char *entry;
        while ((entry = g_dir_read_name(dir)) != NULL) {
            g_autofree char *dev_dir = g_build_filename(class_dir, entry, NULL);
            g_autofree char *p_file = g_build_filename(dev_dir, "profile", NULL);
            g_autofree char *c_file = g_build_filename(dev_dir, "choices", NULL);
            g_autofree char *n_file = g_build_filename(dev_dir, "name", NULL);

            if (!g_file_test(p_file, G_FILE_TEST_EXISTS) ||
                !g_file_test(c_file, G_FILE_TEST_EXISTS))
                continue;

            g_autofree char *name = read_text_raw(n_file);
            if (name && (!strcmp(name, "acer-wmi") || !strcmp(name, "pnsense") || !strcmp(name, "opensense") || !strcmp(name, "linuwu_sense"))) {
                if (profile_path)
                    g_strlcpy(profile_path, p_file, profile_sz);
                if (choices_path)
                    g_strlcpy(choices_path, c_file, choices_sz);
                if (is_modern)
                    *is_modern = TRUE;
                g_dir_close(dir);
                return TRUE;
            }
            if (!fallback_prof) {
                fallback_prof = g_steal_pointer(&p_file);
                fallback_choices = g_steal_pointer(&c_file);
            }
        }
        g_dir_close(dir);

        if (fallback_prof && fallback_choices) {
            if (profile_path)
                g_strlcpy(profile_path, fallback_prof, profile_sz);
            if (choices_path)
                g_strlcpy(choices_path, fallback_choices, choices_sz);
            if (is_modern)
                *is_modern = TRUE;
            return TRUE;
        }
    }

    /* 2. Fallback to legacy /sys/firmware/acpi/platform_profile */
    g_autofree char *lp = sys_path(LEGACY_PROFILE);
    g_autofree char *lc = sys_path(LEGACY_CHOICES);
    if (g_file_test(lp, G_FILE_TEST_EXISTS) && g_file_test(lc, G_FILE_TEST_EXISTS)) {
        if (profile_path)
            g_strlcpy(profile_path, lp, profile_sz);
        if (choices_path)
            g_strlcpy(choices_path, lc, choices_sz);
        if (is_modern)
            *is_modern = FALSE;
        return TRUE;
    }

    return FALSE;
}

gboolean sense_profile_allowed_on_power(const char *profile, int ac_online) {
    if (!profile || !*profile)
        return FALSE;
    if (ac_online == 0) {
        /* Linuwu-Sense blocks quiet, balanced-performance, performance on battery */
        if (!strcmp(profile, "performance") ||
            !strcmp(profile, "balanced-performance") ||
            !strcmp(profile, "quiet")) {
            return FALSE;
        }
    }
    return TRUE;
}

/* --- Fan control --- */

gboolean sense_parse_fans(const char *v, int *cpu, int *gpu) {
    if (!v)
        return FALSE;
    char *end = NULL;
    errno = 0;
    gint64 a = g_ascii_strtoll(v, &end, 10);
    if (errno || end == v || *end != ',' || a < 0 || a > 100)
        return FALSE;
    const char *start = end + 1;
    errno = 0;
    gint64 b = g_ascii_strtoll(start, &end, 10);
    if (errno || end == start || b < 0 || b > 100)
        return FALSE;
    while (g_ascii_isspace(*end))
        end++;
    if (*end)
        return FALSE;
    if (cpu)
        *cpu = (int)a;
    if (gpu)
        *gpu = (int)b;
    return TRUE;
}

gboolean sense_valid_fan(int v) {
    return v == 0 || (v >= 50 && v <= 100);
}

SenseFanMode sense_classify_fan_mode(int cpu, int gpu) {
    if (cpu < 0 || gpu < 0)
        return SENSE_FAN_MODE_UNKNOWN;
    if (cpu == 0 && gpu == 0)
        return SENSE_FAN_MODE_AUTO;
    if (cpu == 100 && gpu == 100)
        return SENSE_FAN_MODE_MAX;
    return SENSE_FAN_MODE_CUSTOM;
}

gboolean sense_set_fans(int cpu, int gpu, GError **error) {
    if (!sense_valid_fan(cpu) || !sense_valid_fan(gpu)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Invalid fan speed. Use Auto (0) or 50–100%.");
        return FALSE;
    }

    g_autofree char *p = sense_attribute_path("fan_speed");
    g_autofree char *v = g_strdup_printf("%d,%d\n", cpu, gpu);
    if (!write_sysfs_value(p, "fan_speed", v, error))
        return FALSE;

    g_autofree char *actual = read_text_raw(p);
    int a = -1, b = -1;
    if (!sense_parse_fans(actual, &a, &b) || a != cpu || b != gpu) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                            "Fan setting was not confirmed by the driver.");
        return FALSE;
    }
    return TRUE;
}

int sense_read_ac_online(void) {
    g_autofree char *ps_dir = sys_path("/sys/class/power_supply");
    GDir *dir = g_dir_open(ps_dir, 0, NULL);
    if (!dir)
        return SENSE_UNKNOWN;
    int ac = SENSE_UNKNOWN;
    const char *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        g_autofree char *p = g_build_filename(ps_dir, entry, NULL);
        g_autofree char *tp = g_build_filename(p, "type", NULL);
        g_autofree char *t = read_text_raw(tp);
        if (!t)
            continue;
        if (!strcmp(t, "Mains") || !strcmp(t, "USB_C") || !strcmp(t, "USB_PD")) {
            int n = in_dir_int(p, "online");
            if (n == 0 || n == 1)
                ac = MAX(ac, n);
        }
    }
    g_dir_close(dir);
    return ac;
}

char *sense_power_plans_config_path(void) {
    const char *override = g_getenv("PNSENSE_CONFIG_DIR");
    const char *base = (override && *override) ? override : g_get_user_config_dir();
    g_autofree char *dir = g_build_filename(base, "pnsense", NULL);
    char *dest = g_build_filename(dir, "power_plans.ini", NULL);
    if (!g_file_test(dest, G_FILE_TEST_EXISTS)) {
        g_autofree char *old = g_build_filename(base, "opensense", "power_plans.ini", NULL);
        if (g_file_test(old, G_FILE_TEST_IS_REGULAR) && g_mkdir_with_parents(dir, 0700) == 0) {
            g_autoptr(GFile) src = g_file_new_for_path(old);
            g_autoptr(GFile) dst = g_file_new_for_path(dest);
            /* No overwrite, including concurrent startup of the UI and daemon. */
            g_file_copy(src, dst, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL);
        }
    }
    return dest;
}

guint64 sense_load_power_plans(char *ac_profile, size_t ac_sz,
                               char *battery_profile, size_t bat_sz) {
    if (ac_profile && ac_sz > 0)
        ac_profile[0] = '\0';
    if (battery_profile && bat_sz > 0)
        battery_profile[0] = '\0';

    g_autofree char *path = sense_power_plans_config_path();
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        if (ac_profile && ac_sz > 0) {
            g_autofree char *v = g_key_file_get_string(kf, "power_plans", "ac", NULL);
            if (v)
                g_strlcpy(ac_profile, g_strstrip(v), ac_sz);
        }
        if (battery_profile && bat_sz > 0) {
            g_autofree char *v = g_key_file_get_string(kf, "power_plans", "battery", NULL);
            if (v)
                g_strlcpy(battery_profile, g_strstrip(v), bat_sz);
        }
    }
    guint64 request = g_key_file_get_uint64(kf, "power_plans", "linux_performance_request", NULL);
    g_key_file_free(kf);
    return request;
}

gboolean sense_save_power_plan(gboolean is_ac, const char *profile, GError **error) {
    if (!profile || !*profile) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Invalid profile name.");
        return FALSE;
    }
    if (!is_ac && !sense_profile_allowed_on_power(profile, 0)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Selected profile is not supported on battery.");
        return FALSE;
    }

    g_autofree char *path = sense_power_plans_config_path();
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0755) != 0) {
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
                    "Failed to create config directory: %s", g_strerror(errno));
        return FALSE;
    }

    GKeyFile *kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_string(kf, "power_plans", is_ac ? "ac" : "battery", profile);
    /* Only an explicit AC plan selection requests desktop Performance.
     * Older plans and writes to fan presets must not trigger a new hold. */
    if (is_ac) {
        if (g_str_equal(profile, "balanced-performance"))
            g_key_file_set_uint64(kf, "power_plans", "linux_performance_request", g_get_real_time());
        else
            g_key_file_remove_key(kf, "power_plans", "linux_performance_request", NULL);
    }
    gboolean ok = g_key_file_save_to_file(kf, path, error);
    g_key_file_free(kf);
    return ok;
}

/* Match the actual source and PNSense Driver profile, never the inactive
 * tab or a stale saved preference. Quiet/Eco already select Auto in the
 * driver. Turbo is distinct from the Nitro Performance mode. */
static gboolean fan_plan_active(int ac, const char *profile) {
    if ((ac != 0 && ac != 1) || sense_read_ac_online() != ac)
        return FALSE;
    GpuMode mode = gpu_read_mode(sense_get_root(), ac);
    if (!((mode == GPU_BALANCED && !g_strcmp0(profile, "balanced")) ||
          (mode == GPU_PERFORMANCE && !g_strcmp0(profile, "balanced-performance"))))
        return FALSE;
    g_autofree char *board = gpu_find_board(sense_get_root());
    return board != NULL;
}

gboolean sense_save_fan_plan(int ac, const char *profile, int cpu, int gpu, GError **error) {
    if (!fan_plan_active(ac, profile))
        return TRUE;
    g_autofree char *attr = sense_attribute_path("fan_speed");
    g_autofree char *value = attr ? read_text_raw(attr) : NULL;
    int a, b;
    if (!sense_valid_fan(cpu) || !sense_valid_fan(gpu) ||
        !sense_parse_fans(value, &a, &b) || a != cpu || b != gpu) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Fan settings changed before saving.");
        return FALSE;
    }
    g_autofree char *path = sense_power_plans_config_path();
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "Cannot create fan plan directory.");
        return FALSE;
    }
    g_autoptr(GKeyFile) plans = g_key_file_new();
    if (g_file_test(path, G_FILE_TEST_EXISTS) &&
        !g_key_file_load_from_file(plans, path, G_KEY_FILE_KEEP_COMMENTS, error))
        return FALSE;
    g_key_file_set_string(plans, ac ? "fans_ac" : "fans_battery", profile, value);
    return g_key_file_save_to_file(plans, path, error);
}

gboolean sense_apply_fan_plan(int ac, const char *profile, gboolean background, GError **error) {
    if (!fan_plan_active(ac, profile))
        return TRUE;
    g_autofree char *attr = sense_attribute_path("fan_speed");
    if (!attr || (background && !path_writable(attr)))
        return TRUE;
    g_autofree char *path = sense_power_plans_config_path();
    g_autoptr(GKeyFile) plans = g_key_file_new();
    if (g_file_test(path, G_FILE_TEST_EXISTS) &&
        !g_key_file_load_from_file(plans, path, G_KEY_FILE_NONE, error))
        return FALSE;
    g_autofree char *pair = g_key_file_get_string(plans, ac ? "fans_ac" : "fans_battery", profile, NULL);
    int cpu = 0, gpu = 0, a, b;
    if (pair && (!sense_parse_fans(pair, &cpu, &gpu) ||
                 !sense_valid_fan(cpu) || !sense_valid_fan(gpu))) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "Invalid saved fan settings.");
        return FALSE;
    }
    g_autofree char *current = read_text_raw(attr);
    if (sense_parse_fans(current, &a, &b) && a == cpu && b == gpu)
        return TRUE;
    /* Auto lets the firmware follow temperature and its own profile curve.
     * Never synthesize fixed percentages or continuously overwrite manual input. */
    if (!fan_plan_active(ac, profile))
        return TRUE;
    return sense_set_fans(cpu, gpu, error);
}

/* Restore the firmware plan at login/resume or on a power source
 * change. Desktop profile ownership stays in the session daemon. */
void sense_apply_saved_power_plan(int *last_ac, gboolean force_check) {
    int ac = sense_read_ac_online();
    if ((ac != 0 && ac != 1) || (!force_check && ac == *last_ac))
        return;
    *last_ac = ac;

    char mains[64], battery[64];
    sense_load_power_plans(mains, sizeof(mains), battery, sizeof(battery));
    const char *target = ac == 1 ? mains : battery;
    if (!sense_profile_allowed_on_power(target, ac))
        return;

    /* The background service must never prompt for authorization. */
    char path[512];
    if (!sense_find_platform_profile(path, sizeof(path), NULL, 0, NULL) ||
        access(path, W_OK) != 0)
        return;
    g_autofree char *current = read_text_raw(path);
    if (g_strcmp0(current, target) != 0 && !sense_set_profile(target, NULL))
        return;
    g_autoptr(GError) error = NULL;
    if (!sense_apply_fan_plan(ac, target, TRUE, &error))
        g_message("Fan plan not confirmed: %s", error->message);
}

gboolean sense_set_profile(const char *profile, GError **error) {
    char prof_path[512], choices_path[512];
    if (!sense_find_platform_profile(prof_path, sizeof(prof_path),
                                     choices_path, sizeof(choices_path), NULL)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
                            "Platform profile interface is unavailable.");
        return FALSE;
    }

    g_autofree char *v = read_text_raw(choices_path);
    g_auto(GStrv) tokens = g_strsplit_set(v ? v : "", " \t\n", -1);
    if (!profile || !*profile || !g_strv_contains((const gchar *const *)tokens, profile)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Unsupported thermal profile for this firmware.");
        return FALSE;
    }

    int ac = sense_read_ac_online();
    if (!sense_profile_allowed_on_power(profile, ac)) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                    "Profile '%s' requires AC power (on battery only low-power and balanced are supported).",
                    profile);
        return FALSE;
    }

    g_autofree char *input = g_strconcat(profile, "\n", NULL);
    if (!write_sysfs_value(prof_path, "platform_profile", input, error))
        return FALSE;

    g_autofree char *actual = read_text_raw(prof_path);
    if (g_strcmp0(actual, profile) != 0) {
        /* Allow a delayed WMI readback without resending a hardware command. */
        g_usleep(30 * 1000);
        g_free(actual);
        actual = read_text_raw(prof_path);
    }
    if (g_strcmp0(actual, profile) != 0) {
        g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                    "Profile '%s' was not confirmed by kernel (active: %s).",
                    profile, actual ? actual : "unknown");
        return FALSE;
    }
    return TRUE;
}

/* --- Hardware options --- */

static gboolean allowed_standard_option(const char *name) {
    return name && (!strcmp(name, "battery_limiter") ||
                    !strcmp(name, "backlight_timeout") ||
                    !strcmp(name, "usb_charging") ||
                    !strcmp(name, "boot_animation_sound") ||
                    !strcmp(name, "lcd_override"));
}

static gboolean allowed_read_option(const char *name) {
    return allowed_standard_option(name) || (name && !strcmp(name, "battery_calibration"));
}

int sense_get_option(const char *name) {
    if (!allowed_read_option(name))
        return SENSE_UNKNOWN;
    g_autofree char *p = sense_attribute_path(name);
    if (!p)
        return SENSE_UNKNOWN;
    return read_int_raw(p);
}

gboolean sense_option_exists(const char *name) {
    if (!allowed_read_option(name))
        return FALSE;
    g_autofree char *p = sense_attribute_path(name);
    return p != NULL;
}

gboolean sense_option_writable(const char *name) {
    if (!allowed_read_option(name))
        return FALSE;
    g_autofree char *p = sense_attribute_path(name);
    return path_writable(p);
}

gboolean sense_set_option(const char *name, int value, GError **error) {
    if (!allowed_standard_option(name)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Invalid or confirmation-required hardware setting.");
        return FALSE;
    }

    gboolean valid = !strcmp(name, "usb_charging")
                         ? (value == 0 || value == 10 || value == 20 || value == 30)
                         : (value == 0 || value == 1);
    if (!valid) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Invalid setting value.");
        return FALSE;
    }

    g_autofree char *p = sense_attribute_path(name);
    g_autofree char *v = g_strdup_printf("%d\n", value);
    if (!write_sysfs_value(p, name, v, error))
        return FALSE;

    int confirmed = sense_get_option(name);
    if (confirmed != value) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                            "Setting change was not confirmed by the driver.");
        return FALSE;
    }
    return TRUE;
}

gboolean sense_set_battery_calibration(gboolean start, gboolean confirmed, GError **error) {
    if (start && !confirmed) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Battery calibration requires explicit user confirmation.");
        return FALSE;
    }
    if (start && sense_read_ac_online() == 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Connect AC power before starting battery calibration.");
        return FALSE;
    }

    int val = start ? 1 : 0;
    g_autofree char *p = sense_attribute_path("battery_calibration");
    g_autofree char *v = g_strdup_printf("%d\n", val);
    if (!write_sysfs_value(p, "battery_calibration", v, error))
        return FALSE;

    if (sense_get_option("battery_calibration") != val) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                            "Battery calibration state was not confirmed by the driver.");
        return FALSE;
    }
    return TRUE;
}

/* --- Four-zone RGB keyboard --- */

gboolean sense_valid_four_zone_rgb(const SenseFourZoneRgb *cfg) {
    if (!cfg)
        return FALSE;
    if (cfg->mode < 0 || cfg->mode > 7)
        return FALSE;
    if (cfg->speed < 0 || cfg->speed > 9)
        return FALSE;
    if (cfg->brightness < 0 || cfg->brightness > 100)
        return FALSE;
    if (cfg->direction < 0 || cfg->direction > 2)
        return FALSE;
    if ((cfg->mode == 3 || cfg->mode == 4) && cfg->direction == 0)
        return FALSE;
    if (cfg->red < 0 || cfg->red > 255 ||
        cfg->green < 0 || cfg->green > 255 ||
        cfg->blue < 0 || cfg->blue > 255)
        return FALSE;
    return TRUE;
}

gboolean sense_parse_four_zone_rgb(const char *value, SenseFourZoneRgb *out) {
    if (!value || !out)
        return FALSE;
    g_autofree char *copy = g_strdup(value);
    g_strstrip(copy);
    g_auto(GStrv) parts = g_strsplit(copy, ",", -1);
    if (g_strv_length(parts) != 7)
        return FALSE;

    int vals[7];
    for (int i = 0; i < 7; i++) {
        vals[i] = parse_int_range(parts[i], 0, 255);
        if (vals[i] == SENSE_UNKNOWN)
            return FALSE;
    }
    SenseFourZoneRgb tmp = {
        .mode = vals[0],
        .speed = vals[1],
        .brightness = vals[2],
        .direction = vals[3],
        .red = vals[4],
        .green = vals[5],
        .blue = vals[6],
    };
    if (tmp.mode > 7 || tmp.speed > 9 || tmp.brightness > 100 || tmp.direction > 2)
        return FALSE;
    *out = tmp;
    return TRUE;
}

gboolean sense_get_four_zone_rgb(SenseFourZoneRgb *out) {
    g_autofree char *p = four_zone_attribute_path("four_zone_mode");
    if (!p)
        return FALSE;
    g_autofree char *v = read_text_raw(p);
    return sense_parse_four_zone_rgb(v, out);
}

gboolean sense_set_four_zone_rgb(const SenseFourZoneRgb *cfg, GError **error) {
    if (!sense_valid_four_zone_rgb(cfg)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Invalid four-zone RGB parameters.");
        return FALSE;
    }
    g_autofree char *p = four_zone_attribute_path("four_zone_mode");
    g_autofree char *v = g_strdup_printf("%d,%d,%d,%d,%d,%d,%d\n",
                                         cfg->mode, cfg->speed, cfg->brightness,
                                         cfg->direction, cfg->red, cfg->green, cfg->blue);
    return write_sysfs_value(p, "four_zone_mode", v, error);
}

static gboolean valid_hex6(const char *s) {
    if (!s || strlen(s) != 6)
        return FALSE;
    for (int i = 0; i < 6; i++) {
        if (!g_ascii_isxdigit(s[i]))
            return FALSE;
    }
    return TRUE;
}

gboolean sense_valid_per_zone_rgb(const SensePerZoneRgb *cfg) {
    if (!cfg)
        return FALSE;
    if (cfg->brightness < 0 || cfg->brightness > 100)
        return FALSE;
    for (int i = 0; i < 4; i++) {
        if (!valid_hex6(cfg->zone[i]))
            return FALSE;
    }
    return TRUE;
}

gboolean sense_parse_per_zone_rgb(const char *value, SensePerZoneRgb *out) {
    if (!value || !out)
        return FALSE;
    g_autofree char *copy = g_strdup(value);
    g_strstrip(copy);
    g_auto(GStrv) parts = g_strsplit(copy, ",", -1);
    if (g_strv_length(parts) != 5)
        return FALSE;

    SensePerZoneRgb tmp;
    memset(&tmp, 0, sizeof(tmp));
    for (int i = 0; i < 4; i++) {
        if (!valid_hex6(parts[i]))
            return FALSE;
        for (int j = 0; j < 6; j++)
            tmp.zone[i][j] = (char)g_ascii_tolower(parts[i][j]);
        tmp.zone[i][6] = '\0';
    }
    tmp.brightness = parse_int_range(parts[4], 0, 100);
    if (tmp.brightness == SENSE_UNKNOWN)
        return FALSE;
    *out = tmp;
    return TRUE;
}

gboolean sense_get_per_zone_rgb(SensePerZoneRgb *out) {
    g_autofree char *p = four_zone_attribute_path("per_zone_mode");
    if (!p)
        return FALSE;
    g_autofree char *v = read_text_raw(p);
    return sense_parse_per_zone_rgb(v, out);
}

gboolean sense_set_per_zone_rgb(const SensePerZoneRgb *cfg, GError **error) {
    if (!sense_valid_per_zone_rgb(cfg)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                            "Invalid per-zone RGB colors or brightness.");
        return FALSE;
    }
    g_autofree char *p = four_zone_attribute_path("per_zone_mode");
    g_autofree char *v = g_strdup_printf("%s,%s,%s,%s,%d\n",
                                         cfg->zone[0], cfg->zone[1],
                                         cfg->zone[2], cfg->zone[3],
                                         cfg->brightness);
    return write_sysfs_value(p, "per_zone_mode", v, error);
}

gboolean sense_detect_enek5130_hid(void) {
    g_autofree char *hid_dir = sys_path("/sys/class/hidraw");
    GDir *dir = g_dir_open(hid_dir, 0, NULL);
    if (!dir)
        return FALSE;
    gboolean found = FALSE;
    const char *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        g_autofree char *uevent = g_build_filename(hid_dir, entry, "device", "uevent", NULL);
        g_autofree char *txt = read_text_raw(uevent);
        if (txt && strstr(txt, "ENEK5130")) {
            found = TRUE;
            break;
        }
    }
    g_dir_close(dir);
    return found;
}

/* --- CPU telemetry --- */

static void read_cpu_name(SenseBackend *b, char *out, size_t sz) {
    if (b->cached_cpu_name[0]) {
        g_strlcpy(out, b->cached_cpu_name, sz);
        return;
    }
    g_autofree char *cpuinfo = read_sys_text("/proc/cpuinfo");
    if (cpuinfo) {
        g_auto(GStrv) lines = g_strsplit(cpuinfo, "\n", -1);
        for (int i = 0; lines[i]; i++) {
            if (g_str_has_prefix(lines[i], "model name")) {
                const char *colon = strchr(lines[i], ':');
                if (colon) {
                    g_autofree char *trimmed = g_strstrip(g_strdup(colon + 1));
                    g_strlcpy(b->cached_cpu_name, trimmed, sizeof(b->cached_cpu_name));
                    break;
                }
            }
        }
    }
    if (!b->cached_cpu_name[0])
        g_strlcpy(b->cached_cpu_name, "Unknown CPU", sizeof(b->cached_cpu_name));
    g_strlcpy(out, b->cached_cpu_name, sz);
}

static void read_cpu_load(SenseBackend *b, SenseSample *s) {
    g_autofree char *v = read_sys_text("/proc/stat");
    unsigned long long u = 0, n = 0, sy = 0, id = 0, wa = 0, irq = 0, soft = 0, st = 0;
    if (!v || sscanf(v, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                     &u, &n, &sy, &id, &wa, &irq, &soft, &st) != 8) {
        return;
    }
    guint64 idle = id + wa;
    guint64 total = u + n + sy + idle + irq + soft + st;
    if (b->have_cpu && total > b->total && idle >= b->idle &&
        (idle - b->idle) <= (total - b->total)) {
        double pct = 100.0 * (1.0 - (double)(idle - b->idle) / (double)(total - b->total));
        s->load[0] = (int)CLAMP((int)(pct + 0.5), 0, 100);
    }
    b->total = total;
    b->idle = idle;
    b->have_cpu = TRUE;
}

static int read_cpu_freq_mhz(void) {
    g_autofree char *cpu_dir = sys_path("/sys/devices/system/cpu");
    GDir *dir = g_dir_open(cpu_dir, 0, NULL);
    if (!dir)
        return SENSE_UNKNOWN;

    guint64 sum_khz = 0;
    guint count = 0;
    const char *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_prefix(entry, "cpu") || !g_ascii_isdigit(entry[3]))
            continue;
        g_autofree char *fp = g_build_filename(cpu_dir, entry, "cpufreq", "scaling_cur_freq", NULL);
        int khz = read_int_raw(fp);
        if (khz > 0) {
            sum_khz += (guint64)khz;
            count++;
        }
    }
    g_dir_close(dir);
    return count > 0 ? (int)((sum_khz / count) / 1000) : SENSE_UNKNOWN;
}

/* --- Dynamic hwmon discovery --- */

static void read_hwmon(SenseSample *s) {
    g_autofree char *hw_dir = sys_path("/sys/class/hwmon");
    GDir *dir = g_dir_open(hw_dir, 0, NULL);
    if (!dir)
        return;

    int cpu_coretemp = SENSE_UNKNOWN;
    int cpu_acpitz = SENSE_UNKNOWN;
    int gpu_hwmon_temp = SENSE_UNKNOWN;
    const char *entry;

    while ((entry = g_dir_read_name(dir)) != NULL) {
        g_autofree char *p = g_build_filename(hw_dir, entry, NULL);
        g_autofree char *np = g_build_filename(p, "name", NULL);
        g_autofree char *name = read_text_raw(np);
        if (!name)
            continue;

        if (!strcmp(name, "acer")) {
            int f1 = in_dir_int(p, "fan1_input");
            int f2 = in_dir_int(p, "fan2_input");
            if (f1 >= 0 && f1 <= 15000)
                s->rpm[0] = f1;
            if (f2 >= 0 && f2 <= 15000)
                s->rpm[1] = f2;
            for (int i = 0; i < 2; i++) {
                int t = in_dir_int(p, i ? "temp2_input" : "temp1_input");
                if (t > 0 && t <= 150000)
                    s->temp[i] = t / 1000;
            }
        } else if (!strcmp(name, "coretemp") || !strcmp(name, "k10temp") || !strcmp(name, "zenpower")) {
            /* Scan dynamically without fixed channel assumptions */
            GDir *hdir = g_dir_open(p, 0, NULL);
            if (!hdir)
                continue;
            int max_core_temp = SENSE_UNKNOWN;
            const char *fentry;
            while ((fentry = g_dir_read_name(hdir)) != NULL) {
                if (!g_str_has_prefix(fentry, "temp") || !g_str_has_suffix(fentry, "_input"))
                    continue;
                int t = in_dir_int(p, fentry);
                if (t <= 0 || t > 150000)
                    continue;
                int tc = t / 1000;
                max_core_temp = MAX(max_core_temp, tc);

                /* Check matching _label */
                size_t prefix_len = strlen(fentry) - strlen("_input");
                g_autofree char *label_name = g_strdup_printf("%.*s_label", (int)prefix_len, fentry);
                g_autofree char *lp = g_build_filename(p, label_name, NULL);
                g_autofree char *label = read_text_raw(lp);
                if (label && (g_str_has_prefix(label, "Package id") ||
                              !strcmp(label, "Tctl") || !strcmp(label, "Tdie"))) {
                    cpu_coretemp = MAX(cpu_coretemp, tc);
                }
            }
            g_dir_close(hdir);
            if (cpu_coretemp < 0 && max_core_temp >= 0)
                cpu_coretemp = max_core_temp;
        } else if (!strcmp(name, "acpitz")) {
            int t = in_dir_int(p, "temp1_input");
            if (t > 0 && t <= 150000)
                cpu_acpitz = t / 1000;
        } else if (!strcmp(name, "amdgpu") || !strcmp(name, "nouveau")) {
            int t = in_dir_int(p, "temp1_input");
            if (t > 0 && t <= 150000)
                gpu_hwmon_temp = t / 1000;
        }
    }
    g_dir_close(dir);

    /* Prefer coretemp/k10temp if acer hwmon didn't report CPU temp */
    if (s->temp[0] < 0)
        s->temp[0] = (cpu_coretemp >= 0) ? cpu_coretemp : cpu_acpitz;
    if (s->temp[1] < 0 && gpu_hwmon_temp >= 0)
        s->temp[1] = gpu_hwmon_temp;
}

/* --- Power supply & battery --- */

static void read_power_supply(SenseSample *s) {
    g_autofree char *ps_dir = sys_path("/sys/class/power_supply");
    GDir *dir = g_dir_open(ps_dir, 0, NULL);
    if (!dir)
        return;

    const char *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        g_autofree char *p = g_build_filename(ps_dir, entry, NULL);
        g_autofree char *tp = g_build_filename(p, "type", NULL);
        g_autofree char *t = read_text_raw(tp);
        if (!t)
            continue;

        if (!strcmp(t, "Mains") || !strcmp(t, "USB_C") || !strcmp(t, "USB_PD")) {
            int n = in_dir_int(p, "online");
            if (n == 0 || n == 1)
                s->ac = MAX(s->ac, n);
        } else if (!strcmp(t, "Battery")) {
            int cap = in_dir_int(p, "capacity");
            if (cap >= 0 && cap <= 100)
                s->battery = cap;

            g_autofree char *sp = g_build_filename(p, "status", NULL);
            g_autofree char *st = read_text_raw(sp);
            if (st)
                g_strlcpy(s->battery_status, st, sizeof(s->battery_status));

            g_autofree char *mp = g_build_filename(p, "model_name", NULL);
            g_autofree char *mn = read_text_raw(mp);
            if (mn)
                g_strlcpy(s->battery_model, mn, sizeof(s->battery_model));

            int cycles = in_dir_int(p, "cycle_count");
            if (cycles >= 0)
                s->battery_cycles = cycles;

            int v_uv = in_dir_int(p, "voltage_now");
            if (v_uv > 0)
                s->battery_voltage_mv = v_uv / 1000;

            int full = in_dir_int(p, "charge_full");
            int design = in_dir_int(p, "charge_full_design");
            if (full <= 0 || design <= 0) {
                full = in_dir_int(p, "energy_full");
                design = in_dir_int(p, "energy_full_design");
            }
            if (full > 0 && design > 0) {
                int health = (int)(((gint64)full * 100) / design);
                s->battery_health = CLAMP(health, 0, 100);
            }
        }
    }
    g_dir_close(dir);
}

/* --- GPU discovery & zero-wake NVIDIA NVML --- */

static void scan_drm_gpus(SenseBackend *b, SenseSample *s) {
    g_autofree char *drm_dir = sys_path("/sys/class/drm");
    GDir *dir = g_dir_open(drm_dir, 0, NULL);
    if (!dir)
        return;

    const char *entry;
    while ((entry = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_prefix(entry, "card") || strchr(entry, '-') != NULL)
            continue;

        g_autofree char *card_path = g_build_filename(drm_dir, entry, NULL);
        g_autofree char *dev_path = g_build_filename(card_path, "device", NULL);
        g_autofree char *vp = g_build_filename(dev_path, "vendor", NULL);
        g_autofree char *vendor = read_text_raw(vp);
        if (!vendor)
            continue;

        if (!g_ascii_strcasecmp(vendor, "0x8086")) {
            s->has_igpu = TRUE;
            if (!b->cached_igpu_name[0]) {
                g_autofree char *dp = g_build_filename(dev_path, "device", NULL);
                g_autofree char *did = read_text_raw(dp);
                g_snprintf(b->cached_igpu_name, sizeof(b->cached_igpu_name),
                           "Intel Integrated Graphics (%s)", did ? did : "iGPU");
            }
            g_strlcpy(s->igpu_name, b->cached_igpu_name, sizeof(s->igpu_name));

            /* Read Intel iGPU current frequency */
            g_autofree char *f1 = g_build_filename(card_path, "gt_cur_freq_mhz", NULL);
            int freq = read_int_raw(f1);
            if (freq < 0) {
                g_autofree char *f2 = g_build_filename(card_path, "gt", "gt0", "rps_cur_freq_mhz", NULL);
                freq = read_int_raw(f2);
            }
            if (freq >= 0)
                s->igpu_freq_mhz = freq;
        } else if (!g_ascii_strcasecmp(vendor, "0x10de")) {
            s->has_dgpu = TRUE;
            g_autofree char *pm = g_build_filename(dev_path, "power", "runtime_status", NULL);
            if (!b->nvidia_pci_pm_path[0])
                g_strlcpy(b->nvidia_pci_pm_path, pm, sizeof(b->nvidia_pci_pm_path));

            g_autofree char *pm_state = read_text_raw(pm);
            if (pm_state) {
                if (!strcmp(pm_state, "suspended"))
                    s->dgpu_power_state = SENSE_GPU_POWER_SUSPENDED;
                else if (!strcmp(pm_state, "active"))
                    s->dgpu_power_state = SENSE_GPU_POWER_ACTIVE;
                else
                    s->dgpu_power_state = SENSE_GPU_POWER_UNKNOWN;
            } else {
                s->dgpu_power_state = SENSE_GPU_POWER_ACTIVE;
            }

            if (!b->cached_dgpu_name[0]) {
                g_autofree char *dp = g_build_filename(dev_path, "device", NULL);
                g_autofree char *did = read_text_raw(dp);
                g_snprintf(b->cached_dgpu_name, sizeof(b->cached_dgpu_name),
                           "NVIDIA GPU (%s)", did ? did : "dGPU");
            }
            g_strlcpy(s->dgpu_name, b->cached_dgpu_name, sizeof(s->dgpu_name));
        } else if (!g_ascii_strcasecmp(vendor, "0x1002")) {
            s->has_dgpu = TRUE;
            g_autofree char *pm = g_build_filename(dev_path, "power", "runtime_status", NULL);
            g_autofree char *pm_state = read_text_raw(pm);
            if (pm_state && !strcmp(pm_state, "suspended"))
                s->dgpu_power_state = SENSE_GPU_POWER_SUSPENDED;
            else
                s->dgpu_power_state = SENSE_GPU_POWER_ACTIVE;
            if (!b->cached_dgpu_name[0])
                g_strlcpy(b->cached_dgpu_name, "AMD Radeon GPU", sizeof(b->cached_dgpu_name));
            g_strlcpy(s->dgpu_name, b->cached_dgpu_name, sizeof(s->dgpu_name));
            int busy = in_dir_int(dev_path, "gpu_busy_percent");
            if (busy >= 0 && busy <= 100)
                s->load[1] = busy;
        }
    }
    g_dir_close(dir);
    b->pci_scanned = TRUE;
}

static gboolean nvml_ensure_loaded(SenseBackend *b) {
    if (b->nv_initialized && b->nvdevice)
        return TRUE;
    if (b->nv_load_failed)
        return FALSE;
    /* Never dlopen real NVML when testing against a mock sysfs root */
    if (g_root[0])
        return FALSE;

    b->nvlib = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!b->nvlib) {
        b->nv_load_failed = TRUE;
        return FALSE;
    }

    void *sym;
    sym = dlsym(b->nvlib, "nvmlInit_v2");
    memcpy(&b->nv_init, &sym, sizeof(b->nv_init));
    sym = dlsym(b->nvlib, "nvmlShutdown");
    memcpy(&b->nv_shutdown, &sym, sizeof(b->nv_shutdown));
    sym = dlsym(b->nvlib, "nvmlDeviceGetHandleByIndex_v2");
    memcpy(&b->nv_handle_by_index, &sym, sizeof(b->nv_handle_by_index));
    sym = dlsym(b->nvlib, "nvmlDeviceGetName");
    memcpy(&b->nv_get_name, &sym, sizeof(b->nv_get_name));
    sym = dlsym(b->nvlib, "nvmlDeviceGetTemperature");
    memcpy(&b->nv_get_temp, &sym, sizeof(b->nv_get_temp));
    sym = dlsym(b->nvlib, "nvmlDeviceGetUtilizationRates");
    memcpy(&b->nv_get_util, &sym, sizeof(b->nv_get_util));
    sym = dlsym(b->nvlib, "nvmlDeviceGetClockInfo");
    memcpy(&b->nv_get_clock, &sym, sizeof(b->nv_get_clock));
    sym = dlsym(b->nvlib, "nvmlDeviceGetPowerUsage");
    memcpy(&b->nv_get_power, &sym, sizeof(b->nv_get_power));

    if (!b->nv_init || b->nv_init() != 0) {
        dlclose(b->nvlib);
        b->nvlib = NULL;
        b->nv_load_failed = TRUE;
        return FALSE;
    }

    b->nv_initialized = TRUE;
    if (!b->nv_handle_by_index || b->nv_handle_by_index(0, &b->nvdevice) != 0) {
        b->nvdevice = NULL;
        return FALSE;
    }

    if (b->nv_get_name) {
        char name[128] = {0};
        if (b->nv_get_name(b->nvdevice, name, sizeof(name)) == 0 && name[0]) {
            g_strlcpy(b->cached_dgpu_name, name, sizeof(b->cached_dgpu_name));
        }
    }
    return TRUE;
}

static void read_nvidia(SenseBackend *b, SenseSample *s) {
    if (!b->nvidia_enabled || !s->has_dgpu)
        return;

    /* Critical power-saving guard: NEVER touch NVML if the dGPU is suspended */
    if (s->dgpu_power_state == SENSE_GPU_POWER_SUSPENDED)
        return;

    if (!nvml_ensure_loaded(b))
        return;

    if (b->cached_dgpu_name[0])
        g_strlcpy(s->dgpu_name, b->cached_dgpu_name, sizeof(s->dgpu_name));

    unsigned int t = 0;
    if (b->nv_get_temp && b->nv_get_temp(b->nvdevice, 0, &t) == 0 && t <= 150)
        s->temp[1] = (int)t;

    NvmlUtilization util = {0, 0};
    if (b->nv_get_util && b->nv_get_util(b->nvdevice, &util) == 0 && util.gpu <= 100)
        s->load[1] = (int)util.gpu;

    unsigned int clk = 0;
    if (b->nv_get_clock && b->nv_get_clock(b->nvdevice, 0, &clk) == 0 && clk <= 10000)
        s->freq_mhz[1] = (int)clk;

    unsigned int mw = 0;
    if (b->nv_get_power && b->nv_get_power(b->nvdevice, &mw) == 0 && mw <= 500000)
        s->gpu_power_mw = (int)mw;
}

/* --- Lifecycle --- */

void sense_init(SenseBackend *b, gboolean enable_nvidia) {
    memset(b, 0, sizeof(*b));
    b->nvidia_enabled = enable_nvidia;
    /* NVML is initialized lazily ONLY when dGPU is detected as active */
}

void sense_close(SenseBackend *b) {
    if (!b)
        return;
    if (b->nvlib) {
        if (b->nv_initialized && b->nv_shutdown)
            b->nv_shutdown();
        dlclose(b->nvlib);
    }
    memset(b, 0, sizeof(*b));
}

void sense_on_resume(SenseBackend *b) {
    if (!b)
        return;
    b->have_cpu = FALSE;
    b->total = 0;
    b->idle = 0;
    b->pci_scanned = FALSE;
    b->nvidia_pci_pm_path[0] = '\0';
}

void sense_read(SenseBackend *b, SenseSample *s) {
    memset(s, 0, sizeof(*s));
    s->rpm[0] = s->rpm[1] = SENSE_UNKNOWN;
    s->fan[0] = s->fan[1] = SENSE_UNKNOWN;
    s->temp[0] = s->temp[1] = SENSE_UNKNOWN;
    s->load[0] = s->load[1] = SENSE_UNKNOWN;
    s->freq_mhz[0] = s->freq_mhz[1] = SENSE_UNKNOWN;
    s->igpu_freq_mhz = SENSE_UNKNOWN;
    s->gpu_power_mw = SENSE_UNKNOWN;
    s->ac = SENSE_UNKNOWN;
    s->battery = SENSE_UNKNOWN;
    s->battery_health = SENSE_UNKNOWN;
    s->battery_cycles = SENSE_UNKNOWN;
    s->battery_voltage_mv = SENSE_UNKNOWN;
    s->turbo_state = SENSE_UNKNOWN;
    s->fan_mode = SENSE_FAN_MODE_UNKNOWN;
    s->dgpu_power_state = SENSE_GPU_POWER_UNAVAILABLE;
    s->coolboost_supported = FALSE;

    s->module_loaded = sys_is_dir("/sys/module/pnsense") || sys_is_dir("/sys/module/opensense") || sys_is_dir("/sys/module/linuwu_sense");
    g_autofree char *sdir = find_sense_dir(s->sense_family, sizeof(s->sense_family));
    s->driver = (sdir != NULL);

    g_autofree char *fan_path = sense_attribute_path("fan_speed");
    s->fan_available = (fan_path != NULL);
    if (fan_path) {
        g_autofree char *fans = read_text_raw(fan_path);
        sense_parse_fans(fans, &s->fan[0], &s->fan[1]);
        s->fan_mode = sense_classify_fan_mode(s->fan[0], s->fan[1]);
        s->fan_writable = path_writable(fan_path);
    }

    char prof_path[512], choices_path[512];
    if (sense_find_platform_profile(prof_path, sizeof(prof_path),
                                    choices_path, sizeof(choices_path),
                                    &s->profile_modern_api)) {
        s->profile_available = TRUE;
        s->profile_writable = path_writable(prof_path);
        g_autofree char *v = read_text_raw(prof_path);
        g_autofree char *c = read_text_raw(choices_path);
        g_strlcpy(s->profile, v ? v : "", sizeof(s->profile));
        g_strlcpy(s->choices, c ? c : "", sizeof(s->choices));
    }

    g_autofree char *fz_path = four_zone_attribute_path("four_zone_mode");
    g_autofree char *pz_path = four_zone_attribute_path("per_zone_mode");
    s->rgb_available = (fz_path != NULL || pz_path != NULL);
    s->rgb_writable = (path_writable(fz_path) || path_writable(pz_path));
    s->rgb_enek5130_hid = sense_detect_enek5130_hid();

    g_autofree char *turbo_path = turbo_state_path();
    if (turbo_path) {
        s->turbo_available = TRUE;
        gboolean ok = FALSE;
        int val = read_int_signed_raw(turbo_path, &ok);
        if (ok && (val == 0 || val == 1))
            s->turbo_state = val;
    }

    g_autofree char *m = read_sys_text("/sys/class/dmi/id/product_name");
    g_strlcpy(s->model, (m && *m) ? m : "Unknown model", sizeof(s->model));

    read_cpu_name(b, s->cpu_name, sizeof(s->cpu_name));
    read_cpu_load(b, s);
    s->freq_mhz[0] = read_cpu_freq_mhz();
    read_hwmon(s);
    read_power_supply(s);
    scan_drm_gpus(b, s);
    read_nvidia(b, s);
}
