#define _XOPEN_SOURCE 700
#include "backend.h"
#include "power-hold.h"

#include <glib/gstdio.h>
#include <ftw.h>
#include <unistd.h>

#define NAME "org.freedesktop.UPower.PowerProfiles"
#define PATH "/org/freedesktop/UPower/PowerProfiles"
#define PERF "balanced-performance"
#define PLATFORM "/sys/class/platform-profile/platform-profile-0"
#define DRIVER "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/platform-profile"

static const char xml[] =
    "<node><interface name='" NAME "'>"
    "<method name='HoldProfile'><arg type='s'/><arg type='s'/><arg type='s'/>"
    "<arg type='u' direction='out'/></method>"
    "<method name='ReleaseProfile'><arg type='u'/></method>"
    "<signal name='ProfileReleased'><arg type='u'/></signal>"
    "</interface></node>";

static gint requests, releases;
static const char *root;

static void put(const char *file, const char *value) {
    g_autofree char *path = g_strconcat(root, file, NULL);
    g_autofree char *dir = g_path_get_dirname(path);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
    g_assert_true(g_file_set_contents(path, value, -1, NULL));
}

static void method(GDBusConnection *bus, const char *sender, const char *path,
                   const char *iface, const char *name, GVariant *args,
                   GDBusMethodInvocation *call, gpointer data) {
    (void)data;
    if (g_str_equal(name, "HoldProfile")) {
        const char *profile, *reason, *app;
        g_variant_get(args, "(&s&s&s)", &profile, &reason, &app);
        g_assert_cmpstr(profile, ==, "performance");
        g_assert_cmpstr(app, ==, "io.github.enthonyaraujo.pnsense");
        gint n = g_atomic_int_add(&requests, 1);
        if (n == 0)
            put(PLATFORM "/profile", "balanced\n"); /* TuneD unloading its base policy */
        if (n == 2) {
            g_dbus_method_invocation_return_dbus_error(call, NAME ".Denied", "denied");
            return;
        }
        g_dbus_method_invocation_return_value(call, g_variant_new("(u)", 42u));
        if (n == 1)
            g_dbus_connection_emit_signal(bus, sender, path, iface, "ProfileReleased",
                                          g_variant_new("(u)", 42u), NULL);
    } else {
        guint32 cookie;
        g_variant_get(args, "(u)", &cookie);
        g_assert_cmpuint(cookie, ==, 42);
        if (g_atomic_int_add(&releases, 1) == 1)
            put(PLATFORM "/profile", "balanced\n");
        g_dbus_method_invocation_return_value(call, NULL);
    }
}

static gpointer exercise(gpointer data) {
    g_autoptr(GMainContext) context = g_main_context_new();
    g_main_context_push_thread_default(context);
    PowerHold hold = {0};
    power_hold_sync(&hold, 0, GPU_PERFORMANCE, PERF, TRUE);
    power_hold_sync(&hold, -1, GPU_PERFORMANCE, PERF, TRUE);
    power_hold_sync(&hold, 1, GPU_DEFAULT, PERF, TRUE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, "balanced", TRUE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, FALSE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 0);

    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_true(hold.held);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_PERFORMANCE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 1);
    power_hold_sync(&hold, 0, GPU_DEFAULT, "balanced", TRUE);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 1);

    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    while (hold.held)
        g_main_context_iteration(context, TRUE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, FALSE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 2);
    power_hold_release(&hold);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 1);

    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_false(hold.held);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 3);
    power_hold_release(&hold);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, FALSE);
    g_assert_false(hold.held);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_PERFORMANCE);
    power_hold_sync(&hold, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_true(hold.held);
    power_hold_sync(&hold, 1, GPU_BALANCED, "balanced", FALSE);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 3);
    g_main_context_pop_thread_default(context);
    g_main_loop_quit(data);
    return NULL;
}

static int remove_fixture(const char *path, const struct stat *st, int type, struct FTW *info) {
    (void)st;
    (void)type;
    (void)info;
    return g_remove(path);
}

static void test_hold(void) {
    if (geteuid() == 0) {
        g_test_skip("The hardware backend refuses root writes.");
        return;
    }
    g_autofree char *tmp = g_dir_make_tmp("pnsense-hold-XXXXXX", NULL);
    root = tmp;
    g_assert_nonnull(root);
    sense_set_root(root);
    g_setenv("PNSENSE_CONFIG_DIR", root, TRUE);
    put("/sys/class/power_supply/AC/type", "Mains");
    put("/sys/class/power_supply/AC/online", "1");
    g_assert_cmpint(sense_read_package_temp(), ==, SENSE_UNKNOWN);
    const char *temp = "/sys/devices/platform/coretemp.0/hwmon/hwmon13/temp1_input";
    put("/sys/devices/platform/coretemp.0/hwmon/hwmon13/temp1_label", "Package id 0\n");
    put(temp, "bad");
    g_assert_cmpint(sense_read_package_temp(), ==, SENSE_UNKNOWN);
    put(temp, "71000");
    g_assert_cmpint(sense_read_package_temp(), ==, 71);
    put(PLATFORM "/name", "acer-wmi");
    put(PLATFORM "/choices", "balanced balanced-performance");
    put(PLATFORM "/profile", PERF);
    put(DRIVER "/.test", "");
    g_autofree char *target = g_strconcat(root, PLATFORM, NULL);
    g_autofree char *link = g_strconcat(root, DRIVER "/platform-profile-0", NULL);
    g_assert_cmpint(symlink(target, link), ==, 0);
    g_assert_true(sense_save_power_plan(TRUE, PERF, NULL));

    g_autoptr(GTestDBus) daemon = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(daemon);
    g_setenv("DBUS_SYSTEM_BUS_ADDRESS", g_test_dbus_get_bus_address(daemon), TRUE);
    PowerHold absent = {0};
    power_hold_sync(&absent, 1, GPU_PERFORMANCE, PERF, TRUE);
    g_assert_false(absent.held);
    power_hold_release(&absent);
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    g_assert_nonnull(bus);
    g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(xml, NULL);
    static const GDBusInterfaceVTable table = {.method_call = method};
    guint id = g_dbus_connection_register_object(bus, PATH, info->interfaces[0], &table, NULL, NULL, NULL);
    g_assert_cmpuint(id, >, 0);
    g_autoptr(GVariant) result = g_dbus_connection_call_sync(
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "RequestName", g_variant_new("(su)", NAME, 0u), G_VARIANT_TYPE("(u)"),
        G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    g_assert_nonnull(result);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    GThread *client = g_thread_new("client", exercise, loop);
    g_main_loop_run(loop);
    g_thread_join(client);
    g_dbus_connection_unregister_object(bus, id);
    g_clear_object(&bus);
    g_test_dbus_down(daemon);
    g_assert_cmpint(nftw(root, remove_fixture, 16, FTW_DEPTH | FTW_PHYS), ==, 0);
}

static void test_demand(void) {
    PowerDemand d = {0};
    for (int i = 0; i < 6; ++i) {
        g_assert_false(power_demand_update(&d, 0, 60, 0));
        g_assert_false(power_demand_update(&d, 100, 81, 0));
    }
    g_assert_false(power_demand_update(&d, 99, 69, 0));
    g_assert_false(power_demand_update(&d, 49, 69, 0));
    g_assert_false(power_demand_update(&d, 50, 79, 0));
    g_assert_false(power_demand_update(&d, 60, 77, 0));
    g_assert_true(power_demand_update(&d, 70, 75, 0));
    g_assert_true(power_demand_update(&d, 30, 86, 0));
    g_assert_true(power_demand_update(&d, 0, 85, 0));
    g_assert_true(power_demand_update(&d, 0, 85, 0));
    g_assert_false(power_demand_update(&d, 0, 85, 0));
    d.active = TRUE;
    g_assert_false(power_demand_update(&d, 100, 90, 0));
    for (int i = 1; i < 60; i++)
        g_assert_false(power_demand_update(&d, 100, 70, i * G_USEC_PER_SEC));
    g_assert_false(power_demand_update(&d, 100, 70, 60 * G_USEC_PER_SEC));
    g_assert_false(power_demand_update(&d, 100, 70, 62 * G_USEC_PER_SEC));
    g_assert_true(power_demand_update(&d, 100, 70, 64 * G_USEC_PER_SEC));
    g_assert_false(power_demand_update(&d, 100, -1, 66 * G_USEC_PER_SEC));
    d.active = TRUE;
    g_assert_false(power_demand_update(&d, -1, 65, 68 * G_USEC_PER_SEC));
}

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/power/hold", test_hold);
    g_test_add_func("/power/demand", test_demand);
    return g_test_run();
}
