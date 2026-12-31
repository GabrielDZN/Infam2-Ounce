"""The logs of the console and of this PC in one .zip that can be shown to others, with a page that sums them up."""
import html
import os
import re
import time
import zipfile

import motor

BIG = 6 << 20                                       # of a longer text: its beginning and its end
TAKE = re.compile(r"^(partida-|resumo-|queda-|captura-).*\.(tsv|txt)$|^(stderr|fault|hb-sens)\.log(\.prev)?$|^saida\.txt$")
# (left out: profiles, PGO counters and name lists, which are made from the game's program)


def clean(text):
    """no user names, e-mail or network addresses"""
    home = os.path.expanduser("~")
    for h in {home, home.replace("\\", "/"), home.replace("\\", "\\\\")}:
        if len(h) > 3:
            text = text.replace(h, "<home>")
    text = re.sub(r"(?i)([\\/]Users[\\/])[^\\/\s\"']+", r"\1<user>", text)
    text = re.sub(r"(/home/)[^/\s\"']+", r"\1<user>", text)
    text = re.sub(r"[\w.+-]+@[\w-]+\.[\w.]+", "<e-mail>", text)
    return re.sub(r"\b(?:\d{1,3}\.){3}\d{1,3}(?::\d+)?\b(?!\.)", "<ip>", text)


def find(folder):
    """the console's logs folder in what the player chose: the card, a copy of it, or the folder itself"""
    for p in ("", "logs", "infamous2-port/logs", "switch/infamous2-port/logs"):
        d = os.path.join(folder, *p.split("/")) if p else folder
        try:
            if any(TAKE.match(f) for f in os.listdir(d)):
                return d
        except OSError:
            pass
    return None


def read(path):
    with open(path, "rb") as f:
        size = os.path.getsize(path)
        if size <= BIG:
            return f.read().decode("utf-8", "replace")
        a = f.read(BIG // 4)
        f.seek(size - BIG * 3 // 4)
        return a.decode("utf-8", "replace") + f"\n\n[... {size - BIG} bytes ...]\n\n" + f.read().decode("utf-8", "replace")


def session(text):
    """a partida-*.tsv: {head: {}, cols: [], rows: [[float]], events: [(t, text)], ended: bool}"""
    s = {"head": {}, "set": [], "cols": [], "rows": [], "events": [], "ended": False}
    for l in text.splitlines():
        f = l.split("\t")
        if l.startswith("#a\t"):
            s["set"].append(l[3:])
        elif l.startswith("#e\t") and len(f) > 2:
            s["events"].append((float(f[1] or 0), f[2]))
        elif l.startswith("#fim"):
            s["ended"] = True
        elif l.startswith("#"):
            if len(f) > 1:
                s["head"][f[0][1:]] = f[1]
        elif f[0] == "t_s":
            s["cols"] = f
        elif s["cols"]:
            try:
                s["rows"].append([float(x) if x else None for x in f])
            except ValueError:
                pass
    return s


def chart(t, series, top, unit, events):
    """an SVG of lines over time; series: [(name, colour, values)]"""
    w, h, left = 1000, 170, 46
    end = max(t[-1], 1)
    out = [f'<svg viewBox="0 0 {w} {h + 26}" role="img">']
    for k in range(5):
        y = h - h * k / 4
        out.append(f'<line x1="{left}" x2="{w}" y1="{y:.0f}" y2="{y:.0f}" class="g"/><text x="{left - 6}" y="{y + 4:.0f}" text-anchor="end">{top * k / 4:.0f}</text>')
    for k in range(7):
        x, s = left + (w - left) * k / 6, end * k / 6
        out.append(f'<text x="{x:.0f}" y="{h + 18}" text-anchor="{"end" if k == 6 else "start" if not k else "middle"}">{int(s) // 60}:{int(s) % 60:02d}</text>')
    for at, what in events:
        x = left + (w - left) * min(at / end, 1)
        out.append(f'<line x1="{x:.1f}" x2="{x:.1f}" y1="0" y2="{h}" class="e"><title>{html.escape(what)}</title></line>')
    for name, colour, v in series:
        step = max(1, len(t) // 900)
        pts = " ".join(f"{left + (w - left) * a / end:.1f},{h - h * min(b, top) / top:.1f}" for a, b in list(zip(t, v))[::step] if b is not None)
        out.append(f'<polyline points="{pts}" fill="none" stroke="{colour}" stroke-width="1.6"><title>{html.escape(name)} ({unit})</title></polyline>')
    key = "".join(f'<span><i style="background:{c}"></i>{html.escape(n)} ({unit})</span>' for n, c, _ in series)
    return "".join(out) + f'</svg><p class="k">{key}</p>'


def percent_low(rows, i):
    v = sorted(r[i] for r in rows if r[i])
    return sum(v[:max(1, len(v) // 100)]) / max(1, len(v) // 100) if v else 0


def page(sessions, others):
    css = ("body{font:16px/1.5 system-ui,sans-serif;background:#0b0f20;color:#dfe7fb;margin:0;padding:24px;max-width:1080px;margin:auto}h1{margin:.2em 0}"
           "h2{color:#58d3ff;margin-top:2em;border-bottom:1px solid #26335f}svg{width:100%;height:auto}svg text{fill:#93a3cc;font-size:12px}.g{stroke:#202b52}"
           ".e{stroke:#ffc23d;stroke-dasharray:3 3}.k span{margin-right:18px}.k i{display:inline-block;width:12px;height:12px;border-radius:3px;margin-right:6px}"
           "table{border-collapse:collapse;margin:10px 0}td,th{padding:4px 14px 4px 0;text-align:left;vertical-align:top}.bad{color:#ff7d6b}pre{white-space:pre-wrap;"
           "background:#121935;padding:12px;border-radius:8px;overflow:auto;max-height:420px}summary{cursor:pointer}")
    b = [f"<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'><title>inFAMOUS 2 logs</title><style>{css}</style><h1>inFAMOUS 2 · Switch 2</h1>"]
    for name, s in sessions:
        r, c = s["rows"], {n: i for i, n in enumerate(s["cols"])}
        play = [x for x in r if x[c["fps"]]]
        b.append(f"<h2>{html.escape(name)}</h2>")
        if not s["ended"]:
            b.append("<p class=bad>This session has no normal end: the game crashed, froze or lost power.</p>")
        if len(play) < 5:
            b.append("<p>Too short to sum up.</p>")
            continue
        avg = lambda n: sum(x[c[n]] or 0 for x in play) / len(play)
        t = [x[0] for x in r]
        col = lambda n: [x[c[n]] for x in r]
        batt = [x[c["bateria"]] for x in r if x[c["bateria"]]]
        rows = [("version", " ".join((s["head"].get("versao", "?"), "· system", s["head"].get("sistema", "?")))), ("time", f"{int(t[-1]) // 60} min"),
                ("fps", f"{avg('fps'):.1f} on average, {percent_low(play, c['fps']):.0f} in the slowest 1% of the seconds"),
                ("long frames", f"{sum(x[c['travadas']] or 0 for x in r):.0f} of 0.1 s or more"), ("GPU", f"{avg('gpu_ms'):.1f} ms a frame, {avg('gpu_pct'):.0f}% busy"),
                ("main / draw task", f"{avg('principal'):.0f}% / {avg('desenho'):.0f}% of a core"), ("hottest", f"{max(x[c['temp_c']] or 0 for x in r):.0f} °C"),
                ("battery", f"{batt[0]:.0f}% to {batt[-1]:.0f}%" if batt else "?")]
        b.append("<table>" + "".join(f"<tr><th>{k}<td>{html.escape(v)}" for k, v in rows) + "</table>")
        b.append(chart(t, [("fps", "#58d3ff", col("fps"))], 60, "fps", s["events"]))
        b.append(chart(t, [("GPU", "#4fd0a0", col("gpu_pct")), ("main task", "#ff7d6b", col("principal")), ("draw task", "#ffc23d", col("desenho"))], 100, "%", s["events"]))
        slow = sorted(play, key=lambda x: x[c["fps"]])[:8]
        b.append("<details><summary>slowest seconds, events and settings</summary><table><tr><th>at<th>fps<th>draws<th>GPU ms<th>place" + "".join(
            f"<tr><td>{int(x[0]) // 60}:{int(x[0]) % 60:02d}<td>{x[c['fps']]:.0f}<td>{x[c['desenhos']] or 0:.0f}<td>{x[c['gpu_ms']] or 0:.1f}<td>" +
            (f"{x[c['x']]:.0f}, {x[c['y']]:.0f}, {x[c['z']]:.0f}" if x[c["x"]] is not None else "") for x in slow) + "</table><pre>" +
            html.escape("\n".join(f"{int(a) // 60}:{int(a) % 60:02d}  {w}" for a, w in s["events"]) + "\n\n" + "\n".join(s["set"])) + "</pre></details>")
    for name, text in others:
        b.append(f"<h2>{html.escape(name)}</h2><pre>{html.escape(text[-60000:])}</pre>")
    return "".join(b)


def collect(folder, out_dir=None):
    """-> (zip path, how many of the console's files). ValueError when the folder holds no logs of the game."""
    logs = find(folder) if folder else None
    if folder and not logs:
        raise ValueError("no logs")
    out = os.path.join(out_dir or motor.ROOT, time.strftime("logs-infam2-%Y%m%d-%H%M%S.zip"))
    sessions, others, n = [], [], 0
    with zipfile.ZipFile(out + ".part", "w", zipfile.ZIP_DEFLATED) as z:
        for f in sorted(os.listdir(logs)) if logs else []:
            if not TAKE.match(f):
                continue
            text = clean(read(os.path.join(logs, f)))
            z.writestr("console/" + f, text)
            n += 1
            if f.startswith("partida-"):
                sessions.append((f[:-4], session(text)))
            elif f.startswith(("resumo-", "queda-")):
                others.append((f, text))
        for f in ("env.txt", "env-286.txt"):
            p = os.path.join(os.path.dirname(logs), f) if logs else ""
            if os.path.isfile(p):
                z.writestr("console/" + f, clean(read(p)))
        d = os.path.join(motor.WORK, "logs")
        for f in sorted(os.listdir(d))[-12:] if os.path.isdir(d) else []:
            if f.endswith(".log"):
                z.writestr("pc/" + f, clean(read(os.path.join(d, f))))
        z.writestr("pc/pc.txt", "\n".join([f"version {motor.version()}", *(f"{a}: {b} {c}" for a, b, c in motor.check_pc())]))
        z.writestr("REPORT.html", page(sessions[::-1], others[::-1]))
    os.replace(out + ".part", out)
    return out, n
