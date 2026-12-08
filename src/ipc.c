#include "ipc.h"
#include "ipc_proto.h"
#include "list.h"
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Once this much output waits for a client, deckwm stops reading its
 * requests until it has read some: a client that never reads can't make
 * deckwm hold more than this plus one reply. A single reply bigger than
 * this (a huge get_tree) still goes out whole. */
#define MAX_PENDING_OUT (4u * 1024u * 1024u)

struct ipc_client {
    struct list link;
    int fd;
    uint64_t id;
    bool deferred;          /* a request is waiting for ipc_reply_later() */
    bool eof;               /* it shut down writing; close once answered */
    struct buf in, out;
};

static struct {
    struct loop *loop;
    int listen_fd;
    char path[108];
    ipc_handler handler;
    struct list clients;
    uint64_t next_id, current;
    void (*gone)(uint64_t id);
} ipc = { .listen_fd = -1 };

uint64_t ipc_current_client(void)
{
    return ipc.current;
}

void ipc_set_gone_hook(void (*hook)(uint64_t client))
{
    ipc.gone = hook;
}

const char *ipc_path(void)
{
    return ipc.path;
}

static void client_close(struct ipc_client *c)
{
    if (c->deferred && ipc.gone)
        ipc.gone(c->id);
    loop_remove_fd(ipc.loop, c->fd);
    close(c->fd);
    list_remove(&c->link);
    buf_free(&c->in);
    buf_free(&c->out);
    free(c);
}

static void client_update_events(struct ipc_client *c)
{
    short in = c->eof || c->out.len > MAX_PENDING_OUT ? 0 : POLLIN;
    loop_set_fd_events(ipc.loop, c->fd, (short)(in | (c->out.len ? POLLOUT : 0)));
}

static void queue_reply(struct ipc_client *c, uint32_t type, const struct buf *payload)
{
    uint8_t hdr[IPC_HEADER_SIZE];
    ipc_write_header(hdr, (uint32_t)payload->len, type);
    buf_append(&c->out, hdr, sizeof hdr);
    buf_append(&c->out, payload->data ? payload->data : "", payload->len);
}

/* Returns false if the client must be dropped. Requests past the output
 * limit stay in c->in until the client reads (see client_progress). */
static bool process_input(struct ipc_client *c)
{
    while (!c->deferred && c->out.len <= MAX_PENDING_OUT) {
        uint32_t len, type;
        switch (ipc_read_header((const uint8_t *)c->in.data, c->in.len, &len, &type)) {
        case IPC_PARSE_SHORT:
            return true;
        case IPC_PARSE_BAD_MAGIC:
            log_warn("ipc: bad magic from client, dropping");
            return false;
        case IPC_PARSE_TOO_LARGE:
            log_warn("ipc: message of %u bytes too large, dropping", len);
            return false;
        case IPC_PARSE_OK:
            break;
        }
        if (c->in.len < IPC_HEADER_SIZE + (size_t)len)
            return true;

        /* Copy the payload out so it is NUL-terminated. */
        char *payload = malloc((size_t)len + 1);
        if (!payload)
            return false;
        memcpy(payload, c->in.data + IPC_HEADER_SIZE, len);
        payload[len] = '\0';
        buf_consume(&c->in, IPC_HEADER_SIZE + (size_t)len);

        struct buf reply = BUF_INIT;
        bool now = true;
        if (type >= IPC_TYPE_COUNT) {
            buf_puts(&reply, "{\"success\":false,\"error\":\"unknown message type\"}");
        } else {
            ipc.current = c->id;
            now = ipc.handler(type, payload, len, &reply);
            ipc.current = 0;
        }
        free(payload);
        if (now)
            queue_reply(c, type, &reply);
        else
            c->deferred = true;
        buf_free(&reply);
        if (c->out.oom)
            return false;
    }
    return true;
}

static bool flush_output(struct ipc_client *c)
{
    while (c->out.len) {
        ssize_t n = send(c->fd, c->out.data, c->out.len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            if (errno == EINTR)
                continue;
            return false;
        }
        buf_consume(&c->out, (size_t)n);
    }
    client_update_events(c);
    return true;
}

/* Answer what the client asked for and send what its socket takes. Once
 * it has shut down writing and everything is answered and sent, close
 * it. Returns false if the client was closed. */
static bool client_progress(struct ipc_client *c)
{
    for (;;) {
        if (!process_input(c)) {
            client_close(c);
            return false;
        }
        bool held = !c->deferred && c->out.len > MAX_PENDING_OUT;
        if (!flush_output(c)) {
            client_close(c);
            return false;
        }
        /* Requests were held back and the socket took enough: go on. */
        if (!held || c->out.len > MAX_PENDING_OUT)
            break;
    }
    /* A deferred request still gets its answer: the peer may only have
     * shut down writing. */
    if (c->eof && !c->deferred && !c->out.len) {
        client_close(c);
        return false;
    }
    return true;
}

void ipc_reply_later(uint64_t id, uint32_t type, const struct buf *reply)
{
    struct ipc_client *c;
    list_for_each(c, &ipc.clients, link) {
        if (c->id != id || !c->deferred)
            continue;
        c->deferred = false;
        queue_reply(c, type, reply);
        /* Requests that queued up behind this one. */
        client_progress(c);
        return;
    }
}

static void client_ready(void *data, int fd, short revents)
{
    struct ipc_client *c = data;
    if (revents & POLLIN) {
        char tmp[4096];
        for (;;) {
            ssize_t n = recv(fd, tmp, sizeof tmp, 0);
            if (n > 0) {
                buf_append(&c->in, tmp, (size_t)n);
                if (c->in.oom || c->in.len > IPC_MAX_PAYLOAD + IPC_HEADER_SIZE) {
                    client_close(c);
                    return;
                }
                continue;
            }
            if (n == 0) {
                /* Peer closed its write side; still answer what we have. */
                c->eof = true;
                break;
            }
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            client_close(c);
            return;
        }
    }
    if ((revents & (POLLERR | POLLHUP)) && !(revents & POLLIN)) {
        client_close(c);
        return;
    }
    client_progress(c);
}

static void listen_ready(void *data, int fd, short revents)
{
    for (;;) {
        int cfd = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (cfd < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                log_warn("ipc accept: %s", strerror(errno));
            return;
        }
        struct ipc_client *c = calloc(1, sizeof *c);
        if (!c) {
            close(cfd);
            continue;
        }
        c->fd = cfd;
        c->id = ++ipc.next_id;
        list_append(&ipc.clients, &c->link);
        if (loop_add_fd(ipc.loop, cfd, POLLIN, client_ready, c) < 0) {
            list_remove(&c->link);
            close(cfd);
            free(c);
        }
    }
}

int ipc_init(struct loop *loop, const char *display, ipc_handler handler)
{
    char dir[256];
    ipc.loop = loop;
    ipc.handler = handler;
    list_init(&ipc.clients);

    if (ipc_socket_path(display, ipc.path, sizeof ipc.path, dir, sizeof dir) < 0) {
        log_error("ipc: socket path too long");
        return -1;
    }
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) {
        log_error("ipc: mkdir %s: %s", dir, strerror(errno));
        return -1;
    }
    struct stat st;
    if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
        log_error("ipc: %s is not a directory owned by us", dir);
        return -1;
    }
    if ((st.st_mode & 077) && chmod(dir, 0700) < 0) {
        log_error("ipc: chmod %s: %s", dir, strerror(errno));
        return -1;
    }

    ipc.listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (ipc.listen_fd < 0) {
        log_error("ipc: socket: %s", strerror(errno));
        return -1;
    }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    memcpy(addr.sun_path, ipc.path, strlen(ipc.path) + 1);

    /* We hold the WM selection for this display, so any existing socket
     * belongs to a dead deckwm. */
    unlink(ipc.path);
    mode_t old = umask(0177);
    int rc = bind(ipc.listen_fd, (struct sockaddr *)&addr, sizeof addr);
    umask(old);
    if (rc < 0 || listen(ipc.listen_fd, 16) < 0) {
        log_error("ipc: bind %s: %s", ipc.path, strerror(errno));
        close(ipc.listen_fd);
        ipc.listen_fd = -1;
        return -1;
    }
    if (loop_add_fd(loop, ipc.listen_fd, POLLIN, listen_ready, NULL) < 0) {
        close(ipc.listen_fd);
        ipc.listen_fd = -1;
        return -1;
    }
    setenv("DECKWM_SOCK", ipc.path, 1);
    log_debug("ipc listening on %s", ipc.path);
    return 0;
}

void ipc_fini(void)
{
    if (ipc.listen_fd < 0)
        return;
    struct ipc_client *c, *tmp;
    list_for_each_safe(c, tmp, &ipc.clients, link)
        client_close(c);
    loop_remove_fd(ipc.loop, ipc.listen_fd);
    close(ipc.listen_fd);
    unlink(ipc.path);
    ipc.listen_fd = -1;
}
