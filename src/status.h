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

/* Entry names of a sysfs class directory (grows as needed). */
struct status_names {
    char (*v)[64];
    int n, cap;
};

/* How often the sampler looks for new devices even if nothing it cached
 * has disappeared. */
#define STATUS_REDISCOVER_MS 60000

/* Sampling state kept between calls: CPU and traffic rates, and which
 * devices to read. Finding the devices costs many more file reads than
 * reading them, so it is done once and repeated only every
 * STATUS_REDISCOVER_MS, when a cached device disappears, or (for power
 * supplies and network interfaces, which come and go) when the names in
 * their directory change. */
/* The parts of a sample, for status_sample_set_wanted(). */
enum {
    STATUS_BATTERY   = 1u << 0,
    STATUS_BACKLIGHT = 1u << 1,
    STATUS_CPU       = 1u << 2,
    STATUS_MEM       = 1u << 3,
    STATUS_DISK      = 1u << 4,
    STATUS_WIFI      = 1u << 5,
    STATUS_VPN       = 1u << 6,
    STATUS_TEMP      = 1u << 7,
    STATUS_ALL       = (1u << 8) - 1
};
struct status_sampler {
    char root[256];
    char disk_path[256];
    unsigned wanted;            /* STATUS_* read by status_sample() */
    uint64_t cpu_busy, cpu_total;
    bool have_cpu;
    struct netdev wifi_last;
    uint64_t wifi_ms;           /* when wifi_last was read */
    /* Discovery cache. */
    bool found;
    uint64_t found_ms;
    unsigned found_parts;       /* STATUS_* looked for since found_ms */
    struct status_names supplies, net;    /* this sample's directory listings */
    uint64_t supplies_sig, net_sig;       /* ...and their hashes at discovery */
    struct status_names bats, mains;      /* system batteries, AC adapters */
    char backlight[64];                   /* "" = none */
    char wifi_if[64];                     /* "" = none */
    struct status_names zones;            /* thermal zones */
    char temp_zone[64];                   /* CPU package zone; "" = use the hottest */
};

void status_sampler_init(struct status_sampler *s, const char *root, const char *disk_path);
void status_sampler_free(struct status_sampler *s);

/* Which parts status_sample() reads (STATUS_ALL until set). The battery
 * is always read: the effects_battery rule needs it. Parts left out keep
 * their last values in struct status. */
void status_sample_set_wanted(struct status_sampler *s, unsigned parts);
/* Refresh the wanted file-based parts at monotonic time now_ms. */
void status_sample(struct status_sampler *s, struct status *st, uint64_t now_ms);
/* Refresh every part once, whatever is wanted (for readers that show
 * everything, like get_status). */
void status_sample_all(struct status_sampler *s, struct status *st, uint64_t now_ms);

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
