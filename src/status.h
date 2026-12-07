/* System status for the bar: battery, backlight, CPU, memory, disk, Wi-Fi,
 * VPN, temperature, volume and the clock.
 *
 * File-based providers read under a root directory ("" = the real system)
 * so tests can point them at a fake /sys and /proc. Volume comes from
 * libpulse (see volume.c) and Wi-Fi SSIDs from nl80211 (see wifi.c).
 */
#ifndef DECKWM_STATUS_H
#define DECKWM_STATUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct json_writer;

struct battery {
    bool present;
    int percent;
    enum { BAT_UNKNOWN, BAT_CHARGING, BAT_DISCHARGING, BAT_FULL, BAT_NOT_CHARGING } state;
    int minutes_left;           /* to empty or to full; -1 unknown */
    bool ac_online;
    double watts;               /* draw (discharging) or charge rate */
};

struct netdev {
    char name[32];
    bool up;
    uint64_t rx_bytes, tx_bytes;
    double rx_kbs, tx_kbs;      /* rates since the last sample */
};

struct wifi {
    bool present;
    char iface[32];
    char ssid[64];              /* "" if unknown or not associated */
    bool connected;
    int signal_dbm;             /* 0 = unknown */
    int quality;                /* 0-100 from /proc/net/wireless, -1 unknown */
    double rx_kbs, tx_kbs;
};

struct status {
    struct battery bat;
    int backlight_percent;      /* -1 = no backlight */
    double cpu_percent;         /* all cores, since the last sample */
    uint64_t mem_total_kb, mem_avail_kb;
    uint64_t disk_total_kb, disk_free_kb;
    struct wifi wifi;
    char vpn[32];               /* name of an up VPN interface, "" = none */
    double temp_c;              /* -1 = unknown */
    /* Volume (from volume.c). */
    bool volume_known;
    int volume_percent;
    bool muted;
    bool mic_muted;
};

/* Sampling state kept between calls (CPU and traffic rates). */
struct status_sampler {
    char root[256];
    char disk_path[256];
    uint64_t cpu_busy, cpu_total;
    bool have_cpu;
    struct netdev wifi_last;
    uint64_t last_ms;
};

void status_sampler_init(struct status_sampler *s, const char *root, const char *disk_path);

/* Refresh everything file-based at monotonic time now_ms. */
void status_sample(struct status_sampler *s, struct status *st, uint64_t now_ms);

/* Individual providers (also used by tests). */
void status_read_battery(const char *root, struct battery *b);
int status_read_backlight(const char *root);
bool status_read_cpu(const char *root, uint64_t *busy, uint64_t *total);
void status_read_mem(const char *root, uint64_t *total_kb, uint64_t *avail_kb);
void status_read_wifi(const char *root, struct wifi *w, struct netdev *dev);
void status_read_vpn(const char *root, char *out, size_t len);
double status_read_temp(const char *root);

void status_dump(struct json_writer *w, const struct status *st);

#endif
