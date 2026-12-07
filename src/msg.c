/* deckwm-msg: send a command or query to a running deckwm.
 *
 *   deckwm-msg reload                 run a command
 *   deckwm-msg get_tree               print the reply JSON
 *   deckwm-msg -f clients.0.window get_tree
 *   deckwm-msg -n clients get_tree    print the number of items
 */
#include "buf.h"
#include "ipc_proto.h"
#include "json.h"

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static void usage(FILE *out)
{
    fputs("usage: deckwm-msg [-s SOCKET] [-t TYPE] [-f FIELD] [-n FIELD] [-q] [MESSAGE...]\n"
          "  TYPE is one of: command (default), get_tree, get_outputs, get_grid,\n"
          "  get_status, get_version, get_diag. A get_* name may also be given as\n"
          "  the first MESSAGE word.\n"
          "  console dmenu [-p PROMPT]  pick one of the lines on stdin in the deck\n"
          "            console and print it (exit 1 if cancelled), like dmenu\n"
          "  -f FIELD  print one field of the reply (dotted path, e.g. clients.0.window)\n"
          "  -n FIELD  print the number of items in an array or object field\n"
          "  -q        print nothing; only set the exit status\n"
          "exit status: 0 ok, 1 connection or protocol error, 2 command failed\n", out);
}

static int die(const char *what)
{
    fprintf(stderr, "deckwm-msg: %s: %s\n", what, strerror(errno));
    return 1;
}

static bool write_all(int fd, const void *data, size_t len)
{
    const char *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

/* Replies normally come at once; dmenu waits for the user. */
static int reply_timeout_ms = 5000;

static bool read_exact(int fd, void *data, size_t len)
{
    char *p = data;
    while (len) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int r = poll(&pfd, 1, reply_timeout_ms);
        if (r == 0) {
            errno = ETIMEDOUT;
            return false;
        }
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        ssize_t n = read(fd, p, len);
        if (n == 0) {
            errno = ECONNRESET;
            return false;
        }
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

/* `console dmenu [dmenu options]`: lines from stdin become the items.
 * -p sets the prompt; dmenu's other options are accepted so scripts work
 * unchanged, but the console's own look and size apply. */
static bool dmenu_payload(int argc, char **argv, int i, struct buf *out)
{
    const char *prompt = "";
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-p") && i + 1 < argc) {
            prompt = argv[++i];
        } else if (!strcmp(a, "-l") || !strcmp(a, "-m") || !strcmp(a, "-fn") ||
                   !strcmp(a, "-nb") || !strcmp(a, "-nf") || !strcmp(a, "-sb") ||
                   !strcmp(a, "-sf") || !strcmp(a, "-w")) {
            i++; /* takes a value */
        } else if (!strcmp(a, "-b") || !strcmp(a, "-f") || !strcmp(a, "-i") ||
                   !strcmp(a, "-v")) {
            /* nothing to do */
        } else {
            fprintf(stderr, "deckwm-msg: console dmenu: unknown option %s\n", a);
            return false;
        }
    }
    buf_puts(out, "{\"prompt\":");
    json_escape(out, prompt, strlen(prompt));
    buf_puts(out, ",\"items\":[");
    char line[8192];
    bool first = true;
    while (fgets(line, sizeof line, stdin)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = '\0';
        if (!first)
            buf_putc(out, ',');
        first = false;
        json_escape(out, line, n);
    }
    buf_puts(out, "]}");
    if (out->len > IPC_MAX_PAYLOAD) {
        fputs("deckwm-msg: console dmenu: input too large\n", stderr);
        return false;
    }
    return true;
}

static void print_value(const struct json *v)
{
    if (!v) {
        puts("null");
        return;
    }
    if (v->type == JSON_STRING) {
        puts(v->string);
        return;
    }
    struct buf b = BUF_INIT;
    json_dump(&b, v);
    puts(b.data ? b.data : "");
    buf_free(&b);
}

int main(int argc, char **argv)
{
    const char *sock = NULL, *field = NULL, *count = NULL;
    int type = -1;
    bool quiet = false;
    int opt;
    while ((opt = getopt(argc, argv, "+s:t:f:n:qh")) != -1) {
        switch (opt) {
        case 's': sock = optarg; break;
        case 't':
            type = ipc_type_from_name(optarg);
            if (type < 0) {
                fprintf(stderr, "deckwm-msg: unknown type '%s'\n", optarg);
                return 1;
            }
            break;
        case 'f': field = optarg; break;
        case 'n': count = optarg; break;
        case 'q': quiet = true; break;
        case 'h': usage(stdout); return 0;
        default: usage(stderr); return 1;
        }
    }
    if (type < 0 && optind < argc) {
        int t = ipc_type_from_name(argv[optind]);
        if (t > 0) {
            type = t;
            optind++;
        }
    }
    /* "console dmenu" is the documented spelling. */
    if (type < 0 && optind + 1 < argc && !strcmp(argv[optind], "console") &&
        !strcmp(argv[optind + 1], "dmenu")) {
        type = IPC_DMENU;
        optind += 2;
    }
    if (type < 0)
        type = IPC_COMMAND;

    struct buf payload = BUF_INIT;
    if (type == IPC_DMENU) {
        if (!dmenu_payload(argc, argv, optind, &payload))
            return 1;
        reply_timeout_ms = -1;
    } else {
        for (int i = optind; i < argc; i++) {
            if (i > optind)
                buf_putc(&payload, ' ');
            buf_puts(&payload, argv[i]);
        }
    }

    char path[108];
    if (!sock)
        sock = getenv("DECKWM_SOCK");
    if (!sock) {
        if (ipc_socket_path(getenv("DISPLAY"), path, sizeof path, NULL, 0) < 0) {
            fputs("deckwm-msg: socket path too long\n", stderr);
            return 1;
        }
        sock = path;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return die("socket");
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (strlen(sock) >= sizeof addr.sun_path) {
        fputs("deckwm-msg: socket path too long\n", stderr);
        return 1;
    }
    strcpy(addr.sun_path, sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        fprintf(stderr, "deckwm-msg: cannot connect to %s: %s\n", sock, strerror(errno));
        return 1;
    }

    uint8_t hdr[IPC_HEADER_SIZE];
    ipc_write_header(hdr, (uint32_t)payload.len, (uint32_t)type);
    if (!write_all(fd, hdr, sizeof hdr) ||
        !write_all(fd, payload.data ? payload.data : "", payload.len))
        return die("write");
    buf_free(&payload);

    uint32_t len, rtype;
    if (!read_exact(fd, hdr, sizeof hdr))
        return die("read reply");
    if (ipc_read_header(hdr, sizeof hdr, &len, &rtype) != IPC_PARSE_OK) {
        fputs("deckwm-msg: bad reply header\n", stderr);
        return 1;
    }
    char *reply = malloc((size_t)len + 1);
    if (!reply || !read_exact(fd, reply, len))
        return die("read reply");
    reply[len] = '\0';
    close(fd);

    const char *err;
    size_t off;
    struct json *j = json_parse(reply, len, &err, &off);
    if (!j) {
        fprintf(stderr, "deckwm-msg: bad reply JSON (%s at %zu)\n", err, off);
        free(reply);
        return 1;
    }

    int status = 0;
    if (type == IPC_DMENU) {
        /* Like dmenu: the pick on stdout, exit 1 when cancelled. */
        const struct json *sel = json_get(j, "selection");
        if (json_bool(json_get(j, "success"), false) && sel && sel->type == JSON_STRING) {
            puts(sel->string);
        } else {
            status = 1;
            const char *e = json_str(json_get(j, "error"), NULL);
            if (e && strcmp(e, "cancelled"))
                fprintf(stderr, "deckwm-msg: %s\n", e);
        }
        json_free(j);
        free(reply);
        return status;
    }
    const struct json *ok = json_get(j, "success");
    if (ok && ok->type == JSON_BOOL && !ok->boolean) {
        status = 2;
        if (!quiet && !field && !count)
            fprintf(stderr, "deckwm-msg: %s\n", json_str(json_get(j, "error"), "command failed"));
    }

    if (!quiet) {
        if (count) {
            const struct json *v = json_path(j, count);
            printf("%zu\n", v && (v->type == JSON_ARRAY || v->type == JSON_OBJECT) ? v->len : 0);
        } else if (field) {
            const struct json *v = json_path(j, field);
            if (!v)
                status = status ? status : 1;
            print_value(v);
        } else {
            puts(reply);
        }
    }
    json_free(j);
    free(reply);
    return status;
}
