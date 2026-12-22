#define _POSIX_C_SOURCE 200809L
#include "backend.h"
#include "adaptive.h"
#include "gpu-profile.h"

#include <dlfcn.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <string.h>

#define OWNER_FILE "/run/pnsense-gpu/owner"

/* NVML nvmlClockOffset_v1_t. Zero selects graphics and P0. Load at runtime
 * so packages remain usable without the NVIDIA driver or CUDA SDK. */
typedef struct {
    unsigned version, type, pstate;
    int mhz, minimum, maximum;
} Offset;
G_STATIC_ASSERT(sizeof(Offset) == 24);

typedef struct { unsigned gpu, memory; } Utilization;

typedef struct {
    int (*init)(void);
    int (*shutdown)(void);
    int (*lookup)(const char *, void **);
    int (*get)(void *, Offset *);
    int (*set)(void *, Offset *);
    int (*util)(void *, Utilization *);
    int (*power)(void *, unsigned *);
    int (*limit)(void *, unsigned *);
    void *device;
} Nvml;

static int read_clock(void *data, ClockRange *range) {
    Nvml *nv = data;
    Offset offset = {.version = (1u << 24) | sizeof(Offset)};
    int status = nv->get(nv->device, &offset);
    if (!status)
        *range = (ClockRange){offset.mhz, offset.minimum, offset.maximum};
    return status;
}

static int write_clock(void *data, int mhz) {
    Nvml *nv = data;
    Offset offset = {.version = (1u << 24) | sizeof(Offset), .mhz = mhz};
    return nv->set(nv->device, &offset);
}

typedef struct {
    GMainLoop *loop;
    const char *board;
    const char *bus_id;
    ClockState state;
    CpuPolicy cpu;
    gint64 next_probe;
    gboolean awake, failed;
    gint64 retry_after;
    GpuMode mode;
    Nvml nv;
} Service;

static GpuMode current_mode(void) {
    return gpu_read_mode("/", sense_read_ac_online());
}

/* A short-lived NVML client only while the dGPU is already awake. The
 * graphics offset has its own lifetime, independent of the CPU policy. */
static void sync_cpu(Service *s, gboolean eligible) {
    gint64 now = g_get_monotonic_time();
    if (!eligible || s->cpu.overridden || now < s->cpu.cooldown) {
        cpu_policy_sync(&s->cpu, eligible, -1, -1, now);
        s->next_probe = 0;
        return;
    }
    if (!s->cpu.owned && now < s->next_probe)
        return;
    int temp = cpu_package_temp();
    int load = -1;
    Nvml *nv = &s->nv;
    if (temp > 0 && temp < 90 && nv->util && gpu_is_awake(s->board) && !nv->init()) {
        Utilization util = {0};
        if (!nv->lookup(s->bus_id, &nv->device) && !nv->util(nv->device, &util) && util.gpu <= 100)
            load = (int)util.gpu;
        nv->shutdown();
    }
    cpu_policy_sync(&s->cpu, current_mode() == GPU_PERFORMANCE, load, temp, now);
    s->next_probe = now + (load < 25 ? 10 : 0) * G_USEC_PER_SEC;
}

/* No persistent NVML client. A handle held between checks prevents runtime D3. */
static gboolean sync_gpu(Service *s, gboolean performance) {
    Nvml *nv = &s->nv;
    g_autofree char *board = gpu_find_board("/");
    if (g_strcmp0(board, s->board) != 0)
        return FALSE;
    if (nv->init())
        return FALSE;
    gboolean ok = FALSE;
    if (!nv->lookup(s->bus_id, &nv->device)) {
        ClockControl control = {nv, read_clock, write_clock};
        gboolean was_owned = s->state.owned;
        /* Recheck after driver initialization, which can take several seconds. */
        if (performance && current_mode() != GPU_PERFORMANCE)
            performance = FALSE;
        ok = gpu_sync_clock(&s->state, &control, performance);
        /* A service restart must not turn our own offset into an apparently
         * pre-existing manual setting. The directory is root-only and volatile. */
        if (was_owned != s->state.owned) {
            if (s->state.owned) {
                if (!g_file_set_contents(OWNER_FILE, s->bus_id, -1, NULL)) {
                    gpu_sync_clock(&s->state, &control, FALSE);
                    ok = FALSE;
                }
            } else {
                g_unlink(OWNER_FILE);
            }
        }
        if (ok && was_owned != s->state.owned)
            g_message("GPU %s: %s", s->bus_id, s->state.owned ?
                      "Performance +100 MHz confirmed" : "Performance offset released");
    }
    nv->shutdown();
    return ok;
}

static gboolean tick(gpointer data) {
    Service *s = data;
    GpuMode mode = current_mode();
    gboolean awake = gpu_is_awake(s->board);
    gboolean changed = mode != s->mode || s->awake != awake;
    s->mode = mode;
    s->awake = awake;
    sync_cpu(s, mode == GPU_PERFORMANCE && awake);
    if (mode != GPU_PERFORMANCE)
        s->state.overridden = FALSE;
    if (!awake || (!changed && (!s->failed || g_get_monotonic_time() < s->retry_after)) ||
        (mode != GPU_PERFORMANCE && !s->state.owned))
        return G_SOURCE_CONTINUE;
    gboolean ok = sync_gpu(s, mode == GPU_PERFORMANCE);
    if (!ok && !s->failed)
        g_warning("GPU %s: cannot confirm graphics offset. Check NVML support, limits and permissions.",
                  s->bus_id);
    s->failed = !ok;
    if (!ok)
        s->retry_after = g_get_monotonic_time() + (s->state.owned ? 2 : 60) * G_USEC_PER_SEC;
    return G_SOURCE_CONTINUE;
}

static gboolean stop_service(gpointer data) {
    g_main_loop_quit(data);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv) {
    gboolean check = argc == 2 && !strcmp(argv[1], "--check");
    if (argc != 1 && !check)
        return 2;
    g_autofree char *board = gpu_find_board("/");
    if (!board) {
        if (check)
            g_print("No verified NVIDIA board for this laptop.\n");
        return 0;
    }
    g_autofree char *bus = g_path_get_basename(board);
    Service s = {.board = board, .bus_id = bus};
    if (!check)
        cpu_policy_recover(&s.cpu);
    void *lib = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return check ? 1 : 0;
#define LOAD(field, name) do { \
    void *sym = dlsym(lib, name); \
    if (!sym) { dlclose(lib); return check ? 1 : 0; } \
    memcpy(&s.nv.field, &sym, sizeof(s.nv.field)); \
} while (0)
    LOAD(init, "nvmlInit_v2");
    LOAD(shutdown, "nvmlShutdown");
    LOAD(lookup, "nvmlDeviceGetHandleByPciBusId_v2");
    LOAD(get, "nvmlDeviceGetClockOffsets");
    LOAD(set, "nvmlDeviceSetClockOffsets");
#undef LOAD
    void *sym = dlsym(lib, "nvmlDeviceGetUtilizationRates");
    memcpy(&s.nv.util, &sym, sizeof(s.nv.util));
    if (check) {
        cpu_print_diagnostics();
        ClockRange range;
        gboolean ok = FALSE;
        if (s.nv.init() == 0) {
            ok = s.nv.lookup(bus, &s.nv.device) == 0 && read_clock(&s.nv, &range) == 0;
            if (ok)
                g_print("%s graphics P0: %+d MHz, range [%d, %d] MHz.\n",
                        bus, range.current, range.minimum, range.maximum);
            sym = dlsym(lib, "nvmlDeviceGetPowerUsage");
            memcpy(&s.nv.power, &sym, sizeof(s.nv.power));
            sym = dlsym(lib, "nvmlDeviceGetEnforcedPowerLimit");
            memcpy(&s.nv.limit, &sym, sizeof(s.nv.limit));
            unsigned mw;
            if (ok && s.nv.power && !s.nv.power(s.nv.device, &mw))
                g_print("GPU power: %.2f W\n", mw / 1000.0);
            if (ok && s.nv.limit && !s.nv.limit(s.nv.device, &mw))
                g_print("GPU enforced limit: %.2f W\n", mw / 1000.0);
            s.nv.shutdown();
        }
        dlclose(lib);
        return ok ? 0 : 1;
    }
    g_autofree char *owner = NULL;
    s.state.owned = g_file_get_contents(OWNER_FILE, &owner, NULL, NULL) &&
                    g_strcmp0(owner, bus) == 0;
    s.loop = g_main_loop_new(NULL, FALSE);
    guint term = g_unix_signal_add(SIGTERM, stop_service, s.loop);
    guint interrupt = g_unix_signal_add(SIGINT, stop_service, s.loop);
    guint timer = g_timeout_add_seconds(2, tick, &s);
    tick(&s);
    g_main_loop_run(s.loop);
    g_source_remove(timer);
    g_source_remove(term);
    g_source_remove(interrupt);
    cpu_policy_sync(&s.cpu, FALSE, -1, -1, g_get_monotonic_time());
    if (s.state.owned && !sync_gpu(&s, FALSE))
        g_warning("Could not confirm graphics offset restoration on shutdown.");
    g_main_loop_unref(s.loop);
    dlclose(lib);
    return 0;
}
