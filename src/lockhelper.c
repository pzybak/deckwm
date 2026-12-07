#include "lockhelper.h"
#include "bar.h"
#include "status.h"
#include "text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/xkb.h>

extern const char deckwm_default_config[];

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

static struct config *load_config(void)
{
    const char *path = getenv("DECKWM_CONFIG");
    char *found = path && *path ? NULL : config_find();
    struct config *c = NULL;
    if (path && *path)
        c = config_load_file(path);
    else if (found)
        c = config_load_file(found);
    if (!c)
        c = config_load_string(deckwm_default_config, "<built-in config>");
    free(found);
    return c;
}

static void find_monitors(struct lh *h, bool per_monitor)
{
    h->nmon = 0;
    h->dpi = 96;
    xcb_get_geometry_reply_t *pg = xcb_get_geometry_reply(h->conn,
        xcb_get_geometry(h->conn, h->parent), NULL);
    xcb_translate_coordinates_reply_t *tr = xcb_translate_coordinates_reply(h->conn,
        xcb_translate_coordinates(h->conn, h->parent, h->screen->root, 0, 0), NULL);
    int ox = tr ? tr->dst_x : 0, oy = tr ? tr->dst_y : 0;
    free(tr);
    h->w = pg ? pg->width : h->screen->width_in_pixels;
    h->h = pg ? pg->height : h->screen->height_in_pixels;
    free(pg);
    xcb_randr_get_monitors_reply_t *r = xcb_randr_get_monitors_reply(h->conn,
        xcb_randr_get_monitors(h->conn, h->screen->root, 1), NULL);
    if (r) {
        xcb_randr_monitor_info_iterator_t it = xcb_randr_get_monitors_monitors_iterator(r);
        for (; it.rem; xcb_randr_monitor_info_next(&it)) {
            xcb_randr_monitor_info_t *m = it.data;
            /* Monitors inside our window, in window coordinates. */
            struct rect mr = { m->x - ox, m->y - oy, m->width, m->height };
            if (mr.x + mr.w <= 0 || mr.y + mr.h <= 0 || mr.x >= h->w || mr.y >= h->h)
                continue;
            if (m->width_in_millimeters > 0 && h->nmon == 0)
                h->dpi = m->width * 25.4 / m->width_in_millimeters;
            if (per_monitor && h->nmon < LH_MAX_MONITORS)
                h->mon[h->nmon++] = mr;
            else if (!per_monitor && m->width_in_millimeters > 0)
                h->dpi = m->width * 25.4 / m->width_in_millimeters;
        }
        free(r);
    }
    if (!h->nmon)
        h->mon[h->nmon++] = (struct rect){ 0, 0, h->w, h->h };
}

static bool open_fonts(struct lh *h)
{
    const char *fontdir = access(DECKWM_FONT_DIR, R_OK) == 0 ? DECKWM_FONT_DIR
                                                              : DECKWM_SOURCE_FONT_DIR;
    const char *envdir = getenv("DECKWM_FONT_DIR");
    text_add_font_dir(envdir && *envdir ? envdir : fontdir);
    const char *family = h->cfg->font ? h->cfg->font : h->theme->font;
    double px = text_pt_to_px(h->cfg->font_size, h->dpi);
    h->small = font_open_visual(family, px);
    if (!h->small)
        h->small = font_open_visual("monospace", px);
    /* The clock: about a sixth of the screen's height. */
    double big = h->mon[0].h / 6.0;
    if (big < px * 3)
        big = px * 3;
    h->big = font_open_visual(family, big);
    if (!h->big)
        h->big = font_open_visual("monospace", big);
    if (!h->small || !h->big)
        return false;
    double scale = h->dpi / 96.0;
    int pad = (int)lround(h->theme->pad * scale);
    int border = (int)lround(h->theme->border * scale);
    h->m = (struct lock_metrics){ .pad = pad > 2 ? pad : 2, .border = border > 0 ? border : 1,
                                  .ascent = font_ascent(h->small),
                                  .line = font_height(h->small),
                                  .big_ascent = font_ascent(h->big),
                                  .big_line = font_height(h->big) };
    if (h->cfg->effects)
        h->fx = fx_params_for(h->theme, scale);
    h->fx.glow = 0;
    return true;
}

bool lh_init(struct lh *h, bool per_monitor)
{
    memset(h, 0, sizeof *h);
    int sn;
    h->conn = xcb_connect(NULL, &sn);
    if (xcb_connection_has_error(h->conn)) {
        fprintf(stderr, "deckwm lock: cannot connect to X\n");
        return false;
    }
    const xcb_setup_t *setup = xcb_get_setup(h->conn);
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < sn && it.rem; i++)
        xcb_screen_next(&it);
    h->screen = it.data;
    const char *w = getenv("XSCREENSAVER_WINDOW");
    h->parent = w && *w ? (xcb_window_t)strtoul(w, NULL, 0) : h->screen->root;
    h->cfg = load_config();
    h->theme = h->cfg->theme ? theme_load(h->cfg->theme) : NULL;
    if (!h->theme)
        h->theme = theme_fallback();
    find_monitors(h, per_monitor);
    if (!open_fonts(h))
        return false;
    if (!image_init(&h->img, h->w, h->h))
        return false;
    h->win = xcb_generate_id(h->conn);
    uint32_t vals[] = { h->theme->background, XCB_EVENT_MASK_EXPOSURE };
    xcb_create_window(h->conn, XCB_COPY_FROM_PARENT, h->win, h->parent, 0, 0, (uint16_t)h->w,
                      (uint16_t)h->h, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT,
                      XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, vals);
    xcb_map_window(h->conn, h->win);
    /* xsecurelock leaves the auth window for its auth module to show. */
    if (per_monitor && h->parent != h->screen->root) {
        uint32_t above = XCB_STACK_MODE_ABOVE;
        xcb_configure_window(h->conn, h->parent, XCB_CONFIG_WINDOW_STACK_MODE, &above);
        xcb_map_window(h->conn, h->parent);
        h->mapped_parent = true;
    }
    h->gc = xcb_generate_id(h->conn);
    xcb_create_gc(h->conn, h->gc, h->win, 0, NULL);
    xcb_xkb_use_extension_reply_t *x = xcb_xkb_use_extension_reply(h->conn,
        xcb_xkb_use_extension(h->conn, 1, 0), NULL);
    free(x);
    xcb_flush(h->conn);
    return true;
}

void lh_fini(struct lh *h)
{
    deco_free(&h->ops_small);
    deco_free(&h->ops_big);
    image_free(&h->img);
    font_close(h->small);
    font_close(h->big);
    theme_free(h->theme);
    config_free(h->cfg);
    if (h->conn && h->mapped_parent) {
        xcb_unmap_window(h->conn, h->parent);
        xcb_flush(h->conn);
    }
    if (h->conn)
        xcb_disconnect(h->conn);
    memset(h, 0, sizeof *h);
}

static void put(struct lh *h)
{
    uint32_t max = xcb_get_maximum_request_length(h->conn) * 4;
    int rows = (int)((max - 64) / ((uint32_t)h->w * 4));
    if (rows < 1)
        rows = 1;
    for (int y = 0; y < h->h; y += rows) {
        int n = y + rows > h->h ? h->h - y : rows;
        xcb_put_image(h->conn, XCB_IMAGE_FORMAT_Z_PIXMAP, h->win, h->gc, (uint16_t)h->w,
                      (uint16_t)n, 0, (int16_t)y, 0, h->screen->root_depth,
                      (uint32_t)h->w * (uint32_t)n * 4,
                      (const uint8_t *)(h->img.px + (size_t)y * (size_t)h->w));
    }
    xcb_flush(h->conn);
}

void lh_draw(struct lh *h, const struct lock_view *v)
{
    image_fill(&h->img, h->theme->background);
    for (int i = 0; i < h->nmon; i++) {
        lock_build(&h->ops_small, &h->ops_big, h->theme, &h->m, h->mon[i], v, measure,
                   h->small, measure, h->big);
        raster_ops(&h->img, &h->ops_small, h->small, 0, 0);
        raster_ops(&h->img, &h->ops_big, h->big, 0, 0);
    }
    raster_effects(&h->img, &h->fx);
    put(h);
}

/* ---------- keyboard ---------- */

static xcb_xkb_get_state_reply_t *kb_state(struct lh *h)
{
    return xcb_xkb_get_state_reply(h->conn,
        xcb_xkb_get_state(h->conn, XCB_XKB_ID_USE_CORE_KBD), NULL);
}

bool lh_caps(struct lh *h)
{
    xcb_xkb_get_state_reply_t *s = kb_state(h);
    bool on = s && (s->lockedMods & XCB_MOD_MASK_LOCK);
    free(s);
    return on;
}

/* Layouts as set up ("us,de"), from _XKB_RULES_NAMES on the root. */
static int layouts(struct lh *h, char names[4][16])
{
    xcb_intern_atom_reply_t *a = xcb_intern_atom_reply(h->conn,
        xcb_intern_atom(h->conn, 1, 16, "_XKB_RULES_NAMES"), NULL);
    if (!a || !a->atom) {
        free(a);
        return 0;
    }
    xcb_get_property_reply_t *p = xcb_get_property_reply(h->conn,
        xcb_get_property(h->conn, 0, h->screen->root, a->atom, XCB_ATOM_STRING, 0, 1024), NULL);
    free(a);
    int n = 0;
    if (p) {
        /* rules\0model\0layout\0variant\0options\0 */
        const char *v = xcb_get_property_value(p);
        int len = xcb_get_property_value_length(p), field = 0;
        for (int i = 0; i < len && field < 3; i++) {
            if (field == 2) {
                const char *s = v + i;
                size_t l = strnlen(s, (size_t)(len - i));
                for (const char *q = s; q < s + l && n < 4;) {
                    size_t k = strcspn(q, ",");
                    if (k > (size_t)(s + l - q))
                        k = (size_t)(s + l - q);
                    snprintf(names[n++], 16, "%.*s", (int)k, q);
                    q += k + 1;
                }
                break;
            }
            if (v[i] == '\0')
                field++;
        }
        free(p);
    }
    return n;
}

void lh_layout(struct lh *h, char *out, size_t len)
{
    char names[4][16];
    int n = layouts(h, names);
    xcb_xkb_get_state_reply_t *s = kb_state(h);
    int g = s ? s->group : 0;
    free(s);
    if (n == 0)
        snprintf(out, len, "%s", "");
    else
        snprintf(out, len, "%s", names[g < n ? g : 0]);
}

void lh_next_layout(struct lh *h)
{
    char names[4][16];
    int n = layouts(h, names);
    if (n < 2)
        return;
    xcb_xkb_get_state_reply_t *s = kb_state(h);
    int g = s ? s->group : 0;
    free(s);
    xcb_xkb_latch_lock_state(h->conn, XCB_XKB_ID_USE_CORE_KBD, 0, 0, 1,
                             (uint8_t)((g + 1) % n), 0, 0, 0);
    xcb_flush(h->conn);
}

/* ---------- status ---------- */

void lh_status(char *out, size_t len, const struct theme *t, int missed)
{
    const char *root = getenv("DECKWM_SYSROOT");
    struct status st = { 0 };
    status_read_battery(root ? root : "", &st.bat);
    struct bar_input in = { .st = &st };
    char l[32] = "", v[64] = "";
    out[0] = '\0';
    if (bar_field_text(BF_BATTERY, &in, l, sizeof l, v, sizeof v) || *v)
        snprintf(out, len, "%s %s", l, v);
    if (missed > 0)
        snprintf(out + strlen(out), len - strlen(out), "%sMSG %d", *out ? t->separator : "",
                 missed);
}
