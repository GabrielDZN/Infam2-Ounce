/* The start menu's picture (hz_ui.h): a night city under a storm, drawn by code. */
#include <hz_storm.h>
#include <hz_lang.h>
#include <hz_ui.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct { unsigned letter, offset; unsigned char w, h; signed char left, top; unsigned char advance; } glyph;
typedef struct face { const unsigned char *bits; const glyph *glyphs; int count; const struct face *rest; } face;   /* rest: where the letters are that it has not (Chinese) */
#include "hz_ui_font.inc"

enum { W = HZ_UI_W, H = HZ_UI_H };
#define RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16)
#define WHITE  RGB(240, 246, 255)
#define SOFT   RGB(176, 190, 216)
#define DIM    RGB(118, 134, 168)
#define CYAN   RGB(84, 214, 255)
#define YELLOW RGB(255, 212, 84)
#define NIGHT  RGB(9, 13, 30)

/* The background, painted once: with the panels, and without them. */
typedef struct {
    uint32_t *sky[2];           /* the blue storm and the red one */
    unsigned char *veil;        /* how much of a bolt gets through here: little under a panel */
    unsigned char *cloud;       /* how much a flash lights here */
} scene;
static scene s_panels, s_open;
static uint32_t *s_memory;      /* all of it in one piece */
typedef struct { short x, y, w, h; short (*span)[2]; unsigned char *light; } bolt;   /* a box of the screen; span: the lit part of a row */
enum { BOLTS = HZ_STORM_BOLTS + HZ_STORM_VOLLEY };
static bolt s_bolts[BOLTS];     /* the storm's, and the ones on the start button */
static uint32_t *s_left;        /* the menu while it dissolves */
static float s_mood;            /* 0 = blue, 1 = red */
static uint32_t s_accent;       /* CYAN, or what it is in the red storm */
static uint32_t *s_px;
static uint32_t s_stride;

/* ---- pixels ---------------------------------------------------------------------------------------------------- */
static uint32_t mix(uint32_t a, uint32_t b, unsigned t)   /* t = 0..256 */
{
    const uint32_t rb = ((a & 0xFF00FF) * (256 - t) + (b & 0xFF00FF) * t) >> 8 & 0xFF00FF;
    const uint32_t g = ((a & 0x00FF00) * (256 - t) + (b & 0x00FF00) * t) >> 8 & 0x00FF00;
    return rb | g;
}
static uint32_t add(uint32_t a, uint32_t b, unsigned t)   /* t = 0..256 */
{
    uint32_t rb = (a & 0xFF00FF) + ((b & 0xFF00FF) * t >> 8 & 0xFF00FF), g = (a >> 8 & 255) + ((b >> 8 & 255) * t >> 8);
    const uint32_t over = rb & 0x01000100;   /* red or blue past 255: 255 */
    rb = (rb | (over - (over >> 8))) & 0xFF00FF;
    return rb | (g < 255 ? g : 255) << 8;
}
static uint32_t reddened(uint32_t c, unsigned green)   /* a blue colour's red counterpart; what is warm already stays */
{
    const unsigned r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255;
    if (r > b + 24) return c;
    const unsigned top = b * 9 / 8;
    return RGB(top > 255 ? 255 : top, g * green >> 8, r * 3 / 4);
}
static uint32_t tone(uint32_t c) { return mix(c, reddened(c, 160), (unsigned)(s_mood * 256)); }   /* the panels' blue follows the storm */
static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static void blend(int x, int y, uint32_t c, float a)
{
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    uint32_t *p = s_px + (size_t)y * s_stride + x;
    *p = mix(*p, c, (unsigned)(clamp01(a) * 256));
}

/* A box with round corners, its colour going from c0 to c1 and its alpha from a0 to a1 along x (or y); line > 0: only a
 * frame of that width. */
typedef struct { uint32_t c0, c1; float a0, a1; int down; float line; } paint;
static void box(int x, int y, int w, int h, float r, paint p)
{
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) {
            const float t = p.down ? (float)j / (float)h : (float)i / (float)w;
            float in = (float)(i < w - 1 - i ? i : w - 1 - i), jn = (float)(j < h - 1 - j ? j : h - 1 - j);
            float d = in < jn ? in + 1 : jn + 1;   /* distance to the edge, inwards */
            if (in < r && jn < r) d = r - sqrtf((r - in - .5f) * (r - in - .5f) + (r - jn - .5f) * (r - jn - .5f)) + .5f;
            float cover = clamp01(d);
            if (p.line > 0) {
                if (d > p.line + 1) { if (jn >= r && in < w / 2 && i < w / 2) i = w - 1 - i; continue; }
                cover -= clamp01(d - p.line);
            }
            if (cover > 0) blend(x + i, y + j, mix(p.c0, p.c1, (unsigned)(t * 256)), cover * (p.a0 + (p.a1 - p.a0) * t));
        }
    }
}
static void fill(int x, int y, int w, int h, float r, uint32_t c, float a) { box(x, y, w, h, r, (paint){c, c, a, a, 0, 0}); }
static void frame(int x, int y, int w, int h, float r, uint32_t c, float a) { box(x, y, w, h, r, (paint){c, c, a, a, 0, 1.5f}); }
static float segment(float px, float py, float ax, float ay, float bx, float by)   /* distance to a line */
{
    const float dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy;
    const float t = l > 0 ? clamp01(((px - ax) * dx + (py - ay) * dy) / l) : 0;
    return hypotf(px - ax - t * dx, py - ay - t * dy);
}
static void line(float ax, float ay, float bx, float by, float width, uint32_t c, float a)
{
    const int x0 = (int)(fminf(ax, bx) - width - 1), x1 = (int)(fmaxf(ax, bx) + width + 2);
    const int y0 = (int)(fminf(ay, by) - width - 1), y1 = (int)(fmaxf(ay, by) + width + 2);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            blend(x, y, c, a * clamp01(width * .5f + .5f - segment((float)x + .5f, (float)y + .5f, ax, ay, bx, by)));
}
static void arrow(int x, int y, int dx, int dy, int size, uint32_t c, float a)   /* a chevron with its tip at x, y */
{
    const float s = (float)size;
    line((float)x, (float)y, (float)x - s * (float)(dx ? dx : 1), (float)y - s * (float)(dy ? dy : 1), 3, c, a);
    line((float)x, (float)y, (float)x - s * (float)(dx ? dx : -1), (float)y - s * (float)(dy ? dy : -1), 3, c, a);
}

/* ---- text ------------------------------------------------------------------------------------------------------- */
static unsigned next_letter(const char **s)   /* UTF-8, up to three bytes */
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned c = *p++;
    int more = c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= more == 2 ? 15 : 31;
    while (more-- && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 63);
    *s = (const char *)p;
    return c;
}
static const glyph *find(const face **f, unsigned c)   /* and in which face it is */
{
    for (const face *k = *f; k; k = k->rest)
        for (int low = 0, high = k->count - 1; low <= high;) {
            const int i = (low + high) / 2;
            if (k->glyphs[i].letter == c) { *f = k; return &k->glyphs[i]; }
            if (k->glyphs[i].letter < c) low = i + 1; else high = i - 1;
        }
    return c == '?' ? NULL : find(f, '?');
}
static int text_width(const face *f, const char *s)
{
    int w = 0;
    while (*s) { const face *k = f; const glyph *g = find(&k, next_letter(&s)); if (g) w += g->advance; }
    return w;
}
static int text(const face *f, int x, int y, const char *s, uint32_t c, float a)   /* y = the base line; returns the end */
{
    while (*s) {
        const face *k = f;
        const glyph *g = find(&k, next_letter(&s));
        if (!g) continue;
        const int row = (g->w + 1) / 2;
        for (int j = 0; j < g->h; ++j)
            for (int i = 0; i < g->w; ++i) {
                const unsigned b = k->bits[g->offset + (unsigned)(j * row + i / 2)];
                const unsigned v = i & 1 ? b & 15 : b >> 4;
                if (v) blend(x + g->left + i, y + g->top + j, c, a * (float)v / 15);
            }
        x += g->advance;
    }
    return x;
}
static void text_center(const face *f, int x, int y, const char *s, uint32_t c, float a) { text(f, x - text_width(f, s) / 2, y, s, c, a); }

int hz_ui_small_width(const char *s) { return text_width(&font_small, s); }
void hz_ui_plain(char *out, size_t size, const char *utf8)
{
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   /* U+00C0..U+00FF */
    size_t n = 0;
    while (*utf8 && n + 1 < size) {
        const unsigned c = next_letter(&utf8);
        if (c == 0x153 && n + 2 < size) { out[n++] = 'o'; out[n++] = 'e'; continue; }
        out[n++] = c < 128 ? (char)c : c >= 0xC0 && c <= 0xFF ? latin[c - 0xC0] : ' ';
    }
    if (size) out[n] = 0;
}

/* ---- the background ----------------------------------------------------------------------------------------------- */
static uint32_t s_seed;
static float rnd(void)   /* 0..1, the same picture every time */
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return (float)(s_seed >> 8) / 16777216.0f;
}

/* A quarter of the size, for what is soft anyway: painting it full size would keep the menu from opening at once. */
enum { QW = W / 4 + 2, QH = H / 4 + 2 };
static unsigned soft(const unsigned char *q, int x, int y)   /* the full-size value */
{
    const unsigned char *a = q + (y >> 2) * QW + (x >> 2), *b = a + QW;
    const unsigned fx = (unsigned)x & 3, fy = (unsigned)y & 3;
    return ((a[0] * (4 - fx) + a[1] * fx) * (4 - fy) + (b[0] * (4 - fx) + b[1] * fx) * fy) >> 4;
}
static float lattice(int x, int y)
{
    uint32_t n = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    n = (n ^ n >> 13) * 1274126177u;
    return (float)((n ^ n >> 16) & 0xFFFF) / 65535;
}
static float value_noise(float x, float y)
{
    const int ix = (int)x, iy = (int)y;
    float fx = x - (float)ix, fy = y - (float)iy;
    fx *= fx * (3 - 2 * fx); fy *= fy * (3 - 2 * fy);
    const float a = lattice(ix, iy), b = lattice(ix + 1, iy), c = lattice(ix, iy + 1), d = lattice(ix + 1, iy + 1);
    return a + (b - a) * fx + (c - a + (a - b - c + d) * fx) * fy;
}
static void clouds(unsigned char *q)
{
    for (int y = 0; y < QH; ++y)
        for (int x = 0; x < QW; ++x) {
            const float bend = 1.4f * value_noise((float)x * .011f, (float)y * .03f + 9);
            float v = 0, part = .5f, fx = (float)x * .017f + bend, fy = (float)y * .05f + bend;
            for (int i = 0; i < 4; ++i) { v += part * value_noise(fx, fy); part *= .5f; fx = fx * 2.03f + 7; fy = fy * 2.03f + 3; }
            v = clamp01((v - .24f) * 2.1f);
            q[y * QW + x] = (unsigned char)(255 * v * v * (3 - 2 * v));
        }
}

typedef struct { float ax, ay, bx, by, power; } streak;
enum { STREAKS = 120, GLOW_R = 72, CORE_R = 7 };
static int zigzag(streak *s, int n, float ax, float ay, float bx, float by, float power, int depth)
{
    float x = ax, y = ay;
    const int steps = depth ? 8 : 18;
    const float dx = bx - ax, dy = by - ay, length = sqrtf(dx * dx + dy * dy), wild = depth ? 13 : 19;
    for (int i = 1; i <= steps && n < STREAKS; ++i) {
        const float t = (float)i / (float)steps, off = i == steps ? 0 : (rnd() - .5f) * 2 * wild, along = (rnd() - .5f) * wild;
        const float nx = ax + dx * t - dy / length * off + dx / length * along, ny = ay + dy * t + dx / length * off + dy / length * along;
        s[n++] = (streak){x, y, nx, ny, power * (1 - (depth ? .6f : .25f) * t)};
        if (!depth && i > 1 && i < steps - 1 && rnd() < .5f) {
            const float turn = (rnd() < .5f ? -1 : 1) * (.45f + .5f * rnd()), far = 70 + 120 * rnd();
            n = zigzag(s, n, nx, ny, nx + (dx * cosf(turn) - dy * sinf(turn)) / length * far, ny + (dx * sinf(turn) + dy * cosf(turn)) / length * far, power * .5f, 1);
        }
        x = nx; y = ny;
    }
    return n;
}
static int paint_bolt(bolt *b, const hz_storm_path *path, unsigned char *q)
{
    streak s[STREAKS];
    const int n = zigzag(s, 0, path->x0, path->y0, path->x1, path->y1, 1, 0);
    float left = W, right = 0, top = H, low = 0;
    for (int i = 0; i < n; ++i) {
        left = fminf(left, fminf(s[i].ax, s[i].bx)); right = fmaxf(right, fmaxf(s[i].ax, s[i].bx));
        top = fminf(top, fminf(s[i].ay, s[i].by)); low = fmaxf(low, fmaxf(s[i].ay, s[i].by));
    }
    const int x0 = (int)fmaxf(left - GLOW_R, 0) & ~3, y0 = (int)fmaxf(top - GLOW_R, 0) & ~3;
    b->x = (short)x0; b->y = (short)y0;
    b->w = (short)((int)fminf(right + GLOW_R, W) - x0); b->h = (short)((int)fminf(low + GLOW_R, H) - y0);
    b->span = malloc((size_t)b->h * sizeof *b->span);
    b->light = malloc((size_t)b->w * (size_t)b->h);
    if (!b->span || !b->light) return 0;
    memset(q, 0, QW * QH);
    for (int i = 0; i < n; ++i) {   /* the glow */
        const streak *k = &s[i];
        const float reach = GLOW_R * (.4f + .6f * k->power);
        const int qx0 = (int)fmaxf((fminf(k->ax, k->bx) - reach) / 4, 0), qx1 = (int)fminf((fmaxf(k->ax, k->bx) + reach) / 4 + 1, QW);
        const int qy0 = (int)fmaxf((fminf(k->ay, k->by) - reach) / 4, 0), qy1 = (int)fminf((fmaxf(k->ay, k->by) + reach) / 4 + 1, QH);
        for (int y = qy0; y < qy1; ++y)
            for (int x = qx0; x < qx1; ++x) {
                const float d = segment((float)x * 4, (float)y * 4, k->ax, k->ay, k->bx, k->by), edge = 1 - d / reach;
                if (edge <= 0) continue;
                const unsigned lit = (unsigned)(255 * k->power * .52f * edge * edge / (1 + d * .06f));
                if (lit > q[y * QW + x]) q[y * QW + x] = (unsigned char)lit;
            }
    }
    for (int y = 0; y < b->h; ++y) for (int x = 0; x < b->w; ++x) b->light[y * b->w + x] = (unsigned char)soft(q, x0 + x, y0 + y);
    for (int i = 0; i < n; ++i) {   /* the bolt itself */
        const streak *k = &s[i];
        const int cx0 = (int)fminf(k->ax, k->bx) - CORE_R - x0, cx1 = (int)fmaxf(k->ax, k->bx) + CORE_R - x0;
        const int cy0 = (int)fminf(k->ay, k->by) - CORE_R - y0, cy1 = (int)fmaxf(k->ay, k->by) + CORE_R - y0;
        for (int y = cy0 < 0 ? 0 : cy0; y < cy1 && y < b->h; ++y)
            for (int x = cx0 < 0 ? 0 : cx0; x < cx1 && x < b->w; ++x) {
                const float d = segment((float)(x0 + x) + .5f, (float)(y0 + y) + .5f, k->ax, k->ay, k->bx, k->by), near = clamp01(1 - d / CORE_R);
                const unsigned lit = (unsigned)(255 * clamp01(k->power * (clamp01(1.9f * k->power + .5f - d) + .6f * near * near)));
                unsigned char *g = &b->light[y * b->w + x];
                if (lit > *g) *g = (unsigned char)lit;
            }
    }
    for (int y = 0; y < b->h; ++y) {
        const unsigned char *g = b->light + y * b->w;
        int from = 0, to = b->w;
        while (from < to && !g[from]) ++from;
        while (to > from && !g[to - 1]) --to;
        b->span[y][0] = (short)from; b->span[y][1] = (short)to;
    }
    return 1;
}

static void city(int base, int low, int high, int wide, uint32_t wall, float lit, short *roofs)
{
    for (int x = -20; x < W;) {
        const int w = wide / 2 + (int)(rnd() * (float)wide), h = low + (int)(rnd() * rnd() * (float)(high - low)), top = base - h;
        fill(x, top, w, H - top, 0, wall, 1);
        for (int i = x < 0 ? 0 : x; i < x + w && i < W; ++i) if (top < roofs[i]) roofs[i] = (short)top;
        for (int i = 0; i < w; ++i) blend(x + i, top, RGB(120, 150, 220), .22f);
        if (rnd() < .4f) fill(x + w / 2, top - 26, 2, 26, 0, wall, 1);
        const int step = wide > 70 ? 11 : 8;
        const uint32_t warm = rnd() < .6f ? RGB(255, 196, 110) : RGB(120, 205, 255);
        for (int j = top + 9; j < H; j += step + 3)
            for (int i = x + 6; i + 4 < x + w - 3; i += step)
                if (rnd() < lit) fill(i, j, step > 8 ? 4 : 3, step > 8 ? 6 : 4, 0, warm, .25f + .5f * rnd());
        x += w + (rnd() < .3f ? 7 : 0);
    }
}

static void panel(int x, int y, int w, int h)
{
    box(x, y, w, h, 14, (paint){RGB(14, 20, 46), NIGHT, .86f, .93f, 1, 0});
    box(x, y, w, h, 14, (paint){RGB(110, 170, 240), RGB(70, 90, 160), .5f, .16f, 1, 1.5f});
}

enum { RAIL_X = 44, RAIL_W = 286, MAIN_X = 354, MAIN_W = 882, TOP = 112, TAB_H = 58, ROW_Y = 176, ROW_H = HZ_UI_ROW_H,
       HINT_Y = 580, HINT_H = 62, FOOT_Y = 686, START_Y = 402, START_H = 104, RESET_Y = START_Y + START_H + 14, QUIT_Y = RESET_Y + 67,
       SMALL_H = 55, VALUE_X = MAIN_X + 470, VALUE_W = 380 };

hz_ui_hit hz_ui_find(int x, int y, int nrows)
{
    if (x >= RAIL_X && x < RAIL_X + RAIL_W) {
        const int tab = (y - TOP + 5) / (TAB_H + 10);   /* the gaps belong to their neighbours: a finger is wide */
        if (y >= TOP - 5 && tab < HZ_UI_TABS) return (hz_ui_hit){HZ_UI_HIT_TAB, tab, 0};
        if (y >= START_Y && y < START_Y + START_H) return (hz_ui_hit){HZ_UI_HIT_ACTION, HZ_UI_START, 0};
        if (y >= RESET_Y && y < RESET_Y + SMALL_H) return (hz_ui_hit){HZ_UI_HIT_ACTION, HZ_UI_RESET, 0};
        if (y >= QUIT_Y && y < QUIT_Y + SMALL_H) return (hz_ui_hit){HZ_UI_HIT_ACTION, HZ_UI_QUIT, 0};
    } else if (x >= MAIN_X && x < MAIN_X + MAIN_W && y >= ROW_Y && y < ROW_Y + nrows * ROW_H)
        return (hz_ui_hit){HZ_UI_HIT_ROW, (y - ROW_Y) / ROW_H, x < VALUE_X - 20 ? 0 : x < VALUE_X + VALUE_W / 2 ? -1 : 1};
    return (hz_ui_hit){HZ_UI_HIT_NOTHING, 0, 0};
}

static void panels(void (*one)(int x, int y, int w, int h))
{
    one(MAIN_X, TOP, MAIN_W, HINT_Y - 14 - TOP);
    one(MAIN_X, HINT_Y, MAIN_W, HINT_H);
    for (int i = 0; i < HZ_UI_TABS; ++i) one(RAIL_X, TOP + i * (TAB_H + 10), RAIL_W, TAB_H);
    one(RAIL_X, RESET_Y, RAIL_W, SMALL_H);
    one(RAIL_X, QUIT_Y, RAIL_W, SMALL_H);
}
static void shade(int x, int y, int w, int h) { fill(x, y, w, h, 14, RGB(74, 74, 74), 1); }   /* for scene.veil */

static const hz_storm_path s_volley[HZ_STORM_VOLLEY] = {   /* all on the start button, each from another part of the sky */
    {560, -10, 196, START_Y + 8}, {24, -10, 132, START_Y + 12}, {880, -10, 262, START_Y + 10}, {290, -10, 170, START_Y + 6}, {1180, -10, 226, START_Y + 14},
};
int hz_ui_open(void)
{
    enum { ALL = W * H };
    unsigned char *q = malloc(QW * QH);
    short roofs[W];
    s_memory = malloc((size_t)ALL * (2 * (2 * sizeof(uint32_t) + 2)));   /* 18 MiB, until hz_ui_close */
    if (!s_memory || !q) { free(q); hz_ui_close(); return 0; }
    s_open = (scene){{s_memory, s_memory + ALL}, (unsigned char *)(s_memory + 4 * ALL), (unsigned char *)(s_memory + 4 * ALL) + ALL};
    s_panels = (scene){{s_memory + 2 * ALL, s_memory + 3 * ALL}, s_open.veil + 2 * ALL, s_open.veil + 3 * ALL};
    s_seed = 20;
    int fine = 1;
    for (int i = 0; i < BOLTS && fine; ++i) fine = paint_bolt(&s_bolts[i], i < HZ_STORM_BOLTS ? &hz_storm_bolts[i] : &s_volley[i - HZ_STORM_BOLTS], q);
    s_seed = 20;
    if (!fine) { free(q); hz_ui_close(); return 0; }

    uint32_t *back = s_open.sky[0];
    s_px = back; s_stride = W;
    clouds(q);
    for (int y = 0; y < H; ++y) {
        static const struct { float at; unsigned char r, g, b; } sky[] = {{0, 9, 12, 32}, {.42f, 20, 27, 70}, {.72f, 50, 40, 104}, {.86f, 90, 54, 116}, {1.01f, 60, 34, 80}};
        const float t = (float)y / H, high = clamp01(1.25f - t * 1.4f);
        int k = 0;
        while (t >= sky[k + 1].at) ++k;
        const float f = (t - sky[k].at) / (sky[k + 1].at - sky[k].at);
#define PART(c) ((float)sky[k].c + f * (float)(sky[k + 1].c - sky[k].c))
        const float r = PART(r), g = PART(g), b = PART(b);
#undef PART
        for (int x = 0; x < W; ++x) {   /* noise under one step, so that the gradient shows no bands */
            const float cloud = (float)soft(q, x, y) / 255, shade_ = .72f + (.35f + .75f * high) * cloud, n = rnd();
            back[y * W + x] = RGB((int)(r * shade_ + n), (int)(g * shade_ + n), (int)(b * shade_ + n));
            s_open.cloud[y * W + x] = (unsigned char)((.25f + .75f * cloud) * (.35f + .65f * high) * 255);
        }
    }
    free(q);
    for (int x = 0; x < W; ++x) roofs[x] = H;
    city(560, 60, 250, 90, RGB(24, 26, 62), .10f, roofs);
    city(650, 60, 260, 74, RGB(13, 16, 40), .20f, roofs);
    city(716, 30, 120, 60, RGB(6, 8, 22), .26f, roofs);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) if (y >= roofs[x]) s_open.cloud[y * W + x] /= 6;   /* a flash lights the sky, less the walls */
    memset(s_open.veil, 255, ALL);

    memcpy(s_panels.sky[0], back, ALL * sizeof *back);
    s_px = s_panels.sky[1];         /* the veil is painted here first: the panels' round corners come for free */
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {   /* the header and the foot stay quiet enough to read */
        const float head = clamp01((108 - (float)y) / 36), d = y > 640 ? .62f : .25f * (1 - (float)x / W) * head;
        if (d > 0) s_panels.sky[0][y * W + x] = mix(s_panels.sky[0][y * W + x], NIGHT, (unsigned)(d * 256));
        s_px[y * W + x] = y > 644 ? 90 : (uint32_t)(255 - 165 * head * clamp01((470 - (float)x) / 130));
    }
    panels(shade);
    for (int i = 0; i < ALL; ++i) {
        const unsigned v = s_px[i] & 255;
        s_panels.veil[i] = (unsigned char)v;
        s_panels.cloud[i] = (unsigned char)(s_open.cloud[i] * (v < 100 ? v / 2 : v) / 255);
    }
    s_px = s_panels.sky[0];
    panels(panel);
    for (int i = 0; i < ALL; ++i) {
        s_open.sky[1][i] = reddened(s_open.sky[0][i], 96);
        s_panels.sky[1][i] = reddened(s_panels.sky[0][i], 96);
    }
    return 1;
}
void hz_ui_close(void)
{
    for (int i = 0; i < BOLTS; ++i) { free(s_bolts[i].span); free(s_bolts[i].light); }
    memset(s_bolts, 0, sizeof s_bolts);
    free(s_memory); free(s_left);
    s_memory = NULL; s_left = NULL; s_px = NULL;
}

/* ---- the screen ---------------------------------------------------------------------------------------------------- */
/* The loops over the whole screen: `restrict` and nothing else in them, so that the compiler does four pixels at once (light_row only from -O3). */
static void mix_row(uint32_t *restrict to, const uint32_t *restrict a, const uint32_t *restrict b, unsigned t)
{
    for (int x = 0; x < W; ++x) to[x] = mix(a[x], b[x], t);
}
__attribute__((optimize("O3"))) static void light_row(uint32_t *restrict to, const unsigned char *restrict cloud, const uint32_t *restrict gain, uint32_t c)
{
    for (int x = 0; x < W; ++x) to[x] = add(to[x], c, cloud[x] * gain[x] >> 8);
}
static void strike(const bolt *b, const unsigned char *veil, float light, const uint32_t *color)
{
    const unsigned power = (unsigned)(light * 256);
    for (int j = 0; j < b->h; ++j) {
        uint32_t *px = s_px + (size_t)(b->y + j) * s_stride + b->x;
        const unsigned char *g = b->light + j * b->w, *v = veil + (b->y + j) * W + b->x;
        for (int i = b->span[j][0]; i < b->span[j][1]; ++i) px[i] = add(px[i], color[g[i] * power * v[i] >> 16], 256);
    }
}
static void rain(const unsigned char *veil, unsigned ms)
{
    const uint32_t c = tone(RGB(176, 200, 245));
    const int drops = 210 + (int)(110 * s_mood);
    for (int i = 0; i < drops; ++i) {
        unsigned seed = (unsigned)i * 2654435761u;
        seed = (seed ^ seed >> 15) * 2246822519u;   /* no two drops side by side */
        seed ^= seed >> 13;
        const unsigned speed = 17 + (seed >> 9 & 7), high = (H + 60) * 16;   /* 1/16 pixel per ms */
        const int y0 = (int)(((seed >> 12) + ms * speed) % high / 16) - 30, x0 = (int)((seed >> 4) % (W + 200)), length = 15 + (int)(seed >> 28);
        for (int j = 0; j < length; ++j) {
            const int y = y0 + j, x = x0 - y / 5;
            if (x < 0 || y < 0 || x >= W || y >= H) continue;
            uint32_t *p = s_px + (size_t)y * s_stride + x;
            *p = mix(*p, c, (unsigned)(veil[y * W + x] * (6 + j)) >> 6);
        }
    }
}
static void bolt_colors(uint32_t *color)   /* coloured where it is faint, white where it is brightest */
{
    const uint32_t deep = mix(RGB(70, 130, 255), RGB(255, 34, 22), (unsigned)(s_mood * 256)), hot = mix(WHITE, RGB(255, 216, 200), (unsigned)(s_mood * 256));
    for (unsigned i = 0; i < 256; ++i) color[i] = mix(mix(0, deep, i < 128 ? i * 2 : 256), hot, i < 90 ? 0 : (i - 90) * 256 / 165);
}
/* The whole background: scene s, with `panels_left` (0..256) of the panels still over it. */
static void storm(const scene *s, unsigned ms, unsigned from, unsigned panels_left)
{
    const hz_storm now = hz_storm_at(ms, from);
    s_mood = now.mood;
    s_accent = tone(CYAN);
    uint32_t gain[W], color[256], row[W];
    float bright = 0;
    for (int i = 0; i < now.count; ++i) bright += now.lit[i].sky_light;
    if (bright > .01f)
        for (int x = 0; x < W; ++x) {   /* brightest above the place it strikes */
            float v = 0;
            for (int i = 0; i < now.count; ++i) {
                const hz_storm_path *b = &hz_storm_bolts[now.lit[i].bolt];
                const float d = ((float)x - (float)(b->x0 + b->x1) / 2) / 330;
                v += now.lit[i].sky_light * (.3f + .7f / (1 + d * d));
            }
            gain[x] = (uint32_t)(256 * clamp01(v) * (1 - .38f * s_mood));   /* red is the harder one on the eyes */
        }
    const uint32_t sky = mix(RGB(118, 142, 214), RGB(214, 50, 38), (unsigned)(s_mood * 256));
    for (int y = 0; y < H; ++y) {
        uint32_t *px = s_px + (size_t)y * s_stride;
        const uint32_t *a = s->sky[0] + y * W, *b = s->sky[1] + y * W;
        if (s_mood <= 0 || s_mood >= 1) memcpy(px, s_mood > 0 ? b : a, W * sizeof *px);
        else mix_row(px, a, b, (unsigned)(s_mood * 256));
        if (panels_left) {
            mix_row(row, s_panels.sky[0] + y * W, s_panels.sky[1] + y * W, (unsigned)(s_mood * 256));
            for (int x = 0; x < W; ++x) px[x] = mix(px[x], row[x], panels_left);
        }
        if (bright > .01f) light_row(px, s->cloud + y * W, gain, sky);
    }
    if (now.count) bolt_colors(color);
    rain(s->veil, ms);
    for (int i = 0; i < now.count; ++i) strike(&s_bolts[now.lit[i].bolt], s->veil, now.lit[i].bolt_light, color);
}

static void section_icon(int tab, int x, int y, uint32_t c)   /* centred on x, y */
{
    if (tab == 1) {          /* a play sign */
        for (int i = 0; i < 16; ++i) line((float)(x - 6 + i), (float)y - (float)(16 - i) * .6f, (float)(x - 6 + i), (float)y + (float)(16 - i) * .6f, 1, c, 1);
    } else if (tab == 2) {   /* a spark */
        line((float)x + 4, (float)y - 11, (float)x - 5, (float)y + 1, 3.4f, c, 1);
        line((float)x - 5, (float)y + 1, (float)x + 5, (float)y - 1, 3.4f, c, 1);
        line((float)x + 5, (float)y - 1, (float)x - 4, (float)y + 11, 3.4f, c, 1);
    } else {                 /* a picture */
        frame(x - 12, y - 9, 24, 19, 3, c, 1);
        line((float)x - 9, (float)y + 6, (float)x - 2, (float)y - 2, 2, c, 1);
        line((float)x - 2, (float)y - 2, (float)x + 9, (float)y + 6, 2, c, 1);
        fill(x + 4, y - 5, 4, 4, 2, c, 1);
    }
}

static int key_sign(int x, const char *sign, const char *what)   /* a round key and what it does; returns the end */
{
    enum { D = 30 };
    const int y = FOOT_Y - 22;
    fill(x, y, D, D, D / 2, WHITE, .92f);
    if (sign[0] == '|' || sign[0] == '-') {
        const int v = sign[0] == '|', cx = x + D / 2, cy = y + D / 2;
        arrow(cx - (v ? 0 : 10), cy - (v ? 10 : 0), v ? 0 : -1, v ? -1 : 0, 5, NIGHT, 1);
        arrow(cx + (v ? 0 : 10), cy + (v ? 10 : 0), v ? 0 : 1, v ? 1 : 0, 5, NIGHT, 1);
    } else if (sign[0] == '+') {
        fill(x + 8, y + 13, 14, 4, 1, NIGHT, 1);
        fill(x + 13, y + 8, 4, 14, 1, NIGHT, 1);
    } else text_center(&font_bold, x + D / 2, y + 25, sign, NIGHT, 1);
    if (!what) return x + D + 5;   /* the next key belongs to the same words */
    return text(&font_small, x + D + 9, FOOT_Y, what, SOFT, 1) + 30;
}

static void setting(const hz_ui_row *r, int y, int on, float pulse)
{
    const int base = y + 33, mid = VALUE_X + VALUE_W / 2;
    if (on) {
        box(MAIN_X + 12, y + 1, MAIN_W - 24, ROW_H - 2, 9, (paint){tone(RGB(40, 130, 225)), tone(RGB(30, 80, 170)), .62f, .34f, 0, 0});
        frame(MAIN_X + 12, y + 1, MAIN_W - 24, ROW_H - 2, 9, s_accent, .45f + .35f * pulse);
        fill(MAIN_X + 12, y + 9, 5, ROW_H - 18, 2, s_accent, 1);
    } else fill(MAIN_X + 30, y + ROW_H - 1, MAIN_W - 60, 1, 0, tone(RGB(120, 150, 210)), .13f);
    text(on ? &font_bold : &font_body, MAIN_X + 34, base, r->label, on ? WHITE : SOFT, 1);
    const face *f = on ? &font_bold : &font_body;
    text_center(f, mid, on && r->count > 1 ? base - 4 : base, r->value, on ? WHITE : tone(RGB(150, 208, 246)), 1);
    arrow(VALUE_X + 6, y + ROW_H / 2, -1, 0, 7, on ? s_accent : DIM, on ? 1 : .5f);
    arrow(VALUE_X + VALUE_W - 6, y + ROW_H / 2, 1, 0, 7, on ? s_accent : DIM, on ? 1 : .5f);
    if (on && r->count > 1)   /* how many choices there are, and which one this is */
        for (int i = 0; i < r->count; ++i)
            fill(mid - r->count * 7 + i * 14 + 1, y + ROW_H - 11, 12, 4, 2, i == r->pick ? s_accent : WHITE, i == r->pick ? 1 : .25f);
}

/* What the picture mode is, under the rows: its name, its facts in two columns and what it is best for. */
static void about(const hz_ui_about *a, int y)
{
    enum { X = MAIN_X + 22, WIDTH = MAIN_W - 44, HALF = WIDTH / 2, HEAD = 40, FOOT = 40 };
    const int bottom = HINT_Y - 26, rows = (a->count + 1) / 2, room = rows ? (bottom - y - HEAD - FOOT) / rows : 0, step = room > 34 ? 34 : room;
    if (step < 24) return;
    const int high = HEAD + rows * step + FOOT;
    fill(X, y, WIDTH, high, 10, tone(RGB(30, 60, 130)), .34f);
    frame(X, y, WIDTH, high, 10, s_accent, .30f);
    fill(X, y + 12, 4, 22, 2, s_accent, 1);
    text(&font_bold, X + 16, y + 33, a->title, WHITE, 1);
    for (int i = 0; i < a->count; ++i) {
        const int x = X + 16 + i % 2 * (HALF - 6), base = y + HEAD + i / 2 * step + step / 2 + 9;
        text(&font_small, x, base, a->fact[i].name, tone(RGB(140, 168, 216)), 1);
        text(&font_small, x + a->indent, base, a->fact[i].value, WHITE, 1);
    }
    text(&font_small, X + 16, y + high - 13, a->best, s_accent, 1);
}

static void small_button(int y, const char *what, int on, float pulse)
{
    if (on) {
        fill(RAIL_X, y, RAIL_W, SMALL_H, 14, tone(RGB(36, 112, 204)), .75f);
        frame(RAIL_X, y, RAIL_W, SMALL_H, 14, s_accent, .6f + .4f * pulse);
    }
    text_center(on ? &font_bold : &font_body, RAIL_X + RAIL_W / 2, y + 36, what, on ? WHITE : SOFT, 1);
}

static void start_button(const hz_ui_view *v, float pulse)
{
    const int on = v->action == HZ_UI_START, y = START_Y, mid = RAIL_X + RAIL_W / 2;
    if (on)   /* light around it */
        for (int i = 1; i <= 7; ++i) frame(RAIL_X - i, y - i, RAIL_W + 2 * i, START_H + 2 * i, (float)(14 + i), YELLOW, (.34f + .22f * pulse) * (float)(8 - i) / 8);
    box(RAIL_X, y, RAIL_W, START_H, 14, on ? (paint){RGB(255, 226, 116), RGB(255, 172, 44), 1, 1, 1, 0}
                                          : (paint){RGB(74, 62, 40), RGB(48, 38, 30), .95f, .95f, 1, 0});
    if (!on) frame(RAIL_X, y, RAIL_W, START_H, 14, YELLOW, .7f);
    const uint32_t ink = on ? RGB(34, 20, 4) : YELLOW;
    text_center(&font_bold, mid, y + (v->left > 0 ? 45 : 61), hz_t("INICIAR O JOGO"), ink, 1);
    if (v->left > 0) {
        char line_[80];
        snprintf(line_, sizeof line_, hz_t("começa sozinho em %d s"), v->left > 999 ? 999 : v->left);
        text_center(&font_small, mid, y + 72, line_, ink, 1);
        fill(RAIL_X + 22, y + 85, RAIL_W - 44, 6, 3, ink, .22f);
        const int w = (int)((float)(RAIL_W - 44) * clamp01(v->left_part));
        if (w > 6) fill(RAIL_X + 22, y + 85, w, 6, 3, ink, 1);
    }
}

void hz_ui_draw(uint32_t *pixels, uint32_t stride, const hz_ui_view *v)
{
    if (!s_memory) return;
    s_px = pixels; s_stride = stride;
    storm(&s_panels, v->ms, 0, 0);
    const float pulse = .5f + .5f * sinf((float)v->ms * .0045f);

    int x = text(&font_title, RAIL_X, 70, "inFAMOUS 2", WHITE, 1);
    fill(x + 18, 40, 3, 32, 1, s_accent, 1);
    text(&font_body, x + 34, 66, "Switch 2", s_accent, 1);
    char version[48];
    snprintf(version, sizeof version, "%s %s", hz_t("versão"), v->version);
    const int vw = text_width(&font_small, version);
    fill(W - 44 - vw - 32, 38, vw + 32, 36, 18, NIGHT, .72f);
    frame(W - 44 - vw - 32, 38, vw + 32, 36, 18, s_accent, .5f);
    text(&font_small, W - 44 - vw - 16, 64, version, WHITE, 1);

    for (int i = 0; i < HZ_UI_TABS; ++i) {
        const int y = TOP + i * (TAB_H + 10), here = i == v->tab, on = here && v->row >= 0;
        if (here) box(RAIL_X, y, RAIL_W, TAB_H, 14, (paint){tone(RGB(36, 118, 214)), tone(RGB(24, 60, 140)), on ? .85f : .32f, on ? .55f : .14f, 0, 0});
        if (here) fill(RAIL_X, y + 12, 5, TAB_H - 24, 2, s_accent, 1);
        section_icon(i, RAIL_X + 38, y + TAB_H / 2, here ? s_accent : DIM);
        text(&font_bold, RAIL_X + 66, y + 38, v->tabs[i] ? v->tabs[i] : "", here ? WHITE : SOFT, 1);
        if (here) arrow(RAIL_X + RAIL_W - 20, y + TAB_H / 2, 1, 0, 6, s_accent, on ? 1 : .6f);
    }
    start_button(v, pulse);
    small_button(RESET_Y, hz_t("Restaurar o padrão"), v->action == HZ_UI_RESET, pulse);
    small_button(QUIT_Y, hz_t("Sair para o hbmenu"), v->action == HZ_UI_QUIT, pulse);

    text(&font_bold, MAIN_X + 34, TOP + 42, v->tabs[v->tab] ? v->tabs[v->tab] : "", s_accent, 1);
    box(MAIN_X + 34, TOP + 54, MAIN_W - 68, 2, 0, (paint){s_accent, tone(RGB(70, 90, 200)), .9f, 0, 0, 0});
    for (int i = 0; i < v->nrows; ++i) setting(&v->rows[i], ROW_Y + i * ROW_H, i == v->row, pulse);
    if (v->total > v->nrows && v->nrows > 0) {   /* there is more: where in the section this is */
        const int full = v->nrows * ROW_H - 8, h = full * v->nrows / v->total;
        fill(MAIN_X + MAIN_W - 9, ROW_Y + 4, 5, full, 2.5f, WHITE, .16f);
        fill(MAIN_X + MAIN_W - 9, ROW_Y + 4 + full * v->top / v->total, 5, h, 2.5f, s_accent, 1);
    }

    if (v->about.title) about(&v->about, ROW_Y + v->nrows * ROW_H + 14);

    const uint32_t mark = v->notice ? YELLOW : s_accent;
    fill(MAIN_X + 22, HINT_Y + 17, 28, 28, 14, mark, 1);
    fill(MAIN_X + 34, HINT_Y + 28, 4, 11, 1, NIGHT, 1);
    fill(MAIN_X + 34, HINT_Y + 22, 4, 4, 2, NIGHT, 1);
    text(&font_small, MAIN_X + 66, HINT_Y + 39, v->hint ? v->hint : "", v->notice ? YELLOW : WHITE, 1);

    x = key_sign(RAIL_X, "|", hz_t("Escolher"));
    x = key_sign(x, "-", hz_t("Mudar"));
    x = key_sign(x, "A", hz_t("Confirmar"));
    x = key_sign(x, "L", NULL);
    x = key_sign(x, "R", hz_t("Abas"));
    key_sign(x, "+", hz_t("Iniciar"));
    if (v->left > 0) {
        const char *const stay = hz_t("Toque ou aperte um botão para ficar aqui");
        text(&font_small, W - 44 - text_width(&font_small, stay), FOOT_Y, stay, YELLOW, 1);
    }
}

#include "hz_ui_crash.inc"

/* ---- the loading picture ------------------------------------------------------------------------------------------- */
static float lump(float a, float b, float soft_)   /* two distances as one body, without a crease between them */
{
    const float h = clamp01(.5f + .5f * (b - a) / soft_);
    return b + (a - b) * h - soft_ * h * (1 - h);
}
static void spark(float ax, float ay, float bx, float by, float wild, unsigned seed, uint32_t c, float a)   /* a small bolt, another one for each seed */
{
    float x = ax, y = ay;
    s_seed = seed * 7919 + 17;
    const float dx = bx - ax, dy = by - ay, length = sqrtf(dx * dx + dy * dy) + 1;
    const int steps = 4 + (int)(length / 22);
    for (int i = 1; i <= steps; ++i) {
        const float t = (float)i / (float)steps, off = i == steps ? 0 : (rnd() - .5f) * 2 * wild;
        const float nx = ax + dx * t - dy / length * off, ny = ay + dy * t + dx / length * off;
        line(x, y, nx, ny, 9, c, a * .25f);
        line(x, y, nx, ny, 3, mix(c, WHITE, 190), a);
        x = nx; y = ny;
    }
}
/* The menu goes: what is far from the start button first, the button last. In ms after the first bolt. */
enum { LEFT_FROM = 40, LEFT_TIME = 200, LEFT_NEAR = 250, LEFT_END = LEFT_FROM + LEFT_NEAR + LEFT_TIME };
void hz_ui_hold(const uint32_t *pixels, uint32_t stride)
{
    if (!s_left) s_left = malloc((size_t)W * H * sizeof *s_left);   /* none: the menu is gone at once */
    if (s_left) for (int y = 0; y < H; ++y) memcpy(s_left + y * W, pixels + (size_t)y * stride, W * sizeof *s_left);
}
__attribute__((optimize("O3"))) static void left_row(uint32_t *restrict to, const uint32_t *restrict left, const int *restrict across, int row)
{
    for (int x = 0; x < W; ++x) {
        int t = row - across[x];
        t = t < 0 ? 0 : t > 256 ? 256 : t;
        to[x] = mix(to[x], left[x], (unsigned)t);
    }
}
static void menu_left(unsigned since)
{
    if (!s_left) return;
    if (since >= LEFT_END) { free(s_left); s_left = NULL; return; }
    int across[W];
    const float scale = 256.0f / LEFT_TIME;
    for (int x = 0; x < W; ++x) { const float d = ((float)x - (RAIL_X + RAIL_W / 2)) / 1050; across[x] = (int)(LEFT_NEAR * scale * d * d); }
    for (int y = 0; y < H; ++y) {
        const float d = ((float)y - (START_Y + START_H / 2)) / 620;
        left_row(s_px + (size_t)y * s_stride, s_left + y * W, across, (int)(((float)LEFT_END - (float)since) * scale - LEFT_NEAR * scale * d * d));
    }
}
/* The bolts of the start. Each is thin and short; the sky swells once, a little, for all of them. */
static void volley(unsigned since)
{
    if (since >= HZ_STORM_VOLLEY_MS) return;
    const float t = (float)since, swell = clamp01(t / 90) * clamp01((HZ_STORM_VOLLEY_MS - t) / 380);
    uint32_t gain[W], color[256];
    for (int x = 0; x < W; ++x) { const float d = ((float)x - 420) / 420; gain[x] = (uint32_t)(256 * .03f * swell * (.25f + .75f / (1 + d * d)) * (1 - .3f * s_mood)); }
    const uint32_t sky = mix(RGB(118, 142, 214), RGB(214, 50, 38), (unsigned)(s_mood * 256));
    for (int y = 0; y < H; ++y) light_row(s_px + (size_t)y * s_stride, s_open.cloud + y * W, gain, sky);

    const float charge = clamp01(t / 110) * clamp01((LEFT_END + 40 - t) / 240);   /* the button takes it all in */
    const uint32_t hot = mix(RGB(255, 246, 206), RGB(255, 214, 170), (unsigned)(s_mood * 256)), around = mix(CYAN, RGB(255, 96, 60), (unsigned)(s_mood * 256));
    for (int i = 1; i <= 16; ++i) frame(RAIL_X - i, START_Y - i, RAIL_W + 2 * i, START_H + 2 * i, (float)(14 + i), around, .5f * charge * (float)((17 - i) * (17 - i)) / 256);
    fill(RAIL_X, START_Y, RAIL_W, START_H, 14, RGB(255, 172, 44), .6f * charge);
    fill(RAIL_X, START_Y, RAIL_W, START_H, 14, hot, .16f * charge);
    frame(RAIL_X, START_Y, RAIL_W, START_H, 14, WHITE, charge);

    bolt_colors(color);
    for (unsigned i = 0; i < 128; ++i) color[i] = mix(0, color[i], i * 2);   /* less of a haze around them than the storm's have */
    for (int i = 0; i < HZ_STORM_VOLLEY; ++i) {
        const float age = t - (float)hz_storm_volley_at[i];
        if (age < 0 || age >= 180) continue;
        const float light = age < 45 ? 1 : (180 - age) * (180 - age) / (135 * 135);
        const bolt *b = &s_bolts[HZ_STORM_BOLTS + i];
        const unsigned power = (unsigned)(light * 256);
        const int down = (int)((float)b->h * clamp01((age + 18) / 45));   /* it comes down, in two or three pictures */
        for (int j = 0; j < down && j < b->h; ++j) {
            uint32_t *px = s_px + (size_t)(b->y + j) * s_stride + b->x;
            const unsigned char *g = b->light + j * b->w;
            for (int k = b->span[j][0]; k < b->span[j][1]; ++k) px[k] = add(px[k], color[g[k] * power >> 8], 256);
        }
        if (age < 27) continue;
        const float hx = s_volley[i].x1, hy = s_volley[i].y1, far = 34 + age * .42f;
        const unsigned seed = (unsigned)(i * 31) + since / 45 * 7;
        for (int k = 0; k < 4; ++k) {   /* sparks off the button: up and to the sides, some along it */
            const float turn = -2.95f + .93f * (float)k + .5f * sinf((float)seed + (float)k * 2.1f), reach = far * (.75f + .35f * sinf((float)(k * 5 + i)));
            spark(hx, hy, hx + cosf(turn) * reach * 1.25f, hy + sinf(turn) * reach, 9, seed + (unsigned)k, k & 1 ? YELLOW : around, light * .95f);
        }
        for (int r = 5; r > 0; --r) fill((int)hx - r * 5, (int)hy - r * 5, r * 10, r * 10, (float)(r * 5), WHITE, .22f * light);
    }
}
/* The little cloud that charges the bar: puffs, two stubby arms and a spark for a tail. */
static void cloudling(float cx, float cy, unsigned ms, float *hand_x, float *hand_y)
{
    static const struct { float x, y, r; } puff[] = {{-31, 7, 21}, {-12, -13, 25}, {17, -9, 23}, {33, 9, 19}, {0, 10, 27}};
    const float K = 1.4f;   /* its size; the numbers below are for 1 */
    const float beat = sinf((float)ms * .0052f), push = .5f + .5f * sinf((float)ms * .021f);
    const int blink = ms % 2300 < 130;
    cy += 4 * beat;
    const float wide = 1 + .025f * beat, high = 1 - .025f * beat;   /* it breathes */
    const float ax = 57 + 3 * push, ay = 4 - 4 * push;             /* the arm that throws the sparks */
    *hand_x = cx + K * (ax + 5); *hand_y = cy + K * ay;
    const float wag = 3 * sinf((float)ms * .009f);                  /* the tail, behind it */
    const float tail[4][2] = {{-44, 12}, {-60, 4 + wag * .4f}, {-57, 15 + wag * .7f}, {-75, 6 + wag}};
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < 3; ++i) line(cx + K * tail[i][0], cy + K * tail[i][1], cx + K * tail[i + 1][0], cy + K * tail[i + 1][1], pass ? 5 : 11, pass ? mix(s_accent, WHITE, 150) : tone(RGB(40, 66, 140)), 1);
    const unsigned bad = (unsigned)(s_mood * 256);
    const uint32_t top = mix(RGB(236, 244, 255), RGB(255, 206, 172), bad), low = mix(RGB(126, 166, 236), RGB(214, 66, 40), bad), edge = tone(RGB(40, 66, 140));
    for (int y = -64; y < 64; ++y)
        for (int x = -95; x < 106; ++x) {
            const float px = ((float)x + .5f) / (K * wide), py = ((float)y + .5f) / (K * high);
            float d = 1000;
            for (int i = 0; i < 5; ++i) { const float u = px - puff[i].x, v = py - puff[i].y; d = lump(d, sqrtf(u * u + v * v) - puff[i].r, 7); }
            d = fmaxf(d, py - 31);   /* it sits flat */
            d = lump(d, segment(px, py, 40, 9, ax, ay) - 7, 4);
            d = lump(d, segment(px, py, -38, 14, -50, 22 - 3 * push) - 6.5f, 4);
            d *= K;
            if (d > 1) continue;
            const float shine = clamp01((py + 40) / 72);
            blend((int)cx + x, (int)cy + y, mix(mix(top, low, (unsigned)(shine * shine * 256)), edge, (unsigned)(clamp01(d + 3.6f) * 256)), clamp01(.5f - d));
        }
    line(cx - 6, cy - K * 36, cx + 3, cy - K * 44, 4, edge, 1);   /* a wisp on its head */
    line(cx + 3, cy - K * 44, cx + 13, cy - K * 42, 4, edge, 1);
    line(cx + 13, cy - K * 42, cx + 11, cy - K * 38, 3.4f, edge, 1);
    const uint32_t ink = tone(RGB(24, 34, 84));
    for (int side = -1; side < 2; side += 2) {
        const float ex = cx + K * (5 + (float)side * 13), ey = cy - K;
        if (blink) line(ex - 6, ey, ex + 6, ey, 3.4f, ink, 1);
        else {
            fill((int)ex - 6, (int)ey - 6, 13, 13, 6.5f, ink, 1);
            fill((int)ex, (int)ey - 5, 5, 5, 2.5f, WHITE, 1);
        }
    }
    for (int i = -4; i < 4; ++i) {   /* a smile */
        const float a = (float)i, b = a + 1;
        line(cx + K * (5 + a * 1.7f), cy + K * (14 - a * a * .32f), cx + K * (5 + b * 1.7f), cy + K * (14 - b * b * .32f), 3.4f, ink, 1);
    }
}

int hz_ui_loading(uint32_t *pixels, uint32_t stride, const hz_ui_boot *v)
{
    enum { BAR_X = 344, BAR_Y = 620, BAR_W = 780, BAR_H = 30 };
    if (!s_memory) return 0;
    s_px = pixels; s_stride = stride;
    const float here = clamp01(((float)v->since - 300) / 220);
    storm(&s_open, v->ms, v->ms - v->since + HZ_STORM_VOLLEY_MS + 340, 0);   /* no other strike beside the volley */
    for (int y = 520; y < H; ++y) {   /* quieter behind the bar */
        const unsigned dark = (unsigned)(150 * clamp01((float)(y - 520) / 80) * here);
        uint32_t *px = s_px + (size_t)y * s_stride;
        const uint32_t night = tone(NIGHT);
        for (int x = 0; x < W; ++x) px[x] = mix(px[x], night, dark);
    }
    if (here > 0) {
        const float part = clamp01(v->part);
        const int full = (int)((float)(BAR_W - 8) * part), frame_no = (int)(v->ms / 70);
        const uint32_t deep = tone(RGB(30, 96, 232));
        fill(BAR_X, BAR_Y, BAR_W, BAR_H, BAR_H / 2, tone(RGB(8, 12, 30)), .85f * here);
        frame(BAR_X, BAR_Y, BAR_W, BAR_H, BAR_H / 2, s_accent, .75f * here);
        if (full >= BAR_H - 8) {
            const int x = BAR_X + 4, y = BAR_Y + 4, h = BAR_H - 8;
            box(x, y, full, h, (float)h / 2, (paint){deep, s_accent, here, here, 0, 0});
            const float end = (float)(x + full) - (float)h / 2, mid = (float)y + (float)h / 2;
            spark((float)x + 6, mid, end, mid, 6, (unsigned)frame_no, s_accent, .8f * here);
            for (int i = 6; i > 0; --i) fill((int)end - i * 3, (int)mid - i * 3, i * 6, i * 6, (float)(i * 3), mix(s_accent, WHITE, (unsigned)(256 - i * 30)), .16f * here);   /* its bright end */
        }
        float hx, hy;   /* it comes up from below */
        cloudling(212, 618 + 130 * (1 - here) * (1 - here), v->ms, &hx, &hy);
        if (here >= 1) {
            spark(hx, hy, BAR_X + 10, BAR_Y + BAR_H / 2, 9, (unsigned)frame_no + 500, s_accent, 1);
            if (frame_no % 3) spark(hx, hy, BAR_X + 26, BAR_Y + (frame_no % 2 ? 4 : BAR_H - 4), 12, (unsigned)frame_no + 900, s_accent, .6f);
        }
        text(&font_bold, BAR_X + 14, BAR_Y - 16, hz_t("CARREGANDO"), WHITE, here);
        if (v->note) text(&font_small, BAR_X + 14, BAR_Y + BAR_H + 30, v->note, YELLOW, here);
    }
    menu_left(v->since);
    volley(v->since);
    return 1;
}
