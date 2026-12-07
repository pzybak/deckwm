#include "status.h"
#include "json.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <unistd.h>

static bool read_str(const char *root, const char *path, char *out, size_t len)
{
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, path);
    FILE *f = fopen(full, "r");
    if (!f)
        return false;
    bool ok = fgets(out, (int)len, f) != NULL;
    fclose(f);
    if (ok)
        out[strcspn(out, "\n")] = '\0';
    return ok;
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

/* Names in a sysfs class directory, sorted so results are stable. */
static int list_dir(const char *root, const char *dir, char names[][64], int max)
{
    char full[512];
    snprintf(full, sizeof full, "%s%s", root, dir);
    DIR *d = opendir(full);
    if (!d)
        return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) && n < max) {
        if (de->d_name[0] == '.')
            continue;
        snprintf(names[n++], 64, "%s", de->d_name);
    }
    closedir(d);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
            char tmp[64];
            memcpy(tmp, names[j], 64);
            memcpy(names[j], names[j - 1], 64);
            memcpy(names[j - 1], tmp, 64);
        }
    return n;
}

/* ---------- battery ---------- */

void status_read_battery(const char *root, struct battery *b)
{
    memset(b, 0, sizeof *b);
    b->minutes_left = -1;
    char names[32][64];
    int n = list_dir(root, "/sys/class/power_supply", names, 32);
    long long cap_sum = 0, full_sum = 0, now_sum = 0, rate_sum = 0;
    bool energy = true, any_rate = false;
    int count = 0, charging = 0, discharging = 0, full = 0;
    for (int i = 0; i < n; i++) {
        char p[256], type[32];
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/type", names[i]);
        if (!read_str(root, p, type, sizeof type))
            continue;
        if (!strcmp(type, "Mains")) {
            long long on;
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/online", names[i]);
            if (read_ll(root, p, &on) && on)
                b->ac_online = true;
            continue;
        }
        if (strcmp(type, "Battery"))
            continue;
        /* Peripherals (mice, headsets) report scope=Device; skip them. */
        char scope[32];
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/scope", names[i]);
        if (read_str(root, p, scope, sizeof scope) && !strcasecmp(scope, "Device"))
            continue;
        count++;
        char st[32] = "";
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/status", names[i]);
        read_str(root, p, st, sizeof st);
        if (!strcmp(st, "Charging")) charging++;
        else if (!strcmp(st, "Discharging")) discharging++;
        else if (!strcmp(st, "Full")) full++;

        long long now = 0, fl = 0, rate = 0, cap = 0;
        bool have_now = false;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/energy_now", names[i]);
        if (read_ll(root, p, &now)) {
            have_now = true;
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/energy_full", names[i]);
            read_ll(root, p, &fl);
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/power_now", names[i]);
            if (read_ll(root, p, &rate))
                any_rate = true;
        } else {
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/charge_now", names[i]);
            if (read_ll(root, p, &now)) {
                have_now = true;
                energy = false;
                snprintf(p, sizeof p, "/sys/class/power_supply/%s/charge_full", names[i]);
                read_ll(root, p, &fl);
                snprintf(p, sizeof p, "/sys/class/power_supply/%s/current_now", names[i]);
                if (read_ll(root, p, &rate))
                    any_rate = true;
            }
        }
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/capacity", names[i]);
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
        return;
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
}

/* ---------- backlight ---------- */

int status_read_backlight(const char *root)
{
    char names[8][64];
    int n = list_dir(root, "/sys/class/backlight", names, 8);
    for (int i = 0; i < n; i++) {
        char p[256];
        long long cur, max;
        snprintf(p, sizeof p, "/sys/class/backlight/%s/actual_brightness", names[i]);
        if (!read_ll(root, p, &cur)) {
            snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", names[i]);
            if (!read_ll(root, p, &cur))
                continue;
        }
        snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", names[i]);
        if (read_ll(root, p, &max) && max > 0)
            return (int)lround(100.0 * (double)cur / (double)max);
    }
    return -1;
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
    char full[512];
    snprintf(full, sizeof full, "%s/proc/meminfo", root);
    FILE *f = fopen(full, "r");
    if (!f)
        return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        unsigned long long v;
        if (sscanf(line, "MemTotal: %llu kB", &v) == 1)
            *total_kb = v;
        else if (sscanf(line, "MemAvailable: %llu kB", &v) == 1)
            *avail_kb = v;
    }
    fclose(f);
}

/* ---------- network ---------- */

static void read_netdev(const char *root, const char *ifname, struct netdev *d)
{
    char p[256], st[32] = "";
    snprintf(d->name, sizeof d->name, "%s", ifname);
    snprintf(p, sizeof p, "/sys/class/net/%s/operstate", ifname);
    read_str(root, p, st, sizeof st);
    d->up = !strcmp(st, "up");
    long long v;
    snprintf(p, sizeof p, "/sys/class/net/%s/statistics/rx_bytes", ifname);
    d->rx_bytes = read_ll(root, p, &v) ? (uint64_t)v : 0;
    snprintf(p, sizeof p, "/sys/class/net/%s/statistics/tx_bytes", ifname);
    d->tx_bytes = read_ll(root, p, &v) ? (uint64_t)v : 0;
}

void status_read_wifi(const char *root, struct wifi *w, struct netdev *dev)
{
    char ssid[64];
    snprintf(ssid, sizeof ssid, "%s", w->ssid);
    memset(w, 0, sizeof *w);
    w->quality = -1;
    /* Wireless interfaces have a "wireless" or "phy80211" entry. */
    char names[32][64];
    int n = list_dir(root, "/sys/class/net", names, 32);
    for (int i = 0; i < n; i++) {
        char p[512], q[512];
        snprintf(p, sizeof p, "%s/sys/class/net/%s/phy80211", root, names[i]);
        snprintf(q, sizeof q, "%s/sys/class/net/%s/wireless", root, names[i]);
        if (access(p, F_OK) != 0 && access(q, F_OK) != 0)
            continue;
        w->present = true;
        snprintf(w->iface, sizeof w->iface, "%s", names[i]);
        read_netdev(root, names[i], dev);
        w->connected = dev->up;
        break;
    }
    if (!w->present)
        return;
    /* Signal: /proc/net/wireless has "iface: status link level noise". */
    char full[512];
    snprintf(full, sizeof full, "%s/proc/net/wireless", root);
    FILE *f = fopen(full, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char name[32];
            float link, level;
            if (sscanf(line, " %31[^:]: %*x %f %f", name, &link, &level) == 3 &&
                !strcmp(name, w->iface)) {
                w->quality = (int)lround(link * 100.0 / 70.0);
                if (w->quality > 100)
                    w->quality = 100;
                w->signal_dbm = (int)level;
            }
        }
        fclose(f);
    }
    /* The SSID comes from nl80211 (wifi.c) and is kept between samples. */
    if (w->connected)
        snprintf(w->ssid, sizeof w->ssid, "%s", ssid);
}

void status_read_vpn(const char *root, char *out, size_t len)
{
    *out = '\0';
    char names[32][64];
    int n = list_dir(root, "/sys/class/net", names, 32);
    for (int i = 0; i < n; i++) {
        const char *nm = names[i];
        bool vpn_name = !strncmp(nm, "tun", 3) || !strncmp(nm, "tap", 3) ||
                        !strncmp(nm, "wg", 2) || !strncmp(nm, "ppp", 3) ||
                        !strncmp(nm, "tailscale", 9) || !strncmp(nm, "nordlynx", 8) ||
                        !strncmp(nm, "proton", 6) || !strncmp(nm, "mullvad", 7);
        if (!vpn_name)
            continue;
        char p[256], st[32] = "";
        snprintf(p, sizeof p, "/sys/class/net/%s/operstate", nm);
        read_str(root, p, st, sizeof st);
        /* Point-to-point tunnels report "unknown" while working. */
        if (!strcmp(st, "up") || !strcmp(st, "unknown")) {
            snprintf(out, len, "%s", nm);
            return;
        }
    }
}

double status_read_temp(const char *root)
{
    char names[32][64];
    int n = list_dir(root, "/sys/class/thermal", names, 32);
    double best = -1, pkg = -1;
    for (int i = 0; i < n; i++) {
        if (strncmp(names[i], "thermal_zone", 12))
            continue;
        char p[256], type[64] = "";
        long long t;
        snprintf(p, sizeof p, "/sys/class/thermal/%s/temp", names[i]);
        if (!read_ll(root, p, &t) || t <= 0)
            continue;
        double c = (double)t / 1000.0;
        snprintf(p, sizeof p, "/sys/class/thermal/%s/type", names[i]);
        read_str(root, p, type, sizeof type);
        /* The CPU package sensor is what people mean by "the temperature". */
        if (!strcmp(type, "x86_pkg_temp") || !strcmp(type, "TCPU") || !strncmp(type, "cpu", 3))
            pkg = c;
        if (c > best && c < 150)
            best = c;
    }
    return pkg >= 0 ? pkg : best;
}

/* ---------- sampler ---------- */

void status_sampler_init(struct status_sampler *s, const char *root, const char *disk_path)
{
    memset(s, 0, sizeof *s);
    snprintf(s->root, sizeof s->root, "%s", root ? root : "");
    snprintf(s->disk_path, sizeof s->disk_path, "%s", disk_path ? disk_path : "/");
}

void status_sample(struct status_sampler *s, struct status *st, uint64_t now_ms)
{
    const char *root = s->root;
    status_read_battery(root, &st->bat);
    st->backlight_percent = status_read_backlight(root);

    uint64_t busy, total;
    if (status_read_cpu(root, &busy, &total)) {
        if (s->have_cpu && total > s->cpu_total)
            st->cpu_percent = 100.0 * (double)(busy - s->cpu_busy) /
                              (double)(total - s->cpu_total);
        s->cpu_busy = busy;
        s->cpu_total = total;
        s->have_cpu = true;
    }
    status_read_mem(root, &st->mem_total_kb, &st->mem_avail_kb);

    char dp[512];
    snprintf(dp, sizeof dp, "%s%s", root, s->disk_path);
    struct statvfs vfs;
    if (statvfs(dp, &vfs) == 0) {
        st->disk_total_kb = (uint64_t)vfs.f_blocks * vfs.f_frsize / 1024;
        st->disk_free_kb = (uint64_t)vfs.f_bavail * vfs.f_frsize / 1024;
    }

    struct netdev dev = { 0 };
    status_read_wifi(root, &st->wifi, &dev);
    if (st->wifi.present && s->last_ms && now_ms > s->last_ms &&
        !strcmp(dev.name, s->wifi_last.name)) {
        double secs = (double)(now_ms - s->last_ms) / 1000.0;
        st->wifi.rx_kbs = dev.rx_bytes >= s->wifi_last.rx_bytes
            ? (double)(dev.rx_bytes - s->wifi_last.rx_bytes) / 1024.0 / secs : 0;
        st->wifi.tx_kbs = dev.tx_bytes >= s->wifi_last.tx_bytes
            ? (double)(dev.tx_bytes - s->wifi_last.tx_bytes) / 1024.0 / secs : 0;
    }
    s->wifi_last = dev;
    status_read_vpn(root, st->vpn, sizeof st->vpn);
    st->temp_c = status_read_temp(root);
    s->last_ms = now_ms;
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
