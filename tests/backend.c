#define _POSIX_C_SOURCE 200809L

#include "adaptive.h"
#include "backend.h"
#include "driver.h"
#include "gpu-profile.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_mock_file(const char *root, const char *rel, const char *content) {
    g_autofree char *full = g_strconcat(root, rel, NULL);
    g_autofree char *dir = g_path_get_dirname(full);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0755), ==, 0);
    GError *err = NULL;
    g_assert_true(g_file_set_contents(full, content, -1, &err));
    g_assert_no_error(err);
}

static void rm_rf(const char *path) {
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir) {
        const char *entry;
        while ((entry = g_dir_read_name(dir)) != NULL) {
            g_autofree char *child = g_build_filename(path, entry, NULL);
            if (g_file_test(child, G_FILE_TEST_IS_DIR))
                rm_rf(child);
            else {
                g_chmod(child, 0600);
                g_unlink(child);
            }
        }
        g_dir_close(dir);
        g_rmdir(path);
    } else {
        g_chmod(path, 0600);
        g_unlink(path);
    }
}

static char *make_mock_root(void) {
    GError *err = NULL;
    char *dir = g_dir_make_tmp("pnsense-test-XXXXXX", &err);
    g_assert_no_error(err);
    g_assert_nonnull(dir);
    return dir;
}

static void setup_full_nitro_mock(const char *root) {
    write_mock_file(root, "/sys/class/dmi/id/sys_vendor", "Acer\n");
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Nitro ANV15-51\n");
    write_mock_file(root, "/sys/class/dmi/id/product_family", "Acer Nitro V 15\n");
    write_mock_file(root, "/sys/class/dmi/id/bios_version", "V1.60\n");
    write_mock_file(root, "/proc/sys/kernel/osrelease", "7.3.8-300.fc45.x86_64\n");
    write_mock_file(root, "/proc/cpuinfo", "processor\t: 0\nmodel name\t: 13th Gen Intel(R) Core(TM) i5-13420H\n");
    write_mock_file(root, "/proc/stat", "cpu  1000 100 500 8000 200 10 20 0 0 0\n");
    write_mock_file(root, "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "3200000\n");
    write_mock_file(root, "/sys/devices/system/cpu/cpu1/cpufreq/scaling_cur_freq", "3600000\n");

    /* Linuwu-Sense nitro_sense + four_zoned_kb + turbo_sense */
    write_mock_file(root, "/sys/module/linuwu_sense/initstate", "live\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/fan_speed", "0,0\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/battery_limiter", "1\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/battery_calibration", "0\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/usb_charging", "20\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/backlight_timeout", "1\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/turbo_sense/turbo_state", "0\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/four_zoned_kb/four_zone_mode", "1,3,100,1,255,0,64\n");
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/four_zoned_kb/per_zone_mode", "ff0000,00ff00,0000ff,ffffff,80\n");

    /* Modern /sys/class/platform-profile */
    write_mock_file(root, "/sys/class/platform-profile/platform-profile-0/name", "acer-wmi\n");
    write_mock_file(root, "/sys/class/platform-profile/platform-profile-0/profile", "balanced\n");
    write_mock_file(root, "/sys/class/platform-profile/platform-profile-0/choices",
                    "low-power quiet balanced balanced-performance performance\n");

    /* Dynamic non-fixed hwmon indices */
    write_mock_file(root, "/sys/class/hwmon/hwmon9/name", "acer\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan1_input", "2450\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan2_input", "2100\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/temp1_input", "51000\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/temp2_input", "44000\n");

    write_mock_file(root, "/sys/class/hwmon/hwmon4/name", "coretemp\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon4/temp1_label", "Package id 0\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon4/temp1_input", "53000\n");

    /* Power supply */
    write_mock_file(root, "/sys/class/power_supply/ACAD/type", "Mains\n");
    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "1\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/type", "Battery\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/capacity", "80\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/status", "Not charging\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/charge_full", "3000000\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/charge_full_design", "3750000\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/cycle_count", "181\n");
    write_mock_file(root, "/sys/class/power_supply/BAT1/voltage_now", "16800000\n");

    /* DRM GPUs (iGPU + suspended dGPU) */
    write_mock_file(root, "/sys/class/drm/card1/device/vendor", "0x8086\n");
    write_mock_file(root, "/sys/class/drm/card1/device/device", "0xa7a8\n");
    write_mock_file(root, "/sys/class/drm/card1/gt_cur_freq_mhz", "450\n");

    write_mock_file(root, "/sys/class/drm/card0/device/vendor", "0x10de\n");
    write_mock_file(root, "/sys/class/drm/card0/device/device", "0x25ac\n");
    write_mock_file(root, "/sys/class/drm/card0/device/power/runtime_status", "suspended\n");

    /* Kernel build headers + installed module */
    write_mock_file(root, "/lib/modules/7.3.8-300.fc45.x86_64/build/Makefile", "# mock\n");
    write_mock_file(root, "/lib/modules/7.3.8-300.fc45.x86_64/extra/linuwu_sense.ko.xz", "mock\n");
    write_mock_file(root, "/var/lib/dkms/status.txt", "linuwu-sense/1.0, 7.3.8-300.fc45.x86_64, x86_64: installed\n");
}

static void test_predator_detection(void) {
    g_autofree char *root = make_mock_root();
    sense_set_root(root);
    g_assert_false(sense_is_predator());
    write_mock_file(root, "/sys/class/dmi/id/sys_vendor", "Acer\n");
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Nitro ANV15-51\n");
    write_mock_file(root, "/sys/class/dmi/id/product_family", "Acer Nitro V 15\n");
    g_assert_false(sense_is_predator());
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Predator PHN16-71\n");
    g_assert_true(sense_is_predator());
    write_mock_file(root, "/sys/class/dmi/id/product_name", "PHN16-71\n");
    write_mock_file(root, "/sys/class/dmi/id/product_family", "PREDATOR HELIOS NEO 16\n");
    g_assert_true(sense_is_predator());
    write_mock_file(root, "/sys/class/dmi/id/product_family", "Acer\n");
    g_assert_false(sense_is_predator());
    write_mock_file(root, "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/predator_sense/fan_speed", "0,0\n");
    g_assert_true(sense_is_predator());
    write_mock_file(root, "/sys/class/dmi/id/sys_vendor", "Other vendor\n");
    g_assert_false(sense_is_predator());
    sense_set_root(NULL);
    rm_rf(root);
}

static void test_fan_parse_and_policy(void) {
    int a = -1, b = -1;
    g_assert_true(sense_parse_fans("50,100\n", &a, &b));
    g_assert_cmpint(a, ==, 50);
    g_assert_cmpint(b, ==, 100);
    g_assert_true(sense_parse_fans("0,0", &a, &b));
    g_assert_cmpint(a, ==, 0);
    g_assert_cmpint(b, ==, 0);
    g_assert_false(sense_parse_fans("50,", &a, &b));
    g_assert_false(sense_parse_fans("50,101", &a, &b));
    g_assert_false(sense_parse_fans("50,70x", &a, &b));
    g_assert_false(sense_parse_fans("-1,70", &a, &b));
    g_assert_false(sense_parse_fans(NULL, &a, &b));

    g_assert_true(sense_valid_fan(0));
    g_assert_true(sense_valid_fan(50));
    g_assert_true(sense_valid_fan(100));
    g_assert_false(sense_valid_fan(1));
    g_assert_false(sense_valid_fan(49));
    g_assert_false(sense_valid_fan(101));
    g_assert_false(sense_valid_fan(-5));

    g_assert_cmpint(sense_classify_fan_mode(0, 0), ==, SENSE_FAN_MODE_AUTO);
    g_assert_cmpint(sense_classify_fan_mode(100, 100), ==, SENSE_FAN_MODE_MAX);
    g_assert_cmpint(sense_classify_fan_mode(70, 0), ==, SENSE_FAN_MODE_CUSTOM);
    g_assert_cmpint(sense_classify_fan_mode(60, 80), ==, SENSE_FAN_MODE_CUSTOM);
    g_assert_cmpint(sense_classify_fan_mode(-1, 0), ==, SENSE_FAN_MODE_UNKNOWN);
}

static void test_rgb_parse_and_validation(void) {
    SenseFourZoneRgb fx;
    g_assert_true(sense_parse_four_zone_rgb("4,5,100,2,255,128,0\n", &fx));
    g_assert_cmpint(fx.mode, ==, 4);
    g_assert_cmpint(fx.speed, ==, 5);
    g_assert_cmpint(fx.brightness, ==, 100);
    g_assert_cmpint(fx.direction, ==, 2);
    g_assert_cmpint(fx.red, ==, 255);
    g_assert_cmpint(fx.green, ==, 128);
    g_assert_cmpint(fx.blue, ==, 0);
    g_assert_true(sense_valid_four_zone_rgb(&fx));

    /* Wave (3) and Shifting (4) require direction 1 or 2 */
    fx.direction = 0;
    g_assert_false(sense_valid_four_zone_rgb(&fx));
    g_assert_false(sense_parse_four_zone_rgb("8,1,50,1,0,0,0", &fx));
    g_assert_false(sense_parse_four_zone_rgb("1,1,101,1,0,0,0", &fx));

    SensePerZoneRgb pz;
    g_assert_true(sense_parse_per_zone_rgb("4287f5,FF5733,33ff57,ff33a6,100\n", &pz));
    g_assert_cmpstr(pz.zone[1], ==, "ff5733");
    g_assert_cmpint(pz.brightness, ==, 100);
    g_assert_true(sense_valid_per_zone_rgb(&pz));
    g_assert_false(sense_parse_per_zone_rgb("gggggg,000000,000000,000000,100", &pz));
    g_assert_false(sense_parse_per_zone_rgb("ffffff,ffffff,ffffff,100", &pz));
}

static void test_hardware_discovery_and_sensors(void) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    sense_set_polkit_helper(NULL, FALSE);

    SenseBackend b;
    SenseSample s;
    sense_init(&b, TRUE);
    sense_read(&b, &s);

    g_assert_true(s.driver);
    g_assert_true(s.module_loaded);
    g_assert_cmpstr(s.sense_family, ==, "nitro_sense");
    g_assert_cmpstr(s.model, ==, "Nitro ANV15-51");
    g_assert_cmpstr(s.cpu_name, ==, "13th Gen Intel(R) Core(TM) i5-13420H");
    g_assert_cmpint(s.rpm[0], ==, 2450);
    g_assert_cmpint(s.rpm[1], ==, 2100);
    g_assert_cmpint(s.fan[0], ==, 0);
    g_assert_cmpint(s.fan[1], ==, 0);
    g_assert_cmpint(s.fan_mode, ==, SENSE_FAN_MODE_AUTO);
    g_assert_cmpint(s.temp[0], ==, 51);
    g_assert_cmpint(s.temp[1], ==, 44);
    g_assert_cmpint(s.freq_mhz[0], ==, 3400);
    g_assert_cmpint(s.ac, ==, 1);
    g_assert_cmpint(s.battery, ==, 80);
    g_assert_cmpint(s.battery_health, ==, 80);
    g_assert_cmpint(s.battery_cycles, ==, 181);
    g_assert_cmpint(s.battery_voltage_mv, ==, 16800);
    g_assert_cmpstr(s.battery_status, ==, "Not charging");
    g_assert_true(s.profile_available);
    g_assert_true(s.profile_modern_api);
    g_assert_cmpstr(s.profile, ==, "balanced");
    g_assert_true(s.has_igpu);
    g_assert_cmpint(s.igpu_freq_mhz, ==, 450);
    g_assert_true(s.has_dgpu);
    /* Suspended dGPU must NOT wake or initialize NVML */
    g_assert_cmpint(s.dgpu_power_state, ==, SENSE_GPU_POWER_SUSPENDED);
    g_assert_false(b.nv_initialized);
    g_assert_true(s.rgb_available);
    g_assert_false(s.rgb_enek5130_hid);
    g_assert_true(s.turbo_available);
    g_assert_cmpint(s.turbo_state, ==, 0);
    g_assert_false(s.coolboost_supported);

    /* Second CPU read verifies real utilization delta */
    write_mock_file(root, "/proc/stat", "cpu  1500 100 700 8300 200 10 20 0 0 0\n");
    sense_read(&b, &s);
    g_assert_cmpint(s.load[0], ==, 70);

    /* Suspend/resume resets CPU baseline so next read does not produce bogus spike */
    sense_on_resume(&b);
    write_mock_file(root, "/proc/stat", "cpu  1600 100 750 8400 200 10 20 0 0 0\n");
    sense_read(&b, &s);
    g_assert_cmpint(s.load[0], ==, SENSE_UNKNOWN);

    sense_close(&b);
    sense_set_root(NULL);
    rm_rf(root);
}

static void test_writes_validation_and_permissions(gconstpointer config_dir) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    sense_set_polkit_helper(NULL, FALSE);

    GError *err = NULL;

    /* Valid fan writes including independent Auto/Custom */
    g_assert_true(sense_set_fans(100, 100, &err));
    g_assert_no_error(err);
    g_assert_true(sense_set_fans(0, 75, &err));
    g_assert_no_error(err);
    g_assert_true(sense_set_fans(65, 0, &err));
    g_assert_no_error(err);
    g_assert_true(sense_set_fans(0, 0, &err));
    g_assert_no_error(err);

    /* Invalid fan speed rejected before touching sysfs */
    g_assert_false(sense_set_fans(30, 80, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    /* Profile switching & AC vs Battery enforcement */
    g_assert_true(sense_set_profile("performance", &err));
    g_assert_no_error(err);
    g_assert_false(sense_set_profile("fake-profile", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    /* Simulate unplugging AC: performance & quiet must be blocked on battery */
    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "0\n");
    g_assert_false(sense_set_profile("performance", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    g_assert_true(sense_set_profile("low-power", &err));
    g_assert_no_error(err);

    /* Battery calibration requires explicit confirmation AND AC power */
    g_assert_false(sense_set_option("battery_calibration", 1, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    g_assert_false(sense_set_battery_calibration(TRUE, FALSE, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    g_assert_false(sense_set_battery_calibration(TRUE, TRUE, &err)); /* still on battery */
    g_assert_nonnull(err);
    g_clear_error(&err);

    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "1\n");
    g_assert_true(sense_set_battery_calibration(TRUE, TRUE, &err));
    g_assert_no_error(err);
    g_assert_cmpint(sense_get_option("battery_calibration"), ==, 1);
    g_assert_true(sense_set_battery_calibration(FALSE, FALSE, &err));
    g_assert_no_error(err);

    /* Standard options & RGB */
    g_assert_true(sense_set_option("battery_limiter", 0, &err));
    g_assert_no_error(err);
    g_assert_true(sense_set_option("usb_charging", 30, &err));
    g_assert_no_error(err);
    g_assert_false(sense_set_option("usb_charging", 25, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);

    SenseFourZoneRgb fx = {.mode = 3, .speed = 4, .brightness = 90, .direction = 2, .red = 0, .green = 0, .blue = 0};
    g_assert_true(sense_set_four_zone_rgb(&fx, &err));
    g_assert_no_error(err);

    SensePerZoneRgb pz = {.zone = {"e23a42", "112233", "445566", "abcdef"}, .brightness = 100};
    g_assert_true(sense_set_per_zone_rgb(&pz, &err));
    g_assert_no_error(err);

    /* Persistent AC/Battery power plans & per-source filtering */
    char ac_p[64], bat_p[64];
    sense_load_power_plans(ac_p, sizeof(ac_p), bat_p, sizeof(bat_p));
    g_assert_cmpstr(ac_p, ==, "");
    g_assert_cmpstr(bat_p, ==, "");
    write_mock_file(config_dir, "/opensense/power_plans.ini", "[power_plans]\nac=quiet\nbattery=balanced\n");
    sense_load_power_plans(ac_p, sizeof(ac_p), bat_p, sizeof(bat_p));
    g_assert_cmpstr(ac_p, ==, "quiet");
    g_assert_cmpstr(bat_p, ==, "balanced");

    g_assert_true(sense_save_power_plan(TRUE, "balanced-performance", &err));
    g_assert_no_error(err);
    /* Battery rejects performance / quiet / balanced-performance */
    g_assert_false(sense_save_power_plan(FALSE, "balanced-performance", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    g_assert_false(sense_save_power_plan(FALSE, "quiet", &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    g_assert_true(sense_save_power_plan(FALSE, "low-power", &err));
    g_assert_no_error(err);

    sense_load_power_plans(ac_p, sizeof(ac_p), bat_p, sizeof(bat_p));
    g_assert_cmpstr(ac_p, ==, "balanced-performance");
    g_assert_cmpstr(bat_p, ==, "low-power");
    rm_rf(config_dir);

    /* Read-only permission rejection */
    g_autofree char *fan_file = g_strconcat(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/fan_speed", NULL);
    g_assert_cmpint(g_chmod(fan_file, 0444), ==, 0);
    g_assert_false(sense_set_fans(80, 80, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    g_chmod(fan_file, 0644);

    sense_set_root(NULL);
    rm_rf(root);
}

static void test_optional_fans(void) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    DriverDiagnostics d;
    driver_diagnose(&d);
    g_assert_cmpint(d.sys2_rpm, ==, SENSE_UNKNOWN);
    g_assert_cmpint(d.gpu2_rpm, ==, SENSE_UNKNOWN);

    write_mock_file(root, "/sys/class/hwmon/hwmon4/fan3_label", "SYS2\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon4/fan3_input", "777\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan3_label", "unrelated\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan3_input", "0\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan4_label", "GPU2\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan4_input", "1823\n");
    driver_diagnose(&d);
    g_assert_cmpint(d.sys2_rpm, ==, SENSE_UNKNOWN);
    g_assert_cmpint(d.gpu2_rpm, ==, 1823);

    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan3_label", "SYS2\n");
    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan4_input", "65535\n");
    driver_diagnose(&d);
    g_assert_cmpint(d.sys2_rpm, ==, 0);
    g_assert_cmpint(d.gpu2_rpm, ==, SENSE_UNKNOWN);

    write_mock_file(root, "/sys/class/hwmon/hwmon9/fan3_input", "3000rpm\n");
    driver_diagnose(&d);
    g_assert_cmpint(d.sys2_rpm, ==, SENSE_UNKNOWN);

    sense_set_root(NULL);
    rm_rf(root);
}

static void test_unconfirmed_fan_mode(void) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    write_mock_file(root, "/sys/module/linuwu_sense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/fan_speed", "");
    SenseBackend b;
    SenseSample s;
    sense_init(&b, FALSE);
    sense_read(&b, &s);
    g_assert_true(s.fan_available);
    g_assert_cmpint(s.fan_mode, ==, SENSE_FAN_MODE_UNKNOWN);
    g_assert_cmpint(s.fan[0], ==, SENSE_UNKNOWN);
    g_assert_cmpint(s.fan[1], ==, SENSE_UNKNOWN);
    g_assert_cmpint(s.rpm[0], ==, 2450);
    g_assert_cmpint(s.rpm[1], ==, 2100);
    sense_close(&b);
    sense_set_root(NULL);
    rm_rf(root);
}

static void test_driver_upgrade(void) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    sense_set_polkit_helper(NULL, FALSE);
    g_autofree char *legacy = g_strconcat(root, "/sys/module/linuwu_sense", NULL);
    g_autofree char *current = g_strconcat(root, "/sys/module/pnsense", NULL);
    g_autofree char *old_ko = g_strconcat(root, "/lib/modules/7.3.8-300.fc45.x86_64/extra/linuwu_sense.ko.xz", NULL);
    g_assert_cmpint(g_unlink(old_ko), ==, 0);
    write_mock_file(root, "/lib/modules/7.3.8-300.fc45.x86_64/updates/dkms/pnsense.ko.zst", "test");
    write_mock_file(root, "/var/lib/dkms/status.txt",
                    "pnsense-driver/0.1.0, 7.3.8-300.fc45.x86_64, x86_64: installed\n");
    write_mock_file(root, "/etc/tmpfiles.d/pnsense.conf", "# Managed by PNSense Driver (pnsense)\n");
    write_mock_file(root, "/etc/udev/rules.d/99-pnsense.rules", "# Managed by PNSense Driver (pnsense)\n");
    DriverDiagnostics d;
    driver_diagnose(&d);
    g_assert_true(d.legacy_module_loaded);
    g_assert_true(d.module_installed);
    g_assert_true(d.dkms_installed_for_running_kernel);
    g_assert_true(d.tmpfiles_configured && d.udev_configured);
    g_assert_nonnull(strstr(d.guidance, "Restart"));
    g_assert_true(sense_set_fans(70, 0, NULL));

    g_autofree char *previous = g_build_filename(root, "sys/module/opensense", NULL);
    g_assert_cmpint(g_rename(legacy, previous), ==, 0);
    driver_diagnose(&d);
    g_assert_true(d.legacy_module_loaded && d.sense_sysfs_present);
    g_assert_nonnull(strstr(d.summary, "OpenSense active"));
    g_assert_true(sense_set_fans(65, 0, NULL));
    g_assert_cmpint(g_rename(previous, current), ==, 0);
    driver_diagnose(&d);
    g_assert_false(d.legacy_module_loaded);
    g_assert_cmpint(d.state, ==, DRIVER_STATE_OPERATIONAL);
    g_assert_true(sense_set_fans(0, 75, NULL));
    SenseBackend b;
    SenseSample s;
    sense_init(&b, FALSE);
    sense_read(&b, &s);
    g_assert_true(s.driver && s.module_loaded && s.rgb_available && s.turbo_available);
    g_assert_cmpint(s.fan[1], ==, 75);
    sense_close(&b);
    sense_set_root(NULL);
    rm_rf(root);
}

static void test_missing_driver_kernel_mismatch_and_legacy_profile(void) {
    g_autofree char *root = make_mock_root();
    write_mock_file(root, "/sys/class/dmi/id/sys_vendor", "Acer\n");
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Nitro ANV15-51\n");
    write_mock_file(root, "/proc/sys/kernel/osrelease", "7.3.8-300.fc45.x86_64\n");
    write_mock_file(root, "/sys/module/acer_wmi/initstate", "live\n");
    write_mock_file(root, "/sys/firmware/acpi/platform_profile", "balanced\n");
    write_mock_file(root, "/sys/firmware/acpi/platform_profile_choices", "low-power balanced performance\n");
    write_mock_file(root, "/sys/class/hidraw/hidraw0/device/uevent", "HID_NAME=ENEK5130 Keyboard\n");
    sense_set_root(root);

    /* Missing driver & stock acer_wmi conflict */
    DriverDiagnostics diag;
    driver_diagnose(&diag);
    g_assert_true(diag.is_acer_hardware);
    g_assert_false(diag.module_loaded);
    g_assert_true(diag.acer_wmi_loaded);
    g_assert_cmpint(diag.state, ==, DRIVER_STATE_CONFLICT_ACER_WMI);

    /* Legacy ACPI platform_profile fallback & unavailable sensors */
    SenseBackend b;
    SenseSample s;
    sense_init(&b, TRUE);
    sense_read(&b, &s);
    g_assert_false(s.driver);
    g_assert_cmpint(s.rpm[0], ==, SENSE_UNKNOWN);
    g_assert_cmpint(s.rpm[1], ==, SENSE_UNKNOWN);
    g_assert_cmpint(s.temp[0], ==, SENSE_UNKNOWN);
    g_assert_cmpint(s.temp[1], ==, SENSE_UNKNOWN);
    g_assert_true(s.profile_available);
    g_assert_false(s.profile_modern_api);
    g_assert_cmpstr(s.profile, ==, "balanced");
    g_assert_true(s.rgb_enek5130_hid);
    sense_close(&b);

    /* Kernel upgrade mismatch: DKMS registered for older kernel only */
    write_mock_file(root, "/var/lib/dkms/status.txt", "linuwu-sense/1.0, 7.3.6-300.fc45.x86_64, x86_64: installed\n");
    driver_diagnose(&diag);
    g_assert_cmpint(diag.state, ==, DRIVER_STATE_KERNEL_MISMATCH);

    /* Secure Boot enabled without MOK keys */
    const unsigned char sb_on[5] = {0x06, 0x00, 0x00, 0x00, 0x01};
    g_autofree char *sb_path = g_strconcat(root, "/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c", NULL);
    g_autofree char *sb_dir = g_path_get_dirname(sb_path);
    g_mkdir_with_parents(sb_dir, 0755);
    g_file_set_contents(sb_path, (const char *)sb_on, sizeof(sb_on), NULL);
    g_autofree char *dkms_txt = g_strconcat(root, "/var/lib/dkms/status.txt", NULL);
    g_unlink(dkms_txt);
    driver_diagnose(&diag);
    g_assert_cmpint(diag.secure_boot, ==, 1);
    if (!diag.mok_keys_present)
        g_assert_cmpint(diag.state, ==, DRIVER_STATE_SECURE_BOOT_BLOCKED);

    sense_set_root(NULL);
    rm_rf(root);
}

static void setup_verified_board(const char *root) {
    write_mock_file(root, "/sys/class/dmi/id/sys_vendor", "Acer\n");
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Nitro ANV15-51\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/class", "0x030000\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/vendor", "0x10de\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/device", "0x25ac\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/subsystem_vendor", "0x1025\n");
    g_assert_null(gpu_find_board(root));
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/subsystem_device", "0x171e\n");
}

static void test_gpu_board_and_profile(void) {
    g_autofree char *root = g_dir_make_tmp("pnsense-gpu-XXXXXX", NULL);
    g_assert_nonnull(root);
    const char *profile = "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/"
                          "platform-profile/platform-profile-0/profile";
    setup_verified_board(root);
    g_autofree char *board = gpu_find_board(root);
    g_assert_nonnull(board);
    g_assert_false(gpu_is_awake(board));
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/power/runtime_status", "suspended\n");
    g_assert_false(gpu_is_awake(board));
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/power/runtime_status", "active\n");
    g_assert_true(gpu_is_awake(board));
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_DEFAULT);
    write_mock_file(root, profile, "balanced\n");
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_BALANCED);
    write_mock_file(root, profile, "balanced-performance\n");
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_PERFORMANCE);
    g_assert_cmpint(gpu_read_mode(root, 0), ==, GPU_DEFAULT);
    g_assert_cmpint(gpu_read_mode(root, -1), ==, GPU_DEFAULT);
    write_mock_file(root, profile, "performance\n");
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_DEFAULT);
    write_mock_file(root, profile, "quiet\n");
    g_assert_cmpint(gpu_read_mode(root, 1), ==, GPU_QUIET);
    g_assert_cmpint(gpu_read_mode(root, 0), ==, GPU_DEFAULT);
    write_mock_file(root, profile, "low-power\n");
    g_assert_cmpint(gpu_read_mode(root, 0), ==, GPU_ECO);
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Nitro ANV15-52\n");
    g_assert_null(gpu_find_board(root));
    write_mock_file(root, "/sys/class/dmi/id/product_name", "Nitro ANV15-51\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/device", "0x25ad\n");
    g_assert_null(gpu_find_board(root));
    write_mock_file(root, "/sys/bus/pci/devices/0000:02:00.0/device", "0x25ac\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:03:00.0/class", "0x030200\n");
    write_mock_file(root, "/sys/bus/pci/devices/0000:03:00.0/vendor", "0x10de\n");
    g_assert_null(gpu_find_board(root));
    rm_rf(root);
}

typedef struct {
    ClockRange range;
    int writes;
    gboolean deny, fail_readback;
} FakeClock;

static int read_offset(void *device, ClockRange *range) {
    FakeClock *gpu = device;
    *range = gpu->range;
    return gpu->fail_readback && gpu->writes;
}

static int write_offset(void *device, int value) {
    FakeClock *gpu = device;
    if (gpu->deny)
        return 1;
    gpu->writes++;
    gpu->range.current = value;
    return 0;
}

static void check_plan_and_offset(const char *root, ClockState *state, FakeClock *gpu,
                                  GpuMode expected, int mhz) {
    ClockControl control = {gpu, read_offset, write_offset};
    GpuMode mode = gpu_read_mode(root, sense_read_ac_online());
    g_assert_cmpint(mode, ==, expected);
    g_assert_true(gpu_sync_clock(state, &control, mode == GPU_PERFORMANCE));
    g_assert_cmpint(gpu->range.current, ==, mhz);
}

static void link_firmware_profile(const char *root) {
    /* The user daemon and the GPU service see the same firmware attribute. */
    g_autofree char *profile = g_build_filename(root, "sys/class/platform-profile",
                                               "platform-profile-0/profile", NULL);
    g_autofree char *dir = g_build_filename(root, "sys/module/pnsense/drivers/platform:acer-wmi",
                                           "acer-wmi/platform-profile/platform-profile-0", NULL);
    g_assert_cmpint(g_mkdir_with_parents(dir, 0755), ==, 0);
    g_autofree char *attr = g_build_filename(dir, "profile", NULL);
    g_assert_cmpint(symlink(profile, attr), ==, 0);
}

static void check_fans(const char *expected) {
    g_autofree char *attr = g_strconcat(sense_get_root(), "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/fan_speed", NULL);
    g_autofree char *pair = NULL;
    g_assert_true(g_file_get_contents(attr, &pair, NULL, NULL));
    g_assert_cmpstr(g_strstrip(pair), ==, expected);
}

static void test_fan_plans(gconstpointer config_dir) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    setup_verified_board(root);
    link_firmware_profile(root);
    write_mock_file(root, "/sys/module/pnsense/initstate", "live\n");
    write_mock_file(root, "/sys/module/pnsense/drivers/platform:acer-wmi/acer-wmi/nitro_sense/fan_speed", "0,0\n");
    sense_set_root(root);
    const char *perf = "balanced-performance";
    g_assert_true(sense_set_fans(0, 75, NULL));
    g_assert_true(sense_save_fan_plan(1, "balanced", 0, 75, NULL));
    g_assert_false(sense_save_fan_plan(1, "balanced", 0, 90, NULL));
    g_assert_true(sense_set_profile(perf, NULL));
    g_assert_true(sense_apply_fan_plan(1, perf, FALSE, NULL));
    check_fans("0,0");
    g_assert_true(sense_set_fans(100, 100, NULL));
    g_assert_true(sense_save_fan_plan(1, perf, 100, 100, NULL));
    g_assert_true(sense_save_power_plan(TRUE, perf, NULL));
    g_assert_true(sense_apply_fan_plan(1, "balanced", TRUE, NULL));
    check_fans("100,100"); /* Ignore an outdated request. */
    g_assert_true(sense_set_profile("balanced", NULL));
    g_assert_true(sense_apply_fan_plan(1, "balanced", FALSE, NULL));
    check_fans("0,75");
    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "0\n");
    g_assert_true(sense_apply_fan_plan(0, "balanced", TRUE, NULL));
    check_fans("0,0");
    int last_ac = 0;
    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "1\n");
    sense_apply_saved_power_plan(&last_ac, FALSE);
    check_fans("100,100");
    g_assert_true(sense_set_fans(65, 0, NULL));
    sense_apply_saved_power_plan(&last_ac, FALSE);
    check_fans("65,0");
    write_mock_file(config_dir, "/pnsense/power_plans.ini", "[fans_ac]\nbalanced-performance=49,99\n");
    g_assert_false(sense_apply_fan_plan(1, perf, TRUE, NULL));
    check_fans("65,0");
    rm_rf(config_dir);
    sense_set_root(NULL);
    rm_rf(root);
}

#define CPU_DIR "/sys/devices/system/cpu/"
#define POLICY CPU_DIR "cpufreq/policy"
#define EPP_FILE "/energy_performance_preference"

static void check_epp(const char *root, const char *expected) {
    for (int i = 0; i < 12; ++i) {
        g_autofree char *path = g_strdup_printf("%s" POLICY "%d" EPP_FILE, root, i);
        g_autofree char *value = NULL;
        g_assert_true(g_file_get_contents(path, &value, NULL, NULL));
        g_assert_cmpstr(g_strstrip(value), ==, expected);
    }
}

static void test_adaptive_cpu(void) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    write_mock_file(root, "/run/pnsense-gpu/cpu-policies", "0");
    write_mock_file(root, CPU_DIR "online", "0-11");
    write_mock_file(root, CPU_DIR "intel_pstate/status", "active");
    write_mock_file(root, "/sys/devices/platform/coretemp.0/hwmon/hwmon8/temp1_label", "Package id 0");
    write_mock_file(root, "/sys/devices/platform/coretemp.0/hwmon/hwmon8/temp1_input", "79500\n");
    g_assert_cmpint(cpu_package_temp(), ==, 79);
    for (int i = 0; i < 12; ++i) {
        g_autofree char *path = g_strdup_printf(POLICY "%d", i);
        g_autofree char *base = g_strconcat(root, path, NULL);
        write_mock_file(base, "/scaling_driver", "intel_pstate");
        write_mock_file(base, "/scaling_governor", "powersave");
        write_mock_file(base, EPP_FILE, "balance_performance");
    }
    CpuPolicy p = {0};
    const gint64 sec = G_USEC_PER_SEC;
    /* Replay the ANV15-51 game trace. A busy RTX must not force the
     * processor to performance, even when the package initially looks cool. */
    for (int i = 0; i < 8; ++i)
        cpu_policy_sync(&p, TRUE, 74, i * sec);
    check_epp(root, "balance_performance");
    const int trace[] = {91, 76, 100, 96, 63};
    for (guint i = 0; i < G_N_ELEMENTS(trace); ++i) {
        cpu_policy_sync(&p, TRUE, trace[i], (8 + i) * sec);
        check_epp(root, "balance_power");
    }
    /* The cool period resets on a single warm reading. */
    cpu_policy_sync(&p, TRUE, 71, 31 * sec);
    cpu_policy_sync(&p, TRUE, 70, 32 * sec);
    cpu_policy_sync(&p, TRUE, 70, 52 * sec - 1);
    check_epp(root, "balance_power");
    cpu_policy_sync(&p, TRUE, 70, 52 * sec);
    check_epp(root, "balance_performance");
    cpu_policy_sync(&p, TRUE, 77, 54 * sec);
    check_epp(root, "balance_performance");
    cpu_policy_sync(&p, TRUE, 78, 55 * sec);
    check_epp(root, "balance_power");
    cpu_policy_sync(&p, TRUE, -1, 56 * sec);
    check_epp(root, "balance_performance");
    cpu_policy_sync(&p, TRUE, 79, 58 * sec);
    p = (CpuPolicy){0};
    cpu_policy_recover(&p);
    check_epp(root, "balance_performance");

    /* On upgrade recover only the old service's recorded performance bit. */
    write_mock_file(root, POLICY "0" EPP_FILE, "performance");
    write_mock_file(root, POLICY "1" EPP_FILE, "performance");
    write_mock_file(root, "/run/pnsense-gpu/cpu-policies", "1");
    cpu_policy_recover(&p);
    g_autofree char *unowned = g_strconcat(root, POLICY "1" EPP_FILE, NULL);
    g_autofree char *value = NULL;
    g_assert_true(g_file_get_contents(unowned, &value, NULL, NULL));
    g_assert_cmpstr(value, ==, "performance");
    write_mock_file(root, POLICY "1" EPP_FILE, "balance_performance");
    check_epp(root, "balance_performance");

    cpu_policy_sync(&p, TRUE, 80, 96 * sec);
    write_mock_file(root, POLICY "4" EPP_FILE, "power");
    cpu_policy_sync(&p, TRUE, 84, 102 * sec);
    g_assert_true(p.overridden);
    g_assert_cmpuint(p.owned, ==, 0);
    g_autofree char *attr = g_strconcat(root, POLICY "4" EPP_FILE, NULL);
    g_autofree char *manual = NULL;
    g_assert_true(g_file_get_contents(attr, &manual, NULL, NULL));
    g_assert_cmpstr(manual, ==, "power");
    cpu_policy_sync(&p, FALSE, -1, 104 * sec);
    /* Preflight succeeds, O_NOFOLLOW rejects policy4 after four writes. */
    g_assert_cmpint(g_unlink(attr), ==, 0);
    g_assert_cmpint(symlink("../policy5" EPP_FILE, attr), ==, 0);
    g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*incomplete*");
    cpu_policy_sync(&p, TRUE, 86, 106 * sec);
    g_test_assert_expected_messages();
    check_epp(root, "balance_performance");
    g_assert_cmpuint(p.owned, ==, 0);
    cpu_policy_sync(&p, FALSE, -1, 112 * sec);
    write_mock_file(root, POLICY "4" EPP_FILE, "balance_performance");
    cpu_policy_sync(&p, TRUE, 86, 114 * sec);
    check_epp(root, "balance_power");
    cpu_policy_sync(&p, FALSE, 90, 120 * sec);
    check_epp(root, "balance_performance");
    write_mock_file(root, POLICY "4/scaling_governor", "performance");
    cpu_policy_sync(&p, TRUE, 86, 130 * sec);
    check_epp(root, "balance_performance");
    write_mock_file(root, POLICY "4/scaling_governor", "powersave");
    cpu_policy_sync(&p, FALSE, -1, 136 * sec);
    write_mock_file(root, "/proc/cpuinfo", "other CPU");
    cpu_policy_sync(&p, TRUE, 86, 138 * sec);
    check_epp(root, "balance_performance");
    sense_set_root(NULL);
    rm_rf(root);
}

static void test_performance_power_plan(gconstpointer config_dir) {
    g_autofree char *root = make_mock_root();
    setup_full_nitro_mock(root);
    sense_set_root(root);
    g_assert_true(sense_save_power_plan(TRUE, "balanced-performance", NULL));
    g_assert_true(sense_save_power_plan(FALSE, "low-power", NULL));

    link_firmware_profile(root);
    int last_ac = -1;
    FakeClock gpu = {.range = {0, -1000, 1000}};
    ClockState state = {0};
    sense_apply_saved_power_plan(&last_ac, TRUE);
    check_plan_and_offset(root, &state, &gpu, GPU_PERFORMANCE, 100);

    /* CPU throttling and UPower notifications on unchanged AC are not
     * requests to switch the Acer plan or drop the graphics offset. */
    write_mock_file(root, "/sys/class/hwmon/hwmon4/temp1_input", "95000\n");
    write_mock_file(root, "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "900000\n");
    sense_apply_saved_power_plan(&last_ac, FALSE);
    check_plan_and_offset(root, &state, &gpu, GPU_PERFORMANCE, 100);
    g_assert_cmpint(gpu.writes, ==, 1);

    /* A real source change releases the offset, and reconnecting restores it. */
    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "0\n");
    sense_apply_saved_power_plan(&last_ac, FALSE);
    check_plan_and_offset(root, &state, &gpu, GPU_ECO, 0);
    write_mock_file(root, "/sys/class/power_supply/ACAD/online", "1\n");
    sense_apply_saved_power_plan(&last_ac, FALSE);
    check_plan_and_offset(root, &state, &gpu, GPU_PERFORMANCE, 100);

    /* Respect a manual change until the next explicit restore event. */
    g_assert_true(sense_set_profile("balanced", NULL));
    sense_apply_saved_power_plan(&last_ac, FALSE);
    check_plan_and_offset(root, &state, &gpu, GPU_BALANCED, 0);
    sense_apply_saved_power_plan(&last_ac, TRUE);
    check_plan_and_offset(root, &state, &gpu, GPU_PERFORMANCE, 100);

    rm_rf(config_dir);
    sense_set_root(NULL);
    rm_rf(root);
}

static void test_gpu_transitions(void) {
    FakeClock gpu = {.range = {0, -1000, 1000}};
    ClockControl control = {&gpu, read_offset, write_offset};
    ClockState state = {0};
    g_assert_true(gpu_sync_clock(&state, &control, TRUE));
    g_assert_true(state.owned);
    g_assert_cmpint(gpu.range.current, ==, 100);
    g_assert_true(gpu_sync_clock(&state, &control, TRUE));
    g_assert_cmpint(gpu.writes, ==, 1);
    g_assert_true(gpu_sync_clock(&state, &control, FALSE));
    g_assert_cmpint(gpu.range.current, ==, 0);
    g_assert_false(state.owned);
    gpu.range.maximum = 90;
    g_assert_false(gpu_sync_clock(&state, &control, TRUE));
    g_assert_cmpint(gpu.writes, ==, 2);
    gpu.range.maximum = 1000;
    gpu.deny = TRUE;
    g_assert_false(gpu_sync_clock(&state, &control, TRUE));
    g_assert_false(state.owned);
    gpu.deny = FALSE;
    gpu.writes = 0;
    gpu.fail_readback = TRUE;
    g_assert_false(gpu_sync_clock(&state, &control, TRUE));
    g_assert_true(state.owned);
    gpu.fail_readback = FALSE;
    g_assert_true(gpu_sync_clock(&state, &control, FALSE));
    g_assert_cmpint(gpu.range.current, ==, 0);
    gpu.range.current = 100; /* Identical value, set by a different utility. */
    g_assert_true(gpu_sync_clock(&state, &control, TRUE));
    g_assert_true(gpu_sync_clock(&state, &control, FALSE));
    g_assert_cmpint(gpu.range.current, ==, 100);
    gpu.range.current = 0;
    g_assert_true(gpu_sync_clock(&state, &control, TRUE));
    gpu.range.current = 65;
    g_assert_true(gpu_sync_clock(&state, &control, FALSE));
    g_assert_false(state.owned);
    g_assert_cmpint(gpu.range.current, ==, 65);
}

int main(int argc, char **argv) {
    g_test_init(&argc, &argv, NULL);
    /* Set once before GIO starts worker threads. Each plan test cleans up its files. */
    g_autofree char *tmp = make_mock_root();
    g_autofree char *config_dir = g_build_filename(tmp, "config", NULL);
    g_setenv("PNSENSE_CONFIG_DIR", config_dir, TRUE);
    g_test_add_func("/sense/hardware/predator_detection", test_predator_detection);
    g_test_add_func("/sense/fans/parse_and_policy", test_fan_parse_and_policy);
    g_test_add_func("/sense/fans/optional_channels", test_optional_fans);
    g_test_add_func("/sense/fans/unconfirmed", test_unconfirmed_fan_mode);
    g_test_add_func("/sense/rgb/parse_and_validation", test_rgb_parse_and_validation);
    g_test_add_func("/sense/integration/discovery_and_sensors", test_hardware_discovery_and_sensors);
    g_test_add_data_func("/sense/integration/writes_and_permissions", config_dir, test_writes_validation_and_permissions);
    g_test_add_func("/sense/driver/missing_mismatch_and_legacy", test_missing_driver_kernel_mismatch_and_legacy_profile);
    g_test_add_func("/sense/driver/upgrade", test_driver_upgrade);
    g_test_add_func("/sense/gpu/model_and_mode", test_gpu_board_and_profile);
    g_test_add_func("/sense/gpu/offsets", test_gpu_transitions);
    g_test_add_data_func("/sense/power/performance_plan", config_dir, test_performance_power_plan);
    g_test_add_data_func("/sense/power/fan_plans", config_dir, test_fan_plans);
    g_test_add_func("/sense/power/adaptive_cpu", test_adaptive_cpu);
    int result = g_test_run();
    rm_rf(tmp);
    return result;
}
