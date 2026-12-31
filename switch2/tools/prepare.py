#!/usr/bin/env python3
"""Prepare any copy of inFAMOUS 2 for the Switch 2 build, on Windows or Linux. No RPCS3 is needed.

    python switch2/tools/prepare.py --source <folder | .iso | .pkg> [--update <folder | .pkg>] [--key <file>] [--check]

--source  your copy, as tools/game_source.py (the PC port's Setup) reads it: the folder that holds PS3_GAME, a disc image
          (decrypted, or encrypted with its key), the PSN version's NPUA80638 / NPEA00318 folder, or its .pkg.
--update  the game's update, when you have it: its folder (dev_hdd0/game/<title>), a folder of .pkg files, or one .pkg.
          Without it the update comes from Sony's server, for every disc and for NPUA80638.
--key     what unlocks the copy: a .dkey / .key / .ird file for an encrypted image, or your .rap for a PSN copy.
--check   only look at the copy, write nothing.

The copy is only read. Written, all gitignored and never to be shared: game/disc (an image or a package unpacked),
game/dev_hdd0/game/<title> (the update), game/dev_flash (three firmware modules), eboot/EBOOT_upd104.elf, work/fw/*.prx,
and work/prepared.json: where each of them is, for switch2/app. Lines "  progress: N% what" are for the app.
The last line of a failure is "error: <why>".
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TOOLS = os.path.join(ROOT, "tools")
sys.path[:0] = [HERE, TOOLS]
import game_source                                                                       # noqa: E402
import sony_files                                                                        # noqa: E402
import prepare_psn                                                                       # noqa: E402
from prepare_psn import FW_MODULES, PPU_HASH, ppu_hash                                    # noqa: E402

PS3TOOL = os.path.join(TOOLS, "ps3tool.py")
NEEDED = ("EBOOT.BIN", "cache/psarc/core.psarc", "cache/psarc/music.psarc",
          "cache/psarc/install1/infamous1.psarc_s", "cache/psarc/install2/infamous2.psarc_s")


class Fail(Exception):
    pass


def say(s):
    print(s, flush=True)


def ps3tool(*args, rap=None):
    env = dict(os.environ)
    if rap:
        env["PS3_RAP_DIR"] = os.path.dirname(os.path.abspath(rap))
    return subprocess.run([sys.executable, "-I", PS3TOOL, *args], env=env).returncode


def version_of(folder):
    s = game_source.sfo_file(os.path.join(folder, "PARAM.SFO")) or {}
    return str(s.get("TITLE_ID", "")), str(s.get("APP_VER", ""))


def look(path):
    src = game_source.info(path)
    if src["problem"]:
        raise Fail(src["problem"])
    if src["kind"] == "folder":
        usr = os.path.join(src["game_root"], "USRDIR")
        missing = [f for f in NEEDED if not os.path.isfile(os.path.join(usr, *f.split("/")))]
        if missing:
            raise Fail("the copy is not whole, these files are missing in USRDIR: " + ", ".join(missing))
    return src


def unpack_updates(pkgs, title, dst):
    """packages in the order of their versions, one over the other, as a PS3 installs them"""
    def order(p):
        m = re.search(r"-A(\d{4})-", os.path.basename(p))
        return (m.group(1) if m else "0000", os.path.basename(p))
    pkgs = [p for p in sorted(pkgs, key=order) if game_source.pkg_header(p)[7:16] == title]
    if not pkgs:
        raise Fail(f"none of the .pkg files is an update of {title}")
    stage = os.path.join(ROOT, "work", "update-unpack")
    for p in pkgs:
        say(f"  unpacking {os.path.basename(p)}")
        shutil.rmtree(stage, ignore_errors=True)
        if ps3tool("pkg", p, stage):
            raise Fail(f"{os.path.basename(p)} could not be unpacked")
        inner = os.path.join(stage, title)
        sony_files.merge_tree(inner if os.path.isdir(inner) else stage, dst)
    shutil.rmtree(stage, ignore_errors=True)


def update_from(path, title, want, dst):
    if os.path.isfile(path):
        unpack_updates([path], title, dst)
    else:
        folder = path if os.path.isfile(os.path.join(path, "PARAM.SFO")) else os.path.join(path, title)
        if os.path.isfile(os.path.join(folder, "PARAM.SFO")):
            t, v = version_of(folder)
            if t != title:
                raise Fail(f"this update is for {t}, and your copy is {title}")
            say(f"  copying your update ({t} {v})")
            prepare_psn.merge_tree(folder, dst)          # copied: the one of sony_files moves the files
        else:
            pkgs = [os.path.join(b, f) for b, _, fs in os.walk(path) for f in fs if f.lower().endswith(".pkg")]
            if not pkgs:
                raise Fail("the update folder holds neither a PARAM.SFO nor .pkg files")
            unpack_updates(pkgs, title, dst)
    t, v = version_of(dst)
    if v != want:
        raise Fail(f"with your update the game is version {v or '?'}, and the port needs {want}. Leave the update empty to get it from Sony")


def psn_update(src, dst):
    """NPUA80638's two updates, from Sony (prepare_psn.py's list)"""
    dl = os.path.join(ROOT, "work", "sony-downloads")
    os.makedirs(dl, exist_ok=True)
    pkgs = []
    for _, size, sha1, name in prepare_psn.PATCHES:
        prepare_psn.download(prepare_psn.BASE + name, os.path.join(dl, name), size, sha1)
        pkgs.append(os.path.join(dl, name))
    unpack_updates(pkgs, src["title"], dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--source", required=True)
    ap.add_argument("--update")
    ap.add_argument("--key")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()

    say("== your copy")
    src = look(a.source)
    title, psn = src["title"], src["layout"] == "psn"
    say(f"  {title} ({src['region']} {'digital' if psn else 'disc'}), {src['kind']}, {src['bytes'] / (1 << 30):.1f} GB")
    if a.check:
        return
    root = src.get("game_root")
    if src["kind"] != "folder":
        cmd = [sys.executable, "-I", os.path.join(TOOLS, "game_source.py"), "import", a.source, "--game", os.path.join(ROOT, "game"), "--ps3tool", PS3TOOL]
        if a.key:
            cmd += ["--rap" if psn else "--disc-key", a.key]
        if subprocess.run(cmd).returncode:
            raise Fail("your copy could not be unpacked (the lines above say why)")
        root = os.path.join(ROOT, "game", "disc", "PS3_GAME")

    want = "01.03" if psn else "01.04"
    update = os.path.join(ROOT, "game", "dev_hdd0", "game", title)
    say(f"== the game's update {want}")
    if version_of(update)[1] == want and os.path.isfile(os.path.join(update, "USRDIR", "EBOOT.BIN")) and not a.update:
        say("  already here")
    elif a.update:
        update_from(a.update, title, want, update)
    elif psn and src["app_ver"] == want:
        update = root          # a digital copy that was updated holds its update itself
        say("  already in your copy")
    elif psn and title == prepare_psn.TITLE:
        psn_update(src, update)
    elif psn:
        raise Fail(f"your copy is version {src['app_ver']}, and the update of {title} is not known here: choose it in the update field "
                   "(the .pkg files, or the folder of an installed update)")
    elif subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "sony_files.py"), "update", "--root", ROOT, "--title", title]).returncode:
        raise Fail("the update could not be downloaded from Sony (the lines above say why)")

    say("== the PS3 firmware modules")
    if subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "sony_files.py"), "firmware", "--root", ROOT]).returncode:
        raise Fail("the firmware modules could not be downloaded from Sony (the lines above say why)")
    fw = os.path.join(ROOT, "work", "fw")
    os.makedirs(fw, exist_ok=True)
    for m in FW_MODULES:
        out = os.path.join(fw, m + ".prx")
        if not os.path.isfile(out):
            if ps3tool("decrypt", os.path.join(sony_files.fw_dir(ROOT), m + ".sprx"), out + ".part"):
                raise Fail(f"{m}.sprx could not be decrypted")
            os.replace(out + ".part", out)

    say("== the game's program")
    elf = os.path.join(ROOT, "eboot", "EBOOT_upd104.elf")
    os.makedirs(os.path.dirname(elf), exist_ok=True)
    if not (os.path.isfile(elf) and ppu_hash(elf) == PPU_HASH):
        if ps3tool("decrypt", os.path.join(update, "USRDIR", "EBOOT.BIN"), elf + ".part", rap=a.key if psn else None):
            raise Fail("the game's program could not be unlocked" + (": it needs your license, the .rap file of this copy" if psn else ""))
        os.replace(elf + ".part", elf)
    if ppu_hash(elf) != PPU_HASH:
        raise Fail("the game's program is not the version this port is made for")
    say("  ok: the version this port is made for")
    with open(os.path.join(ROOT, "work", "prepared.json"), "w", encoding="utf-8") as f:
        json.dump({"title": title, "layout": src["layout"], "game": os.path.abspath(root), "update": os.path.abspath(update),
                   "flash": os.path.join(ROOT, "game", "dev_flash"), "eboot": elf, "source": os.path.abspath(a.source)}, f, indent=1)
    say("  progress: 100% your copy is ready")


if __name__ == "__main__":
    try:
        main()
    except (Fail, game_source.Fail, OSError) as e:
        say(f"error: {e}")
        sys.exit(1)
    except SystemExit as e:
        if e.code not in (None, 0) and not isinstance(e.code, int):
            say(f"error: {e.code}")
            sys.exit(1)
        raise
