#include "status.h"
#include "json.h"

#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <unistd.h>

/* Read root+path into out (at most len-1 bytes, NUL-terminated). Returns
 * the length or -1. Plain open/read: these files are tiny, and stdio
 * would add an allocation and an fstat to every one of them. */
static ssize_t read_all(const char *root, const char *path, char *out, size_t len)
{
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, path);
    int fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t n = 0;
    while (n < len - 1) {
        ssize_t r = read(fd, out + n, len - 1 - n);
        if (r <= 0) {
            if (r < 0 && !n) {
                close(fd);
                return -1;
            }
            break;
        }
        n += (size_t)r;
    }
    close(fd);
    out[n] = '\0';
    return (ssize_t)n;
}

/* The first line of a file. */
static bool read_str(const char *root, const char *path, char *out, size_t len)
{
    if (read_all(root, path, out, len) <= 0)
        return false;
    out[strcspn(out, "\n")] = '\0';
    return true;
}

static bool read_ll(const char *root, const char *path, long long *v)
{
    char buf[64];
    if (!read_str(root, path, buf, sizeof buf))
        return false;
    char *end;
    *v = strtoll(buf, &end, 10);
    return end != buf;
}

/* Copy a name, cutting it to fit. */
static void set_name(char *dst, size_t len, const char *src)
{
    size_t n = strnlen(src, len - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---------- directory listings ---------- */

static bool names_add(struct status_names *l, const char *name)
{
    size_t len = strlen(name);
    /* Longer than any device name the kernel makes: not something we
     * read, and a cut name would point at the wrong files. */
    if (len >= sizeof *l->v)
        return true;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        char (*v)[64] = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v)
            return false;
        l->v = v;
        l->cap = cap;
    }
    memcpy(l->v[l->n++], name, len + 1);
    return true;
}

static void names_free(struct status_names *l)
{
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp(a, b);
}

/* Names in a sysfs class directory that pass keep (NULL = all), sorted so
 * results are stable. There is no limit: machines with containers or VMs
 * have dozens of network interfaces, and stopping early made which ones
 * were seen depend on readdir order. */
static int list_dir(const char *root, const char *dir, struct status_names *out,
                    bool (*keep)(const char *name))
{
    out->n = 0;
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, dir);
    DIR *d = opendir(full);
    if (!d)
        return 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || (keep && !keep(de->d_name)))
            continue;
        if (!names_add(out, de->d_name))
            break;
    }
    closedir(d);
    if (out->n > 1)
        qsort(out->v, (size_t)out->n, sizeof *out->v, cmp_name);
    return out->n;
}

/* A hash of a sorted listing, to notice devices coming and going. */
static uint64_t names_hash(const struct status_names *l)
{
    uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < l->n; i++)
        for (const char *p = l->v[i];; p++) {
            h = (h ^ (unsigned char)*p) * 1099511628211ull;
            if (!*p)
                break;
        }
    return h;
}

/* Has /sys/class/<cls>/<name> gone (device unplugged or renamed)? */
static bool gone(const char *root, const char *cls, const char *name)
{
    char p[512];
    snprintf(p, sizeof p, "%s/sys/class/%s/%s", root, cls, name);
    return access(p, F_OK) != 0;
}

/* ---------- battery ---------- */

/* Sort power supplies into system batteries and AC adapters. */
static void find_supplies(const char *root, const struct status_names *all,
                          struct status_names *bats, struct status_names *mains)
{
    bats->n = mains->n = 0;
    for (int i = 0; i < all->n; i++) {
        char p[256], type[32];
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/type", all->v[i]);
        if (!read_str(root, p, type, sizeof type))
            continue;
        if (!strcmp(type, "Mains")) {
            names_add(mains, all->v[i]);
            continue;
        }
        if (strcmp(type, "Battery"))
            continue;
        /* Peripherals (mice, headsets) report scope=Device; skip them. */
        char scope[32];
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/scope", all->v[i]);
        if (read_str(root, p, scope, sizeof scope) && !strcasecmp(scope, "Device"))
            continue;
        names_add(bats, all->v[i]);
    }
}

/* Read the given batteries and adapters. Returns false if one of them
 * has disappeared, so the caller can look again. */
static bool read_supplies(const char *root, const struct status_names *bats,
                          const struct status_names *mains, struct battery *b)
{
    memset(b, 0, sizeof *b);
    b->minutes_left = -1;
    for (int i = 0; i < mains->n; i++) {
        char p[256];
        long long on;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/online", mains->v[i]);
        if (read_ll(root, p, &on)) {
            if (on)
                b->ac_online = true;
        } else if (gone(root, "power_supply", mains->v[i])) {
            return false;
        }
    }
    long long cap_sum = 0, full_sum = 0, now_sum = 0, rate_sum = 0;
    bool energy = true, any_rate = false;
    int count = 0, charging = 0, discharging = 0, full = 0;
    for (int i = 0; i < bats->n; i++) {
        const char *name = bats->v[i];
        char p[256];
        count++;
        char st[32] = "";
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/status", name);
        if (!read_str(root, p, st, sizeof st) && gone(root, "power_supply", name))
            return false;
        if (!strcmp(st, "Charging")) charging++;
        else if (!strcmp(st, "Discharging")) discharging++;
        else if (!strcmp(st, "Full")) full++;

        long long now = 0, fl = 0, rate = 0, cap = 0;
        bool have_now = false;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/energy_now", name);
        if (read_ll(root, p, &now)) {
            have_now = true;
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/energy_full", name);
            read_ll(root, p, &fl);
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/power_now", name);
            if (read_ll(root, p, &rate))
                any_rate = true;
        } else {
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/charge_now", name);
            if (read_ll(root, p, &now)) {
                have_now = true;
                energy = false;
                snprintf(p, sizeof p, "/sys/class/power_supply/%s/charge_full", name);
                read_ll(root, p, &fl);
                snprintf(p, sizeof p, "/sys/class/power_supply/%s/current_now", name);
                if (read_ll(root, p, &rate))
                    any_rate = true;
            }
        }
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/capacity", name);
        bool have_cap = read_ll(root, p, &cap);
        if (have_now && fl > 0) {
            now_sum += now;
            full_sum += fl;
        } else if (have_cap) {
            cap_sum += cap;
        }
        rate_sum += rate < 0 ? -rate : rate;
    }
    if (!count)
        return true;
    b->present = true;
    /* Two batteries (the T490 has one, but T480s and others have two):
     * combine by energy so the percentage means the total. */
    if (full_sum > 0)
        b->percent = (int)lround(100.0 * (double)now_sum / (double)full_sum);
    else
        b->percent = (int)(cap_sum / count);
    if (b->percent > 100)
        b->percent = 100;
    b->state = charging ? BAT_CHARGING : discharging ? BAT_DISCHARGING
             : full == count ? BAT_FULL : b->ac_online ? BAT_NOT_CHARGING : BAT_UNKNOWN;
    if (any_rate && rate_sum > 0 && full_sum > 0) {
        double hours = b->state == BAT_CHARGING ? (double)(full_sum - now_sum) / (double)rate_sum
                     : b->state == BAT_DISCHARGING ? (double)now_sum / (double)rate_sum : -1;
        if (hours >= 0 && hours < 48)
            b->minutes_left = (int)lround(hours * 60);
        /* energy in µWh with power in µW; charge in µAh with current in µA
         * (watts then need the voltage, which we skip). */
        if (energy)
            b->watts = (double)rate_sum / 1e6;
    }
    return true;
}

void status_read_battery(const char *root, struct battery *b)
{
    struct status_names all = { 0 }, bats = { 0 }, mains = { 0 };
    list_dir(root, "/sys/class/power_supply", &all, NULL);
    find_supplies(root, &all, &bats, &mains);
    read_supplies(root, &bats, &mains, b);
    names_free(&all);
    names_free(&bats);
    names_free(&mains);
}

/* ---------- backlight ---------- */

/* Brightness of one backlight in percent, or -1. */
static int backlight_percent(const char *root, const char *name)
{
    char p[256];
    long long cur, max;
    snprintf(p, sizeof p, "/sys/class/backlight/%s/actual_brightness", name);
    if (!read_ll(root, p, &cur)) {
        snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", name);
        if (!read_ll(root, p, &cur))
            return -1;
    }
    snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", name);
    if (read_ll(root, p, &max) && max > 0)
        return (int)lround(100.0 * (double)cur / (double)max);
    return -1;
}

/* The first backlight that reads; its name goes to out ("" = none). */
static int find_backlight(const char *root, char *out, size_t len)
{
    struct status_names names = { 0 };
    list_dir(root, "/sys/class/backlight", &names, NULL);
    int pct = -1;
    *out = '\0';
    for (int i = 0; i < names.n && pct < 0; i++)
        if ((pct = backlight_percent(root, names.v[i])) >= 0)
            set_name(out, len, names.v[i]);
    names_free(&names);
    return pct;
}

int status_read_backlight(const char *root)
{
    char name[64];
    return find_backlight(root, name, sizeof name);
}

/* ---------- CPU and memory ---------- */

bool status_read_cpu(const char *root, uint64_t *busy, uint64_t *total)
{
    char line[256];
    if (!read_str(root, "/proc/stat", line, sizeof line))
        return false;
    unsigned long long v[10] = { 0 };
    if (sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1],
               &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9]) < 4)
        return false;
    /* user nice system idle iowait irq softirq steal (guest is in user) */
    uint64_t idle = v[3] + v[4];
    uint64_t all = v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
    *total = all;
    *busy = all - idle;
    return true;
}

void status_read_mem(const char *root, uint64_t *total_kb, uint64_t *avail_kb)
{
    *total_kb = *avail_kb = 0;
    char buf[8192];
    if (read_all(root, "/proc/meminfo", buf, sizeof buf) <= 0)
        return;
    /* Both are at the start of a line, and no other key contains them. */
    unsigned long long v;
    const char *p = strstr(buf, "MemTotal:");
    if (p && sscanf(p, "MemTotal: %llu", &v) == 1)
        *total_kb = v;
    p = strstr(buf, "MemAvailable:");
    if (p && sscanf(p, "MemAvailable: %llu", &v) == 1)
        *avail_kb = v;
}

/* ---------- network ---------- */

static void read_netdev(const char *root, const char *ifname, struct netdev *d)
{
    char p[256], st[32] = "";
    set_name(d->name, sizeof d->name, ifname);
    snprintf(p, sizeof p, "/sys/class/net/%s/operstate", ifname);
    read_str(root, p, st, sizeof st);
    d->up = !strcmp(st, "up");
    long long v;
    snprintf(p, sizeof p, "/sys/class/net/%s/statistics/rx_bytes", ifname);
    d->rx_bytes = read_ll(root, p, &v) ? (uint64_t)v : 0;
    snprintf(p, sizeof p, "/sys/class/net/%s/statistics/tx_bytes", ifname);
    d->tx_bytes = read_ll(root, p, &v) ? (uint64_t)v : 0;
}

/* The first wireless interface in a listing ("" = none). Wireless
 * interfaces have a "wireless" or "phy80211" entry. */
static void find_wifi(const char *root, const struct status_names *net, char *out, size_t len)
{
    *out = '\0';
    for (int i = 0; i < net->n; i++) {
        char p[512], q[512];
        snprintf(p, sizeof p, "%s/sys/class/net/%s/phy80211", root, net->v[i]);
        snprintf(q, sizeof q, "%s/sys/class/net/%s/wireless", root, net->v[i]);
        if (access(p, F_OK) == 0 || access(q, F_OK) == 0) {
            set_name(out, len, net->v[i]);
            return;
        }
    }
}

/* State, traffic and signal of the wireless interface iface ("" = none). */
static void fill_wifi(const char *root, const char *iface, struct wifi *w, struct netdev *dev)
{
    char ssid[64];
    snprintf(ssid, sizeof ssid, "%s", w->ssid);
    memset(w, 0, sizeof *w);
    w->quality = -1;
    if (!*iface)
        return;
    w->present = true;
    set_name(w->iface, sizeof w->iface, iface);
    read_netdev(root, iface, dev);
    w->connected = dev->up;
    /* Signal: /proc/net/wireless has "iface: status link level noise". */
    char buf[4096];
    if (read_all(root, "/proc/net/wireless", buf, sizeof buf) > 0) {
        for (char *line = buf; line && *line;) {
            char *nl = strchr(line, '\n');
            if (nl)
                *nl = '\0';
            char name[32];
            float link, level;
            if (sscanf(line, " %31[^:]: %*x %f %f", name, &link, &level) == 3 &&
                !strcmp(name, w->iface)) {
                w->quality = (int)lround(link * 100.0 / 70.0);
                if (w->quality > 100)
                    w->quality = 100;
                w->signal_dbm = (int)level;
            }
            line = nl ? nl + 1 : NULL;
        }
    }
    /* The SSID comes from nl80211 (wifi.c) and is kept between samples. */
    if (w->connected)
        snprintf(w->ssid, sizeof w->ssid, "%s", ssid);
}

void status_read_wifi(const char *root, struct wifi *w, struct netdev *dev)
{
    struct status_names net = { 0 };
    char iface[64];
    list_dir(root, "/sys/class/net", &net, NULL);
    find_wifi(root, &net, iface, sizeof iface);
    fill_wifi(root, iface, w, dev);
    names_free(&net);
}

static bool vpn_name(const char *nm)
{
    return !strncmp(nm, "tun", 3) || !strncmp(nm, "tap", 3) || !strncmp(nm, "wg", 2) ||
           !strncmp(nm, "ppp", 3) || !strncmp(nm, "tailscale", 9) ||
           !strncmp(nm, "nordlynx", 8) || !strncmp(nm, "proton", 6) ||
           !strncmp(nm, "mullvad", 7);
}

/* The first VPN-named interface in a listing that is up. */
static void find_vpn(const char *root, const struct status_names *net, char *out, size_t len)
{
    *out = '\0';
    for (int i = 0; i < net->n; i++) {
        const char *nm = net->v[i];
        if (!vpn_name(nm))
            continue;
        char p[256], st[32] = "";
        snprintf(p, sizeof p, "/sys/class/net/%s/operstate", nm);
        read_str(root, p, st, sizeof st);
        /* Point-to-point tunnels report "unknown" while working. */
        if (!strcmp(st, "up") || !strcmp(st, "unknown")) {
            set_name(out, len, nm);
            return;
        }
    }
}

void status_read_vpn(const char *root, char *out, size_t len)
{
    struct status_names net = { 0 };
    list_dir(root, "/sys/class/net", &net, vpn_name);
    find_vpn(root, &net, out, len);
    names_free(&net);
}

/* ---------- temperature ---------- */

static bool is_zone(const char *name)
{
    return !strncmp(name, "thermal_zone", 12);
}

static bool zone_temp(const char *root, const char *zone, double *c)
{
    char p[256];
    long long t;
    snprintf(p, sizeof p, "/sys/class/thermal/%s/temp", zone);
    if (!read_ll(root, p, &t) || t <= 0)
        return false;
    *c = (double)t / 1000.0;
    return true;
}

/* List the thermal zones and pick the CPU package sensor, which is what
 * people mean by "the temperature" (pkg = "" if there is none). Only the
 * types are read here: reading a zone's temperature can be slow (ACPI
 * zones evaluate a method, iwlwifi asks the Wi-Fi firmware). */
static void find_zones(const char *root, struct status_names *zones, char *pkg, size_t len)
{
    list_dir(root, "/sys/class/thermal", zones, is_zone);
    *pkg = '\0';
    bool exact = false;
    for (int i = 0; i < zones->n && !exact; i++) {
        char p[256], type[64] = "";
        snprintf(p, sizeof p, "/sys/class/thermal/%s/type", zones->v[i]);
        read_str(root, p, type, sizeof type);
        exact = !strcmp(type, "x86_pkg_temp");
        if (exact || !strcmp(type, "TCPU") || !strncmp(type, "cpu", 3))
            set_name(pkg, len, zones->v[i]);
    }
}

/* Without a package sensor (or if it fails), the hottest sane zone. */
static double hottest_zone(const char *root, const struct status_names *zones)
{
    double best = -1, c;
    for (int i = 0; i < zones->n; i++)
        if (zone_temp(root, zones->v[i], &c) && c > best && c < 150)
            best = c;
    return best;
}

double status_read_temp(const char *root)
{
    struct status_names zones = { 0 };
    char pkg[64];
    double c;
    find_zones(root, &zones, pkg, sizeof pkg);
    if (!*pkg || !zone_temp(root, pkg, &c))
        c = hottest_zone(root, &zones);
    names_free(&zones);
    return c;
}

/* ---------- sampler ---------- */

void status_sampler_init(struct status_sampler *s, const char *root, const char *disk_path)
{
    memset(s, 0, sizeof *s);
    snprintf(s->root, sizeof s->root, "%s", root ? root : "");
    snprintf(s->disk_path, sizeof s->disk_path, "%s", disk_path ? disk_path : "/");
    s->wanted = STATUS_ALL;
}

void status_sampler_free(struct status_sampler *s)
{
    names_free(&s->supplies);
    names_free(&s->net);
    names_free(&s->bats);
    names_free(&s->mains);
    names_free(&s->zones);
}

static void sample_battery(struct status_sampler *s, struct battery *b, bool due)
{
    const char *root = s->root;
    /* Listing the directory is cheap; reading every supply's type isn't.
     * Sort the supplies again only when the names change. */
    list_dir(root, "/sys/class/power_supply", &s->supplies, NULL);
    uint64_t sig = names_hash(&s->supplies);
    if (due || sig != s->supplies_sig) {
        find_supplies(root, &s->supplies, &s->bats, &s->mains);
        s->supplies_sig = sig;
    }
    if (!read_supplies(root, &s->bats, &s->mains, b)) {
        /* One vanished between the listing and the read. */
        list_dir(root, "/sys/class/power_supply", &s->supplies, NULL);
        s->supplies_sig = names_hash(&s->supplies);
        find_supplies(root, &s->supplies, &s->bats, &s->mains);
        read_supplies(root, &s->bats, &s->mains, b);
    }
}

static int sample_backlight(struct status_sampler *s, bool due)
{
    int pct = -1;
    if (!due && *s->backlight)
        pct = backlight_percent(s->root, s->backlight);
    /* Look again when due or when the cached one stops reading. */
    if (due || (*s->backlight && pct < 0))
        pct = find_backlight(s->root, s->backlight, sizeof s->backlight);
    return pct;
}

static double sample_temp(struct status_sampler *s, bool due)
{
    double c;
    if (due)
        find_zones(s->root, &s->zones, s->temp_zone, sizeof s->temp_zone);
    if (*s->temp_zone) {
        if (zone_temp(s->root, s->temp_zone, &c))
            return c;
        /* The package sensor went away or reads nothing: look again. */
        find_zones(s->root, &s->zones, s->temp_zone, sizeof s->temp_zone);
        if (*s->temp_zone && zone_temp(s->root, s->temp_zone, &c))
            return c;
    }
    return hottest_zone(s->root, &s->zones);
}

void status_sample_set_wanted(struct status_sampler *s, unsigned parts)
{
    s->wanted = (parts & STATUS_ALL) | STATUS_BATTERY;
}

static void sample_parts(struct status_sampler *s, struct status *st, uint64_t now_ms,
                         unsigned parts)
{
    const char *root = s->root;
    bool due = !s->found || now_ms < s->found_ms ||
               now_ms - s->found_ms >= STATUS_REDISCOVER_MS;
    if (due) {
        s->found = true;
        s->found_ms = now_ms;
        s->found_parts = 0;
    }
    /* A part that wasn't wanted at the last discovery has never been
     * looked for: look now. */
#define DUE(p) (due || !(s->found_parts & (p)))
    sample_battery(s, &st->bat, DUE(STATUS_BATTERY));
    if (parts & STATUS_BACKLIGHT)
        st->backlight_percent = sample_backlight(s, DUE(STATUS_BACKLIGHT));

    uint64_t busy, total;
    if ((parts & STATUS_CPU) && status_read_cpu(root, &busy, &total)) {
        if (s->have_cpu && total > s->cpu_total)
            st->cpu_percent = 100.0 * (double)(busy - s->cpu_busy) /
                              (double)(total - s->cpu_total);
        s->cpu_busy = busy;
        s->cpu_total = total;
        s->have_cpu = true;
    }
    if (parts & STATUS_MEM)
        status_read_mem(root, &st->mem_total_kb, &st->mem_avail_kb);

    if (parts & STATUS_DISK) {
        char dp[512];
        snprintf(dp, sizeof dp, "%s%s", root, s->disk_path);
        struct statvfs vfs;
        if (statvfs(dp, &vfs) == 0) {
            st->disk_total_kb = (uint64_t)vfs.f_blocks * vfs.f_frsize / 1024;
            st->disk_free_kb = (uint64_t)vfs.f_bavail * vfs.f_frsize / 1024;
        }
    }

    /* One listing of the interfaces serves Wi-Fi and VPN. VPN tunnels
     * appear when they connect, so the listing is taken every time; the
     * wireless check runs only when the names change. */
    if (parts & (STATUS_WIFI | STATUS_VPN))
        list_dir(root, "/sys/class/net", &s->net, NULL);
    if (parts & STATUS_WIFI) {
        uint64_t sig = names_hash(&s->net);
        if (DUE(STATUS_WIFI) || sig != s->net_sig) {
            find_wifi(root, &s->net, s->wifi_if, sizeof s->wifi_if);
            s->net_sig = sig;
        }
        struct netdev dev = { 0 };
        fill_wifi(root, s->wifi_if, &st->wifi, &dev);
        if (st->wifi.present && s->wifi_ms && now_ms > s->wifi_ms &&
            !strcmp(dev.name, s->wifi_last.name)) {
            double secs = (double)(now_ms - s->wifi_ms) / 1000.0;
            st->wifi.rx_kbs = dev.rx_bytes >= s->wifi_last.rx_bytes
                ? (double)(dev.rx_bytes - s->wifi_last.rx_bytes) / 1024.0 / secs : 0;
            st->wifi.tx_kbs = dev.tx_bytes >= s->wifi_last.tx_bytes
                ? (double)(dev.tx_bytes - s->wifi_last.tx_bytes) / 1024.0 / secs : 0;
        }
        s->wifi_last = dev;
        s->wifi_ms = now_ms;
    }
    if (parts & STATUS_VPN)
        find_vpn(root, &s->net, st->vpn, sizeof st->vpn);
    if (parts & STATUS_TEMP)
        st->temp_c = sample_temp(s, DUE(STATUS_TEMP));
#undef DUE
    s->found_parts |= parts | STATUS_BATTERY;
}

void status_sample(struct status_sampler *s, struct status *st, uint64_t now_ms)
{
    sample_parts(s, st, now_ms, s->wanted);
}

void status_sample_all(struct status_sampler *s, struct status *st, uint64_t now_ms)
{
    sample_parts(s, st, now_ms, STATUS_ALL);
}

void status_dump(struct json_writer *w, const struct status *st)
{
    static const char *const bstates[] = { "unknown", "charging", "discharging", "full",
                                           "not charging" };
    jw_obj_begin(w);
    jw_key(w, "battery");
    jw_obj_begin(w);
    jw_key(w, "present"); jw_bool(w, st->bat.present);
    jw_key(w, "percent"); jw_int(w, st->bat.percent);
    jw_key(w, "state"); jw_str(w, bstates[st->bat.state]);
    jw_key(w, "minutes_left"); jw_int(w, st->bat.minutes_left);
    jw_key(w, "ac"); jw_bool(w, st->bat.ac_online);
    jw_key(w, "watts"); jw_num(w, st->bat.watts);
    jw_obj_end(w);
    jw_key(w, "backlight"); jw_int(w, st->backlight_percent);
    jw_key(w, "cpu"); jw_num(w, st->cpu_percent);
    jw_key(w, "mem_total_kb"); jw_int(w, (int64_t)st->mem_total_kb);
    jw_key(w, "mem_avail_kb"); jw_int(w, (int64_t)st->mem_avail_kb);
    jw_key(w, "disk_total_kb"); jw_int(w, (int64_t)st->disk_total_kb);
    jw_key(w, "disk_free_kb"); jw_int(w, (int64_t)st->disk_free_kb);
    jw_key(w, "wifi");
    jw_obj_begin(w);
    jw_key(w, "present"); jw_bool(w, st->wifi.present);
    jw_key(w, "iface"); jw_str(w, st->wifi.iface);
    jw_key(w, "ssid"); jw_str(w, st->wifi.ssid);
    jw_key(w, "connected"); jw_bool(w, st->wifi.connected);
    jw_key(w, "signal_dbm"); jw_int(w, st->wifi.signal_dbm);
    jw_key(w, "quality"); jw_int(w, st->wifi.quality);
    jw_key(w, "rx_kbs"); jw_num(w, st->wifi.rx_kbs);
    jw_key(w, "tx_kbs"); jw_num(w, st->wifi.tx_kbs);
    jw_obj_end(w);
    jw_key(w, "vpn"); jw_str(w, st->vpn[0] ? st->vpn : NULL);
    jw_key(w, "temp_c"); jw_num(w, st->temp_c);
    jw_key(w, "volume");
    jw_obj_begin(w);
    jw_key(w, "known"); jw_bool(w, st->volume_known);
    jw_key(w, "percent"); jw_int(w, st->volume_percent);
    jw_key(w, "muted"); jw_bool(w, st->muted);
    jw_key(w, "mic_muted"); jw_bool(w, st->mic_muted);
    jw_obj_end(w);
    jw_obj_end(w);
}
