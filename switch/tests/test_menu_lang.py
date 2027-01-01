#!/usr/bin/env python3
"""The menus' six languages (switch/horizon/src/hz_lang.c): every text there, with the same numbers in it, letters for all of
them in the checked-in fonts, and nothing wider than its place, in the start menu (pixels) and in the game (cells)."""
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "switch/horizon/src"
LANGS = ("pt", "en", "ru", "zh", "fr", "es")
STRING = r'"((?:[^"\\]|\\.)*)"'
bad = []


def read(name):
    return (SRC / name).read_text()


def table(name):
    body = re.search(r"static const line %s\[\] = \{\n(.*?)\n\};" % name, read("hz_lang.c"), re.S).group(1)
    return [re.findall(STRING, m) for m in re.findall(r"\{\{(.*?)\}\}", body, re.S)]


game, start = table("s_game"), table("s_start")
texts = {r[0]: r for r in game + start}
for r in game + start:
    if len(r) != len(LANGS):
        bad.append("not %d texts" % len(LANGS) + ": %r" % r)
    want = re.findall(r"%[^ ]*?[a-zA-Z%]", r[0])
    if "%Y" in want:      # a date: its parts in each language's order
        continue
    for lang, t in zip(LANGS, r):
        if t and re.findall(r"%[^ ]*?[a-zA-Z%]", t) != want:
            bad.append("%s: other numbers in %r than in %r" % (lang, t, r[0]))
        if not t and lang not in ("ru", "zh"):
            bad.append("%s: empty: %r" % (lang, r[0]))
if len(texts) != len(game) + len(start):
    seen = [r[0] for r in game + start]
    bad.append("twice in the tables: %s" % sorted({s for s in seen if seen.count(s) > 1}))


def need(where, text):
    if text and not text[0].isdigit() and text not in texts:
        bad.append("%s: not in hz_lang.c: %r" % (where, text))


launcher, menu, other = read("hz_launcher.c"), read("hz_menu.c"), {}
for name in ("hz_launcher.c", "hz_ui.c", "hz_menu.c", "hz_savelist.inc", "hz_cheats.inc", "hz_perf.c", "hz_capture.c"):
    other[name] = read(name)
other["hz2_dock.c"] = (ROOT / "switch2/horizon2/hz2_dock.c").read_text()
for name, s in other.items():
    for call in re.findall(r"\b(?:hz_t|hz_t_in|note|say|rest|give_up|FACT|SAY)\(((?:[^()]|\([^()]*\))*)\)", s):
        for t in re.findall(STRING, call):
            if re.search(r"[A-Za-zÀ-ÿ]{2}", t) and t not in ("1080", "720", "smaa", "SMAA", "FXAA") and not re.fullmatch(r"[A-Z0-9_]+3?[A-Z0-9_]*_[A-Z0-9_]+", t):
                need(name, t)

# ---- the start menu
fonts = {}
inc = read("hz_ui_font.inc")
for face, rows in re.findall(r"static const glyph font_(\w+)_glyphs\[\] = \{[^\n]*\n(.*?)\n\};", inc, re.S):
    fonts[face] = {int(c): int(a) for c, a in re.findall(r"\{(\d+),\d+,\d+,\d+,-?\d+,-?\d+,(\d+)\}", rows)}
rest = {"bold": "wide", "body": "wide", "small": "wide_small"}


def width(face, text, where):
    w = 0
    for ch in text:
        a = fonts[face].get(ord(ch), fonts[rest[face]].get(ord(ch)))
        if a is None:
            bad.append("%s: font_%s has no %r of %r" % (where, face, ch, text))
            a = 0
        w += a
    return w


def fits(face, pt, most, where, fill=lambda t: t):
    for lang, t in zip(LANGS, texts.get(pt, [pt] * len(LANGS))):
        w = width(face, fill(t), where)
        if w > most:
            bad.append("%s, %s: %d pixels of %d: %r" % (where, lang, w, most, t))


items = re.search(r"static const item s_items\[\] = \{\n(.*?)\n\};", launcher, re.S).group(1)
hints = re.findall(STRING, re.search(r"modes\[MODES\] = \{(.*?)\};", launcher, re.S).group(1)) + re.findall(STRING, re.search(r"about\[\] = \{(.*?)\};", launcher, re.S).group(1))
for line in items.splitlines():
    if '", NULL, NULL' in line:
        title = re.findall(STRING, line)[0]
        need("a section", title)
        fits("bold", title, 192, "a section")
        continue
    m = re.match(r'\s*\{%s, "(\w+)", C\((\w+)\), \d+, (?:NULL|%s)' % (STRING, STRING), line)
    if not m:
        bad.append("an item this test cannot read: " + line)
        continue
    need("a row", m.group(1))
    fits("bold", m.group(1), 412, "a row")
    hints += [m.group(4)] if m.group(4) else []
    choices = re.search(r"static const choice %s\[\] = \{(.*?)\};" % m.group(3), launcher, re.S).group(1)
    for label in re.findall(r"\{%s, (?:\"[^\"]*\"|NULL)\}" % STRING, choices):
        need("a choice", label)
        fits("bold", label, 330, "a choice")
for h in hints:
    need("a hint", h)
    fits("small", h, 800, "a hint")
fits("small", "Vale o que está na aba Avançado: %s", 800 - 230, "a hint", lambda t: t.replace("%s", ""))
for b in re.findall(STRING, re.search(r"best\[MODES\] = \{(.*?)\};", launcher, re.S).group(1)) + ["O que você escolheu na aba Avançado ou no menu do jogo."]:
    need("a mode", b)
    fits("small", b, 800, "a mode")
for b in ("Restaurar o padrão", "Sair para o hbmenu", "INICIAR O JOGO"):
    fits("bold", b, 270, "a button")
fits("small", "começa sozinho em %d s", 270, "a button", lambda t: t.replace("%d", "999"))
facts = [["%dp", "%dp, na tela %sp", "720p (540p na bateria)"], ["completas", "completas e suaves", "reduzidas"], ["até %s fps", "sem limite"], ["detalhe total", "quase tudo visível", "objetos pequenos somem", "objetos mais simples"],
         ["60 Hz", "120 Hz com VRR"], ["%d%% e %d%%", "todos"], ["sem suavização", "suavizados (%s)"], ["docked com fonte externa"]]
names = ["Resolução", "Sombras", "Quadros", "Ao longe", "Tela", "Pessoas e carros", "Contornos", "GPU"]
sample = lambda t: t.replace("%%", "%").replace("%dp", "1440p").replace("%sp", "1080p").replace("%s", "FXAA").replace("%d", "100")
for l in range(len(LANGS)):
    indent = max(width("small", texts[n][l], "a fact") for n in names) + 18
    for n, values in zip(names, facts):
        for v in values:
            w = width("small", sample(texts[v][l]), "a fact")
            if indent + w > 405:
                bad.append("a fact, %s: %d pixels of 405: %s %s" % (LANGS[l], indent + w, texts[n][l], sample(texts[v][l])))
for l in range(len(LANGS)):   # the foot: what the keys do, and to its right how to stay
    foot = sum(30 + 9 + 30 + width("small", texts[t][l], "the foot") for t in ("Escolher", "Mudar", "Confirmar", "Abas", "Iniciar")) + 35
    if 44 + foot > 1236 - width("small", texts["Toque ou aperte um botão para ficar aqui"][l], "the foot"):
        bad.append("the foot, %s: its two halves meet" % LANGS[l])

# ---- in the game
cells = read("hz_menu_cells.inc")
have = {n: {int(c) for c in re.findall(r"\d+", re.search(r"cells_%s\[\] = \{(.*?)\};" % n, cells, re.S).group(1))} for n in ("ru", "zh")}
LATIN = set(range(0xC0, 0x100)) | {0x153, 0xA1, 0xBF}


def wide(lang, text, where):
    n = 0
    for ch in text:
        if ch < "\x7f":
            n += 1
        elif lang in have and ord(ch) in have[lang]:
            n += 2 if lang == "zh" else 1
        elif lang not in have and ord(ch) in LATIN:
            n += 1
        else:
            bad.append("%s, %s: no letter in the game for %r of %r" % (where, lang, ch, text))
    return n


in_game = {r[0]: r for r in game}


def at_most(pt, most, where, fill=lambda t: t):
    if pt not in in_game:
        bad.append("%s: not in s_game: %r" % (where, pt))
        return
    for lang, t in zip(LANGS, in_game[pt]):
        n = wide(lang, fill(t), where)
        if n > most:
            bad.append("%s, %s: %d cells of %d: %r" % (where, lang, n, most, t))


for r in game:
    for lang, t in zip(LANGS, r):
        wide(lang, t, "s_game")
for r in start:
    for t in r:
        width("small", t, "s_start")
        width("bold", t, "s_start")
shown = dict(re.findall(r'\{"(\w+)", "([^"]+)"\}', re.search(r"names\[\] = \{(.*?)\};", menu, re.S).group(1)))
for m in re.finditer(r'\{%s, (?:0|"\w+"), (K_\w+)(.*?)\},\n' % STRING, re.search(r"s_items\[\] = \{\n(.*?)\n\};", menu, re.S).group(1), re.S):
    label, kind, more = m.groups()
    strings = re.findall(STRING, more)
    if kind == "K_HEADER":
        at_most(label, 44, "a heading")
        continue
    at_most(strings[-1], 45, "a hint")
    values = ["-100%"]
    if kind == "K_CHOICE":
        values = [shown.get(v, v) for v in strings[1].split("|")]
    elif kind == "K_TOGGLE":
        values = ["Ligado", "Desligado"]
    elif kind != "K_ACTION":
        unit = strings[-2] if strings[-2].startswith(" ") else ""
        values = ["100" + unit] + ([strings[1]] if "OFF_" in more else [])
        if "OFF_" in more:
            at_most(strings[1], 20, "a value")
        if unit:
            at_most(unit, 8, "a unit")
    for l, lang in enumerate(LANGS):
        v = max(wide(lang, in_game[x][l] if x in in_game else x, "a value") for x in values)
        n = 2 + wide(lang, in_game.get(label, [label] * len(LANGS))[l], "a setting") + 1 + v + 4 + 1
        if n > 46:
            bad.append("a setting, %s: %d cells of 46: %s" % (lang, n, in_game[label][l]))
    at_most(label, 40, "a setting")
cheats = read("hz_cheats.inc")
for m in re.finditer(r'\{(?:0|%s), %s(?:, %s, (0|%s), C_(\w+))?\},\n' % ((STRING,) * 4), re.search(r"s_cheat_rows\[\] = \{\n(.*?)\n\};", cheats, re.S).group(1)):
    cheat, label, hint, _, choices, kind = m.groups()
    if kind is None:
        at_most(label, 44, "a heading")
        continue
    at_most(hint, 45, "a hint")
    values = [""] if kind in ("PRESS", "ALL_OFF", "CLOSE") else ["Ligado", "Desligado"]
    if cheat == "spot":
        values = ["Torre da catedral", "Telhado da catedral", "Spot 10 (12-31 21:05)"]
    elif choices:
        values = [choices.replace("%d", "50000" if kind == "PRESS" else "20")] if "%d" in choices else choices.split("|")
    for l, lang in enumerate(LANGS):
        v = max(wide(lang, in_game[x][l] if x in in_game else x, "a value") for x in values)
        for x in values:
            if re.match(r"[A-Za-zÀ-ÿ]", x) and not x.startswith("Spot"):
                at_most(x, 24, "a value")
        n = 2 + wide(lang, in_game.get(label, [label] * len(LANGS))[l], "a cheat") + 1 + v + 4 + 1
        if n > 46:
            bad.append("a cheat, %s: %d cells of 46: %s" % (lang, n, in_game[label][l]))
    at_most(label, 40, "a cheat")
at_most("CHEATS LIGADOS: %d", 39, "a note below")
at_most("Esq/Dir: mudar  A: ligar  L: ajustes  B: sair", 45, "the keys")
for l, lang in enumerate(LANGS):
    n = 1 + sum(wide(lang, in_game[x][l], "the tabs") for x in ("AJUSTES", "CHEATS")) + 7 + 1 + len("0.10.10  60.0 fps") + 1
    if n > 46:
        bad.append("the tabs, %s: %d cells of 46" % (lang, n))
for s in re.findall(r"\bnote\(((?:[^()]|\([^()]*\))*)\)", menu):
    for t in re.findall(STRING, s):
        at_most(t, 45, "a note")
for r in game:
    if r[0].startswith(("Cima/Baixo", "Aperte A")):
        at_most(r[0], 45, "the keys")
    if r[0].startswith(("FONTE", "SEM FONTE", "BATERIA", "CONSOLE", "LOG")):
        at_most(r[0], 39, "a note below", lambda t: re.sub(r"%2?[du]", "1007" if "GPU %u" in t else "60", t))
at_most("Segure + para pular", 21, "the skip bar")
at_most("Núcleo %d", 9, "the overlay", lambda t: t.replace("%d", "5"))
at_most("PIOR", 8, "the overlay")
at_most("JOGANDO", 9, "the overlay")
at_most("méd", 5, "the overlay")
at_most("%u desenhos", 27, "the overlay", lambda t: t.replace("%u", "10000"))
for t in ("SEM GARGALO", "CPU GARGALANDO", "GPU GARGALANDO", "LIMITE DE FPS"):
    at_most(t, 27, "the overlay")
for t in ("TAREFA PRINCIPAL", "TAREFA DOS DESENHOS", "TAREFA DO VULKAN", "GPU"):
    at_most(t, 22, "the overlay")
at_most("Automático ", 11, "the save list")

if bad:
    raise SystemExit("\n".join(sorted(set(bad))))
print("menu languages: %d texts in %d languages fit" % (len(texts), len(LANGS)))
