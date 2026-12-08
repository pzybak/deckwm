#include "damage.h"

static bool empty(struct rect r)
{
    return r.w <= 0 || r.h <= 0;
}

static struct rect unite(struct rect a, struct rect b)
{
    int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

/* Overlapping or sharing an edge: drawing them as one costs nothing. */
static bool joins(struct rect a, struct rect b)
{
    return a.x <= b.x + b.w && b.x <= a.x + a.w && a.y <= b.y + b.h && b.y <= a.y + a.h;
}

static long area(struct rect r)
{
    return (long)r.w * (long)r.h;
}

void dmg_add(struct dmg *d, struct rect r, int max)
{
    if (empty(r))
        return;
    if (max < 1)
        max = 1;
    if (max > DMG_MAX)
        max = DMG_MAX;
    /* Fold in every rectangle r touches; the union may then touch
     * others, so start over until nothing changes. */
    for (int i = 0; i < d->n;) {
        if (joins(d->r[i], r)) {
            r = unite(d->r[i], r);
            d->r[i] = d->r[--d->n];
            i = 0;
        } else {
            i++;
        }
    }
    if (d->n < max) {
        d->r[d->n++] = r;
        return;
    }
    /* Full: join the rectangle that grows least, which may now touch
     * others in turn. */
    int best = 0;
    long grow = 0;
    for (int i = 0; i < d->n; i++) {
        long g = area(unite(d->r[i], r)) - area(d->r[i]) - area(r);
        if (i == 0 || g < grow) {
            best = i;
            grow = g;
        }
    }
    r = unite(d->r[best], r);
    d->r[best] = d->r[--d->n];
    dmg_add(d, r, max);
}

void dmg_add_all(struct dmg *d, const struct dmg *s, int max)
{
    for (int i = 0; i < s->n; i++)
        dmg_add(d, s->r[i], max);
}

struct rect dmg_bounds(const struct dmg *d)
{
    struct rect b = { 0, 0, 0, 0 };
    for (int i = 0; i < d->n; i++)
        b = i ? unite(b, d->r[i]) : d->r[i];
    return b;
}

bool dmg_hits(const struct dmg *d, struct rect r)
{
    if (empty(r))
        return false;
    for (int i = 0; i < d->n; i++) {
        struct rect a = d->r[i];
        if (a.x < r.x + r.w && r.x < a.x + a.w && a.y < r.y + r.h && r.y < a.y + a.h)
            return true;
    }
    return false;
}

long dmg_area(const struct dmg *d)
{
    long n = 0;
    for (int i = 0; i < d->n; i++)
        n += area(d->r[i]);
    return n;
}
