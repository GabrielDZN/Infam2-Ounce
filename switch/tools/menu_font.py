#!/usr/bin/env python3
"""Makes the menus' font tables from openly licensed fonts (SIL OFL 1.1, switch/horizon/font/).

  menu_font.py <folder with the .ttf files>

  switch/horizon/src/hz_ui_font.inc    the start menu: 4-bit alpha, proportional
  engine/libs/video/vk_menu_font.inc   the panels in the game: 2-bit alpha in 12x22 cells; Latin and Russian as GLSL (the shader has
                                       the letters), Chinese as a table, two cells a character, sent with each draw
  switch/horizon/src/hz_menu_cells.inc the Russian and Chinese characters those panels have, by their number (hz_lang.c)

From github.com/google/fonts: ofl/barlowsemicondensed, ofl/robotocondensed (Cyrillic), ofl/notosanssc (Chinese) and
ofl/jetbrainsmono (the game's panels, Cyrillic too). Which letters go in comes from the texts themselves, the two tables of
hz_lang.c; a letter no font has stops it. Needs Pillow and fontTools. The tables are checked in: this runs after a text, a size
or a letter changed."""
import pathlib
import re
import sys

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "switch/horizon/src"
ACCENTS = "ÀÁÂÃÇÈÉÊËÍÎÏÓÔÕÙÚÛÜàáâãçèéêëíîïóôõùúûüœ"
CYRILLIC = "".join(map(chr, range(0x410, 0x450))) + "Ёё"
ASCII = "".join(map(chr, range(32, 127)))
STRING = r'"((?:[^"\\]|\\.)*)"'


def table(name):
    """hz_lang.c's table: [[Portuguese, English, Russian, Chinese, French], ...]"""
    text = (SRC / "hz_lang.c").read_text()
    body = re.search(r"static const line %s\[\] = \{\n(.*?)\n\};" % name, text, re.S).group(1)
    rows = [re.findall(STRING, m) for m in re.findall(r"\{\{(.*?)\}\}", body, re.S)]
    bad = [r for r in rows if len(r) != 5]
    if bad:
        sys.exit("not five texts: %s" % bad[0])
    return rows


def start_texts():
    """every text the start menu can show: its own table, and what its sources use of the game's"""
    used = set(re.findall(STRING, (SRC / "hz_launcher.c").read_text() + (SRC / "hz_ui.c").read_text()))
    return table("s_start") + [r for r in table("s_game") if r[0] in used]


class Font:
    def __init__(self, path, size, axes=None):
        self.name = path.name
        self.letters = set(TTFont(str(path), lazy=True).getBestCmap())
        self.font = ImageFont.truetype(str(path), size, layout_engine=ImageFont.Layout.BASIC)
        if axes:
            self.font.set_variation_by_axes(axes)

    def has(self, ch):
        return ord(ch) in self.letters


def launcher(fonts):
    texts = "".join("".join(r) for r in start_texts())
    chinese = {c for c in texts if ord(c) >= 0x2E80 or c in "“”"}
    letters = set(ASCII + ACCENTS + CYRILLIC + texts) - chinese - {"\\"}
    semi, medium, noto = fonts / "BarlowSemiCondensed-SemiBold.ttf", fonts / "BarlowSemiCondensed-Medium.ttf", fonts / "NotoSansSC[wght].ttf"
    roboto = fonts / "RobotoCondensed[wght].ttf"
    faces = [  # name, the fonts asked in turn, letters, the face with the rest
        ("title", [Font(fonts / "BarlowSemiCondensed-BoldItalic.ttf", 42)], " 2inFAMOUS", None),
        ("wide", [Font(noto, 24, [560])], chinese, None),
        ("wide_small", [Font(noto, 20, [500])], chinese, None),
        ("bold", [Font(semi, 27), Font(roboto, 26, [640])], letters, "wide"),
        ("body", [Font(medium, 27), Font(roboto, 26, [480])], letters, "wide"),
        ("small", [Font(medium, 22), Font(roboto, 21, [480])], letters, "wide_small"),
    ]
    out = ["/* Made by switch/tools/menu_font.py from Barlow Semi Condensed, Roboto Condensed and Noto Sans SC (SIL OFL 1.1:",
           " * switch/horizon/font/OFL-Barlow.txt, OFL-RobotoCondensed.txt, OFL-NotoSansSC.txt).",
           " * Alpha, 4 bits a pixel, the first one in the high half; each row starts on a byte. */"]
    for name, asked, letters_, rest in faces:
        bits, glyphs = bytearray(), []
        for ch in sorted(set(letters_)):
            font = next((f.font for f in asked if f.has(ch)), None)
            if font is None:
                sys.exit("no font has %r (U+%04X)" % (ch, ord(ch)))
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
        out.append(f"static const glyph font_{name}_glyphs[] = {{   /* letter, offset, w, h, left, top, advance; in the letters' order */")
        rows = ["{%d,%d,%d,%d,%d,%d,%d}," % g for g in glyphs]
        out += ["".join(rows[i:i + 6]) for i in range(0, len(rows), 6)]
        out.append("};")
        out.append(f"static const face font_{name} = {{font_{name}_bits, font_{name}_glyphs, {len(glyphs)}, {'&font_' + rest if rest else 'NULL'}}};")
        print(f"{name}: {len(bits)} bytes, {len(glyphs)} letters")
    (SRC / "hz_ui_font.inc").write_text("\n".join(out) + "\n")


CELL_W, CELL_H, BASE = 12, 22, 17


def cell_rows(im):
    """a cell's five groups of rows, four words each: five rows of 24 bits, the fifth in the words' high bytes"""
    px = im.load()
    rows = [sum(((px[x, y] + 42) // 85) << (2 * x) for x in range(CELL_W)) for y in range(CELL_H)]
    for c in range(5):
        r = (rows[c * 5:c * 5 + 5] + [0] * 5)[:5]
        yield c, [r[0] | (r[4] & 255) << 24, r[1] | (r[4] >> 8 & 255) << 24, r[2] | (r[4] >> 16) << 24, r[3]]


def glsl(chunks):
    """Two levels of plain ifs, then selects: no table read with a variable index (see vk_switch_fps.inc), no deep nesting."""
    src = ["uvec4 glyph(uint k) {", " uvec4 r = uvec4(0u); uint a = k >> 6, b = (k >> 3) & 7u, c = k & 7u;"]
    for a in range(max(chunks) // 64 + 1):
        src.append(f" if (a == {a}u) {{")
        for b in range(8):
            have = [(c, chunks[a * 64 + b * 8 + c]) for c in range(8) if a * 64 + b * 8 + c in chunks]
            if have:
                src.append(f"  if (b == {b}u) r = " + "".join(
                    "c == %du ? uvec4(%s) : " % (c, ",".join("0x%xu" % w for w in v)) for c, v in have) + "uvec4(0u);")
        src.append(" }")
    return src + [" return r;", "}"]


def ingame(fonts):
    mono = Font(fonts / "JetBrainsMono[wght].ttf", 20, [600])
    noto = Font(fonts / "NotoSansSC[wght].ttf", 21, [560])
    texts = table("s_game")
    ascii_ = [c for c in ASCII if c not in " `{}~^\\|$@"]
    russian = sorted(set(CYRILLIC + "".join(r[2] for r in texts)) - set(ASCII))
    chinese = sorted(set("".join(r[3] for r in texts)) - set(ASCII))
    plain = str.maketrans("ÀÁÂÃÇÉÊÍÓÔÕÚÜàáâãçéêíóôõúü", "AAAACEEIOOOUUaaaaceeiooouu")
    if len(russian) > 126 or len(chinese) > 4096:
        sys.exit("too many letters for the cells: %d Russian, %d Chinese" % (len(russian), len(chinese)))
    out = ["/* Made by switch/tools/menu_font.py from JetBrains Mono and Noto Sans SC (SIL OFL 1.1: switch/horizon/font/OFL-JetBrainsMono.txt,",
           " * OFL-NotoSansSC.txt). glyph(letter * 5 + row / 5): five rows of a 12x22 cell, 2 bits of alpha a pixel. */",
           "enum { MENU_LATIN, MENU_RUSSIAN, MENU_CHINESE, MENU_ALPHABETS };",
           "static const unsigned char menu_letter[MENU_ALPHABETS][256] = {   /* a cell's byte to its letter's number; 0 = blank (a Chinese half too: menu_wide) */"]
    sources, wide = [], []
    for name, extra in (("LATIN", list(ACCENTS)), ("RUSSIAN", russian), ("CHINESE", [])):
        chunks, index = {}, {}
        for n, ch in enumerate(ascii_ + extra):
            g = n + 3      # 0 = blank, 1 and 2 = the filled and the empty step of a bar (drawn by the shader itself)
            index[ch] = g
            if not mono.has(ch):
                sys.exit("%s has no %r" % (mono.name, ch))
            im = Image.new("L", (CELL_W, CELL_H))
            over = max(0, -mono.font.getbbox(ch, anchor="ls")[1] - BASE)   # how far a capital's accent sticks out above
            tall = Image.new("L", (CELL_W, CELL_H + over))
            ImageDraw.Draw(tall).text((0, BASE + over), ch, font=mono.font, fill=255, anchor="ls")
            while over:   # it comes closer to its letter: the emptiest row between them goes, and never one of the letter's own
                ink = [sum(tall.crop((0, y, CELL_W, y + 1)).tobytes()) for y in range(8)]
                y = min(range(3, 8), key=lambda r: (ink[r], r))
                if ink[y] > 700:
                    break
                tall.paste(tall.crop((0, 0, CELL_W, y)), (0, 1))
                tall = tall.crop((0, 1, CELL_W, tall.height))
                over -= 1
            im.paste(tall, (0, 0))   # what is left moves the letter down rather than being cut
            chunks.update({g * 5 + c: v for c, v in cell_rows(im) if any(v)})
        if name == "CHINESE":
            for ch in chinese:
                if not noto.has(ch):
                    sys.exit("%s has no %r (U+%04X)" % (noto.name, ch, ord(ch)))
                im = Image.new("L", (2 * CELL_W, CELL_H))
                ImageDraw.Draw(im).text((1, 19), ch, font=noto.font, fill=255, anchor="ls")
                px = im.load()
                for half in range(2):   # 2 bits a pixel, row after row, the first pixel lowest
                    bits = sum(((px[half * CELL_W + x, y] + 42) // 85) << (2 * (y * CELL_W + x)) for y in range(CELL_H) for x in range(CELL_W))
                    wide.append([bits >> 32 * w & 0xffffffff for w in range(17)])
        row = [0] * 256
        row[1], row[2] = 1, 2
        for i in range(32, 127):
            row[i] = index.get(chr(i), 0)
        for a, b in (("`", "'"), ("{", "("), ("}", ")"), ("|", "!"), ("\\", "/")):
            row[ord(a)] = index[b]
        if name == "LATIN":
            for i in range(0xA0, 256):
                row[i] = index.get(chr(i)) or index.get(chr(i).translate(plain)) or 0
            for a, b in (("Ä", "Ã"), ("Ñ", "N"), ("ä", "ã"), ("ñ", "n"), ("Ò", "Ó"), ("ò", "ó"), ("Ì", "Í"), ("ì", "í"), ("ö", "õ"), ("Ö", "Õ")):
                row[ord(a)] = index[b]
            row[0x9C] = index["œ"]
        elif name == "RUSSIAN":
            for i, ch in enumerate(russian):
                row[0x80 + i] = index[ch]
        out.append("  {" + "\n   ".join("".join(f"{v}," for v in row[i:i + 32]) for i in range(0, 256, 32)) + "},")
        if name != "CHINESE":
            sources.append((name, glsl(chunks)))
        print(f"in the game, {name}: {len(index)} letters, {len(chunks)} groups of rows")
    out.append("};")
    for name, src in sources:
        out.append(f"#define MENU_FONT_{name}_GLSL \\")
        out += ['    "%s\\n" \\' % s for s in src[:-1]] + ['    "%s\\n"' % src[-1]]
    out.append(f"static const uint32_t menu_wide[{len(wide)}][17] = {{   /* the halves of a Chinese character: 2 n and 2 n + 1 */")
    out += ["{" + ",".join("0x%x" % w for w in half) + "}," for half in wide] + ["};"]
    (ROOT / "engine/libs/video/vk_menu_font.inc").write_text("\n".join(out) + "\n")
    lists = ["/* Made by switch/tools/menu_font.py: the characters the panels in the game have besides ASCII. Russian: the cell 0x80 + n;",
             " * Chinese: n in two cells (hz_lang.h). */"]
    for name, letters in (("ru", russian), ("zh", chinese)):
        lists.append(f"static const unsigned short cells_{name}[] = {{")
        lists += ["".join(f"{ord(c)}," for c in letters[i:i + 24]) for i in range(0, len(letters), 24)]
        lists.append("};")
    (SRC / "hz_menu_cells.inc").write_text("\n".join(lists) + "\n")
    print(f"Chinese characters in the game: {len(chinese)}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    launcher(pathlib.Path(sys.argv[1]))
    ingame(pathlib.Path(sys.argv[1]))
