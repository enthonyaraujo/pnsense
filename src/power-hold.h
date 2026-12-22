#pragma once

#include "gpu-profile.h"
#include <gio/gio.h>

typedef struct {
    GDBusProxy *proxy;
    guint32 cookie;
    gboolean held;
    gboolean attempted;
} PowerHold;

typedef struct {
    unsigned busy, idle;
    gboolean active;
    gint64 cooldown_until;
    gint64 probe_after;
} PowerDemand;

gboolean power_demand_update(PowerDemand *demand, int gpu_load, int cpu_temp, gint64 now);
gboolean power_demand_sample(PowerDemand *demand, const char *board);

/* Called only by the user service on a verified board. */
void power_hold_sync(PowerHold *hold, int ac, GpuMode mode, const char *saved, gboolean boost);
void power_hold_release(PowerHold *hold);
