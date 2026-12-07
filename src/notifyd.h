/* The notification daemon: org.freedesktop.Notifications 1.2 on the
 * session bus (sd-bus), cards drawn by the compositor, clicks through a
 * small input-only window over the stack. The model is in notify.c.
 */
#ifndef DECKWM_NOTIFYD_H
#define DECKWM_NOTIFYD_H

#include "deco.h"

#include <stdbool.h>
#include <xcb/xcb.h>

struct font;
struct json_writer;

void notifyd_init(void);
void notifyd_fini(void);

/* Commands. */
void notifyd_dismiss(bool all);
/* mode: 1 on, 0 off, -1 toggle. */
void notifyd_dnd(int mode);
/* The history in the console; picking one runs its default action. */
bool notifyd_history(const char **err);

/* For the bar: notifications that arrived unseen, and do-not-disturb. */
int notifyd_missed(void);
bool notifyd_dnd_on(void);

/* For the compositor. */
const struct deco *notifyd_ops(struct font **font);
bool notifyd_wants_compositing(void);   /* a critical card is up */

/* X input on the stack's window. True if the event was ours. */
bool notifyd_button(const xcb_button_press_event_t *ev);
bool notifyd_motion(const xcb_motion_notify_event_t *ev);
bool notifyd_leave(const xcb_leave_notify_event_t *ev);
bool notifyd_owns(xcb_window_t win);
/* Something was raised: keep the stack's input window on top. */
void notifyd_raise(void);

void notifyd_dump(struct json_writer *w);

/* Boot panel line: are we serving notifications? */
struct check;
void notifyd_check(struct check *out);

#endif
