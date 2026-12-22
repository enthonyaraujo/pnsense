#define _POSIX_C_SOURCE 200809L
#include "adaptive.h"
#include "backend.h"

#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#define CPU "sys/devices/system/cpu/"
#define EPP "energy_performance_preference"
#define NORMAL "balance_performance"
#define BOOST "performance"
#define OWNER "run/pnsense-gpu/cpu-policies"

/* Only policies on the verified 8-core / 12-thread i5-13420H. Each EPP
 * attribute is individually allow-listed in the systemd mount namespace. */
enum { POLICY_COUNT = 12 };

static char *read_attr(const char *dir, const char *name) {
    g_autofree char *path = g_build_filename(dir, name, NULL);
    char *s = NULL;
    return g_file_get_contents(path, &s, NULL, NULL) ? g_strstrip(s) : NULL;
}

static gboolean matches(const char *dir, const char *name, const char *expected) {
    g_autofree char *value = read_attr(dir, name);
    return !g_strcmp0(value, expected);
}

static gint64 number(const char *dir, const char *name) {
    g_autofree char *s = read_attr(dir, name);
    guint64 v;
    return s && g_ascii_string_to_unsigned(s, 10, 0, G_MAXINT64, &v, NULL) ? (gint64)v : -1;
}

int cpu_package_temp(void) {
    g_autofree char *base = g_build_filename(sense_get_root(),
                                           "sys/devices/platform/coretemp.0/hwmon", NULL);
    g_autoptr(GDir) dir = g_dir_open(base, 0, NULL);
    const char *entry;
    while (dir && (entry = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(base, entry, NULL);
        if (matches(path, "temp1_label", "Package id 0")) {
            gint64 value = number(path, "temp1_input");
            return value >= 1000 && value <= 125000 ? (int)(value / 1000) : -1;
        }
    }
    return -1;
}

static char *policy_path(guint i) {
    g_autofree char *name = g_strdup_printf("policy%u", i);
    return g_build_filename(sense_get_root(), CPU "cpufreq", name, NULL);
}

static gboolean eligible_policy(const char *path, const char *epp) {
    return matches(path, "scaling_driver", "intel_pstate") &&
           matches(path, "scaling_governor", "powersave") && matches(path, EPP, epp);
}

/* sysfs attributes must be written in place, never replaced by rename. */
static gboolean write_epp(const char *dir, const char *value) {
    g_autofree char *path = g_build_filename(dir, EPP, NULL);
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return FALSE;
    ssize_t n = write(fd, value, strlen(value));
    close(fd);
    return n == (ssize_t)strlen(value) && matches(dir, EPP, value);
}

static gboolean journal(guint mask) {
    g_autofree char *file = g_build_filename(sense_get_root(), OWNER, NULL);
    if (!mask)
        return g_unlink(file) == 0 || errno == ENOENT;
    g_autofree char *s = g_strdup_printf("%u\n", mask);
    return g_file_set_contents(file, s, -1, NULL);
}

/* Never restore over a desktop governor change or another tool's preference. */
static void release(CpuPolicy *p) {
    guint before = p->owned;
    for (guint i = 0; i < POLICY_COUNT; ++i) {
        if (!(p->owned & (1u << i)))
            continue;
        g_autofree char *path = policy_path(i);
        g_autofree char *value = read_attr(path, EPP);
        if (!value)
            continue;
        if (!strcmp(value, BOOST) && eligible_policy(path, BOOST) && !write_epp(path, NORMAL))
            continue;
        p->owned &= ~(1u << i);
    }
    if (before != p->owned) {
        journal(p->owned);
        if (!p->owned)
            g_message("CPU: released PNSense performance preference");
    }
    p->busy = p->idle = 0;
}

void cpu_policy_recover(CpuPolicy *p) {
    gint64 mask = number(sense_get_root(), OWNER);
    if (mask > 0 && mask < (1 << POLICY_COUNT)) {
        p->owned = (guint)mask;
        release(p);
    }
}

static gboolean request(CpuPolicy *p) {
    const char *root = sense_get_root();
    g_autofree char *model = read_attr(root, "proc/cpuinfo");
    if (!model || !strstr(model, "i5-13420H") ||
        !matches(root, CPU "intel_pstate/status", "active") ||
        !matches(root, CPU "online", "0-11"))
        return FALSE;
    for (guint i = 0; i < POLICY_COUNT; i++) {
        g_autofree char *path = policy_path(i);
        if (!eligible_policy(path, NORMAL))
            return FALSE;
    }
    /* Record intent before changing any attribute. The root-only journal
     * survives service restarts, but never a reboot. */
    const guint all = (1u << POLICY_COUNT) - 1;
    if (!journal(all))
        return FALSE;
    for (guint i = 0; i < POLICY_COUNT; i++) {
        g_autofree char *path = policy_path(i);
        if (!eligible_policy(path, NORMAL))
            goto rollback;
        p->owned |= 1u << i;
        if (!write_epp(path, BOOST))
            goto rollback;
    }
    g_message("CPU: sustained GPU load, EPP performance requested");
    return TRUE;

rollback:
    g_warning("CPU: preference change incomplete, reverting owned policies");
    release(p);
    journal(p->owned);
    return FALSE;
}

void cpu_policy_sync(CpuPolicy *p, gboolean eligible, int gpu_percent,
                     int package_c, gint64 now) {
    if (!eligible)
        p->overridden = FALSE;
    if (package_c >= 90)
        p->cooldown = now + 60 * G_USEC_PER_SEC;
    if (!eligible || p->overridden || gpu_percent < 0 || gpu_percent > 100 ||
        package_c <= 0 || now < p->cooldown) {
        release(p);
        return;
    }
    if (p->owned) {
        if (p->owned != (1u << POLICY_COUNT) - 1) {
            release(p);
            return;
        }
        for (guint i = 0; i < POLICY_COUNT; i++) {
            g_autofree char *path = policy_path(i);
            if (!eligible_policy(path, BOOST)) {
                p->overridden = TRUE;
                release(p);
                return;
            }
        }
        p->idle = gpu_percent < 25 ? p->idle + 1 : 0;
        if (p->idle >= 3)
            release(p);
        return;
    }
    p->busy = gpu_percent >= 60 && package_c < 80 ? p->busy + 1 : 0;
    if (p->busy >= 3) {
        p->busy = 0;
        if (!request(p))
            p->overridden = TRUE;
    }
}

void cpu_print_diagnostics(void) {
    g_autofree char *dir = policy_path(0);
    g_autofree char *epp = read_attr(dir, EPP);
    g_autofree char *gov = read_attr(dir, "scaling_governor");
    g_print("CPU policy0: %s, EPP %s\n", gov ? gov : "unavailable", epp ? epp : "unavailable");
    const char *freq[] = {"scaling_cur_freq", "scaling_max_freq"};
    for (guint i = 0; i < G_N_ELEMENTS(freq); ++i) {
        gint64 value = number(dir, freq[i]);
        if (value >= 0)
            g_print("  %s: %.0f MHz\n", freq[i], value / 1000.0);
    }
    const char *zones[] = {"intel-rapl:0", "intel-rapl-mmio:0"};
    for (guint i = 0; i < G_N_ELEMENTS(zones); ++i) {
        g_autofree char *zone = g_build_filename(sense_get_root(), "sys/class/powercap", zones[i], NULL);
        if (!matches(zone, "name", "package-0"))
            continue;
        for (int j = 0; j < 2; j++) {
            char key[64];
            g_snprintf(key, sizeof(key), "constraint_%d_name", j);
            if (!matches(zone, key, j ? "short_term" : "long_term"))
                continue;
            g_snprintf(key, sizeof(key), "constraint_%d_power_limit_uw", j);
            gint64 uw = number(zone, key);
            g_snprintf(key, sizeof(key), "constraint_%d_time_window_us", j);
            gint64 us = number(zone, key);
            if (uw >= 0 && us >= 0)
                g_print("%s PL%d: %.2f W, window %.2f ms\n", zones[i], j + 1, uw / 1e6, us / 1e3);
        }
    }
}
