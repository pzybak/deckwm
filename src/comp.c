#include "comp.h"
#include "atoms.h"
#include "config.h"
#include "deco.h"
#include "json.h"
#include "text.h"
#include "tray.h"
#include "log.h"
#include "loop.h"
#include "wm.h"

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
    bool has_dirty;
    struct rect dirty;          /* copy path: damaged area, window coords */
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
} comp;

static void render(void);

bool comp_active(void)
{
    return comp.active;
}

bool comp_is_own_window(xcb_window_t win)
{
    return comp.active && win && (win == comp.overlay || win == comp.cm_owner);
}

void comp_schedule(void)
{
    comp.need_render = true;
}

/* ---------- GL ---------- */

static const char *vs_src =
    "attribute vec2 pos;\n"
    "uniform vec2 screen;\n"
    "uniform vec4 rect;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 p = rect.xy + pos * rect.zw;\n"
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
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  gl_Position = vec4(pos.x / screen.x * 2.0 - 1.0, 1.0 - pos.y / screen.y * 2.0, 0.0, 1.0);\n"
    "  v_uv = uv;\n"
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
    GLint u_screen, u_color;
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
    glUniform4f(loc, (float)((rgb >> 16) & 0xff) / 255.0f * a,
                (float)((rgb >> 8) & 0xff) / 255.0f * a, (float)(rgb & 0xff) / 255.0f * a, a);
}

/* Draw text with its left at x; glyphs that would cross x + clip_w are
 * left out so text never spills into the next field. */
static void draw_text(struct font *f, const char *s, int x, int baseline, int clip_w,
                      uint32_t rgb)
{
    if (!f || !*s)
        return;
    struct shaped sh = text_shape(f, s, strlen(s));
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
    shaped_free(&sh);
    if (!atlas.nverts)
        return;
    glUseProgram(atlas.prog);
    glUniform2f(atlas.u_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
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

static GLuint link_program(const char *fs)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs_src), f = compile(GL_FRAGMENT_SHADER, fs);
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

static bool egl_setup(void)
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
    EGLint pattrs[] = { EGL_PLATFORM_XCB_SCREEN_EXT, 0, EGL_NONE };
    comp.dpy = get_display(EGL_PLATFORM_XCB_EXT, wm.conn, pattrs);
    EGLint maj, min;
    if (comp.dpy == EGL_NO_DISPLAY || !eglInitialize(comp.dpy, &maj, &min)) {
        log_warn("compositor: cannot initialize EGL on this display");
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
    comp.surf = create_surface(comp.dpy, cfg, &comp.overlay, NULL);
    if (comp.surf == EGL_NO_SURFACE ||
        !eglMakeCurrent(comp.dpy, comp.surf, comp.surf, comp.ctx)) {
        log_warn("compositor: cannot draw to the overlay window (0x%x)", eglGetError());
        return false;
    }
    /* Wait for vertical blank so the screen never tears. */
    eglSwapInterval(comp.dpy, 1);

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
    comp.u_solid_screen = glGetUniformLocation(comp.prog_solid, "screen");
    comp.u_solid_rect = glGetUniformLocation(comp.prog_solid, "rect");
    comp.u_solid_color = glGetUniformLocation(comp.prog_solid, "color");
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &comp.max_tex);
    if (!atlas_init())
        return false;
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
    comp.need_render = true;
}

static void remove_win(struct cwin *w, bool destroyed)
{
    if (w->damage && !destroyed)
        xcb_damage_destroy(wm.conn, w->damage);
    release_texture(w);
    list_remove(&w->link);
    free(w);
    comp.need_render = true;
}

static void restack(struct cwin *w, xcb_window_t above)
{
    list_remove(&w->link);
    struct cwin *sib = above ? find(above) : NULL;
    if (sib)
        list_insert(&sib->link, &w->link);
    else
        list_insert(&comp.stack, &w->link); /* no sibling: bottom */
    comp.need_render = true;
}

/* ---------- fullscreen bypass ---------- */

/* The window to unredirect for, if the top-most visible window is a
 * fullscreen (or bypass-requesting) client covering the whole screen. */
static xcb_window_t bypass_candidate(void)
{
    struct cwin *w;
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
    comp.need_render = true;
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

/* Copy path: read the damaged area with (SHM) GetImage and upload it. */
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
    struct rect r = w->full_dirty ? (struct rect){ 0, 0, tw, th } : w->dirty;
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > tw) r.w = tw - r.x;
    if (r.y + r.h > th) r.h = th - r.y;
    w->full_dirty = false;
    w->has_dirty = false;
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
    } else if (w->full_dirty || w->has_dirty) {
        copy_damage(w);
    }
}

/* ---------- drawing ---------- */

static const GLfloat unit_quad[] = { 0, 0, 1, 0, 0, 1, 1, 1 };

static void draw_solid(struct rect r, float cr, float cg, float cb, float ca)
{
    glUseProgram(comp.prog_solid);
    glUniform2f(comp.u_solid_screen, (GLfloat)comp.sw, (GLfloat)comp.sh);
    glUniform4f(comp.u_solid_rect, (GLfloat)r.x, (GLfloat)r.y, (GLfloat)r.w, (GLfloat)r.h);
    glUniform4f(comp.u_solid_color, cr * ca, cg * ca, cb * ca, ca);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, unit_quad);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void draw_window(struct cwin *w)
{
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
    glUniform1f(comp.u_tex_alpha, 1.0f);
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
    glUniform4f(comp.u_solid_rect, 0, 0, 1, 1);
    set_color(comp.u_solid_color, rgb, 1.0f);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void draw_rgb_rect(struct rect r, uint32_t rgb)
{
    draw_solid(r, (float)((rgb >> 16) & 0xff) / 255.0f, (float)((rgb >> 8) & 0xff) / 255.0f,
               (float)(rgb & 0xff) / 255.0f, 1.0f);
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
        case DOP_RECT: draw_rgb_rect(op->r, op->color); break;
        case DOP_TRI: draw_tri(op->pts, op->color); break;
        case DOP_TEXT: draw_text(f, deco_text(d, op), op->r.x, op->r.y, op->r.w, op->color); break;
        }
    }
}

/* Decorations for a framed client, on top of its frame's texture. */
static void draw_decorations(struct cwin *w)
{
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
}

static void draw_bars(void)
{
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        if (o->bar.n && o->font)
            draw_ops(&o->bar, o->font);
}

static void draw_background(void)
{
    const struct theme *t = wm.theme;
    if (!t || t->grid == THEME_NONE || t->grid_step <= 0)
        return;
    struct output *o;
    list_for_each(o, &wm.outputs, link) {
        int step = (int)(t->grid_step * (o->scale > 0 ? o->scale : 1));
        if (step < 4)
            continue;
        for (int x = o->rect.x; x < o->rect.x + o->rect.w; x += step)
            draw_rgb_rect((struct rect){ x, o->rect.y, 1, o->rect.h }, t->grid);
        for (int y = o->rect.y; y < o->rect.y + o->rect.h; y += step)
            draw_rgb_rect((struct rect){ o->rect.x, y, o->rect.w, 1 }, t->grid);
    }
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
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
    glViewport(0, 0, comp.sw, comp.sh);
    uint32_t bg = wm.theme ? wm.theme->background : 0x010803;
    glClearColor((float)((bg >> 16) & 0xff) / 255.0f, (float)((bg >> 8) & 0xff) / 255.0f,
                 (float)(bg & 0xff) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnableVertexAttribArray(0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    draw_background();
    draw_bars();
    struct cwin *w;
    list_for_each(w, &comp.stack, link) {
        if (!w->mapped || w->input_only)
            continue;
        update_texture(w);
        draw_window(w);
        draw_decorations(w);
    }
    if (comp.pending_shot) {
        glFinish();
        write_screenshot(comp.pending_shot);
        free(comp.pending_shot);
        comp.pending_shot = NULL;
    }
    eglSwapBuffers(comp.dpy, comp.surf);
    comp.last_ms = now_ms() - t0;
    if (comp.last_ms > comp.max_ms)
        comp.max_ms = comp.last_ms;
    comp.total_ms += comp.last_ms;
    comp.frames++;
}

static void prepare(void *data)
{
    if (!comp.active)
        return;
    check_bypass();
    if (comp.need_render || comp.pending_shot)
        render();
}

/* ---------- events ---------- */

static void damage_rect(struct cwin *w, struct rect r)
{
    if (!w->has_dirty) {
        w->dirty = r;
        w->has_dirty = true;
    } else {
        int x0 = r.x < w->dirty.x ? r.x : w->dirty.x;
        int y0 = r.y < w->dirty.y ? r.y : w->dirty.y;
        int x1 = r.x + r.w > w->dirty.x + w->dirty.w ? r.x + r.w : w->dirty.x + w->dirty.w;
        int y1 = r.y + r.h > w->dirty.y + w->dirty.h ? r.y + r.h : w->dirty.y + w->dirty.h;
        w->dirty = (struct rect){ x0, y0, x1 - x0, y1 - y0 };
    }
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
            comp.need_render = true;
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
            release_texture(w); /* a new backing pixmap comes with mapping */
            comp.need_render = true;
        }
        break;
    }
    case XCB_UNMAP_NOTIFY: {
        const xcb_unmap_notify_event_t *e = (const void *)ev;
        struct cwin *w = find(e->window);
        if (w && e->event == wm.root) {
            w->mapped = false;
            release_texture(w);
            comp.need_render = true;
        }
        break;
    }
    case XCB_CONFIGURE_NOTIFY: {
        const xcb_configure_notify_event_t *e = (const void *)ev;
        if (e->window == wm.root) {
            comp.sw = e->width;
            comp.sh = e->height;
            comp.need_render = true;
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
            comp.need_render = true;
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

    if (!egl_setup()) {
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
    comp.need_render = true;
    loop_add_prepare(wm.loop, prepare, NULL);
    log_info("compositor: %s (%s textures)", comp.renderer,
             comp.use_pixmap ? "zero-copy pixmap" : "shm copy");
    return true;
}

void comp_fini(void)
{
    struct cwin *w, *tmp;
    if (comp.stack.next) {
        list_for_each_safe(w, tmp, &comp.stack, link)
            remove_win(w, false);
    }
    if (comp.dpy != EGL_NO_DISPLAY && comp.dpy) {
        eglMakeCurrent(comp.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (comp.surf)
            eglDestroySurface(comp.dpy, comp.surf);
        if (comp.ctx)
            eglDestroyContext(comp.dpy, comp.ctx);
        eglTerminate(comp.dpy);
    }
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
    /* The free hook stays: it only releases slot memory, and fonts are
     * closed after the compositor. */
    free(atlas.verts);
    memset(&atlas, 0, sizeof atlas);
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
    jw_key(w, "frames"); jw_int(w, (int64_t)comp.frames);
    jw_key(w, "last_ms"); jw_num(w, comp.last_ms);
    jw_key(w, "max_ms"); jw_num(w, comp.max_ms);
    jw_key(w, "avg_ms"); jw_num(w, comp.frames ? comp.total_ms / (double)comp.frames : 0);
    jw_key(w, "unredirected_for"); jw_int(w, comp.unredirected_for);
    jw_key(w, "windows"); jw_int(w, (int64_t)list_length(&comp.stack));
    jw_obj_end(w);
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
