#pragma once

#include "gpu-profile.h"
#include <gio/gio.h>

typedef struct {
    GDBusProxy *proxy;
    guint32 cookie;
    gboolean held;
    gboolean attempted;
} PowerHold;

/* Called only by the user service on a verified board. */
void power_hold_sync(PowerHold *hold, int ac, GpuMode mode, const char *saved);
void power_hold_release(PowerHold *hold);
