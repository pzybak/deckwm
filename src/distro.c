#include "distro.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The value of KEY= in os-release text, quotes removed. */
static void value_of(const char *text, const char *key, char *out, size_t len)
{
    out[0] = '\0';
    size_t kl = strlen(key);
    for (const char *s = text; s && *s; s = strchr(s, '\n') ? strchr(s, '\n') + 1 : NULL) {
        if (strncmp(s, key, kl) || s[kl] != '=')
            continue;
        const char *v = s + kl + 1;
        size_t n = strcspn(v, "\n");
        if (n && (v[0] == '"' || v[0] == '\'')) {
            char q = v[0];
            v++;
            n--;
            if (n && v[n - 1] == q)
                n--;
        }
        snprintf(out, len, "%.*s", (int)n, v);
    }
}

static bool has_word(const char *list, const char *w)
{
    size_t wl = strlen(w);
    for (const char *s = list; *s;) {
        while (*s == ' ')
            s++;
        size_t n = strcspn(s, " ");
        if (n == wl && !strncmp(s, w, wl))
            return true;
        s += n;
    }
    return false;
}

void distro_parse(const char *text, struct distro *out)
{
    char id[64], like[256], pretty[64];
    value_of(text, "ID", id, sizeof id);
    value_of(text, "ID_LIKE", like, sizeof like);
    value_of(text, "PRETTY_NAME", pretty, sizeof pretty);
    snprintf(out->name, sizeof out->name, "%s", *pretty ? pretty : *id ? id : "Linux");
    static const struct { const char *id; enum distro_family f; } map[] = {
        { "arch", DISTRO_ARCH }, { "debian", DISTRO_DEBIAN }, { "ubuntu", DISTRO_DEBIAN },
        { "fedora", DISTRO_FEDORA }, { "rhel", DISTRO_FEDORA }, { "suse", DISTRO_SUSE },
        { "opensuse", DISTRO_SUSE }, { "void", DISTRO_VOID }, { "alpine", DISTRO_ALPINE },
    };
    out->family = DISTRO_UNKNOWN;
    /* ID first (Manjaro's ID_LIKE says arch; Mint's says ubuntu debian). */
    if (!strncmp(id, "opensuse", 8)) {  /* opensuse-tumbleweed, opensuse-leap */
        out->family = DISTRO_SUSE;
        return;
    }
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (!strcmp(id, map[i].id)) {
            out->family = map[i].f;
            return;
        }
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (has_word(like, map[i].id)) {
            out->family = map[i].f;
            return;
        }
}

void distro_detect(const char *root, struct distro *out)
{
    static const char *const paths[] = { "/etc/os-release", "/usr/lib/os-release" };
    for (int i = 0; i < 2; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s%s", root ? root : "", paths[i]);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        char text[4096];
        size_t n = fread(text, 1, sizeof text - 1, f);
        fclose(f);
        text[n] = '\0';
        distro_parse(text, out);
        return;
    }
    distro_parse("", out);
}

const char *distro_package(enum distro_family f, const char *prog)
{
    if (!strcmp(prog, "rfkill"))
        return f == DISTRO_ARCH || f == DISTRO_FEDORA || f == DISTRO_SUSE ? "util-linux"
                                                                          : "rfkill";
    if (!strcmp(prog, "xrandr"))
        return f == DISTRO_ARCH ? "xorg-xrandr" : f == DISTRO_DEBIAN ? "x11-xserver-utils"
                                                                     : "xrandr";
    return prog; /* xsecurelock, brightnessctl, xterm: the same name everywhere */
}

void distro_install_command(enum distro_family f, const char *const *pkgs, size_t n,
                            char *out, size_t len)
{
    static const char *const cmd[] = {
        [DISTRO_UNKNOWN] = "install:", [DISTRO_ARCH] = "sudo pacman -S",
        [DISTRO_DEBIAN] = "sudo apt install", [DISTRO_FEDORA] = "sudo dnf install",
        [DISTRO_SUSE] = "sudo zypper install", [DISTRO_VOID] = "sudo xbps-install",
        [DISTRO_ALPINE] = "sudo apk add",
    };
    size_t used = (size_t)snprintf(out, len, "%s", cmd[f]);
    for (size_t i = 0; i < n && used < len; i++) {
        bool dup = false;
        for (size_t j = 0; j < i; j++)
            dup = dup || !strcmp(pkgs[i], pkgs[j]);
        if (!dup)
            used += (size_t)snprintf(out + used, len - used, " %s", pkgs[i]);
    }
}
