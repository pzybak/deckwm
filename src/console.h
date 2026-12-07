/* The deck console's logic with no X calls: entries, matching and
 * ranking, the input line, pick history, and the drawing operations.
 * deck.c feeds it apps, windows and commands and handles the keyboard.
 */
#ifndef DECKWM_CONSOLE_H
#define DECKWM_CONSOLE_H

#include "deco.h"
#include "theme.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum citem_kind {
    CI_APP,     /* installed application */
    CI_WIN,     /* open window */
    CI_CMD,     /* `:` deckwm command or completion */
    CI_SHELL,   /* `!` program from history or $PATH */
    CI_LINE,    /* dmenu line */
};

struct citem {
    enum citem_kind kind;
    char *name;         /* shown and matched first */
    char *label;        /* dim text before the name (WIN: "5,3·01"), or NULL */
    char *right;        /* right column, or NULL */
    char *extra;        /* matched but not shown (keywords, class, binary) */
    char *key;          /* history key, or NULL */
    char *run;          /* CMD/SHELL: the text to run or complete to */
    bool complete;      /* CMD: runs as it is (else it's a usage hint) */
    int group;          /* order with an empty query: lower first */
    long order;         /* tie-break: lower first */
    int hits;           /* times picked (history) */
    uintptr_t ref;      /* caller's: app index, window id */
};

struct citem_list {
    struct citem *v;
    size_t n, cap;
};

/* Copies the strings (NULL allowed). Returns the new item or NULL. */
struct citem *citem_add(struct citem_list *l, enum citem_kind kind, const char *name,
                        const char *label, const char *right, const char *extra);
void citem_list_clear(struct citem_list *l);
void citem_list_free(struct citem_list *l);

/* How well an item matches: -1 no; otherwise 0 (name starts with the
 * first word), 1 (a word of the name does), 2 (the name contains it),
 * 3 (only the label or extra text do). Every space-separated word of
 * the query must appear somewhere, in any order, ignoring ASCII case. */
int console_match(const struct citem *it, const char *query);

/* Matching items, best first, as indices into l (idx needs l->n slots).
 * Empty query: by group, then hits, then order. Otherwise by match
 * tier, hits, order, then name. Returns the count. */
size_t console_filter(const struct citem_list *l, const char *query, size_t *idx);

/* The input line. Positions are byte offsets on UTF-8 boundaries. */
#define CLINE_MAX 1024
struct cline {
    char s[CLINE_MAX];
    size_t len, cur;
};
void cline_set(struct cline *c, const char *s);
void cline_insert(struct cline *c, const char *utf8);
void cline_backspace(struct cline *c);
void cline_delete(struct cline *c);
void cline_left(struct cline *c);
void cline_right(struct cline *c);
void cline_home(struct cline *c);
void cline_end(struct cline *c);
void cline_kill_word(struct cline *c);      /* Ctrl+w */
void cline_kill_start(struct cline *c);     /* Ctrl+u */

/* How often each entry was picked: lines of "COUNT<TAB>KEY". */
struct chist_entry {
    char *key;
    int count;
};
struct chist {
    struct chist_entry *v;
    size_t n;
};
void chist_parse(struct chist *h, const char *text);
/* At most `max` entries, most used first. malloc'd. */
char *chist_format(const struct chist *h, size_t max);
int chist_get(const struct chist *h, const char *key);
void chist_bump(struct chist *h, const char *key);
void chist_free(struct chist *h);

/* What to draw. */
struct console_view {
    const char *mode;           /* header text after the DECK block */
    const char *prompt;         /* drawn before the input ("> "), may be "" */
    const struct cline *line;
    const struct citem_list *items;
    const size_t *idx;          /* matching items in order */
    size_t nmatch, total;
    size_t sel, first;          /* selected and first shown, in idx */
    int rows;
    bool show_kind;             /* APP/WIN tags in front of names */
    const char *hint;           /* footer */
    const char *error;          /* replaces the footer, alert color */
};

struct console_metrics {
    int pad, ascent, line, border;
};

/* Height of the console with `rows` result rows; and the row under y
 * (0-based among the shown rows), or -1. */
int console_height(const struct console_metrics *m, int rows);
int console_row_at(const struct console_metrics *m, struct rect r, int rows, int y);

void console_build(struct deco *d, const struct theme *t, const struct console_metrics *m,
                   struct rect r, const struct console_view *v, deco_measure_fn measure,
                   void *mctx);

#endif
