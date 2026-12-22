#pragma once

#include <glib.h>

typedef enum {
    DRIVER_STATE_OPERATIONAL = 0,
    DRIVER_STATE_READ_ONLY,
    DRIVER_STATE_NEEDS_RELOGIN,
    DRIVER_STATE_INSTALLED_NOT_LOADED,
    DRIVER_STATE_KERNEL_MISMATCH,
    DRIVER_STATE_CONFLICT_ACER_WMI,
    DRIVER_STATE_SECURE_BOOT_BLOCKED,
    DRIVER_STATE_NOT_INSTALLED,
    DRIVER_STATE_UNSUPPORTED_HARDWARE
} DriverState;

typedef struct {
    /* Hardware & Kernel */
    char vendor[64];
    char product_name[128];
    char product_family[128];
    char bios_version[64];
    char kernel_release[128];
    gboolean is_acer_hardware;

    /* Toolchain & DKMS */
    gboolean has_kernel_headers;
    gboolean has_dkms;
    gboolean has_make;
    gboolean has_gcc;
    gboolean dkms_registered;
    gboolean dkms_installed_for_running_kernel;
    char dkms_summary[256];

    /* Module & conflicts */
    gboolean module_installed; /* .ko exists for running kernel */
    gboolean module_loaded;    /* pnsense, opensense or linuwu_sense */
    gboolean legacy_module_loaded;
    gboolean acer_wmi_loaded;  /* /sys/module/acer_wmi */
    gboolean acer_wmi_blacklisted;

    /* Secure Boot */
    int secure_boot; /* 1=enabled, 0=disabled, -1=unknown */
    gboolean mok_keys_present;

    /* Sysfs & Permissions */
    gboolean sense_sysfs_present;
    char sense_family[32];
    gboolean hwmon_acer_present;
    int sys2_rpm;
    int gpu2_rpm;
    gboolean platform_profile_present;
    gboolean group_exists;
    gboolean user_in_group_config;  /* /etc/group */
    gboolean user_in_group_session; /* active process supplementary groups */
    gboolean sysfs_writable;
    gboolean tmpfiles_configured;
    gboolean udev_configured;

    /* Helper & source availability */
    char source_dir[512];
    char helper_path[512];
    gboolean helper_available;

    /* Overall diagnosis */
    DriverState state;
    char summary[256];
    char guidance[512];
    char power_summary[320];
    char kernel_log_excerpt[512];
} DriverDiagnostics;

typedef enum {
    DRIVER_ACTION_INSTALL = 0,
    DRIVER_ACTION_REPAIR,
    DRIVER_ACTION_LOAD,
    DRIVER_ACTION_UNINSTALL
} DriverAction;

void driver_diagnose(DriverDiagnostics *diag);
const char *driver_state_label(DriverState state);
char *driver_find_helper_path(void);
char *driver_find_source_dir(void);
char *driver_describe_action(DriverAction action, const DriverDiagnostics *diag);

gboolean driver_run_action(DriverAction action,
                           const DriverDiagnostics *diag,
                           char **output_out,
                           GError **error);

/* GNOME NitroSense physical hotkey (XF86Launch1 / prog1) integration */
gboolean driver_gnome_hotkey_supported(void);
gboolean driver_gnome_hotkey_is_bound(void);
gboolean driver_gnome_hotkey_set_bound(gboolean enable, GError **error);

/* Lightweight background AC/Battery power-plan daemon (systemd --user) */
void driver_ensure_user_power_daemon_async(void);
