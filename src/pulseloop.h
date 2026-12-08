/* libpulse's main loop interface (pa_mainloop_api) on deckwm's own poll
 * loop, so the sound server is watched without a thread of its own. */
#ifndef DECKWM_PULSELOOP_H
#define DECKWM_PULSELOOP_H
#include "loop.h"
#include <pulse/mainloop-api.h>

/* NULL if out of memory. Hand the result to pa_context_new(). */
pa_mainloop_api *pulseloop_new(struct loop *loop);
/* Frees what libpulse left behind (calling their destroy callbacks) and
 * takes everything off the loop. Free the pa_context first. */
void pulseloop_free(pa_mainloop_api *api);
#endif
