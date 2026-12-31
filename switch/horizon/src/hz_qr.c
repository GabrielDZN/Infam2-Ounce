/* A QR code of a short text (hz_qr.h), written from the standard: byte mode, Reed-Solomon over GF(256), the mask with the lowest
 * penalty. Checked with a decoder on a PC (OpenCV and zbar) for every version. */
#include <hz_qr.h>
#include <stdlib.h>
#include <string.h>

enum { TOP_VERSION = 20, MOST = 1100, DARK = 1, FIXED = 2 };   /* FIXED: not data, no mask */
static const uint8_t s_check[2][TOP_VERSION + 1] = {   /* check bytes of a block: L, M */
    {0, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28},
    {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26}};
static const uint8_t s_blocks[2][TOP_VERSION + 1] = {
    {0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8},
    {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16}};

static int raw_bytes(int v)   /* data and check bytes together */
{
    int bits = (16 * v + 128) * v + 64;
    if (v >= 2) { const int n = v / 7 + 2; bits -= (25 * n - 10) * n - 55; if (v >= 7) bits -= 36; }
    return bits / 8;
}
static int data_bytes(int v, int m) { return raw_bytes(v) - s_check[m][v] * s_blocks[m][v]; }

static uint8_t times(uint8_t a, uint8_t b)
{
    unsigned r = 0;
    for (int i = 7; i >= 0; --i) { r = r << 1 ^ (r >> 7) * 0x11D; if (b >> i & 1) r ^= a; }
    return (uint8_t)r;
}
static void check_bytes(const uint8_t *data, int n, int count, uint8_t *out)
{
    uint8_t by[30] = {0}, root = 1;
    by[count - 1] = 1;
    for (int i = 0; i < count; ++i) {
        for (int j = 0; j < count; ++j) { by[j] = times(by[j], root); if (j + 1 < count) by[j] ^= by[j + 1]; }
        root = times(root, 2);
    }
    memset(out, 0, (size_t)count);
    for (int i = 0; i < n; ++i) {
        const uint8_t f = data[i] ^ out[0];
        memmove(out, out + 1, (size_t)(count - 1));
        out[count - 1] = 0;
        for (int j = 0; j < count; ++j) out[j] ^= times(by[j], f);
    }
}

static uint8_t *s_cell;
static int s_side;
static void put(int x, int y, int dark) { if (x >= 0 && y >= 0 && x < s_side && y < s_side) s_cell[y * s_side + x] = (uint8_t)(FIXED | (dark ? DARK : 0)); }
static void eye(int x, int y)
{
    for (int j = -4; j <= 4; ++j) for (int i = -4; i <= 4; ++i) { const int d = abs(i) > abs(j) ? abs(i) : abs(j); put(x + i, y + j, d != 2 && d != 4); }
}
static void format(int m, int mask)
{
    const int data = (m ? 0 : 1) << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; ++i) rem = rem << 1 ^ (rem >> 9) * 0x537;
    const int bits = (data << 10 | rem) ^ 0x5412;
#define BIT(i) (bits >> (i) & 1)
    for (int i = 0; i <= 5; ++i) put(8, i, BIT(i));
    put(8, 7, BIT(6)); put(8, 8, BIT(7)); put(7, 8, BIT(8));
    for (int i = 9; i < 15; ++i) put(14 - i, 8, BIT(i));
    for (int i = 0; i < 8; ++i) put(s_side - 1 - i, 8, BIT(i));
    for (int i = 8; i < 15; ++i) put(8, s_side - 15 + i, BIT(i));
    put(8, s_side - 8, 1);
#undef BIT
}
static void patterns(int v)
{
    for (int i = 0; i < s_side; ++i) { put(6, i, !(i & 1)); put(i, 6, !(i & 1)); }
    eye(3, 3); eye(s_side - 4, 3); eye(3, s_side - 4);
    if (v >= 2) {
        const int n = v / 7 + 2, step = (v * 8 + n * 3 + 5) / (n * 4 - 4) * 2;
        int at[8];
        for (int i = n - 1, p = s_side - 7; i > 0; --i, p -= step) at[i] = p;
        at[0] = 6;
        for (int a = 0; a < n; ++a) for (int b = 0; b < n; ++b) {
            if ((a == 0 && b == 0) || (a == 0 && b == n - 1) || (a == n - 1 && b == 0)) continue;
            for (int j = -2; j <= 2; ++j) for (int i = -2; i <= 2; ++i) put(at[a] + i, at[b] + j, (abs(i) > abs(j) ? abs(i) : abs(j)) != 1);
        }
    }
    format(0, 0);   /* its place; the real one comes with the mask */
    if (v >= 7) {
        int rem = v;
        for (int i = 0; i < 12; ++i) rem = rem << 1 ^ (rem >> 11) * 0x1F25;
        const long bits = (long)v << 12 | rem;
        for (int i = 0; i < 18; ++i) { const int d = (int)(bits >> i & 1), a = s_side - 11 + i % 3, b = i / 3; put(a, b, d); put(b, a, d); }
    }
}
static void data(const uint8_t *bytes, int n)
{
    int i = 0;
    for (int right = s_side - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < s_side; ++vert) for (int j = 0; j < 2; ++j) {
            const int x = right - j, y = ((right + 1) & 2) == 0 ? s_side - 1 - vert : vert;
            uint8_t *c = &s_cell[y * s_side + x];
            if ((*c & FIXED) || i >= n * 8) continue;
            *c = bytes[i >> 3] >> (7 - (i & 7)) & 1;
            ++i;
        }
    }
}
static void mask(int k)   /* the same again takes it away */
{
    for (int y = 0; y < s_side; ++y) for (int x = 0; x < s_side; ++x) {
        int on = 0;
        switch (k) {
        case 0: on = (x + y) % 2 == 0; break;
        case 1: on = y % 2 == 0; break;
        case 2: on = x % 3 == 0; break;
        case 3: on = (x + y) % 3 == 0; break;
        case 4: on = (x / 3 + y / 2) % 2 == 0; break;
        case 5: on = x * y % 2 + x * y % 3 == 0; break;
        case 6: on = (x * y % 2 + x * y % 3) % 2 == 0; break;
        case 7: on = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
        }
        uint8_t *c = &s_cell[y * s_side + x];
        if (on && !(*c & FIXED)) *c ^= DARK;
    }
}
static long penalty(void)
{
    long sum = 0, dark = 0;
#define AT(across, a, b) (s_cell[(across) ? (a) * s_side + (b) : (b) * s_side + (a)] & DARK)
    for (int across = 0; across < 2; ++across)
        for (int a = 0; a < s_side; ++a) {
            int run = 0, was = -1;
            unsigned last = 0;
            for (int b = 0; b < s_side; ++b) {
                const int c = AT(across, a, b);
                run = c == was ? run + 1 : 1; was = c;
                if (run == 5) sum += 3; else if (run > 5) ++sum;
                last = (last << 1 | (unsigned)c) & 0x7FF;
                if (b >= 10 && (last == 0x05D || last == 0x5D0)) sum += 40;   /* looks like an eye */
            }
        }
    for (int y = 0; y < s_side; ++y) for (int x = 0; x < s_side; ++x) {
        const int c = AT(1, y, x);
        dark += c;
        if (x + 1 < s_side && y + 1 < s_side && c == AT(1, y, x + 1) && c == AT(1, y + 1, x) && c == AT(1, y + 1, x + 1)) sum += 3;
    }
#undef AT
    const long all = (long)s_side * s_side, off = labs(dark * 20 - all * 10);
    return sum + (off + all - 1) / all * 10;
}

int hz_qr_make(const char *text, uint8_t cell[HZ_QR_MAX * HZ_QR_MAX])
{
    static uint8_t plain[MOST], mixed[MOST];
    const int n = (int)strlen(text);
    int v = 1, m = 0;
    while (v <= TOP_VERSION && 4 + (v < 10 ? 8 : 16) + n * 8 > data_bytes(v, 0) * 8) ++v;
    if (v > TOP_VERSION) return 0;
    if (4 + (v < 10 ? 8 : 16) + n * 8 <= data_bytes(v, 1) * 8) m = 1;
    const int room = data_bytes(v, m), all = raw_bytes(v), wide = v < 10 ? 8 : 16;
    memset(plain, 0, sizeof plain);
    int bit = 0;
#define ADD(value, count) for (int i_ = (count) - 1; i_ >= 0; --i_, ++bit) if ((unsigned)(value) >> i_ & 1) plain[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7))
    ADD(4, 4);
    ADD(n, wide);
    for (int i = 0; i < n; ++i) ADD((unsigned char)text[i], 8);
#undef ADD
    bit += room * 8 - bit < 4 ? room * 8 - bit : 4;
    int bytes = (bit + 7) / 8;
    for (uint8_t pad = 0xEC; bytes < room; pad ^= 0xEC ^ 0x11) plain[bytes++] = pad;

    const int blocks = s_blocks[m][v], count = s_check[m][v], shorts = blocks - all % blocks, len = all / blocks - count;   /* a short block's data */
    int out = 0;
    for (int i = 0; i <= len; ++i)
        for (int b = 0, at = 0; b < blocks; ++b) {
            const int mine = len + (b >= shorts);
            if (i < mine) mixed[out++] = plain[at + i];
            at += mine;
        }
    for (int b = 0, at = 0; b < blocks; ++b) {
        uint8_t check[30];
        const int mine = len + (b >= shorts);
        check_bytes(plain + at, mine, count, check);
        for (int i = 0; i < count; ++i) mixed[out + i * blocks + b] = check[i];
        at += mine;
    }

    s_side = v * 4 + 17; s_cell = cell;
    memset(cell, 0, HZ_QR_MAX * HZ_QR_MAX);
    patterns(v);
    data(mixed, all);
    int best = 0;
    long least = -1;
    for (int k = 0; k < 8; ++k) {
        mask(k); format(m, k);
        const long p = penalty();
        if (least < 0 || p < least) { least = p; best = k; }
        mask(k);
    }
    mask(best); format(m, best);
    for (int i = 0; i < s_side * s_side; ++i) cell[i] &= DARK;
    return s_side;
}
