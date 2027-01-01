#!/usr/bin/env python3
"""Infam2-Ounce Setup: the window that builds inFAMOUS 2 for the Switch 2 from the player's own copy (motor.py does the work).

    python switch2/app/infam2.py                                        the window
    python switch2/app/infam2.py --game <copy> [--update <x>] [--key <x>] --to <card>     without a window
    python switch2/app/infam2.py --logs <card or logs folder>           the logs in one .zip
"""
import os
import sys

if len(sys.argv) > 2 and sys.argv[1] == "-I":        # as an .exe this program is also the Python that runs the port's tools
    import runpy
    sys.argv = sys.argv[2:]
    _here = os.path.dirname(os.path.abspath(sys.argv[0]))
    if getattr(sys, "frozen", False):
        sys.path.insert(0, _here)        # the first place of an .exe is its own Python: to write over it loses `traceback` and others
    else:
        sys.path[0] = _here
    for _s in (sys.stdout, sys.stderr):
        if _s and hasattr(_s, "reconfigure"):
            _s.reconfigure(encoding="utf-8", errors="replace")
    runpy.run_path(sys.argv[0], run_name="__main__")
    sys.exit(0)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import argparse                                                       # noqa: E402
import json                                                           # noqa: E402
import queue                                                          # noqa: E402
import subprocess                                                     # noqa: E402
import threading                                                      # noqa: E402
import time                                                           # noqa: E402
import urllib.parse                                                   # noqa: E402
import webbrowser                                                     # noqa: E402

import atualiza                                                       # noqa: E402
import linux                                                          # noqa: E402
import motor                                                          # noqa: E402
import registros                                                      # noqa: E402
from textos import LANGS, system_language, t                          # noqa: E402

REPO = "https://github.com/" + atualiza.REPO
DOCKER_PAGE = "https://www.docker.com/products/docker-desktop/"
MEMORY = os.path.join(motor.WORK, "app.json")
NIGHT, PANEL, FIELD, LINE, INK, SOFT, CYAN, YELLOW, RED, GREEN = "#0b0f20", "#121935", "#0a0e1d", "#2a3868", "#eef3ff", "#93a3cc", "#58d3ff", "#ffc23d", "#ff7d6b", "#4fd0a0"


class Terminal:
    """what motor.py talks to, without a window"""
    def __init__(self):
        self.last = -1

    def say(self, s):
        print("   " + s, flush=True)

    def part(self, key):
        print("== " + t(system_language(), key), flush=True)

    def progress(self, v):
        if v is not None and int(v * 100) != self.last:
            self.last = int(v * 100)
            print(f"[{self.last}%]", flush=True)

    def stopped(self):
        return False


def window():
    import tkinter as tk
    from tkinter import filedialog, font, messagebox, ttk

    if os.name == "nt":
        try:
            import ctypes
            ctypes.windll.shcore.SetProcessDpiAwareness(1)
        except (AttributeError, OSError):
            pass
    root = tk.Tk()
    root.title("Infam2-Ounce Setup")
    root.configure(bg=NIGHT)
    k = max(1.0, root.winfo_fpixels("1i") / 96)
    px = lambda n: int(n * k)
    have = set(font.families(root))
    family = next((f for f in ("Segoe UI", "Noto Sans", "DejaVu Sans") if f in have), "TkDefaultFont")
    F = {n: (family, s, w) for n, s, w in (("title", 17, "bold"), ("body", 11, "normal"), ("bold", 11, "bold"), ("small", 9, "normal"), ("big", 13, "bold"))}
    style = ttk.Style(root)
    style.theme_use("clam")
    style.configure("B.Horizontal.TProgressbar", troughcolor=FIELD, background=CYAN, bordercolor=LINE, lightcolor=CYAN, darkcolor=CYAN, thickness=px(14))

    try:
        with open(MEMORY, encoding="utf-8") as f:
            kept = json.load(f)
    except (OSError, ValueError):
        kept = {}
    S = {"lang": kept.get("lang") or system_language(), "busy": False, "stop": False, "status": None, "needs": "", "look": 0, "pc": None, "page": None, "home": "", "card": True, "new": None, "have": None, "here": None}
    V = {n: tk.StringVar(value=kept.get(n, "")) for n in ("game", "update", "key", "dest")}
    q, words = queue.Queue(), []                      # words: (widget, key), said again when the language changes

    def tr(key, *a):
        return t(S["lang"], key, *a)

    def label(parent, key=None, style_="body", fg=INK, **kw):
        w = tk.Label(parent, bg=parent["bg"], fg=fg, font=F[style_], anchor="w", justify="left", **kw)
        if key:
            words.append((w, key))
        return w

    def button(parent, key, do, main=False):
        w = tk.Label(parent, bg=YELLOW if main else PANEL, fg=NIGHT if main else INK, font=F["big" if main else "body"], padx=px(26 if main else 12), pady=px(9 if main else 5),
                     cursor="hand2", highlightthickness=1, highlightbackground=YELLOW if main else LINE, takefocus=1, highlightcolor=CYAN)
        for e in ("<Button-1>", "<Return>", "<space>"):
            w.bind(e, lambda _e: w["state"] != "disabled" and do())
        w.bind("<Enter>", lambda _e: w["state"] != "disabled" and w.configure(bg="#ffd56e" if main else "#1c2650"))
        w.bind("<Leave>", lambda _e: w.configure(bg=YELLOW if main else PANEL))
        words.append((w, key))
        return w

    # -- the head
    head = tk.Frame(root, bg=PANEL)
    head.pack(fill="x")
    bolt = tk.Canvas(head, width=px(44), height=px(52), bg=PANEL, highlightthickness=0)
    bolt.create_polygon(*[px(n) for n in (26, 5, 9, 29, 20, 29, 15, 47, 35, 21, 23, 21, 31, 5)], fill=CYAN)
    bolt.pack(side="left", padx=(px(18), px(8)), pady=px(8))
    names = tk.Frame(head, bg=PANEL)
    names.pack(side="left")
    tk.Label(names, text="INFAM2-OUNCE", bg=PANEL, fg=INK, font=F["title"], anchor="w").pack(anchor="w")
    tk.Label(names, text=f"inFAMOUS 2 · Nintendo Switch 2 · {motor.version()}", bg=PANEL, fg=SOFT, font=F["small"], anchor="w").pack(anchor="w")
    chips = tk.Frame(head, bg=PANEL)
    chips.pack(side="right", padx=px(16))
    chip = {}
    for code, name in LANGS:
        c = tk.Label(chips, text=name, font=F["bold"], padx=px(8), pady=px(4), cursor="hand2", bg=PANEL)
        c.pack(side="left", padx=1)
        c.bind("<Button-1>", lambda _e, code=code: speak(code))
        chip[code] = c
    tk.Frame(root, bg=CYAN, height=px(2)).pack(fill="x")

    body = tk.Frame(root, bg=NIGHT)
    body.pack(fill="both", expand=True, padx=px(20), pady=px(12))
    fresh = tk.Frame(body, bg="#0f2a3a", highlightthickness=1, highlightbackground=CYAN)
    fresh_says = tk.Label(fresh, bg=fresh["bg"], fg=INK, font=F["bold"], anchor="w")
    fresh_says.pack(side="left", padx=px(10), pady=px(6))
    button(fresh, "news", lambda: steps("news")).pack(side="right", padx=px(8), pady=px(6))
    intro = label(body, "intro", "bold")
    intro.pack(anchor="w")
    note = tk.Frame(body, bg="#1b1a16", highlightthickness=1, highlightbackground=YELLOW)
    note.pack(fill="x", pady=(px(8), px(10)))
    warn = label(note, "warn", fg="#ffe3a3")
    warn.pack(anchor="w", padx=px(10), pady=px(7), fill="x")

    sheet = tk.Frame(body, bg=PANEL, highlightthickness=1, highlightbackground=LINE)      # shown in the place of the form

    def steps(kind=None):
        """help, news or next: a page of its own; None: back to the form"""
        for w in sheet.winfo_children():
            w.destroy()
        words[:] = [x for x in words if x[0].winfo_exists()]
        S["page"] = kind
        if not kind:
            sheet.pack_forget()
            grid.pack(fill="x", after=note)
            pc.pack(fill="x", pady=(px(2), px(10)), after=grid)
            fit()
            return
        grid.pack_forget()
        pc.pack_forget()
        sheet.pack(fill="both", expand=True, after=note, pady=(0, px(10)))
        new = S.get("new")
        label(sheet, style_="big", fg=GREEN if kind == "next" else CYAN, text=tr("new", new["version"]) if kind == "news" else tr("next" if kind == "next" else "help")).pack(
            anchor="w", padx=px(14), pady=(px(10), px(4)))
        if kind == "news":
            box = tk.Text(sheet, height=15, wrap="word", bg=FIELD, fg=INK, relief="flat", font=F["body"], highlightthickness=1, highlightbackground=LINE, padx=px(10), pady=px(8))
            box.insert("1.0", new["notes"])
            box.configure(state="disabled")
            box.pack(fill="both", expand=True, padx=px(14))
        else:
            lines = tr("help_text").split("|") if kind == "help" else tr("next_card" if S["card"] else "next_folder").split("|") + tr("next_play").split("|")
            for n, x in enumerate(lines, 1):
                r = tk.Frame(sheet, bg=PANEL)
                r.pack(fill="x", padx=px(14), pady=px(3))
                tk.Label(r, text=str(n), bg=CYAN, fg=NIGHT, font=F["bold"], width=2).pack(side="left", anchor="n", padx=(0, px(10)), pady=px(2))
                tk.Label(r, text=x, bg=PANEL, fg=INK, font=F["body"], anchor="w", justify="left", wraplength=px(820)).pack(side="left", fill="x")
            if kind == "next":
                label(sheet, "next_trouble", fg=YELLOW, wraplength=px(860)).pack(anchor="w", padx=px(14), pady=(px(6), 0))
        low = tk.Frame(sheet, bg=PANEL)
        low.pack(fill="x", padx=px(14), pady=px(10))
        if kind == "news":
            button(low, "get_new", lambda: renew(), True).pack(side="right")
        if kind == "next":
            button(low, "open_folder", lambda: show_folder(S["home"])).pack(side="right")
            button(low, "free", lambda: free()).pack(side="right", padx=px(8))
        if kind == "help":
            if S["pc"] and S["pc"][0][0] == "pc_linux_none":
                button(low, "turn_on", lambda: turn_on()).pack(side="right")
        button(low, "later" if kind == "news" else "back", lambda: steps()).pack(side="left")
        for w, key in words:
            if w.winfo_exists() and str(w).startswith(str(sheet)):
                w.configure(text=tr(key))
        fit()

    def turn_on():
        """WSL, by Windows' own installer; asked a second time after a restart that did not help: its page"""
        if kept.get("asked_wsl"):
            webbrowser.open(linux.LEARN)
            return
        if linux.turn_on():
            kept["asked_wsl"] = True
            remember()
            steps()
            show_status("turned_on", fg=YELLOW)

    def free():
        if S["busy"] or not messagebox.askyesno("Infam2-Ounce", tr("free_ask"), parent=root):
            return
        S["busy"] = True
        steps()
        show_status("free")

        def work():
            try:
                motor.free_space()
                q.put(("end", "freed", (), GREEN))
            except OSError as e:
                q.put(("end", "error", (str(e),), RED))
        threading.Thread(target=work, daemon=True).start()

    def show_folder(p):
        if os.name == "nt":
            os.startfile(p)
        else:
            subprocess.Popen(["xdg-open", p])

    def renew():
        """the new version, on the player's click; then this program ends and the new one opens"""
        if S["busy"]:
            return
        S.update(busy=True, stop=False)
        steps()
        go.configure(text=tr("stop"))
        show_status("updating")

        def work():
            try:
                q.put(("renewed", atualiza.fetch(S["new"], motor.WORK, On())))
            except Exception as e:                    # noqa: BLE001
                q.put(("end", "update_failed", (str(e),), RED))
        threading.Thread(target=work, daemon=True).start()

    # -- what to choose
    grid = tk.Frame(body, bg=NIGHT)
    grid.pack(fill="x")
    grid.columnconfigure(1, weight=1)
    hints, rows = {}, {}

    def pick(name, folder):
        types = {"game": [("PS3", "*.iso *.pkg"), ("*", "*")], "update": [("PKG", "*.pkg"), ("*", "*")], "key": [("dkey, key, ird, rap", "*.dkey *.key *.ird *.rap"), ("*", "*")]}
        at = V[name].get()
        at = at if os.path.isdir(at) else os.path.dirname(at)
        p = filedialog.askdirectory(parent=root, initialdir=at or None) if folder else filedialog.askopenfilename(parent=root, filetypes=types.get(name, []), initialdir=at or None)
        if p:
            V[name].set(os.path.normpath(p))

    for i, (name, ways) in enumerate((("game", "df"), ("update", "df"), ("key", "f"), ("dest", "d"))):
        a = label(grid, name, "bold")
        a.grid(row=i * 2, column=0, sticky="w", padx=(0, px(14)))
        e = tk.Entry(grid, textvariable=V[name], bg=FIELD, fg=INK, insertbackground=INK, relief="flat", font=F["body"], highlightthickness=1, highlightbackground=LINE, highlightcolor=CYAN,
                     disabledbackground=PANEL, disabledforeground=SOFT)
        e.grid(row=i * 2, column=1, sticky="ew", ipady=px(5))
        h = tk.Label(grid, bg=NIGHT, fg=SOFT, font=F["small"], anchor="w", justify="left")
        h.grid(row=i * 2 + 1, column=1, sticky="w", pady=(px(1), px(7)))
        hints[name] = h
        holds = tk.Frame(grid, bg=NIGHT)
        holds.grid(row=i * 2, column=2, padx=(px(8), 0), sticky="w")
        bs = [button(holds, "folder" if w == "d" else "file", lambda n=name, w=w: pick(n, w == "d")) for w in ways]
        for b in bs:
            b.pack(side="left", padx=(0, px(6)))
        rows[name] = (a, e, h, holds, bs)

    # -- this PC
    pc = tk.Frame(body, bg=PANEL, highlightthickness=1, highlightbackground=LINE)
    pc.pack(fill="x", pady=(px(2), px(10)))
    label(pc, "pc", "bold", CYAN).grid(row=0, column=0, sticky="w", padx=px(12), pady=(px(7), 0))
    pc_lines = []
    for i in range(3):
        w = tk.Label(pc, bg=PANEL, fg=INK, font=F["body"], anchor="w")
        w.grid(row=i + 1, column=0, sticky="w", padx=px(12), pady=(0, px(7) if i == 2 else 0))
        pc_lines.append(w)
    pc.columnconfigure(0, weight=1)
    side = tk.Frame(pc, bg=PANEL)
    side.grid(row=0, column=1, rowspan=4, padx=px(12))
    get = button(side, "get_docker", lambda: webbrowser.open(DOCKER_PAGE))
    turn = button(side, "turn_on", lambda: turn_on())
    again = button(side, "again", lambda: check())
    again.pack(side="right")

    # -- a build of before, when there is one
    fresh_on = tk.BooleanVar(value=False)
    had = tk.Frame(body, bg=NIGHT)
    had_says = tk.Label(had, bg=NIGHT, fg=GREEN, font=F["body"], anchor="w")
    had_says.pack(side="left")
    box = tk.Checkbutton(had, variable=fresh_on, bg=NIGHT, fg=INK, selectcolor=FIELD, activebackground=NIGHT, activeforeground=INK, font=F["body"], highlightthickness=0, bd=0, cursor="hand2")
    box.pack(side="right")
    words.append((box, "fresh"))

    def show_have():
        if S["have"]:
            had_says.configure(text=tr("have", S["have"]))
            had.pack(fill="x", pady=(0, px(8)), before=status)
        else:
            fresh_on.set(False)
            had.pack_forget()

    # -- the work
    status = tk.Label(body, bg=NIGHT, fg=INK, font=F["bold"], anchor="w", justify="left")
    status.pack(fill="x")
    bar = ttk.Progressbar(body, style="B.Horizontal.TProgressbar", maximum=1000)
    bar.pack(fill="x", pady=px(6))
    line = tk.Label(body, bg=NIGHT, fg=SOFT, font=F["small"], anchor="w", justify="left")
    line.pack(fill="x")
    foot = tk.Frame(body, bg=NIGHT)
    foot.pack(fill="x", side="bottom", pady=(px(8), 0))
    text = tk.Text(body, height=9, bg=FIELD, fg=SOFT, relief="flat", font=("Consolas" if os.name == "nt" else "DejaVu Sans Mono", 9), state="disabled", highlightthickness=1, highlightbackground=LINE)

    def details():
        if text.winfo_ismapped():
            text.pack_forget()
        else:
            text.pack(fill="both", expand=True, pady=(px(6), 0))
            fit()
    button(foot, "logs", lambda: send_logs()).pack(side="left")
    button(foot, "details", details).pack(side="left", padx=px(8))
    button(foot, "help", lambda: steps(None if S["page"] == "help" else "help")).pack(side="left")
    go = button(foot, "start", lambda: start(), True)
    go.pack(side="right")

    def fit():
        root.update_idletasks()
        root.minsize(px(900), 0)
        root.geometry(f"{max(root.winfo_width(), px(940))}x{root.winfo_reqheight()}")

    def show_status(key=None, *a, fg=INK):
        S["status"] = (key, a, fg)
        status.configure(text=tr(key, *a) if key else "", fg=fg)
        root.after(60, lambda: root.winfo_reqheight() > root.winfo_height() > 1 and fit())      # a long one takes two lines

    def show_hints():
        kind = S["needs"]
        for n in ("game", "update", "dest"):
            if n == "dest" and S["here"]:
                hints[n].configure(text=tr("dest_has", S["here"]), fg=GREEN)
            elif n != "game" or not V["game"].get():
                hints[n].configure(text=tr(n + "_hint"), fg=SOFT)
        for w in rows["key"][:4]:
            w.grid() if kind else w.grid_remove()
        hints["key"].configure(text=tr("key_rap" if kind == "rap" else "key_iso"), fg=YELLOW)

    def show_pc():
        colour, sign = {"ok": GREEN, "warn": YELLOW, "bad": RED}, {"ok": "✓", "warn": "!", "bad": "✗"}
        for w, x in zip(pc_lines, S["pc"] or []):
            w.configure(text=f"{sign[x[1]]}  {tr(x[0])}{': ' + x[2] if x[2] else ''}", fg=colour[x[1]])
        if S["pc"] and S["pc"][0][0] == "pc_docker_none":
            get.pack(side="left", padx=(0, px(8)))
        else:
            get.pack_forget()
        if S["pc"] and S["pc"][0][0] == "pc_linux_none":
            turn.pack(side="left", padx=(0, px(8)))
        else:
            turn.pack_forget()

    def speak(code):
        S["lang"] = code
        for w, key in words:
            w.configure(text=tr("stop") if w is go and S["busy"] else tr(key))
        for c, w in chip.items():
            w.configure(bg=CYAN if c == code else PANEL, fg=NIGHT if c == code else SOFT)
        show_hints()
        show_pc()
        show_have()
        if S.get("copy"):
            hints["game"].configure(text=tr(*S["copy"][0]), fg=S["copy"][1])
        if S["new"]:
            fresh_says.configure(text=tr("new", S["new"]["version"]))
        if S["page"]:
            steps(S["page"])
        if S["status"] and S["status"][0]:
            show_status(S["status"][0], *S["status"][1], fg=S["status"][2])
        remember()
        fit()

    def remember():
        try:
            os.makedirs(motor.WORK, exist_ok=True)
            with open(MEMORY, "w", encoding="utf-8") as f:
                json.dump({"lang": S["lang"], "asked_wsl": bool(kept.get("asked_wsl")), **{n: v.get() for n, v in V.items()}}, f)
        except OSError:
            pass

    def check():
        source = V["game"].get().strip()

        def work():
            q.put(("pc", motor.check_pc(source)))
            q.put(("have", motor.last_build()))
        threading.Thread(target=work, daemon=True).start()

    def look_dest(*_):
        d = V["dest"].get().strip()
        S["here"] = motor.on_card(d) if d else None
        show_hints()

    def look(*_):
        S["look"] += 1
        me, path = S["look"], V["game"].get().strip()
        S["copy"], S["needs"] = None, ""
        if not path:
            show_hints()
            return
        hints["game"].configure(text=tr("looking"), fg=SOFT)

        def work():
            time.sleep(.4)
            if me != S["look"]:
                return
            try:
                q.put(("copy", me, motor.look(path)))
            except Exception as e:                    # noqa: BLE001 (whatever a broken file does, the window says so)
                q.put(("copy", me, {"problem": str(e) or type(e).__name__}))
            q.put(("pc", motor.check_pc(path)))       # an image takes more space than a folder
        threading.Thread(target=work, daemon=True).start()

    class On:
        said = 0.0

        def say(self, s):
            q.put(("say", s))

        def part(self, key):
            q.put(("part", key))

        def progress(self, v):
            q.put(("bar", v))

        def stopped(self):
            return S["stop"]

    def start():
        if S["busy"]:
            S["stop"] = True
            return
        for n, key in (("game", "need_game"), ("dest", "need_dest")):
            if not V[n].get().strip():
                show_status(key, fg=YELLOW)
                return
        if S.get("copy") and S["copy"][1] == RED:
            return
        S.update(busy=True, stop=False)
        steps()
        remember()
        go.configure(text=tr("stop"))
        fresh, S["have"] = fresh_on.get(), None if fresh_on.get() else S["have"]
        show_status("again_build" if S["have"] else "first")
        a = [V[n].get().strip() for n in ("game", "update", "key", "dest")]
        if not S["needs"]:
            a[2] = ""

        def work():
            try:
                q.put(("end", "done", (motor.everything(On(), *a, fresh),), GREEN))
            except motor.Stopped:
                q.put(("end", "stopped", (), YELLOW))
            except motor.Fail as e:
                q.put(("end", e.key, (e.more,), RED))
            except Exception as e:                    # noqa: BLE001
                q.put(("end", "error", (f"{type(e).__name__}: {e}",), RED))
        threading.Thread(target=work, daemon=True).start()

    def send_logs():
        d = filedialog.askdirectory(parent=root, title=tr("logs_pick"))
        if not d:
            return

        def work():
            try:
                q.put(("logs", registros.collect(d)[0], True))
            except ValueError:
                q.put(("logs", registros.collect(None)[0], False))
            except OSError as e:
                q.put(("end", "error", (str(e),), RED))
        threading.Thread(target=work, daemon=True).start()

    def tick():
        try:
            while True:
                m = q.get_nowait()
                if m[0] == "say":
                    line.configure(text=m[1][:150])
                    text.configure(state="normal")
                    text.insert("end", m[1] + "\n")
                    if int(text.index("end").split(".")[0]) > 2000:
                        text.delete("1.0", "500.0")
                    text.see("end")
                    text.configure(state="disabled")
                elif m[0] == "part":
                    show_status(m[1])
                elif m[0] == "bar" and m[1] is not None:
                    bar.configure(value=m[1] * 1000)
                elif m[0] == "pc":
                    S["pc"] = m[1]
                    show_pc()
                    fit()
                elif m[0] == "have":
                    if not S["busy"]:
                        S["have"] = m[1]
                        show_have()
                        fit()
                elif m[0] == "copy" and m[1] == S["look"]:
                    i = m[2]
                    if i.get("problem"):
                        S["copy"] = (("copy_bad", i["problem"]), RED)
                    else:
                        S["copy"] = (("copy_ok", f"{i['title']} {i['region']}, {i['bytes'] / (1 << 30):.1f} GB"), GREEN)
                        S["needs"] = "rap" if "rap" in i["needs"] else "iso" if i["needs"] else ""
                    show_hints()
                    hints["game"].configure(text=tr(*S["copy"][0]), fg=S["copy"][1], wraplength=px(560))
                    fit()
                elif m[0] == "end":
                    S["busy"] = False
                    go.configure(text=tr("start"))
                    show_status(m[1], *m[2], fg=m[3])
                    line.configure(text="")
                    if m[1] == "done":
                        S["home"] = V["dest"].get().strip()
                        S["card"] = os.path.dirname(os.path.abspath(S["home"])) == os.path.abspath(S["home"])      # a drive's root
                        steps("next")
                    look_dest()
                    check()
                elif m[0] == "new" and m[1]:
                    S["new"] = m[1]
                    fresh_says.configure(text=tr("new", m[1]["version"]))
                    fresh.pack(fill="x", pady=(0, px(8)), before=intro)
                    fit()
                elif m[0] == "renewed":
                    app = [sys.executable] if motor.FROZEN else [sys.executable, os.path.join(motor.ROOT, "switch2", "app", "infam2.py")]
                    tool = [os.path.join(m[1], "infam2-tools.exe")] if motor.FROZEN and os.name == "nt" else [os.path.join(m[1], "infam2-tools")] if motor.FROZEN else [sys.executable]
                    subprocess.Popen([*tool, "-I", os.path.join(m[1], "switch2", "app", "atualiza.py"), motor.ROOT, m[1], str(os.getpid()), *app], cwd=m[1], **motor.NO_WINDOW)
                    remember()
                    root.destroy()
                    return
                elif m[0] == "logs":
                    if messagebox.askyesno("Infam2-Ounce", ("" if m[2] else tr("logs_none") + "\n\n") + tr("logs_done", m[1]), parent=root):
                        if os.name == "nt":
                            subprocess.Popen(["explorer", "/select,", m[1]])
                        webbrowser.open(REPO + "/issues/new?" + urllib.parse.urlencode({"title": f"[{motor.version()}] ", "body": f"Version {motor.version()}\n\n(.zip)\n"}))
        except queue.Empty:
            pass
        S["next"] = root.after(80, tick)

    def leave():
        if S["busy"] and not messagebox.askyesno("Infam2-Ounce", tr("quit"), parent=root):
            return
        S["stop"] = True
        remember()
        root.after(700 if S["busy"] else 0, root.destroy)

    def wrap(_e=None):
        w = body.winfo_width()
        if w > 100:
            for x in (status, line):
                x.configure(wraplength=w)
            warn.configure(wraplength=w - px(24))

    root.protocol("WM_DELETE_WINDOW", leave)
    body.bind("<Configure>", wrap)
    V["game"].trace_add("write", look)
    V["dest"].trace_add("write", look_dest)
    speak(S["lang"])
    check()
    look()
    look_dest()
    said = os.path.join(motor.WORK, "update.txt")          # what the change to this version came to
    if os.path.isfile(said):
        with open(said, encoding="utf-8") as f:
            how = f.read()
        os.remove(said)
        show_status(*(("updated",) if how == "ok" else ("update_failed", how[6:])), fg=GREEN if how == "ok" else RED)

    def ask():
        try:
            q.put(("new", atualiza.newest(motor.version())))
        except Exception:                              # noqa: BLE001 (no internet, or no page: nothing to say)
            pass
    threading.Thread(target=ask, daemon=True).start()
    tick()
    return root


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game")
    ap.add_argument("--update", default="")
    ap.add_argument("--key", default="")
    ap.add_argument("--to")
    ap.add_argument("--fresh", action="store_true", help="build everything again, whatever the last build left")
    ap.add_argument("--logs")
    a = ap.parse_args()
    lang = system_language()
    if a.logs:
        try:
            print(registros.collect(a.logs)[0])
        except ValueError:
            sys.exit(t(lang, "logs_none"))
    elif a.game or a.to:
        if not (a.game and a.to):
            ap.error("--game and --to go together")
        try:
            print(t(lang, "done", motor.everything(Terminal(), a.game, a.update, a.key, a.to, a.fresh)))
            print(t(lang, "done_how"))
        except motor.Fail as e:
            sys.exit(t(lang, e.key, e.more) + (f"\n{e.more}" if e.key == "build_failed" else ""))
    else:
        window().mainloop()


if __name__ == "__main__":
    main()
