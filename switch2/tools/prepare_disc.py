#!/usr/bin/env python3
"""Prepare a disc copy of inFAMOUS 2 for the Switch 2 build, on Windows or Linux. No RPCS3 is needed.

The build translates the game's v1.04 code. A disc patched to 01.04 has the same code as the PSN copy's 01.03
(PPU-41a7d047..., tools/rebuild_win.py), so only the preparation differs from prepare_psn.py: no license (.rap),
other update packages.

    python switch2/tools/prepare_disc.py --game <the folder that holds PS3_GAME>
    python switch2/tools/prepare_disc.py --game <...> --check      only look at the copy, write nothing

Discs: BCUS98125 (USA), BCES01143, BCES01144 (Europe), BCES01229 (Turkey), BCAS20181 (Asia).
The copy must be decrypted (the kind RPCS3 plays). It is only read, never changed.

Writes (all gitignored, game-derived, never to be shared):
    game/dev_hdd0/game/<title>/    Sony's updates 01.01, 01.03 and 01.04, merged (247 MB, from Sony's server)
    game/dev_flash/sys/external/   the three PS3 firmware modules (from Sony's system software, 197 MB)
    eboot/EBOOT_upd104.elf         the decrypted 01.04 EBOOT (checked against the PPU hash)
    work/fw/<module>.prx           liblv2, libsysmodule, libsre, decrypted
pycryptodome makes the unpacking much faster: python -m pip install pycryptodome
Every step that is done already is skipped, so it can be run again after a lost connection.
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TOOLS = os.path.join(ROOT, "tools")
sys.path[:0] = [HERE, TOOLS]
import game_source                                              # noqa: E402
import sony_files                                               # noqa: E402
from prepare_psn import FW_MODULES, PPU_HASH, ppu_hash, say     # noqa: E402

PS3TOOL = os.path.join(TOOLS, "ps3tool.py")
# what the game cannot start without, below PS3_GAME/USRDIR
NEEDED = ("EBOOT.BIN", "cache/psarc/core.psarc", "cache/psarc/music.psarc",
          "cache/psarc/install1/infamous1.psarc_s", "cache/psarc/install2/infamous2.psarc_s")


def check_copy(path):
    """game_source's description of a usable disc copy; SystemExit with the reason otherwise"""
    src = game_source.info(path)
    if src["problem"]:
        raise SystemExit(f"error: {src['problem']}")
    if src["kind"] != "folder":
        raise SystemExit("error: give the game's folder (the one that holds PS3_GAME), not an image or a package")
    if src["layout"] != "disc":
        raise SystemExit(f"error: {src['title']} is the digital version: use switch2/tools/prepare_psn.py")
    if src["title"] not in sony_files.UPDATES:
        raise SystemExit(f"error: no update packages are known for {src['title']}")
    usr = os.path.join(src["game_root"], "USRDIR")
    missing = [f for f in NEEDED if not os.path.isfile(os.path.join(usr, *f.split("/")))]
    if missing:
        raise SystemExit("error: the copy is not whole, these files are missing in PS3_GAME/USRDIR: " + ", ".join(missing))
    return src


def decrypt(src, dst):
    r = subprocess.run([sys.executable, "-I", PS3TOOL, "decrypt", src, dst + ".part"])
    if r.returncode:
        raise SystemExit(f"error: {os.path.basename(src)} could not be decrypted ({r.returncode})")
    os.replace(dst + ".part", dst)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", required=True, help="the folder that holds PS3_GAME")
    ap.add_argument("--check", action="store_true", help="only check the copy, download and write nothing")
    a = ap.parse_args()

    say("1. your copy")
    src = check_copy(a.game)
    title = src["title"]
    say(f"  {title} ({src['region']} disc), {src['bytes'] / (1 << 30):.1f} GB, decrypted: ok")
    if a.check:
        return

    say("2. the 1.04 update and the firmware modules, from Sony")
    r = subprocess.run([sys.executable, "-I", os.path.join(TOOLS, "sony_files.py"), "all", "--root", ROOT,
                        "--title", title])
    if r.returncode:
        raise SystemExit(r.returncode)

    say("3. the 01.04 EBOOT decrypted")
    elf = os.path.join(ROOT, "eboot", "EBOOT_upd104.elf")
    os.makedirs(os.path.dirname(elf), exist_ok=True)
    if not (os.path.isfile(elf) and ppu_hash(elf) == PPU_HASH):
        decrypt(os.path.join(ROOT, "game", "dev_hdd0", "game", title, "USRDIR", "EBOOT.BIN"), elf)
    h = ppu_hash(elf)
    if h != PPU_HASH:
        raise SystemExit(f"error: {elf} is {h}, not the port's v1.04 code {PPU_HASH}")
    say(f"  eboot/EBOOT_upd104.elf: {h} ok")

    say("4. the firmware modules decrypted")
    fw = os.path.join(ROOT, "work", "fw")
    os.makedirs(fw, exist_ok=True)
    for m in FW_MODULES:
        out = os.path.join(fw, m + ".prx")
        decrypt(os.path.join(sony_files.fw_dir(ROOT), m + ".sprx"), out)
        say(f"  {m}.prx {os.path.getsize(out)} bytes")
    say("done. Next: switch2/build.sh all")


if __name__ == "__main__":
    main()
