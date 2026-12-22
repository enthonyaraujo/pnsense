#define _POSIX_C_SOURCE 200809L

#include "driver.h"
#include "backend.h"

#include <gio/gio.h>

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifndef PNSENSE_LIBEXECDIR
#define PNSENSE_LIBEXECDIR "/usr/libexec"
#endif

#ifndef PNSENSE_DATADIR
#define PNSENSE_DATADIR "/usr/share/pnsense"
#endif

static char *root_join(const char *abs_path) {
    const char *root = sense_get_root();
    if (!root || !strcmp(root, "/"))
        return g_strdup(abs_path);
    return g_strconcat(root, abs_path, NULL);
}

static char *read_trimmed(const char *path) {
    char *txt = NULL;
    if (!path || !g_file_get_contents(path, &txt, NULL, NULL))
        return NULL;
    return g_strstrip(txt);
}

static char *read_sys(const char *abs_path) {
    g_autofree char *p = root_join(abs_path);
    return read_trimmed(p);
}

static gboolean is_mock_root(void) {
    const char *root = sense_get_root();
    return root && strcmp(root, "/") != 0;
}

static gboolean check_module_ko_for_kernel(const char *kver, const char *module) {
    const char *subdirs[] = {
        "extra",
        "updates",
        "updates/dkms",
        "kernel/drivers/platform/x86",
        "kernel/extra",
        NULL
    };
    const char *exts[] = {".ko", ".ko.xz", ".ko.zst", ".ko.gz", NULL};

    for (int i = 0; subdirs[i]; i++) {
        for (int j = 0; exts[j]; j++) {
            g_autofree char *rel = g_strdup_printf("/lib/modules/%s/%s/%s%s",
                                                   kver, subdirs[i], module, exts[j]);
            g_autofree char *full = root_join(rel);
            if (g_file_test(full, G_FILE_TEST_EXISTS))
                return TRUE;
        }
    }

    if (!is_mock_root()) {
        g_autofree char *modinfo = g_find_program_in_path("modinfo");
        if (modinfo) {
            char *argv[] = {modinfo, "-k", (char *)kver, "-n", (char *)module, NULL};
            g_autofree char *out = NULL;
            int status = 0;
            if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                             NULL, NULL, &out, NULL, &status, NULL) &&
                g_spawn_check_wait_status(status, NULL) && out && *g_strstrip(out)) {
                return TRUE;
            }
        }
    }
    return FALSE;
}

static int detect_secure_boot(void) {
    /* First try EFI variable without spawning any subprocess */
    g_autofree char *efidir_path = root_join("/sys/firmware/efi/efivars");
    GDir *dir = g_dir_open(efidir_path, 0, NULL);
    if (dir) {
        const char *entry;
        int result = -1;
        while ((entry = g_dir_read_name(dir)) != NULL) {
            if (g_str_has_prefix(entry, "SecureBoot-")) {
                g_autofree char *fp = g_build_filename(efidir_path, entry, NULL);
                gchar *bytes = NULL;
                gsize len = 0;
                if (g_file_get_contents(fp, &bytes, &len, NULL)) {
                    /* First 4 bytes are EFI variable attributes, 5th byte is 0 or 1 */
                    if (len >= 5)
                        result = (bytes[4] != 0) ? 1 : 0;
                    g_free(bytes);
                }
                break;
            }
        }
        g_dir_close(dir);
        if (result != -1)
            return result;
    }

    if (is_mock_root())
        return -1;

    g_autofree char *mokutil = g_find_program_in_path("mokutil");
    if (!mokutil)
        return -1;

    char *argv[] = {mokutil, "--sb-state", NULL};
    g_autofree char *out = NULL;
    int status = 0;
    if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, &out, NULL, &status, NULL) && out) {
        if (strstr(out, "SecureBoot enabled"))
            return 1;
        if (strstr(out, "SecureBoot disabled"))
            return 0;
    }
    return -1;
}

static void inspect_dkms(DriverDiagnostics *d) {
    g_autofree char *out = NULL;
    if (is_mock_root()) {
        out = read_sys("/var/lib/dkms/status.txt");
        d->has_dkms = out != NULL;
        if (!out)
            return;
    } else {
        g_autofree char *dkms = g_find_program_in_path("dkms");
        d->has_dkms = dkms != NULL;
        if (!dkms)
            return;
        char *argv[] = {dkms, "status", NULL};
        int status = 0;
        if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                          NULL, NULL, &out, NULL, &status, NULL) || !out)
            return;
    }

    g_autofree char *kernel = g_strdup_printf(", %s,", d->kernel_release);
    g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
    GString *matched = g_string_new(NULL);
    for (int i = 0; lines[i]; i++) {
        if (g_str_has_prefix(lines[i], "pnsense-driver/") ||
            g_str_has_prefix(lines[i], "opensense-driver/") ||
            g_str_has_prefix(lines[i], "opensense-linuwu-sense/") ||
            g_str_has_prefix(lines[i], "linuwu-sense/") ||
            g_str_has_prefix(lines[i], "linuwu_sense/")) {
            d->dkms_registered = TRUE;
            if (matched->len > 0)
                g_string_append(matched, "; ");
            g_string_append(matched, g_strstrip(lines[i]));
            if (strstr(lines[i], kernel) && strstr(lines[i], ": installed"))
                d->dkms_installed_for_running_kernel = TRUE;
        }
    }
    if (matched->len > 0)
        g_strlcpy(d->dkms_summary, matched->str, sizeof(d->dkms_summary));
    g_string_free(matched, TRUE);
}

static void inspect_group_membership(DriverDiagnostics *d) {
    if (is_mock_root())
        return;

    g_autofree char *rules = read_sys("/etc/tmpfiles.d/pnsense.conf");
    gboolean legacy = rules ? g_str_has_prefix(rules, "# Managed by PNSense Driver (linuwu_sense)")
                            : d->legacy_module_loaded;
    gboolean old_group = rules && g_str_has_prefix(rules, "# Managed by PNSense Driver (opensense)");
    struct group *gr = getgrnam(old_group ? "opensense" : legacy ? "linuwu_sense" : "pnsense");
    if (!gr && !rules)
        gr = getgrnam("opensense");
    if (!gr && !rules)
        gr = getgrnam(legacy ? "pnsense" : "linuwu_sense");
    if (!gr) {
        d->group_exists = FALSE;
        return;
    }
    d->group_exists = TRUE;

    struct passwd *pw = getpwuid(getuid());
    const char *username = pw ? pw->pw_name : NULL;
    if (username && gr->gr_mem) {
        for (char **m = gr->gr_mem; *m; m++) {
            if (!strcmp(*m, username)) {
                d->user_in_group_config = TRUE;
                break;
            }
        }
    }
    if (pw && pw->pw_gid == gr->gr_gid)
        d->user_in_group_config = TRUE;

    if (getegid() == gr->gr_gid)
        d->user_in_group_session = TRUE;
    int ngroups = getgroups(0, NULL);
    if (ngroups > 0) {
        g_autofree gid_t *groups = g_new0(gid_t, (gsize)ngroups);
        if (getgroups(ngroups, groups) == ngroups) {
            for (int i = 0; i < ngroups; i++) {
                if (groups[i] == gr->gr_gid) {
                    d->user_in_group_session = TRUE;
                    break;
                }
            }
        }
    }
}

static void inspect_kernel_logs(DriverDiagnostics *d) {
    if (is_mock_root())
        return;
    g_autofree char *jctl = g_find_program_in_path("journalctl");
    if (!jctl)
        return;
    char *argv[] = {jctl, "-k", "-b", "--no-pager", "-n", "120", NULL};
    g_autofree char *out = NULL;
    int status = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &status, NULL) || !out)
        return;

    g_auto(GStrv) lines = g_strsplit(out, "\n", -1);
    GString *excerpt = g_string_new(NULL);
    int found = 0;
    for (int i = 0; lines[i]; i++) {
        if (strstr(lines[i], "pnsense:") || strstr(lines[i], "opensense:") || strstr(lines[i], "linuwu_sense") ||
            (strstr(lines[i], "acer_wmi") && (strstr(lines[i], "fail") || strstr(lines[i], "Error") || strstr(lines[i], "Unknown")))) {
            if (excerpt->len > 0)
                g_string_append_c(excerpt, '\n');
            g_string_append(excerpt, lines[i]);
            if (++found >= 4)
                break;
        }
    }
    if (excerpt->len > 0)
        g_strlcpy(d->kernel_log_excerpt, excerpt->str, sizeof(d->kernel_log_excerpt));
    g_string_free(excerpt, TRUE);
}

char *driver_find_helper_path(void) {
    const char *env = g_getenv("PNSENSE_HELPER");
    if (env && *env && access(env, X_OK) == 0)
        return g_strdup(env);

    /* 1. Installed system libexec path (preferred for Polkit policy match) */
    g_autofree char *sys_helper = g_build_filename(PNSENSE_LIBEXECDIR, "pnsense-helper", NULL);
    if (access(sys_helper, X_OK) == 0)
        return g_steal_pointer(&sys_helper);

    /* 2. Local build/development repository path */
    const char *candidates[] = {
        "./scripts/pnsense-helper",
        "../scripts/pnsense-helper",
        "/usr/local/libexec/pnsense-helper",
        "/usr/lib/pnsense/pnsense-helper",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        if (access(candidates[i], X_OK) == 0)
            return g_canonicalize_filename(candidates[i], NULL);
    }
    return NULL;
}

char *driver_find_source_dir(void) {
#ifdef PNSENSE_DKMS_SOURCE
    if (g_file_test(PNSENSE_DKMS_SOURCE "/dkms.conf", G_FILE_TEST_IS_REGULAR) &&
        g_file_test(PNSENSE_DKMS_SOURCE "/src/pnsense.c", G_FILE_TEST_IS_REGULAR))
        return g_strdup(PNSENSE_DKMS_SOURCE);
#endif
    return NULL;
}

const char *driver_state_label(DriverState state) {
    switch (state) {
    case DRIVER_STATE_OPERATIONAL:
        return "Operational";
    case DRIVER_STATE_READ_ONLY:
        return "Loaded (Read-Only Permissions)";
    case DRIVER_STATE_NEEDS_RELOGIN:
        return "Loaded (Re-login Required for Group Permissions)";
    case DRIVER_STATE_INSTALLED_NOT_LOADED:
        return "Installed, Not Loaded";
    case DRIVER_STATE_KERNEL_MISMATCH:
        return "Needs Rebuild After Kernel Update";
    case DRIVER_STATE_CONFLICT_ACER_WMI:
        return "Not Installed (Stock acer_wmi Active)";
    case DRIVER_STATE_SECURE_BOOT_BLOCKED:
        return "Secure Boot Signing Required";
    case DRIVER_STATE_NOT_INSTALLED:
        return "Not Installed";
    case DRIVER_STATE_UNSUPPORTED_HARDWARE:
        return "Non-Acer Hardware Detected";
    default:
        return "Unknown";
    }
}

/* Sample optional V4 channels only when refreshing diagnostics. Older drivers
 * have no labels, so do not infer an extra fan's identity from its index. */
static int labeled_fan_rpm(const char *dir, const char *channel, const char *expected) {
    g_autofree char *label_path = g_strdup_printf("%s/%s_label", dir, channel);
    g_autofree char *label = read_trimmed(label_path);
    if (g_strcmp0(label, expected) != 0)
        return SENSE_UNKNOWN;

    g_autofree char *input_path = g_strdup_printf("%s/%s_input", dir, channel);
    g_autofree char *input = read_trimmed(input_path);
    guint64 rpm;
    if (!input || !g_ascii_string_to_unsigned(input, 10, 0, 15000, &rpm, NULL))
        return SENSE_UNKNOWN;
    return (int)rpm;
}

static void diagnose_extra_fans(DriverDiagnostics *d) {
    d->sys2_rpm = d->gpu2_rpm = SENSE_UNKNOWN;
    g_autofree char *base = root_join("/sys/class/hwmon");
    g_autoptr(GDir) dir = g_dir_open(base, 0, NULL);
    if (!dir)
        return;

    const char *entry;
    while ((entry = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(base, entry, NULL);
        g_autofree char *name_path = g_build_filename(path, "name", NULL);
        g_autofree char *name = read_trimmed(name_path);
        if (g_strcmp0(name, "acer") != 0)
            continue;
        d->sys2_rpm = labeled_fan_rpm(path, "fan3", "SYS2");
        d->gpu2_rpm = labeled_fan_rpm(path, "fan4", "GPU2");
        break;
    }
}

void driver_diagnose(DriverDiagnostics *d) {
    memset(d, 0, sizeof(*d));
    d->secure_boot = -1;

    /* 1. DMI hardware info */
    g_autofree char *vendor = read_sys("/sys/class/dmi/id/sys_vendor");
    g_autofree char *pname = read_sys("/sys/class/dmi/id/product_name");
    g_autofree char *pfamily = read_sys("/sys/class/dmi/id/product_family");
    g_autofree char *bios = read_sys("/sys/class/dmi/id/bios_version");

    g_strlcpy(d->vendor, vendor ? vendor : "Unknown", sizeof(d->vendor));
    g_strlcpy(d->product_name, pname ? pname : "Unknown", sizeof(d->product_name));
    g_strlcpy(d->product_family, pfamily ? pfamily : "", sizeof(d->product_family));
    g_strlcpy(d->bios_version, bios ? bios : "Unknown", sizeof(d->bios_version));

    g_autofree char *vlow = g_ascii_strdown(d->vendor, -1);
    d->is_acer_hardware = (strstr(vlow, "acer") != NULL ||
                           strstr(vlow, "gateway") != NULL ||
                           strstr(vlow, "packard bell") != NULL);

    /* 2. Kernel release & headers */
    if (is_mock_root()) {
        g_autofree char *kver = read_sys("/proc/sys/kernel/osrelease");
        g_strlcpy(d->kernel_release, kver ? kver : "6.14.0-test", sizeof(d->kernel_release));
    } else {
        struct utsname uts;
        if (uname(&uts) == 0)
            g_strlcpy(d->kernel_release, uts.release, sizeof(d->kernel_release));
        else
            g_strlcpy(d->kernel_release, "unknown", sizeof(d->kernel_release));
    }

    g_autofree char *hdr_rel = g_strdup_printf("/lib/modules/%s/build", d->kernel_release);
    g_autofree char *hdr_full = root_join(hdr_rel);
    d->has_kernel_headers = g_file_test(hdr_full, G_FILE_TEST_IS_DIR);

    if (!is_mock_root()) {
        g_autofree char *mk = g_find_program_in_path("make");
        g_autofree char *gc = g_find_program_in_path("gcc");
        d->has_make = (mk != NULL);
        d->has_gcc = (gc != NULL);
    }

    /* 3. Modules & conflicts */
    g_autofree char *mod_current = root_join("/sys/module/pnsense");
    g_autofree char *mod_old = root_join("/sys/module/opensense");
    gboolean old_loaded = g_file_test(mod_old, G_FILE_TEST_IS_DIR);
    g_autofree char *mod_linuwu = root_join("/sys/module/linuwu_sense");
    g_autofree char *mod_acer = root_join("/sys/module/acer_wmi");
    g_autofree char *bl_file = root_join("/etc/modprobe.d/blacklist-acer_wmi.conf");
    g_autofree char *tmpf = root_join("/etc/tmpfiles.d/linuwu_sense.conf");
    g_autofree char *udev = root_join("/etc/udev/rules.d/99-linuwu-sense.rules");

    d->legacy_module_loaded = old_loaded || g_file_test(mod_linuwu, G_FILE_TEST_IS_DIR);
    d->module_loaded = g_file_test(mod_current, G_FILE_TEST_IS_DIR) || d->legacy_module_loaded;
    d->acer_wmi_loaded = g_file_test(mod_acer, G_FILE_TEST_IS_DIR);
    d->acer_wmi_blacklisted = g_file_test(bl_file, G_FILE_TEST_EXISTS);
    g_autofree char *new_tmpf = root_join("/etc/tmpfiles.d/pnsense.conf");
    g_autofree char *new_udev = root_join("/etc/udev/rules.d/99-pnsense.rules");
    d->tmpfiles_configured = g_file_test(new_tmpf, G_FILE_TEST_EXISTS) || g_file_test(tmpf, G_FILE_TEST_EXISTS);
    d->udev_configured = g_file_test(new_udev, G_FILE_TEST_EXISTS) || g_file_test(udev, G_FILE_TEST_EXISTS);

    gboolean current_installed = check_module_ko_for_kernel(d->kernel_release, "pnsense");
    d->module_installed = current_installed || check_module_ko_for_kernel(d->kernel_release, "opensense") || check_module_ko_for_kernel(d->kernel_release, "linuwu_sense");
    inspect_dkms(d);
    inspect_group_membership(d);

    /* 4. Secure Boot & MOK keys */
    d->secure_boot = detect_secure_boot();
    const char *home = g_get_home_dir();
    if (home) {
        g_autofree char *priv = g_build_filename(home, "module-signing", "MOK.priv", NULL);
        g_autofree char *der = g_build_filename(home, "module-signing", "MOK.der", NULL);
        d->mok_keys_present = g_file_test(priv, G_FILE_TEST_EXISTS) &&
                              g_file_test(der, G_FILE_TEST_EXISTS);
    }

    /* 5. Sysfs interfaces & permissions */
    SenseBackend tmp_b;
    SenseSample tmp_s;
    sense_init(&tmp_b, FALSE);
    sense_read(&tmp_b, &tmp_s);
    sense_close(&tmp_b);

    d->sense_sysfs_present = tmp_s.driver;
    g_strlcpy(d->sense_family, tmp_s.sense_family, sizeof(d->sense_family));
    d->platform_profile_present = tmp_s.profile_available;
    d->sysfs_writable = tmp_s.fan_writable;
    diagnose_extra_fans(d);
    d->hwmon_acer_present = (tmp_s.rpm[0] >= 0 || tmp_s.rpm[1] >= 0 ||
                             d->sys2_rpm >= 0 || d->gpu2_rpm >= 0);

    /* 6. Helper & Source paths */
    g_autofree char *helper = driver_find_helper_path();
    if (helper) {
        g_strlcpy(d->helper_path, helper, sizeof(d->helper_path));
        d->helper_available = TRUE;
    }
    g_autofree char *src = driver_find_source_dir();
    if (src)
        g_strlcpy(d->source_dir, src, sizeof(d->source_dir));

    /* 7. Kernel log excerpt when not operational */
    if (!d->module_loaded || !d->sense_sysfs_present)
        inspect_kernel_logs(d);

    /* 8. Determine diagnosis state & user guidance */
    if (!d->is_acer_hardware) {
        d->state = DRIVER_STATE_UNSUPPORTED_HARDWARE;
        g_snprintf(d->summary, sizeof(d->summary),
                   "Hardware vendor '%s' is not an Acer/Nitro/Predator laptop.", d->vendor);
        g_strlcpy(d->guidance,
                  "PNSense Driver only supports Acer Nitro/Predator WMI firmware. Standard CPU/GPU/battery monitoring still works.",
                  sizeof(d->guidance));
    } else if (d->legacy_module_loaded && d->sense_sysfs_present) {
        d->state = d->sysfs_writable ? DRIVER_STATE_OPERATIONAL : DRIVER_STATE_READ_ONLY;
        g_strlcpy(d->summary, old_loaded ? "PNSense Driver compatibility mode (OpenSense active)."
                                         : "PNSense Driver compatibility mode (Linuwu-Sense active).", sizeof(d->summary));
        g_strlcpy(d->guidance, current_installed
                  ? "Restart to load PNSense Driver. Check custom module startup rules if this message persists."
                  : "Use Repair to install PNSense Driver before restarting.", sizeof(d->guidance));
    } else if (d->module_loaded && d->sense_sysfs_present && d->sysfs_writable) {
        d->state = DRIVER_STATE_OPERATIONAL;
        g_snprintf(d->summary, sizeof(d->summary),
                   "PNSense Driver active (%s) with writable controls on kernel %s.",
                   d->sense_family, d->kernel_release);
        g_strlcpy(d->guidance,
                  "Hardware monitoring and controls are ready.",
                  sizeof(d->guidance));
    } else if (d->module_loaded && d->sense_sysfs_present && !d->sysfs_writable) {
        if (d->user_in_group_config && !d->user_in_group_session) {
            d->state = DRIVER_STATE_NEEDS_RELOGIN;
            g_strlcpy(d->summary,
                      "PNSense Driver is loaded; user was added to driver group but session is not refreshed.",
                      sizeof(d->summary));
            g_strlcpy(d->guidance,
                      "Log out and log back in for passwordless control, or use Polkit authorization when applying settings.",
                      sizeof(d->guidance));
        } else {
            d->state = DRIVER_STATE_READ_ONLY;
            g_strlcpy(d->summary,
                      "PNSense Driver is loaded, but sysfs attributes are read-only for the current user.",
                      sizeof(d->summary));
            g_strlcpy(d->guidance,
                      "Run 'Repair / Fix Permissions' in Settings → Driver to configure the driver group, udev, and tmpfiles rules (0664).",
                      sizeof(d->guidance));
        }
    } else if (d->module_loaded && !d->sense_sysfs_present) {
        d->state = DRIVER_STATE_READ_ONLY;
        g_snprintf(d->summary, sizeof(d->summary),
                   "Driver loaded, but neither nitro_sense nor predator_sense sysfs appeared for '%s'.",
                   d->product_name);
        g_strlcpy(d->guidance,
                  "Check kernel logs below. Your model may require a module parameter (nitro_v4=1 or predator_v4=1) or a newer PNSense Driver commit.",
                  sizeof(d->guidance));
    } else if (d->dkms_registered && !d->dkms_installed_for_running_kernel && !d->module_installed) {
        d->state = DRIVER_STATE_KERNEL_MISMATCH;
        g_snprintf(d->summary, sizeof(d->summary),
                   "PNSense Driver DKMS module is missing for running kernel %s (likely after a kernel update).",
                   d->kernel_release);
        g_strlcpy(d->guidance,
                  "Use 'Repair / Rebuild' in Settings → Driver to rebuild and install pnsense for the running kernel.",
                  sizeof(d->guidance));
    } else if (d->module_installed && !d->module_loaded) {
        if (d->secure_boot == 1 && !d->mok_keys_present) {
            d->state = DRIVER_STATE_SECURE_BOOT_BLOCKED;
            g_strlcpy(d->summary,
                      "PNSense Driver is installed but not loaded; Secure Boot is enabled and no MOK signing keys were detected.",
                      sizeof(d->summary));
            g_strlcpy(d->guidance,
                      "Sign the module with an enrolled MOK key (~/module-signing/MOK.{priv,der}). PNSense never disables Secure Boot automatically.",
                      sizeof(d->guidance));
        } else {
            d->state = DRIVER_STATE_INSTALLED_NOT_LOADED;
            g_snprintf(d->summary, sizeof(d->summary),
                       "PNSense Driver is installed for kernel %s but not currently loaded%s.",
                       d->kernel_release,
                       d->acer_wmi_loaded ? " (conflicting stock acer_wmi is loaded)" : "");
            g_strlcpy(d->guidance,
                      "Click 'Load Module' in Settings → Driver to unload acer_wmi and load pnsense.",
                      sizeof(d->guidance));
        }
    } else if (d->secure_boot == 1 && !d->mok_keys_present) {
        d->state = DRIVER_STATE_SECURE_BOOT_BLOCKED;
        g_strlcpy(d->summary,
                  "PNSense Driver is not installed and Secure Boot is enabled without local MOK keys.",
                  sizeof(d->summary));
        g_strlcpy(d->guidance,
                  "Create and enroll a MOK keypair in ~/module-signing/ before installing. PNSense will not disable Secure Boot.",
                  sizeof(d->guidance));
    } else if (d->acer_wmi_loaded) {
        d->state = DRIVER_STATE_CONFLICT_ACER_WMI;
        g_snprintf(d->summary, sizeof(d->summary),
                   "PNSense Driver is not installed; stock acer_wmi is active on %s.",
                   d->product_name);
        if (!d->has_dkms || !d->has_kernel_headers) {
            g_snprintf(d->guidance, sizeof(d->guidance),
                       "Missing build prerequisites (%s%s%s). Install them first (Fedora: sudo dnf install dkms kernel-devel), then click 'Install Driver'.",
                       !d->has_dkms ? "dkms" : "",
                       (!d->has_dkms && !d->has_kernel_headers) ? ", " : "",
                       !d->has_kernel_headers ? "kernel headers" : "");
        } else {
            g_strlcpy(d->guidance,
                      "Click 'Install Driver' below to build via DKMS, activate PNSense Driver, and configure 0664 permissions.",
                      sizeof(d->guidance));
        }
    } else {
        d->state = DRIVER_STATE_NOT_INSTALLED;
        g_snprintf(d->summary, sizeof(d->summary),
                   "PNSense Driver is not installed for kernel %s.",
                   d->kernel_release);
        if (!d->has_dkms || !d->has_kernel_headers) {
            g_snprintf(d->guidance, sizeof(d->guidance),
                       "Missing build prerequisites (%s%s%s). Install them first (Fedora: sudo dnf install dkms kernel-devel), then click 'Install Driver'.",
                       !d->has_dkms ? "dkms" : "",
                       (!d->has_dkms && !d->has_kernel_headers) ? ", " : "",
                       !d->has_kernel_headers ? "kernel headers" : "");
        } else {
            g_strlcpy(d->guidance,
                      "Click 'Install Driver' below for assisted DKMS installation.",
                      sizeof(d->guidance));
        }
    }
}

char *driver_describe_action(DriverAction action, const DriverDiagnostics *diag) {
    const char *kver = diag ? diag->kernel_release : "current kernel";
    switch (action) {
    case DRIVER_ACTION_INSTALL:
    case DRIVER_ACTION_REPAIR:
        return g_strdup_printf(
            "Set up PNSense Driver via DKMS for kernel %s, migrate managed startup rules, "
            "and grant your user hardware access. An active Linuwu-Sense module stays loaded "
            "until restart. Secure Boot settings are unchanged.", kver);
    case DRIVER_ACTION_LOAD:
        return g_strdup("Activate PNSense Driver, replacing stock acer_wmi if necessary. "
                        "An active Linuwu-Sense module stays loaded until restart.");
    case DRIVER_ACTION_UNINSTALL:
        return g_strdup("Remove the manually installed PNSense Driver and restore acer_wmi. "
                        "For package installations, use the system package manager.");
    default:
        return g_strdup("Unknown driver operation.");
    }
}

gboolean driver_run_action(DriverAction action,
                           const DriverDiagnostics *diag,
                           char **output_out,
                           GError **error) {
    if (output_out)
        *output_out = NULL;

    if (geteuid() == 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_ACCES,
                            "Do not run PNSense as root.");
        return FALSE;
    }

    g_autofree char *helper = (diag && diag->helper_path[0])
                                  ? g_strdup(diag->helper_path)
                                  : driver_find_helper_path();
    if (!helper || access(helper, X_OK) != 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
                            "Privileged helper (pnsense-helper) was not found or is not executable.");
        return FALSE;
    }

    g_autofree char *pkexec = g_find_program_in_path("pkexec");
    if (!pkexec) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
                            "Polkit (pkexec) is not installed on this system.");
        return FALSE;
    }

    struct passwd *pw = getpwuid(getuid());
    const char *user = pw ? pw->pw_name : g_get_user_name();
    g_autofree char *src = (diag && diag->source_dir[0])
                               ? g_strdup(diag->source_dir)
                               : driver_find_source_dir();

    GPtrArray *args = g_ptr_array_new();
    g_ptr_array_add(args, pkexec);
    g_ptr_array_add(args, helper);

    switch (action) {
    case DRIVER_ACTION_INSTALL:
    case DRIVER_ACTION_REPAIR:
        if (!src || !*src) {
            g_ptr_array_free(args, TRUE);
            g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
                                "PNSense Driver source is missing. Reinstall PNSense with its driver payload.");
            return FALSE;
        }
        g_ptr_array_add(args, (char *)(action == DRIVER_ACTION_INSTALL ? "install" : "repair"));
        g_ptr_array_add(args, (char *)user);
        g_ptr_array_add(args, src);
        break;
    case DRIVER_ACTION_LOAD:
        g_ptr_array_add(args, "load");
        break;
    case DRIVER_ACTION_UNINSTALL:
        g_ptr_array_add(args, "uninstall");
        g_ptr_array_add(args, (char *)user);
        break;
    }
    g_ptr_array_add(args, NULL);

    g_autofree char *out = NULL;
    g_autofree char *err = NULL;
    int wait_status = 0;

    gboolean spawned = g_spawn_sync(NULL, (char **)args->pdata, NULL, G_SPAWN_DEFAULT,
                                    NULL, NULL, &out, &err, &wait_status, error);
    g_ptr_array_free(args, TRUE);
    if (!spawned)
        return FALSE;

    GString *combined = g_string_new(NULL);
    if (out && *out)
        g_string_append(combined, out);
    if (err && *err) {
        if (combined->len > 0)
            g_string_append_c(combined, '\n');
        g_string_append(combined, err);
    }

    if (output_out)
        *output_out = g_string_free(combined, FALSE);
    else
        g_string_free(combined, TRUE);

    if (!g_spawn_check_wait_status(wait_status, error)) {
        if (err && *g_strstrip(err)) {
            g_clear_error(error);
            g_set_error(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "%s", err);
        }
        return FALSE;
    }
    return TRUE;
}

/* --- GNOME NitroSense physical hotkey (XF86Launch1 / KEY_PROG1) integration --- */

#define GNOME_KB_BASE "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/pnsense/"
#define GNOME_MEDIA_SCHEMA "org.gnome.settings-daemon.plugins.media-keys"
#define GNOME_CUSTOM_SCHEMA "org.gnome.settings-daemon.plugins.media-keys.custom-keybinding:" GNOME_KB_BASE

gboolean driver_gnome_hotkey_supported(void) {
    if (is_mock_root())
        return FALSE;
    const char *desktop = g_getenv("XDG_CURRENT_DESKTOP");
    if (!desktop || !strstr(desktop, "GNOME"))
        return FALSE;
    g_autofree char *gs = g_find_program_in_path("gsettings");
    return gs != NULL;
}

gboolean driver_gnome_hotkey_is_bound(void) {
    if (!driver_gnome_hotkey_supported())
        return FALSE;
    g_autofree char *gs = g_find_program_in_path("gsettings");
    char *argv[] = {gs, "get", GNOME_MEDIA_SCHEMA, "custom-keybindings", NULL};
    g_autofree char *out = NULL;
    int status = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &status, NULL) || !out)
        return FALSE;
    return strstr(out, GNOME_KB_BASE) != NULL;
}

gboolean driver_gnome_hotkey_set_bound(gboolean enable, GError **error) {
    if (!driver_gnome_hotkey_supported()) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_NOSYS,
                            "GNOME gsettings keybinding integration is unavailable on this desktop.");
        return FALSE;
    }

    g_autofree char *gs = g_find_program_in_path("gsettings");
    char *get_argv[] = {gs, "get", GNOME_MEDIA_SCHEMA, "custom-keybindings", NULL};
    g_autofree char *cur = NULL;
    int status = 0;
    if (!g_spawn_sync(NULL, get_argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &cur, NULL, &status, error)) {
        return FALSE;
    }

    /* Parse GVariant string array like "['/org/.../', '/org/.../']" or "@as []" */
    GPtrArray *items = g_ptr_array_new_with_free_func(g_free);
    if (cur) {
        const char *p = cur;
        while ((p = strchr(p, '\'')) != NULL) {
            const char *end = strchr(p + 1, '\'');
            if (!end)
                break;
            char *entry = g_strndup(p + 1, (gsize)(end - (p + 1)));
            if (strcmp(entry, GNOME_KB_BASE) != 0)
                g_ptr_array_add(items, entry);
            else
                g_free(entry);
            p = end + 1;
        }
    }
    if (enable)
        g_ptr_array_add(items, g_strdup(GNOME_KB_BASE));

    GString *arr = g_string_new("[");
    for (guint i = 0; i < items->len; i++) {
        if (i > 0)
            g_string_append(arr, ", ");
        g_string_append_printf(arr, "'%s'", (const char *)g_ptr_array_index(items, i));
    }
    g_string_append_c(arr, ']');
    g_ptr_array_free(items, TRUE);

    if (enable) {
        g_autofree char *exe = g_find_program_in_path("pnsense");
        const char *cmd = exe ? exe : "pnsense";
        char *set1[] = {gs, "set", GNOME_CUSTOM_SCHEMA, "name", "PNSense (NitroSense Key)", NULL};
        char *set2[] = {gs, "set", GNOME_CUSTOM_SCHEMA, "command", (char *)cmd, NULL};
        char *set3[] = {gs, "set", GNOME_CUSTOM_SCHEMA, "binding", "XF86Launch1", NULL};
        g_spawn_sync(NULL, set1, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, NULL);
        g_spawn_sync(NULL, set2, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, NULL);
        g_spawn_sync(NULL, set3, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL, &status, NULL);
    }

    char *set_list[] = {gs, "set", GNOME_MEDIA_SCHEMA, "custom-keybindings", arr->str, NULL};
    gboolean ok = g_spawn_sync(NULL, set_list, NULL, G_SPAWN_DEFAULT,
                               NULL, NULL, NULL, NULL, &status, error) &&
                  g_spawn_check_wait_status(status, error);
    g_string_free(arr, TRUE);
    return ok;
}

static void ensure_daemon_thread(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable) {
    (void)source; (void)task_data; (void)cancellable;
    if (is_mock_root()) {
        g_task_return_boolean(task, TRUE);
        return;
    }

    g_autofree char *sctl = g_find_program_in_path("systemctl");
    if (!sctl) {
        g_task_return_boolean(task, FALSE);
        return;
    }

    /* Resolve current executable so daemon works whether installed or run from build/ */
    char exe_buf[512] = {0};
    ssize_t n = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    g_autofree char *exe = (n > 0) ? g_strdup(exe_buf) : g_find_program_in_path("pnsense");
    if (!exe || !g_file_test(exe, G_FILE_TEST_IS_EXECUTABLE)) {
        g_task_return_boolean(task, FALSE);
        return;
    }

    const char *cfg = g_get_user_config_dir();
    g_autofree char *unit_dir = g_build_filename(cfg, "systemd", "user", NULL);
    g_autofree char *unit_path = g_build_filename(unit_dir, "pnsense-power.service", NULL);
    const char *sys_unit = "/usr/lib/systemd/user/pnsense-power.service";

    /* Write user unit if system unit isn't installed or if running a local build */
    if (!g_file_test(sys_unit, G_FILE_TEST_EXISTS) || strstr(exe, "/build/")) {
        if (g_mkdir_with_parents(unit_dir, 0755) == 0) {
            g_autofree char *unit_content = g_strdup_printf(
                "[Unit]\n"
                "Description=PNSense AC/Battery Power Plan Switcher\n"
                "After=graphical-session.target\n\n"
                "[Service]\n"
                "Type=simple\n"
                "ExecStart=%s --power-daemon\n"
                "Restart=on-failure\n"
                "RestartSec=5\n\n"
                "[Install]\n"
                "WantedBy=default.target\n",
                exe);
            g_autofree char *existing = NULL;
            g_file_get_contents(unit_path, &existing, NULL, NULL);
            if (g_strcmp0(existing, unit_content) != 0)
                g_file_set_contents(unit_path, unit_content, -1, NULL);
        }
    }

    int st = 0;
    char *reload_argv[] = {sctl, "--user", "daemon-reload", NULL};
    g_spawn_sync(NULL, reload_argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, &st, NULL);

    /* enable --now does not replace an already running, upgraded binary.
     * Restart only our obsolete process, preserving other sessions' holds. */
    char *pid_argv[] = {sctl, "--user", "show", "-p", "MainPID", "--value", "pnsense-power.service", NULL};
    g_autofree char *pid = NULL;
    if (g_spawn_sync(NULL, pid_argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, &pid, NULL, &st, NULL) && st == 0 && pid) {
        g_strstrip(pid);
        if (*pid && strspn(pid, "0123456789") == strlen(pid)) {
            g_autofree char *link = g_strdup_printf("/proc/%s/exe", pid);
            g_autofree char *running = g_file_read_link(link, NULL);
            g_autofree char *obsolete = g_strconcat(exe, " (deleted)", NULL);
            if (g_strcmp0(running, obsolete) == 0) {
                char *restart[] = {sctl, "--user", "try-restart", "pnsense-power.service", NULL};
                g_spawn_sync(NULL, restart, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                             NULL, NULL, NULL, NULL, &st, NULL);
            }
        }
    }

    char *enable_argv[] = {sctl, "--user", "enable", "--now", "pnsense-power.service", NULL};
    g_spawn_sync(NULL, enable_argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, &st, NULL);

    g_task_return_boolean(task, TRUE);
}

void driver_ensure_user_power_daemon_async(void) {
    GTask *task = g_task_new(NULL, NULL, NULL, NULL);
    g_task_run_in_thread(task, ensure_daemon_thread);
    g_object_unref(task);
}
