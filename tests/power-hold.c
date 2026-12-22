#define _XOPEN_SOURCE 700
#include "backend.h"
#include "power-hold.h"
#include "gpu-profile.h"

#include <glib/gstdio.h>
#include <ftw.h>
#include <unistd.h>

#define NAME "org.freedesktop.UPower.PowerProfiles"
#define PATH "/org/freedesktop/UPower/PowerProfiles"
#define LEGACY "net.hadess.PowerProfiles"
#define PERF "balanced-performance"
#define PLATFORM "/sys/class/platform-profile/platform-profile-0"
#define DRIVER "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/platform-profile"

static const char xml[] =
    "<node><interface name='" NAME "'>"
    "<method name='HoldProfile'><arg type='s'/><arg type='s'/><arg type='s'/>"
    "<arg type='u' direction='out'/></method>"
    "<method name='ReleaseProfile'><arg type='u'/></method>"
    "<property name='ActiveProfile' type='s' access='read'/>"
    "<property name='Profiles' type='aa{sv}' access='read'/>"
    "<property name='ActiveProfileHolds' type='aa{sv}' access='read'/>"
    "<signal name='ProfileReleased'><arg type='u'/></signal>"
    "</interface></node>";

static gint requests, releases, deny, conflict, unsupported;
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
    (void)bus; (void)sender; (void)path; (void)iface; (void)data;
    if (g_str_equal(name, "HoldProfile")) {
        const char *profile, *reason, *app;
        g_variant_get(args, "(&s&s&s)", &profile, &reason, &app);
        g_assert_cmpstr(profile, ==, "performance");
        g_assert_cmpstr(app, ==, "io.github.enthonyaraujo.pnsense");
        g_atomic_int_inc(&requests);
        if (g_atomic_int_get(&deny)) {
            g_dbus_method_invocation_return_dbus_error(call, NAME ".Denied", "denied");
            return;
        }
        put(PLATFORM "/profile", "balanced\n"); /* TuneD resets the Acer profile */
        g_dbus_method_invocation_return_value(call, g_variant_new("(u)", 42u));
    } else {
        guint32 cookie;
        g_variant_get(args, "(u)", &cookie);
        g_assert_cmpuint(cookie, ==, 42);
        g_atomic_int_inc(&releases);
        put(PLATFORM "/profile", "balanced\n");
        g_dbus_method_invocation_return_value(call, NULL);
    }
}

static GVariant *property(GDBusConnection *bus, const char *sender, const char *path,
                          const char *iface, const char *key, GError **error, gpointer data) {
    (void)bus; (void)sender; (void)path; (void)iface; (void)error; (void)data;
    if (g_str_equal(key, "Profiles"))
        return g_variant_new_parsed(g_atomic_int_get(&unsupported) ?
            "[{'Profile': <'balanced'>, 'Driver': <'tuned'>}]" :
            "[{'Profile': <'performance'>, 'Driver': <'tuned'>}]");
    if (g_str_equal(key, "ActiveProfileHolds"))
        return g_variant_new_parsed(g_atomic_int_get(&unsupported) ? "@aa{sv} []" :
            "[{'Profile': <'performance'>, 'ApplicationId': <'io.github.enthonyaraujo.pnsense'>}]");
    if (g_atomic_int_get(&unsupported))
        return g_variant_new_string("balanced");
    g_assert_cmpstr(key, ==, "ActiveProfile");
    return g_variant_new_string(g_atomic_int_get(&conflict) ? "power-saver" : "performance");
}

static gpointer provider(gpointer data) {
    g_autoptr(GMainContext) context = g_main_context_new();
    g_main_context_push_thread_default(context);
    g_autoptr(GMainLoop) loop = g_main_loop_new(context, FALSE);
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    g_assert_nonnull(bus);
    g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(xml, NULL);
    static const GDBusInterfaceVTable table = {.method_call = method, .get_property = property};
    /* The cold-start fixture only exports the older D-Bus API. */
    if (!data) {
        g_free(info->interfaces[0]->name);
        info->interfaces[0]->name = g_strdup(LEGACY);
    }
    guint id = g_dbus_connection_register_object(bus, data ? PATH : "/net/hadess/PowerProfiles", info->interfaces[0], &table, NULL, NULL, NULL);
    g_assert_cmpuint(id, >, 0);
    g_autoptr(GVariant) result = g_dbus_connection_call_sync(
        bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "RequestName", g_variant_new("(su)", data ? NAME : LEGACY, 0u), G_VARIANT_TYPE("(u)"),
        G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    g_assert_nonnull(result);
    if (data)
        g_async_queue_push(data, g_main_loop_ref(loop));
    g_main_loop_run(loop);
    g_dbus_connection_unregister_object(bus, id);
    g_main_context_pop_thread_default(context);
    return NULL;
}

static void select_plan(const char *plan) {
    g_assert_true(sense_set_profile(plan, NULL));
    g_assert_true(sense_save_power_plan(TRUE, plan, NULL));
}

static void drain_for(gint64 ms) {
    gint64 until = g_get_monotonic_time() + ms * 1000;
    do {
        while (g_main_context_iteration(NULL, FALSE)) {}
        g_usleep(1000);
    } while (g_get_monotonic_time() < until);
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
    put(PLATFORM "/name", "acer-wmi");
    put(PLATFORM "/choices", "low-power quiet balanced balanced-performance");
    put(PLATFORM "/profile", PERF);
    put(DRIVER "/.test", "");
    g_autofree char *target = g_strconcat(root, PLATFORM, NULL);
    g_autofree char *link = g_strconcat(root, DRIVER "/platform-profile-0", NULL);
    g_assert_cmpint(symlink(target, link), ==, 0);
    g_assert_true(sense_save_power_plan(TRUE, PERF, NULL));

    g_autoptr(GTestDBus) daemon = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(daemon);
    g_setenv("DBUS_SYSTEM_BUS_ADDRESS", g_test_dbus_get_bus_address(daemon), TRUE);
    PowerHold hold = {.last_ac = -1};
    char summary[320];
    power_hold_diagnose(summary, sizeof(summary));
    g_assert_nonnull(strstr(summary, "No PowerProfiles"));
    power_hold_sync(&hold, TRUE);
    g_assert_false(hold.held); /* No provider */
    power_hold_clear(&hold);

    g_autoptr(GAsyncQueue) ready = g_async_queue_new();
    GThread *thread = g_thread_new("profiles", provider, ready);
    g_autoptr(GMainLoop) loop = g_async_queue_pop(ready);
    g_atomic_int_set(&unsupported, TRUE);
    power_hold_diagnose(summary, sizeof(summary));
    g_assert_nonnull(strstr(summary, "balanced (TuneD)"));
    g_assert_nonnull(strstr(summary, "unavailable"));
    g_atomic_int_set(&unsupported, FALSE);
    put("/pnsense/power_plans.ini", "[power_plans]\nac=balanced-performance\nbattery=low-power\n");
    power_hold_sync(&hold, TRUE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 0); /* pre-upgrade plan */
    select_plan(PERF);
    power_hold_sync(&hold, FALSE);
    g_assert_true(hold.held);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_PERFORMANCE);
    power_hold_diagnose(summary, sizeof(summary));
    g_assert_nonnull(strstr(summary, "held by PNSense"));
    put(PLATFORM "/profile", "balanced\n"); /* delayed TuneD callback */
    drain_for(750);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_PERFORMANCE);
    power_hold_sync(&hold, FALSE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 1);

    select_plan("quiet");
    power_hold_sync(&hold, FALSE);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 1);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_QUIET);
    select_plan(PERF);
    power_hold_sync(&hold, FALSE);
    g_assert_true(hold.held);
    put("/sys/class/power_supply/AC/online", "0");
    power_hold_sync(&hold, FALSE);
    g_assert_false(hold.held);
    g_assert_cmpint(gpu_read_mode(root, 0), ==, GPU_ECO);
    put("/sys/class/power_supply/AC/online", "1");
    power_hold_sync(&hold, FALSE);
    g_assert_true(hold.held);

    /* The desktop revokes the cookie. Only an explicit new click reacquires it. */
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    g_assert_true(g_dbus_connection_emit_signal(bus, NULL, PATH, NAME, "ProfileReleased",
                                               g_variant_new("(u)", 42u), NULL));
    drain_for(150);
    g_assert_false(hold.held);
    power_hold_sync(&hold, FALSE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 3);
    g_atomic_int_set(&deny, TRUE);
    select_plan(PERF);
    power_hold_sync(&hold, FALSE);
    g_assert_false(hold.held);
    power_hold_sync(&hold, FALSE);
    g_assert_cmpint(g_atomic_int_get(&requests), ==, 4);
    g_atomic_int_set(&deny, FALSE);
    g_atomic_int_set(&conflict, TRUE);
    power_hold_diagnose(summary, sizeof(summary));
    g_assert_nonnull(strstr(summary, "request overridden"));
    select_plan(PERF);
    power_hold_sync(&hold, FALSE);
    g_assert_false(hold.held);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 3);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_PERFORMANCE);
    g_atomic_int_set(&conflict, FALSE);
    select_plan(PERF);
    power_hold_sync(&hold, FALSE);
    g_assert_true(hold.held);
    /* An older delayed confirmation must never replay a previous plan. */
    select_plan("balanced");
    drain_for(750);
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_BALANCED);
    power_hold_sync(&hold, FALSE);
    g_assert_false(hold.held);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 4);
    select_plan(PERF);
    power_hold_sync(&hold, FALSE);
    g_assert_true(hold.held);
    power_hold_clear(&hold);
    g_assert_cmpint(g_atomic_int_get(&releases), ==, 5);
    g_main_loop_quit(loop);
    g_thread_join(thread);
    g_clear_object(&bus);
    g_test_dbus_down(daemon);
    /* A fresh installation may have an activatable but idle service. */
    g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
    g_autofree char *quoted = g_shell_quote(exe);
    g_autofree char *quoted_root = g_shell_quote(root);
    g_autofree char *service = g_strdup_printf(
        "[D-BUS Service]\nName=" LEGACY "\nExec=%s --provider %s\n", quoted, quoted_root);
    put("/" LEGACY ".service", service);
    g_clear_object(&daemon);
    daemon = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_add_service_dir(daemon, root);
    g_test_dbus_up(daemon);
    g_setenv("DBUS_SYSTEM_BUS_ADDRESS", g_test_dbus_get_bus_address(daemon), TRUE);
    power_hold_diagnose(summary, sizeof(summary));
    g_assert_nonnull(strstr(summary, "inactive"));
    power_hold_sync(&hold, TRUE);
    g_assert_true(hold.held);
    power_hold_clear(&hold);
    g_test_dbus_down(daemon);
    sense_set_root(NULL);
    g_assert_cmpint(nftw(root, remove_fixture, 16, FTW_DEPTH | FTW_PHYS), ==, 0);
}

int main(int argc, char **argv) {
    if (argc == 3 && g_str_equal(argv[1], "--provider")) {
        root = argv[2];
        provider(NULL);
        return 0;
    }
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/power/desktop-performance", test_hold);
    return g_test_run();
}
