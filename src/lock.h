/* Locking the screen with xsecurelock, drawn by deckwm's helpers
 * (auth_deckwm, saver_deckwm). Locks on `lock`, before sleep and on lid
 * close (logind delay inhibitor), on `loginctl lock-session`, and after
 * `lock idle` minutes without input unless an app asked not to
 * (org.freedesktop.ScreenSaver Inhibit, or a focused fullscreen window).
 */
#ifndef DECKWM_LOCK_H
#define DECKWM_LOCK_H

#include <stdbool.h>

struct json_writer;

void lock_init(void);
void lock_fini(void);
/* Lock now. False with *err (static) if it can't. */
bool lock_now(const char **err);
bool lock_active(void);
/* The system bus connection to logind and our session's object path, for
 * other calls on the session (brightness). NULL when not in a session. */
typedef struct sd_bus sd_bus;
sd_bus *lock_session_bus(const char **path);
void lock_dump(struct json_writer *w);

/* Boot panel lines: the logind session and the locker. */
struct check;
void lock_checks(struct check *session, struct check *locker, const char *sep);

#endif
