/*
 * serpent_ui: minimal, self-contained confirmation and status UI for recovery.
 *
 * Draws directly to /dev/dri/card0 with DRM dumb buffers, renders text from
 * the ramdisk's own minui font atlas (/res/images/font.png) decoded with
 * libpng.so (small, already in the ramdisk), and reads /dev/input/event* with
 * poll(). No librecovery_ui.so, no libc++, no C++ ABI assumptions.
 *
 * Usage: serpent_ui [--mode unlock|lock|verify-failed|error] [--state FILE] [--timeout SECONDS]
 * Exit:
 *   unlock / lock:          0 = user confirmed, 1 = cancelled/timed out, 2 = error.
 *   verify-failed / error:  0 = dismissed/timed out, 2 = error.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* ---------- DRM UAPI (small subset of drm.h / drm_mode.h) ---------- */

#define DRM_IOC_BASE 'd'
#define DRM_IO(nr) _IO(DRM_IOC_BASE, nr)
#define DRM_IOWR(nr, type) _IOWR(DRM_IOC_BASE, nr, type)

struct drm_mode_modeinfo {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh, flags, type;
    char name[32];
};
struct drm_mode_card_res {
    uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
    uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
    uint32_t min_width, max_width, min_height, max_height;
};
struct drm_mode_crtc {
    uint64_t set_connectors_ptr;
    uint32_t count_connectors, crtc_id, fb_id, x, y, gamma_size, mode_valid;
    struct drm_mode_modeinfo mode;
};
struct drm_mode_get_connector {
    uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
    uint32_t count_modes, count_props, count_encoders, encoder_id,
             connector_id, connector_type, connector_type_id, connection,
             mm_width, mm_height, subpixel, pad;
};
struct drm_mode_get_encoder {
    uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones;
};
struct drm_mode_create_dumb {
    uint32_t height, width, bpp, flags, handle, pitch;
    uint64_t size;
};
struct drm_mode_map_dumb {
    uint32_t handle, pad;
    uint64_t offset;
};
struct drm_mode_fb_cmd {
    uint32_t fb_id, width, height, pitch, bpp, depth, handle;
};

#define DRM_IOCTL_SET_MASTER        DRM_IO(0x1e)
#define DRM_IOCTL_DROP_MASTER       DRM_IO(0x1f)
#define DRM_IOCTL_MODE_GETRESOURCES DRM_IOWR(0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_SETCRTC      DRM_IOWR(0xA2, struct drm_mode_crtc)
#define DRM_IOCTL_MODE_GETENCODER   DRM_IOWR(0xA6, struct drm_mode_get_encoder)
#define DRM_IOCTL_MODE_GETCONNECTOR DRM_IOWR(0xA7, struct drm_mode_get_connector)
#define DRM_IOCTL_MODE_ADDFB        DRM_IOWR(0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_CREATE_DUMB  DRM_IOWR(0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB     DRM_IOWR(0xB3, struct drm_mode_map_dumb)

#define DRM_MODE_CONNECTED 1
#define DRM_MODE_TYPE_PREFERRED (1 << 3)

#define DRM_NBUF 2

struct drm_ctx {
    int fd;
    uint32_t crtc_id, connector_id;
    uint32_t fb_id[DRM_NBUF], handle[DRM_NBUF], pitch[DRM_NBUF];
    uint64_t size[DRM_NBUF];
    uint8_t *buf[DRM_NBUF];
    uint8_t *cur; /* buffer the renderer is drawing into */
    struct drm_mode_modeinfo mode;
    int front;    /* buffer currently being scanned out */
    int width, height;
};
static struct drm_ctx g_drm;

static int drm_pick_mode(struct drm_ctx *d, struct drm_mode_modeinfo *out,
                         uint32_t *connector_out, uint32_t *crtc_out)
{
    struct drm_mode_card_res res = {0};
    if (ioctl(d->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        perror("DRM_IOCTL_MODE_GETRESOURCES");
        return -1;
    }
    if (!res.count_connectors) {
        fprintf(stderr, "serpent_ui: no DRM connectors\n");
        return -1;
    }
    /* The kernel writes ALL four arrays on the second call. */
    uint32_t *fbs = calloc(res.count_fbs ? res.count_fbs : 1, sizeof(uint32_t));
    uint32_t *crtcs = calloc(res.count_crtcs ? res.count_crtcs : 1, sizeof(uint32_t));
    uint32_t *connectors = calloc(res.count_connectors, sizeof(uint32_t));
    uint32_t *encoders = calloc(res.count_encoders ? res.count_encoders : 1, sizeof(uint32_t));
    if (!fbs || !crtcs || !connectors || !encoders) {
        free(fbs); free(crtcs); free(connectors); free(encoders);
        return -1;
    }
    res.fb_id_ptr = (uintptr_t)fbs;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)connectors;
    res.encoder_id_ptr = (uintptr_t)encoders;
    if (ioctl(d->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        perror("DRM_IOCTL_MODE_GETRESOURCES(2)");
        free(fbs); free(crtcs); free(connectors); free(encoders);
        return -1;
    }

    int rc = -1;
    for (uint32_t i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector c = {.connector_id = connectors[i]};
        if (ioctl(d->fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0 || !c.count_modes)
            continue;
        struct drm_mode_modeinfo *modes = calloc(c.count_modes, sizeof(*modes));
        uint32_t *c_encoders = calloc(c.count_encoders ? c.count_encoders : 1, sizeof(uint32_t));
        uint32_t *props = calloc(c.count_props ? c.count_props : 1, sizeof(uint32_t));
        uint64_t *prop_values = calloc(c.count_props ? c.count_props : 1, sizeof(uint64_t));
        if (!modes || !c_encoders || !props || !prop_values) {
            free(modes); free(c_encoders); free(props); free(prop_values);
            continue;
        }
        c.modes_ptr = (uintptr_t)modes;
        c.encoders_ptr = (uintptr_t)c_encoders;
        c.props_ptr = (uintptr_t)props;
        c.prop_values_ptr = (uintptr_t)prop_values;
        if (ioctl(d->fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0 || !c.count_modes) {
            free(modes); free(c_encoders); free(props); free(prop_values);
            continue;
        }
        if (c.connection != DRM_MODE_CONNECTED) {
            free(modes); free(c_encoders); free(props); free(prop_values);
            continue;
        }
        uint32_t chosen = 0;
        for (uint32_t m = 0; m < c.count_modes; m++) {
            if (modes[m].type & DRM_MODE_TYPE_PREFERRED) {
                chosen = m;
                break;
            }
        }
        uint32_t crtc_id = 0;
        if (c.encoder_id) {
            struct drm_mode_get_encoder e = {.encoder_id = c.encoder_id};
            if (ioctl(d->fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0)
                crtc_id = e.crtc_id;
        }
        if (!crtc_id && res.count_crtcs)
            crtc_id = crtcs[0];
        if (crtc_id) {
            *out = modes[chosen];
            *connector_out = connectors[i];
            *crtc_out = crtc_id;
            rc = 0;
        }
        free(modes); free(c_encoders); free(props); free(prop_values);
        if (rc == 0)
            break;
    }
    free(fbs); free(crtcs); free(connectors); free(encoders);
    return rc;
}

static int drm_init(struct drm_ctx *d)
{
    memset(d, 0, sizeof(*d));
    d->fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (d->fd < 0) {
        perror("open /dev/dri/card0");
        return -1;
    }
    if (ioctl(d->fd, DRM_IOCTL_SET_MASTER, 0) < 0)
        fprintf(stderr, "serpent_ui: SET_MASTER: %s (continuing)\n", strerror(errno));

    struct drm_mode_modeinfo mode;
    uint32_t connector_id = 0, crtc_id = 0;
    if (drm_pick_mode(d, &mode, &connector_id, &crtc_id) < 0)
        goto fail;

    for (int i = 0; i < DRM_NBUF; i++) {
        struct drm_mode_create_dumb create = {
            .width = mode.hdisplay, .height = mode.vdisplay, .bpp = 32,
        };
        if (ioctl(d->fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) < 0) {
            perror("DRM_IOCTL_MODE_CREATE_DUMB");
            goto fail;
        }
        struct drm_mode_map_dumb map = {.handle = create.handle};
        if (ioctl(d->fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0) {
            perror("DRM_IOCTL_MODE_MAP_DUMB");
            goto fail;
        }
        d->buf[i] = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                         d->fd, map.offset);
        if (d->buf[i] == MAP_FAILED) {
            perror("mmap dumb buffer");
            d->buf[i] = NULL;
            goto fail;
        }
        struct drm_mode_fb_cmd fb = {
            .width = create.width, .height = create.height,
            .pitch = create.pitch, .bpp = 32, .depth = 24, .handle = create.handle,
        };
        if (ioctl(d->fd, DRM_IOCTL_MODE_ADDFB, &fb) < 0) {
            perror("DRM_IOCTL_MODE_ADDFB");
            goto fail;
        }
        d->fb_id[i] = fb.fb_id;
        d->handle[i] = create.handle;
        d->pitch[i] = create.pitch;
        d->size[i] = create.size;
    }
    d->crtc_id = crtc_id;
    d->connector_id = connector_id;
    d->mode = mode;
    d->width = mode.hdisplay;
    d->height = mode.vdisplay;
    d->front = 1; /* so the first render goes into buffer 0 */
    d->cur = d->buf[0];
    fprintf(stderr, "serpent_ui: DRM %dx%d pitch=%u fbs=%u,%u crtc=%u connector=%u\n",
            d->width, d->height, d->pitch[0], d->fb_id[0], d->fb_id[1],
            d->crtc_id, d->connector_id);
    return 0;
fail:
    for (int i = 0; i < DRM_NBUF; i++)
        if (d->buf[i] && d->size[i])
            munmap(d->buf[i], d->size[i]);
    close(d->fd);
    d->fd = -1;
    return -1;
}

/*
 * Present the buffer the renderer just drew into. We always draw into the
 * back buffer, then switch the CRTC with a synchronous SETCRTC. This QCOM
 * driver has no legacy page flip (DRM_IOCTL_MODE_PAGE_FLIP returns ENOENT),
 * but SETCRTC is synchronous: once it returns, the CRTC shows the complete
 * new frame and the old front buffer is free to be redrawn. No tearing or
 * progressive fade-in, since we never write into the buffer being scanned.
 */
static int drm_present(struct drm_ctx *d)
{
    int next = 1 - d->front;
    uint32_t set_connectors[1] = {d->connector_id};
    struct drm_mode_crtc set = {
        .set_connectors_ptr = (uintptr_t)set_connectors,
        .count_connectors = 1, .crtc_id = d->crtc_id, .fb_id = d->fb_id[next],
        .mode_valid = 1, .mode = d->mode,
    };
    if (ioctl(d->fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) {
        perror("DRM_IOCTL_MODE_SETCRTC");
        return -1;
    }
    d->front = next;
    d->cur = d->buf[1 - d->front];
    return 0;
}

static void drm_close(struct drm_ctx *d)
{
    if (d->fd < 0)
        return;
    for (int i = 0; i < DRM_NBUF; i++)
        if (d->buf[i] && d->size[i])
            munmap(d->buf[i], d->size[i]);
    ioctl(d->fd, DRM_IOCTL_DROP_MASTER, 0);
    close(d->fd); /* GEM handles and the FBs are released with the drm_file */
    d->fd = -1;
}

/* ---------- font atlas (minui's /res/images/font.png) ---------- */

#define ATLAS_W 1728
#define ATLAS_H 64
#define GLYPH_W 18
#define GLYPH_H 32
#define FONT_SCALE 1
#define CHAR_W (GLYPH_W * FONT_SCALE)
#define LINE_H (GLYPH_H + 14)

/* libpng 1.6 simplified-API image struct (stable ABI). */
struct png_image {
    void *opaque;
    uint32_t version, width, height, format, flags, colormap_entries, warning_or_error;
    char message[64];
};
typedef int (*png_begin_fn)(struct png_image *, const char *);
typedef int (*png_finish_fn)(struct png_image *, const void *, void *, int32_t, void *);
typedef void (*png_free_fn)(struct png_image *);

static uint8_t *g_font;

static int font_atlas_load(void)
{
    void *lib = dlopen("libpng.so", RTLD_LAZY);
    if (!lib) {
        fprintf(stderr, "serpent_ui: dlopen libpng.so: %s\n", dlerror());
        return -1;
    }
    png_begin_fn begin = (png_begin_fn)dlsym(lib, "png_image_begin_read_from_file");
    png_finish_fn finish = (png_finish_fn)dlsym(lib, "png_image_finish_read");
    png_free_fn free_image = (png_free_fn)dlsym(lib, "png_image_free");
    if (!begin || !finish) {
        fprintf(stderr, "serpent_ui: libpng.so simplified API unavailable\n");
        return -1;
    }
    struct png_image im = {.version = 1, .format = 0 /* PNG_FORMAT_GRAY */};
    if (!begin(&im, "/res/images/font.png")) {
        fprintf(stderr, "serpent_ui: font atlas: %s\n", im.message);
        return -1;
    }
    if (im.width != ATLAS_W || im.height != ATLAS_H) {
        fprintf(stderr, "serpent_ui: unexpected font atlas %ux%u\n", im.width, im.height);
        return -1;
    }
    g_font = malloc((size_t)ATLAS_W * ATLAS_H);
    if (!g_font)
        return -1;
    /* Grayscale PNG: one byte per pixel, already the glyph alpha. */
    if (!finish(&im, NULL, g_font, ATLAS_W, NULL)) {
        fprintf(stderr, "serpent_ui: font atlas decode: %s\n", im.message);
        return -1;
    }
    if (free_image)
        free_image(&im);
    dlclose(lib);
    return 0;
}

/* ---------- drawing ---------- */

typedef struct {
    uint8_t r, g, b;
} color_t;

#define COLOR_BLACK  ((color_t){0, 0, 0})
#define COLOR_WHITE  ((color_t){238, 238, 238})
#define COLOR_GREY   ((color_t){145, 145, 145})
#define COLOR_DIM    ((color_t){80, 80, 80})
#define COLOR_RED    ((color_t){255, 70, 70})

static inline void put_pixel(struct drm_ctx *d, int x, int y, color_t c)
{
    if (x < 0 || y < 0 || x >= d->width || y >= d->height)
        return;
    uint8_t *p = d->cur + (size_t)y * d->pitch[0] + (size_t)x * 4;
    p[0] = c.b; p[1] = c.g; p[2] = c.r; p[3] = 0xff; /* XBGR8888 */
}

static inline void blend_pixel(struct drm_ctx *d, int x, int y, color_t c, uint8_t a)
{
    if (a == 0 || x < 0 || y < 0 || x >= d->width || y >= d->height)
        return;
    uint8_t *p = d->cur + (size_t)y * d->pitch[0] + (size_t)x * 4;
    if (a == 255) {
        p[0] = c.b; p[1] = c.g; p[2] = c.r;
        return;
    }
    p[0] = (p[0] * (255 - a) + c.b * a) / 255;
    p[1] = (p[1] * (255 - a) + c.g * a) / 255;
    p[2] = (p[2] * (255 - a) + c.r * a) / 255;
}

static void fill_rect(struct drm_ctx *d, int x, int y, int w, int h, color_t c)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            put_pixel(d, i, j, c);
}

static int side(int ax, int ay, int bx, int by, int px, int py)
{
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

static void fill_triangle(struct drm_ctx *d, int x0, int y0, int x1, int y1,
                          int x2, int y2, color_t c)
{
    int minx = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    int maxx = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    int miny = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int maxy = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    for (int y = miny; y <= maxy; y++)
        for (int x = minx; x <= maxx; x++) {
            int a = side(x0, y0, x1, y1, x, y);
            int b = side(x1, y1, x2, y2, x, y);
            int e = side(x2, y2, x0, y0, x, y);
            if ((a >= 0 && b >= 0 && e >= 0) || (a <= 0 && b <= 0 && e <= 0))
                put_pixel(d, x, y, c);
        }
}

static void draw_atlas_glyph(struct drm_ctx *d, char ch, int x, int y,
                             color_t c, int bold)
{
    unsigned int idx = (unsigned char)ch;
    if (idx < 0x20 || idx > 0x7f)
        idx = '?';
    idx -= 0x20;
    int gx = (int)idx * GLYPH_W;
    int gy = bold ? GLYPH_H : 0; /* bottom row of the atlas is bold */
    for (int row = 0; row < GLYPH_H; row++) {
        const uint8_t *src = g_font + (size_t)(gy + row) * ATLAS_W + gx;
        for (int col = 0; col < GLYPH_W; col++) {
            uint8_t a = src[col];
            if (!a)
                continue;
            for (int sy = 0; sy < FONT_SCALE; sy++)
                for (int sx = 0; sx < FONT_SCALE; sx++)
                    blend_pixel(d, x + col * FONT_SCALE + sx,
                                y + row * FONT_SCALE + sy, c, a);
        }
    }
}

/* ---------- text layout: inline **bold** + word wrapping ---------- */

#define MAX_TEXT 1024 /* spec lines can be long paragraphs; word-wrapped later */
#define MAX_WORDS 512
#define MAX_WRAP_LINES 48

struct atom {
    char ch;
    uint8_t bold;
};
struct word {
    char text[64];
    uint8_t bold[64];
    int len;
};
struct wrap_line {
    char text[MAX_TEXT];
    uint8_t bold[MAX_TEXT];
    int len;
};
static struct atom g_atoms[MAX_TEXT];
static struct word g_words[MAX_WORDS];
static struct wrap_line g_wlines[MAX_WRAP_LINES];

/* Flatten markup into (character, bold) pairs so ** toggles apply exactly. */
static int atomize(const char *s, struct atom *atoms, int cap)
{
    int bold = 0, n = 0;
    /* Legacy: a leading "**" with no closing marker bolds the whole line. */
    if (!strncmp(s, "**", 2) && !strstr(s + 2, "**")) {
        s += 2;
        bold = 1;
    }
    while (*s && n < cap) {
        if (!strncmp(s, "**", 2)) {
            bold = !bold;
            s += 2;
            continue;
        }
        atoms[n].ch = *s;
        atoms[n++].bold = (uint8_t)bold;
        s++;
    }
    return n;
}

static int parse_words(const struct atom *atoms, int na, struct word *words, int cap)
{
    int i = 0, n = 0;
    while (i < na && n < cap) {
        while (i < na && atoms[i].ch == ' ')
            i++;
        if (i >= na)
            break;
        struct word *w = &words[n];
        int len = 0;
        while (i < na && atoms[i].ch != ' ' && len < 63) {
            w->text[len] = atoms[i].ch;
            w->bold[len++] = atoms[i].bold;
            i++;
        }
        w->text[len] = '\0';
        w->len = len;
        n++;
    }
    return n;
}

/* Returns number of wrapped lines; each line carries a per-character bold mask. */
static int wrap_paragraph(const char *s, int max_width, struct wrap_line *out, int cap)
{
    int na = atomize(s, g_atoms, MAX_TEXT);
    int nw = parse_words(g_atoms, na, g_words, MAX_WORDS);
    int nl = 0;
    struct wrap_line *l = &out[0];
    l->len = 0;
    for (int i = 0; i < nw; i++) {
        struct word *w = &g_words[i];
        int extra = (l->len ? 1 : 0) + w->len;
        if (l->len && (l->len + extra) * CHAR_W > max_width && nl + 1 < cap) {
            l->text[l->len] = '\0';
            l = &out[++nl];
            l->len = 0;
            extra = w->len;
        }
        if (l->len && l->len + 1 < MAX_TEXT) {
            l->text[l->len] = ' ';
            l->bold[l->len++] = 0;
        }
        for (int k = 0; k < w->len && l->len < MAX_TEXT; k++) {
            l->text[l->len] = w->text[k];
            l->bold[l->len++] = w->bold[k];
        }
    }
    l->text[l->len] = '\0';
    return nl + 1;
}

static void draw_wrap_line(struct drm_ctx *d, const struct wrap_line *l,
                           int x, int y, color_t c)
{
    for (int i = 0; i < l->len; i++)
        draw_atlas_glyph(d, l->text[i], x + i * CHAR_W, y, c, l->bold[i]);
}

/* Small red warning triangle with "!", top-left like AOSP's unlock screen. */
static void draw_warning_symbol(struct drm_ctx *d, int x, int y)
{
    fill_triangle(d, x + 36, y, x, y + 60, x + 72, y + 60, COLOR_RED);
    fill_rect(d, x + 33, y + 20, 6, 22, COLOR_BLACK);
    fill_rect(d, x + 33, y + 47, 6, 6, COLOR_BLACK);
}

/* ---------- embedded prompt ---------- */

#define MAX_LINES 64

struct line {
    char *text;
};
struct vec {
    struct line lines[MAX_LINES];
    int n;
};
struct prompt {
    struct vec title;    /* body text, white, wrapped */
    struct vec headers;  /* instructions, grey, wrapped */
    struct vec items;    /* menu entries */
};
struct state {
    int unlocked, unlock_critical, verity_mode;
};

static void vec_clear(struct vec *v)
{
    for (int i = 0; i < v->n; i++)
        free(v->lines[i].text);
    v->n = 0;
}
static void vec_add(struct vec *v, const char *text)
{
    if (v->n >= MAX_LINES) {
        fprintf(stderr, "serpent_ui: too many lines (max %d)\n", MAX_LINES);
        return;
    }
    char *copy = strdup(text);
    if (!copy)
        return;
    v->lines[v->n].text = copy;
    v->n++;
}
static struct state read_state(const char *path)
{
    struct state s = {-1, -1, -1};
    FILE *f = fopen(path, "re");
    if (!f) {
        fprintf(stderr, "serpent_ui: cannot read %s: %s\n", path, strerror(errno));
        return s;
    }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        long n = strtol(eq + 1, NULL, 10);
        if (!strcmp(line, "is_unlocked"))
            s.unlocked = (int)n;
        else if (!strcmp(line, "is_unlock_critical"))
            s.unlock_critical = (int)n;
        else if (!strcmp(line, "verity_mode"))
            s.verity_mode = (int)n;
    }
    fclose(f);
    return s;
}

/* Tokens: %U %C %V %T %STATE %TIMEOUT. Returns malloc'd string. */
static char *expand_tokens(const char *in, const struct state *st, int timeout)
{
    char buf[MAX_TEXT];
    size_t n = 0;
    char tmp[32];
    for (const char *p = in; *p && n < sizeof(buf) - 1;) {
        if (*p == '%' && !strncmp(p, "%STATE", 6)) {
            snprintf(tmp, sizeof(tmp), "U=%d C=%d V=%d",
                     st->unlocked, st->unlock_critical, st->verity_mode);
            p += 6;
        } else if (*p == '%' && !strncmp(p, "%TIMEOUT", 8)) {
            snprintf(tmp, sizeof(tmp), "Auto-cancel in %ds", timeout);
            p += 8;
        } else if (*p == '%' && p[1]) {
            int val;
            switch (p[1]) {
                case 'U': val = st->unlocked; break;
                case 'C': val = st->unlock_critical; break;
                case 'V': val = st->verity_mode; break;
                case 'T': val = timeout; break;
                default: val = 0; buf[n++] = *p++; continue;
            }
            snprintf(tmp, sizeof(tmp), "%d", val);
            p += 2;
        } else {
            buf[n++] = *p++;
            continue;
        }
        for (char *q = tmp; *q && n < sizeof(buf) - 1; q++)
            buf[n++] = *q;
    }
    buf[n] = '\0';
    return strdup(buf);
}

/*
 * The prompts are compiled in. Empty strings are paragraph spacing, inline
 * **...** spans are bold (parsed by wrap_paragraph), and %TIMEOUT / %T are
 * substituted at startup so the countdown line matches --timeout.
 */
enum ui_mode {
    MODE_UNLOCK,
    MODE_LOCK,
    MODE_VERIFY_FAILED,
    MODE_ERROR,
};

static const char *const k_unlock_title[] = {
    "By unlocking the bootloader, you will be able to install custom operating system software on this tablet. A custom OS is not subject to the same level of testing as the original OS, and can cause your tablet and installed applications to stop working properly.",
    "",
    "**DISCLAIMER:** This unlock is provided **\"AS IS\"** with no warranty or guarantee. Proceeding will **delete all personal data** on your tablet, and may **void your warranty** or **permanently brick your device**. **The authors assume no liability for any damage.**",
    "",
    "Serpent was made possible by:",
    " - jackmthws (Developer)",
    " - R0rt1z2 (Packaging assistance)",
    " - drakeerv (NoAVB PoC adaptation)",
    " - LittlenineEnnea (NoAVB PoC)",
    "",
};
static const char *const k_unlock_headers[] = {
    "Use the Volume keys to select whether to unlock the bootloader, then the Power Button to continue.",
    "%TIMEOUT",
};
static const char *const k_unlock_items[] = {
    "DO NOT UNLOCK THE BOOTLOADER",
    "UNLOCK THE BOOTLOADER",
};

static const char *const k_lock_title[] = {
    "By locking the bootloader, you will no longer be able to run custom operating system software on this tablet. Verified Boot will be re-enabled and only official signed software will be allowed to boot.",
    "",
    "**WARNING:** Stock partition verification passed, and proceeding will **delete all personal data** on your tablet. Locking the bootloader may **permanently brick your device** if any partition is not authentic stock software.",
    "",
    "**DISCLAIMER:** This lock is provided **\"AS IS\"** with no warranty or guarantee. **The authors assume no liability for any damage.**",
    "",
};
static const char *const k_lock_headers[] = {
    "Use the Volume keys to select whether to lock the bootloader, then the Power Button to continue.",
    "%TIMEOUT",
};
static const char *const k_lock_items[] = {
    "DO NOT LOCK THE BOOTLOADER",
    "LOCK THE BOOTLOADER",
};

static const char *const k_verify_failed_title[] = {
    "**BOOTLOADER LOCK ABORTED**",
    "",
    "Stock partition verification failed. One or more partitions on this tablet do not match a known-stock firmware image, or the verification check could not be completed.",
    "",
    "Locking the bootloader on modified or mismatched partitions can **permanently brick your device**, so the bootloader lock state has **not** been changed and no data was erased.",
    "",
    "Restore all partitions on both slots to an unmodified stock firmware image before attempting to lock the bootloader again.",
    "",
};
static const char *const k_verify_failed_headers[] = {
    "Press the Power Button to reboot.",
    "Auto-reboot in %Ts",
};
static const char *const k_verify_failed_items[] = {
    "REBOOT",
};

static const char *const k_error_title[] = {
    "**SERPENT ERROR**",
    "",
    "An unexpected error occurred while updating the bootloader lock state.",
    "",
    "Your stock partition table and recovery image have been restored, and **no personal data was erased**.",
    "",
    "You can safely reboot into Android and try again.",
    "",
};
static const char *const k_error_headers[] = {
    "Press the Power Button to reboot.",
    "Auto-reboot in %Ts",
};
static const char *const k_error_items[] = {
    "REBOOT",
};

static void load_lines(struct vec *v, const char *const *src, size_t n,
                       const struct state *st, int timeout)
{
    for (size_t i = 0; i < n; i++) {
        char *s = expand_tokens(src[i], st, timeout);
        vec_add(v, s ? s : "");
        free(s);
    }
}

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

static void load_embedded_prompt(struct prompt *p, enum ui_mode mode,
                                 const struct state *st, int timeout)
{
    switch (mode) {
        case MODE_LOCK:
            load_lines(&p->title, k_lock_title, ARRAY_LEN(k_lock_title), st, timeout);
            load_lines(&p->headers, k_lock_headers, ARRAY_LEN(k_lock_headers), st, timeout);
            load_lines(&p->items, k_lock_items, ARRAY_LEN(k_lock_items), st, timeout);
            break;
        case MODE_VERIFY_FAILED:
            load_lines(&p->title, k_verify_failed_title, ARRAY_LEN(k_verify_failed_title), st, timeout);
            load_lines(&p->headers, k_verify_failed_headers, ARRAY_LEN(k_verify_failed_headers), st, timeout);
            load_lines(&p->items, k_verify_failed_items, ARRAY_LEN(k_verify_failed_items), st, timeout);
            break;
        case MODE_ERROR:
            load_lines(&p->title, k_error_title, ARRAY_LEN(k_error_title), st, timeout);
            load_lines(&p->headers, k_error_headers, ARRAY_LEN(k_error_headers), st, timeout);
            load_lines(&p->items, k_error_items, ARRAY_LEN(k_error_items), st, timeout);
            break;
        case MODE_UNLOCK:
        default:
            load_lines(&p->title, k_unlock_title, ARRAY_LEN(k_unlock_title), st, timeout);
            load_lines(&p->headers, k_unlock_headers, ARRAY_LEN(k_unlock_headers), st, timeout);
            load_lines(&p->items, k_unlock_items, ARRAY_LEN(k_unlock_items), st, timeout);
            break;
    }
}

static void prompt_free(struct prompt *p)
{
    vec_clear(&p->title);
    vec_clear(&p->headers);
    vec_clear(&p->items);
}

/* ---------- screen layout ---------- */

#define MARGIN 80
#define MENU_ARROW_X (MARGIN + 8)
#define MENU_TEXT_X (MARGIN + 56)

static int draw_paragraphs(struct drm_ctx *d, const struct vec *v, int y, color_t c)
{
    int maxw = d->width - 2 * MARGIN;
    for (int i = 0; i < v->n; i++) {
        const char *text = v->lines[i].text;
        if (!text[0]) {
            y += LINE_H / 2;
            continue;
        }
        int nl = wrap_paragraph(text, maxw, g_wlines, MAX_WRAP_LINES);
        for (int j = 0; j < nl; j++, y += LINE_H)
            draw_wrap_line(d, &g_wlines[j], MARGIN, y, c);
    }
    return y;
}

static void render(struct drm_ctx *d, const struct prompt *p, int sel)
{
    fill_rect(d, 0, 0, d->width, d->height, COLOR_BLACK);
    draw_warning_symbol(d, MARGIN, 60);

    int y = 180;
    y = draw_paragraphs(d, &p->title, y, COLOR_WHITE);
    y += 20;
    y = draw_paragraphs(d, &p->headers, y, COLOR_GREY);
    y += 30;

    fill_rect(d, MARGIN, y, d->width - 2 * MARGIN, 2, COLOR_DIM);
    y += 60;
    for (int i = 0; i < p->items.n; i++, y += LINE_H + 20) {
        const char *text = p->items.lines[i].text;
        int len = (int)strlen(text);
        int x = MENU_TEXT_X; /* left-aligned, with room for the arrow gutter */
        color_t c = i == sel ? COLOR_WHITE : COLOR_GREY;
        int bold = i == sel;
        if (i == sel)
            fill_triangle(d, MENU_ARROW_X, y + 6, MENU_ARROW_X, y + 30,
                          MENU_ARROW_X + 20, y + 18, c);
        for (int k = 0; k < len; k++)
            draw_atlas_glyph(d, text[k], x + k * CHAR_W, y, c, bold);
    }
}

/* ---------- input ---------- */

#define KEY_VOLUMEDOWN 114
#define KEY_VOLUMEUP 115
#define KEY_POWER 116
#define KEY_UP 103
#define KEY_DOWN 108
#define KEY_ENTER 28
#define MAX_INPUT_FDS 8

static int open_input(int *fds)
{
    int n = 0;
    for (int i = 0; i < 16 && n < MAX_INPUT_FDS; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd >= 0)
            fds[n++] = fd;
    }
    return n;
}
static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Returns: >=0 selected item, -1 cancelled/timed out, -2 error. */
static int wait_for_choice(struct drm_ctx *d, const struct prompt *p, int timeout)
{
    int fds[MAX_INPUT_FDS];
    int nfds = open_input(fds);
    if (!nfds) {
        fprintf(stderr, "serpent_ui: no input devices\n");
        return -2;
    }
    struct pollfd pfds[MAX_INPUT_FDS];
    for (int i = 0; i < nfds; i++) {
        pfds[i].fd = fds[i];
        pfds[i].events = POLLIN;
    }
    int sel = 0, result = -1;
    int64_t deadline = now_ms() + (int64_t)timeout * 1000;
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0)
            break;
        int r = poll(pfds, nfds, (int)left);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            break;
        }
        if (r == 0)
            break;
        for (int i = 0; i < nfds; i++) {
            if (!(pfds[i].revents & POLLIN))
                continue;
            struct input_event ev;
            ssize_t got;
            while ((got = read(fds[i], &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_KEY && ev.value == 1) {
                    if (ev.code == KEY_VOLUMEDOWN || ev.code == KEY_DOWN) {
                        if (p->items.n > 1) {
                            sel = (sel + 1) % p->items.n;
                            render(d, p, sel);
                            drm_present(d);
                        }
                    } else if (ev.code == KEY_VOLUMEUP || ev.code == KEY_UP) {
                        if (p->items.n > 1) {
                            sel = (sel + p->items.n - 1) % p->items.n;
                            render(d, p, sel);
                            drm_present(d);
                        }
                    } else if (ev.code == KEY_POWER || ev.code == KEY_ENTER) {
                        result = sel;
                        goto done;
                    }
                }
            }
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
                fprintf(stderr, "serpent_ui: input read: %s\n", strerror(errno));
        }
    }
done:
    for (int i = 0; i < nfds; i++)
        close(fds[i]);
    return result;
}

/* ---------- main ---------- */

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s [--mode unlock|lock|verify-failed|error] [--state FILE] [--timeout SECONDS]\n", argv0);
}

int main(int argc, char **argv)
{
    enum ui_mode mode = MODE_UNLOCK;
    const char *state_path = NULL;
    int timeout = 120;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--mode") && i + 1 < argc) {
            const char *m = argv[++i];
            if (!strcmp(m, "unlock"))
                mode = MODE_UNLOCK;
            else if (!strcmp(m, "lock"))
                mode = MODE_LOCK;
            else if (!strcmp(m, "verify-failed"))
                mode = MODE_VERIFY_FAILED;
            else if (!strcmp(m, "error"))
                mode = MODE_ERROR;
            else {
                usage(argv[0]);
                return 2;
            }
        } else if (!strcmp(argv[i], "--state") && i + 1 < argc)
            state_path = argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i + 1 < argc)
            timeout = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (timeout < 5 || timeout > 600) {
        fprintf(stderr, "serpent_ui: timeout must be between 5 and 600 seconds\n");
        return 2;
    }

    struct state st = state_path ? read_state(state_path) : (struct state){-1, -1, -1};
    struct prompt p = {0};
    load_embedded_prompt(&p, mode, &st, timeout);
    if (p.items.n < 1) {
        fprintf(stderr, "serpent_ui: prompt has no menu items\n");
        prompt_free(&p);
        return 2;
    }

    if (font_atlas_load() < 0 || drm_init(&g_drm) < 0) {
        prompt_free(&p);
        return 2;
    }
    /* Draw the complete first frame before enabling the CRTC, then present. */
    render(&g_drm, &p, 0);
    if (drm_present(&g_drm) < 0) {
        drm_close(&g_drm);
        free(g_font);
        prompt_free(&p);
        return 2;
    }

    int chosen = wait_for_choice(&g_drm, &p, timeout);
    int rc;
    if (mode == MODE_VERIFY_FAILED || mode == MODE_ERROR) {
        const char *label = mode == MODE_VERIFY_FAILED ? "verify-failed" : "error";
        if (chosen == -2) {
            fprintf(stderr, "serpent_ui: %s UI input error\n", label);
            rc = 2;
        } else {
            fprintf(stderr, "serpent_ui: %s notice %s\n",
                    label, chosen == -1 ? "timed out" : "dismissed");
            printf("dismissed\n");
            rc = 0;
        }
    } else if (chosen == 1) {
        fprintf(stderr, "serpent_ui: user confirmed %s\n",
                mode == MODE_LOCK ? "lock" : "unlock");
        printf("confirmed\n");
        rc = 0;
    } else {
        fprintf(stderr, "serpent_ui: %s (chosen=%d)\n",
                chosen == -1 ? "cancelled/timed out" : "cancelled", chosen);
        printf("cancelled\n");
        rc = chosen == -2 ? 2 : 1;
    }
    drm_close(&g_drm);
    free(g_font);
    prompt_free(&p);
    return rc;
}
