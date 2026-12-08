/* Volume and mute from the sound server (PulseAudio or PipeWire's Pulse
 * layer) through libpulse. libpulse runs in its own thread; changes are
 * pushed to deckwm's loop through an eventfd, so nothing polls. If the
 * server goes away, it reconnects every few seconds. */
#include "volume.h"
#include "log.h"

#include <poll.h>
#include <pthread.h>
#include <pulse/pulseaudio.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define RETRY_USEC (3 * 1000 * 1000)

static struct {
    pa_threaded_mainloop *ml;
    pa_context *ctx;
    pa_time_event *retry;
    int efd;
    struct loop *loop;
    volume_cb cb;
    void *cb_data;
    pthread_mutex_t lock;       /* guards `state` */
    struct volume_state state;
    char where[256];            /* sink and port last seen */
    /* The default sink and source (mainloop thread only): events about
     * other devices, monitors included, are ignored. */
    uint32_t sink_idx, source_idx;
    bool ready;                 /* context is READY (mainloop thread's view) */
    char server[256];
} v = { .efd = -1, .lock = PTHREAD_MUTEX_INITIALIZER, .sink_idx = PA_INVALID_INDEX,
        .source_idx = PA_INVALID_INDEX };

static void notify(void)
{
    uint64_t one = 1;
    if (write(v.efd, &one, sizeof one) < 0) {
        /* eventfd full can't happen with a counter; ignore */
    }
}

static void set_connected(bool c)
{
    pthread_mutex_lock(&v.lock);
    bool changed = v.state.connected != c;
    v.state.connected = c;
    if (!c)
        v.state.known = false;
    pthread_mutex_unlock(&v.lock);
    if (changed)
        notify();
}

static int percent(const pa_cvolume *cv)
{
    return (int)((pa_cvolume_avg(cv) * 100 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM);
}

static bool same_state(const struct volume_state *a, const struct volume_state *b)
{
    return a->connected == b->connected && a->known == b->known &&
           a->percent == b->percent && a->muted == b->muted &&
           a->mic_known == b->mic_known && a->mic_muted == b->mic_muted &&
           a->port_changes == b->port_changes && !strcmp(a->sink, b->sink) &&
           !strcmp(a->port, b->port) && !strcmp(a->mic, b->mic);
}

static void sink_cb(pa_context *c, const pa_sink_info *i, int eol, void *data)
{
    if (eol || !i)
        return;
    v.sink_idx = i->index;
    pthread_mutex_lock(&v.lock);
    /* Servers send events for changes deckwm doesn't show (other
     * properties, streams' levels); only tell the WM about ours. */
    struct volume_state old = v.state;
    /* A different output (or port: speakers to headphones) counts as a
     * switch, but not the first one seen after connecting. */
    char where[256];
    snprintf(where, sizeof where, "%s/%s", i->name,
             i->active_port && i->active_port->name ? i->active_port->name : "");
    if (v.state.known && strcmp(where, v.where))
        v.state.port_changes++;
    snprintf(v.where, sizeof v.where, "%s", where);
    v.state.known = true;
    v.state.percent = percent(&i->volume);
    v.state.muted = i->mute;
    snprintf(v.state.sink, sizeof v.state.sink, "%s", i->description ? i->description : i->name);
    snprintf(v.state.port, sizeof v.state.port, "%s",
             i->active_port && i->active_port->description ? i->active_port->description : "");
    bool changed = !same_state(&old, &v.state);
    pthread_mutex_unlock(&v.lock);
    if (changed)
        notify();
}

static void source_cb(pa_context *c, const pa_source_info *i, int eol, void *data)
{
    if (eol || !i)
        return;
    v.source_idx = i->index;
    pthread_mutex_lock(&v.lock);
    struct volume_state old = v.state;
    v.state.mic_known = true;
    v.state.mic_muted = i->mute;
    snprintf(v.state.mic, sizeof v.state.mic, "%s", i->description ? i->description : i->name);
    bool changed = !same_state(&old, &v.state);
    pthread_mutex_unlock(&v.lock);
    if (changed)
        notify();
}

static void server_cb(pa_context *c, const pa_server_info *i, int eol_unused, void *data)
{
    if (!i)
        return;
    if (i->default_sink_name)
        pa_operation_unref(pa_context_get_sink_info_by_name(c, i->default_sink_name, sink_cb, NULL));
    if (i->default_source_name)
        pa_operation_unref(pa_context_get_source_info_by_name(c, i->default_source_name,
                                                              source_cb, NULL));
}

static void server_info_cb(pa_context *c, const pa_server_info *i, void *data)
{
    server_cb(c, i, 0, data);
}

static void refresh(pa_context *c)
{
    pa_operation_unref(pa_context_get_server_info(c, server_info_cb, NULL));
}

static void subscribe_cb(pa_context *c, pa_subscription_event_type_t t, uint32_t idx, void *data)
{
    bool removed = (t & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE;
    pa_operation *op = NULL;
    switch (t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) {
    case PA_SUBSCRIPTION_EVENT_SERVER:
        /* The default output or input may have changed. */
        refresh(c);
        break;
    case PA_SUBSCRIPTION_EVENT_SINK:
        /* Only the default output; other sinks don't show. Removing it
         * makes the server pick another default. */
        if (v.sink_idx == PA_INVALID_INDEX || (removed && idx == v.sink_idx))
            refresh(c);
        else if (idx == v.sink_idx && !removed)
            op = pa_context_get_sink_info_by_index(c, idx, sink_cb, NULL);
        break;
    case PA_SUBSCRIPTION_EVENT_SOURCE:
        /* Only the default input; monitors of outputs change with every
         * stream. */
        if (v.source_idx == PA_INVALID_INDEX || (removed && idx == v.source_idx))
            refresh(c);
        else if (idx == v.source_idx && !removed)
            op = pa_context_get_source_info_by_index(c, idx, source_cb, NULL);
        break;
    default:
        break;
    }
    if (op)
        pa_operation_unref(op);
}

static void connect_ctx(void);

static void retry_cb(pa_mainloop_api *api, pa_time_event *e, const struct timeval *tv, void *data)
{
    api->time_free(e);
    v.retry = NULL;
    /* The failed context is released here and only here: libpulse may
     * report failure from inside pa_context_connect() itself. */
    if (v.ctx) {
        pa_context_set_state_callback(v.ctx, NULL, NULL);
        pa_context_unref(v.ctx);
        v.ctx = NULL;
    }
    connect_ctx();
}

static void schedule_retry(void)
{
    if (v.retry)
        return;
    pa_mainloop_api *api = pa_threaded_mainloop_get_api(v.ml);
    struct timeval tv;
    pa_timeval_add(pa_gettimeofday(&tv), RETRY_USEC);
    v.retry = api->time_new(api, &tv, retry_cb, NULL);
}

static void state_cb(pa_context *c, void *data)
{
    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY:
        log_info("volume: connected to the sound server");
        v.ready = true;
        v.sink_idx = v.source_idx = PA_INVALID_INDEX;
        set_connected(true);
        pa_context_set_subscribe_callback(c, subscribe_cb, NULL);
        pa_operation_unref(pa_context_subscribe(
            c, PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE |
               PA_SUBSCRIPTION_MASK_SERVER, NULL, NULL));
        refresh(c);
        break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        if (v.state.connected)
            log_info("volume: lost the sound server; retrying");
        v.ready = false;
        set_connected(false);
        schedule_retry();
        break;
    default:
        break;
    }
}

/* Called with the mainloop lock held (or from mainloop callbacks). */
static void connect_ctx(void)
{
    if (v.ctx)
        return;
    pa_proplist *pl = pa_proplist_new();
    pa_proplist_sets(pl, PA_PROP_APPLICATION_NAME, "deckwm");
    pa_proplist_sets(pl, PA_PROP_APPLICATION_ID, "org.deckwm");
    v.ctx = pa_context_new_with_proplist(pa_threaded_mainloop_get_api(v.ml), "deckwm", pl);
    pa_proplist_free(pl);
    if (!v.ctx) {
        schedule_retry();
        return;
    }
    pa_context_set_state_callback(v.ctx, state_cb, NULL);
    if (pa_context_connect(v.ctx, v.server[0] ? v.server : NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) < 0) {
        set_connected(false);
        schedule_retry();
    }
}

static void efd_ready(void *data, int fd, short revents)
{
    uint64_t n;
    if (read(fd, &n, sizeof n) < 0)
        return;
    struct volume_state s;
    volume_get(&s);
    /* Logged here, on deckwm's thread; the log isn't for two threads. */
    log_debug("volume: %s%d%%%s%s", s.connected ? "" : "disconnected, ", s.percent,
              s.muted ? " muted" : "", s.mic_known && s.mic_muted ? ", mic muted" : "");
    if (v.cb)
        v.cb(v.cb_data, &s);
}

bool volume_init(struct loop *loop, const char *server, volume_cb cb, void *data)
{
    v.loop = loop;
    v.cb = cb;
    v.cb_data = data;
    snprintf(v.server, sizeof v.server, "%s", server ? server : "");
    v.efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (v.efd < 0 || loop_add_fd(loop, v.efd, POLLIN, efd_ready, NULL) < 0)
        return false;
    v.ml = pa_threaded_mainloop_new();
    if (!v.ml)
        return false;
    pa_threaded_mainloop_lock(v.ml);
    connect_ctx();
    pa_threaded_mainloop_unlock(v.ml);
    if (pa_threaded_mainloop_start(v.ml) < 0) {
        pa_threaded_mainloop_free(v.ml);
        v.ml = NULL;
        return false;
    }
    return true;
}

void volume_fini(void)
{
    if (v.ml) {
        pa_threaded_mainloop_lock(v.ml);
        if (v.retry) {
            pa_threaded_mainloop_get_api(v.ml)->time_free(v.retry);
            v.retry = NULL;
        }
        if (v.ctx) {
            pa_context_set_state_callback(v.ctx, NULL, NULL);
            pa_context_disconnect(v.ctx);
            pa_context_unref(v.ctx);
            v.ctx = NULL;
        }
        pa_threaded_mainloop_unlock(v.ml);
        pa_threaded_mainloop_stop(v.ml);
        pa_threaded_mainloop_free(v.ml);
        v.ml = NULL;
    }
    if (v.efd >= 0) {
        loop_remove_fd(v.loop, v.efd);
        close(v.efd);
        v.efd = -1;
    }
    memset(&v.state, 0, sizeof v.state);
}

/* ---------- changing things ---------- */

static void step_cb(pa_context *c, const pa_sink_info *i, int eol, void *data)
{
    if (eol || !i)
        return;
    int delta = (int)(intptr_t)data;
    pa_cvolume cv = i->volume;
    /* Work in whole percent steps of the loudest channel, so balance is
     * kept and 5% presses land on 5, 10, 15... */
    int now = (int)((pa_cvolume_max(&cv) * 100 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM);
    int want = now + delta;
    if (delta > 0)
        want = (now / delta + 1) * delta;
    else if (delta < 0)
        want = ((now + -delta - 1) / -delta - 1) * -delta;
    if (want < 0)
        want = 0;
    if (want > VOLUME_MAX_PERCENT)
        want = VOLUME_MAX_PERCENT;
    pa_volume_t target = (pa_volume_t)((uint64_t)want * PA_VOLUME_NORM / 100);
    if (!pa_cvolume_scale(&cv, target))
        return;
    pa_operation *op = pa_context_set_sink_volume_by_index(c, i->index, &cv, NULL, NULL);
    if (op)
        pa_operation_unref(op);
}

static bool run_locked(bool (*fn)(void *), void *arg)
{
    if (!v.ml)
        return false;
    pa_threaded_mainloop_lock(v.ml);
    bool ok = v.ctx && v.ready && fn(arg);
    pa_threaded_mainloop_unlock(v.ml);
    return ok;
}

static bool do_step(void *arg)
{
    pa_operation *op = pa_context_get_sink_info_by_name(v.ctx, "@DEFAULT_SINK@", step_cb, arg);
    if (op)
        pa_operation_unref(op);
    return op != NULL;
}

static bool do_mute(void *arg)
{
    pa_operation *op;
    if (arg) {
        bool m;
        pthread_mutex_lock(&v.lock);
        m = v.state.mic_muted;
        pthread_mutex_unlock(&v.lock);
        op = pa_context_set_source_mute_by_name(v.ctx, "@DEFAULT_SOURCE@", !m, NULL, NULL);
    } else {
        bool m;
        pthread_mutex_lock(&v.lock);
        m = v.state.muted;
        pthread_mutex_unlock(&v.lock);
        op = pa_context_set_sink_mute_by_name(v.ctx, "@DEFAULT_SINK@", !m, NULL, NULL);
    }
    if (op)
        pa_operation_unref(op);
    return op != NULL;
}

bool volume_step(int delta)
{
    return delta && run_locked(do_step, (void *)(intptr_t)delta);
}

bool volume_toggle_mute(void)
{
    return run_locked(do_mute, NULL);
}

bool volume_toggle_mic(void)
{
    return run_locked(do_mute, (void *)1);
}

void volume_get(struct volume_state *out)
{
    pthread_mutex_lock(&v.lock);
    *out = v.state;
    pthread_mutex_unlock(&v.lock);
}
