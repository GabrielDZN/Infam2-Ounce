/* The text console's screen, in 32-bit colour, shared with the start menu (hz_launcher.c, hz_ui.c).
 *
 * libnx lets a program give the console its own renderer (getDefaultConsoleRenderer is weak there). This one is the stock
 * software renderer with an RGBX8888 buffer instead of an RGB565 one, so the menu can paint its picture into the very
 * buffer the console shows: the window is opened once by consoleInit and closed once by consoleExit, as before, and
 * nothing has to be handed over between the menu, the boot messages and the renderer. */
#include <hz_console.h>
#include <switch.h>
#include <string.h>
#ifdef __SWITCH2__
#include <stdio.h>
void __real___nx_win_exit(void);   /* libounce's own (switch2/scripts/link.sh wraps it) */
#endif

static Framebuffer s_fb;
static uint32_t *s_pixels;      /* the frame being drawn; NULL = not begun */
static u32 s_stride;            /* in pixels */
static bool s_ready;

static bool begin(void)
{
    if (!s_ready) return false;
    if (!s_pixels) {
        s_pixels = framebufferBegin(&s_fb, &s_stride);
        s_stride /= sizeof(uint32_t);
    }
    return s_pixels != NULL;
}

static bool con_init(PrintConsole *con)
{
    if (con->font.tileWidth != 16 || con->font.tileHeight != 16) return false;
    if (s_ready) return true;
    NWindow *win = nwindowGetDefault();
    const u32 w = 16u * (u32)con->consoleWidth, h = 16u * (u32)con->consoleHeight;
    if (R_FAILED(nwindowSetDimensions(win, w, h))) return false;
    if (R_FAILED(framebufferCreate(&s_fb, win, w, h, PIXEL_FORMAT_RGBX_8888, 2))) return false;
    if (R_FAILED(framebufferMakeLinear(&s_fb))) { framebufferClose(&s_fb); return false; }
    s_pixels = NULL;
    s_ready = true;
    return true;
}

static void con_flush(PrintConsole *con)
{
    (void)con;
    if (!begin()) return;
    framebufferEnd(&s_fb);
    s_pixels = NULL;
}

static void con_deinit(PrintConsole *con)
{
    if (!s_ready) return;
    if (s_pixels) con_flush(con);
    framebufferClose(&s_fb);
#ifdef __SWITCH2__
    /* framebufferClose gives up after 2 s when the display still holds a picture (the HOME menu on top, a start right after
     * another program): the window then keeps the process's graphics root, and the Vulkan driver cannot open the GPU
     * (0x200f3, a black game: 0.2.0). So it is asked again until the display lets go. */
    const u64 from = armGetSystemTick();
    int tries = 0, left;
    while ((left = R_FAILED(nwindowReleaseVi2Layer(nwindowGetDefault()))) && armTicksToNs(armGetSystemTick() - from) < 20000000000ull) {
        ++tries;
        __real___nx_win_exit();   /* retires what framebufferClose left, waiting up to 2 s */
        svcSleepThread(20000000ll);
    }
    if (tries) fprintf(stderr, "[hz] the start's window was still on the display: %s after %llu ms, %d tries\n", left ? "NOT let go" : "let go",
                       (unsigned long long)(armTicksToNs(armGetSystemTick() - from) / 1000000ull), tries);
#endif
    s_ready = false;
}

static uint32_t color(const PrintConsole *con, unsigned c, int fg)
{
    if (con->flags & (fg ? CONSOLE_FG_CUSTOM : CONSOLE_BG_CUSTOM))   /* an RGB565 value */
        return (c >> 11) * 255 / 31 | ((c >> 5 & 63) * 255 / 63) << 8 | ((c & 31) * 255 / 31) << 16;
    const unsigned bold = fg && (con->flags & CONSOLE_COLOR_BOLD), faint = fg && (con->flags & CONSOLE_COLOR_FAINT);
    if (bold && (c & 7) == 0) return RGBX8(128, 128, 128);
    const unsigned on = bold ? 255 : faint ? ((c & 7) == 7 ? 96 : 64) : (c & 7) == 7 ? 192 : 128;
    return RGBX8(c & 1 ? on : 0, c & 2 ? on : 0, c & 4 ? on : 0);
}

static void con_char(PrintConsole *con, int x, int y, int c)
{
    if (!begin() || x < 0 || y < 0 || x >= con->consoleWidth || y >= con->consoleHeight) return;
    const uint16_t *bits = (const uint16_t *)con->font.gfx + 16 * c;
    uint32_t fg = color(con, con->fg, 1), bg = color(con, con->bg, 0);
    if (con->flags & CONSOLE_COLOR_REVERSE) { const uint32_t t = fg; fg = bg; bg = t; }
    for (int r = 0; r < 16; ++r) {
        uint32_t *px = s_pixels + s_stride * (u32)(16 * y + r) + 16 * x;
        uint16_t line = bits[r];
        if ((r == 15 && (con->flags & CONSOLE_UNDERLINE)) || (r == 7 && (con->flags & CONSOLE_CROSSED_OUT))) line = 0xFFFF;
        for (int i = 0; i < 16; ++i) px[i] = line >> (15 - i) & 1 ? fg : bg;
    }
}

static void con_scroll(PrintConsole *con)
{
    if (!begin()) return;
    const u32 x = 16u * (u32)(con->windowX - 1), y = 16u * (u32)(con->windowY - 1);
    for (u32 r = 0; r < 16u * (u32)(con->windowHeight - 1); ++r)
        memcpy(s_pixels + s_stride * (y + r) + x, s_pixels + s_stride * (y + r + 16) + x, 16u * (u32)con->windowWidth * sizeof(uint32_t));
}

ConsoleRenderer *getDefaultConsoleRenderer(void)
{
    static ConsoleRenderer renderer = {con_init, con_deinit, con_char, con_scroll, con_flush};
    return &renderer;
}

uint32_t *hz_console_pixels(uint32_t *stride)
{
    if (!s_ready || s_fb.win->width != 1280 || s_fb.win->height != 720 || !begin()) return NULL;
    *stride = s_stride;
    return s_pixels;
}
