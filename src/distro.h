/* Which Linux distribution this is (from os-release) and how to install a
 * missing program there. For deckwm-setup's checks. No X here.
 */
#ifndef DECKWM_DISTRO_H
#define DECKWM_DISTRO_H

#include <stddef.h>

enum distro_family {
    DISTRO_UNKNOWN, DISTRO_ARCH, DISTRO_DEBIAN, DISTRO_FEDORA, DISTRO_SUSE,
    DISTRO_VOID, DISTRO_ALPINE,
};

struct distro {
    enum distro_family family;
    char name[64];          /* PRETTY_NAME or ID, for display */
};

/* Parse os-release text (ID, ID_LIKE, PRETTY_NAME). */
void distro_parse(const char *os_release, struct distro *out);
/* Read /etc/os-release (then /usr/lib/os-release) under root ("" = /). */
void distro_detect(const char *root, struct distro *out);

/* The package that provides a program deckwm uses (xsecurelock,
 * brightnessctl, rfkill, xrandr, xterm) on this family. */
const char *distro_package(enum distro_family f, const char *program);
/* "sudo pacman -S a b" for these packages (duplicates dropped), or a
 * plain "install: a b" when the family is unknown. */
void distro_install_command(enum distro_family f, const char *const *packages, size_t n,
                            char *out, size_t len);

#endif
