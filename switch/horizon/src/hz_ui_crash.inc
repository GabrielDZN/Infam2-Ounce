/* The notice about the last session, over the storm (hz_crash.c); part of hz_ui.c, whose drawing it uses. */
enum { CR_X = 70, CR_Y = 56, CR_W = 1140, CR_H = 608, CR_IN = CR_X + 44, QR_BOX = 440, QR_X = CR_X + CR_W - 36 - QR_BOX, QR_Y = CR_Y + 116,
       CR_BY = CR_Y + CR_H - 82, CR_BH = 56, CR_BW = 270 };
static int is_wide(unsigned c) { return c >= 0x2E80; }   /* Chinese: a line may end after any of them */
static int lines(const face *f, int x, int y, int width, int step, const char *s, uint32_t c)   /* as many as it takes; returns the next base line */
{
    char line_[256];
    while (*s) {
        const char *p = s, *cut = s;
        int w = 0;
        while (*p) {
            const char *q = p;
            const unsigned l = next_letter(&q);
            const face *k = f;
            const glyph *g = find(&k, l);
            if (l == ' ') cut = p;
            if (g && w + g->advance > width) break;
            if (g) w += g->advance;
            p = q;
            if (is_wide(l)) cut = p;
        }
        if (!*p || cut == s) cut = p;
        const size_t n = (size_t)(cut - s) < sizeof line_ - 1 ? (size_t)(cut - s) : sizeof line_ - 1;
        memcpy(line_, s, n);
        line_[n] = 0;
        text(f, x, y, line_, c, 1);
        y += step;
        s = cut;
        while (*s == ' ') ++s;
        if (cut == p && !*p) break;
    }
    return y;
}
static void crash_button(int x, const char *key, const char *what, int on, float pulse)
{
    enum { D = 30 };
    box(x, CR_BY, CR_BW, CR_BH, 14, (paint){tone(RGB(40, 130, 225)), tone(RGB(30, 80, 170)), on ? .8f : .2f, on ? .55f : .1f, 0, 0});
    frame(x, CR_BY, CR_BW, CR_BH, 14, s_accent, on ? .55f + .4f * pulse : .35f);
    fill(x + 16, CR_BY + 13, D, D, D / 2, WHITE, .92f);
    text_center(&font_bold, x + 16 + D / 2, CR_BY + 38, key, NIGHT, 1);
    text(text_width(&font_bold, what) <= CR_BW - 70 ? &font_bold : &font_small, x + 58, CR_BY + 37, what, on ? WHITE : SOFT, 1);
}
int hz_ui_crash_find(int x, int y) { return y >= CR_BY - 8 && y < CR_BY + CR_BH + 8 && x >= CR_IN + CR_BW + 10 && x < CR_IN + 2 * CR_BW + 28 ? HZ_UI_CRASH_NEVER : HZ_UI_CRASH_GO_ON; }

void hz_ui_crash_draw(uint32_t *pixels, uint32_t stride, const hz_ui_crash *v)
{
    if (!s_memory) return;
    s_px = pixels; s_stride = stride;
    storm(&s_open, v->ms, 0, 0);
    const float pulse = .5f + .5f * sinf((float)v->ms * .0045f);
    panel(CR_X, CR_Y, CR_W, CR_H);
    line((float)CR_IN + 13, CR_Y + 34, (float)CR_IN - 1, CR_Y + 60, 4, YELLOW, 1);   /* a warning sign */
    line((float)CR_IN + 13, CR_Y + 34, (float)CR_IN + 27, CR_Y + 60, 4, YELLOW, 1);
    line((float)CR_IN - 1, CR_Y + 60, (float)CR_IN + 27, CR_Y + 60, 4, YELLOW, 1);
    fill(CR_IN + 12, CR_Y + 43, 3, 9, 1, YELLOW, 1);
    fill(CR_IN + 12, CR_Y + 54, 3, 3, 1, YELLOW, 1);
    text(&font_bold, CR_IN + 46, CR_Y + 57, v->title, YELLOW, 1);   /* (font_title has the logo's letters only) */
    box(CR_IN, CR_Y + 82, CR_W - 88, 2, 0, (paint){s_accent, tone(RGB(70, 90, 200)), .9f, 0, 0, 0});

    const int width = v->side ? QR_X - 30 - CR_IN : CR_W - 88;
    int y = lines(&font_bold, CR_IN, QR_Y + 24, width, 32, v->says, WHITE);
    y = lines(&font_small, CR_IN, y + 2, width, 28, v->played, SOFT);
    y = lines(&font_body, CR_IN, y + 22, width, 30, v->where_is, v->where ? SOFT : YELLOW);
    if (v->where) y = lines(&font_small, CR_IN, y, width, 27, v->where, s_accent);
    if (v->help) y = lines(&font_bold, CR_IN, y + 26, width, 32, v->help, WHITE);
    for (int i = 0; i < 3 && v->step[i]; ++i) y = lines(i < 2 ? &font_body : &font_small, CR_IN, y + 2, width, 29, v->step[i], SOFT);

    if (v->side) {   /* whole pixels a module and the light border of four: what a phone wants */
        const int cell = QR_BOX / (v->side + 8), size = cell * (v->side + 8), x0 = QR_X + (QR_BOX - size) / 2, y0 = QR_Y;
        for (int j = 0; j < size; ++j) for (int i = 0; i < size; ++i) {
            const int a = i / cell - 4, b = j / cell - 4;
            s_px[(size_t)(y0 + j) * s_stride + (size_t)(x0 + i)] = a >= 0 && b >= 0 && a < v->side && b < v->side && v->code[b * v->side + a] ? RGB(0, 0, 0) : RGB(255, 255, 255);
        }
    }
    crash_button(CR_IN, "A", v->go_on, v->on != HZ_UI_CRASH_NEVER, pulse);
    crash_button(CR_IN + CR_BW + 18, "X", v->never, v->on == HZ_UI_CRASH_NEVER, pulse);
}
