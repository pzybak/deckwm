#include "cfgedit.h"
#include "config.h"
#include "distro.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>

static const char *cfg =
    "# my config\n"
    "# second comment\n"
    "\n"
    "set $mod Mod4\n"
    "set $term kitty\n"
    "theme phosphor-green\n"
    "  effects yes   \n"
    "effects_battery 15\n"
    "# theme sprawl-noir\n"
    "bindsym $mod+Return exec $term\n"
    "theme phosphor-amber\n";

TEST(set_replaces_last)
{
    char *t = cfgedit_set(cfg, "theme", "sprawl-noir");
    /* The second theme line counts; the first and the comment stay. */
    CHECK(strstr(t, "theme phosphor-green\n"));
    CHECK(strstr(t, "# theme sprawl-noir\n"));
    CHECK(strstr(t, "\ntheme sprawl-noir\n"));
    CHECK(!strstr(t, "phosphor-amber"));
    CHECK_EQ_INT(strlen(t), strlen(cfg) - strlen("phosphor-amber") + strlen("sprawl-noir"));
    free(t);
    /* Indentation kept; a longer key isn't confused with a shorter one. */
    t = cfgedit_set(cfg, "effects", "no");
    CHECK(strstr(t, "\n  effects no\n"));
    CHECK(strstr(t, "effects_battery 15\n"));
    free(t);
    t = cfgedit_set(cfg, "effects_battery", "30");
    CHECK(strstr(t, "effects_battery 30\n"));
    CHECK(strstr(t, "  effects yes   \n"));
    free(t);
}

TEST(set_adds)
{
    char *t = cfgedit_set(cfg, "lock idle", "15");
    CHECK(strstr(t, "theme phosphor-amber\n\n# Added by deckwm-setup\nlock idle 15\n"));
    char *u = cfgedit_set(t, "bar position", "left");
    CHECK(strstr(u, "# Added by deckwm-setup\nlock idle 15\nbar position left\n"));
    /* Only one marker comment. */
    CHECK(strstr(strstr(u, "# Added") + 1, "# Added") == NULL);
    free(t);
    free(u);
    /* A variable goes after the other set lines, before its first use. */
    t = cfgedit_set(cfg, "set $browser", "firefox");
    CHECK(strstr(t, "set $term kitty\nset $browser firefox\ntheme"));
    free(t);
    /* With no set lines, after the opening comments. */
    t = cfgedit_set("# hello\n# there\ntheme x\n", "set $mod", "Mod1");
    CHECK_EQ_STR(t, "# hello\n# there\nset $mod Mod1\ntheme x\n");
    free(t);
    t = cfgedit_set("", "set $mod", "Mod1");
    CHECK_EQ_STR(t, "set $mod Mod1\n");
    free(t);
    /* Text without a final newline. */
    t = cfgedit_set("theme a", "theme", "b");
    CHECK_EQ_STR(t, "theme b\n");
    free(t);
}

TEST(get)
{
    char *v = cfgedit_get(cfg, "theme");
    CHECK_EQ_STR(v, "phosphor-amber");
    free(v);
    v = cfgedit_get(cfg, "set $term");
    CHECK_EQ_STR(v, "kitty");
    free(v);
    v = cfgedit_get(cfg, "effects");
    CHECK_EQ_STR(v, "yes");
    free(v);
    CHECK(cfgedit_get(cfg, "lock idle") == NULL);
    CHECK(cfgedit_get(cfg, "set $mo") == NULL);
}

TEST(default_config_edits_parse)
{
    /* Every setting the wizard writes, applied to the shipped default,
     * still parses cleanly and takes effect. */
    const char *base = "set $mod Mod4\ntheme phosphor-green\nbindsym $mod+Return exec x\n";
    static const char *edits[][2] = {
        { "set $mod", "Mod1" }, { "set $term", "xterm" }, { "theme", "sprawl-noir" },
        { "font_size", "11" }, { "effects", "no" }, { "effects_battery", "30" },
        { "animation_ms", "0" }, { "bar position", "left" },
        { "bar fields", "grid clock tray" }, { "bar seconds", "yes" }, { "bar date", "no" },
        { "lock idle", "0" }, { "lock dpms", "120" }, { "osd position", "top" },
        { "notify position", "bottom-left" },
    };
    char *t = strdup(base);
    for (size_t i = 0; i < sizeof edits / sizeof *edits; i++) {
        char *n = cfgedit_set(t, edits[i][0], edits[i][1]);
        free(t);
        t = n;
    }
    struct config *c = config_load_string(t, "t");
    CHECK_EQ_INT(c->nerrors, 0);
    CHECK_EQ_STR(c->theme, "sprawl-noir");
    CHECK(c->font_size == 11);
    CHECK(!c->effects);
    CHECK_EQ_INT(c->bar.nfields, 3);
    CHECK(c->bar.seconds);
    CHECK_EQ_INT(c->lock_idle_min, 0);
    CHECK_EQ_INT(c->lock_dpms_s, 120);
    CHECK_EQ_INT(c->notify_corner, 3);
    CHECK_EQ_INT(c->bindings[0].mods, MOD_1);
    config_free(c);
    free(t);
}

TEST(distros)
{
    struct distro d;
    distro_parse("NAME=\"Arch Linux\"\nPRETTY_NAME=\"Arch Linux\"\nID=arch\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_ARCH);
    CHECK_EQ_STR(d.name, "Arch Linux");
    distro_parse("ID=ubuntu\nID_LIKE=debian\nPRETTY_NAME=\"Ubuntu 24.04 LTS\"\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_DEBIAN);
    distro_parse("ID=linuxmint\nID_LIKE=\"ubuntu debian\"\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_DEBIAN);
    distro_parse("ID=manjaro\nID_LIKE=arch\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_ARCH);
    distro_parse("ID=\"opensuse-tumbleweed\"\nID_LIKE=\"opensuse suse\"\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_SUSE);
    distro_parse("ID=rocky\nID_LIKE=\"rhel centos fedora\"\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_FEDORA);
    distro_parse("ID=nixos\n", &d);
    CHECK_EQ_INT(d.family, DISTRO_UNKNOWN);
    CHECK_EQ_STR(d.name, "nixos");

    CHECK_EQ_STR(distro_package(DISTRO_ARCH, "xrandr"), "xorg-xrandr");
    CHECK_EQ_STR(distro_package(DISTRO_DEBIAN, "xrandr"), "x11-xserver-utils");
    CHECK_EQ_STR(distro_package(DISTRO_ARCH, "rfkill"), "util-linux");
    CHECK_EQ_STR(distro_package(DISTRO_DEBIAN, "rfkill"), "rfkill");
    const char *pk[] = { "brightnessctl", "util-linux", "brightnessctl" };
    char cmd[128];
    distro_install_command(DISTRO_ARCH, pk, 3, cmd, sizeof cmd);
    CHECK_EQ_STR(cmd, "sudo pacman -S brightnessctl util-linux");
    distro_install_command(DISTRO_DEBIAN, pk, 1, cmd, sizeof cmd);
    CHECK_EQ_STR(cmd, "sudo apt install brightnessctl");
    distro_install_command(DISTRO_UNKNOWN, pk, 2, cmd, sizeof cmd);
    CHECK_EQ_STR(cmd, "install: brightnessctl util-linux");
}

int main(void)
{
    RUN(set_replaces_last);
    RUN(set_adds);
    RUN(get);
    RUN(default_config_edits_parse);
    RUN(distros);
    return test_summary();
}
