/* deckwm-testclient: a tiny X client for integration tests.
 *
 * Creates one window with the requested properties, maps it, prints its
 * window id as 0x%08x on stdout and keeps running until it receives
 * WM_DELETE_WINDOW (exit 0), SIGTERM, or the connection drops.
 *
 * Every ConfigureNotify is logged to stderr as "configure X Y W H".
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/xcb.h>
#include <xcb/xcb_icccm.h>

static xcb_connection_t *conn;

static xcb_atom_t atom(const char *name)
{
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(
        conn, xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t a = r ? r->atom : XCB_NONE;
    free(r);
    return a;
}

static bool parse_size(const char *s, int *w, int *h)
{
    return sscanf(s, "%dx%d", w, h) == 2 && *w > 0 && *h > 0;
}

static void usage(void)
{
    fputs("usage: deckwm-testclient [--class NAME] [--title TITLE] [--size WxH]\n"
          "  [--min WxH] [--max WxH] [--transient-for WIN] [--type TYPE]\n"
          "  [--urgent] [--fullscreen] [--no-delete] [--no-pid]\n"
          "  [--strut LEFT,RIGHT,TOP,BOTTOM] [--bypass-compositor]\n"
          "  [--unmap-after MS] [--exit-after MS] [--bg RRGGBB]\n", stderr);
    exit(2);
}

/* --send TYPE WIN [ARGS...]: send an EWMH client message to the root, the
 * way pagers and apps do, then exit.
 *   state WIN add|remove|toggle NAME   _NET_WM_STATE (NAME without prefix)
 *   active WIN [SOURCE]                _NET_ACTIVE_WINDOW (default source 1)
 *   close WIN                          _NET_CLOSE_WINDOW
 *   warp X Y                           move the pointer there (real
 *                                      motion and crossing events) */
static int send_message(int argc, char **argv)
{
    if (argc < 2)
        usage();
    conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(conn))
        return 1;
    xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
    xcb_client_message_event_t ev = {
        .response_type = XCB_CLIENT_MESSAGE,
        .format = 32,
        .window = (xcb_window_t)strtoul(argv[1], NULL, 0),
    };
    if (!strcmp(argv[0], "state") && argc == 4) {
        char name[96];
        snprintf(name, sizeof name, "_NET_WM_STATE_%s", argv[3]);
        ev.type = atom("_NET_WM_STATE");
        ev.data.data32[0] = !strcmp(argv[2], "remove") ? 0 : !strcmp(argv[2], "add") ? 1 : 2;
        ev.data.data32[1] = atom(name);
        ev.data.data32[3] = 1;
    } else if (!strcmp(argv[0], "active")) {
        ev.type = atom("_NET_ACTIVE_WINDOW");
        ev.data.data32[0] = argc > 2 ? (uint32_t)atoi(argv[2]) : 1;
    } else if (!strcmp(argv[0], "close")) {
        ev.type = atom("_NET_CLOSE_WINDOW");
        ev.data.data32[1] = 2;
    } else if (!strcmp(argv[0], "monitor-add") && argc == 4) {
        /* monitor-add NAME WxH+X+Y MMWxMMH: a RandR 1.5 monitor, like
         * `xrandr --setmonitor NAME W/MMWxH/MMH+X+Y none`. */
        int w, h, x, y, mw, mh;
        if (sscanf(argv[2], "%dx%d+%d+%d", &w, &h, &x, &y) != 4 ||
            sscanf(argv[3], "%dx%d", &mw, &mh) != 2)
            usage();
        xcb_randr_monitor_info_t *mi = calloc(1, sizeof *mi);
        mi->name = atom(argv[1]);
        mi->primary = 0;
        mi->automatic = 0;
        mi->nOutput = 0;
        mi->x = (int16_t)x;
        mi->y = (int16_t)y;
        mi->width = (uint16_t)w;
        mi->height = (uint16_t)h;
        mi->width_in_millimeters = (uint32_t)mw;
        mi->height_in_millimeters = (uint32_t)mh;
        xcb_generic_error_t *err = xcb_request_check(conn,
            xcb_randr_set_monitor_checked(conn, scr->root, mi));
        free(mi);
        if (err) {
            fprintf(stderr, "testclient: SetMonitor failed: %u\n", err->error_code);
            return 1;
        }
        return 0;
    } else if (!strcmp(argv[0], "warp") && argc == 3) {
        xcb_generic_error_t *err = xcb_request_check(conn,
            xcb_warp_pointer_checked(conn, XCB_NONE, scr->root, 0, 0, 0, 0,
                                     (int16_t)atoi(argv[1]), (int16_t)atoi(argv[2])));
        if (err) {
            fprintf(stderr, "testclient: WarpPointer failed: %u\n", err->error_code);
            return 1;
        }
        return 0;
    } else if (!strcmp(argv[0], "monitor-del") && argc == 2) {
        xcb_generic_error_t *err = xcb_request_check(conn,
            xcb_randr_delete_monitor_checked(conn, scr->root, atom(argv[1])));
        if (err) {
            fprintf(stderr, "testclient: DeleteMonitor failed: %u\n", err->error_code);
            return 1;
        }
        return 0;
    } else {
        usage();
    }
    xcb_generic_error_t *err = xcb_request_check(conn, xcb_send_event_checked(conn, 0,
        scr->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
        (const char *)&ev));
    if (err) {
        fprintf(stderr, "testclient: SendEvent failed with error %u\n", err->error_code);
        free(err);
        return 1;
    }
    xcb_disconnect(conn);
    return 0;
}

/* --pixel FILE X Y: print the RRGGBB hex color of a pixel in a P6 PPM. */
static int ppm_pixel(const char *path, int x, int y)
{
    FILE *f = fopen(path, "rb");
    int w, h, max;
    if (!f || fscanf(f, "P6 %d %d %d", &w, &h, &max) != 3 || x < 0 || y < 0 || x >= w || y >= h) {
        fprintf(stderr, "testclient: bad ppm or coordinates\n");
        return 1;
    }
    fgetc(f); /* the single whitespace after the header */
    if (fseek(f, ((long)y * w + x) * 3, SEEK_CUR) != 0)
        return 1;
    unsigned char px[3];
    if (fread(px, 1, 3, f) != 3)
        return 1;
    fclose(f);
    printf("%02x%02x%02x\n", px[0], px[1], px[2]);
    return 0;
}

/* --grab-root FILE: save what the X server shows (above any compositor,
 * e.g. a screen locker) as a P6 PPM. */
static int grab_root(const char *path)
{
    xcb_connection_t *c = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(c))
        return 1;
    xcb_screen_t *s = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    int w = s->width_in_pixels, h = s->height_in_pixels;
    FILE *f = fopen(path, "wb");
    if (!f)
        return 1;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    /* In bands, to stay under the request size limit. */
    for (int y = 0; y < h; y += 64) {
        int n = y + 64 > h ? h - y : 64;
        xcb_get_image_reply_t *r = xcb_get_image_reply(c,
            xcb_get_image(c, XCB_IMAGE_FORMAT_Z_PIXMAP, s->root, 0, (int16_t)y, (uint16_t)w,
                          (uint16_t)n, 0xffffffff), NULL);
        if (!r) {
            fclose(f);
            return 1;
        }
        const uint8_t *d = xcb_get_image_data(r);
        for (int i = 0; i < w * n; i++) {
            uint8_t rgb[3] = { d[i * 4 + 2], d[i * 4 + 1], d[i * 4] };
            fwrite(rgb, 1, 3, f);
        }
        free(r);
    }
    fclose(f);
    xcb_disconnect(c);
    return 0;
}

/* --hold-selection NAME: own a selection until killed (pretends to be
 * another compositor when NAME is _NET_WM_CM_S0). */
static int hold_selection(const char *name)
{
    conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(conn))
        return 1;
    xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
    xcb_window_t w = xcb_generate_id(conn);
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, w, scr->root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, 0, NULL);
    xcb_set_selection_owner(conn, w, atom(name), XCB_CURRENT_TIME);
    xcb_flush(conn);
    printf("0x%08x\n", w);
    fflush(stdout);
    for (;;)
        pause();
}

/* --tray-icon CLASS RRGGBB: dock a solid-colored icon in the system tray
 * like nm-applet would, print its window id, and wait. */
static int tray_icon(const char *cls, const char *hex)
{
    conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(conn))
        return 1;
    xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
    xcb_window_t win = xcb_generate_id(conn);
    uint32_t vals[] = { (uint32_t)strtoul(hex, NULL, 16), XCB_EVENT_MASK_STRUCTURE_NOTIFY };
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, win, scr->root, 0, 0, 22, 22, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, scr->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, vals);
    size_t cl = strlen(cls);
    char wmclass[128];
    memcpy(wmclass, cls, cl + 1);
    memcpy(wmclass + cl + 1, cls, cl + 1);
    xcb_icccm_set_wm_class(conn, win, (uint32_t)(cl * 2 + 2), wmclass);
    uint32_t info[2] = { 0, 1 }; /* version 0, XEMBED_MAPPED */
    xcb_atom_t xi = atom("_XEMBED_INFO");
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, xi, xi, 32, 2, info);
    xcb_get_selection_owner_reply_t *r = xcb_get_selection_owner_reply(
        conn, xcb_get_selection_owner(conn, atom("_NET_SYSTEM_TRAY_S0")), NULL);
    xcb_window_t owner = r ? r->owner : XCB_NONE;
    free(r);
    if (!owner) {
        fputs("testclient: no system tray\n", stderr);
        return 1;
    }
    xcb_client_message_event_t ev = {
        .response_type = XCB_CLIENT_MESSAGE, .format = 32, .window = owner,
        .type = atom("_NET_SYSTEM_TRAY_OPCODE"),
        .data.data32 = { XCB_CURRENT_TIME, 0 /* REQUEST_DOCK */, win },
    };
    xcb_send_event(conn, 0, owner, XCB_EVENT_MASK_NO_EVENT, (const char *)&ev);
    xcb_flush(conn);
    printf("0x%08x\n", win);
    fflush(stdout);
    for (;;) {
        xcb_generic_event_t *e = xcb_wait_for_event(conn);
        if (!e)
            return 0;
        free(e);
    }
}

/* --paint-pair WIN1 WIN2 COUNT: COUNT times, 60 ms apart, fill a square
 * near the top-left of both windows with a new gray, both in one request
 * batch: two far-apart changes that reach the compositor together. */
static int paint_pair(const char *a, const char *b, int count)
{
    conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(conn))
        return 1;
    xcb_window_t w[2] = { (xcb_window_t)strtoul(a, NULL, 0), (xcb_window_t)strtoul(b, NULL, 0) };
    xcb_gcontext_t gc = xcb_generate_id(conn);
    xcb_create_gc(conn, gc, w[0], 0, NULL);
    for (int i = 0; i < count; i++) {
        uint32_t v = 0x20 + (uint32_t)(i * 37) % 0xc0, gray = v << 16 | v << 8 | v;
        xcb_change_gc(conn, gc, XCB_GC_FOREGROUND, &gray);
        xcb_rectangle_t r = { 10, 10, 40, 40 };
        for (int k = 0; k < 2; k++)
            xcb_poly_fill_rectangle(conn, w[k], gc, 1, &r);
        xcb_flush(conn);
        usleep(60000);
    }
    /* Wait until the server has done it all. */
    free(xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), NULL));
    xcb_disconnect(conn);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "--paint-pair"))
        return paint_pair(argv[2], argv[3], atoi(argv[4]));
    if (argc > 1 && !strcmp(argv[1], "--send"))
        return send_message(argc - 2, argv + 2);
    if (argc == 4 && !strcmp(argv[1], "--tray-icon"))
        return tray_icon(argv[2], argv[3]);
    if (argc == 5 && !strcmp(argv[1], "--pixel"))
        return ppm_pixel(argv[2], atoi(argv[3]), atoi(argv[4]));
    if (argc == 3 && !strcmp(argv[1], "--grab-root"))
        return grab_root(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "--hold-selection"))
        return hold_selection(argv[2]);
    const char *cls = "deckwm-testclient", *title = "deckwm test client";
    const char *type = NULL;
    int w = 300, h = 200, minw = 0, minh = 0, maxw = 0, maxh = 0;
    long transient = 0;
    bool urgent = false, fullscreen = false, del = true, pid = true;
    bool bypass = false;
    int strut[4] = { 0 };
    bool has_strut = false;
    int partial[12] = { 0 };
    bool has_partial = false;
    int px = 10, py = 10;
    int unmap_after = 0, exit_after = 0;
    long bg = -1;           /* --bg RRGGBB: fill color (TrueColor visuals) */

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define NEEDARG() do { if (!v) usage(); i++; } while (0)
        if (!strcmp(a, "--class")) { NEEDARG(); cls = v; }
        else if (!strcmp(a, "--title")) { NEEDARG(); title = v; }
        else if (!strcmp(a, "--size")) { NEEDARG(); if (!parse_size(v, &w, &h)) usage(); }
        else if (!strcmp(a, "--min")) { NEEDARG(); if (!parse_size(v, &minw, &minh)) usage(); }
        else if (!strcmp(a, "--max")) { NEEDARG(); if (!parse_size(v, &maxw, &maxh)) usage(); }
        else if (!strcmp(a, "--transient-for")) { NEEDARG(); transient = strtol(v, NULL, 0); }
        else if (!strcmp(a, "--type")) { NEEDARG(); type = v; }
        else if (!strcmp(a, "--strut")) {
            NEEDARG();
            if (sscanf(v, "%d,%d,%d,%d", &strut[0], &strut[1], &strut[2], &strut[3]) != 4)
                usage();
            has_strut = true;
        }
        else if (!strcmp(a, "--strut-partial")) {
            NEEDARG();
            if (sscanf(v, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &partial[0], &partial[1],
                       &partial[2], &partial[3], &partial[4], &partial[5], &partial[6],
                       &partial[7], &partial[8], &partial[9], &partial[10], &partial[11]) != 12)
                usage();
            has_partial = true;
        }
        else if (!strcmp(a, "--pos")) {
            NEEDARG();
            if (sscanf(v, "%d,%d", &px, &py) != 2)
                usage();
        }
        else if (!strcmp(a, "--unmap-after")) { NEEDARG(); unmap_after = atoi(v); }
        else if (!strcmp(a, "--exit-after")) { NEEDARG(); exit_after = atoi(v); }
        else if (!strcmp(a, "--bg")) { NEEDARG(); bg = strtol(v, NULL, 16); }
        else if (!strcmp(a, "--urgent")) urgent = true;
        else if (!strcmp(a, "--fullscreen")) fullscreen = true;
        else if (!strcmp(a, "--no-delete")) del = false;
        else if (!strcmp(a, "--no-pid")) pid = false;
        else if (!strcmp(a, "--bypass-compositor")) bypass = true;
        else usage();
#undef NEEDARG
    }

    conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(conn)) {
        fputs("testclient: cannot connect\n", stderr);
        return 1;
    }
    xcb_screen_t *scr = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
    xcb_window_t win = xcb_generate_id(conn);
    uint32_t vals[] = { bg >= 0 ? (uint32_t)bg : scr->black_pixel,
                        XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_EXPOSURE |
                        XCB_EVENT_MASK_FOCUS_CHANGE };
    xcb_create_window(conn, XCB_COPY_FROM_PARENT, win, scr->root, (int16_t)px, (int16_t)py,
                      (uint16_t)w, (uint16_t)h, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      scr->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, vals);

    /* WM_CLASS is "instance\0class\0". */
    size_t cl = strlen(cls);
    char *wmclass = malloc(cl * 2 + 2);
    memcpy(wmclass, cls, cl + 1);
    memcpy(wmclass + cl + 1, cls, cl + 1);
    xcb_icccm_set_wm_class(conn, win, (uint32_t)(cl * 2 + 2), wmclass);
    free(wmclass);

    xcb_atom_t utf8 = atom("UTF8_STRING");
    xcb_icccm_set_wm_name(conn, win, XCB_ATOM_STRING, 8, (uint32_t)strlen(title), title);
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom("_NET_WM_NAME"),
                        utf8, 8, (uint32_t)strlen(title), title);

    xcb_atom_t wm_protocols = atom("WM_PROTOCOLS");
    xcb_atom_t wm_delete = atom("WM_DELETE_WINDOW");
    if (del)
        xcb_icccm_set_wm_protocols(conn, win, wm_protocols, 1, &wm_delete);

    if (pid) {
        uint32_t p = (uint32_t)getpid();
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom("_NET_WM_PID"),
                            XCB_ATOM_CARDINAL, 32, 1, &p);
    }

    xcb_size_hints_t hints = { 0 };
    xcb_icccm_size_hints_set_size(&hints, 1, w, h);
    if (minw)
        xcb_icccm_size_hints_set_min_size(&hints, minw, minh);
    if (maxw)
        xcb_icccm_size_hints_set_max_size(&hints, maxw, maxh);
    xcb_icccm_set_wm_normal_hints(conn, win, &hints);

    xcb_icccm_wm_hints_t wmh = { 0 };
    xcb_icccm_wm_hints_set_input(&wmh, 1);
    if (urgent)
        xcb_icccm_wm_hints_set_urgency(&wmh);
    xcb_icccm_set_wm_hints(conn, win, &wmh);

    if (transient)
        xcb_icccm_set_wm_transient_for(conn, win, (xcb_window_t)transient);

    if (type) {
        char name[64];
        snprintf(name, sizeof name, "_NET_WM_WINDOW_TYPE_%s", type);
        for (char *p = name + 20; *p; p++)
            if (*p >= 'a' && *p <= 'z')
                *p = (char)(*p - 'a' + 'A');
        xcb_atom_t t = atom(name);
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win,
                            atom("_NET_WM_WINDOW_TYPE"), XCB_ATOM_ATOM, 32, 1, &t);
    }
    if (fullscreen) {
        xcb_atom_t fs = atom("_NET_WM_STATE_FULLSCREEN");
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom("_NET_WM_STATE"),
                            XCB_ATOM_ATOM, 32, 1, &fs);
    }
    if (has_strut) {
        uint32_t s[12] = { (uint32_t)strut[0], (uint32_t)strut[1],
                           (uint32_t)strut[2], (uint32_t)strut[3] };
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom("_NET_WM_STRUT"),
                            XCB_ATOM_CARDINAL, 32, 4, s);
    }
    if (has_partial) {
        uint32_t s[12];
        for (int i = 0; i < 12; i++)
            s[i] = (uint32_t)partial[i];
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win,
                            atom("_NET_WM_STRUT_PARTIAL"), XCB_ATOM_CARDINAL, 32, 12, s);
    }
    if (bypass) {
        uint32_t one = 1;
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win,
                            atom("_NET_WM_BYPASS_COMPOSITOR"), XCB_ATOM_CARDINAL,
                            32, 1, &one);
    }

    xcb_map_window(conn, win);
    xcb_flush(conn);
    printf("0x%08x\n", win);
    fflush(stdout);

    int fd = xcb_get_file_descriptor(conn);
    long elapsed = 0;
    for (;;) {
        xcb_generic_event_t *ev;
        while ((ev = xcb_poll_for_event(conn))) {
            switch (ev->response_type & ~0x80) {
            case XCB_CONFIGURE_NOTIFY: {
                xcb_configure_notify_event_t *c = (void *)ev;
                fprintf(stderr, "configure %d %d %d %d\n", c->x, c->y, c->width, c->height);
                break;
            }
            case XCB_CLIENT_MESSAGE: {
                xcb_client_message_event_t *m = (void *)ev;
                if (m->type == wm_protocols && m->data.data32[0] == wm_delete) {
                    fputs("delete\n", stderr);
                    xcb_disconnect(conn);
                    return 0;
                }
                break;
            }
            case XCB_FOCUS_IN:
                fputs("focus-in\n", stderr);
                break;
            default:
                break;
            }
            free(ev);
        }
        if (xcb_connection_has_error(conn))
            return 1;
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv = { 0, 50000 };
        select(fd + 1, &rfds, NULL, NULL, &tv);
        elapsed += 50;
        if (unmap_after && elapsed >= unmap_after) {
            xcb_unmap_window(conn, win);
            xcb_flush(conn);
            unmap_after = 0;
        }
        if (exit_after && elapsed >= exit_after)
            return 0;
    }
}
