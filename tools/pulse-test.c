/* deckwm-pulse-test: changes something on the sound server that deckwm
 * doesn't show, for the volume tests.
 *
 *   deckwm-pulse-test monitor-mute 0|1   (un)mute the default output's
 *                                        monitor source
 * Exits 0 once the server has done it.
 */
#include <pulse/pulseaudio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pa_mainloop *ml;
static char monitor[256];

static void sink_cb(pa_context *c, const pa_sink_info *i, int eol, void *data)
{
    if (!eol && i && i->monitor_source_name)
        snprintf(monitor, sizeof monitor, "%s", i->monitor_source_name);
}

static int success;

static void done_cb(pa_context *c, int ok, void *data)
{
    success = ok;
}

/* Run the loop until op finishes. */
static void wait_op(pa_operation *op)
{
    if (!op)
        return;
    while (pa_operation_get_state(op) == PA_OPERATION_RUNNING)
        if (pa_mainloop_iterate(ml, 1, NULL) < 0)
            break;
    pa_operation_unref(op);
}

int main(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "monitor-mute")) {
        fprintf(stderr, "usage: deckwm-pulse-test monitor-mute 0|1\n");
        return 2;
    }
    ml = pa_mainloop_new();
    pa_context *c = pa_context_new(pa_mainloop_get_api(ml), "deckwm-pulse-test");
    if (!c || pa_context_connect(c, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) < 0)
        return 1;
    for (;;) {
        pa_context_state_t st = pa_context_get_state(c);
        if (st == PA_CONTEXT_READY)
            break;
        if (!PA_CONTEXT_IS_GOOD(st) || pa_mainloop_iterate(ml, 1, NULL) < 0) {
            fprintf(stderr, "deckwm-pulse-test: no sound server\n");
            return 1;
        }
    }
    wait_op(pa_context_get_sink_info_by_name(c, "@DEFAULT_SINK@", sink_cb, NULL));
    if (!monitor[0]) {
        fprintf(stderr, "deckwm-pulse-test: the default output has no monitor\n");
        return 1;
    }
    wait_op(pa_context_set_source_mute_by_name(c, monitor, atoi(argv[2]) != 0, done_cb, NULL));
    pa_context_disconnect(c);
    pa_context_unref(c);
    pa_mainloop_free(ml);
    if (!success)
        fprintf(stderr, "deckwm-pulse-test: could not change %s\n", monitor);
    return success ? 0 : 1;
}
