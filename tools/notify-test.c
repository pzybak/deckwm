/* deckwm-notify-test: send desktop notifications for tests, like a small
 * notify-send that can also wait for the answer.
 *
 *   deckwm-notify-test [--app A] [--summary S] [--body B] [--urgency 0|1|2]
 *       [--timeout MS] [--progress N] [--action KEY:LABEL]... [--replaces ID]
 *       [--wait]            prints the id; --wait then prints "action KEY"
 *                           or "closed REASON" for it
 *   deckwm-notify-test --close ID
 *   deckwm-notify-test --caps | --info
 *   deckwm-notify-test --inhibit APP   org.freedesktop.ScreenSaver.Inhibit,
 *                           held until killed
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

#define DEST "org.freedesktop.Notifications"
#define PATH "/org/freedesktop/Notifications"

static uint32_t want_id;
static int done;

static int on_signal(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    uint32_t id;
    if (sd_bus_message_is_signal(m, DEST, "ActionInvoked")) {
        const char *key;
        if (sd_bus_message_read(m, "us", &id, &key) >= 0 && id == want_id) {
            printf("action %s\n", key);
            done = 1;
        }
    } else if (sd_bus_message_is_signal(m, DEST, "NotificationClosed")) {
        uint32_t reason;
        if (sd_bus_message_read(m, "uu", &id, &reason) >= 0 && id == want_id) {
            printf("closed %u\n", reason);
            done = 1;
        }
    }
    fflush(stdout);
    return 0;
}

static int die(const char *what, int rc)
{
    fprintf(stderr, "deckwm-notify-test: %s: %s\n", what, strerror(-rc));
    return 1;
}

int main(int argc, char **argv)
{
    const char *app = "test", *summary = "", *body = "";
    int urgency = -1, timeout = -1, progress = -1, wait = 0;
    uint32_t replaces = 0, close_id = 0;
    const char *actions[32];
    int nact = 0;
    int caps = 0, info = 0;
    const char *inhibit = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(name) (!strcmp(a, name) && v && ++i)
        if (ARG("--app")) app = v;
        else if (ARG("--summary")) summary = v;
        else if (ARG("--body")) body = v;
        else if (ARG("--urgency")) urgency = atoi(v);
        else if (ARG("--timeout")) timeout = atoi(v);
        else if (ARG("--progress")) progress = atoi(v);
        else if (ARG("--replaces")) replaces = (uint32_t)strtoul(v, NULL, 10);
        else if (ARG("--close")) close_id = (uint32_t)strtoul(v, NULL, 10);
        else if (ARG("--action") && nact < 30) actions[nact++] = v;
        else if (!strcmp(a, "--wait")) wait = 1;
        else if (ARG("--inhibit")) inhibit = v;
        else if (!strcmp(a, "--caps")) caps = 1;
        else if (!strcmp(a, "--info")) info = 1;
        else {
            fprintf(stderr, "deckwm-notify-test: bad argument %s\n", a);
            return 2;
        }
#undef ARG
    }
    sd_bus *bus;
    int rc = sd_bus_open_user(&bus);
    if (rc < 0)
        return die("session bus", rc);
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL;
    if (inhibit) {
        /* Like a video player: keep the screen awake until killed. */
        rc = sd_bus_call_method(bus, "org.freedesktop.ScreenSaver",
                                "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver",
                                "Inhibit", &err, &reply, "ss", inhibit, "playing a video");
        if (rc < 0) {
            fprintf(stderr, "deckwm-notify-test: %s\n", err.message ? err.message : "failed");
            return 1;
        }
        uint32_t cookie = 0;
        sd_bus_message_read(reply, "u", &cookie);
        printf("%u\n", cookie);
        fflush(stdout);
        for (;;)
            pause();
    }
    if (caps || info) {
        rc = sd_bus_call_method(bus, DEST, PATH, DEST, caps ? "GetCapabilities"
                                                            : "GetServerInformation",
                                &err, &reply, "");
        if (rc < 0) {
            fprintf(stderr, "deckwm-notify-test: %s\n", err.message ? err.message : "failed");
            return 1;
        }
        if (caps) {
            char **v = NULL;
            sd_bus_message_read_strv(reply, &v);
            for (char **p = v; p && *p; p++)
                printf("%s\n", *p), free(*p);
            free(v);
        } else {
            const char *n, *vendor, *ver, *spec;
            sd_bus_message_read(reply, "ssss", &n, &vendor, &ver, &spec);
            printf("%s %s %s %s\n", n, vendor, ver, spec);
        }
        sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(bus);
        return 0;
    }
    if (close_id) {
        rc = sd_bus_call_method(bus, DEST, PATH, DEST, "CloseNotification", &err, NULL, "u",
                                close_id);
        sd_bus_error_free(&err);
        sd_bus_flush_close_unref(bus);
        return rc < 0 ? 1 : 0;
    }
    if (wait)
        sd_bus_match_signal(bus, NULL, DEST, PATH, DEST, NULL, on_signal, NULL);
    sd_bus_message *m;
    rc = sd_bus_message_new_method_call(bus, &m, DEST, PATH, DEST, "Notify");
    if (rc >= 0)
        rc = sd_bus_message_append(m, "susss", app, replaces, "", summary, body);
    if (rc >= 0)
        rc = sd_bus_message_open_container(m, 'a', "s");
    for (int i = 0; rc >= 0 && i < nact; i++) {
        char key[128];
        const char *colon = strchr(actions[i], ':');
        snprintf(key, sizeof key, "%.*s", colon ? (int)(colon - actions[i]) : (int)strlen(actions[i]),
                 actions[i]);
        rc = sd_bus_message_append(m, "ss", key, colon ? colon + 1 : key);
    }
    if (rc >= 0)
        rc = sd_bus_message_close_container(m);
    if (rc >= 0)
        rc = sd_bus_message_open_container(m, 'a', "{sv}");
    if (rc >= 0 && urgency >= 0)
        rc = sd_bus_message_append(m, "{sv}", "urgency", "y", (uint8_t)urgency);
    if (rc >= 0 && progress >= 0)
        rc = sd_bus_message_append(m, "{sv}", "value", "i", progress);
    /* Something deckwm must skip over. */
    if (rc >= 0)
        rc = sd_bus_message_append(m, "{sv}", "desktop-entry", "s", app);
    if (rc >= 0)
        rc = sd_bus_message_close_container(m);
    if (rc >= 0)
        rc = sd_bus_message_append(m, "i", timeout);
    if (rc < 0)
        return die("build message", rc);
    rc = sd_bus_call(bus, m, 5 * 1000 * 1000, &err, &reply);
    if (rc < 0) {
        fprintf(stderr, "deckwm-notify-test: %s\n", err.message ? err.message : strerror(-rc));
        return 1;
    }
    sd_bus_message_read(reply, "u", &want_id);
    printf("%u\n", want_id);
    fflush(stdout);
    while (wait && !done) {
        rc = sd_bus_process(bus, NULL);
        if (rc < 0)
            return die("process", rc);
        if (rc == 0 && sd_bus_wait(bus, 15 * 1000 * 1000) <= 0)
            return 3; /* nothing came */
    }
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
    sd_bus_flush_close_unref(bus);
    return 0;
}
