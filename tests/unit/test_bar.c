#include "bar.h"
#include "config.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>

static int measure(void *ctx, const char *s)
{
    int n = 0;
    for (; *s; s++)
        if ((*s & 0xC0) != 0x80)
            n++;
    return n * 10;
}

static struct status st;
static struct theme *t;
static const struct bar_metrics M = { .pad = 6, .ascent = 14, .line = 20, .border = 1 };

static struct bar_input input(void)
{
    struct bar_input in = { .st = &st, .coords = "4,3", .name = "comms", .seconds = true,
                            .now = 0 };
    for (int i = 0; i < 9; i++)
        in.cells[i] = CELL_EMPTY;
    in.cells[4] = CELL_CURRENT;
    in.cells[1] = CELL_WINDOWS;
    in.cells[5] = CELL_ALERT;
    in.cells[0] = CELL_OUT;
    return in;
}

static const struct deco_op *find(const struct deco *d, const char *needle)
{
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && strstr(deco_text(d, &d->ops[i]), needle))
            return &d->ops[i];
    return NULL;
}

TEST(field_text)
{
    struct bar_input in = input();
    char l[64], v[64];
    st.bat = (struct battery){ .present = true, .percent = 74, .state = BAT_DISCHARGING,
                               .minutes_left = 192 };
    CHECK(!bar_field_text(BF_BATTERY, &in, l, sizeof l, v, sizeof v));
    CHECK_EQ_STR(l, "BAT");
    CHECK_EQ_STR(v, "74% \xe2\x96\xbc" "3h12");
    st.bat.percent = 9;
    CHECK(bar_field_text(BF_BATTERY, &in, l, sizeof l, v, sizeof v)); /* low: alert */
    st.wifi = (struct wifi){ .present = true, .connected = true, .signal_dbm = -61,
                             .rx_kbs = 340, .tx_kbs = 12 };
    snprintf(st.wifi.iface, sizeof st.wifi.iface, "wlan0");
    bar_field_text(BF_WIFI, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(l, "wlan0");
    CHECK_EQ_STR(v, "\xe2\x96\xb2" "12k \xe2\x96\xbc" "340k");
    /* Signal is a 0-4 bar meter. */
    CHECK_EQ_INT(bar_wifi_level(&st), 3);
    st.wifi.signal_dbm = -50;
    CHECK_EQ_INT(bar_wifi_level(&st), 4);
    st.wifi.signal_dbm = -82;
    CHECK_EQ_INT(bar_wifi_level(&st), 1);
    st.wifi.signal_dbm = 0;
    st.wifi.quality = 60;
    CHECK_EQ_INT(bar_wifi_level(&st), 3);
    st.wifi.quality = -1;
    CHECK_EQ_INT(bar_wifi_level(&st), -1);
    st.wifi.signal_dbm = -61;
    snprintf(st.wifi.ssid, sizeof st.wifi.ssid, "chiba");
    bar_field_text(BF_WIFI, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(l, "chiba");
    st.wifi.connected = false;
    CHECK(bar_field_text(BF_WIFI, &in, l, sizeof l, v, sizeof v));
    CHECK_EQ_STR(v, "OFFLINE");
    CHECK_EQ_INT(bar_wifi_level(&st), -1);
    st.volume_known = true;
    st.volume_percent = 64;
    bar_field_text(BF_VOLUME, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(v, "64%");
    st.muted = true;
    st.mic_muted = true;
    bar_field_text(BF_VOLUME, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(v, "MUTE MIC OFF");
    in.now = 12 * 3600 + 34 * 60 + 56;
    setenv("TZ", "UTC", 1);
    bar_field_text(BF_CLOCK, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(v, "12:34:56");
    in.seconds = false;
    bar_field_text(BF_CLOCK, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(v, "12:34");
    st.bat.present = false;
    bar_field_text(BF_BATTERY, &in, l, sizeof l, v, sizeof v);
    CHECK_EQ_STR(v, ""); /* desktops: the field disappears */
}

TEST(horizontal_layout)
{
    struct bar_input in = input();
    st.bat = (struct battery){ .present = true, .percent = 74, .state = BAT_DISCHARGING,
                               .minutes_left = 192 };
    st.wifi = (struct wifi){ .present = true, .connected = true, .signal_dbm = -61 };
    snprintf(st.wifi.iface, sizeof st.wifi.iface, "wlan0");
    struct bar_fields f = { { BF_GRID, BF_WIFI, BF_BATTERY, BF_CLOCK, BF_TRAY }, 5 };
    int h = bar_thickness(t, &M, BAR_TOP, &f, measure, NULL);
    CHECK_EQ_INT(h, 20 + 12 + 1);
    in.tray_count = 2;
    in.tray_icon = 20;
    struct deco d = { 0 };
    int tx, ty;
    bar_build(&d, t, &M, BAR_TOP, (struct rect){ 0, 0, 1920, h }, &f, &in, measure, NULL,
              &tx, &ty);
    const struct deco_op *coords = find(&d, "4,3"), *name = find(&d, "comms");
    const struct deco_op *clock = find(&d, "00:00:00");
    CHECK(coords && name && clock);
    /* The clock ends just before the tray, which ends at the right pad. */
    CHECK(clock && clock->r.x + 80 == tx - 6);
    CHECK_EQ_INT(tx + 2 * 26 - 6, 1920 - 6);
    CHECK(ty >= 0 && ty + 20 <= h);
    /* Minimap: 1 out-of-grid cell draws nothing, the alert cell is
     * magenta-or-alert, the current one bright. */
    int alert = 0, bright = 0;
    for (size_t i = 0; i < d.n; i++) {
        if (d.ops[i].type != DOP_RECT)
            continue;
        if (d.ops[i].color == t->alert && d.ops[i].r.w > 2 && d.ops[i].r.h > 2)
            alert++;
        if (d.ops[i].color == t->bar_text && d.ops[i].r.h > 2 && d.ops[i].r.w < 100)
            bright++;
    }
    CHECK(alert >= 1);
    CHECK(bright >= 1);
    deco_free(&d);
}

TEST(stacked_side_bar)
{
    struct bar_input in = input();
    st.bat = (struct battery){ .present = true, .percent = 74, .state = BAT_DISCHARGING,
                               .minutes_left = 192 };
    st.wifi = (struct wifi){ .present = true, .connected = true, .signal_dbm = -61 };
    snprintf(st.wifi.iface, sizeof st.wifi.iface, "wlan0");
    struct bar_fields f = { { BF_GRID, BF_WIFI, BF_BATTERY, BF_CLOCK }, 4 };
    int w = bar_thickness(t, &M, BAR_LEFT, &f, measure, NULL);
    CHECK_EQ_INT(w, 50 + 6 + 1); /* "▼340k" plus padding and the rule */
    struct deco d = { 0 };
    int tx, ty;
    bar_build(&d, t, &M, BAR_LEFT, (struct rect){ 0, 0, w, 1080 }, &f, &in, measure, NULL,
              &tx, &ty);
    /* Wi-Fi: name, then the signal meter (three of four bars lit), then
     * one traffic reading per line. */
    CHECK(find(&d, "dBm") == NULL);
    const struct deco_op *name = find(&d, "wlan0"), *up = find(&d, "\xe2\x96\xb2");
    CHECK(name && up && up->r.y > name->r.y + 20);
    int lit = 0, unlit = 0;
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *op = &d.ops[i];
        if (op->type != DOP_RECT || !name || op->r.y < name->r.y || op->r.y > up->r.y)
            continue;
        if (op->r.w < 6 && op->r.h > 2) {
            if (op->color == t->bar_text) lit++;
            else if (op->color == t->bar_label) unlit++;
        }
    }
    CHECK_EQ_INT(lit, 3);
    CHECK_EQ_INT(unlit, 1);
    /* Nothing is wider than the bar. */
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_TEXT)
            CHECK(d.ops[i].r.x + d.ops[i].r.w <= w);
    /* The clock is at the bottom, split: "00:00" over ":00". */
    const struct deco_op *clock = find(&d, "00:00"), *secs = find(&d, ":00");
    CHECK(clock && clock->r.y > 1000);
    CHECK(secs && secs != clock && secs->r.y > clock->r.y);
    deco_free(&d);
    /* With the date: weekday, then day of month, below the seconds. The
     * epoch is Thursday the 1st in UTC. */
    setenv("TZ", "UTC", 1);
    in.date = true;
    memset(&d, 0, sizeof d);
    bar_build(&d, t, &M, BAR_LEFT, (struct rect){ 0, 0, w, 1080 }, &f, &in, measure, NULL,
              &tx, &ty);
    clock = find(&d, "00:00");
    secs = find(&d, ":00");
    const struct deco_op *wday = find(&d, "THU"), *mday = find(&d, "01");
    CHECK(find(&d, "THU 01") == NULL);
    CHECK(clock && secs && wday && mday);
    CHECK(secs && wday && wday->r.y > secs->r.y);
    CHECK(wday && mday && mday->r.y > wday->r.y);
    CHECK(mday && mday->r.y + mday->r.h <= 1080);
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_TEXT)
            CHECK(d.ops[i].r.x + d.ops[i].r.w <= w);
    /* Text is centered: "BAT" (30 px) in a 56 px interior starts at 13. */
    const struct deco_op *bat = find(&d, "BAT");
    CHECK(bat && bat->r.x == (56 - 30) / 2);
    deco_free(&d);
}

/* Issue #2: only what changed is repainted, nothing if nothing did. */
TEST(changed_area)
{
    struct bar_input in = input();
    st = (struct status){ .temp_c = -1, .backlight_percent = -1 };
    st.bat = (struct battery){ .present = true, .percent = 74, .state = BAT_DISCHARGING,
                               .minutes_left = 192 };
    struct bar_fields f = { { BF_GRID, BF_CPU, BF_BATTERY, BF_CLOCK }, 4 };
    struct rect r = { 0, 0, 1920, 33 };
    struct deco a = { 0 }, b = { 0 };
    int tx, ty;
    struct rect area = { -1, -1, -1, -1 };
    bar_build(&a, t, &M, BAR_TOP, r, &f, &in, measure, NULL, &tx, &ty);
    bar_build(&b, t, &M, BAR_TOP, r, &f, &in, measure, NULL, &tx, &ty);
    CHECK(!bar_changed_area(&a, &b, &M, BAR_TOP, r, measure, NULL, &area));
    CHECK_EQ_INT(area.x, -1);
    /* One second later: the last digit only, across the bar's height. */
    in.now = 1;
    bar_build(&b, t, &M, BAR_TOP, r, &f, &in, measure, NULL, &tx, &ty);
    CHECK(bar_changed_area(&a, &b, &M, BAR_TOP, r, measure, NULL, &area));
    const struct deco_op *clock = find(&b, "00:00:01");
    CHECK(clock && area.x <= clock->r.x && area.x + area.w >= clock->r.x + 80);
    CHECK(area.w < 120);
    CHECK_EQ_INT(area.y, 0);
    CHECK_EQ_INT(area.h, 33);
    /* A wider battery reading moves everything right-aligned left of it. */
    st.bat.minutes_left = 12 * 60;
    deco_free(&a);
    bar_build(&a, t, &M, BAR_TOP, r, &f, &in, measure, NULL, &tx, &ty);
    CHECK(bar_changed_area(&b, &a, &M, BAR_TOP, r, measure, NULL, &area));
    const struct deco_op *cpu = find(&b, "CPU");
    CHECK(cpu && area.x <= cpu->r.x - 10);
    CHECK(area.x + area.w <= 1920 && area.x > 200); /* not the grid */
    /* Side bar: a strip across it. */
    struct rect s = { 0, 0, 57, 1080 };
    bar_build(&a, t, &M, BAR_LEFT, s, &f, &in, measure, NULL, &tx, &ty);
    in.now = 2;
    bar_build(&b, t, &M, BAR_LEFT, s, &f, &in, measure, NULL, &tx, &ty);
    CHECK(bar_changed_area(&a, &b, &M, BAR_LEFT, s, measure, NULL, &area));
    const struct deco_op *secs = find(&b, ":02");
    CHECK(secs && area.y <= secs->r.y - M.ascent && area.y + area.h >= secs->r.y);
    CHECK_EQ_INT(area.x, 0);
    CHECK_EQ_INT(area.w, 57);
    CHECK(area.h < 3 * M.line);
    deco_free(&a);
    deco_free(&b);
}

TEST(status_text)
{
    struct status s1 = { .temp_c = -1, .backlight_percent = -1, .cpu_percent = 12.2 };
    struct status s2 = s1;
    char a[2048], b[2048];
    bar_status_text(&s1, a, sizeof a);
    /* Rounds to the same "12%": the bar looks the same. */
    s2.cpu_percent = 11.9;
    bar_status_text(&s2, b, sizeof b);
    CHECK_EQ_STR(a, b);
    s2.cpu_percent = 13.0;
    bar_status_text(&s2, b, sizeof b);
    CHECK(strcmp(a, b) != 0);
    s2 = s1;
    s2.bat = (struct battery){ .present = true, .percent = 50, .state = BAT_FULL };
    bar_status_text(&s2, b, sizeof b);
    CHECK(strcmp(a, b) != 0);
}

TEST(config_directives)
{
    struct config *c = config_load_string("", "t");
    CHECK_EQ_INT(c->bar.side, BAR_TOP);
    CHECK_EQ_INT(c->bar.nfields, 7);
    CHECK(!c->bar.seconds); /* HH:MM by default */
    CHECK(c->bar.date);
    config_free(c);
    c = config_load_string("bar date no\n", "t");
    CHECK(!c->bar.date);
    CHECK_EQ_INT(c->nerrors, 0);
    config_free(c);
    c = config_load_string("bar position bottom\nbar fields grid cpu clock\nbar seconds yes\n"
                           "output HDMI-1 bar left\ntray nm-applet original\nbar fields sparkle\n",
                           "t");
    CHECK_EQ_INT(c->bar.side, BAR_BOTTOM);
    CHECK_EQ_INT(c->bar.nfields, 0); /* the bad line replaced the list */
    CHECK(c->bar.seconds);
    CHECK_EQ_INT(c->noutputs, 1);
    CHECK_EQ_INT(c->outputs[0].bar_side, BAR_LEFT);
    CHECK_EQ_INT(c->bar.ntray_original, 1);
    CHECK_EQ_INT(c->nerrors, 1);
    config_free(c);
}

/* The status parts the sampler reads follow the fields. */
TEST(status_parts)
{
    struct bar_fields f = { { BF_GRID, BF_NOTIFY, BF_WIFI, BF_BATTERY, BF_VOLUME, BF_CLOCK,
                              BF_TRAY }, 7 };
    CHECK_EQ_INT((int)bar_status_parts(&f), (int)(STATUS_WIFI | STATUS_BATTERY));
    f = (struct bar_fields){ { BF_CPU, BF_MEM, BF_DISK, BF_TEMP, BF_VPN, BF_BRIGHTNESS }, 6 };
    CHECK_EQ_INT((int)bar_status_parts(&f), (int)(STATUS_CPU | STATUS_MEM | STATUS_DISK |
                                                  STATUS_TEMP | STATUS_VPN |
                                                  STATUS_BACKLIGHT));
    f.n = 0;
    CHECK_EQ_INT((int)bar_status_parts(&f), 0);
}
int main(void)
{
    t = theme_fallback();
    RUN(field_text);
    RUN(horizontal_layout);
    RUN(stacked_side_bar);
    RUN(changed_area);
    RUN(status_text);
    RUN(config_directives);
    RUN(status_parts);
    theme_free(t);
    return test_summary();
}
