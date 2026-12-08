#include "text.h"
#include "log.h"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb-ft.h>
#include <hb.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FACES 16

/* The glyph itself is allocated on its own so its address stays the same
 * when the table grows: shaped text (and the shape cache) point at it. */
struct cached {
    uint32_t key;               /* glyph index */
    struct glyph *g;
    bool used;
};

/* Shaped text, kept so the same strings (titles, bar fields, measured
 * while building decorations and then drawn) are shaped once instead of
 * twice a frame. A few hundred entries, 4-way set associative, least
 * recently used out first. */
#define SHAPE_WAYS 4
#define SHAPE_SETS 64
struct shape_entry {
    uint64_t hash;
    char *text;                 /* NULL = free */
    size_t len;
    struct shaped s;
    uint64_t used;              /* tick of the last use */
    int nfaces;                 /* faces loaded when shaped */
};

struct face {
    FT_Face ft;
    hb_font_t *hb;
    char *path;
    struct cached *cache;       /* open addressing by glyph index */
    size_t cache_cap, cache_n;
};

struct font {
    char *name;
    double px;
    struct face faces[MAX_FACES]; /* [0] = main font, then fallbacks */
    int nfaces;
    FcCharSet **coverage;       /* per face */
    int ascent, descent;
    char family[64];
    /* Characters no installed font has: asking fontconfig again for each
     * redraw would sort every font on the system each time. */
    uint32_t *missing;
    size_t nmissing, capmissing;
    struct shape_entry *shapes; /* SHAPE_SETS * SHAPE_WAYS, made on first use */
    uint64_t shape_tick;
};

static FT_Library ft;
static int ft_refs;
static void (*glyph_free_hook)(struct glyph *g);

void text_set_glyph_free_hook(void (*hook)(struct glyph *g))
{
    glyph_free_hook = hook;
}

static bool load_face(struct face *fc, const char *path, int index, double px)
{
    if (FT_New_Face(ft, path, index, &fc->ft))
        return false;
    if (FT_IS_SCALABLE(fc->ft)) {
        FT_Set_Pixel_Sizes(fc->ft, 0, (FT_UInt)lround(px));
    } else if (fc->ft->num_fixed_sizes > 0) {
        /* Bitmap-only font (color emoji): pick the nearest strike and scale
         * when drawing would be needed; we use it as is. */
        int best = 0;
        for (int i = 1; i < fc->ft->num_fixed_sizes; i++)
            if (fabs(fc->ft->available_sizes[i].y_ppem / 64.0 - px) <
                fabs(fc->ft->available_sizes[best].y_ppem / 64.0 - px))
                best = i;
        FT_Select_Size(fc->ft, best);
    }
    fc->hb = hb_ft_font_create_referenced(fc->ft);
    /* The hb font now holds its own reference; drop ours so destroying it
     * frees the face (and unmaps the font file). */
    FT_Done_Face(fc->ft);
    hb_ft_font_set_load_flags(fc->hb, FT_LOAD_DEFAULT | FT_LOAD_TARGET_LIGHT);
    fc->path = strdup(path);
    return true;
}

static void free_face(struct face *fc)
{
    for (size_t i = 0; i < fc->cache_cap; i++) {
        struct glyph *g = fc->cache[i].g;
        if (!fc->cache[i].used || !g)
            continue;
        if (glyph_free_hook)
            glyph_free_hook(g);
        free(g->pixels);
        free(g);
    }
    free(fc->cache);
    if (fc->hb)
        hb_font_destroy(fc->hb); /* also releases the FT_Face reference */
    else if (fc->ft)
        FT_Done_Face(fc->ft);
    free(fc->path);
    memset(fc, 0, sizeof *fc);
}

static bool is_path(const char *s)
{
    size_t n = strlen(s);
    return strchr(s, '/') && n > 4 &&
           (!strcasecmp(s + n - 4, ".ttf") || !strcasecmp(s + n - 4, ".otf") ||
            !strcasecmp(s + n - 4, ".ttc"));
}

/* Once: after that, FcInit re-checks every font directory for changes
 * and may rebuild caches. */
static void fc_init_once(void)
{
    static bool done;
    if (!done)
        done = FcInit();
}

struct font *font_open(const char *name, double px)
{
    if (!ft_refs++ && FT_Init_FreeType(&ft)) {
        ft_refs = 0;
        return NULL;
    }
    fc_init_once();
    struct font *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    f->name = strdup(name);
    f->px = px;
    f->coverage = calloc(MAX_FACES, sizeof *f->coverage);

    char *path = NULL;
    int index = 0;
    if (is_path(name)) {
        path = strdup(name);
    } else {
        FcPattern *pat = FcNameParse((const FcChar8 *)name);
        FcPatternAddDouble(pat, FC_PIXEL_SIZE, px);
        FcConfigSubstitute(NULL, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult res;
        FcPattern *m = FcFontMatch(NULL, pat, &res);
        FcChar8 *file;
        if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) {
            path = strdup((const char *)file);
            FcPatternGetInteger(m, FC_INDEX, 0, &index);
        }
        if (m)
            FcPatternDestroy(m);
        FcPatternDestroy(pat);
    }
    if (!path || !load_face(&f->faces[0], path, index, px)) {
        log_warn("font: cannot load \"%s\"", name);
        free(path);
        font_close(f);
        return NULL;
    }
    free(path);
    f->nfaces = 1;
    FT_Face fc = f->faces[0].ft;
    if (FT_IS_SCALABLE(fc)) {
        f->ascent = (int)ceil(fc->size->metrics.ascender / 64.0);
        f->descent = (int)ceil(-fc->size->metrics.descender / 64.0);
    } else {
        f->ascent = (int)ceil(fc->size->metrics.ascender / 64.0);
        f->descent = (int)ceil(-fc->size->metrics.descender / 64.0);
    }
    snprintf(f->family, sizeof f->family, "%s", fc->family_name ? fc->family_name : "?");
    return f;
}

void font_close(struct font *f)
{
    if (!f)
        return;
    for (int i = 0; i < f->nfaces; i++) {
        free_face(&f->faces[i]);
        if (f->coverage[i])
            FcCharSetDestroy(f->coverage[i]);
    }
    free(f->coverage);
    free(f->missing);
    if (f->shapes) {
        for (int i = 0; i < SHAPE_SETS * SHAPE_WAYS; i++) {
            free(f->shapes[i].text);
            shaped_free(&f->shapes[i].s);
        }
        free(f->shapes);
    }
    free(f->name);
    free(f);
    if (ft_refs > 0 && !--ft_refs)
        FT_Done_FreeType(ft);
}

void text_add_font_dir(const char *dir)
{
    fc_init_once();
    if (!FcConfigAppFontAddDir(NULL, (const FcChar8 *)dir))
        log_debug("font: no fonts added from %s", dir);
}

int font_cap_height(struct font *f)
{
    FT_Face fc = f->faces[0].ft;
    FT_UInt gi = FT_Get_Char_Index(fc, 'H');
    if (!gi || FT_Load_Glyph(fc, gi, FT_LOAD_DEFAULT))
        return f->ascent * 7 / 10;
    return (int)lround(fc->glyph->metrics.height / 64.0);
}

struct font *font_open_visual(const char *name, double px)
{
    struct font *f = font_open(name, px);
    if (!f)
        return NULL;
    int cap = font_cap_height(f);
    double want = px * TEXT_CAP_RATIO;
    if (cap <= 0 || fabs(cap - want) < 0.75)
        return f;
    double scaled = px * want / cap;
    font_close(f);
    return font_open(name, scaled);
}

double text_pt_to_px(double pt, double dpi)
{
    return pt * (dpi > 0 ? dpi : 96.0) / 72.0;
}

int font_ascent(const struct font *f) { return f->ascent; }
int font_descent(const struct font *f) { return f->descent; }
int font_height(const struct font *f) { return f->ascent + f->descent; }
const char *font_family(const struct font *f) { return f->family; }

/* ---------- fallback ---------- */

static bool face_has(struct face *fc, uint32_t cp)
{
    return FT_Get_Char_Index(fc->ft, cp) != 0;
}

/* Find (or load) a face that has cp. Returns the face index, 0 if none. */
static int face_for(struct font *f, uint32_t cp)
{
    for (int i = 0; i < f->nfaces; i++)
        if (face_has(&f->faces[i], cp))
            return i;
    if (f->nfaces >= MAX_FACES)
        return 0;
    for (size_t i = 0; i < f->nmissing; i++)
        if (f->missing[i] == cp)
            return 0;
    /* Ask fontconfig for a font that covers this character. */
    FcPattern *pat = FcPatternCreate();
    FcCharSet *cs = FcCharSetCreate();
    FcCharSetAddChar(cs, cp);
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcPatternAddDouble(pat, FC_PIXEL_SIZE, f->px);
    /* Monospace first so columns stay aligned where possible. */
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)"monospace");
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcFontSet *set = FcFontSort(NULL, pat, FcTrue, NULL, &res);
    int found = 0;
    for (int i = 0; set && i < set->nfont && !found; i++) {
        FcCharSet *fcs;
        FcChar8 *file;
        int index = 0;
        if (FcPatternGetCharSet(set->fonts[i], FC_CHARSET, 0, &fcs) != FcResultMatch ||
            !FcCharSetHasChar(fcs, cp) ||
            FcPatternGetString(set->fonts[i], FC_FILE, 0, &file) != FcResultMatch)
            continue;
        FcPatternGetInteger(set->fonts[i], FC_INDEX, 0, &index);
        bool dup = false;
        for (int k = 0; k < f->nfaces; k++)
            if (!strcmp(f->faces[k].path, (const char *)file))
                dup = true;
        if (dup)
            continue;
        if (load_face(&f->faces[f->nfaces], (const char *)file, index, f->px) &&
            face_has(&f->faces[f->nfaces], cp))
            found = f->nfaces++;
        else
            free_face(&f->faces[f->nfaces]);
    }
    if (set)
        FcFontSetDestroy(set);
    FcCharSetDestroy(cs);
    FcPatternDestroy(pat);
    if (!found) {
        if (f->nmissing == f->capmissing) {
            size_t cap = f->capmissing ? f->capmissing * 2 : 16;
            uint32_t *m = realloc(f->missing, cap * sizeof *m);
            if (m) {
                f->missing = m;
                f->capmissing = cap;
            }
        }
        if (f->nmissing < f->capmissing)
            f->missing[f->nmissing++] = cp;
    }
    return found;
}

/* ---------- glyph cache ---------- */

static struct glyph *get_glyph(struct face *fc, uint32_t index)
{
    if (fc->cache_n * 2 >= fc->cache_cap) {
        size_t cap = fc->cache_cap ? fc->cache_cap * 2 : 256;
        struct cached *nc = calloc(cap, sizeof *nc);
        if (!nc)
            return NULL;
        for (size_t i = 0; i < fc->cache_cap; i++) {
            if (!fc->cache[i].used)
                continue;
            size_t h = fc->cache[i].key * 2654435761u % cap;
            while (nc[h].used)
                h = (h + 1) % cap;
            nc[h] = fc->cache[i];
        }
        free(fc->cache);
        fc->cache = nc;
        fc->cache_cap = cap;
    }
    size_t h = index * 2654435761u % fc->cache_cap;
    while (fc->cache[h].used) {
        if (fc->cache[h].key == index)
            return fc->cache[h].g;
        h = (h + 1) % fc->cache_cap;
    }
    struct glyph *g = calloc(1, sizeof *g);
    if (!g)
        return NULL;
    struct cached *e = &fc->cache[h];
    e->used = true;
    e->key = index;
    e->g = g;
    fc->cache_n++;
    FT_Int32 flags = FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT;
    if (FT_HAS_COLOR(fc->ft))
        flags |= FT_LOAD_COLOR;
    if (FT_Load_Glyph(fc->ft, index, flags))
        return g; /* empty glyph */
    FT_GlyphSlot s = fc->ft->glyph;
    FT_Bitmap *b = &s->bitmap;
    g->w = (int)b->width;
    g->h = (int)b->rows;
    g->left = s->bitmap_left;
    g->top = s->bitmap_top;
    if (!g->w || !g->h)
        return g;
    if (b->pixel_mode == FT_PIXEL_MODE_BGRA) {
        g->color = true;
        g->pixels = malloc((size_t)g->w * (size_t)g->h * 4);
        for (int y = 0; y < g->h && g->pixels; y++)
            memcpy(g->pixels + (size_t)y * (size_t)g->w * 4,
                   b->buffer + (ptrdiff_t)y * b->pitch, (size_t)g->w * 4);
    } else {
        g->pixels = malloc((size_t)g->w * (size_t)g->h);
        for (int y = 0; y < g->h && g->pixels; y++) {
            const uint8_t *row = b->buffer + (ptrdiff_t)y * b->pitch;
            uint8_t *out = g->pixels + (size_t)y * (size_t)g->w;
            if (b->pixel_mode == FT_PIXEL_MODE_MONO) {
                for (int x = 0; x < g->w; x++)
                    out[x] = (row[x >> 3] & (0x80 >> (x & 7))) ? 255 : 0;
            } else {
                memcpy(out, row, (size_t)g->w);
            }
        }
    }
    return g;
}

/* ---------- shaping ---------- */

static uint32_t utf8_next(const char **p, const char *end)
{
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t c = *s++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (c >= 0xF0) c &= 0x07;
    else if (c >= 0xE0) c &= 0x0F;
    else if (c >= 0xC0) c &= 0x1F;
    else if (c >= 0x80) c = 0xFFFD;
    while (extra-- > 0 && (const char *)s < end && (*s & 0xC0) == 0x80)
        c = (c << 6) | (*s++ & 0x3F);
    *p = (const char *)s;
    return c;
}

static void push(struct shaped *out, size_t *cap, struct shaped_glyph g)
{
    if (out->n == *cap) {
        size_t nc = *cap ? *cap * 2 : 64;
        struct shaped_glyph *a = realloc(out->glyphs, nc * sizeof *a);
        if (!a)
            return;
        out->glyphs = a;
        *cap = nc;
    }
    out->glyphs[out->n++] = g;
}

static struct shaped shape_now(struct font *f, const char *utf8, size_t len)
{
    struct shaped out = { 0 };
    size_t cap = 0;
    const char *p = utf8, *end = utf8 + len;
    int pen = 0;
    while (p < end) {
        /* A run of characters that come from the same face. */
        const char *run = p;
        const char *q = p;
        int face = face_for(f, utf8_next(&q, end));
        const char *run_end = q;
        while (run_end < end) {
            const char *r = run_end;
            uint32_t cp = utf8_next(&r, end);
            /* Combining marks and joiners stay with their base. */
            bool sticky = (cp >= 0x300 && cp < 0x370) || cp == 0x200D || cp == 0xFE0F;
            if (!sticky && face_for(f, cp) != face)
                break;
            run_end = r;
        }
        struct face *fc = &f->faces[face];
        hb_buffer_t *buf = hb_buffer_create();
        hb_buffer_add_utf8(buf, run, (int)(run_end - run), 0, (int)(run_end - run));
        hb_buffer_guess_segment_properties(buf);
        hb_shape(fc->hb, buf, NULL, 0);
        unsigned int n;
        hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
        hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &n);
        /* Fallback faces may be taller; keep them on the main baseline. */
        for (unsigned int i = 0; i < n; i++) {
            struct glyph *g = get_glyph(fc, info[i].codepoint);
            push(&out, &cap, (struct shaped_glyph){
                .g = g,
                .x = pen + (int)lround(pos[i].x_offset / 64.0),
                .y = -(int)lround(pos[i].y_offset / 64.0),
                .cluster = (uint32_t)(run - utf8) + info[i].cluster,
            });
            pen += (int)lround(pos[i].x_advance / 64.0);
        }
        hb_buffer_destroy(buf);
        p = run_end;
    }
    out.width = pen;
    return out;
}

void shaped_free(struct shaped *s)
{
    free(s->glyphs);
    s->glyphs = NULL;
    s->n = 0;
}

static uint64_t hash_text(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037u; /* FNV-1a */
    for (size_t i = 0; i < len; i++)
        h = (h ^ (unsigned char)s[i]) * 1099511628211u;
    return h;
}

const struct shaped *text_shape_cached(struct font *f, const char *utf8, size_t len)
{
    static const struct shaped none = { 0 };
    if (!f->shapes) {
        f->shapes = calloc(SHAPE_SETS * SHAPE_WAYS, sizeof *f->shapes);
        if (!f->shapes)
            return &none;
    }
    uint64_t h = hash_text(utf8, len);
    struct shape_entry *set = &f->shapes[(h % SHAPE_SETS) * SHAPE_WAYS];
    f->shape_tick++;
    struct shape_entry *slot = &set[0];
    for (int i = 0; i < SHAPE_WAYS; i++) {
        struct shape_entry *e = &set[i];
        /* Text shaped before a fallback face was loaded may now pick
         * other faces: shape it again. */
        if (e->text && e->hash == h && e->len == len && e->nfaces == f->nfaces &&
            !memcmp(e->text, utf8, len)) {
            e->used = f->shape_tick;
            return &e->s;
        }
        /* A free way if there is one, else the least recently used. */
        if (!e->text) {
            if (slot->text)
                slot = e;
        } else if (slot->text && e->used < slot->used) {
            slot = e;
        }
    }
    char *copy = malloc(len + 1);
    if (!copy)
        return &none;
    memcpy(copy, utf8, len);
    copy[len] = 0;
    /* Shaping may load a fallback face; the entry records the count after. */
    struct shaped s = shape_now(f, utf8, len);
    free(slot->text);
    shaped_free(&slot->s);
    *slot = (struct shape_entry){ .hash = h, .text = copy, .len = len, .s = s,
                                  .used = f->shape_tick, .nfaces = f->nfaces };
    return &slot->s;
}

struct shaped text_shape(struct font *f, const char *utf8, size_t len)
{
    const struct shaped *c = text_shape_cached(f, utf8, len);
    struct shaped out = { .width = c->width };
    if (c->n) {
        out.glyphs = malloc(c->n * sizeof *out.glyphs);
        if (out.glyphs) {
            memcpy(out.glyphs, c->glyphs, c->n * sizeof *out.glyphs);
            out.n = c->n;
        }
    }
    return out;
}

int text_width(struct font *f, const char *utf8)
{
    return text_shape_cached(f, utf8, strlen(utf8))->width;
}

size_t text_fit(struct font *f, const char *utf8, int max_px)
{
    size_t len = strlen(utf8);
    const struct shaped *s = text_shape_cached(f, utf8, len);
    size_t fit = len;
    if (s->width > max_px) {
        fit = 0;
        for (size_t i = 0; i < s->n; i++) {
            int right = (i + 1 < s->n) ? s->glyphs[i + 1].x : s->width;
            if (right > max_px)
                break;
            fit = i + 1 < s->n ? s->glyphs[i + 1].cluster : len;
        }
    }
    return fit;
}

size_t text_fallback_count(struct font *f, const char *utf8)
{
    size_t n = 0;
    const char *p = utf8, *end = utf8 + strlen(utf8);
    while (p < end) {
        uint32_t cp = utf8_next(&p, end);
        if (cp > ' ' && !face_has(&f->faces[0], cp))
            n++;
    }
    return n;
}

/* ---------- CPU drawing ---------- */

int text_draw_rgba(uint8_t *buf, int stride, int bw, int bh, struct font *f,
                   const char *utf8, int x, int baseline, uint32_t rgb)
{
    const struct shaped *s = text_shape_cached(f, utf8, strlen(utf8));
    uint8_t cr = (uint8_t)(rgb >> 16), cg = (uint8_t)(rgb >> 8), cb = (uint8_t)rgb;
    for (size_t i = 0; i < s->n; i++) {
        struct glyph *g = s->glyphs[i].g;
        if (!g || !g->pixels)
            continue;
        int gx = x + s->glyphs[i].x + g->left, gy = baseline + s->glyphs[i].y - g->top;
        for (int yy = 0; yy < g->h; yy++) {
            int py = gy + yy;
            if (py < 0 || py >= bh)
                continue;
            for (int xx = 0; xx < g->w; xx++) {
                int px = gx + xx;
                if (px < 0 || px >= bw)
                    continue;
                uint8_t *d = buf + (size_t)py * (size_t)stride + (size_t)px * 4;
                if (g->color) {
                    const uint8_t *sp = g->pixels + ((size_t)yy * (size_t)g->w + (size_t)xx) * 4;
                    unsigned a = sp[3];
                    d[0] = (uint8_t)(sp[2] + d[0] * (255 - a) / 255);
                    d[1] = (uint8_t)(sp[1] + d[1] * (255 - a) / 255);
                    d[2] = (uint8_t)(sp[0] + d[2] * (255 - a) / 255);
                } else {
                    unsigned a = g->pixels[(size_t)yy * (size_t)g->w + (size_t)xx];
                    d[0] = (uint8_t)((cr * a + d[0] * (255 - a)) / 255);
                    d[1] = (uint8_t)((cg * a + d[1] * (255 - a)) / 255);
                    d[2] = (uint8_t)((cb * a + d[2] * (255 - a)) / 255);
                }
                d[3] = 255;
            }
        }
    }
    return x + s->width;
}
