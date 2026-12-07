#include "buf.h"
#include "config.h"
#include "profile.h"
#include "test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool line(struct profile *p, const char *s, char *err)
{
    return profile_parse_line(p, s, err, 256);
}

TEST(apps)
{
    struct profile p;
    profile_init(&p);
    char err[256];
    CHECK(line(&p, "app web class firefox exec firefox --new-window", err));
    CHECK(line(&p, "app term exec kitty -e sh -c 'echo [x]'", err));
    CHECK_EQ_INT(p.napps, 2);
    CHECK_EQ_STR(p.apps[0].class, "firefox");
    CHECK_EQ_STR(p.apps[0].exec, "firefox --new-window");
    CHECK(p.apps[1].class == NULL);
    CHECK_EQ_STR(p.apps[1].exec, "kitty -e sh -c 'echo [x]'");
    CHECK(!line(&p, "app web exec other", err));
    CHECK(strstr(err, "twice") != NULL);
    CHECK(!line(&p, "app 42 exec x", err));
    CHECK(!line(&p, "app x class y", err));
    CHECK(strstr(err, "exec") != NULL);
    profile_free(&p);
}

TEST(layouts)
{
    struct profile p;
    profile_init(&p);
    char err[256];
    CHECK(line(&p, "app web class firefox exec firefox", err));
    CHECK(line(&p, "app term class kitty exec kitty", err));
    CHECK(line(&p, "node 2,1 name \"the comms\" h[ web 65% v[term term] ]", err));
    CHECK_EQ_INT(p.nnodes, 1);
    const struct profile_node *n = &p.nodes[0];
    CHECK_EQ_INT(n->gx, 1);
    CHECK_EQ_INT(n->gy, 0);
    CHECK_EQ_STR(n->name, "the comms");
    CHECK(n->tree && n->tree->kind == PL_SPLIT && n->tree->layout == LAYOUT_SPLITH);
    CHECK_EQ_INT(n->tree->nkids, 2);
    CHECK_EQ_INT(n->tree->kids[0].kind, PL_APP);
    CHECK_EQ_INT(n->tree->kids[0].app, 0);
    CHECK(fabs(n->tree->kids[0].percent - 0.65) < 1e-9);
    CHECK_EQ_INT(n->tree->kids[1].layout, LAYOUT_SPLITV);
    CHECK_EQ_INT(n->tree->kids[1].nkids, 2);
    CHECK_EQ_INT(profile_slot_count(&p), 3);

    /* One app alone becomes the only window of an h[ ]. */
    CHECK(line(&p, "node 1,1 term", err));
    CHECK_EQ_INT(p.nodes[1].tree->nkids, 1);
    /* A node with only a name, and tabbed/stacked layouts. */
    CHECK(line(&p, "node 3,1 name notes", err));
    CHECK(p.nodes[2].tree == NULL);
    CHECK(line(&p, "node 4,1 t[ web s[ term term ] ]", err));
    CHECK_EQ_INT(p.nodes[3].tree->layout, LAYOUT_TABBED);
    CHECK_EQ_INT(p.nodes[3].tree->kids[1].layout, LAYOUT_STACKED);

    CHECK(!line(&p, "node 1,1 web", err));
    CHECK(strstr(err, "twice") != NULL);
    CHECK(!line(&p, "node 5,1 h[ mail ]", err));
    CHECK(strstr(err, "unknown app") != NULL);
    CHECK(!line(&p, "node 5,1 h[ web", err));
    CHECK(strstr(err, "missing ]") != NULL);
    CHECK(!line(&p, "node 5,1 h[ ]", err));
    CHECK(!line(&p, "node 5,1 x[ web ]", err));
    CHECK(!line(&p, "node 5,1 web term", err));
    CHECK(!line(&p, "node 5,1 h[ 50% web ]", err));
    CHECK(!line(&p, "node 5,1 h[ web 0% ]", err));
    CHECK(!line(&p, "node 0,1 web", err));
    CHECK_EQ_INT(p.nnodes, 4);
    profile_free(&p);
}

TEST(floats_focus_timeout)
{
    struct profile p;
    profile_init(&p);
    char err[256];
    CHECK(line(&p, "app term class kitty exec kitty", err));
    CHECK(line(&p, "float 2,1 term 1200,200 600x800", err));
    CHECK(line(&p, "scratch term -10,40 800x500", err));
    CHECK_EQ_INT(p.nfloats, 2);
    CHECK(!p.floats[0].scratch);
    CHECK_EQ_INT(p.floats[0].gx, 1);
    CHECK_EQ_INT(p.floats[0].r.x, 1200);
    CHECK_EQ_INT(p.floats[0].r.h, 800);
    CHECK(p.floats[1].scratch);
    CHECK_EQ_INT(p.floats[1].r.x, -10);
    CHECK(!line(&p, "float 2,1 term 1200,200", err));
    CHECK(!line(&p, "float 2,1 term 1,1 0x5", err));
    CHECK(!line(&p, "scratch nope 1,1 5x5", err));
    CHECK(line(&p, "focus 2,3", err));
    CHECK(p.has_focus && p.focus_x == 1 && p.focus_y == 2);
    CHECK_EQ_INT(p.timeout_s, PROFILE_TIMEOUT_DEFAULT);
    CHECK(line(&p, "profile timeout 90", err));
    CHECK_EQ_INT(p.timeout_s, 90);
    CHECK(!line(&p, "profile timeout 2", err));
    profile_free(&p);
}

TEST(shares)
{
    struct playout p = { .kind = PL_SPLIT };
    struct playout kids[3] = { { .percent = 0.5 }, { 0 }, { 0 } };
    p.kids = kids;
    p.nkids = 3;
    double s[3];
    playout_shares(&p, s);
    CHECK(fabs(s[0] - 0.5) < 1e-9 && fabs(s[1] - 0.25) < 1e-9 && fabs(s[2] - 0.25) < 1e-9);
    /* Given shares that leave nothing get squeezed. */
    kids[0].percent = 1.0;
    playout_shares(&p, s);
    CHECK(fabs(s[0] + s[1] + s[2] - 1.0) < 1e-9);
    CHECK(s[1] > 0.04 && s[2] > 0.04);
    /* All given but not summing to 1: scaled. */
    kids[0].percent = 0.2;
    kids[1].percent = 0.2;
    kids[2].percent = 0.4;
    playout_shares(&p, s);
    CHECK(fabs(s[2] - 0.5) < 1e-9);
}

TEST(roundtrip)
{
    struct profile p;
    profile_init(&p);
    char err[256];
    CHECK(line(&p, "app web class \"Navigator Thing\" exec firefox", err));
    CHECK(line(&p, "app term class kitty exec kitty", err));
    CHECK(line(&p, "node 2,1 name \"my node\" h[ web 65% v[ term term ] 35% ]", err));
    CHECK(line(&p, "node 1,1 t[ term web ]", err));
    CHECK(line(&p, "node 3,3 name notes", err));
    CHECK(line(&p, "float 2,1 term 1200,200 600x800", err));
    CHECK(line(&p, "scratch term 10,20 300x200", err));
    CHECK(line(&p, "focus 2,1", err));
    CHECK(line(&p, "profile timeout 45", err));
    struct buf b = BUF_INIT;
    profile_write(&p, &b);
    CHECK(strstr(b.data, "node 2,1 name \"my node\" h[ web 65% v[ term term ] 35% ]\n"));
    CHECK(strstr(b.data, "app web class \"Navigator Thing\" exec firefox\n"));

    /* Read it back and write it again: the same text. */
    struct profile q;
    profile_init(&q);
    char *text = strdup(b.data);
    for (char *s = strtok(text, "\n"); s; s = strtok(NULL, "\n"))
        CHECK(line(&q, s, err));
    struct buf c = BUF_INIT;
    profile_write(&q, &c);
    CHECK_EQ_STR(c.data, b.data);
    free(text);
    buf_free(&b);
    buf_free(&c);
    profile_free(&p);
    profile_free(&q);
}

TEST(in_config)
{
    /* Long layouts pass the word limit of other directives. */
    struct buf b = BUF_INIT;
    buf_puts(&b, "set $t kitty\napp term class kitty exec $t\nnode 1,1 h[");
    for (int i = 0; i < 40; i++)
        buf_puts(&b, " term 2%");
    buf_puts(&b, " ]\nboot no\nnode 9,9 h[ nope ]\n");
    struct config *c = config_load_string(b.data, "t");
    CHECK_EQ_INT(c->nerrors, 1);
    CHECK(c->nerrors && strstr(c->errors[0].msg, "unknown app"));
    CHECK_EQ_INT(c->errors[0].line, 5);
    CHECK_EQ_STR(c->profile.apps[0].exec, "kitty");
    CHECK_EQ_INT(c->profile.nodes[0].tree->nkids, 40);
    CHECK(!c->boot);
    config_free(c);
    buf_free(&b);
}

int main(void)
{
    RUN(apps);
    RUN(layouts);
    RUN(floats_focus_timeout);
    RUN(shares);
    RUN(roundtrip);
    RUN(in_config);
    return test_summary();
}
