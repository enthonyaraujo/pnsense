#include "power-hold.h"
#include "backend.h"

#define PPD "org.freedesktop.UPower.PowerProfiles"
#define LEGACY_PPD "net.hadess.PowerProfiles"

/* Keep the system's base plan intact. A manual desktop choice revokes our
 * cookie. Do not fight it by requesting Performance again on every tick. */
static void on_signal(GDBusProxy *proxy, const char *sender, const char *signal,
                      GVariant *params, gpointer data) {
    (void)proxy;
    (void)sender;
    PowerHold *hold = data;
    if (g_str_equal(signal, "ProfileReleased") && g_variant_is_of_type(params, G_VARIANT_TYPE("(u)"))) {
        guint32 cookie;
        g_variant_get(params, "(u)", &cookie);
        if (hold->held && cookie == hold->cookie)
            hold->held = FALSE;
    }
}

static void owner_changed(GObject *proxy, GParamSpec *property, gpointer data) {
    (void)property;
    g_autofree char *owner = g_dbus_proxy_get_name_owner(G_DBUS_PROXY(proxy));
    /* Cookies never carry over to another service instance. */
    PowerHold *hold = data;
    hold->held = FALSE;
    hold->attempted = !owner;
}

void power_hold_release(PowerHold *hold) {
    if (hold->proxy) {
        if (hold->held) {
            g_autoptr(GVariant) reply = g_dbus_proxy_call_sync(
                hold->proxy, "ReleaseProfile", g_variant_new("(u)", hold->cookie),
                G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
        }
        /* A private connection also releases a late or unanswered hold when
         * closed. Never close the connection used by UPower or logind. */
        g_dbus_connection_close_sync(g_dbus_proxy_get_connection(hold->proxy), NULL, NULL);
        g_signal_handlers_disconnect_by_data(hold->proxy, hold);
        g_clear_object(&hold->proxy);
    }
    *hold = (PowerHold){0};
}

static GDBusProxy *find_provider(GDBusConnection *bus, const char *name, const char *path) {
    g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_sync(
        bus, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START | G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
        NULL, name, path, name, NULL, NULL);
    g_autofree char *owner = proxy ? g_dbus_proxy_get_name_owner(proxy) : NULL;
    return owner ? g_steal_pointer(&proxy) : NULL;
}

static void request_performance(PowerHold *hold) {
    if (hold->attempted)
        return;
    power_hold_release(hold);
    hold->attempted = TRUE;

    g_autofree char *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    if (!address)
        return;
    g_autoptr(GDBusConnection) bus = g_dbus_connection_new_for_address_sync(
        address, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
        G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, NULL);
    if (!bus)
        return;
    hold->proxy = find_provider(bus, PPD, "/org/freedesktop/UPower/PowerProfiles");
    if (!hold->proxy)
        hold->proxy = find_provider(bus, LEGACY_PPD, "/net/hadess/PowerProfiles");
    if (!hold->proxy) {
        g_message("No running power profiles service. Keeping firmware-only control.");
        return;
    }
    g_signal_connect(hold->proxy, "g-signal", G_CALLBACK(on_signal), hold);
    g_signal_connect(hold->proxy, "notify::g-name-owner", G_CALLBACK(owner_changed), hold);
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = g_dbus_proxy_call_sync(
        hold->proxy, "HoldProfile", g_variant_new("(sss)", "performance",
        "PNSense Performance on AC", "io.github.enthonyaraujo.pnsense"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 4000, NULL, &error);
    if (!reply || !g_variant_is_of_type(reply, G_VARIANT_TYPE("(u)"))) {
        g_message("Performance request unavailable: %s", error ? error->message : "unexpected reply");
        power_hold_release(hold);
        hold->attempted = TRUE;
        return;
    }
    g_variant_get(reply, "(u)", &hold->cookie);
    hold->held = TRUE;
    g_message("Requested Linux Performance for the active AC plan.");
}

/* Two-second samples. Require sustained rendering and thermal headroom.
 * Loss of telemetry is not a reason to keep a high CPU minimum. */
gboolean power_demand_update(PowerDemand *d, int gpu_load, int cpu_temp, gint64 now) {
    if (cpu_temp >= 90)
        d->cooldown_until = now + 60 * G_USEC_PER_SEC;
    if (cpu_temp <= 0 || now < d->cooldown_until || gpu_load < 0 || gpu_load > 100) {
        d->busy = d->idle = 0;
        d->active = FALSE;
    } else if (d->active) {
        d->idle = gpu_load < 20 ? d->idle + 1 : 0;
        if (d->idle >= 3) {
            d->active = FALSE;
            d->idle = 0;
        }
    } else {
        d->busy = gpu_load >= 50 && cpu_temp < 80 ? d->busy + 1 : 0;
        if (d->busy >= 3) {
            d->active = TRUE;
            d->busy = 0;
        }
    }
    return d->active;
}

gboolean power_demand_sample(PowerDemand *d, const char *board) {
    gint64 now = g_get_monotonic_time();
    if (!board || !gpu_is_awake(board)) {
        d->probe_after = 0;
        return power_demand_update(d, -1, -1, now);
    }
    if (now < d->cooldown_until || now < d->probe_after)
        return FALSE;
    int temp = sense_read_package_temp();
    int load = temp > 0 && temp < 90 ? sense_read_awake_gpu_load(board) : -1;
    gboolean boost = power_demand_update(d, load, temp, now);
    /* Leave an idle GPU enough time to enter runtime D3 between probes. */
    if (!boost && load < 20)
        d->probe_after = now + 10 * G_USEC_PER_SEC;
    return boost;
}

void power_hold_sync(PowerHold *hold, int ac, GpuMode mode, const char *saved, gboolean boost) {
    gboolean performance = ac == 1 && mode == GPU_PERFORMANCE &&
                           !g_strcmp0(saved, "balanced-performance");
    gboolean was_held = hold->held;
    if (performance && !boost && !hold->held)
        return; /* Keep a manual cancellation until the user leaves the plan. */
    if (performance && boost)
        request_performance(hold);
    else
        power_hold_release(hold);

    /* TuneD may restore Balanced when unloading a policy. Reconcile only
     * once, during our own transition, never on subsequent polling ticks. */
    if (was_held && !hold->held)
        g_message("Released Linux Performance request.");
    if (was_held == hold->held || ac != 1 ||
        !(performance || (mode == GPU_QUIET && !g_strcmp0(saved, "quiet")) ||
          (mode == GPU_ECO && !g_strcmp0(saved, "low-power"))))
        return;
    if (gpu_read_mode(sense_get_root(), ac) != GPU_BALANCED)
        return;
    char current[64];
    sense_load_power_plans(current, sizeof(current), NULL, 0);
    if (g_strcmp0(current, saved) || sense_read_ac_online() != 1)
        return;
    if (!sense_set_profile(saved, NULL)) {
        g_message("Could not restore the selected thermal profile after a power policy change.");
        power_hold_release(hold);
    }
}
