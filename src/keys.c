#include "keys.h"
#include "config.h"
#include "log.h"

#include <stdlib.h>
#include <string.h>
#include <xcb/xkb.h>
#include <xkbcommon/xkbcommon-x11.h>
#include <xkbcommon/xkbcommon.h>

struct grab {
    uint8_t keycode;
    uint16_t mods;
    bool release;
    const struct binding *binding;
};

static struct {
    xcb_connection_t *conn;
    xcb_window_t root;
    struct xkb_context *ctx;
    struct xkb_keymap *keymap;
    struct xkb_state *state;      /* scratch state for keysym/text lookups */
    int32_t device_id;
    uint8_t event_base;
    uint16_t numlock;
    struct grab *grabs;
    size_t ngrabs;
} k;

uint8_t keys_xkb_event_base(void)
{
    return k.event_base;
}

static uint16_t find_numlock_mask(void)
{
    xcb_get_modifier_mapping_reply_t *mm = xcb_get_modifier_mapping_reply(
        k.conn, xcb_get_modifier_mapping(k.conn), NULL);
    if (!mm)
        return 0;
    xcb_keycode_t *codes = xcb_get_modifier_mapping_keycodes(mm);
    int per = mm->keycodes_per_modifier;
    uint16_t mask = 0;
    for (int mod = 0; mod < 8 && !mask; mod++) {
        for (int i = 0; i < per; i++) {
            xcb_keycode_t code = codes[mod * per + i];
            if (!code)
                continue;
            const xkb_keysym_t *syms;
            int n = xkb_keymap_key_get_syms_by_level(k.keymap, code, 0, 0, &syms);
            for (int s = 0; s < n; s++)
                if (syms[s] == XKB_KEY_Num_Lock)
                    mask = (uint16_t)(1u << mod);
        }
    }
    free(mm);
    return mask;
}

static int load_keymap(void)
{
    struct xkb_keymap *km = xkb_x11_keymap_new_from_device(
        k.ctx, k.conn, k.device_id, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!km) {
        log_error("failed to load keymap from X server");
        return -1;
    }
    struct xkb_state *st = xkb_state_new(km);
    if (!st) {
        xkb_keymap_unref(km);
        return -1;
    }
    xkb_state_unref(k.state);
    xkb_keymap_unref(k.keymap);
    k.keymap = km;
    k.state = st;
    k.numlock = find_numlock_mask();
    return 0;
}

int keys_init(xcb_connection_t *conn, xcb_window_t root)
{
    k.conn = conn;
    k.root = root;
    if (!xkb_x11_setup_xkb_extension(conn, XKB_X11_MIN_MAJOR_XKB_VERSION,
                                     XKB_X11_MIN_MINOR_XKB_VERSION,
                                     XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS,
                                     NULL, NULL, &k.event_base, NULL)) {
        log_error("X server lacks the XKB extension");
        return -1;
    }
    k.ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    k.device_id = xkb_x11_get_core_keyboard_device_id(conn);
    if (!k.ctx || k.device_id < 0 || load_keymap() < 0)
        return -1;

    enum {
        events = XCB_XKB_EVENT_TYPE_NEW_KEYBOARD_NOTIFY | XCB_XKB_EVENT_TYPE_MAP_NOTIFY,
        nkn = XCB_XKB_NKN_DETAIL_KEYCODES,
        map_parts = XCB_XKB_MAP_PART_KEY_TYPES | XCB_XKB_MAP_PART_KEY_SYMS |
                    XCB_XKB_MAP_PART_MODIFIER_MAP | XCB_XKB_MAP_PART_EXPLICIT_COMPONENTS |
                    XCB_XKB_MAP_PART_KEY_ACTIONS | XCB_XKB_MAP_PART_VIRTUAL_MODS |
                    XCB_XKB_MAP_PART_VIRTUAL_MOD_MAP,
    };
    static const xcb_xkb_select_events_details_t details = {
        .affectNewKeyboard = nkn,
        .newKeyboardDetails = nkn,
    };
    xcb_xkb_select_events_aux(conn, (xcb_xkb_device_spec_t)k.device_id, events, 0, 0,
                              map_parts, map_parts, &details);
    return 0;
}

void keys_fini(void)
{
    free(k.grabs);
    xkb_state_unref(k.state);
    xkb_keymap_unref(k.keymap);
    xkb_context_unref(k.ctx);
    memset(&k, 0, sizeof k);
}

static void add_grab(uint8_t code, uint16_t mods, const struct binding *b)
{
    struct grab *g = realloc(k.grabs, (k.ngrabs + 1) * sizeof *g);
    if (!g)
        return;
    k.grabs = g;
    k.grabs[k.ngrabs++] = (struct grab){ code, mods, b->release, b };
}

/* Collect every keycode that produces `sym` in the first layout. A match
 * on a shifted level adds Shift, so "bindsym $mod+A" means $mod+Shift+a. */
static void resolve(const struct binding *b)
{
    if (b->by_code) {
        add_grab(b->keycode, b->mods, b);
        return;
    }
    xkb_keycode_t min = xkb_keymap_min_keycode(k.keymap);
    xkb_keycode_t max = xkb_keymap_max_keycode(k.keymap);
    bool found = false;
    for (xkb_keycode_t code = min; code <= max && code <= 255; code++) {
        int nlevels = (int)xkb_keymap_num_levels_for_key(k.keymap, code, 0);
        for (int level = 0; level < nlevels && level < 2; level++) {
            const xkb_keysym_t *syms;
            int n = xkb_keymap_key_get_syms_by_level(k.keymap, code, 0,
                                                     (xkb_level_index_t)level, &syms);
            bool hit = false;
            for (int s = 0; s < n; s++)
                if (syms[s] == b->keysym)
                    hit = true;
            if (!hit)
                continue;
            add_grab((uint8_t)code, (uint16_t)(b->mods | (level ? MOD_SHIFT : 0)), b);
            found = true;
            break; /* level 0 wins over level 1 for this key */
        }
    }
    if (!found) {
        char name[64];
        xkb_keysym_get_name(b->keysym, name, sizeof name);
        log_warn("%s:%d: key %s is not on the current keyboard layout",
                 b->file, b->line, name);
    }
}

void keys_grab(const struct config *cfg)
{
    xcb_ungrab_key(k.conn, XCB_GRAB_ANY, k.root, XCB_MOD_MASK_ANY);
    free(k.grabs);
    k.grabs = NULL;
    k.ngrabs = 0;
    if (!cfg)
        return;
    for (size_t i = 0; i < cfg->nbindings; i++)
        resolve(&cfg->bindings[i]);

    uint16_t extra[4] = { 0, XCB_MOD_MASK_LOCK, k.numlock,
                          (uint16_t)(XCB_MOD_MASK_LOCK | k.numlock) };
    int nextra = k.numlock ? 4 : 2;
    for (size_t i = 0; i < k.ngrabs; i++) {
        /* Press and release grabs are the same X grab; skip duplicates. */
        bool dup = false;
        for (size_t j = 0; j < i; j++)
            if (k.grabs[j].keycode == k.grabs[i].keycode && k.grabs[j].mods == k.grabs[i].mods)
                dup = true;
        if (dup)
            continue;
        for (int e = 0; e < nextra; e++)
            xcb_grab_key(k.conn, 1, k.root, (uint16_t)(k.grabs[i].mods | extra[e]),
                         k.grabs[i].keycode, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
    }
    log_debug("grabbed %zu key combinations", k.ngrabs);
}

bool keys_handle_xkb_event(xcb_generic_event_t *ev, const struct config *cfg)
{
    /* All XKB events share one event code; the subtype is byte 1. */
    uint8_t xkb_type = ((const uint8_t *)ev)[1];
    if (xkb_type == XCB_XKB_NEW_KEYBOARD_NOTIFY) {
        const xcb_xkb_new_keyboard_notify_event_t *e = (const void *)ev;
        if (e->deviceID != k.device_id || !(e->changed & XCB_XKB_NKN_DETAIL_KEYCODES))
            return false;
    } else if (xkb_type == XCB_XKB_MAP_NOTIFY) {
        const xcb_xkb_map_notify_event_t *e = (const void *)ev;
        if (e->deviceID != k.device_id)
            return false;
    } else {
        return false;
    }
    if (load_keymap() < 0)
        return false;
    log_debug("keymap changed, regrabbing keys");
    keys_grab(cfg);
    return true;
}

const char *keys_match(const struct config *cfg, uint8_t keycode, uint16_t state,
                       bool release)
{
    uint16_t mods = state & 0xff & (uint16_t)~(XCB_MOD_MASK_LOCK | k.numlock);
    for (size_t i = 0; i < k.ngrabs; i++) {
        const struct grab *g = &k.grabs[i];
        if (g->keycode == keycode && g->mods == mods && g->release == release)
            return g->binding->command;
    }
    return NULL;
}

static void set_state(uint16_t state)
{
    /* Core event state: bits 0-7 modifiers, bits 13-14 the group. */
    xkb_state_update_mask(k.state, state & 0xff, 0, 0, 0, 0, (state >> 13) & 3);
}

uint32_t keys_keysym(uint8_t keycode, uint16_t state)
{
    set_state(state);
    return xkb_state_key_get_one_sym(k.state, keycode);
}

int keys_utf8(uint8_t keycode, uint16_t state, char *out, size_t outlen)
{
    set_state(state);
    int n = xkb_state_key_get_utf8(k.state, keycode, out, outlen);
    if (n < 0 || (size_t)n >= outlen)
        return 0;
    /* Control characters are not text. */
    if (n == 1 && ((unsigned char)out[0] < 0x20 || out[0] == 0x7f))
        return 0;
    return n;
}
