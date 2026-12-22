#include "power-hold.h"
#include "backend.h"
#include "gpu-profile.h"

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

static GDBusProxy *find_provider(GDBusConnection *bus, const char *name, const char *path) {
    g_autoptr(GDBusProxy) proxy = g_dbus_proxy_new_sync(
        bus, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START | G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
        NULL, name, path, name, NULL, NULL);
    g_autofree char *owner = proxy ? g_dbus_proxy_get_name_owner(proxy) : NULL;
    return owner ? g_steal_pointer(&proxy) : NULL;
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
    hold->proxy = find_provider(bus, PPD, "/org/freedesktop/UPower/PowerProfiles");
    if (!hold->proxy)
        hold->proxy = find_provider(bus, LEGACY_PPD, "/net/hadess/PowerProfiles");
    if (!hold->proxy) {
        g_message("No running power profiles service. Keeping firmware-only control.");
        return FALSE;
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
