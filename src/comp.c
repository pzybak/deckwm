#include "comp.h"
#include "atoms.h"
#include "boot.h"
#include "config.h"
#include "damage.h"
#include "deck.h"
#include "deco.h"
#include "fx.h"
#include "gridmap.h"
#include "laptop.h"
#include "notifyd.h"
#include "json.h"
#include "startup.h"
#include "text.h"
#include "tray.h"
#include "log.h"
#include "loop.h"
#include "wm.h"
#include "xlibdpy.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/shape.h>
#include <xcb/shm.h>
#include <xcb/xfixes.h>

/* One top-level (root child) window. */
struct cwin {
    struct list link;           /* comp.stack, bottom to top */
    xcb_window_t id;
    int x, y, w, h, bw;
    uint8_t depth;
    bool mapped, input_only;
    xcb_damage_damage_t damage;
    xcb_pixmap_t pixmap;        /* pixmap path */
    EGLImageKHR image;
    GLuint tex;
    int tex_w, tex_h;           /* allocated texture size */
    bool full_dirty;            /* copy path: re-read everything */
    uint64_t damages;           /* damage reports, for :diag */
    struct dmg dirty;           /* copy path: damaged areas, window coords */
    /* Sliding in or out (ICE panels). The window is already at its final
     * place, or already unmapped; only the drawing moves. Sliding out
     * keeps the texture after the unmap until the slide ends. */
    struct {
        bool active, out, fade;
        int dx, dy;             /* offset when fully out */
        struct rect clip;       /* drawn only inside this */
        double start;
    } slide;
};

/* An offscreen render target. */
struct fbo {
    GLuint fb, tex;
    int w, h;
};

static struct {
    bool active;
    bool redirected;
    bool use_pixmap;
    xcb_window_t overlay;
    xcb_window_t cm_owner;
    uint8_t damage_event;
    bool have_shm;
    xcb_shm_seg_t shmseg;
    int shmid;
    uint8_t *shmaddr;
    size_t shmsize;
    EGLDisplay dpy;
    EGLContext ctx;
    EGLSurface surf;
    void *xdpy;                 /* Xlib Display: only on the Xlib platform */
    GLint max_tex;
    GLuint prog_tex, prog_solid;
    GLint u_tex_screen, u_tex_rect, u_tex_swizzle, u_tex_opaque, u_tex_alpha;
    GLint u_tex_recolor, u_tex_dark, u_tex_bright;
    GLint u_solid_screen, u_solid_rect, u_solid_color;
    struct list stack;
    bool need_render;
    int sw, sh;                 /* screen size */
    uint64_t frames;
    double last_ms, max_ms, total_ms;
    char renderer[128];
    char *pending_shot;
    xcb_window_t unredirected_for;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target;
    GLint u_tex_shift, u_solid_shift;

    /* Effects. */
    struct fx_policy policy;
    bool fx_drawn;              /* the last frame went through the post pass */
    bool fbo_failed;            /* screen too big for a texture: no effects */
    struct fbo scene, glow_a, glow_b, snap;
    /* Where windows show their own contents (white), drawn like the
     * scene, so effects leave those pixels alone (`effects_windows no`). */
    struct fbo mask, snap_mask;
    bool mask_mode;             /* drawing the mask instead of the scene */
    bool masked;                /* this frame uses the mask */
    GLuint prog_copy, prog_down, prog_blur, prog_final;
    GLint u_copy_dst, u_copy_src;
    GLint u_down_dst, u_down_src, u_down_texel, u_down_mask, u_down_use_mask;
    GLint u_blur_dst, u_blur_src, u_blur_dir;
    GLint u_fin_dst, u_fin_src, u_fin_scene, u_fin_glowtex, u_fin_glow, u_fin_scan_dark,
          u_fin_scan_period, u_fin_vignette, u_fin_area, u_fin_mask, u_fin_use_mask;
    /* Drawing state for slides: everything drawn is moved by shift and
     * faded by alpha. */
    float shift_x, shift_y, alpha;
    /* Node switch: the output's work area slides from the old node's
     * picture (snap) to the live new one. */
    struct {
        bool active;
        struct output *out;
        struct rect area;
        int dx, dy;
        double start;
        bool has_mask;          /* snap_mask holds the old picture's mask */
    } tr;
    struct loop_timer *anim_timer;
    double ov_start;            /* deck console slide-in start, 0 = none */
    double hold;                /* tests: freeze animations at this progress, <0 = off */
    bool sync_timing;           /* DECKWM_FRAME_TIMING: glFinish so times include the GPU */

    /* Partial redraws. A frame repaints only what changed when every
     * change since the last one has a known area. The offscreen buffers
     * (scene, glow, mask) keep their pictures between frames; the screen's
     * back buffer is EGL_EXT_buffer_age old, so it also gets the areas of
     * the frames in between. */
    bool frame_full;            /* something without an area changed */
    struct dmg frame_dmg;       /* this frame's changes, a few separate areas */
    bool clipping;              /* drawing is limited to `clip` */
    struct rect clip;           /* one of the frame's areas at a time */
#define DMG_HISTORY 4
    struct { bool full; struct dmg d; } hist[DMG_HISTORY]; /* [0] = last frame */
    bool buffer_age;
    PFNEGLSWAPBUFFERSWITHDAMAGEEXTPROC swap_damage;
    bool last_post, last_masked; /* how the previous frame was drawn */
    struct fbo glow_d;          /* the glow's quarter-size source, kept */
    uint64_t partial_frames;
    uint64_t multi_frames;      /* partial frames with more than one area */
} comp = { .alpha = 1.0f, .hold = -1 };

static void render(void);

bool comp_active(void)
{
    return comp.active;
}

bool comp_is_own_window(xcb_window_t win)
{
    return comp.active && win && (win == comp.overlay || win == comp.cm_owner);
}

/* Who asks for redraws, for :diag: source files of deckwm's own parts,
 * plus "damage" (windows changing) and "animation". */
#define MAX_ASKERS 32
static struct { const char *who; uint64_t n; } askers[MAX_ASKERS];

static void count_ask(const char *who)
{
    const char *slash = strrchr(who, '/');
    if (slash)
        who = slash + 1;
    for (int i = 0; i < MAX_ASKERS; i++) {
        if (!askers[i].who) {
            askers[i].who = who;
            askers[i].n = 1;
            return;
        }
        if (askers[i].who == who || !strcmp(askers[i].who, who)) {
            askers[i].n++;
            return;
        }
    }
}

/* Redraws come in two kinds: the whole screen (layout, focus, overlays,
 * animation; anything without a known area), or only damaged areas
 * (window contents, the bar's text). */
static void need_full(void)
{
    comp.need_render = true;
    comp.frame_full = true;
}

static void need_area(struct rect r)
{
    comp.need_render = true;
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > comp.sw) r.w = comp.sw - r.x;
    if (r.y + r.h > comp.sh) r.h = comp.sh - r.y;
    dmg_add(&comp.frame_dmg, r, DMG_MAX);
}

/* Could something drawn inside r (before the slide shift) show in the
 * area being drawn? Always during a whole frame. Drawing outside the
 * scissor changes nothing, so skipping it keeps the picture the same;
 * a pixel of slack covers a fractional shift. */
static bool shows_in_clip(struct rect r)
{
    if (!comp.clipping)
        return true;
    if (r.w <= 0 || r.h <= 0)
        return false;
    int x = r.x + (int)comp.shift_x - 1, y = r.y + (int)comp.shift_y - 1;
    struct rect c = comp.clip;
    return x < c.x + c.w && c.x < x + r.w + 2 && y < c.y + c.h && c.y < y + r.h + 2;
}

void comp_schedule_from(const char *who)
{
    count_ask(who);
    need_full();
}

void comp_damage_from(const char *who, int x, int y, int w, int h)
{
    count_ask(who);
    need_area((struct rect){ x, y, w, h });
}

/* ---------- GL ---------- */

/* `shift` moves everything drawn, for slides (node switches, ICE). */
static const char *vs_src =
    "attribute vec2 pos;\n"
    "uniform vec2 screen;\n"
    "uniform vec4 rect;\n"
    "uniform vec2 shift;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 p = rect.xy + pos * rect.zw + shift;\n"
    "  gl_Position = vec4(p.x / screen.x * 2.0 - 1.0, 1.0 - p.y / screen.y * 2.0, 0.0, 1.0);\n"
    "  v_uv = pos;\n"
    "}\n";

/* recolor: map the icon's brightness onto the theme, dark to bright, so
 * tray icons look like part of the deck. Colors are premultiplied. */
static const char *fs_tex_src =
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "uniform int swizzle;\n"
    "uniform int opaque;\n"
    "uniform float alpha;\n"
    "uniform int recolor;\n"
    "uniform vec3 dark;\n"
    "uniform vec3 bright;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec4 c = texture2D(tex, v_uv);\n"
    "  if (swizzle == 1) c = c.bgra;\n"
    "  if (opaque == 1) c.a = 1.0;\n"
    "  if (recolor == 1 && c.a > 0.0) {\n"
    "    float l = dot(c.rgb / c.a, vec3(0.299, 0.587, 0.114));\n"
    "    l = clamp(l * 1.25, 0.0, 1.0);\n"
    "    c = vec4(mix(dark, bright, l) * c.a, c.a);\n"
    "  }\n"
    "  gl_FragColor = c * alpha;\n"
    "}\n";

static const char *fs_solid_src =
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "void main() { gl_FragColor = color; }\n";

/* Text: positions in pixels, coverage from a luminance atlas. */
static const char *vs_text_src =
    "attribute vec2 pos;\n"
    "attribute vec2 uv;\n"
    "uniform vec2 screen;\n"
    "uniform vec2 shift;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 p = pos + shift;\n"
    "  gl_Position = vec4(p.x / screen.x * 2.0 - 1.0, 1.0 - p.y / screen.y * 2.0, 0.0, 1.0);\n"
    "  v_uv = uv;\n"
    "}\n";

/* ---------- post-processing ----------
 *
 * With effects on, the scene is drawn into a texture, then:
 *   glow      quarter-size copy, blurred both ways, added back (bloom)
 *   final     scene + glow, scanlines and vignette, one quad per output
 * Nothing moves or flickers, so an idle screen costs nothing.
 */
static const char *vs_post_src =
    "attribute vec2 pos;\n"
    "uniform vec4 dst;\n"   /* clip space: x0, y0, x1, y1 */
    "uniform vec4 src;\n"   /* texture: u0, v0, u1, v1 */
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  gl_Position = vec4(mix(dst.xy, dst.zw, pos), 0.0, 1.0);\n"
    "  v_uv = mix(src.xy, src.zw, pos);\n"
    "}\n";

static const char *fs_copy_src =
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = texture2D(tex, v_uv); }\n";

/* 4x4 box down to a quarter: four bilinear taps, each averaging 2x2.
 * With the mask, window contents don't glow; only deckwm's parts do, and
 * their glow still spills a little over window edges. */
static const char *fs_down_src =
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "uniform sampler2D mask;\n"
    "uniform float use_mask;\n"
    "uniform vec2 texel;\n"
    "varying vec2 v_uv;\n"
    /* A tap counts unless all four of its pixels are window contents, so
     * a thin border right next to a window keeps its light. */
    "vec4 tap(vec2 o) {\n"
    "  vec2 uv = v_uv + texel * o;\n"
    "  vec4 c = texture2D(tex, uv);\n"
    "  if (use_mask > 0.0 && texture2D(mask, uv).r > 0.99) c = vec4(0.0);\n"
    "  return c;\n"
    "}\n"
    "void main() {\n"
    "  vec4 c = tap(vec2(-1.0, -1.0)) + tap(vec2(1.0, -1.0));\n"
    "  c += tap(vec2(-1.0, 1.0)) + tap(vec2(1.0, 1.0));\n"
    "  gl_FragColor = c * 0.25;\n"
    "}\n";

/* 9-tap Gaussian in 5 bilinear taps along `dir` (one texel, one axis). */
static const char *fs_blur_src =
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "uniform vec2 dir;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec4 c = texture2D(tex, v_uv) * 0.2270270;\n"
    "  c += texture2D(tex, v_uv + dir * 1.3846154) * 0.3162162;\n"
    "  c += texture2D(tex, v_uv - dir * 1.3846154) * 0.3162162;\n"
    "  c += texture2D(tex, v_uv + dir * 3.2307692) * 0.0702703;\n"
    "  c += texture2D(tex, v_uv - dir * 3.2307692) * 0.0702703;\n"
    "  gl_FragColor = c;\n"
    "}\n";

/* Screen coordinates need more than mediump's 10 bits for the scanline
 * rows to stay exact at 1080 lines and up. */
static const char *fs_final_src =
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
    "precision highp float;\n"
    "#else\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D scene;\n"
    "uniform sampler2D glowtex;\n"
    "uniform float glow;\n"
    "uniform float scan_dark;\n"
    "uniform float scan_period;\n"
    "uniform float vignette;\n"
    "uniform vec4 area;\n"  /* output in window coordinates: x, y (bottom), w, h */
    "uniform sampler2D mask;\n"
    "uniform float use_mask;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec3 c = texture2D(scene, v_uv).rgb;\n"
    /* Light only spills where the surroundings are brighter than the
     * pixel: halos around text and borders, while flat areas (photos,
     * web pages) keep their contrast. */
    "  if (glow > 0.0) {\n"
    "    vec3 g = texture2D(glowtex, v_uv).rgb;\n"
    "    c = min(c + max(g - c, 0.0) * glow, 1.0);\n"
    "  }\n"
    /* Window contents keep their pixels (plus the glow's fringe). */
    "  vec3 inside = c;\n"
    "  if (scan_dark > 0.0) {\n"
    "    float row = area.y + area.w - gl_FragCoord.y;\n" /* px from the output's top */
    "    float d = 0.5 - 0.5 * cos(6.2831853 * fract(row / scan_period));\n"
    "    c *= 1.0 - scan_dark * d;\n"
    "  }\n"
    "  if (vignette > 0.0) {\n"
    "    vec2 p = (gl_FragCoord.xy - area.xy) / area.zw * 2.0 - 1.0;\n"
    "    float r = length(p) * 0.70710678;\n"
    "    c *= 1.0 - vignette * smoothstep(0.35, 1.0, r);\n"
    "  }\n"
    "  if (use_mask > 0.0)\n"
    "    c = mix(c, inside, texture2D(mask, v_uv).r);\n"
    "  gl_FragColor = vec4(c, 1.0);\n"
    "}\n";

static const char *fs_text_src =
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "uniform vec4 color;\n"
    "varying vec2 v_uv;\n"
    "void main() { gl_FragColor = color * texture2D(tex, v_uv).r; }\n";

#define ATLAS_SIZE 1024

static GLuint compile(GLenum type, const char *src);
static void draw_solid(struct rect r, float cr, float cg, float cb, float ca);

struct atlas_slot {
    uint32_t gen;
    int x, y;
};

static struct {
    GLuint tex, prog;
    GLint u_screen, u_color, u_shift;
    int shelf_x, shelf_y, shelf_h;
    uint32_t gen;
    GLfloat *verts;
    size_t nverts, capverts;
} atlas;

static void glyph_freed(struct glyph *g)
{
    free(g->user);
    g->user = NULL;
}

static bool atlas_init(void)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs_text_src), f = compile(GL_FRAGMENT_SHADER, fs_text_src);
    if (!v || !f)
        return false;
    atlas.prog = glCreateProgram();
    glAttachShader(atlas.prog, v);
    glAttachShader(atlas.prog, f);
    glBindAttribLocation(atlas.prog, 0, "pos");
    glBindAttribLocation(atlas.prog, 1, "uv");
    glLinkProgram(atlas.prog);
    glDeleteShader(v);
    glDeleteShader(f);
    atlas.u_screen = glGetUniformLocation(atlas.prog, "screen");
    atlas.u_color = glGetUniformLocation(atlas.prog, "color");
    atlas.u_shift = glGetUniformLocation(atlas.prog, "shift");
    glGenTextures(1, &atlas.tex);
    glBindTexture(GL_TEXTURE_2D, atlas.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, ATLAS_SIZE, ATLAS_SIZE, 0, GL_LUMINANCE,
                 GL_UNSIGNED_BYTE, NULL);
    atlas.gen = 1;
    text_set_glyph_free_hook(glyph_freed);
    return true;
}

/* Make sure g is in the atlas; returns its slot or NULL if it can't fit. */
static struct atlas_slot *atlas_place(struct glyph *g)
{
    struct atlas_slot *s = g->user;
    if (s && s->gen == atlas.gen)
        return s;
    if (g->w > ATLAS_SIZE / 4 || g->h > ATLAS_SIZE / 4)
        return NULL;
    if (atlas.shelf_x + g->w + 1 > ATLAS_SIZE) {
        atlas.shelf_x = 0;
        atlas.shelf_y += atlas.shelf_h + 1;
        atlas.shelf_h = 0;
    }
    if (atlas.shelf_y + g->h + 1 > ATLAS_SIZE) {
        /* Full: start over; glyphs re-upload as they are drawn. */
        atlas.gen++;
        atlas.shelf_x = atlas.shelf_y = atlas.shelf_h = 0;
    }
    if (!s) {
        s = calloc(1, sizeof *s);
        if (!s)
            return NULL;
        g->user = s;
    }
    s->gen = atlas.gen;
    s->x = atlas.shelf_x;
    s->y = atlas.shelf_y;
    atlas.shelf_x += g->w + 1;
    if (g->h > atlas.shelf_h)
        atlas.shelf_h = g->h;
    /* Color glyphs (emoji) become their alpha: on-theme silhouettes. */
    uint8_t *cov = g->pixels;
    uint8_t *tmp = NULL;
    if (g->color) {
        tmp = malloc((size_t)g->w * (size_t)g->h);
        if (!tmp)
            return NULL;
        for (int i = 0; i < g->w * g->h; i++)
            tmp[i] = g->pixels[i * 4 + 3];
        cov = tmp;
    }
    glBindTexture(GL_TEXTURE_2D, atlas.tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, s->x, s->y, g->w, g->h, GL_LUMINANCE,
                    GL_UNSIGNED_BYTE, cov);
    free(tmp);
    return s;
}

static void verts_push(GLfloat x, GLfloat y, GLfloat u, GLfloat v)
{
    if (atlas.nverts + 4 > atlas.capverts) {
        size_t cap = atlas.capverts ? atlas.capverts * 2 : 4096;
        GLfloat *a = realloc(atlas.verts, cap * sizeof *a);
        if (!a)
            return;
        atlas.verts = a;
        atlas.capverts = cap;
    }
    atlas.verts[atlas.nverts++] = x;
    atlas.verts[atlas.nverts++] = y;
    atlas.verts[atlas.nverts++] = u;
    atlas.verts[atlas.nverts++] = v;
}

static void set_color(GLint loc, uint32_t rgb, float a)
{
    a *= comp.alpha;
    glUniform4f(loc, (float)((rgb >> 16) & 0xff) / 255.0f * a,
                (float)((rgb >> 8) & 0xff) / 255.0f * a, (float)(rgb & 0xff) / 255.0f * a, a);
}

/* Draw text with its left at x; glyphs that would cross x + clip_w are
 * left out so text never spills into the next field. */
static void draw_text(struct font *f, const char *s, int x, int baseline, int clip_w,
                      uint32_t rgb)
{
    /* Text sits on deckwm's own panels; the mask is already dark there. */
    if (!f || !*s || comp.mask_mode)
        return;
    /* Shaped once, for measuring and drawing alike (the font's cache). */
    const struct shaped *shp = text_shape_cached(f, s, strlen(s));
    const struct shaped sh = *shp;
    /* During a partial frame, text wholly outside the frame's area would
     * draw nothing: skip it. (The same glyphs as drawn below.) */
    bool seen = !comp.clipping;
    for (size_t i = 0; i < sh.n && !seen; i++) {
        struct glyph *g = sh.glyphs[i].g;
        if (!g || !g->pixels)
            continue;
        int right = (i + 1 < sh.n ? sh.glyphs[i + 1].x : sh.width);
        if (right > clip_w)
            break;
        seen = shows_in_clip((struct rect){ x + sh.glyphs[i].x + g->left,
                                            baseline + sh.glyphs[i].y - g->top, g->w, g->h });
    }
    if (!seen)
        return;
    /* Placing glyphs may restart the atlas; place all first, then emit. */
    uint32_t gen = atlas.gen;
    for (size_t i = 0; i < sh.n; i++)
        if (sh.glyphs[i].g && sh.glyphs[i].g->pixels)
            atlas_place(sh.glyphs[i].g);
    if (gen != atlas.gen)
        for (size_t i = 0; i < sh.n; i++)
            if (sh.glyphs[i].g && sh.glyphs[i].g->pixels)
                atlas_place(sh.glyphs[i].g);
    atlas.nverts = 0;
    for (size_t i = 0; i < sh.n; i++) {
        struct glyph *g = sh.glyphs[i].g;
        if (!g || !g->pixels)
            continue;
        int right = (i + 1 < sh.n ? sh.glyphs[i + 1].x : sh.width);
        if (right > clip_w)
            break;
        struct atlas_slot *slot = g->user;
        if (!slot || slot->gen != atlas.gen)
            continue;
        GLfloat x0 = (GLfloat)(x + sh.glyphs[i].x + g->left);
        GLfloat y0 = (GLfloat)(baseline + sh.glyphs[i].y - g->top);
        GLfloat x1 = x0 + (GLfloat)g->w, y1 = y0 + (GLfloat)g->h;
        GLfloat u0 = (GLfloat)slot->x / ATLAS_SIZE, v0 = (GLfloat)slot->y / ATLAS_SIZE;
        GLfloat u1 = (GLfloat)(slot->x + g->w) / ATLAS_SIZE;
        GLfloat v1 = (GLfloat)(slot->y + g->h) / ATLAS_SIZE;
        verts_push(x0, y0, u0, v0); verts_push(x1, y0, u1, v0); verts_push(x1, y1, u1, v1);
        verts_push(x0, y0, u0, v0); verts_push(x1, y1, u1, v1); verts_push(x0, y1, u0, v1);
    }
    if (!atlas.nverts)
        return;
    glUseProgram(atlas.prog);
    glUniform2f(atlas.u_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
    glUniform2f(atlas.u_shift, comp.shift_x, comp.shift_y);
    set_color(atlas.u_color, rgb, 1.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, atlas.tex);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), atlas.verts);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), atlas.verts + 2);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(atlas.nverts / 4));
    glDisableVertexAttribArray(1);
}

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char msg[512];
        glGetShaderInfoLog(s, sizeof msg, NULL, msg);
        log_error("compositor: shader compile failed: %s", msg);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint link_with(const char *vs, const char *fs)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f)
        return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        log_error("compositor: shader link failed");
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static GLuint link_program(const char *fs)
{
    return link_with(vs_src, fs);
}

/* Effect shaders. Failing here only costs the effects. */
static bool post_setup(void)
{
    comp.prog_copy = link_with(vs_post_src, fs_copy_src);
    comp.prog_down = link_with(vs_post_src, fs_down_src);
    comp.prog_blur = link_with(vs_post_src, fs_blur_src);
    comp.prog_final = link_with(vs_post_src, fs_final_src);
    if (!comp.prog_copy || !comp.prog_down || !comp.prog_blur || !comp.prog_final)
        return false;
#define U(p, name) glGetUniformLocation(comp.p, name)
    comp.u_copy_dst = U(prog_copy, "dst");
    comp.u_copy_src = U(prog_copy, "src");
    comp.u_down_dst = U(prog_down, "dst");
    comp.u_down_src = U(prog_down, "src");
    comp.u_down_texel = U(prog_down, "texel");
    comp.u_blur_dst = U(prog_blur, "dst");
    comp.u_blur_src = U(prog_blur, "src");
    comp.u_blur_dir = U(prog_blur, "dir");
    comp.u_fin_dst = U(prog_final, "dst");
    comp.u_fin_src = U(prog_final, "src");
    comp.u_fin_scene = U(prog_final, "scene");
    comp.u_fin_glowtex = U(prog_final, "glowtex");
    comp.u_fin_glow = U(prog_final, "glow");
    comp.u_fin_scan_dark = U(prog_final, "scan_dark");
    comp.u_fin_scan_period = U(prog_final, "scan_period");
    comp.u_fin_vignette = U(prog_final, "vignette");
    comp.u_fin_area = U(prog_final, "area");
    comp.u_fin_mask = U(prog_final, "mask");
    comp.u_fin_use_mask = U(prog_final, "use_mask");
    comp.u_down_mask = U(prog_down, "mask");
    comp.u_down_use_mask = U(prog_down, "use_mask");
#undef U
    /* The mask is always on texture unit 2. */
    glUseProgram(comp.prog_down);
    glUniform1i(comp.u_down_mask, 2);
    glUseProgram(comp.prog_final);
    glUniform1i(comp.u_fin_mask, 2);
    return true;
}

static bool has_ext(const char *list, const char *ext)
{
    if (!list)
        return false;
    size_t n = strlen(ext);
    for (const char *p = list; (p = strstr(p, ext)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
            return true;
    return false;
}

/* GL_RENDERER of a CPU rasterizer: Mesa's llvmpipe, softpipe, swrast. */
static bool software_renderer(void)
{
    const char *r = (const char *)glGetString(GL_RENDERER);
    return !r || strstr(r, "llvmpipe") || strstr(r, "softpipe") || strstr(r, "swrast");
}

/* Undo egl_open(): no display, context or surface afterwards. */
static void egl_close(void)
{
    if (comp.dpy != EGL_NO_DISPLAY && comp.dpy) {
        eglMakeCurrent(comp.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (comp.surf)
            eglDestroySurface(comp.dpy, comp.surf);
        if (comp.ctx)
            eglDestroyContext(comp.dpy, comp.ctx);
        eglTerminate(comp.dpy);
    }
    comp.dpy = EGL_NO_DISPLAY;
    comp.ctx = EGL_NO_CONTEXT;
    comp.surf = EGL_NO_SURFACE;
    if (comp.xdpy) {
        xlibdpy_close(comp.xdpy);
        comp.xdpy = NULL;
    }
}

/* An EGL display on the overlay window with a current GLES 2 context,
 * through the XCB platform on deckwm's own connection, or (xlib) the X11
 * platform on a connection of its own. Call egl_close() if it fails. */
static bool egl_open(bool xlib)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC create_surface =
        (PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC)eglGetProcAddress(
            "eglCreatePlatformWindowSurfaceEXT");
    if (!get_display || !create_surface) {
        log_warn("compositor: EGL lacks the platform extensions");
        return false;
    }
    const char *name = xlib ? "Xlib" : "XCB";
    if (xlib) {
        comp.xdpy = xlibdpy_open(wm.display_name);
        if (!comp.xdpy) {
            log_warn("compositor: cannot open an Xlib connection");
            return false;
        }
        EGLint pattrs[] = { EGL_PLATFORM_X11_SCREEN_EXT, 0, EGL_NONE };
        comp.dpy = get_display(EGL_PLATFORM_X11_EXT, comp.xdpy, pattrs);
    } else {
        EGLint pattrs[] = { EGL_PLATFORM_XCB_SCREEN_EXT, 0, EGL_NONE };
        comp.dpy = get_display(EGL_PLATFORM_XCB_EXT, wm.conn, pattrs);
    }
    EGLint maj, min;
    if (comp.dpy == EGL_NO_DISPLAY || !eglInitialize(comp.dpy, &maj, &min)) {
        log_warn("compositor: cannot initialize EGL on this display (%s)", name);
        comp.dpy = EGL_NO_DISPLAY;
        return false;
    }
    const char *exts = eglQueryString(comp.dpy, EGL_EXTENSIONS);
    comp.create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    comp.destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    comp.image_target = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress(
        "glEGLImageTargetTexture2DOES");
    const char *want = wm.config ? wm.config->compositor_backend : "auto";
    comp.use_pixmap = strcmp(want, "copy") != 0 && has_ext(exts, "EGL_KHR_image_pixmap") &&
                      comp.create_image && comp.destroy_image && comp.image_target;
    if (!strcmp(want, "pixmap") && !comp.use_pixmap)
        log_warn("compositor: pixmap backend requested but EGL_KHR_image_pixmap is missing");

    if (!eglBindAPI(EGL_OPENGL_ES_API))
        return false;
    EGLint cattrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE,
    };
    EGLConfig cfg;
    EGLint n;
    if (!eglChooseConfig(comp.dpy, cattrs, &cfg, 1, &n) || n < 1) {
        log_warn("compositor: no suitable EGL config");
        return false;
    }
    EGLint ctxattrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    comp.ctx = eglCreateContext(comp.dpy, cfg, EGL_NO_CONTEXT, ctxattrs);
    if (comp.ctx == EGL_NO_CONTEXT) {
        log_warn("compositor: cannot create a GLES 2 context");
        return false;
    }
    /* The native window is an xcb_window_t on XCB, an Xlib Window
     * (unsigned long) on X11. */
    unsigned long xwin = comp.overlay;
    xcb_window_t cwin = comp.overlay;
    comp.surf = create_surface(comp.dpy, cfg, xlib ? (void *)&xwin : (void *)&cwin, NULL);
    if (comp.surf == EGL_NO_SURFACE ||
        !eglMakeCurrent(comp.dpy, comp.surf, comp.surf, comp.ctx)) {
        log_warn("compositor: cannot draw to the overlay window (0x%x)", eglGetError());
        return false;
    }
    /* Wait for vertical blank so the screen never tears. */
    eglSwapInterval(comp.dpy, 1);
    /* For partial redraws: how old the back buffer is, and telling the
     * server what changed. */
    comp.buffer_age = has_ext(exts, "EGL_EXT_buffer_age") && !getenv("DECKWM_NO_BUFFER_AGE");
    comp.swap_damage = NULL;
    if (has_ext(exts, "EGL_KHR_swap_buffers_with_damage"))
        comp.swap_damage = (PFNEGLSWAPBUFFERSWITHDAMAGEEXTPROC)eglGetProcAddress(
            "eglSwapBuffersWithDamageKHR");
    else if (has_ext(exts, "EGL_EXT_swap_buffers_with_damage"))
        comp.swap_damage = (PFNEGLSWAPBUFFERSWITHDAMAGEEXTPROC)eglGetProcAddress(
            "eglSwapBuffersWithDamageEXT");
    return true;
}

/* Open EGL on the GPU if there is one. XCB comes first: it shares
 * deckwm's connection and works with Mesa's drivers. But libglvnd gives
 * an XCB display to Mesa even when the GPU is NVIDIA's, and Mesa then
 * renders on the CPU with llvmpipe, which can take several cores. So a
 * software renderer on XCB is followed by a try on the Xlib platform,
 * which is kept only if it has the GPU. Without a GPU (Xvfb) XCB is
 * reopened. DECKWM_EGL_PLATFORM=xcb or xlib takes only that one. */
static bool egl_choose(void)
{
    const char *force = getenv("DECKWM_EGL_PLATFORM");
    if (force && !strcmp(force, "xcb"))
        return egl_open(false);
    if (force && !strcmp(force, "xlib"))
        return egl_open(true);
    bool xcb_ok = egl_open(false);
    if (xcb_ok && !software_renderer())
        return true;
    egl_close();
    bool xlib_ok = egl_open(true);
    if (xlib_ok && !software_renderer()) {
        log_info("compositor: XCB platform has no GPU; using Xlib");
        return true;
    }
    if (xlib_ok && !xcb_ok)
        return true;
    egl_close();
    return xcb_ok && egl_open(false);
}

static bool egl_setup(void)
{
    if (!egl_choose())
        return false;

    comp.prog_tex = link_program(fs_tex_src);
    comp.prog_solid = link_program(fs_solid_src);
    if (!comp.prog_tex || !comp.prog_solid)
        return false;
    comp.u_tex_screen = glGetUniformLocation(comp.prog_tex, "screen");
    comp.u_tex_rect = glGetUniformLocation(comp.prog_tex, "rect");
    comp.u_tex_swizzle = glGetUniformLocation(comp.prog_tex, "swizzle");
    comp.u_tex_opaque = glGetUniformLocation(comp.prog_tex, "opaque");
    comp.u_tex_alpha = glGetUniformLocation(comp.prog_tex, "alpha");
    comp.u_tex_recolor = glGetUniformLocation(comp.prog_tex, "recolor");
    comp.u_tex_dark = glGetUniformLocation(comp.prog_tex, "dark");
    comp.u_tex_bright = glGetUniformLocation(comp.prog_tex, "bright");
    comp.u_tex_shift = glGetUniformLocation(comp.prog_tex, "shift");
    comp.u_solid_shift = glGetUniformLocation(comp.prog_solid, "shift");
    comp.u_solid_screen = glGetUniformLocation(comp.prog_solid, "screen");
    comp.u_solid_rect = glGetUniformLocation(comp.prog_solid, "rect");
    comp.u_solid_color = glGetUniformLocation(comp.prog_solid, "color");
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &comp.max_tex);
    if (!atlas_init())
        return false;
    if (!post_setup()) {
        log_warn("compositor: effect shaders failed; running without effects");
        comp.fbo_failed = true;
    }
    snprintf(comp.renderer, sizeof comp.renderer, "%s", (const char *)glGetString(GL_RENDERER));
    return true;
}

/* ---------- MIT-SHM transfer buffer (copy path) ---------- */

static bool shm_ensure(size_t size)
{
    if (!comp.have_shm)
        return false;
    if (comp.shmsize >= size)
        return true;
    if (comp.shmaddr) {
        xcb_shm_detach(wm.conn, comp.shmseg);
        shmdt(comp.shmaddr);
        comp.shmaddr = NULL;
        comp.shmsize = 0;
    }
    int id = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
    if (id < 0)
        return false;
    void *addr = shmat(id, NULL, 0);
    /* Mark for removal now; it lives until both sides detach. */
    shmctl(id, IPC_RMID, NULL);
    if (addr == (void *)-1)
        return false;
    comp.shmid = id;
    comp.shmaddr = addr;
    comp.shmsize = size;
    comp.shmseg = xcb_generate_id(wm.conn);
    xcb_shm_attach(wm.conn, comp.shmseg, (uint32_t)id, 0);
    return true;
}

/* ---------- window tracking ---------- */

static struct cwin *find(xcb_window_t id)
{
    struct cwin *w;
    list_for_each(w, &comp.stack, link)
        if (w->id == id)
            return w;
    return NULL;
}

static void release_texture(struct cwin *w)
{
    if (w->image) {
        comp.destroy_image(comp.dpy, w->image);
        w->image = NULL;
        /* ...and be done with it before the pixmap goes. */
        if (comp.xdpy)
            xlibdpy_sync(comp.xdpy);
    }
    if (w->pixmap) {
        xcb_free_pixmap(wm.conn, w->pixmap);
        w->pixmap = 0;
    }
    if (w->tex) {
        glDeleteTextures(1, &w->tex);
        w->tex = 0;
    }
    w->tex_w = w->tex_h = 0;
    w->full_dirty = true;
}

static void add_win(xcb_window_t id, xcb_window_t above)
{
    if (find(id) || id == comp.overlay || id == comp.cm_owner)
        return;
    xcb_get_window_attributes_cookie_t ac = xcb_get_window_attributes(wm.conn, id);
    xcb_get_geometry_cookie_t gc = xcb_get_geometry(wm.conn, id);
    xcb_get_window_attributes_reply_t *a = xcb_get_window_attributes_reply(wm.conn, ac, NULL);
    xcb_get_geometry_reply_t *g = xcb_get_geometry_reply(wm.conn, gc, NULL);
    if (!a || !g) {
        free(a);
        free(g);
        return;
    }
    struct cwin *w = calloc(1, sizeof *w);
    if (!w) {
        free(a);
        free(g);
        return;
    }
    w->id = id;
    w->x = g->x;
    w->y = g->y;
    w->w = g->width;
    w->h = g->height;
    w->bw = g->border_width;
    w->depth = g->depth;
    w->input_only = a->_class == XCB_WINDOW_CLASS_INPUT_ONLY;
    w->mapped = a->map_state == XCB_MAP_STATE_VIEWABLE;
    w->full_dirty = true;
    free(a);
    free(g);
    if (!w->input_only) {
        w->damage = xcb_generate_id(wm.conn);
        xcb_damage_create(wm.conn, w->damage, id, XCB_DAMAGE_REPORT_LEVEL_BOUNDING_BOX);
    }
    /* New windows start on top; startup adds them bottom to top. */
    struct cwin *sib = above ? find(above) : NULL;
    if (sib)
        list_insert(&sib->link, &w->link);
    else
        list_append(&comp.stack, &w->link);
    need_full();
}

static void remove_win(struct cwin *w, bool destroyed)
{
    if (w->damage && !destroyed)
        xcb_damage_destroy(wm.conn, w->damage);
    release_texture(w);
    list_remove(&w->link);
    free(w);
    need_full();
}

static void restack(struct cwin *w, xcb_window_t above)
{
    list_remove(&w->link);
    struct cwin *sib = above ? find(above) : NULL;
    if (sib)
        list_insert(&sib->link, &w->link);
    else
        list_insert(&comp.stack, &w->link); /* no sibling: bottom */
    need_full();
}

/* ---------- fullscreen bypass ---------- */

/* The window to unredirect for, if the top-most visible window is a
 * fullscreen (or bypass-requesting) client covering the whole screen. */
static xcb_window_t bypass_candidate(void)
{
    struct cwin *w;
    /* The console is drawn by us, so it needs compositing even over
     * a fullscreen game or video. */
    if (deck_is_open() || gridmap_is_open() || laptop_osd_visible() ||
        notifyd_wants_compositing() || boot_visible())
        return XCB_NONE;
    list_for_each_reverse(w, &comp.stack, link) {
        if (!w->mapped || w->input_only)
            continue;
        if (w->x > 0 || w->y > 0 || w->x + w->w + 2 * w->bw < comp.sw ||
            w->y + w->h + 2 * w->bw < comp.sh)
            return XCB_NONE;
        struct client *c = client_find_frame(w->id);
        if (!c)
            c = client_find(w->id);
        if (!c || c->bypass == 2)
            return XCB_NONE;
        return (c->fullscreen || c->bypass == 1) ? w->id : XCB_NONE;
    }
    return XCB_NONE;
}

static void set_redirect(bool on)
{
    if (on == comp.redirected)
        return;
    struct cwin *w;
    list_for_each(w, &comp.stack, link)
        release_texture(w);
    if (on) {
        xcb_composite_redirect_subwindows(wm.conn, wm.root, XCB_COMPOSITE_REDIRECT_MANUAL);
        xcb_map_window(wm.conn, comp.overlay);
        log_debug("compositor: redirected");
    } else {
        xcb_composite_unredirect_subwindows(wm.conn, wm.root, XCB_COMPOSITE_REDIRECT_MANUAL);
        xcb_unmap_window(wm.conn, comp.overlay);
        log_debug("compositor: unredirected for a fullscreen window");
    }
    comp.redirected = on;
    need_full();
}

bool comp_fullscreen_bypassed(void)
{
    return comp.active && comp.unredirected_for != XCB_NONE;
}

static void check_bypass(void)
{
    xcb_window_t cand = bypass_candidate();
    if (cand != comp.unredirected_for) {
        comp.unredirected_for = cand;
        set_redirect(cand == XCB_NONE);
    }
}

/* ---------- textures ---------- */

static void bind_pixmap(struct cwin *w)
{
    w->pixmap = xcb_generate_id(wm.conn);
    xcb_composite_name_window_pixmap(wm.conn, w->id, w->pixmap);
    /* On the Xlib platform the driver asks about the pixmap on its own
     * connection: the server must have named it first. */
    if (comp.xdpy)
        free(xcb_get_input_focus_reply(wm.conn, xcb_get_input_focus(wm.conn), NULL));
    EGLint attrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    w->image = comp.create_image(comp.dpy, EGL_NO_CONTEXT, EGL_NATIVE_PIXMAP_KHR,
                                 (EGLClientBuffer)(uintptr_t)w->pixmap, attrs);
    if (!w->image) {
        log_debug("compositor: no EGLImage for 0x%08x", w->id);
        return;
    }
    glGenTextures(1, &w->tex);
    glBindTexture(GL_TEXTURE_2D, w->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    comp.image_target(GL_TEXTURE_2D, (GLeglImageOES)w->image);
    w->tex_w = w->w + 2 * w->bw;
    w->tex_h = w->h + 2 * w->bw;
}

static void copy_area(struct cwin *w, struct rect r, int tw, int th);

/* Copy path: read the damaged areas with (SHM) GetImage and upload them. */
static void copy_damage(struct cwin *w)
{
    int tw = w->w + 2 * w->bw, th = w->h + 2 * w->bw;
    if (tw <= 0 || th <= 0 || tw > comp.max_tex || th > comp.max_tex)
        return;
    if (!w->tex || w->tex_w != tw || w->tex_h != th) {
        if (!w->tex)
            glGenTextures(1, &w->tex);
        glBindTexture(GL_TEXTURE_2D, w->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        w->tex_w = tw;
        w->tex_h = th;
        w->full_dirty = true;
    }
    struct dmg areas = w->dirty;
    if (w->full_dirty) {
        dmg_clear(&areas);
        dmg_add(&areas, (struct rect){ 0, 0, tw, th }, 1);
    }
    w->full_dirty = false;
    dmg_clear(&w->dirty);
    for (int i = 0; i < areas.n; i++)
        copy_area(w, areas.r[i], tw, th);
}

/* Read one area (window coords, border included) into the texture. */
static void copy_area(struct cwin *w, struct rect r, int tw, int th)
{
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > tw) r.w = tw - r.x;
    if (r.y + r.h > th) r.h = th - r.y;
    if (r.w <= 0 || r.h <= 0)
        return;
    size_t size = (size_t)r.w * (size_t)r.h * 4;
    const uint8_t *data = NULL;
    xcb_get_image_reply_t *plain = NULL;
    xcb_shm_get_image_reply_t *sr = NULL;
    /* Coordinates for GetImage are relative to the inside of the border;
     * the texture covers the border too. */
    int16_t gx = (int16_t)(r.x - w->bw), gy = (int16_t)(r.y - w->bw);
    if (shm_ensure(size)) {
        sr = xcb_shm_get_image_reply(wm.conn,
            xcb_shm_get_image(wm.conn, w->id, gx, gy, (uint16_t)r.w, (uint16_t)r.h,
                              0xffffffff, XCB_IMAGE_FORMAT_Z_PIXMAP, comp.shmseg, 0), NULL);
        if (sr)
            data = comp.shmaddr;
    } else {
        plain = xcb_get_image_reply(wm.conn,
            xcb_get_image(wm.conn, XCB_IMAGE_FORMAT_Z_PIXMAP, w->id, gx, gy,
                          (uint16_t)r.w, (uint16_t)r.h, 0xffffffff), NULL);
        if (plain && (size_t)xcb_get_image_data_length(plain) >= size)
            data = xcb_get_image_data(plain);
    }
    if (data) {
        glBindTexture(GL_TEXTURE_2D, w->tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, r.x, r.y, r.w, r.h, GL_RGBA, GL_UNSIGNED_BYTE, data);
    }
    free(sr);
    free(plain);
}

static void update_texture(struct cwin *w)
{
    if (comp.use_pixmap) {
        if (!w->image)
            bind_pixmap(w);
    } else if (w->full_dirty || w->dirty.n) {
        copy_damage(w);
    }
}

/* ---------- drawing ---------- */

static const GLfloat unit_quad[] = { 0, 0, 1, 0, 0, 1, 1, 1 };

static void draw_solid(struct rect r, float cr, float cg, float cb, float ca)
{
    /* In the mask, everything deckwm draws is "not a window's contents". */
    if (comp.mask_mode)
        cr = cg = cb = 0, ca = 1;
    else
        ca *= comp.alpha;
    glUseProgram(comp.prog_solid);
    glUniform2f(comp.u_solid_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
    glUniform2f(comp.u_solid_shift, comp.shift_x, comp.shift_y);
    glUniform4f(comp.u_solid_rect, (GLfloat)r.x, (GLfloat)r.y, (GLfloat)r.w, (GLfloat)r.h);
    glUniform4f(comp.u_solid_color, cr * ca, cg * ca, cb * ca, ca);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, unit_quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* The part of a top-level window that is an app's own picture: a framed
 * client's area, or all of an unframed window (menus, docks, popups).
 * deckwm's own windows (tray icons, the map window) have none. */
static bool content_rect(const struct cwin *w, struct rect *out)
{
    if (tray_is_wrapper(w->id, NULL))
        return false;
    struct client *c = client_find_frame(w->id);
    if (c) {
        if (gridmap_is_window(c->win))
            return false;
        *out = (struct rect){ w->x + w->bw + (c->x - c->frame_rect.x),
                              w->y + w->bw + (c->y - c->frame_rect.y), c->w, c->h };
        return true;
    }
    *out = (struct rect){ w->x, w->y, w->w + 2 * w->bw, w->h + 2 * w->bw };
    return true;
}

/* A window in the mask: its frame dark (it covers what is below), its
 * contents white. */
static void mask_window(struct cwin *w)
{
    struct rect full = { w->x, w->y, w->w + 2 * w->bw, w->h + 2 * w->bw }, in;
    draw_solid(full, 0, 0, 0, 1);
    if (!content_rect(w, &in))
        return;
    glUseProgram(comp.prog_solid);
    glUniform4f(comp.u_solid_rect, (GLfloat)in.x, (GLfloat)in.y, (GLfloat)in.w, (GLfloat)in.h);
    glUniform4f(comp.u_solid_color, 1, 1, 1, 1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, unit_quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void draw_window(struct cwin *w)
{
    if (comp.mask_mode) {
        if (w->tex)
            mask_window(w);
        return;
    }
    if (!w->tex)
        return;
    glUseProgram(comp.prog_tex);
    glUniform2f(comp.u_tex_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
    glUniform4f(comp.u_tex_rect, (GLfloat)w->x, (GLfloat)w->y,
                (GLfloat)(w->w + 2 * w->bw), (GLfloat)(w->h + 2 * w->bw));
    /* X stores pixels as B,G,R,A bytes; the copy path uploads them as
     * RGBA, so swap in the shader. EGLImages come out right already. */
    glUniform1i(comp.u_tex_swizzle, comp.use_pixmap ? 0 : 1);
    glUniform1i(comp.u_tex_opaque, w->depth == 32 ? 0 : 1);
    glUniform1f(comp.u_tex_alpha, comp.alpha);
    glUniform2f(comp.u_tex_shift, comp.shift_x, comp.shift_y);
    bool recolor = false;
    if (wm.theme && tray_is_wrapper(w->id, &recolor) && recolor) {
        uint32_t d = wm.theme->bar_bg, b = wm.theme->bar_text;
        glUniform1i(comp.u_tex_recolor, 1);
        glUniform3f(comp.u_tex_dark, (float)(d >> 16 & 0xff) / 255.0f,
                    (float)(d >> 8 & 0xff) / 255.0f, (float)(d & 0xff) / 255.0f);
        glUniform3f(comp.u_tex_bright, (float)(b >> 16 & 0xff) / 255.0f,
                    (float)(b >> 8 & 0xff) / 255.0f, (float)(b & 0xff) / 255.0f);
    } else {
        glUniform1i(comp.u_tex_recolor, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, w->tex);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, unit_quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void draw_tri(const int *p, uint32_t rgb)
{
    GLfloat v[6];
    for (int i = 0; i < 6; i++)
        v[i] = (GLfloat)p[i];
    glUseProgram(comp.prog_solid);
    glUniform2f(comp.u_solid_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
    glUniform2f(comp.u_solid_shift, comp.shift_x, comp.shift_y);
    glUniform4f(comp.u_solid_rect, 0, 0, 1, 1);
    if (comp.mask_mode)
        glUniform4f(comp.u_solid_color, 0, 0, 0, 1);
    else
        set_color(comp.u_solid_color, rgb, 1.0f);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void draw_rgb_rect(struct rect r, uint32_t rgb)
{
    draw_solid(r, (float)((rgb >> 16) & 0xff) / 255.0f, (float)((rgb >> 8) & 0xff) / 255.0f,
               (float)(rgb & 0xff) / 255.0f, 1.0f);
}

static struct rect tri_bounds(const int *p)
{
    int x0 = p[0], x1 = p[0], y0 = p[1], y1 = p[1];
    for (int i = 2; i < 6; i += 2) {
        x0 = p[i] < x0 ? p[i] : x0;
        x1 = p[i] > x1 ? p[i] : x1;
        y0 = p[i + 1] < y0 ? p[i + 1] : y0;
        y1 = p[i + 1] > y1 ? p[i + 1] : y1;
    }
    /* A flat triangle draws nothing anyway; keep it non-empty so the
     * test stays on the safe side. */
    return (struct rect){ x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
}

static int measure_cb(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

static struct deco deco_ops;

static void draw_ops(const struct deco *d, struct font *f)
{
    for (size_t i = 0; i < d->n; i++) {
        const struct deco_op *op = &d->ops[i];
        switch (op->type) {
        case DOP_RECT:
            if (shows_in_clip(op->r))
                draw_rgb_rect(op->r, op->color);
            break;
        case DOP_TRI:
            if (shows_in_clip(tri_bounds(op->pts)))
                draw_tri(op->pts, op->color);
            break;
        case DOP_TEXT: draw_text(f, deco_text(d, op), op->r.x, op->r.y, op->r.w, op->color); break;
        }
    }
}

/* Decorations for a framed client, on top of its frame's texture. */
static void draw_decorations(struct cwin *w)
{
    if (comp.mask_mode)
        return; /* the frame is already dark in the mask */
    struct client *c = client_find_frame(w->id);
    if (!c || !client_decorated(c) || !wm.theme)
        return;
    struct output *o = wm_output_for(c);
    if (!o || !o->font)
        return;
    const struct deco_metrics *dm = wm_deco_for(c);
    struct deco_metrics_px m = {
        .border = dm->border, .header = dm->header, .footer = dm->footer,
        .pad = o->pad, .chamfer = o->chamfer, .ascent = font_ascent(o->font),
    };
    int cols = 0, rows = 0;
    if (c->hints.inc_w > 1 && c->hints.inc_h > 1) {
        cols = (c->w - c->hints.base_w) / c->hints.inc_w;
        rows = (c->h - c->hints.base_h) / c->hints.inc_h;
    }
    struct deco_input in = {
        .frame = { w->x, w->y, w->w + 2 * w->bw, w->h + 2 * w->bw },
        .focused = c == wm.focus, .urgent = c->urgent, .tag = wm_client_tag(c),
        .class = c->class, .title = c->title, .pid = c->pid, .stats = &c->stats,
        .cols = cols, .rows = rows, .client_w = c->w, .client_h = c->h,
    };
    deco_build(&deco_ops, wm.theme, &m, &in, measure_cb, o->font);
    draw_ops(&deco_ops, o->font);
    /* deckwm's own map window: we draw its contents too. */
    if (gridmap_is_window(c->win)) {
        struct rect cr = { w->x + w->bw + (c->x - c->frame_rect.x),
                           w->y + w->bw + (c->y - c->frame_rect.y), c->w, c->h };
        struct font *f = NULL;
        const struct deco *md = gridmap_window_ops(c->win, cr, &f);
        if (md && f)
            draw_ops(md, f);
    }
}

static void draw_bars(void)
{
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        if (o->bar.n && o->font)
            draw_ops(&o->bar, o->font);
}

static GLfloat *grid_verts;
static size_t grid_cap;

/* Rectangle x0,y0 to x1,y1 as two triangles at grid_verts[n]; the
 * diagonal runs like the unit quad's strip. */
static size_t grid_quad(size_t n, int x0, int y0, int x1, int y1)
{
    const int p[12] = { x0, y0, x1, y0, x0, y1, x0, y1, x1, y0, x1, y1 };
    for (int i = 0; i < 12; i++)
        grid_verts[n++] = (GLfloat)p[i];
    return n;
}

static void draw_output_grid(const struct output *o)
{
    const struct theme *t = wm.theme;
    if (!t || t->grid == THEME_NONE || t->grid_step <= 0)
        return;
    int step = (int)(t->grid_step * (o->scale > 0 ? o->scale : 1));
    if (step < 4)
        return;
    /* All lines in one draw: two triangles each, on the same pixel
     * corners the one-quad-per-line drawing used. */
    struct rect a = o->rect;
    if (a.w <= 0 || a.h <= 0)
        return;
    size_t lines = (size_t)((a.w + step - 1) / step + (a.h + step - 1) / step);
    if (lines * 12 > grid_cap) {
        GLfloat *v = realloc(grid_verts, lines * 12 * sizeof *v);
        if (!v)
            return;
        grid_verts = v;
        grid_cap = lines * 12;
    }
    size_t n = 0;
    for (int x = a.x; x < a.x + a.w; x += step)
        n = grid_quad(n, x, a.y, x + 1, a.y + a.h);
    for (int y = a.y; y < a.y + a.h; y += step)
        n = grid_quad(n, a.x, y, a.x + a.w, y + 1);
    glUseProgram(comp.prog_solid);
    glUniform2f(comp.u_solid_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
    glUniform2f(comp.u_solid_shift, comp.shift_x, comp.shift_y);
    glUniform4f(comp.u_solid_rect, 0, 0, 1, 1);
    if (comp.mask_mode)
        glUniform4f(comp.u_solid_color, 0, 0, 0, 1);
    else
        set_color(comp.u_solid_color, t->grid, 1.0f);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, grid_verts);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(n / 2));
}

static void draw_background(void)
{
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        draw_output_grid(o);
}

/* ---------- effects and animation ---------- */

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool output_exists(const struct output *o)
{
    struct output *it;
    list_for_each(it, &wm.outputs, link)
        if (it == o)
            return true;
    return false;
}

static bool fx_enabled(void)
{
    return comp.active && comp.policy.user;
}

/* `effects_windows yes`: the effects cover window contents too. */
static bool effects_on_windows(void)
{
    return wm.config && wm.config->effects_windows;
}

static int anim_ms(void)
{
    return fx_enabled() && wm.config ? wm.config->animation_ms : 0;
}

/* Linear progress 0-1 of an animation that began at `start`. */
static double anim_t(double start)
{
    int ms = anim_ms();
    double t = ms > 0 ? (now_ms() - start) / ms : 1;
    if (comp.hold >= 0 && t > comp.hold)
        t = comp.hold;
    return t < 0 ? 0 : t > 1 ? 1 : t;
}

static struct rect intersect(struct rect a, struct rect b)
{
    int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return (struct rect){ x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
}

static struct rect unite(struct rect a, struct rect b)
{
    if (a.w <= 0 || a.h <= 0)
        return b;
    if (b.w <= 0 || b.h <= 0)
        return a;
    int x0 = a.x < b.x ? a.x : b.x, y0 = a.y < b.y ? a.y : b.y;
    int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

/* Limit drawing to r (screen pixels, top-left origin), and to the
 * frame's area during a partial redraw. */
static void scissor(struct rect r)
{
    if (comp.clipping)
        r = intersect(r, comp.clip);
    glEnable(GL_SCISSOR_TEST);
    glScissor(r.x, comp.sh - (r.y + r.h), r.w > 0 ? r.w : 0, r.h > 0 ? r.h : 0);
}

/* End a scissor(): back to the frame's area, or no limit. */
static void scissor_off(void)
{
    if (comp.clipping) {
        /* The test must be on, or a partial frame clears and draws past
         * its area (and overlays drawn with scissor() vanish elsewhere). */
        glEnable(GL_SCISSOR_TEST);
        glScissor(comp.clip.x, comp.sh - (comp.clip.y + comp.clip.h), comp.clip.w,
                  comp.clip.h);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
}

static bool fbo_ensure(struct fbo *f, int w, int h)
{
    if (f->fb && f->w == w && f->h == h)
        return true;
    if (comp.fbo_failed || w <= 0 || h <= 0 || w > comp.max_tex || h > comp.max_tex) {
        if (!comp.fbo_failed)
            log_warn("compositor: screen %dx%d is larger than the GPU's textures (%d); "
                     "effects are off", w, h, comp.max_tex);
        comp.fbo_failed = true;
        return false;
    }
    if (!f->fb) {
        glGenFramebuffers(1, &f->fb);
        glGenTextures(1, &f->tex);
    }
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindFramebuffer(GL_FRAMEBUFFER, f->fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, f->tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (st != GL_FRAMEBUFFER_COMPLETE) {
        log_warn("compositor: offscreen buffer incomplete (0x%x); effects are off", st);
        comp.fbo_failed = true;
        return false;
    }
    f->w = w;
    f->h = h;
    return true;
}

static void fbo_free(struct fbo *f)
{
    if (f->fb)
        glDeleteFramebuffers(1, &f->fb);
    if (f->tex)
        glDeleteTextures(1, &f->tex);
    *f = (struct fbo){ 0 };
}

/* A quad for the post programs: dst in pixels (top-left origin) on a
 * target of tw x th; src in pixels of a texture of sw x sh that was
 * rendered with the same top-left convention (so rows are flipped). */
static void post_quad(GLint u_dst, GLint u_src, struct rect dst, int tw, int th,
                      struct rect src, int sw, int sh)
{
    glUniform4f(u_dst, (GLfloat)dst.x / tw * 2 - 1, 1 - (GLfloat)dst.y / th * 2,
                (GLfloat)(dst.x + dst.w) / tw * 2 - 1, 1 - (GLfloat)(dst.y + dst.h) / th * 2);
    glUniform4f(u_src, (GLfloat)src.x / sw, 1 - (GLfloat)src.y / sh,
                (GLfloat)(src.x + src.w) / sw, 1 - (GLfloat)(src.y + src.h) / sh);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, unit_quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* Does this window move with a node switch on tr.out? Windows of the node
 * shown there do; ICE panels, docks, menus and the tray stay put. */
static bool slides_with_node(const struct cwin *w)
{
    struct client *c = client_find_frame(w->id);
    return c && c->node && c->node->output == comp.tr.out;
}

/* The tallest line of text any output draws. */
static int text_margin(void)
{
    int m = 0;
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        if (o->font && font_height(o->font) > m)
            m = font_height(o->font);
    return m;
}

/* Draw one window with its decorations, applying its own slide. */
static void draw_cwin(struct cwin *w)
{
    bool ghost = w->slide.active && w->slide.out && w->tex;
    if ((!w->mapped && !ghost) || w->input_only)
        return;
    /* Outside this partial frame's area: nothing of it would show, so
     * skip its decorations' build too. A line of text around the frame
     * is kept in, in case a label pokes out of a tiny window. Its texture
     * catches up when it is next drawn; its damage is always inside it. */
    if (comp.clipping && !w->slide.active) {
        int m = text_margin();
        if (!shows_in_clip((struct rect){ w->x - m, w->y - m, w->w + 2 * w->bw + 2 * m,
                                          w->h + 2 * w->bw + 2 * m }))
            return;
    }
    if (w->mapped)
        update_texture(w);
    float sx = comp.shift_x, sy = comp.shift_y, a = comp.alpha;
    if (w->slide.active) {
        double e = fx_ease(anim_t(w->slide.start));
        double away = w->slide.out ? e : 1 - e;
        comp.shift_x += (float)(w->slide.dx * away);
        comp.shift_y += (float)(w->slide.dy * away);
        if (w->slide.fade)
            comp.alpha *= (float)(1 - away);
        scissor(w->slide.clip);
    }
    draw_window(w);
    draw_decorations(w);
    if (w->slide.active)
        scissor_off();
    comp.shift_x = sx;
    comp.shift_y = sy;
    comp.alpha = a;
}

static void anim_wake(bool on);

/* The deck console, over everything, sliding down from under the bar. */
static void draw_overlay(void)
{
    /* Notifications above windows, below the console and map. */
    struct font *nf = NULL;
    const struct deco *nd = notifyd_ops(&nf);
    if (nd && nf)
        draw_ops(nd, nf);
    /* The boot check panel or :diag. */
    struct font *bf = NULL;
    const struct deco *bd = boot_ops(&bf);
    if (bd && bf)
        draw_ops(bd, bf);
    struct font *f = NULL;
    struct rect r, clip;
    const struct deco *d = deck_ops(&f, &r, &clip);
    if (!d)
        d = gridmap_ops(&f, &r, &clip);
    /* The laptop-key readout, over everything else. */
    struct font *of = NULL;
    const struct deco *od = laptop_osd_ops(&of);
    if (!d || !f) {
        if (od && of)
            draw_ops(od, of);
        return;
    }
    double e = comp.ov_start > 0 ? fx_ease(anim_t(comp.ov_start)) : 1;
    comp.shift_y = (float)(-(r.y + r.h - clip.y) * (1 - e));
    scissor(clip);
    draw_ops(d, f);
    scissor_off();
    comp.shift_y = 0;
    if (od && of)
        draw_ops(od, of);
}

void comp_overlay_opened(void)
{
    if (!comp.active)
        return;
    comp.ov_start = anim_ms() > 0 ? now_ms() : 0;
    need_full();
    if (comp.ov_start > 0)
        anim_wake(true);
}

/* Background, bars and windows. During a node switch the switching
 * output's work area shows the old picture and the new node side by
 * side, both moved along the direction of travel. */
static void draw_scene(void)
{
    /* The mask starts dark, which is what the background and bars are. */
    if (!comp.mask_mode) {
        draw_background();
        draw_bars();
    }
    struct cwin *w;
    if (!comp.tr.active) {
        /* Profile slots still waiting for their windows. */
        struct font *sf = NULL;
        const struct deco *sd = startup_ops(&sf);
        if (sd && sf)
            draw_ops(sd, sf);
        list_for_each(w, &comp.stack, link)
            draw_cwin(w);
        draw_overlay();
        return;
    }
    double e = fx_ease(anim_t(comp.tr.start));
    struct rect a = comp.tr.area;
    int ox, oy, nx, ny;
    fx_slide_offsets(comp.tr.dx, comp.tr.dy, a.w, a.h, e, &ox, &oy, &nx, &ny);
    uint32_t bg = wm.theme ? wm.theme->background : 0x010803;
    scissor(a);
    draw_rgb_rect(a, bg);
    comp.shift_x = (float)nx;
    comp.shift_y = (float)ny;
    draw_output_grid(comp.tr.out);
    list_for_each(w, &comp.stack, link)
        if (slides_with_node(w))
            draw_cwin(w);
    comp.shift_x = comp.shift_y = 0;
    /* The old node's picture (or, for the mask, its mask). */
    struct rect old = { a.x + ox, a.y + oy, a.w, a.h };
    if (comp.mask_mode && !comp.tr.has_mask) {
        draw_solid(old, 0, 0, 0, 1);
    } else {
        const struct fbo *src = comp.mask_mode ? &comp.snap_mask : &comp.snap;
        glUseProgram(comp.prog_copy);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src->tex);
        post_quad(comp.u_copy_dst, comp.u_copy_src, old, comp.sw, comp.sh, a, src->w, src->h);
    }
    /* The seam between the two nodes. */
    if (wm.theme) {
        uint32_t seam = wm.theme->unfocused.border;
        if (comp.tr.dx)
            draw_rgb_rect((struct rect){ a.x + (comp.tr.dx > 0 ? nx : ox) - 1, a.y, 1, a.h },
                          seam);
        else
            draw_rgb_rect((struct rect){ a.x, a.y + (comp.tr.dy > 0 ? ny : oy) - 1, a.w, 1 },
                          seam);
    }
    scissor_off();
    list_for_each(w, &comp.stack, link)
        if (!slides_with_node(w))
            draw_cwin(w);
    draw_overlay();
}

/* The glow's buffers, a quarter of the screen each way. */
static int glow_w(void) { return (comp.sw + 3) / 4; }
static int glow_h(void) { return (comp.sh + 3) / 4; }

/* Quarter-size area of the glow that a change of `a` (screen pixels)
 * reaches: one texel for the downsample's taps, five each way for the
 * two blur passes. */
static struct rect glow_reach(struct rect a)
{
    int gw = glow_w(), gh = glow_h();
    struct rect q = { a.x / 4 - 6, a.y / 4 - 6, 0, 0 };
    q.w = (a.x + a.w + 3) / 4 + 6 - q.x;
    q.h = (a.y + a.h + 3) / 4 + 6 - q.y;
    return intersect(q, (struct rect){ 0, 0, gw, gh });
}

/* Screen area whose pixels change when the scene changes in `a`. */
static struct rect fx_reach(struct rect a, bool glow)
{
    if (!glow)
        return a;
    struct rect q = glow_reach(a);
    struct rect r = { q.x * 4, q.y * 4, q.w * 4, q.h * 4 };
    return intersect(unite(r, a), (struct rect){ 0, 0, comp.sw, comp.sh });
}

static void glow_scissor(struct rect q)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(q.x, glow_h() - (q.y + q.h), q.w, q.h);
}

/* Glow source: the scene at a quarter size, blurred. Only the parts the
 * changes in `areas` reach are redone (NULL = all of it); the buffers
 * keep the rest from earlier frames. Returns the texture or 0. */
static GLuint build_glow(const struct dmg *areas)
{
    int gw = glow_w(), gh = glow_h();
    if (!fbo_ensure(&comp.glow_a, gw, gh) || !fbo_ensure(&comp.glow_b, gw, gh) ||
        !fbo_ensure(&comp.glow_d, gw, gh))
        return 0;
    struct rect full = { 0, 0, gw, gh };
    struct dmg qs = { 0 };
    if (areas)
        for (int i = 0; i < areas->n; i++)
            dmg_add(&qs, glow_reach(areas->r[i]), DMG_MAX);
    else
        dmg_add(&qs, full, 1);
    glViewport(0, 0, gw, gh);
    glActiveTexture(GL_TEXTURE0);

    /* Each pass has its own buffer, so what isn't redone stays right.
     * Each pass is done for every area before the next pass starts, as
     * a blur reads its source a few texels past its own area. */
    glBindFramebuffer(GL_FRAMEBUFFER, comp.glow_d.fb);
    glUseProgram(comp.prog_down);
    glUniform2f(comp.u_down_texel, 1.0f / (GLfloat)comp.sw, 1.0f / (GLfloat)comp.sh);
    glUniform1f(comp.u_down_use_mask, comp.masked ? 1.0f : 0.0f);
    glBindTexture(GL_TEXTURE_2D, comp.scene.tex);
    for (int i = 0; i < qs.n; i++) {
        glow_scissor(qs.r[i]);
        post_quad(comp.u_down_dst, comp.u_down_src, full, gw, gh,
                  (struct rect){ 0, 0, comp.sw, comp.sh }, comp.sw, comp.sh);
    }

    glUseProgram(comp.prog_blur);
    glBindFramebuffer(GL_FRAMEBUFFER, comp.glow_b.fb);
    glUniform2f(comp.u_blur_dir, 1.0f / (GLfloat)gw, 0);
    glBindTexture(GL_TEXTURE_2D, comp.glow_d.tex);
    for (int i = 0; i < qs.n; i++) {
        glow_scissor(qs.r[i]);
        post_quad(comp.u_blur_dst, comp.u_blur_src, full, gw, gh, full, gw, gh);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, comp.glow_a.fb);
    glUniform2f(comp.u_blur_dir, 0, 1.0f / (GLfloat)gh);
    glBindTexture(GL_TEXTURE_2D, comp.glow_b.tex);
    for (int i = 0; i < qs.n; i++) {
        glow_scissor(qs.r[i]);
        post_quad(comp.u_blur_dst, comp.u_blur_src, full, gw, gh, full, gw, gh);
    }
    glDisable(GL_SCISSOR_TEST);
    return comp.glow_a.tex;
}

static bool want_glow(void)
{
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        if (fx_params_for(wm.theme, o->scale).glow > 0)
            return true;
    return list_empty(&wm.outputs) && fx_params_for(wm.theme, 1).glow > 0;
}

static void final_quad(struct rect r, double scale, GLuint glow)
{
    struct fx_params p = fx_params_for(wm.theme, scale);
    glUniform1f(comp.u_fin_glow, glow ? p.glow : 0);
    glUniform1f(comp.u_fin_scan_dark, p.scan_dark);
    glUniform1f(comp.u_fin_scan_period, (GLfloat)p.scan_period);
    glUniform1f(comp.u_fin_vignette, p.vignette);
    glUniform4f(comp.u_fin_area, (GLfloat)r.x, (GLfloat)(comp.sh - r.y - r.h), (GLfloat)r.w,
                (GLfloat)r.h);
    post_quad(comp.u_fin_dst, comp.u_fin_src, r, comp.sw, comp.sh, r, comp.sw, comp.sh);
}

/* Scene texture to the screen with the theme's effects, per output (each
 * monitor gets its own vignette and scanline phase). */
static void post_process(const struct dmg *scene_areas, const struct dmg *screen_areas)
{
    glDisable(GL_BLEND);
    /* The mask (or anything, unused) on unit 2 for both passes. */
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, comp.masked ? comp.mask.tex : comp.scene.tex);
    glActiveTexture(GL_TEXTURE0);
    GLuint glow = want_glow() ? build_glow(scene_areas) : 0;
    struct output *o;

    /* To the screen, inside each of the frame's areas when it has them. */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, comp.sw, comp.sh);
    glClearColor(0, 0, 0, 1);
    glUseProgram(comp.prog_final);
    glUniform1i(comp.u_fin_scene, 0);
    glUniform1i(comp.u_fin_glowtex, 1);
    glUniform1f(comp.u_fin_use_mask, comp.masked ? 1.0f : 0.0f);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, glow ? glow : comp.scene.tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, comp.scene.tex);
    int n = screen_areas ? screen_areas->n : 1;
    for (int i = 0; i < n; i++) {
        comp.clipping = screen_areas != NULL;
        if (screen_areas)
            comp.clip = screen_areas->r[i];
        scissor_off();
        glClear(GL_COLOR_BUFFER_BIT);
        if (list_empty(&wm.outputs))
            final_quad((struct rect){ 0, 0, comp.sw, comp.sh }, 1, glow);
        list_for_each(o, &wm.outputs, link)
            if (shows_in_clip(o->rect))
                final_quad(o->rect, o->scale, glow);
    }
    comp.clipping = false;
    glEnable(GL_BLEND);
}

/* Effects to draw this frame? */
static bool want_post(void)
{
    if (!fx_enabled() || comp.fbo_failed || !wm.theme)
        return false;
    struct output *o;
    list_for_each(o, &wm.outputs, link) {
        struct fx_params p = fx_params_for(wm.theme, o->scale);
        if (fx_params_any(&p))
            return true;
    }
    struct fx_params p = fx_params_for(wm.theme, 1);
    return list_empty(&wm.outputs) && fx_params_any(&p);
}

/* End finished animations; true while any is still running. */
static bool animations_step(void)
{
    bool running = false;
    if (comp.ov_start > 0) {
        if ((!deck_is_open() && !gridmap_is_open()) || anim_t(comp.ov_start) >= 1)
            comp.ov_start = 0;
        else
            running = true;
    }
    if (comp.tr.active) {
        if (!output_exists(comp.tr.out) || anim_t(comp.tr.start) >= 1)
            comp.tr.active = false;
        else
            running = true;
    }
    struct cwin *w;
    list_for_each(w, &comp.stack, link) {
        if (!w->slide.active)
            continue;
        if (anim_t(w->slide.start) >= 1) {
            w->slide.active = false;
            if (!w->mapped)
                release_texture(w);
        } else {
            running = true;
        }
    }
    return running;
}

static void anim_tick(void *data)
{
    count_ask("animation");
    need_full();
}

static void anim_wake(bool on)
{
    if (!comp.anim_timer)
        comp.anim_timer = loop_timer_create(wm.loop, anim_tick, NULL);
    if (!comp.anim_timer)
        return;
    bool armed = loop_timer_armed(comp.anim_timer);
    /* About twice a 60 Hz frame; swapping waits for the vertical blank,
     * so frames still land once per refresh. */
    if (on && !armed)
        loop_timer_arm(comp.anim_timer, 8, 8);
    else if (!on && armed)
        loop_timer_arm(comp.anim_timer, 0, 0);
}

void comp_node_transition(struct output *o, int dx, int dy)
{
    if (!comp.active || !comp.redirected || anim_ms() <= 0 || !o || (!dx && !dy))
        return;
    if (!fbo_ensure(&comp.snap, comp.sw, comp.sh))
        return;
    /* Picture of the node being left, as it is on screen now. */
    comp.tr.active = false;
    comp.tr.out = o;
    comp.tr.area = o->workarea;
    struct rect a = o->workarea;
    if (a.w <= 0 || a.h <= 0)
        return;
    glBindFramebuffer(GL_FRAMEBUFFER, comp.snap.fb);
    glViewport(0, 0, comp.sw, comp.sh);
    glEnableVertexAttribArray(0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    scissor(a);
    uint32_t bg = wm.theme ? wm.theme->background : 0x010803;
    glClearColor((float)((bg >> 16) & 0xff) / 255.0f, (float)((bg >> 8) & 0xff) / 255.0f,
                 (float)(bg & 0xff) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    draw_output_grid(o);
    struct cwin *w;
    list_for_each(w, &comp.stack, link)
        if (slides_with_node(w) && !w->slide.active)
            draw_cwin(w);
    /* Its mask too, so the old windows keep their own pixels as they go. */
    comp.tr.has_mask = want_post() && !effects_on_windows() &&
                       fbo_ensure(&comp.snap_mask, comp.sw, comp.sh);
    if (comp.tr.has_mask) {
        glBindFramebuffer(GL_FRAMEBUFFER, comp.snap_mask.fb);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_BLEND);
        comp.mask_mode = true;
        list_for_each(w, &comp.stack, link)
            if (slides_with_node(w) && !w->slide.active)
                draw_cwin(w);
        comp.mask_mode = false;
        glEnable(GL_BLEND);
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    /* Slide along the main axis of travel only. */
    if (abs(dx) >= abs(dy))
        dy = 0;
    else
        dx = 0;
    comp.tr.dx = dx > 0 ? 1 : dx < 0 ? -1 : 0;
    comp.tr.dy = dy > 0 ? 1 : dy < 0 ? -1 : 0;
    comp.tr.start = now_ms();
    comp.tr.active = true;
    need_full();
    anim_wake(true);
}

void comp_slide_window(xcb_window_t win, int dx, int dy, int clip_x, int clip_y, int clip_w,
                       int clip_h, bool fade, bool out)
{
    if (!comp.active || anim_ms() <= 0)
        return;
    struct cwin *w = find(win);
    if (!w && !out) {
        /* A frame made a moment ago: its CreateNotify is still queued. */
        add_win(win, XCB_NONE);
        w = find(win);
    }
    if (!w || (out && !w->tex))
        return;
    w->slide.active = true;
    w->slide.out = out;
    w->slide.fade = fade;
    w->slide.dx = dx;
    w->slide.dy = dy;
    w->slide.clip = (struct rect){ clip_x, clip_y, clip_w, clip_h };
    w->slide.start = now_ms();
    need_full();
    anim_wake(true);
}

static void effects_changed(const char *why)
{
    log_info("compositor: effects %s (%s)", comp.policy.user ? "on" : "off", why);
    if (!comp.policy.user) {
        /* Stop anything in motion at its end. */
        comp.tr.active = false;
        struct cwin *w;
        list_for_each(w, &comp.stack, link) {
            if (w->slide.active && !w->mapped)
                release_texture(w);
            w->slide.active = false;
        }
    }
    need_full();
}

bool comp_effects_set(int mode)
{
    if (!comp.active)
        return false;
    bool on = mode < 0 ? !comp.policy.user : mode > 0;
    if (on != comp.policy.user || comp.policy.auto_off) {
        fx_policy_set(&comp.policy, on);
        effects_changed("command");
    }
    return true;
}

void comp_battery_changed(const struct battery *b)
{
    if (!comp.active || !wm.config)
        return;
    if (fx_policy_battery(&comp.policy, b, wm.config->effects_battery))
        effects_changed(comp.policy.auto_off ? "battery low" : "battery recovered");
}

void comp_config_changed(void)
{
    if (!comp.active || !wm.config)
        return;
    bool was = comp.policy.user;
    fx_policy_init(&comp.policy, wm.config->effects);
    fx_policy_battery(&comp.policy, &wm.status.bat, wm.config->effects_battery);
    if (was != comp.policy.user)
        effects_changed("config");
    need_full();
}

static void write_screenshot(const char *path)
{
    size_t n = (size_t)comp.sw * (size_t)comp.sh * 4;
    uint8_t *px = malloc(n);
    FILE *f = px ? fopen(path, "wb") : NULL;
    if (!f) {
        log_warn("compositor: cannot write screenshot %s", path);
        free(px);
        return;
    }
    glReadPixels(0, 0, comp.sw, comp.sh, GL_RGBA, GL_UNSIGNED_BYTE, px);
    fprintf(f, "P6\n%d %d\n255\n", comp.sw, comp.sh);
    /* GL rows start at the bottom. */
    for (int y = comp.sh - 1; y >= 0; y--)
        for (int x = 0; x < comp.sw; x++)
            fwrite(px + ((size_t)y * (size_t)comp.sw + (size_t)x) * 4, 1, 3, f);
    fclose(f);
    free(px);
    log_debug("compositor: screenshot written to %s", path);
}

static void render(void)
{
    comp.need_render = false;
    if (!comp.redirected)
        return;
    double t0 = now_ms();
    bool running = animations_step();
    bool post = want_post() && fbo_ensure(&comp.scene, comp.sw, comp.sh);
    comp.fx_drawn = post;
    comp.masked = post && !effects_on_windows() && fbo_ensure(&comp.mask, comp.sw, comp.sh);

    /* Partial or whole? Partial when every change has an area, nothing
     * moves, and the offscreen pictures are from a frame drawn the same
     * way. */
    bool partial = comp.frame_dmg.n && !comp.frame_full && !running && !comp.tr.active &&
                   comp.ov_start == 0 && comp.frames > 0 && post == comp.last_post &&
                   comp.masked == comp.last_masked;
    struct dmg scene_areas = comp.frame_dmg;
    bool glow = post && want_glow();
    /* What changes on screen: each area plus the glow's reach around it. */
    struct dmg changed = { 0 };
    for (int i = 0; i < scene_areas.n; i++)
        dmg_add(&changed, fx_reach(scene_areas.r[i], glow), DMG_MAX);
    /* The screen's back buffer: what it is missing since it was shown. */
    struct dmg screen_areas = changed;
    bool screen_partial = false;
    if (partial && comp.buffer_age) {
        EGLint age = 0;
        eglQuerySurface(comp.dpy, comp.surf, EGL_BUFFER_AGE_EXT, &age);
        screen_partial = age >= 1 && age <= DMG_HISTORY + 1;
        for (int i = 0; screen_partial && i < age - 1; i++) {
            if (comp.hist[i].full)
                screen_partial = false;
            else
                dmg_add_all(&screen_areas, &comp.hist[i].d, DMG_MAX);
        }
    }
    /* Without effects the scene is drawn straight to the screen, so it
     * needs the screen's view of what is out of date. */
    if (partial && !post && !screen_partial)
        partial = false;
    comp.frame_full = false;
    dmg_clear(&comp.frame_dmg);

    if (comp.masked && !partial) {
        /* Where windows show their own contents, drawn exactly like the
         * scene (slides, stacking, overlays on top). */
        glBindFramebuffer(GL_FRAMEBUFFER, comp.mask.fb);
        glViewport(0, 0, comp.sw, comp.sh);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnableVertexAttribArray(0);
        glDisable(GL_BLEND);
        comp.mask_mode = true;
        draw_scene();
        comp.mask_mode = false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, post ? comp.scene.fb : 0);
    glViewport(0, 0, comp.sw, comp.sh);
    /* The scene keeps its picture between frames when it is offscreen.
     * A partial frame redraws each area on its own: cleared and drawn
     * from scratch, so areas may overlap and still give the same pixels;
     * what lies outside an area skips its work (see shows_in_clip). */
    const struct dmg *areas = !partial ? NULL : post ? &scene_areas : &screen_areas;
    uint32_t bg = wm.theme ? wm.theme->background : 0x010803;
    for (int i = 0; i < (areas ? areas->n : 1); i++) {
        if (areas) {
            comp.clipping = true;
            comp.clip = areas->r[i];
            scissor_off();
        }
        glClearColor((float)((bg >> 16) & 0xff) / 255.0f, (float)((bg >> 8) & 0xff) / 255.0f,
                     (float)(bg & 0xff) / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnableVertexAttribArray(0);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        draw_scene();
    }
    comp.clipping = false;
    if (post) {
        /* Effects for the changed parts; to the screen for what it lacks. */
        post_process(partial ? &scene_areas : NULL,
                     partial && screen_partial ? &screen_areas : NULL);
    }
    comp.clipping = false;
    glDisable(GL_SCISSOR_TEST);
    memmove(&comp.hist[1], &comp.hist[0], (DMG_HISTORY - 1) * sizeof comp.hist[0]);
    comp.hist[0].full = !partial;
    comp.hist[0].d = changed;
    comp.last_post = post;
    comp.last_masked = comp.masked;
    if (partial)
        comp.partial_frames++;
    if (partial && areas->n > 1)
        comp.multi_frames++;
    if (comp.pending_shot) {
        glFinish();
        write_screenshot(comp.pending_shot);
        free(comp.pending_shot);
        comp.pending_shot = NULL;
    }
    if (comp.sync_timing)
        glFinish();
    /* Timed before the swap, which may wait for the vertical blank. */
    double ms = now_ms() - t0;
    if (partial && screen_partial && comp.swap_damage) {
        /* Tell the X server only this part changed (GL's rows start at
         * the bottom). */
        EGLint r[4 * DMG_MAX];
        for (int i = 0; i < screen_areas.n; i++) {
            struct rect a = screen_areas.r[i];
            r[4 * i] = a.x;
            r[4 * i + 1] = comp.sh - a.y - a.h;
            r[4 * i + 2] = a.w;
            r[4 * i + 3] = a.h;
        }
        comp.swap_damage(comp.dpy, comp.surf, r, screen_areas.n);
    } else {
        eglSwapBuffers(comp.dpy, comp.surf);
    }
    /* With the hold test hook animations never end; stop redrawing. */
    if (comp.hold >= 0)
        running = false;
    anim_wake(running);
    comp.last_ms = ms;
    if (comp.last_ms > comp.max_ms)
        comp.max_ms = comp.last_ms;
    comp.total_ms += comp.last_ms;
    comp.frames++;
}

/* Kept outside `comp`, which is cleared when compositing stops. */
static bool comp_paused;

void comp_set_paused(bool paused)
{
    if (paused == comp_paused)
        return;
    comp_paused = paused;
    if (paused) {
        /* A running slide would wake the loop every 8 ms for nothing. */
        if (comp.anim_timer)
            loop_timer_arm(comp.anim_timer, 0, 0);
    } else {
        count_ask("resume");
        need_full();
    }
}

static void prepare(void *data)
{
    if (!comp.active)
        return;
    check_bypass();
    if (comp_paused) {
        if (comp.anim_timer && loop_timer_armed(comp.anim_timer))
            loop_timer_arm(comp.anim_timer, 0, 0);
        return;
    }
    if (comp.need_render || comp.pending_shot)
        render();
}

/* ---------- events ---------- */

/* Each area is a GetImage round trip, so a window keeps only a few. */
#define WIN_DIRTY_MAX 4

static void damage_rect(struct cwin *w, struct rect r)
{
    dmg_add(&w->dirty, r, WIN_DIRTY_MAX);
}

void comp_handle_event(const xcb_generic_event_t *ev)
{
    if (!comp.active)
        return;
    uint8_t type = ev->response_type & 0x7f;
    if (type == comp.damage_event + XCB_DAMAGE_NOTIFY) {
        const xcb_damage_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->drawable);
        if (w) {
            /* Reset so the next change reports again. */
            xcb_damage_subtract(wm.conn, e->damage, XCB_NONE, XCB_NONE);
            damage_rect(w, (struct rect){ e->area.x + w->bw, e->area.y + w->bw,
                                          e->area.width, e->area.height });
            w->damages++;
            count_ask("damage");
            /* Only that part of the screen changes (slides redraw
             * everything anyway). */
            need_area((struct rect){ w->x + w->bw + e->area.x, w->y + w->bw + e->area.y,
                                     e->area.width, e->area.height });
        }
        return;
    }
    switch (type) {
    case XCB_CREATE_NOTIFY: {
        const xcb_create_notify_event_t *e = (const void *)ev;
        if (e->parent == wm.root)
            add_win(e->window, XCB_NONE);
        break;
    }
    case XCB_DESTROY_NOTIFY: {
        const xcb_destroy_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->window);
        if (w)
            remove_win(w, true);
        break;
    }
    case XCB_REPARENT_NOTIFY: {
        const xcb_reparent_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->window);
        if (e->parent == wm.root) {
            if (!w)
                add_win(e->window, XCB_NONE);
        } else if (w) {
            remove_win(w, false);
        }
        break;
    }
    case XCB_MAP_NOTIFY: {
        const xcb_map_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->window);
        if (w) {
            w->mapped = true;
            if (w->slide.active && w->slide.out)
                w->slide.active = false; /* back before it finished leaving */
            release_texture(w); /* a new backing pixmap comes with mapping */
            need_full();
        }
        break;
    }
    case XCB_UNMAP_NOTIFY: {
        const xcb_unmap_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->window);
        if (w && e->event == wm.root) {
            w->mapped = false;
            /* Sliding out: keep the last picture until the slide ends. */
            if (!(w->slide.active && w->slide.out))
                release_texture(w);
            need_full();
        }
        break;
    }
    case XCB_CONFIGURE_NOTIFY: {
        const xcb_configure_notify_event_t *e = (const void *)ev;
        if (e->window == wm.root) {
            comp.sw = e->width;
            comp.sh = e->height;
            need_full();
            break;
        }
        struct cwin *w = find(e->window);
        if (!w || e->event != wm.root)
            break;
        bool resized = w->w != e->width || w->h != e->height || w->bw != e->border_width;
        w->x = e->x;
        w->y = e->y;
        w->w = e->width;
        w->h = e->height;
        w->bw = e->border_width;
        if (resized)
            release_texture(w);
        restack(w, e->above_sibling);
        break;
    }
    case XCB_CIRCULATE_NOTIFY: {
        const xcb_circulate_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->window);
        if (w) {
            list_remove(&w->link);
            if (e->place == XCB_PLACE_ON_TOP)
                list_append(&comp.stack, &w->link);
            else
                list_insert(&comp.stack, &w->link);
            need_full();
        }
        break;
    }
    default:
        break;
    }
}

/* ---------- setup ---------- */

static bool take_cm_selection(void)
{
    xcb_get_selection_owner_reply_t *r = xcb_get_selection_owner_reply(
        wm.conn, xcb_get_selection_owner(wm.conn, atoms._NET_WM_CM_S0), NULL);
    bool taken = r && r->owner != XCB_NONE;
    free(r);
    if (taken) {
        log_warn("compositor: another compositor is running; deckwm will not composite "
                 "(stop picom/compton to get deckwm's effects)");
        return false;
    }
    comp.cm_owner = xcb_generate_id(wm.conn);
    uint32_t one = 1;
    xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, comp.cm_owner, wm.root, -1, -1, 1, 1,
                      0, XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT,
                      XCB_CW_OVERRIDE_REDIRECT, &one);
    static const char name[] = "deckwm compositor";
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, comp.cm_owner, atoms._NET_WM_NAME,
                        atoms.UTF8_STRING, 8, sizeof name - 1, name);
    xcb_set_selection_owner(wm.conn, comp.cm_owner, atoms._NET_WM_CM_S0, XCB_CURRENT_TIME);
    return true;
}

static bool check_extensions(void)
{
    const xcb_query_extension_reply_t *e;
    e = xcb_get_extension_data(wm.conn, &xcb_composite_id);
    if (!e || !e->present) {
        log_warn("compositor: X server lacks Composite");
        return false;
    }
    xcb_composite_query_version_reply_t *cv = xcb_composite_query_version_reply(
        wm.conn, xcb_composite_query_version(wm.conn, 0, 4), NULL);
    bool ok = cv && (cv->major_version > 0 || cv->minor_version >= 3);
    free(cv);
    if (!ok) {
        log_warn("compositor: Composite 0.3 or newer needed");
        return false;
    }
    e = xcb_get_extension_data(wm.conn, &xcb_damage_id);
    if (!e || !e->present) {
        log_warn("compositor: X server lacks Damage");
        return false;
    }
    comp.damage_event = e->first_event;
    free(xcb_damage_query_version_reply(wm.conn, xcb_damage_query_version(wm.conn, 1, 1), NULL));
    e = xcb_get_extension_data(wm.conn, &xcb_xfixes_id);
    if (!e || !e->present) {
        log_warn("compositor: X server lacks XFixes");
        return false;
    }
    free(xcb_xfixes_query_version_reply(wm.conn, xcb_xfixes_query_version(wm.conn, 5, 0), NULL));
    e = xcb_get_extension_data(wm.conn, &xcb_shm_id);
    comp.have_shm = e && e->present;
    return true;
}

bool comp_init(void)
{
    list_init(&comp.stack);
    if (wm.config && !wm.config->compositor) {
        log_info("compositor: disabled in config");
        return false;
    }
    if (!check_extensions() || !take_cm_selection())
        return false;
    comp.sw = wm.screen->width_in_pixels;
    comp.sh = wm.screen->height_in_pixels;

    xcb_composite_get_overlay_window_reply_t *ov = xcb_composite_get_overlay_window_reply(
        wm.conn, xcb_composite_get_overlay_window(wm.conn, wm.root), NULL);
    if (!ov) {
        log_warn("compositor: no overlay window");
        return false;
    }
    comp.overlay = ov->overlay_win;
    free(ov);
    /* Clicks go straight through the overlay to the windows below. */
    xcb_xfixes_region_t empty = xcb_generate_id(wm.conn);
    xcb_xfixes_create_region(wm.conn, empty, 0, NULL);
    xcb_xfixes_set_window_shape_region(wm.conn, comp.overlay, XCB_SHAPE_SK_INPUT, 0, 0, empty);
    xcb_xfixes_destroy_region(wm.conn, empty);

    /* No disk shader cache for deckwm itself: its few small shaders
     * compile in milliseconds, while Mesa's cache, shared with every
     * other program, can make the process that adds an entry rewrite and
     * evict gigabytes of it (seen on the T490: GBs written in hours).
     * Mesa may read this anywhere during setup (display, context, first
     * compile), so it stays set until setup is done and is then removed,
     * so programs deckwm starts keep their cache. A value the user set is
     * left alone. */
    bool own_env = !getenv("MESA_SHADER_CACHE_DISABLE");
    if (own_env)
        setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    bool ok = egl_setup();
    if (own_env)
        unsetenv("MESA_SHADER_CACHE_DISABLE");
    if (!ok) {
        comp_fini();
        return false;
    }

    xcb_grab_server(wm.conn);
    xcb_generic_error_t *err = xcb_request_check(wm.conn,
        xcb_composite_redirect_subwindows_checked(wm.conn, wm.root,
                                                  XCB_COMPOSITE_REDIRECT_MANUAL));
    if (err) {
        free(err);
        xcb_ungrab_server(wm.conn);
        log_warn("compositor: cannot redirect windows");
        comp_fini();
        return false;
    }
    comp.redirected = true;
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(wm.conn,
        xcb_query_tree(wm.conn, wm.root), NULL);
    if (tree) {
        xcb_window_t *kids = xcb_query_tree_children(tree);
        int n = xcb_query_tree_children_length(tree);
        for (int i = 0; i < n; i++)
            add_win(kids[i], XCB_NONE); /* bottom to top */
        free(tree);
    }
    xcb_ungrab_server(wm.conn);
    comp.active = true;
    need_full();
    fx_policy_init(&comp.policy, !wm.config || wm.config->effects);
    const char *hold = getenv("DECKWM_TEST_ANIM_HOLD");
    comp.hold = hold && *hold ? strtod(hold, NULL) : -1;
    const char *timing = getenv("DECKWM_FRAME_TIMING");
    comp.sync_timing = timing && *timing && strcmp(timing, "0");
    static bool prepare_added;
    if (!prepare_added)
        loop_add_prepare(wm.loop, prepare, NULL);
    prepare_added = true;
    log_info("compositor: %s (%s textures, %s)", comp.renderer,
             comp.use_pixmap ? "zero-copy pixmap" : "shm copy", comp.xdpy ? "Xlib" : "XCB");
    return true;
}

void comp_fini(void)
{
    struct cwin *w, *tmp;
    if (comp.stack.next) {
        list_for_each_safe(w, tmp, &comp.stack, link)
            remove_win(w, false);
    }
    loop_timer_destroy(comp.anim_timer);
    comp.anim_timer = NULL;
    if (comp.dpy != EGL_NO_DISPLAY && comp.dpy) {
        fbo_free(&comp.scene);
        fbo_free(&comp.glow_a);
        fbo_free(&comp.glow_b);
        fbo_free(&comp.snap);
        fbo_free(&comp.mask);
        fbo_free(&comp.snap_mask);
        fbo_free(&comp.glow_d);
    }
    egl_close();
    if (wm.conn && !xcb_connection_has_error(wm.conn)) {
        if (comp.redirected)
            xcb_composite_unredirect_subwindows(wm.conn, wm.root,
                                                XCB_COMPOSITE_REDIRECT_MANUAL);
        if (comp.overlay)
            xcb_composite_release_overlay_window(wm.conn, wm.root);
        if (comp.cm_owner)
            xcb_destroy_window(wm.conn, comp.cm_owner);
        if (comp.shmaddr)
            xcb_shm_detach(wm.conn, comp.shmseg);
    }
    if (comp.shmaddr)
        shmdt(comp.shmaddr);
    free(comp.pending_shot);
    memset(&comp, 0, sizeof comp);
    comp.alpha = 1.0f;
    comp.hold = -1;
    /* The free hook stays: it only releases slot memory, and fonts are
     * closed after the compositor. */
    free(atlas.verts);
    memset(&atlas, 0, sizeof atlas);
    free(grid_verts);
    grid_verts = NULL;
    grid_cap = 0;
    deco_free(&deco_ops);
}

/* ---------- diagnostics ---------- */

bool comp_error_is_benign(const xcb_generic_error_t *e)
{
    const xcb_query_extension_reply_t *d = xcb_get_extension_data(wm.conn, &xcb_damage_id);
    return d && d->present && e->error_code == d->first_error + XCB_DAMAGE_BAD_DAMAGE;
}

void comp_dump(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "active"); jw_bool(w, comp.active);
    jw_key(w, "redirected"); jw_bool(w, comp.redirected);
    jw_key(w, "backend"); jw_str(w, !comp.active ? NULL : comp.use_pixmap ? "pixmap" : "copy");
    jw_key(w, "renderer"); jw_str(w, comp.active ? comp.renderer : NULL);
    jw_key(w, "platform"); jw_str(w, !comp.active ? NULL : comp.xdpy ? "xlib" : "xcb");
    jw_key(w, "frames"); jw_int(w, (int64_t)comp.frames);
    jw_key(w, "paused"); jw_bool(w, comp_paused);
    jw_key(w, "last_ms"); jw_num(w, comp.last_ms);
    jw_key(w, "max_ms"); jw_num(w, comp.max_ms);
    jw_key(w, "avg_ms"); jw_num(w, comp.frames ? comp.total_ms / (double)comp.frames : 0);
    jw_key(w, "unredirected_for"); jw_int(w, comp.unredirected_for);
    jw_key(w, "windows"); jw_int(w, (int64_t)list_length(&comp.stack));
    jw_key(w, "timing"); jw_str(w, comp.sync_timing ? "gpu" : "cpu");
    jw_key(w, "effects"); jw_obj_begin(w);
    jw_key(w, "enabled"); jw_bool(w, fx_enabled());
    jw_key(w, "drawn"); jw_bool(w, comp.active && comp.fx_drawn);
    jw_key(w, "auto_off"); jw_bool(w, comp.policy.auto_off);
    jw_key(w, "battery_low"); jw_bool(w, comp.policy.low);
    jw_key(w, "unavailable"); jw_bool(w, comp.fbo_failed);
    jw_key(w, "windows"); jw_bool(w, effects_on_windows());
    jw_key(w, "masked"); jw_bool(w, comp.active && comp.masked);
    struct fx_params p = fx_params_for(wm.theme, wm.focus_out ? wm.focus_out->scale : 1);
    jw_key(w, "scanlines"); jw_num(w, p.scan_dark);
    jw_key(w, "scan_period"); jw_int(w, p.scan_period);
    jw_key(w, "glow"); jw_num(w, p.glow);
    jw_key(w, "vignette"); jw_num(w, p.vignette);
    jw_obj_end(w);
    bool sliding = false;
    struct cwin *cw;
    if (comp.stack.next)
        list_for_each(cw, &comp.stack, link)
            sliding = sliding || cw->slide.active;
    jw_key(w, "transition"); jw_bool(w, comp.tr.active);
    jw_key(w, "sliding"); jw_bool(w, sliding);
    /* What asked for redraws since start, and the windows that changed
     * most. */
    jw_key(w, "redraws");
    jw_obj_begin(w);
    jw_key(w, "partial"); jw_int(w, (int64_t)comp.partial_frames);
    jw_key(w, "partial_multi"); jw_int(w, (int64_t)comp.multi_frames);
    jw_key(w, "buffer_age"); jw_bool(w, comp.buffer_age);
    jw_key(w, "by");
    jw_obj_begin(w);
    for (int i = 0; i < MAX_ASKERS && askers[i].who; i++) {
        jw_key(w, askers[i].who);
        jw_int(w, (int64_t)askers[i].n);
    }
    jw_obj_end(w);
    jw_key(w, "windows");
    jw_arr_begin(w);
    if (comp.stack.next) {
        struct cwin *top[5] = { 0 };
        list_for_each(cw, &comp.stack, link) {
            for (int k = 0; k < 5; k++) {
                if (!top[k] || cw->damages > top[k]->damages) {
                    memmove(&top[k + 1], &top[k], (size_t)(4 - k) * sizeof *top);
                    top[k] = cw;
                    break;
                }
            }
        }
        for (int k = 0; k < 5 && top[k] && top[k]->damages; k++) {
            struct client *c = client_find_frame(top[k]->id);
            if (!c)
                c = client_find(top[k]->id);
            jw_obj_begin(w);
            jw_key(w, "window"); jw_int(w, top[k]->id);
            jw_key(w, "class"); jw_str(w, c ? c->class : NULL);
            jw_key(w, "title"); jw_str(w, c ? c->title : NULL);
            jw_key(w, "damages"); jw_int(w, (int64_t)top[k]->damages);
            jw_obj_end(w);
        }
    }
    jw_arr_end(w);
    jw_obj_end(w);
    jw_obj_end(w);
}

bool comp_info(struct comp_info *out)
{
    memset(out, 0, sizeof *out);
    if (!comp.active)
        return false;
    *out = (struct comp_info){
        .renderer = comp.renderer, .pixmap = comp.use_pixmap,
        .effects_unavailable = comp.fbo_failed, .last_ms = comp.last_ms,
        .avg_ms = comp.frames ? comp.total_ms / (double)comp.frames : 0,
        .max_ms = comp.max_ms, .frames = comp.frames, .gpu_timing = comp.sync_timing,
    };
    return true;
}

bool comp_screenshot(const char *path)
{
    if (!comp.active || !comp.redirected)
        return false;
    free(comp.pending_shot);
    comp.pending_shot = strdup(path);
    /* Draw now so the file exists when the command returns. */
    render();
    return true;
}
