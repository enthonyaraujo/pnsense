#pragma once
#include <glib.h>

typedef struct {
    guint owned;
    guint busy, idle;
    gint64 cooldown;
    gboolean overridden;
} CpuPolicy;

int cpu_package_temp(void);
void cpu_policy_recover(CpuPolicy *policy);
void cpu_policy_sync(CpuPolicy *policy, gboolean eligible, int gpu_percent,
                     int package_c, gint64 now);
void cpu_print_diagnostics(void);
