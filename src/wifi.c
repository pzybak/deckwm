/* The SSID of a wireless interface, asked from the kernel over nl80211
 * (generic netlink). This works the same with iwd, NetworkManager and
 * wpa_supplicant because it asks the kernel, not any of them. */
#include "wifi.h"
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <net/if.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define NLA_DATA(a) ((void *)((char *)(a) + NLA_HDRLEN))
#define NLA_OK(a, len) ((len) >= (int)sizeof(struct nlattr) && (a)->nla_len >= sizeof(struct nlattr) && (a)->nla_len <= (len))
#define NLA_NEXT(a, len) ((len) -= NLA_ALIGN((a)->nla_len), \
                          (struct nlattr *)(void *)((char *)(a) + NLA_ALIGN((a)->nla_len)))

static int family_id = -1;
static int sock = -1;
static uint32_t seq;

static void add_attr(char *buf, size_t *len, uint16_t type, const void *data, uint16_t dlen)
{
    struct nlattr *a = (struct nlattr *)(void *)(buf + *len);
    a->nla_type = type;
    a->nla_len = (uint16_t)(NLA_HDRLEN + dlen);
    memcpy(NLA_DATA(a), data, dlen);
    *len += NLA_ALIGN(a->nla_len);
}

/* Send a generic netlink request and hand each attribute of the replies
 * to cb. Returns false on error or timeout. */
static bool request(uint16_t family, uint8_t cmd, uint16_t attr_type, const void *attr,
                    uint16_t attr_len, int flags,
                    void (*cb)(void *ctx, const struct nlattr *a), void *ctx)
{
    char buf[256] __attribute__((aligned(4)));
    memset(buf, 0, sizeof buf);
    struct nlmsghdr *nh = (struct nlmsghdr *)(void *)buf;
    nh->nlmsg_type = family;
    nh->nlmsg_flags = (uint16_t)(NLM_F_REQUEST | flags);
    nh->nlmsg_seq = ++seq;
    struct genlmsghdr *gh = (struct genlmsghdr *)(void *)(buf + NLMSG_HDRLEN);
    gh->cmd = cmd;
    gh->version = 1;
    size_t len = NLMSG_HDRLEN + GENL_HDRLEN;
    add_attr(buf, &len, attr_type, attr, attr_len);
    nh->nlmsg_len = (uint32_t)len;
    if (send(sock, buf, len, 0) < 0)
        return false;

    char rbuf[8192] __attribute__((aligned(4)));
    for (;;) {
        struct pollfd pfd = { .fd = sock, .events = POLLIN };
        if (poll(&pfd, 1, 200) <= 0)
            return false;
        ssize_t n = recv(sock, rbuf, sizeof rbuf, 0);
        if (n <= 0)
            return false;
        int left = (int)n;
        for (struct nlmsghdr *m = (struct nlmsghdr *)(void *)rbuf; NLMSG_OK(m, left);
             m = NLMSG_NEXT(m, left)) {
            if (m->nlmsg_seq != seq)
                continue;
            if (m->nlmsg_type == NLMSG_DONE)
                return true;
            if (m->nlmsg_type == NLMSG_ERROR) {
                struct nlmsgerr *e = NLMSG_DATA(m);
                return e->error == 0;
            }
            int alen = (int)m->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
            struct nlattr *a = (struct nlattr *)(void *)((char *)NLMSG_DATA(m) + GENL_HDRLEN);
            for (; NLA_OK(a, alen); a = NLA_NEXT(a, alen))
                cb(ctx, a);
            if (!(m->nlmsg_flags & NLM_F_MULTI))
                return true;
        }
    }
}

static void family_cb(void *ctx, const struct nlattr *a)
{
    if ((a->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_FAMILY_ID)
        *(int *)ctx = *(const uint16_t *)NLA_DATA(a);
}

static bool open_socket(void)
{
    if (sock >= 0 && family_id >= 0)
        return true;
    if (sock < 0) {
        sock = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
        if (sock < 0)
            return false;
        struct sockaddr_nl sa = { .nl_family = AF_NETLINK };
        if (bind(sock, (struct sockaddr *)&sa, sizeof sa) < 0) {
            close(sock);
            sock = -1;
            return false;
        }
    }
    static const char name[] = "nl80211";
    int id = -1;
    if (!request(GENL_ID_CTRL, CTRL_CMD_GETFAMILY, CTRL_ATTR_FAMILY_NAME, name, sizeof name,
                 0, family_cb, &id) || id < 0) {
        log_debug("wifi: nl80211 not available");
        return false;
    }
    family_id = id;
    return true;
}

struct ssid_ctx {
    char *out;
    size_t len;
};

static void ssid_cb(void *ctx, const struct nlattr *a)
{
    struct ssid_ctx *c = ctx;
    if ((a->nla_type & NLA_TYPE_MASK) != NL80211_ATTR_SSID)
        return;
    size_t n = a->nla_len - NLA_HDRLEN;
    if (n >= c->len)
        n = c->len - 1;
    memcpy(c->out, NLA_DATA(a), n);
    c->out[n] = '\0';
}

/* The kernel counts every link up and down; joining another network
 * goes through a disconnect, so the SSID can only change when this does.
 * -1 if unknown. */
static long carrier_changes(const char *iface)
{
    char path[128], buf[32];
    snprintf(path, sizeof path, "/sys/class/net/%s/carrier_changes", iface);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return -1;
    buf[n] = '\0';
    char *end;
    long v = strtol(buf, &end, 10);
    return end == buf ? -1 : v;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool query_ssid(const char *iface, char *out, size_t len);

/* The last answer, reused while the link hasn't gone down and up again;
 * asked again anyway after REQUERY_MS in case the counter misses
 * something. */
#define REQUERY_MS 60000
static struct {
    bool valid;
    char iface[32];
    long changes;
    uint64_t at;
    char ssid[64];
} cache;

bool wifi_ssid(const char *iface, char *out, size_t len)
{
    long changes = carrier_changes(iface);
    uint64_t now = now_ms();
    if (cache.valid && changes >= 0 && changes == cache.changes &&
        !strcmp(cache.iface, iface) && now - cache.at < REQUERY_MS) {
        snprintf(out, len, "%s", cache.ssid);
        return true;
    }
    bool ok = query_ssid(iface, out, len);
    /* A failed request (e.g. just after the link came up) is retried at
     * the next sample, as before. */
    cache.valid = changes >= 0 && ok;
    cache.changes = changes;
    cache.at = now;
    snprintf(cache.iface, sizeof cache.iface, "%s", iface);
    snprintf(cache.ssid, sizeof cache.ssid, "%s", out);
    return ok;
}

static bool query_ssid(const char *iface, char *out, size_t len)
{
    *out = '\0';
    unsigned int idx = if_nametoindex(iface);
    if (!idx || !open_socket())
        return false;
    uint32_t ifindex = idx;
    struct ssid_ctx c = { out, len };
    if (!request((uint16_t)family_id, NL80211_CMD_GET_INTERFACE, NL80211_ATTR_IFINDEX,
                 &ifindex, sizeof ifindex, 0, ssid_cb, &c))
        return false;
    /* SSIDs are bytes; keep only printable ones so the bar stays sane. */
    for (char *p = out; *p; p++)
        if ((unsigned char)*p < 0x20)
            *p = '?';
    return *out != '\0';
}

void wifi_fini(void)
{
    if (sock >= 0)
        close(sock);
    sock = -1;
    family_id = -1;
    memset(&cache, 0, sizeof cache);
}
