#include "power-hold.h"
#include "backend.h"
#include "gpu-profile.h"

#define APP_ID "io.github.enthonyaraujo.pnsense"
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
        if (hold->held && cookie == hold->cookie) {
            g_clear_handle_id(&hold->settle_id, g_source_remove);
            hold->held = FALSE;
            g_message("Linux Performance request revoked by the desktop.");
        }
    }
}

static void owner_changed(GObject *proxy, GParamSpec *property, gpointer data) {
    (void)property;
    (void)proxy;
    /* Cookies never carry over to another service instance. */
    PowerHold *hold = data;
    g_clear_handle_id(&hold->settle_id, g_source_remove);
    hold->held = FALSE;
}

static void release(PowerHold *hold) {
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
    hold->held = FALSE;
}

static const struct {
    const char *name, *path;
} providers[] = {
    {PPD, "/org/freedesktop/UPower/PowerProfiles"},
    {LEGACY_PPD, "/net/hadess/PowerProfiles"},
};

static GDBusProxy *find_provider(GDBusConnection *bus, gboolean activate) {
    /* Prefer either running API over starting another power manager. Only a
     * Performance selection may wake a provider through its D-Bus service. */
    for (int start = 0; start <= activate; start++) {
        for (gsize i = 0; i < G_N_ELEMENTS(providers); i++) {
            const char *name = providers[i].name;
            if (start) {
                g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
                    bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                    "StartServiceByName", g_variant_new("(su)", name, 0u), G_VARIANT_TYPE("(u)"),
                    G_DBUS_CALL_FLAGS_NONE, 4000, NULL, NULL);
                if (!reply)
                    continue;
            }
            g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_sync(
                bus, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START | G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
                NULL, name, providers[i].path, name, NULL, NULL);
            g_autofree char *owner = proxy ? g_dbus_proxy_get_name_owner(proxy) : NULL;
            if (owner)
                return g_steal_pointer(&proxy);
        }
    }
    return NULL;
}

static gboolean offers_service(GDBusConnection *bus) {
    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "ListActivatableNames", NULL, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
    if (!reply)
        return FALSE;
    g_auto(GStrv) names = NULL;
    g_variant_get(reply, "(^as)", &names);
    return g_strv_contains((const char *const *)names, PPD) ||
           g_strv_contains((const char *const *)names, LEGACY_PPD);
}

void power_hold_diagnose(char *summary, gsize size) {
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    g_autoptr(GDBusProxy) proxy = bus ? find_provider(bus, FALSE) : NULL;
    if (!proxy) {
        g_strlcpy(summary, !bus ? "Linux · System bus unavailable" :
                  offers_service(bus) ? "Linux · PowerProfiles inactive. AC Performance requests activation." :
                  "Linux · No PowerProfiles service. Firmware control only.", size);
        return;
    }
    g_autoptr(GVariant) reply = g_dbus_proxy_call_sync(
        proxy, "org.freedesktop.DBus.Properties.GetAll",
        g_variant_new("(s)", g_dbus_proxy_get_interface_name(proxy)),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
    if (!reply || !g_variant_is_of_type(reply, G_VARIANT_TYPE("(a{sv})"))) {
        g_strlcpy(summary, "Linux · Unable to read PowerProfiles", size);
        return;
    }

    g_autoptr(GVariant) props = g_variant_get_child_value(reply, 0);
    const char *active = "unknown", *driver = "PowerProfiles", *degraded = "";
    g_variant_lookup(props, "ActiveProfile", "&s", &active);
    g_variant_lookup(props, "PerformanceDegraded", "&s", &degraded);
    g_autoptr(GVariant) profiles = g_variant_lookup_value(props, "Profiles", G_VARIANT_TYPE("aa{sv}"));
    g_autoptr(GVariant) holds = g_variant_lookup_value(props, "ActiveProfileHolds", G_VARIANT_TYPE("aa{sv}"));
    gboolean available = FALSE, held = FALSE;
    for (gsize i = 0; profiles && i < g_variant_n_children(profiles); i++) {
        g_autoptr(GVariant) item = g_variant_get_child_value(profiles, i);
        const char *profile;
        if (!g_variant_lookup(item, "Profile", "&s", &profile))
            continue;
        if (g_str_equal(profile, active) && !g_variant_lookup(item, "Driver", "&s", &driver))
            g_variant_lookup(item, "CpuDriver", "&s", &driver);
        if (g_str_equal(profile, "performance"))
            available = TRUE;
    }
    for (gsize i = 0; holds && i < g_variant_n_children(holds); i++) {
        g_autoptr(GVariant) item = g_variant_get_child_value(holds, i);
        const char *app, *profile;
        if (g_variant_lookup(item, "ApplicationId", "&s", &app) && g_str_equal(app, APP_ID) &&
            g_variant_lookup(item, "Profile", "&s", &profile) && g_str_equal(profile, "performance"))
            held = TRUE;
    }
    g_snprintf(summary, size, "Linux · %s (%s)\nPerformance · %s%s%s",
               active, g_str_equal(driver, "tuned") ? "TuneD" : driver,
               held ? (g_str_equal(active, "performance") ? "held by PNSense" : "request overridden") :
               !profiles ? "availability unknown" : !available ? "unavailable" :
               !holds ? "available, hold unknown" : "available, no PNSense hold",
               *degraded ? " · " : "", degraded);
}

/* Return whether TuneD may have changed the firmware profile, even if
 * another hold ultimately won the desktop policy. */
static gboolean request_performance(PowerHold *hold) {
    release(hold);

    g_autofree char *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    if (!address)
        return FALSE;
    g_autoptr(GDBusConnection) bus = g_dbus_connection_new_for_address_sync(
        address, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
        G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, NULL);
    if (!bus)
        return FALSE;
    hold->proxy = find_provider(bus, TRUE);
    if (!hold->proxy) {
        g_message("No running power profiles service. Keeping firmware-only control.");
        return FALSE;
    }
    g_signal_connect(hold->proxy, "g-signal", G_CALLBACK(on_signal), hold);
    g_signal_connect(hold->proxy, "notify::g-name-owner", G_CALLBACK(owner_changed), hold);
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = g_dbus_proxy_call_sync(
        hold->proxy, "HoldProfile", g_variant_new("(sss)", "performance",
        "PNSense Performance on AC", APP_ID),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 4000, NULL, &error);
    if (!reply || !g_variant_is_of_type(reply, G_VARIANT_TYPE("(u)"))) {
        g_message("Performance request unavailable: %s", error ? error->message : "unexpected reply");
        release(hold);
        return FALSE;
    }
    g_variant_get(reply, "(u)", &hold->cookie);
    hold->held = TRUE;
    /* A competing power-saver hold can win even if HoldProfile succeeded. */
    g_autoptr(GVariant) active = g_dbus_proxy_call_sync(
        hold->proxy, "org.freedesktop.DBus.Properties.Get",
        g_variant_new("(ss)", g_dbus_proxy_get_interface_name(hold->proxy), "ActiveProfile"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
    g_autoptr(GVariant) value = NULL;
    if (active && g_variant_is_of_type(active, G_VARIANT_TYPE("(v)")))
        g_variant_get(active, "(v)", &value);
    if (!value || !g_variant_is_of_type(value, G_VARIANT_TYPE_STRING) ||
        !g_str_equal(g_variant_get_string(value, NULL), "performance")) {
        g_message("Linux Performance was not confirmed. Keeping firmware-only control.");
        release(hold);
    } else {
        g_message("Linux Performance confirmed for the AC plan.");
    }
    return TRUE;
}

/* TuneD may restore its old ACPI profile while switching policies, including
 * shortly after the D-Bus reply. Only repair the plan that initiated this
 * transition. Never replay a saved plan on ordinary monitoring ticks. */
static void confirm_plan(PowerHold *hold) {
    char mains[64], battery[64];
    int ac = sense_read_ac_online();
    if (ac != hold->settle_ac)
        return;
    guint64 request = sense_load_power_plans(mains, sizeof(mains), battery, sizeof(battery));
    const char *target = ac == 1 ? mains : battery;
    if (request != hold->request || !g_str_equal(target, hold->settle_plan))
        return;
    char path[512];
    g_autofree char *current = NULL;
    if (!sense_find_platform_profile(path, sizeof(path), NULL, 0, NULL) ||
        !g_file_get_contents(path, &current, NULL, NULL))
        return;
    g_strstrip(current);
    if (!g_str_equal(current, target) &&
        (g_str_equal(current, "balanced") || g_str_equal(current, "performance")))
        sense_apply_saved_power_plan(&ac, TRUE);
}

static gboolean settle(gpointer data) {
    PowerHold *hold = data;
    hold->settle_id = 0;
    confirm_plan(hold);
    return G_SOURCE_REMOVE;
}

void power_hold_sync(PowerHold *hold, gboolean restore) {
    int ac = sense_read_ac_online();
    gboolean transition = restore || ac != hold->last_ac;
    if (ac != 1 && ac != 0) {
        power_hold_clear(hold);
        return;
    }

    char mains[64], battery[64];
    guint64 request = sense_load_power_plans(mains, sizeof(mains), battery, sizeof(battery));
    const char *target = ac == 1 ? mains : battery;
    gboolean selected = request != hold->request;
    if (transition || selected)
        g_clear_handle_id(&hold->settle_id, g_source_remove);
    hold->request = request;
    hold->last_ac = ac;

    gboolean was_held = hold->held;
    if (transition) {
        if (ac == 0)
            release(hold);
        sense_apply_saved_power_plan(&hold->last_ac, TRUE);
    }
    if (hold->settle_id)
        return;

    gboolean performance = ac == 1 && request && g_str_equal(target, "balanced-performance") &&
                           gpu_read_mode(sense_get_root(), ac) == GPU_PERFORMANCE;
    if (performance) {
        if (hold->held || (!transition && !selected) || !request_performance(hold))
            return;
    } else {
        release(hold);
        if (!was_held || (!transition && !selected))
            return;
    }

    if (!sense_profile_allowed_on_power(target, ac))
        return;
    hold->settle_ac = ac;
    g_strlcpy(hold->settle_plan, target, sizeof(hold->settle_plan));
    confirm_plan(hold);
    hold->settle_id = g_timeout_add(650, settle, hold);
}

void power_hold_clear(PowerHold *hold) {
    g_clear_handle_id(&hold->settle_id, g_source_remove);
    release(hold);
    *hold = (PowerHold){.last_ac = -1};
}
