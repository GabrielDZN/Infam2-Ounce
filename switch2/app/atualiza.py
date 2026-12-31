"""A newer version of the port, from its page on GitHub: what it brings, and putting it over this one. Only on the player's click.
As a script (the new version's own copy of it):  atualiza.py <port folder> <new files> <pid that must end> [program to start again]"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile

REPO = "GabrielDZN/Infam2-Ounce"
ASSET = "Infam2-Ounce-Setup.zip"
KEEP = {"work", "game", "eboot", "deps", "dlc", "sony files", ".git"}     # what the player's PC made: never touched
HEAD = {"User-Agent": "Infam2-Ounce-Setup", "Accept": "application/vnd.github+json"}


def number(v):
    return tuple(int(x) for x in re.findall(r"\d+", v)[:3])


def newest(have, get=None):
    """None, or {version, notes, url, size, digest} of the newest release above `have`; notes: of every version in between"""
    if get is None:
        def get():
            with urllib.request.urlopen(urllib.request.Request(f"https://api.github.com/repos/{REPO}/releases?per_page=20", headers=HEAD), timeout=15) as r:
                return json.load(r)
    found = [r for r in get() if not r.get("draft") and number(r["tag_name"]) > number(have)]
    found.sort(key=lambda r: number(r["tag_name"]), reverse=True)
    for r in found:
        for a in r["assets"]:
            if a["name"] == ASSET:
                notes = "\n\n".join(f"{x['tag_name'].lstrip('v')}\n{plain(x.get('body') or '')}" for x in found)
                return {"version": r["tag_name"].lstrip("v"), "notes": notes, "url": a["browser_download_url"], "size": a["size"], "digest": a.get("digest") or ""}
    return None


def plain(text):
    """the release's Markdown without its signs"""
    text = re.sub(r"!\[[^\]]*\]\([^)]*\)|<[^>]+>", "", text.replace("\r", ""))
    text = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", text)
    text = re.sub(r"(?m)^#+\s*", "", text)
    text = re.sub(r"(?m)^(\s*)[-*]\s+", "\\1\u2022 ", text)
    return re.sub(r"\*\*|`", "", text).strip()


def fetch(new, work, on):
    """the new version unpacked under work/update; returns its folder"""
    if not new["url"].startswith(f"https://github.com/{REPO}/releases/download/"):
        raise OSError("unexpected address")
    top = os.path.join(work, "update")
    shutil.rmtree(top, ignore_errors=True)
    os.makedirs(top)
    path, h, done = os.path.join(top, ASSET), hashlib.sha256(), 0
    with urllib.request.urlopen(urllib.request.Request(new["url"], headers={"User-Agent": HEAD["User-Agent"]}), timeout=60) as r, open(path, "wb") as f:
        while True:
            b = r.read(1 << 20)
            if not b:
                break
            f.write(b)
            h.update(b)
            done += len(b)
            on.progress(done / max(1, new["size"]))
    if done != new["size"] or new["digest"].startswith("sha256:") and new["digest"][7:] != h.hexdigest():
        raise OSError("the download is not whole")
    with zipfile.ZipFile(path) as z:
        z.extractall(top)                       # (zipfile keeps every name inside `top`)
    os.remove(path)
    inner = [os.path.join(top, d) for d in os.listdir(top)]
    if len(inner) != 1 or not os.path.isfile(os.path.join(inner[0], "switch2", "app", "atualiza.py")):
        raise OSError("not a version of this program")
    return inner[0]


def running(pid):
    if os.name == "nt":
        import ctypes
        h = ctypes.windll.kernel32.OpenProcess(0x00100000, False, pid)            # SYNCHRONIZE
        if not h:
            return False
        ended = ctypes.windll.kernel32.WaitForSingleObject(h, 500) == 0
        ctypes.windll.kernel32.CloseHandle(h)
        return not ended
    try:
        os.kill(pid, 0)
    except OSError:
        return False
    time.sleep(.2)
    return True


def replace(root, new):
    """new's files and folders in the place of root's; a folder is put aside first, so a failure can be undone"""
    aside, moved = os.path.join(root, "work", "update-old"), []
    shutil.rmtree(aside, ignore_errors=True)
    os.makedirs(aside)
    try:
        for name in sorted(os.listdir(new)):
            if name.lower() in KEEP:
                continue
            here = os.path.join(root, name)
            if os.path.lexists(here):
                for tries in range(20):          # (a virus scanner may hold a file for a moment)
                    try:
                        os.rename(here, os.path.join(aside, name))
                        break
                    except OSError:
                        if tries == 19:
                            raise
                        time.sleep(.5)
            moved.append(name)
            shutil.copytree(os.path.join(new, name), here) if os.path.isdir(os.path.join(new, name)) else shutil.copy2(os.path.join(new, name), here)
    except OSError:
        for name in reversed(moved):
            here, old = os.path.join(root, name), os.path.join(aside, name)
            shutil.rmtree(here, ignore_errors=True) if os.path.isdir(here) else os.path.isfile(here) and os.remove(here)
            if os.path.lexists(old):
                os.rename(old, here)
        raise
    shutil.rmtree(aside, ignore_errors=True)


def main():
    root, new, pid, again = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4:]
    for _ in range(240):
        if not running(pid):
            break
    note = os.path.join(root, "work", "update.txt")
    try:
        replace(root, new)
        text = "ok"
    except OSError as e:
        text = f"error {e}"
    with open(note, "w", encoding="utf-8") as f:
        f.write(text)
    if again:
        subprocess.Popen(again, cwd=root)


if __name__ == "__main__":
    main()
