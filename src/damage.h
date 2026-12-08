/* Damage: a short list of screen areas that changed. Separate changes
 * stay separate rectangles (the clock at the top and a cursor at the
 * bottom are two small areas, not one box over the whole screen).
 * Rectangles merge only when they overlap or touch, or when the list is
 * full; then the new one joins the rectangle it grows least. */
#ifndef DECKWM_DAMAGE_H
#define DECKWM_DAMAGE_H
#include "tree.h"
#include <stdbool.h>
#define DMG_MAX 8
struct dmg {
    int n;
    struct rect r[DMG_MAX];
};
static inline void dmg_clear(struct dmg *d) { d->n = 0; }
/* Add r (empty rectangles are ignored), keeping at most `max` rectangles
 * (1 to DMG_MAX). The list covers at least everything added. */
void dmg_add(struct dmg *d, struct rect r, int max);
/* Add every rectangle of s to d. */
void dmg_add_all(struct dmg *d, const struct dmg *s, int max);
/* Smallest rectangle around all of them (0x0 when empty). */
struct rect dmg_bounds(const struct dmg *d);
/* Does any rectangle overlap r? */
bool dmg_hits(const struct dmg *d, struct rect r);
/* Pixels covered, counting overlaps twice (for tests and :diag). */
long dmg_area(const struct dmg *d);
#endif
