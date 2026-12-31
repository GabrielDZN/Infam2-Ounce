/* The start menu's picture (hz_ui.h): a night city under a storm, drawn by code. */
#include <hz_ui.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned short letter, offset; unsigned char w, h; signed char left, top; unsigned char advance; } glyph;
typedef struct { const unsigned char *bits; const glyph *glyphs; int count; } face;
#include "hz_ui_font.inc"

enum { W = HZ_UI_W, H = HZ_UI_H };
#define RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16)
#define WHITE  RGB(240, 246, 255)
#define SOFT   RGB(176, 190, 216)
#define DIM    RGB(118, 134, 168)
#define CYAN   RGB(84, 214, 255)
#define YELLOW RGB(255, 212, 84)
#define NIGHT  RGB(9, 13, 30)

static uint32_t *s_back;        /* the background with the panels on it */
static unsigned char *s_glow;   /* the lightning's light, added on top */
static uint32_t *s_px;
static uint32_t s_stride;

/* ---- pixels ---------------------------------------------------------------------------------------------------- */
static uint32_t mix(uint32_t a, uint32_t b, unsigned t)   /* t = 0..256 */
{
    const uint32_t rb = ((a & 0xFF00FF) * (256 - t) + (b & 0xFF00FF) * t) >> 8 & 0xFF00FF;
    const uint32_t g = ((a & 0x00FF00) * (256 - t) + (b & 0x00FF00) * t) >> 8 & 0x00FF00;
    return rb | g;
}
static uint32_t add(uint32_t a, uint32_t b, unsigned t)
{
    unsigned r = (a & 255) + ((b & 255) * t >> 8), g = (a >> 8 & 255) + ((b >> 8 & 255) * t >> 8), u = (a >> 16 & 255) + ((b >> 16 & 255) * t >> 8);
    return RGB(r > 255 ? 255 : r, g > 255 ? 255 : g, u > 255 ? 255 : u);
}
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
static const glyph *find(const face *f, unsigned c)
{
    for (int i = 0; i < f->count; ++i) if (f->glyphs[i].letter == c) return &f->glyphs[i];
    return c == '?' ? NULL : find(f, '?');
}
static int text_width(const face *f, const char *s)
{
    int w = 0;
    while (*s) { const glyph *g = find(f, next_letter(&s)); if (g) w += g->advance; }
    return w;
}
static int text(const face *f, int x, int y, const char *s, uint32_t c, float a)   /* y = the base line; returns the end */
{
    while (*s) {
        const glyph *g = find(f, next_letter(&s));
        if (!g) continue;
        const int row = (g->w + 1) / 2;
        for (int j = 0; j < g->h; ++j)
            for (int i = 0; i < g->w; ++i) {
                const unsigned b = f->bits[g->offset + j * row + i / 2];
                const unsigned v = i & 1 ? b & 15 : b >> 4;
                if (v) blend(x + g->left + i, y + g->top + j, c, a * (float)v / 15);
            }
        x += g->advance;
    }
    return x;
}
static void text_center(const face *f, int x, int y, const char *s, uint32_t c, float a) { text(f, x - text_width(f, s) / 2, y, s, c, a); }

void hz_ui_plain(char *out, size_t size, const char *utf8)
{
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   /* U+00C0..U+00FF */
    size_t n = 0;
    while (*utf8 && n + 1 < size) {
        const unsigned c = next_letter(&utf8);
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

static void glow_line(float ax, float ay, float bx, float by, float power)
{
    enum { R = 60 };
    const int x0 = (int)fminf(ax, bx) - R, x1 = (int)fmaxf(ax, bx) + R, y0 = (int)fminf(ay, by) - R, y1 = (int)fmaxf(ay, by) + R;
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < H; ++y)
        for (int x = x0 < 0 ? 0 : x0; x < x1 && x < W; ++x) {
            const float d = segment((float)x + .5f, (float)y + .5f, ax, ay, bx, by);
            if (d >= R) continue;
            const float edge = 1 - d / R, v = power * (clamp01(1.7f * power + .4f - d) + .34f * edge * edge / (1 + d * .13f));
            unsigned char *g = &s_glow[y * W + x];
            const unsigned lit = (unsigned)(clamp01(v) * 255);
            if (lit > *g) *g = (unsigned char)lit;
        }
}
static void bolt(float ax, float ay, float bx, float by, float power, int depth)
{
    float x = ax, y = ay;
    const int steps = depth ? 9 : 17;
    for (int i = 1; i <= steps; ++i) {
        const float t = (float)i / (float)steps, wild = i == steps ? 0 : depth ? 17 : 26;
        const float nx = ax + (bx - ax) * t + (rnd() - .5f) * 2 * wild, ny = ay + (by - ay) * t + (rnd() - .5f) * wild * .6f;
        glow_line(x, y, nx, ny, power * (1 - .35f * t));
        if (!depth && i > 2 && i < steps - 1 && rnd() < .42f)
            bolt(nx, ny, nx + (rnd() - .62f) * 300, ny + 50 + rnd() * 110, power * .5f, 1);
        x = nx; y = ny;
    }
}

static void city(int base, int low, int high, int wide, uint32_t wall, float lit)
{
    for (int x = -20; x < W;) {
        const int w = wide / 2 + (int)(rnd() * (float)wide), h = low + (int)(rnd() * rnd() * (float)(high - low)), top = base - h;
        fill(x, top, w, H - top, 0, wall, 1);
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
    for (int j = y; j < y + h; ++j) for (int i = x; i < x + w; ++i) s_glow[j * W + i] = (unsigned char)(s_glow[j * W + i] * 2 / 16);
    box(x, y, w, h, 14, (paint){RGB(14, 20, 46), NIGHT, .86f, .93f, 1, 0});
    box(x, y, w, h, 14, (paint){RGB(110, 170, 240), RGB(70, 90, 160), .5f, .16f, 1, 1.5f});
}

enum { RAIL_X = 44, RAIL_W = 286, MAIN_X = 354, MAIN_W = 882, TOP = 112, TAB_H = 58, ROW_Y = 176, ROW_H = 48,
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

int hz_ui_open(void)
{
    s_back = malloc((size_t)W * H * sizeof *s_back);
    s_glow = calloc((size_t)W * H, 1);
    if (!s_back || !s_glow) { hz_ui_close(); return 0; }
    s_px = s_back; s_stride = W; s_seed = 20;
    for (int y = 0; y < H; ++y) {
        static const struct { float at; unsigned char r, g, b; } sky[] = {{0, 6, 9, 24}, {.42f, 17, 24, 62}, {.72f, 52, 38, 98}, {.86f, 98, 54, 108}, {1.01f, 60, 34, 80}};
        const float t = (float)y / H;
        int k = 0;
        while (t >= sky[k + 1].at) ++k;
        const float f = (t - sky[k].at) / (sky[k + 1].at - sky[k].at);
#define PART(c) ((float)sky[k].c + f * (float)(sky[k + 1].c - sky[k].c))
        const float r = PART(r), g = PART(g), b = PART(b);
#undef PART
        for (int x = 0; x < W; ++x) {   /* noise under one step, so that the gradient shows no bands */
            const float cloud = .5f + .5f * sinf((float)x * .006f + 2.1f * sinf((float)y * .017f)) * cosf((float)y * .023f + (float)x * .0021f);
            const float shade = .82f + .3f * cloud, n = rnd();
            s_back[y * W + x] = RGB((int)(r * shade + n), (int)(g * shade + n), (int)(b * shade + n));
        }
    }
    city(560, 60, 250, 90, RGB(24, 26, 62), .10f);
    city(650, 60, 260, 74, RGB(13, 16, 40), .20f);
    city(716, 30, 120, 60, RGB(6, 8, 22), .26f);
    bolt(985, -10, 1130, 470, 1, 0);
    bolt(640, -10, 500, 330, .55f, 1);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {   /* the header and the foot stay quiet enough to read */
        const float d = y < 100 ? .25f * (1 - (float)x / W) : y > 640 ? .62f : 0;
        if (d > 0) s_back[y * W + x] = mix(s_back[y * W + x], NIGHT, (unsigned)(d * 256));
    }
    panel(MAIN_X, TOP, MAIN_W, HINT_Y - 14 - TOP);
    panel(MAIN_X, HINT_Y, MAIN_W, HINT_H);
    for (int i = 0; i < HZ_UI_TABS; ++i) panel(RAIL_X, TOP + i * (TAB_H + 10), RAIL_W, TAB_H);
    panel(RAIL_X, RESET_Y, RAIL_W, SMALL_H);
    panel(RAIL_X, QUIT_Y, RAIL_W, SMALL_H);
    return 1;
}
void hz_ui_close(void)
{
    free(s_back); free(s_glow);
    s_back = NULL; s_glow = NULL; s_px = NULL;
}

/* ---- the screen ---------------------------------------------------------------------------------------------------- */
static void lightning(unsigned ms)   /* a faint bolt that always stands there, and a double flash every 7 s */
{
    const unsigned t = ms % 7000;
    float k = .34f + .05f * sinf((float)ms * .0021f);
    if (t >= 5200 && t < 5290) k = 1;
    else if (t >= 5360 && t < 5900) k += .66f * (1 - (float)(t - 5360) / 540);
    const unsigned power = (unsigned)(k * 256);
    for (int y = 0; y < H; ++y) {
        uint32_t *px = s_px + (size_t)y * s_stride;
        const unsigned char *g = s_glow + y * W;
        for (int x = 0; x < W; ++x) if (g[x]) px[x] = add(px[x], RGB(170, 205, 255), g[x] * power >> 8);
    }
}

static void section_icon(int tab, int x, int y, uint32_t c)   /* centred on x, y */
{
    if (tab == 0) {          /* a play sign */
        for (int i = 0; i < 16; ++i) line((float)(x - 6 + i), (float)y - (float)(16 - i) * .6f, (float)(x - 6 + i), (float)y + (float)(16 - i) * .6f, 1, c, 1);
    } else if (tab == 1) {   /* a spark */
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
        box(MAIN_X + 12, y + 1, MAIN_W - 24, ROW_H - 2, 9, (paint){RGB(40, 130, 225), RGB(30, 80, 170), .62f, .34f, 0, 0});
        frame(MAIN_X + 12, y + 1, MAIN_W - 24, ROW_H - 2, 9, CYAN, .45f + .35f * pulse);
        fill(MAIN_X + 12, y + 9, 5, ROW_H - 18, 2, CYAN, 1);
    } else fill(MAIN_X + 30, y + ROW_H - 1, MAIN_W - 60, 1, 0, RGB(120, 150, 210), .13f);
    text(on ? &font_bold : &font_body, MAIN_X + 34, base, r->label, on ? WHITE : SOFT, 1);
    const face *f = on ? &font_bold : &font_body;
    text_center(f, mid, on && r->count > 1 ? base - 4 : base, r->value, on ? WHITE : RGB(150, 208, 246), 1);
    arrow(VALUE_X + 6, y + ROW_H / 2, -1, 0, 7, on ? CYAN : DIM, on ? 1 : .5f);
    arrow(VALUE_X + VALUE_W - 6, y + ROW_H / 2, 1, 0, 7, on ? CYAN : DIM, on ? 1 : .5f);
    if (on && r->count > 1)   /* how many choices there are, and which one this is */
        for (int i = 0; i < r->count; ++i)
            fill(mid - r->count * 7 + i * 14 + 1, y + ROW_H - 11, 12, 4, 2, i == r->pick ? CYAN : WHITE, i == r->pick ? 1 : .25f);
}

static void small_button(int y, const char *what, int on, float pulse)
{
    if (on) {
        fill(RAIL_X, y, RAIL_W, SMALL_H, 14, RGB(36, 112, 204), .75f);
        frame(RAIL_X, y, RAIL_W, SMALL_H, 14, CYAN, .6f + .4f * pulse);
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
    text_center(&font_bold, mid, y + (v->left > 0 ? 45 : 61), "INICIAR O JOGO", ink, 1);
    if (v->left > 0) {
        char line_[40] = "começa sozinho em ";
        size_t n = strlen(line_);
        const int s = v->left > 999 ? 999 : v->left;
        if (s >= 100) line_[n++] = (char)('0' + s / 100);
        if (s >= 10) line_[n++] = (char)('0' + s / 10 % 10);
        line_[n++] = (char)('0' + s % 10);
        memcpy(line_ + n, " s", 3);
        text_center(&font_small, mid, y + 72, line_, ink, 1);
        fill(RAIL_X + 22, y + 85, RAIL_W - 44, 6, 3, ink, .22f);
        const int w = (int)((float)(RAIL_W - 44) * clamp01(v->left_part));
        if (w > 6) fill(RAIL_X + 22, y + 85, w, 6, 3, ink, 1);
    }
}

void hz_ui_draw(uint32_t *pixels, uint32_t stride, const hz_ui_view *v)
{
    if (!s_back) return;
    s_px = pixels; s_stride = stride;
    for (int y = 0; y < H; ++y) memcpy(pixels + (size_t)y * stride, s_back + y * W, W * sizeof *pixels);
    lightning(v->ms);
    const float pulse = .5f + .5f * sinf((float)v->ms * .0045f);

    int x = text(&font_title, RAIL_X, 70, "inFAMOUS 2", WHITE, 1);
    fill(x + 18, 40, 3, 32, 1, CYAN, 1);
    text(&font_body, x + 34, 66, "Switch 2", CYAN, 1);
    char version[40] = "versão ";
    strncat(version, v->version, sizeof version - strlen(version) - 1);
    const int vw = text_width(&font_small, version);
    fill(W - 44 - vw - 32, 38, vw + 32, 36, 18, NIGHT, .72f);
    frame(W - 44 - vw - 32, 38, vw + 32, 36, 18, CYAN, .5f);
    text(&font_small, W - 44 - vw - 16, 64, version, WHITE, 1);

    for (int i = 0; i < HZ_UI_TABS; ++i) {
        const int y = TOP + i * (TAB_H + 10), here = i == v->tab, on = here && v->row >= 0;
        if (here) box(RAIL_X, y, RAIL_W, TAB_H, 14, (paint){RGB(36, 118, 214), RGB(24, 60, 140), on ? .85f : .32f, on ? .55f : .14f, 0, 0});
        if (here) fill(RAIL_X, y + 12, 5, TAB_H - 24, 2, CYAN, 1);
        section_icon(i, RAIL_X + 38, y + TAB_H / 2, here ? CYAN : DIM);
        text(&font_bold, RAIL_X + 66, y + 38, v->tabs[i] ? v->tabs[i] : "", here ? WHITE : SOFT, 1);
        if (here) arrow(RAIL_X + RAIL_W - 20, y + TAB_H / 2, 1, 0, 6, CYAN, on ? 1 : .6f);
    }
    start_button(v, pulse);
    small_button(RESET_Y, "Restaurar o padrão", v->action == HZ_UI_RESET, pulse);
    small_button(QUIT_Y, "Sair para o hbmenu", v->action == HZ_UI_QUIT, pulse);

    text(&font_bold, MAIN_X + 34, TOP + 42, v->tabs[v->tab] ? v->tabs[v->tab] : "", CYAN, 1);
    box(MAIN_X + 34, TOP + 54, MAIN_W - 68, 2, 0, (paint){CYAN, RGB(70, 90, 200), .9f, 0, 0, 0});
    for (int i = 0; i < v->nrows; ++i) setting(&v->rows[i], ROW_Y + i * ROW_H, i == v->row, pulse);

    const uint32_t mark = v->notice ? YELLOW : CYAN;
    fill(MAIN_X + 22, HINT_Y + 17, 28, 28, 14, mark, 1);
    fill(MAIN_X + 34, HINT_Y + 28, 4, 11, 1, NIGHT, 1);
    fill(MAIN_X + 34, HINT_Y + 22, 4, 4, 2, NIGHT, 1);
    text(&font_small, MAIN_X + 66, HINT_Y + 39, v->hint ? v->hint : "", v->notice ? YELLOW : WHITE, 1);

    x = key_sign(RAIL_X, "|", "Escolher");
    x = key_sign(x, "-", "Mudar");
    x = key_sign(x, "A", "Confirmar");
    x = key_sign(x, "L", NULL);
    x = key_sign(x, "R", "Abas");
    key_sign(x, "+", "Iniciar");
    if (v->left > 0) {
        static const char *const stay = "Toque ou aperte um botão para ficar aqui";
        text(&font_small, W - 44 - text_width(&font_small, stay), FOOT_Y, stay, YELLOW, 1);
    }
}
