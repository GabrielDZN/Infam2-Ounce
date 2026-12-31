#!/usr/bin/env python3
"""Makes the menus' font tables from openly licensed fonts (SIL OFL 1.1, switch/horizon/font/).

  menu_font.py <folder with the .ttf files>

  switch/horizon/src/hz_ui_font.inc    the start menu: Barlow Semi Condensed, 4-bit alpha, proportional
  engine/libs/video/vk_menu_font.inc   the in-game menu: JetBrains Mono, 2-bit alpha in 12x22 cells, as GLSL

From github.com/google/fonts, ofl/barlowsemicondensed and ofl/jetbrainsmono. Needs Pillow. The tables are checked in:
this runs only to change a size or a letter."""
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
ACCENTS = "ÀÁÂÃÇÉÊÍÓÔÕÚÜàáâãçéêíóôõúü"
ASCII = "".join(map(chr, range(32, 127)))


def launcher(fonts):
    faces = [  # name, file, pixels, letters
        ("title", "BarlowSemiCondensed-BoldItalic.ttf", 42, " 2inFAMOUS"),
        ("bold", "BarlowSemiCondensed-SemiBold.ttf", 27, ASCII + ACCENTS),
        ("body", "BarlowSemiCondensed-Medium.ttf", 27, ASCII + ACCENTS),
        ("small", "BarlowSemiCondensed-Medium.ttf", 22, ASCII + ACCENTS),
    ]
    out = ["/* Made by switch/tools/menu_font.py from Barlow Semi Condensed (SIL OFL 1.1, switch/horizon/font/OFL-Barlow.txt).",
           " * Alpha, 4 bits a pixel, the first one in the high half; each row starts on a byte. */"]
    for name, file, size, letters in faces:
        font = ImageFont.truetype(str(fonts / file), size, layout_engine=ImageFont.Layout.BASIC)
        bits, glyphs = bytearray(), []
        for ch in sorted(set(letters)):
            x0, y0, x1, y1 = font.getbbox(ch, anchor="ls")
            w, h = max(0, x1 - x0), max(0, y1 - y0)
            glyphs.append((ord(ch), len(bits), w, h, x0, y0, round(font.getlength(ch))))
            if not w or not h:
                continue
            im = Image.new("L", (w, h))
            ImageDraw.Draw(im).text((-x0, -y0), ch, font=font, fill=255, anchor="ls")
            px = im.load()
            for y in range(h):
                for x in range(0, w, 2):
                    a = (px[x, y] + 8) // 17
                    b = (px[x + 1, y] + 8) // 17 if x + 1 < w else 0
                    bits.append(a << 4 | b)
        out.append(f"static const unsigned char font_{name}_bits[] = {{")
        out += ["".join(f"{b}," for b in bits[i:i + 48]) for i in range(0, len(bits), 48)]
        out.append("};")
        out.append(f"static const glyph font_{name}_glyphs[] = {{   /* letter, offset, w, h, left, top, advance */")
        rows = ["{%d,%d,%d,%d,%d,%d,%d}," % g for g in glyphs]
        out += ["".join(rows[i:i + 6]) for i in range(0, len(rows), 6)]
        out.append("};")
        out.append(f"static const face font_{name} = {{font_{name}_bits, font_{name}_glyphs, {len(glyphs)}}};")
        print(f"{name}: {len(bits)} bytes, {len(glyphs)} letters")
    (ROOT / "switch/horizon/src/hz_ui_font.inc").write_text("\n".join(out) + "\n")


CELL_W, CELL_H, BASE = 12, 22, 17


def ingame(fonts):
    font = ImageFont.truetype(str(fonts / "JetBrainsMono[wght].ttf"), 20, layout_engine=ImageFont.Layout.BASIC)
    font.set_variation_by_axes([600])
    letters = [c for c in ASCII if c not in " `{}~^\\|$@"] + list(ACCENTS)
    plain = str.maketrans("ÀÁÂÃÇÉÊÍÓÔÕÚÜàáâãçéêíóôõúü", "AAAACEEIOOOUUaaaaceeiooouu")
    chunks, index = {}, {}
    for n, ch in enumerate(letters):
        g = n + 3      # 0 = blank, 1 and 2 = the filled and the empty step of a bar (drawn by the shader itself)
        index[ch] = g
        im = Image.new("L", (CELL_W, CELL_H))
        base = max(BASE, -font.getbbox(ch, anchor="ls")[1])   # a tall accent moves its letter down rather than being cut
        ImageDraw.Draw(im).text((0, base), ch, font=font, fill=255, anchor="ls")
        px = im.load()
        rows = [sum(((px[x, y] + 42) // 85) << (2 * x) for x in range(CELL_W)) for y in range(CELL_H)]
        for c in range(5):   # five rows of 24 bits in four words: the fifth in the words' high bytes
            r = (rows[c * 5:c * 5 + 5] + [0] * 5)[:5]
            v = [r[0] | (r[4] & 255) << 24, r[1] | (r[4] >> 8 & 255) << 24, r[2] | (r[4] >> 16) << 24, r[3]]
            if any(v):
                chunks[g * 5 + c] = v
    # Two levels of plain ifs, then selects: no table read with a variable index (see vk_switch_fps.inc), no deep nesting.
    src = ["uvec4 glyph(uint k) {", " uvec4 r = uvec4(0u); uint a = k >> 6, b = (k >> 3) & 7u, c = k & 7u;"]
    for a in range(max(chunks) // 64 + 1):
        src.append(f" if (a == {a}u) {{")
        for b in range(8):
            have = [(c, chunks[a * 64 + b * 8 + c]) for c in range(8) if a * 64 + b * 8 + c in chunks]
            if have:
                src.append(f"  if (b == {b}u) r = " + "".join(
                    "c == %du ? uvec4(%s) : " % (c, ",".join("0x%xu" % w for w in v)) for c, v in have) + "uvec4(0u);")
        src.append(" }")
    src += [" return r;", "}"]
    table = [0] * 256
    table[1], table[2] = 1, 2
    for i in range(32, 256):
        c = chr(i)
        table[i] = index.get(c) or index.get(c.translate(plain)) or 0
    for a, b in (("`", "'"), ("{", "("), ("}", ")"), ("|", "!"), ("\\", "/"), ("Ä", "Ã"), ("Ñ", "N"), ("ä", "ã"), ("ñ", "n"),
                 ("È", "É"), ("è", "é"), ("Ò", "Ó"), ("ò", "ó"), ("Ì", "Í"), ("ì", "í"), ("Ù", "Ú"), ("ù", "ú"), ("ö", "õ"), ("Ö", "Õ")):
        table[ord(a)] = index[b]
    out = ["/* Made by switch/tools/menu_font.py from JetBrains Mono (SIL OFL 1.1, switch/horizon/font/OFL-JetBrainsMono.txt).",
           " * glyph(letter * 5 + row / 5): five rows of a 12x22 letter, 2 bits of alpha a pixel. */",
           "static const unsigned char menu_letter[256] = {   /* Latin-1 to the letter's number; 0 = blank */"]
    out += ["".join(f"{v}," for v in table[i:i + 32]) for i in range(0, 256, 32)]
    out += ["};", "#define MENU_FONT_GLSL \\"]
    out += ['    "%s\\n" \\' % s for s in src[:-1]] + ['    "%s\\n"' % src[-1]]
    (ROOT / "engine/libs/video/vk_menu_font.inc").write_text("\n".join(out) + "\n")
    print(f"in-game: {len(letters)} letters, {len(chunks)} groups of rows")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    launcher(pathlib.Path(sys.argv[1]))
    ingame(pathlib.Path(sys.argv[1]))
