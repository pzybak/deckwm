#include "config.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

static char tmpdir[] = "/tmp/deckwm-test-XXXXXX";

static void write_file(const char *name, const char *text)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s", tmpdir, name);
    FILE *f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}

static const struct binding *find_binding(const struct config *c, uint32_t sym, uint16_t mods)
{
    for (size_t i = 0; i < c->nbindings; i++)
        if (c->bindings[i].keysym == sym && c->bindings[i].mods == mods)
            return &c->bindings[i];
    return NULL;
}

TEST(defaults)
{
    struct config *c = config_load_string("", "t");
    CHECK_EQ_INT(c->grid_cols, 8);
    CHECK_EQ_INT(c->grid_rows, 6);
    CHECK_EQ_STR(c->theme, "phosphor-green");
    CHECK_EQ_INT(c->nerrors, 0);
    config_free(c);
}

TEST(variables_and_bindings)
{
    struct config *c = config_load_string(
        "set $mod Mod4\n"
        "set $modkey Mod1\n"
        "set $term kitty --single\n"
        "# comment\n"
        "   \n"
        "bindsym $mod+Return exec $term\n"
        "bindsym $modkey+Shift+q kill\n"
        "bindsym --release $mod+x exec $UNDEFINED_SHELL_VAR\n"
        "bindcode Control+24 nop\n",
        "t");
    CHECK_EQ_INT(c->nerrors, 0);
    CHECK_EQ_INT(c->nbindings, 4);
    const struct binding *b = find_binding(c, XKB_KEY_Return, MOD_4);
    CHECK(b != NULL);
    if (b) {
        CHECK_EQ_STR(b->command, "exec kitty --single");
        CHECK_EQ_INT(b->line, 6);
    }
    b = find_binding(c, XKB_KEY_q, MOD_1 | MOD_SHIFT);
    CHECK(b != NULL);
    b = find_binding(c, XKB_KEY_x, MOD_4);
    CHECK(b && b->release);
    if (b)
        CHECK_EQ_STR(b->command, "exec $UNDEFINED_SHELL_VAR");
    CHECK(c->bindings[3].by_code && c->bindings[3].keycode == 24 &&
          c->bindings[3].mods == MOD_CONTROL);
    config_free(c);
}

TEST(later_binding_replaces_earlier)
{
    struct config *c = config_load_string(
        "bindsym Mod4+a exec one\nbindsym Mod4+a exec two\n", "t");
    CHECK_EQ_INT(c->nbindings, 1);
    CHECK_EQ_STR(c->bindings[0].command, "exec two");
    config_free(c);
}

TEST(errors_have_line_numbers)
{
    struct config *c = config_load_string(
        "bindsym Mod4+Return exec x\n"
        "bindsym Hyper+a nop\n"
        "bindsym Mod4+NotAKey nop\n"
        "frobnicate\n"
        "grid.max 0x3\n"
        "bindsym Mod4+b\n"
        "exec\n",
        "cfg");
    CHECK_EQ_INT(c->nerrors, 6);
    CHECK_EQ_INT(c->errors[0].line, 2);
    CHECK(strstr(c->errors[0].msg, "Hyper") != NULL);
    CHECK_EQ_INT(c->errors[1].line, 3);
    CHECK(strstr(c->errors[1].msg, "NotAKey") != NULL);
    CHECK_EQ_INT(c->errors[2].line, 4);
    CHECK_EQ_INT(c->errors[3].line, 5);
    CHECK_EQ_STR(c->errors[3].file, "cfg");
    CHECK_EQ_INT(c->nbindings, 1);
    CHECK_EQ_INT(c->grid_cols, 8);
    config_free(c);
}

TEST(continuation_lines)
{
    struct config *c = config_load_string(
        "bindsym Mod4+a \\\n  exec one \\\n  two\nbindsym Mod4+b nop\n", "t");
    CHECK_EQ_INT(c->nerrors, 0);
    CHECK_EQ_INT(c->nbindings, 2);
    CHECK_EQ_STR(c->bindings[0].command, "exec one   two");
    CHECK_EQ_INT(c->bindings[0].line, 1);
    CHECK_EQ_INT(c->bindings[1].line, 4);
    config_free(c);
}

TEST(exec_lines_and_grid)
{
    struct config *c = config_load_string(
        "exec --no-startup-id nm-applet\nexec_always feh --bg x.png\ngrid.max 5x2\n"
        "theme sprawl-noir\n", "t");
    CHECK_EQ_INT(c->nerrors, 0);
    CHECK_EQ_INT(c->nexec, 1);
    CHECK_EQ_STR(c->exec[0], "nm-applet");
    CHECK_EQ_INT(c->nexec_always, 1);
    CHECK_EQ_STR(c->exec_always[0], "feh --bg x.png");
    CHECK_EQ_INT(c->grid_cols, 5);
    CHECK_EQ_INT(c->grid_rows, 2);
    CHECK_EQ_STR(c->theme, "sprawl-noir");
    config_free(c);
}

TEST(fonts)
{
    struct config *c = config_load_string("", "t");
    CHECK(c->font == NULL);
    CHECK(c->font_size == 9);
    config_free(c);
    c = config_load_string("font Share Tech Mono\nfont_size 10.5\nfont_size 99\n", "t");
    CHECK_EQ_STR(c->font, "Share Tech Mono");
    CHECK(c->font_size == 10.5);
    CHECK_EQ_INT(c->nerrors, 1);
    CHECK_EQ_INT(c->errors[0].line, 3);
    config_free(c);
}

TEST(includes)
{
    write_file("main", "set $mod Mod4\ninclude parts/*.conf\ninclude missing-file\n");
    char dir[256];
    snprintf(dir, sizeof dir, "%s/parts", tmpdir);
    mkdir(dir, 0700);
    write_file("parts/a.conf", "bindsym $mod+a nop\n");
    write_file("parts/b.conf", "bindsym $mod+b nop\nbogus\n");
    char path[256];
    snprintf(path, sizeof path, "%s/main", tmpdir);
    struct config *c = config_load_file(path);
    CHECK_EQ_INT(c->nbindings, 2);
    CHECK_EQ_INT(c->nerrors, 2);
    /* Error inside an included file names that file and its line. */
    CHECK(strstr(c->errors[0].file, "b.conf") != NULL);
    CHECK_EQ_INT(c->errors[0].line, 2);
    /* Missing non-glob include is reported against the including line. */
    CHECK(strstr(c->errors[1].msg, "missing-file") != NULL);
    CHECK_EQ_INT(c->errors[1].line, 3);
    config_free(c);
}

TEST(include_loop_is_stopped)
{
    write_file("loop1", "include loop2\nbindsym Mod4+l nop\n");
    write_file("loop2", "include loop1\n");
    char path[256];
    snprintf(path, sizeof path, "%s/loop1", tmpdir);
    struct config *c = config_load_file(path);
    CHECK_EQ_INT(c->nbindings, 1);
    CHECK_EQ_INT(c->nerrors, 1);
    CHECK(strstr(c->errors[0].msg, "loop") != NULL);
    config_free(c);
}

TEST(missing_file)
{
    struct config *c = config_load_file("/nonexistent/deckwm/config");
    CHECK_EQ_INT(c->nerrors, 1);
    CHECK_EQ_INT(c->nbindings, 0);
    config_free(c);
}

static bool reject_bad(const char *cmd, char **err)
{
    if (strstr(cmd, "bad")) {
        *err = strdup("bad command");
        return false;
    }
    return true;
}

TEST(command_check_hook)
{
    config_set_command_check(reject_bad);
    struct config *c = config_load_string("bindsym Mod4+a nop\nbindsym Mod4+b bad\n", "t");
    config_set_command_check(NULL);
    CHECK_EQ_INT(c->nbindings, 1);
    CHECK_EQ_INT(c->nerrors, 1);
    CHECK_EQ_INT(c->errors[0].line, 2);
    config_free(c);
}

TEST(keyspec)
{
    uint16_t mods;
    const char *key;
    size_t len;
    CHECK(config_parse_keyspec("Mod4+Shift+Return", &mods, &key, &len));
    CHECK_EQ_INT(mods, MOD_4 | MOD_SHIFT);
    CHECK(len == 6 && !strncmp(key, "Return", 6));
    CHECK(config_parse_keyspec("ctrl+alt+plus", &mods, &key, &len));
    CHECK_EQ_INT(mods, MOD_CONTROL | MOD_1);
    CHECK(config_parse_keyspec("Mod4++", &mods, &key, &len));
    CHECK(len == 1 && *key == '+');
    CHECK(!config_parse_keyspec("Meta+x", &mods, &key, &len));
}

/* Issue #14: a line whose variables expand to nothing has no words and
 * used to crash the parser. It is skipped like a blank line. */
TEST(line_expanding_to_nothing)
{
    struct config *c = config_load_string("set $d\n$d\n  $d $d  \nbindsym Mod4+a nop\n", "t");
    CHECK_EQ_INT(c->nerrors, 0);
    CHECK_EQ_INT(c->nbindings, 1);
    config_free(c);
}

int main(void)
{
    if (!mkdtemp(tmpdir))
        return 1;
    RUN(defaults);
    RUN(variables_and_bindings);
    RUN(later_binding_replaces_earlier);
    RUN(errors_have_line_numbers);
    RUN(continuation_lines);
    RUN(exec_lines_and_grid);
    RUN(fonts);
    RUN(includes);
    RUN(include_loop_is_stopped);
    RUN(missing_file);
    RUN(command_check_hook);
    RUN(keyspec);
    RUN(line_expanding_to_nothing);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmpdir);
    if (system(cmd) != 0)
        return 1;
    return test_summary();
}
