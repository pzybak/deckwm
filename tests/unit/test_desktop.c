#include "desktop.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool parse(const char *text, struct app *a)
{
    return desktop_parse(text, "x.desktop", "de_DE.UTF-8", "deckwm:GNOME", a);
}

TEST(entry)
{
    struct app a;
    CHECK(parse("[Desktop Entry]\nType=Application\nName=Files\nName[de]=Dateien\n"
                "GenericName=File Manager\nKeywords=folder;explorer;\n"
                "Exec=nautilus --new-window %U\nTerminal=false\n"
                "[Desktop Action new]\nName=New Window\nExec=nautilus --other\n", &a));
    CHECK_EQ_STR(a.name, "Dateien");
    CHECK_EQ_STR(a.generic, "File Manager");
    CHECK_EQ_STR(a.keywords, "folder explorer ");
    CHECK_EQ_INT(a.argc, 2);
    CHECK_EQ_STR(a.argv[0], "nautilus");
    CHECK_EQ_STR(a.argv[1], "--new-window");
    CHECK(a.argv[2] == NULL);
    CHECK_EQ_STR(a.bin, "nautilus");
    CHECK(!a.terminal);
    app_free(&a);
    /* A more specific locale wins; another language is ignored. */
    CHECK(parse("[Desktop Entry]\nType=Application\nName=A\nName[fr]=F\nName[de_DE]=DD\n"
                "Name[de]=D\nExec=a\nTerminal=true\n", &a));
    CHECK_EQ_STR(a.name, "DD");
    CHECK(a.terminal);
    app_free(&a);
}

TEST(hidden)
{
    struct app a;
    CHECK(!parse("[Desktop Entry]\nType=Link\nName=L\nURL=x\n", &a));
    CHECK(!parse("[Desktop Entry]\nType=Application\nName=N\nExec=n\nNoDisplay=true\n", &a));
    CHECK(!parse("[Desktop Entry]\nType=Application\nName=H\nExec=h\nHidden=true\n", &a));
    CHECK(!parse("[Desktop Entry]\nType=Application\nName=K\nExec=k\nOnlyShowIn=KDE;\n", &a));
    CHECK(!parse("[Desktop Entry]\nType=Application\nName=G\nExec=g\nNotShowIn=gnome;\n", &a));
    CHECK(!parse("[Desktop Entry]\nType=Application\nName=E\n", &a));
    CHECK(parse("[Desktop Entry]\nType=Application\nName=O\nExec=o\nOnlyShowIn=XFCE;deckwm;\n",
                &a));
    app_free(&a);
}

TEST(exec_quoting)
{
    char **v;
    int n;
    CHECK(desktop_exec_argv("\"/opt/My App/run\" --title \"a \\\"b\\\"\" %f %%x -c%c", "Nm",
                            &v, &n));
    CHECK_EQ_INT(n, 5);
    CHECK_EQ_STR(v[0], "/opt/My App/run");
    CHECK_EQ_STR(v[1], "--title");
    CHECK_EQ_STR(v[2], "a \"b\"");
    CHECK_EQ_STR(v[3], "%x");
    CHECK_EQ_STR(v[4], "-cNm");
    for (int i = 0; i < n; i++)
        free(v[i]);
    free(v);
    CHECK(!desktop_exec_argv("\"unterminated", NULL, &v, &n));
    CHECK(!desktop_exec_argv("%U", NULL, &v, &n));
    /* The general \\ escape comes first: "\\\\" in the file is one \. */
    struct app a;
    CHECK(parse("[Desktop Entry]\nType=Application\nName=S\nExec=sh -c \"echo \\\\\\\\ok\"\n",
                &a));
    CHECK_EQ_INT(a.argc, 3);
    CHECK_EQ_STR(a.argv[2], "echo \\ok");
    app_free(&a);
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

TEST(scan)
{
    char root[] = "/tmp/deckwm-desktop-XXXXXX";
    CHECK(mkdtemp(root));
    char p[512], user[512], sys[512];
    snprintf(user, sizeof user, "%s/user", root);
    snprintf(sys, sizeof sys, "%s/sys", root);
    snprintf(p, sizeof p, "%s/applications", user); mkdir(user, 0700); mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/applications", sys); mkdir(sys, 0700); mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/applications/kde", sys); mkdir(p, 0700);
    const char *app = "[Desktop Entry]\nType=Application\nName=%s\nExec=%s\n%s";
    char text[512];
    /* The user's copy hides the system one with the same ID. */
    snprintf(text, sizeof text, app, "Mine", "true", "");
    snprintf(p, sizeof p, "%s/applications/a.desktop", user); put(p, text);
    snprintf(text, sizeof text, app, "System A", "true", "");
    snprintf(p, sizeof p, "%s/applications/a.desktop", sys); put(p, text);
    snprintf(text, sizeof text, app, "Gone", "true", "");
    snprintf(p, sizeof p, "%s/applications/b.desktop", sys); put(p, text);
    snprintf(p, sizeof p, "%s/applications/b.desktop", user);
    put(p, "[Desktop Entry]\nType=Application\nName=Gone\nExec=true\nHidden=true\n");
    /* Subdirectories give IDs like kde-k.desktop. */
    snprintf(text, sizeof text, app, "Konsole", "true", "");
    snprintf(p, sizeof p, "%s/applications/kde/k.desktop", sys); put(p, text);
    /* TryExec for something not installed. */
    snprintf(text, sizeof text, app, "Missing", "true", "TryExec=no-such-program-xyz\n");
    snprintf(p, sizeof p, "%s/applications/m.desktop", sys); put(p, text);
    snprintf(p, sizeof p, "%s/applications/notes.txt", sys); put(p, "x");

    char dirs[1100];
    snprintf(dirs, sizeof dirs, "%s:%s", user, sys);
    struct app_list l;
    desktop_scan(dirs, NULL, NULL, &l);
    CHECK_EQ_INT(l.n, 2);
    if (l.n == 2) {
        CHECK_EQ_STR(l.v[0].name, "Konsole");
        CHECK_EQ_STR(l.v[0].id, "kde-k.desktop");
        CHECK_EQ_STR(l.v[1].name, "Mine");
    }
    app_list_free(&l);
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    CHECK(system(cmd) == 0);
    CHECK(desktop_in_path("sh"));
    CHECK(!desktop_in_path("no-such-program-xyz"));
}

int main(void)
{
    RUN(entry);
    RUN(hidden);
    RUN(exec_quoting);
    RUN(scan);
    return test_summary();
}
