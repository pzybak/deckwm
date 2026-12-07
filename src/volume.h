#ifndef DECKWM_VOLUME_H
#define DECKWM_VOLUME_H

#include "loop.h"

#include <stdbool.h>

struct volume_state {
    bool connected;         /* talking to the sound server */
    bool known;             /* default output's volume is known */
    int percent;            /* can exceed 100 when boosted */
    bool muted;
    bool mic_known, mic_muted;
    char sink[96];          /* default output's description */
};

typedef void (*volume_cb)(void *data, const struct volume_state *s);

/* Connect to the sound server (NULL = the default, $PULSE_SERVER) and
 * call cb on deckwm's loop whenever volume or mute changes. */
bool volume_init(struct loop *loop, const char *server, volume_cb cb, void *data);
void volume_fini(void);
void volume_get(struct volume_state *out);

#endif
