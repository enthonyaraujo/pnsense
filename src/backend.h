#pragma once

#include <glib.h>

#define SENSE_UNKNOWN (-1)

typedef enum {
    SENSE_GPU_POWER_UNKNOWN = 0,
    SENSE_GPU_POWER_ACTIVE,
    SENSE_GPU_POWER_SUSPENDED,
    SENSE_GPU_POWER_UNAVAILABLE
} SenseGpuPowerState;

typedef enum {
    SENSE_FAN_MODE_UNKNOWN = -1,
    SENSE_FAN_MODE_AUTO = 0,
    SENSE_FAN_MODE_MAX = 1,
    SENSE_FAN_MODE_CUSTOM = 2
} SenseFanMode;

typedef struct {
    int mode;       /* 0..7 */
    int speed;      /* 0..9 */
    int brightness; /* 0..100 */
    int direction;  /* 0..2 (1=RTL, 2=LTR; 0 ignored) */
    int red;        /* 0..255 */
    int green;      /* 0..255 */
    int blue;       /* 0..255 */
} SenseFourZoneRgb;

typedef struct {
    char zone[4][8]; /* 6-char hex RRGGBB */
    int brightness;  /* 0..100 */
} SensePerZoneRgb;

typedef struct {
    /* Hardware identification */
    char model[128];
    char cpu_name[128];
    char igpu_name[128];
    char dgpu_name[128];
    char sense_family[32]; /* "nitro_sense", "predator_sense", or "" */

    /* Fan telemetry (measured RPM) vs configured speed (% or 0=Auto) */
    int rpm[2]; /* [0]=CPU RPM, [1]=GPU RPM */
    int fan[2]; /* [0]=CPU configured %, [1]=GPU configured % (0=Auto) */
    SenseFanMode fan_mode;

    /* CPU / GPU telemetry */
    int temp[2];     /* [0]=CPU °C, [1]=GPU °C */
    int load[2];     /* [0]=CPU %, [1]=GPU % */
    int freq_mhz[2]; /* [0]=CPU MHz, [1]=dGPU MHz */
    int igpu_freq_mhz;
    int gpu_power_mw;
    SenseGpuPowerState dgpu_power_state;
    gboolean has_dgpu;
    gboolean has_igpu;

    /* Power & battery */
    int ac;                 /* 1=AC, 0=Battery, -1=Unknown */
    int battery;            /* 0..100% */
    int battery_health;     /* 0..100% */
    int battery_cycles;     /* cycle_count */
    int battery_voltage_mv; /* mV */
    char battery_status[32];
    char battery_model[64];

    /* Driver & capability flags */
    gboolean driver;          /* driver loaded & sense dir present */
    gboolean module_loaded;   /* pnsense, opensense or linuwu_sense exists */
    gboolean fan_available;   /* fan_speed sysfs exists */
    gboolean fan_writable;    /* fan_speed directly writable */
    gboolean profile_available;
    gboolean profile_writable;
    gboolean profile_modern_api; /* /sys/class/platform-profile in use */
    gboolean rgb_available;
    gboolean rgb_writable;
    gboolean rgb_enek5130_hid; /* 2025+ ENEK5130 HID keyboard detected */
    gboolean turbo_available;
    int turbo_state;          /* 0, 1, or -1 */
    gboolean coolboost_supported; /* Always FALSE unless driver exposes real attr */

    /* Thermal profile */
    char profile[64];
    char choices[256];
} SenseSample;

typedef struct {
    guint64 total;
    guint64 idle;
    gboolean have_cpu;
    gboolean nvidia_enabled;
    void *nvlib;
    void *nvdevice;
    gboolean nv_initialized;
    gboolean nv_load_failed;
    char cached_cpu_name[128];
    char cached_igpu_name[128];
    char cached_dgpu_name[128];
    char nvidia_pci_pm_path[256];
    gboolean pci_scanned;
    /* Cached NVML function pointers */
    int (*nv_init)(void);
    int (*nv_shutdown)(void);
    int (*nv_handle_by_index)(unsigned int, void **);
    int (*nv_get_name)(void *, char *, unsigned int);
    int (*nv_get_temp)(void *, unsigned int, unsigned int *);
    int (*nv_get_util)(void *, void *);
    int (*nv_get_clock)(void *, unsigned int, unsigned int *);
    int (*nv_get_power)(void *, unsigned int *);
} SenseBackend;

/* Root path override for hermetic testing (pass NULL or "" for real /) */
void sense_set_root(const char *root);
const char *sense_get_root(void);

/* Polkit helper path & enablement for writes when sysfs is root-owned */
void sense_set_polkit_helper(const char *helper_path, gboolean allow);
gboolean sense_polkit_available(void);

/* Backend lifecycle */
void sense_init(SenseBackend *b, gboolean enable_nvidia);
gboolean sense_is_predator(void);
void sense_close(SenseBackend *b);
void sense_on_resume(SenseBackend *b);
void sense_read(SenseBackend *b, SenseSample *s);

/* Fan parsing, validation, and control */
gboolean sense_parse_fans(const char *value, int *cpu, int *gpu);
gboolean sense_valid_fan(int value);
SenseFanMode sense_classify_fan_mode(int cpu, int gpu);
gboolean sense_set_fans(int cpu, int gpu, GError **error);

/* Thermal profiles */
gboolean sense_find_platform_profile(char *profile_path, size_t profile_sz,
                                     char *choices_path, size_t choices_sz,
                                     gboolean *is_modern);
gboolean sense_profile_allowed_on_power(const char *profile, int ac_online);
gboolean sense_set_profile(const char *profile, GError **error);
int sense_read_ac_online(void);

/* Persistent AC / Battery power plan preferences */
gboolean sense_save_fan_plan(int ac, const char *profile, int cpu, int gpu, GError **error);
gboolean sense_apply_fan_plan(int ac, const char *profile, gboolean background, GError **error);
void sense_apply_saved_power_plan(int *last_ac, gboolean force_check);
char *sense_power_plans_config_path(void);
/* Returns the explicit AC Performance request ID, or zero for a firmware-only plan. */
guint64 sense_load_power_plans(char *ac_profile, size_t ac_sz,
                               char *battery_profile, size_t bat_sz);
gboolean sense_save_power_plan(gboolean is_ac, const char *profile, GError **error);

/* Hardware options */
int sense_get_option(const char *name);
gboolean sense_option_exists(const char *name);
gboolean sense_option_writable(const char *name);
gboolean sense_set_option(const char *name, int value, GError **error);
gboolean sense_set_battery_calibration(gboolean start, gboolean confirmed, GError **error);

/* Four-zone RGB keyboard */
gboolean sense_parse_four_zone_rgb(const char *value, SenseFourZoneRgb *out);
gboolean sense_valid_four_zone_rgb(const SenseFourZoneRgb *cfg);
gboolean sense_get_four_zone_rgb(SenseFourZoneRgb *out);
gboolean sense_set_four_zone_rgb(const SenseFourZoneRgb *cfg, GError **error);

gboolean sense_parse_per_zone_rgb(const char *value, SensePerZoneRgb *out);
gboolean sense_valid_per_zone_rgb(const SensePerZoneRgb *cfg);
gboolean sense_get_per_zone_rgb(SensePerZoneRgb *out);
gboolean sense_set_per_zone_rgb(const SensePerZoneRgb *cfg, GError **error);

gboolean sense_detect_enek5130_hid(void);
