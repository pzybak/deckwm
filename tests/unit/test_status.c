#include "status.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static char root[] = "/tmp/deckwm-sys-XXXXXX";

/* Write `text` to root/path, creating directories. */
static void put(const char *path, const char *text)
{
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, path);
    for (char *p = full + strlen(root) + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(full, 0700);
            *p = '/';
        }
    }
    FILE *f = fopen(full, "w");
    fputs(text, f);
    fclose(f);
}

static void wipe(void)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'/*", root);
    if (system(cmd) != 0)
        abort();
}

TEST(t490_battery_discharging)
{
    wipe();
    /* Energy-based battery as on a T490 (µWh, µW). */
    put("/sys/class/power_supply/BAT0/type", "Battery\n");
    put("/sys/class/power_supply/BAT0/status", "Discharging\n");
    put("/sys/class/power_supply/BAT0/energy_now", "37000000\n");
    put("/sys/class/power_supply/BAT0/energy_full", "50000000\n");
    put("/sys/class/power_supply/BAT0/power_now", "9250000\n");
    put("/sys/class/power_supply/BAT0/capacity", "74\n");
    put("/sys/class/power_supply/AC/type", "Mains\n");
    put("/sys/class/power_supply/AC/online", "0\n");
    /* A wireless mouse's battery must not count. */
    put("/sys/class/power_supply/hidpp_battery_0/type", "Battery\n");
    put("/sys/class/power_supply/hidpp_battery_0/scope", "Device\n");
    put("/sys/class/power_supply/hidpp_battery_0/capacity", "5\n");
    struct battery b;
    status_read_battery(root, &b);
    CHECK(b.present);
    CHECK_EQ_INT(b.percent, 74);
    CHECK(b.state == BAT_DISCHARGING);
    CHECK_EQ_INT(b.minutes_left, 240);   /* 37 Wh / 9.25 W = 4 h */
    CHECK(!b.ac_online);
    CHECK(b.watts > 9.2 && b.watts < 9.3);
}

TEST(two_batteries_charging_by_charge)
{
    wipe();
    put("/sys/class/power_supply/BAT0/type", "Battery\n");
    put("/sys/class/power_supply/BAT0/status", "Charging\n");
    put("/sys/class/power_supply/BAT0/charge_now", "1000000\n");
    put("/sys/class/power_supply/BAT0/charge_full", "2000000\n");
    put("/sys/class/power_supply/BAT0/current_now", "1000000\n");
    put("/sys/class/power_supply/BAT1/type", "Battery\n");
    put("/sys/class/power_supply/BAT1/status", "Unknown\n");
    put("/sys/class/power_supply/BAT1/charge_now", "2000000\n");
    put("/sys/class/power_supply/BAT1/charge_full", "2000000\n");
    put("/sys/class/power_supply/AC/type", "Mains\n");
    put("/sys/class/power_supply/AC/online", "1\n");
    struct battery b;
    status_read_battery(root, &b);
    CHECK_EQ_INT(b.percent, 75);
    CHECK(b.state == BAT_CHARGING);
    CHECK_EQ_INT(b.minutes_left, 60);
    CHECK(b.ac_online);
}

TEST(no_battery_desktop)
{
    wipe();
    put("/sys/class/power_supply/AC/type", "Mains\n");
    struct battery b;
    status_read_battery(root, &b);
    CHECK(!b.present);
}

TEST(backlight)
{
    wipe();
    CHECK_EQ_INT(status_read_backlight(root), -1);
    put("/sys/class/backlight/intel_backlight/brightness", "9000\n");
    put("/sys/class/backlight/intel_backlight/actual_brightness", "4800\n");
    put("/sys/class/backlight/intel_backlight/max_brightness", "19200\n");
    CHECK_EQ_INT(status_read_backlight(root), 25);
}

TEST(cpu_and_memory)
{
    wipe();
    put("/proc/stat", "cpu  100 0 100 800 0 0 0 0 0 0\ncpu0 1 2 3 4\n");
    put("/proc/meminfo", "MemTotal:       16000000 kB\nMemFree:  100 kB\n"
                         "MemAvailable:    9000000 kB\n");
    struct status_sampler s;
    struct status st = { 0 };
    status_sampler_init(&s, root, "/");
    status_sample(&s, &st, 1000);
    put("/proc/stat", "cpu  200 0 200 900 0 0 0 0 0 0\n");
    status_sample(&s, &st, 3000);
    /* 200 busy of 300 new ticks. */
    CHECK(st.cpu_percent > 66.6 && st.cpu_percent < 66.7);
    CHECK_EQ_INT(st.mem_total_kb, 16000000);
    CHECK_EQ_INT(st.mem_avail_kb, 9000000);
}

TEST(wifi_signal_and_traffic)
{
    wipe();
    put("/sys/class/net/lo/operstate", "unknown\n");
    put("/sys/class/net/wlp61s0/operstate", "up\n");
    put("/sys/class/net/wlp61s0/wireless/x", "");
    put("/sys/class/net/wlp61s0/statistics/rx_bytes", "1000000\n");
    put("/sys/class/net/wlp61s0/statistics/tx_bytes", "500000\n");
    put("/proc/net/wireless",
        "Inter-| sta-|   Quality        |   Discarded packets\n"
        " face | tus | link level noise |  nwid  crypt   frag  retry   misc | beacon | 22\n"
        "wlp61s0: 0000   49.  -61.  -256        0      0      0      0     44        0\n");
    put("/proc/stat", "cpu 1 1 1 1\n");
    struct status_sampler s;
    struct status st = { 0 };
    status_sampler_init(&s, root, "/");
    status_sample(&s, &st, 1000);
    CHECK(st.wifi.present && st.wifi.connected);
    CHECK_EQ_STR(st.wifi.iface, "wlp61s0");
    CHECK_EQ_INT(st.wifi.signal_dbm, -61);
    CHECK_EQ_INT(st.wifi.quality, 70);
    put("/sys/class/net/wlp61s0/statistics/rx_bytes", "1348160\n");   /* +340 KiB */
    put("/sys/class/net/wlp61s0/statistics/tx_bytes", "512288\n");    /* +12 KiB */
    status_sample(&s, &st, 2000);
    CHECK(st.wifi.rx_kbs > 339.9 && st.wifi.rx_kbs < 340.1);
    CHECK(st.wifi.tx_kbs > 11.9 && st.wifi.tx_kbs < 12.1);
    /* Disconnected. */
    put("/sys/class/net/wlp61s0/operstate", "down\n");
    status_sample(&s, &st, 3000);
    CHECK(!st.wifi.connected);
}

TEST(vpn_detection)
{
    wipe();
    char v[32];
    put("/sys/class/net/wlan0/operstate", "up\n");
    status_read_vpn(root, v, sizeof v);
    CHECK_EQ_STR(v, "");
    put("/sys/class/net/wg0/operstate", "unknown\n");
    status_read_vpn(root, v, sizeof v);
    CHECK_EQ_STR(v, "wg0");
    put("/sys/class/net/wg0/operstate", "down\n");
    status_read_vpn(root, v, sizeof v);
    CHECK_EQ_STR(v, "");
}

TEST(temperature_prefers_cpu_package)
{
    wipe();
    CHECK(status_read_temp(root) < 0);
    put("/sys/class/thermal/thermal_zone0/type", "acpitz\n");
    put("/sys/class/thermal/thermal_zone0/temp", "70000\n");
    put("/sys/class/thermal/thermal_zone1/type", "x86_pkg_temp\n");
    put("/sys/class/thermal/thermal_zone1/temp", "52000\n");
    CHECK(status_read_temp(root) == 52.0);
}

int main(void)
{
    if (!mkdtemp(root))
        return 1;
    RUN(t490_battery_discharging);
    RUN(two_batteries_charging_by_charge);
    RUN(no_battery_desktop);
    RUN(backlight);
    RUN(cpu_and_memory);
    RUN(wifi_signal_and_traffic);
    RUN(vpn_detection);
    RUN(temperature_prefers_cpu_package);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0)
        return 1;
    return test_summary();
}
