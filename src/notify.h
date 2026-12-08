/* Notifications without D-Bus or X: the list of cards, timeouts, the
 * history, markup handling and the drawing. notifyd.c talks D-Bus and
 * handles the mouse.
 */
#ifndef DECKWM_NOTIFY_H
#define DECKWM_NOTIFY_H

#include "deco.h"
#include "theme.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum notify_urgency { NU_LOW, NU_NORMAL, NU_CRITICAL };

struct notif {
    uint32_t id;
    char *app, *summary, *body;     /* body: markup already removed */
    enum notify_urgency urgency;
    int progress;                   /* 0-100, -1 = none */
    char **actions;                 /* key, label, key, label... */
    int nactions;                   /* pairs */
    long wall;                      /* time_t it arrived */
    uint64_t deadline;              /* monotonic ms, 0 = stays */
    uint64_t left;                  /* ms left while paused (hovered) */
    bool paused;
};

#define NOTIFY_HISTORY 50

struct notify_list {
    struct notif *shown;            /* on screen, newest first */
    size_t nshown, capshown;
    struct notif *hist;             /* the last NOTIFY_HISTORY, newest first */
    size_t nhist;
    uint32_t next_id;
    int missed;                     /* arrived unseen (do-not-disturb) */
};

/* Turn body markup (<b>, <a href>, entities) into plain text. */
void notify_plain(const char *markup, char *out, size_t len);

/* Timeout for a new card: the app's (ms, -1 = default, 0 = never), the
 * configured default, and urgency (critical stays, low is shorter). */
int notify_timeout(int app_ms, int default_ms, enum notify_urgency u);

/* Add or replace (replaces_id != 0 and still shown or in history).
 * Strings are copied. Returns the id. `show` false: history only. */
uint32_t notify_add(struct notify_list *l, uint32_t replaces_id, const char *app,
                    const char *summary, const char *body, enum notify_urgency u,
                    int progress, char **actions, int nactions, long wall, uint64_t now,
                    int timeout_ms, bool show);
/* Remove a shown card. Returns false if it isn't shown. */
bool notify_remove(struct notify_list *l, uint32_t id);
struct notif *notify_find(struct notify_list *l, uint32_t id);
/* Cards whose time is up, removed; ids go to out. At most max are
 * removed; call again while it returns max. */
size_t notify_expire(struct notify_list *l, uint64_t now, uint32_t *out, size_t max);
/* Pause or resume a card's countdown (the pointer is over it). */
void notify_pause(struct notif *n, bool pause, uint64_t now);
/* Next deadline among shown cards, 0 = none. */
uint64_t notify_next_deadline(const struct notify_list *l);
/* When the stack next changes by itself (monotonic ms): a visible card's
 * whole-second countdown ticks over, or any card's time is up. 0 = never
 * (no card counts down); `now` or earlier = due already. */
uint64_t notify_next_change(const struct notify_list *l, uint64_t now);
void notify_list_free(struct notify_list *l);

/* Where the stack goes in the work area. */
enum notify_corner { NC_TOP_RIGHT, NC_TOP_LEFT, NC_BOTTOM_RIGHT, NC_BOTTOM_LEFT };

struct notify_metrics {
    int pad, ascent, line, border, gap;
};

/* A clickable part: a card (action -1) or one of its buttons. */
struct notify_hit {
    struct rect r;
    uint32_t id;
    int action;
};

#define NOTIFY_VISIBLE 3

/* Build the stack inside `area`. hits gets up to maxhits regions;
 * *bounds the stack's outline (for the input window). */
void notify_build(struct deco *d, const struct theme *t, const struct notify_metrics *m,
                  struct rect area, enum notify_corner corner, const struct notify_list *l,
                  uint64_t now, deco_measure_fn measure, void *mctx, struct notify_hit *hits,
                  size_t maxhits, size_t *nhits, struct rect *bounds);

#endif
