#ifndef DECKWM_VOLUME_H
#define DECKWM_VOLUME_H

#include "loop.h"

#include <stdbool.h>

/* Volume can be boosted up to this, like wpctl -l 1.5. */
#define VOLUME_MAX_PERCENT 150

struct volume_state {
    bool connected;         /* talking to the sound server */
    bool known;             /* default output's volume is known */
    int percent;            /* can exceed 100 when boosted */
    bool muted;
    bool mic_known, mic_muted;
    char sink[96];          /* default output's description */
    char port[64];          /* its active port ("Speaker", "Headphones"), or "" */
    unsigned port_changes;  /* counts switches of output or port after the first */
    char mic[96];           /* default input's description */
};

typedef void (*volume_cb)(void *data, const struct volume_state *s);

/* Connect to the sound server (NULL = the default, $PULSE_SERVER) and
 * call cb on deckwm's loop whenever volume or mute changes. */
bool volume_init(struct loop *loop, const char *server, volume_cb cb, void *data);
void volume_fini(void);
void volume_get(struct volume_state *out);

/* Change the default output's volume by delta percent points, kept
 * within 0 and VOLUME_MAX_PERCENT and keeping the channel balance; or
 * toggle mute of the default output or input. False if not connected.
 * The new state arrives through the callback. */
bool volume_step(int delta);
bool volume_toggle_mute(void);
bool volume_toggle_mic(void);

#endif
