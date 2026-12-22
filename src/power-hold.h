#pragma once

#include <gio/gio.h>

/* Owned by the user service, independent of the GTK window and NVML. */
typedef struct {
    GDBusProxy *proxy;
    guint32 cookie;
    gboolean held;
    guint64 request;
    int last_ac;
    guint settle_id;
    int settle_ac;
    char settle_plan[64];
} PowerHold;

void power_hold_sync(PowerHold *hold, gboolean restore);
void power_hold_clear(PowerHold *hold);

/* Read-only snapshot for the Driver tab. Call off the GTK thread. */
void power_hold_diagnose(char *summary, gsize size);
