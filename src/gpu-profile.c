#include "gpu-profile.h"

#include <string.h>

static char *attribute(const char *dir, const char *file) {
    g_autofree char *path = g_build_filename(dir, file, NULL);
    char *value = NULL;
    if (!g_file_get_contents(path, &value, NULL, NULL))
        return NULL;
    return g_strstrip(value);
}

static gboolean matches(const char *dir, const char *file, const char *wanted) {
    g_autofree char *value = attribute(dir, file);
    return g_strcmp0(value, wanted) == 0;
}

char *gpu_find_board(const char *root) {
    g_autofree char *dmi = g_build_filename(root, "sys/class/dmi/id", NULL);
    if (!matches(dmi, "sys_vendor", "Acer") || !matches(dmi, "product_name", "Nitro ANV15-51"))
        return NULL;
    g_autofree char *pci = g_build_filename(root, "sys/bus/pci/devices", NULL);
    g_autoptr(GDir) devices = g_dir_open(pci, 0, NULL);
    if (!devices)
        return NULL;
    g_autofree char *board = NULL;
    const char *name;
    while ((name = g_dir_read_name(devices))) {
        g_autofree char *dir = g_build_filename(pci, name, NULL);
        if (!matches(dir, "vendor", "0x10de"))
            continue;
        g_autofree char *klass = attribute(dir, "class");
        if (!klass || !g_str_has_prefix(klass, "0x03"))
            continue;
        /* WhisperMode operates globally. Avoid ambiguous multi-GPU systems. */
        if (board || !matches(dir, "device", "0x25ac") ||
            !matches(dir, "subsystem_vendor", "0x1025") ||
            !matches(dir, "subsystem_device", "0x171e"))
            return NULL;
        board = g_steal_pointer(&dir);
    }
    return g_steal_pointer(&board);
}

gboolean gpu_is_awake(const char *board) {
    return matches(board, "power/runtime_status", "active");
}

GpuMode gpu_read_mode(const char *root, int ac) {
    /* Restrict the profile source to our own driver, not generic ACPI. */
    g_autofree char *base = g_build_filename(root,
        "sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/platform-profile", NULL);
    g_autoptr(GDir) dir = g_dir_open(base, 0, NULL);
    if (!dir)
        return GPU_DEFAULT;
    const char *entry;
    while ((entry = g_dir_read_name(dir))) {
        if (!g_str_has_prefix(entry, "platform-profile-"))
            continue;
        g_autofree char *path = g_build_filename(base, entry, NULL);
        g_autofree char *profile = attribute(path, "profile");
        if (!profile)
            return GPU_DEFAULT;
        if (!strcmp(profile, "balanced"))
            return GPU_BALANCED;
        if (ac == 1 && !strcmp(profile, "balanced-performance"))
            return GPU_PERFORMANCE;
        if (ac == 1 && !strcmp(profile, "quiet"))
            return GPU_QUIET;
        if (!strcmp(profile, "low-power"))
            return GPU_ECO;
    }
    return GPU_DEFAULT;
}

/* The verified 25AC/171E board has a 100 MHz graphics offset in Extreme.
 * No VRAM offset. Never stack offsets or take over another utility's OC. */
gboolean gpu_sync_clock(ClockState *state, const ClockControl *control, gboolean performance) {
    if (!performance)
        state->overridden = FALSE;
    if ((!performance && !state->owned) || state->overridden)
        return TRUE;

    ClockRange range;
    if (control->read(control->device, &range))
        return FALSE;
    if (state->owned && range.current != 100) {
        state->owned = FALSE;
        if (range.current != 0)
            state->overridden = TRUE;
    }
    if (performance && !state->owned && range.current != 0) {
        state->overridden = TRUE;
        return TRUE;
    }
    if (state->owned == performance)
        return TRUE;

    int target = performance ? 100 : 0;
    if (range.minimum > 0 || range.maximum < target ||
        control->write(control->device, target))
        return FALSE;
    /* Keep ownership until a reset is confirmed, including a failed readback. */
    state->owned = TRUE;
    if (control->read(control->device, &range) || range.current != target)
        return FALSE;
    state->owned = performance;
    return TRUE;
}
