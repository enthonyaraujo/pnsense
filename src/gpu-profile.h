#pragma once

#include <glib.h>

typedef enum {
    GPU_DEFAULT,
    GPU_BALANCED,
    GPU_PERFORMANCE,
    GPU_QUIET,
    GPU_ECO,
} GpuMode;

/* Identify a verified laptop + graphics board, never just a marketing name. */
char *gpu_find_board(const char *root);
GpuMode gpu_read_mode(const char *root, int ac);
gboolean gpu_is_awake(const char *board);

typedef struct {
    int current, minimum, maximum;
} ClockRange;

typedef struct {
    void *device;
    int (*read)(void *device, ClockRange *range);
    int (*write)(void *device, int mhz);
} ClockControl;

typedef struct {
    gboolean owned;
    gboolean overridden;
} ClockState;

gboolean gpu_sync_clock(ClockState *state, const ClockControl *control, gboolean performance);
