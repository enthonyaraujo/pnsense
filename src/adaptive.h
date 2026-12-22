#pragma once
#include <glib.h>

typedef struct {
    guint owned;
    gint64 restore_after;
    gboolean legacy_boost, restoring;
    gboolean overridden;
} CpuPolicy;

int cpu_package_temp(void);
void cpu_policy_recover(CpuPolicy *policy);
void cpu_policy_sync(CpuPolicy *policy, gboolean eligible, int package_c, gint64 now);
void cpu_print_diagnostics(void);
