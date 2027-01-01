"""What the app does, without its window: check the PC, look at the copy, prepare it, build, put it on the card. Each function
takes `on`, an object with say(text), part(name), progress(0..1 or None), and stopped() -> bool. Python's standard library only."""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time

import linux

FROZEN = getattr(sys, "frozen", False)
ROOT = os.path.dirname(os.path.abspath(sys.executable)) if FROZEN else os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
WORK = os.path.join(ROOT, "work")
DEVKIT = "707bcc9f2ce4042bd34eff03b6d3f7eb2670aa2b"        # github.com/ouncebrew/ounce-devkit, the one the port is tested with
DEVKIT_IMAGE = "ounce-devkit:" + DEVKIT[:12]
VOLUMES = os.environ.get("SWITCH2_VOLUMES", "switch2-286")
STEPS = ("deps", "glslang", "bink", "lift", "compile", "link")
SHARE = {"image": .12, "deps": .02, "glslang": .03, "bink": .03, "lift": .20, "compile": .50, "link": .10, "post": .01}   # of the build's time, roughly
NRO = "Infamous2Recomp-286.nro"
# On the PC's drive, while it builds (a whole first build was made in a drive that had 43 GB free; the card needs only CARD_GB):
# asked for; without this much it does not start; and what an image or a package takes more, unpacked there before it goes to the card
FREE_GB, LEAST_GB, UNPACK_GB, CARD_GB = 40, 35, 15, 16
VERSION_FILE = "versao.txt"                     # beside EBOOT.elf on the card
SAVES, COPIES = ("game", "gamedata", "dev_hdd0", "home", "00000001", "savedata"), "Infamous2savebackup"      # as engine/libs/system/save_backup.h
NO_WINDOW = {"creationflags": 0x08000000} if os.name == "nt" else {}
# What a new version may change and still keep the translated game of the last build (as the port's own scripts judge it)
PARTIAL = re.compile(r"^(engine/(libs|runtime|include)|natives/main|switch/(horizon|natives|lsfg)|switch2/(horizon2|scripts))/")
FULL = re.compile(r"^switch2/scripts/(deps|glslang|bink|lift|compile)\.sh$|^switch/natives/.*\.(txt|py)$|(^|/)CMakeLists\.txt$")
# What the translation writes among the sources (switch/scripts/generate_natives.py): a part of the translated game, not of the version
MADE = ("natives/spu/job204_skip_iter.inc", "natives/spu/edge223_bones.h", "switch/natives/job220_k_7470_f1.inc", "switch/natives/audio/gen/aud_gain2_block.inc",
        "switch/natives/job217_f_46D0.inc", "switch/natives/job217_f_5E58.inc", "switch/natives/job217_f_6740.inc")
# What a failed build's own words mean, for the log
CAUSES = ((r"still dirty after \d+ tries|Clock skew detected|modification time .* in the future|still in the future",
           "files dated in the future, or a wrong clock: check the PC's date, time and time zone, restart the PC, then Start again"),
          (r"No space left on device|Disk quota exceeded", "the disk is full"),
          (r"(?m)(^|: )Killed\b|Killed signal|LLVM ERROR: out of memory|std::bad_alloc|Cannot allocate memory", "the build ran out of memory: close other programs, then Start again"),
          (r"Temporary failure in name resolution|unable to resolve host|Could not resolve|Network is unreachable|Connection (timed out|refused|reset)", "no internet"),
          (r"Read-only file system|Input/output error|Transport endpoint", "the disk or its connection to the build's Linux failed"))
SOURCES = ("engine", "natives", "switch", "switch2", "base", "patches", "port_src", "toolkit", "tools")


class Fail(Exception):
    """key: a text in textos.py; more: what the tool said"""
    def __init__(self, key, more=""):
        super().__init__(key)
        self.key, self.more = key, more


class Stopped(Exception):
    pass


def python():
    """the command that runs a script of the port: as an .exe, its twin with a console (infam2.spec), which takes -I"""
    if FROZEN:
        tools = os.path.join(ROOT, "infam2-tools" + (".exe" if os.name == "nt" else ""))
        return [tools if os.path.isfile(tools) else sys.executable, "-I"]
    return [sys.executable, "-I"]


def version():
    try:
        with open(os.path.join(ROOT, "switch", "horizon", "include", "inf2_versao.h"), encoding="utf-8") as f:
            return re.search(r'#define INF2_VERSAO "(.*?)"', f.read()).group(1)
    except (OSError, AttributeError):
        return "?"


# ---- the PC ----------------------------------------------------------------------------------------------------------
def docker():
    found = shutil.which("docker")
    if found:
        return found
    for base in (os.environ.get("ProgramFiles", ""), os.path.join(os.environ.get("LOCALAPPDATA", ""), "Programs")):
        for name in (r"Docker\Docker\resources\bin\docker.exe", r"DockerDesktop\resources\bin\docker.exe"):
            p = os.path.join(base, name)
            if base and os.path.isfile(p):
                return p
    return None


def docker_desktop():
    d = docker()
    p = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(d))), "Docker Desktop.exe") if d else ""
    return p if os.path.isfile(p) else None


def docker_memory():
    """0 = Docker does not answer; else the GB it has"""
    d = docker()
    if not d:
        return 0
    try:
        r = subprocess.run([d, "info", "-f", "{{.MemTotal}}"], capture_output=True, text=True, timeout=25, **NO_WINDOW)
        return int(r.stdout.strip() or 0) / (1 << 30) if r.returncode == 0 else 0
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return 0


def own_linux():
    """Windows builds in a Linux of the app's own (linux.py); Docker is for the others, or for INFAM2_DOCKER=1"""
    return (os.name == "nt" or "INFAM2_FAKE_DISK" in os.environ) and os.environ.get("INFAM2_DOCKER") != "1"


def check_pc(source=""):
    """[(key, "ok" | "warn" | "bad", value)]: what builds, space for it on the PC (source: the copy of the game, when chosen), memory"""
    own = own_linux()
    mem, free = linux.memory() if own else docker_memory(), shutil.disk_usage(ROOT).free / (1 << 30)
    built = bool(built_here().get("version"))
    need, least = (12, 12) if built else (FREE_GB, LEAST_GB)
    if source.lower().endswith((".iso", ".pkg")) and not os.path.isdir(os.path.join(ROOT, "game", "disc")):
        need, least = need + UNPACK_GB, least + UNPACK_GB
    state = "ok" if mem else "bad" if not docker() else "warn"
    first = ("pc_docker" if mem else "pc_docker_none" if not docker() else "pc_docker_off", state, "")
    if own:
        first = ("pc_linux", "ok", "") if linux.available() else ("pc_linux_none", "bad", "")
    return [first,
            ("pc_space", "ok" if free >= need else "warn" if free >= least else "bad", f"{free:.0f} GB (min. {need} GB)"),
            ("pc_memory", "ok" if mem >= 6.5 else "warn", f"{mem:.0f} GB" if mem else "?")]


def start_docker(on):
    if own_linux():
        if not linux.available():
            raise Fail("no_linux")
        return
    if docker_memory():
        return
    app = docker_desktop()
    if not docker():
        raise Fail("no_docker")
    if not app:
        raise Fail("docker_off")
    on.say("opening Docker Desktop")
    subprocess.Popen([app], **NO_WINDOW)
    for _ in range(72):
        if on.stopped():
            raise Stopped
        time.sleep(5)
        if docker_memory():
            return
    raise Fail("docker_off")


# ---- running things ----------------------------------------------------------------------------------------------------
class Log:
    """everything the tools say, in work/logs/app-<date>.log"""
    def __init__(self):
        os.makedirs(os.path.join(WORK, "logs"), exist_ok=True)
        self.path = os.path.join(WORK, "logs", time.strftime("app-%Y%m%d-%H%M%S.log"))
        self.f = open(self.path, "w", encoding="utf-8", errors="replace")

    def line(self, s):
        self.f.write(s + "\n")
        self.f.flush()


def newest_log(since):
    """the build's own log that grows now"""
    d, best = os.path.join(WORK, "logs"), None
    try:
        for n in os.listdir(d):
            p = os.path.join(d, n)
            t = os.path.getmtime(p)
            if n.endswith(".log") and not n.startswith("app-") and t >= since and (not best or t > best[0]):
                best = (t, p)
    except OSError:
        return None
    return best and best[1]


def tail(path, n=4096):
    try:
        with open(path, "rb") as f:
            f.seek(max(0, os.path.getsize(path) - n))
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def run(on, log, cmd, base, share, follow=False, env=None):
    """Run cmd; its lines go to the log and the window, its progress moves the bar from base by share. Returns the last lines."""
    log.line("$ " + " ".join(cmd))
    began, last, looked = time.time(), [], 0.0
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, env=env, cwd=ROOT, **NO_WINDOW)
    os.set_blocking(p.stdout.fileno(), True)
    import queue
    import threading
    q = queue.Queue()
    threading.Thread(target=lambda: ([q.put(x) for x in iter(p.stdout.readline, b"")], q.put(None)), daemon=True).start()
    done = False
    while not done:
        if on.stopped():
            p.terminate()
            raise Stopped
        try:
            raw = q.get(timeout=.5)
            if raw is None:
                done = True
            else:
                s = raw.decode("utf-8", "replace").rstrip()
                log.line(s)
                m = re.search(r"progress: (\d+)%\s*(.*)", s)
                if m:
                    on.progress(base + share * int(m.group(1)) / 100)
                    if m.group(2):
                        on.say(m.group(2))
                elif s.strip():
                    last = (last + [s])[-40:]
                    on.say(s.strip())
                m = re.search(r"\[\s*(\d+)/(\d+)\]", s)
                if m and int(m.group(2)):
                    on.progress(base + share * int(m.group(1)) / int(m.group(2)))
        except queue.Empty:
            pass
        if follow and time.time() - looked > 2:   # the build writes its ninja lines into a file of its own
            looked = time.time()
            n = newest_log(began)
            m = re.findall(r"\[\s*(\d+)/(\d+)\]", tail(n)) if n else None
            if m and int(m[-1][1]):
                on.progress(base + share * int(m[-1][0]) / int(m[-1][1]))
    code = p.wait()
    log.line(f"-> {code}, {time.time() - began:.0f} s")
    return code, last


# ---- the copy ------------------------------------------------------------------------------------------------------------
def look(path):
    """tools/game_source.py's description of the copy"""
    t = os.path.join(ROOT, "tools")
    if t not in sys.path:
        sys.path.insert(0, t)
    import game_source
    return game_source.info(path)


def prepare(on, log, source, update, key, base, share):
    on.part("prepare")
    cmd = python() + [os.path.join(ROOT, "switch2", "tools", "prepare.py"), "--source", source]
    if update:
        cmd += ["--update", update]
    if key:
        cmd += ["--key", key]
    code, last = run(on, log, cmd, base, share)
    if code:
        why = [x for x in last if x.startswith("error: ")]
        raise Fail("prepare_failed", (why[-1][7:] if why else "\n".join(last[-3:])))
    with open(os.path.join(WORK, "prepared.json"), encoding="utf-8") as f:
        return json.load(f)


# ---- the build -------------------------------------------------------------------------------------------------------------
def fingerprints():
    """(of everything the translated game depends on, of the rest, {file: [its content, its time]}, the first two as versions
    up to 0.2.4 wrote them: with the files of MADE, when they are there)"""
    full, part, names, files = hashlib.sha256(), hashlib.sha256(), [], {}
    old_full, old_part, old_names = hashlib.sha256(), hashlib.sha256(), []
    for top in SOURCES:
        for dp, dn, fn in os.walk(os.path.join(ROOT, top)):
            dn[:] = sorted(d for d in dn if d not in ("__pycache__", ".git", "app", "node_modules", "tests"))
            for f in sorted(fn):
                p = os.path.join(dp, f)
                rel = os.path.relpath(p, ROOT).replace(os.sep, "/")
                if rel.endswith((".md", ".pyc", ".png", ".jpg", ".pdf")) or rel.startswith("switch2/tools/"):
                    continue
                with open(p, "rb") as h:
                    data = hashlib.sha256(h.read().replace(b"\r\n", b"\n")).digest()
                keep = PARTIAL.match(rel) and not FULL.search(rel)
                (old_part if keep else old_full).update(rel.encode() + data)
                if rel.startswith("switch/natives/"):
                    old_names.append(rel)
                if rel in MADE:
                    continue
                files[rel] = [data.hex()[:24], os.stat(p).st_mtime_ns]
                (part if keep else full).update(rel.encode() + data)
                if rel.startswith("switch/natives/"):
                    names.append(rel)
    full.update("\n".join(names).encode())      # a native added or taken away changes the translation
    old_full.update("\n".join(old_names).encode())
    return full.hexdigest(), part.hexdigest(), files, (old_full.hexdigest(), old_part.hexdigest())


def steady(files, old):
    """The build goes by the files' times, and a new version arrives with all of them new, or, as a zip has no time zone, hours
    old or hours in the future. old: the files the build tree last saw (None: there is no tree). What did not change since gets its
    time of then back, and what changed is dated now, which is after all that was compiled. Without this an update would build
    everything again, or miss a change. Nothing stays in the future: see relogio.sh, which looks once more with the Linux's clock."""
    now = time.time_ns()
    for rel, (data, at) in files.items():
        same = old is None or rel in old and old[rel][0] == data
        want = min(at, now, old[rel][1] if old else now) if same else now
        if want != at:
            os.utime(os.path.join(ROOT, *rel.split("/")), ns=(want, want))
            files[rel][1] = want


def cause(text):
    """what a failed step's words mean, or "" """
    return next((why for pattern, why in CAUSES if re.search(pattern, text)), "")


def built_here():
    """What the last build in this folder was: {full, part, version, files}, or {}. (The one kept beside the tools is asked in build_in.)
    full "": its translation did not end; part "": its program is not done; version: of the last one that was done"""
    try:
        with open(os.path.join(WORK, "app-build.json"), encoding="utf-8") as f:
            was = json.load(f)
        return was if isinstance(was, dict) else {}
    except (OSError, ValueError):
        return {}


def last_build():
    """its version, when the translated game of it is still here for this PC's next one; else None. Asks the tools: not in the window's thread"""
    host = WithLinux() if own_linux() else WithDocker()
    try:
        if not own_linux() and not docker_memory() or not host.kept():
            return None
        return (built_here() or json.loads(host.note() or "{}")).get("version") or None
    except (OSError, ValueError, AttributeError, subprocess.SubprocessError):
        return None


def on_card(dest):
    """the version of the game that is at `dest` already; "?" = one from before it was written down; None = none"""
    home = os.path.join(dest, "switch", "infamous2-port")
    if not os.path.isfile(os.path.join(home, "EBOOT.elf")):
        return None
    try:
        with open(os.path.join(home, VERSION_FILE), encoding="utf-8") as f:
            return f.read(40).strip() or "?"
    except (OSError, UnicodeError):
        return "?"


def volume(d, name):
    return subprocess.run([d, "volume", "inspect", name], capture_output=True, **NO_WINDOW).returncode == 0


class WithDocker:
    def __init__(self):
        self.d = docker()
        self.volumes = [f"inf2-port-{VOLUMES}", f"inf2-build-{VOLUMES}"]

    def kept(self):
        return all(volume(self.d, v) for v in self.volumes)

    def tools(self, on, log, base, share):
        for image, args in ((DEVKIT_IMAGE, [f"https://github.com/ouncebrew/ounce-devkit.git#{DEVKIT}"]),
                            ("inf2-switch2", ["--build-arg", f"DEVKIT_IMAGE={DEVKIT_IMAGE}", os.path.join(ROOT, "switch2", "docker")])):
            if subprocess.run([self.d, "image", "inspect", image], capture_output=True, **NO_WINDOW).returncode:
                code, last = run(on, log, [self.d, "build", "--progress", "plain", "-t", image, *args], base, 0)
                if code:
                    raise Fail("tools_failed", "\n".join(last[-6:]))

    def memory(self):
        return docker_memory()

    def command(self, step, jobs, *more):
        user = [] if os.name == "nt" else ["--user", f"{os.getuid()}:{os.getgid()}"]
        return [self.d, "run", "--rm", *user, "-e", "HOME=/tmp", "-e", f"JOBS={jobs}", "-e", f"INFAM2_NOW={int(time.time())}", "-v", f"{ROOT}:/src",
                "-v", f"{self.volumes[0]}:/src/work/port-switch2", "-v", f"{self.volumes[1]}:/src/work/build-switch2", "-w", "/src", "inf2-switch2",
                "bash", "/src/switch2/app/relogio.sh", "bash", f"/src/switch2/scripts/{step}.sh", *more]

    def note(self, save=False):
        """work/app-build.json, kept with the translated game itself too: a new version unpacked in another folder finds it"""
        cmd = [self.d, "run", "--rm", "-v", f"{WORK}:/w", "-v", f"{self.volumes[1]}:/b", "inf2-switch2",
               *(("cp", "/w/app-build.json", "/b/.app-build.json") if save else ("cat", "/b/.app-build.json"))]
        r = subprocess.run(cmd, capture_output=True, **NO_WINDOW)
        return r.stdout.decode("utf-8", "replace") if r.returncode == 0 else ""

    def forget(self):
        subprocess.run([self.d, "volume", "rm", *self.volumes], capture_output=True, **NO_WINDOW)

    def rest(self):
        pass


class WithLinux:
    def kept(self):
        return linux.listed() and subprocess.run(linux.inside(ROOT, "kept"), capture_output=True, stdin=subprocess.DEVNULL, **NO_WINDOW).returncode == 0

    def tools(self, on, log, base, share):
        try:
            why = linux.make(on, lambda cmd: run(on, log, cmd, base, 0), ROOT, DEVKIT, base, share)
        except InterruptedError:
            raise Stopped from None
        except (OSError, ValueError, KeyError, StopIteration) as e:
            why = f"{type(e).__name__}: {e}"
        if why:
            log.line(why)
            raise Fail("linux_virtual" if re.search("0x80370102|HYPERV|VIRTUALIZATION", why, re.I) else "tools_failed", why)

    def memory(self):
        return linux.memory()

    def command(self, step, jobs, *more):
        return linux.inside(ROOT, "run", step, jobs, str(int(time.time())), *more)

    def note(self, save=False):
        r = subprocess.run(linux.inside(ROOT, "note", *(["save"] if save else [])), capture_output=True, stdin=subprocess.DEVNULL, **NO_WINDOW)
        return r.stdout.decode("utf-8", "replace") if r.returncode == 0 else ""

    def forget(self):
        if linux.listed():
            subprocess.run(linux.inside(ROOT, "forget"), capture_output=True, stdin=subprocess.DEVNULL, **NO_WINDOW)

    def rest(self):
        linux.stop()        # what a stopped build left running in there ends too, and Windows has its memory back


def free_space():
    """the player's choice, when the game is done: the tools and the translated game go away; the next version builds from the start"""
    if own_linux():
        linux.remove()
        for n in ("linux", "linux-setup"):
            shutil.rmtree(os.path.join(WORK, n), ignore_errors=True)
    else:
        d = docker()
        for a in (["volume", "rm", f"inf2-port-{VOLUMES}", f"inf2-build-{VOLUMES}"], ["image", "rm", "inf2-switch2", DEVKIT_IMAGE]):
            if d:
                subprocess.run([d, *a], capture_output=True, **NO_WINDOW)
    mark = os.path.join(WORK, "app-build.json")
    if os.path.isfile(mark):
        os.remove(mark)


def build(on, log, base, share, fresh=False):
    host = WithLinux() if own_linux() else WithDocker()
    try:
        build_in(host, on, log, base, share, fresh)
    finally:
        host.rest()


def build_in(host, on, log, base, share, fresh):
    full, part, files, older = fingerprints()
    mark = os.path.join(WORK, "app-build.json")
    out = os.path.join(WORK, "out-switch2", NRO)

    def remember(full, part, done):              # here, and beside the translated game: see built_here
        with open(mark, "w", encoding="utf-8") as f:
            json.dump({"full": full, "part": part, "version": done, "when": time.time_ns(), "files": files}, f)
        host.note(True)

    if fresh:                                    # the player's choice: nothing of the last build is used
        on.say("from the start: the last build is put away")
        host.forget()
        for p in (mark, out):
            if os.path.isfile(p):
                os.remove(p)
    was, there = built_here(), not fresh and host.kept()
    if there and (was.get("full"), was.get("part")) in ((full, part), older) and os.path.isfile(out):
        log.line(f"last build: {was.get('version')}")
        on.say("the program is up to date")
        return
    tree = was                                   # what the tools have now: another folder's build may have been the last one in them
    if there:
        try:
            note = json.loads(host.note())
            tree = note if isinstance(note, dict) else was
        except ValueError:
            pass
    kept = there and tree.get("full") in (full, older[0]) and was.get("full") != ""
    log.line(f"last build: {tree.get('version') or 'not finished' if tree else 'none'}, {'its translated game is used' if kept else 'all of it is made'}")
    steady(files, (tree.get("files") or {}) if there else None)
    on.part("tools")
    host.tools(on, log, base, share * SHARE["image"])
    at = base + share * SHARE["image"]
    on.progress(at)
    here = lambda p: os.path.exists(os.path.join(ROOT, *p.split("/")))      # noqa: E731
    ready = all(map(here, ("deps/glslang-install-switch2/lib/cmake/glslang/glslang-config.cmake", "deps/sdl2-inc/SDL2/SDL.h", "work/bink-sdk-switch2")))
    steps = list(STEPS) if not kept else ["compile", "link"] if ready else [s for s in STEPS if s != "lift"]
    if kept and not all(map(here, MADE)):        # a new version's folders came without them: the translated game makes them again, in moments
        steps.insert(steps.index("compile"), "post")
    left = sum(SHARE[s] for s in steps)
    mem = host.memory()
    jobs = os.environ.get("JOBS") or str(3 if mem >= 22 else 2 if mem >= 14 else 1)
    if there:                                    # before anything is compiled: a build that stops goes on from what it has
        remember(full if kept else "", "", tree.get("version", "") if kept else "")
    elif os.path.isfile(mark):
        os.remove(mark)
    for s in steps:
        if s != "post":
            on.part("step_" + s)
        cmd = host.command("lift", jobs, "post-only") if s == "post" else host.command(s, jobs)
        size = share * (1 - SHARE["image"]) * SHARE[s] / left
        began = time.time()
        code, last = run(on, log, cmd, at, size, follow=True)
        if code:
            why = cause("\n".join(last)) or cause(tail(newest_log(began) or "", 1 << 18))
            log.line(f"CAUSE: {why or 'not known: see the lines above'}")
            raise Fail("build_failed", "\n".join(([why] if why else []) + last[-8:]))
        if s == "lift":                          # the longest wait: whatever comes after it, it is not repeated
            remember(full, "", "")
        at += size
        on.progress(at)
    if not os.path.isfile(out):
        raise Fail("build_failed", "no " + out)
    remember(full, part, version())


# ---- the card ----------------------------------------------------------------------------------------------------------------
def files_of(top):
    for dp, dn, fn in os.walk(top):
        for f in fn:
            p = os.path.join(dp, f)
            yield p, os.path.relpath(p, top)


def keep_saves(log, home, dest):
    """A second copy, outside the port's folder, of each save on the card that has none. The game makes them by itself from now on."""
    saves, copies = os.path.join(home, *SAVES), os.path.join(dest, COPIES)
    for name in os.listdir(saves) if os.path.isdir(saves) else ():
        src, dst = os.path.join(saves, name), os.path.join(copies, name)
        if os.path.isfile(os.path.join(src, "PARAM.SFO")) and not os.path.isfile(os.path.join(dst, "PARAM.SFO")):
            shutil.rmtree(dst + ".new", ignore_errors=True)
            shutil.rmtree(dst, ignore_errors=True)
            shutil.copytree(src, dst + ".new")
            os.rename(dst + ".new", dst)
            log.line(f"save copied: {name}")


def place(on, log, ready, dest, base, share):
    """The folder the console needs, under dest (the card's root, or any folder). Saves, settings and logs that are there stay."""
    on.part("place")
    home = os.path.join(dest, "switch", "infamous2-port")
    plan = [(os.path.join(WORK, "out-switch2", NRO), os.path.join(dest, "switch", NRO), True),
            (ready["eboot"], os.path.join(home, "EBOOT.elf"), True)]
    for src, dst in ((ready["flash"], "game/dev_flash"), (ready["update"], "game/dev_hdd0/game/" + ready["title"]), (ready["game"], "game/disc/PS3_GAME")):
        plan += [(p, os.path.join(home, *dst.split("/"), rel), False) for p, rel in files_of(src)]
    todo = []
    for src, dst, always in plan:
        size = os.path.getsize(src)
        if always or not os.path.isfile(dst) or os.path.getsize(dst) != size:
            todo.append((src, dst, size))
    total = sum(t[2] for t in todo)
    os.makedirs(home, exist_ok=True)
    keep_saves(log, home, dest)
    if shutil.disk_usage(dest).free < total + (64 << 20):
        raise Fail("card_full", f"{total / (1 << 30):.1f} GB")
    done = 0
    for src, dst, size in todo:
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        on.say(os.path.relpath(dst, dest))
        part = dst + ".part"
        with open(src, "rb") as f, open(part, "wb") as g:
            while True:
                if on.stopped():
                    raise Stopped
                b = f.read(8 << 20)
                if not b:
                    break
                g.write(b)
                done += len(b)
                on.progress(base + share * done / max(1, total))
        if os.path.getsize(part) != size:
            raise Fail("card_failed", dst)
        os.replace(part, dst)
    for d in ("logs", "game/gamedata"):
        os.makedirs(os.path.join(home, *d.split("/")), exist_ok=True)
    env = os.path.join(home, "env.txt")
    if not os.path.isfile(env):
        with open(env, "w", encoding="utf-8", newline="\n") as f:
            for p in (("switch", "env.txt.example"), ("switch2", "env-switch2.txt")):
                with open(os.path.join(ROOT, *p), encoding="utf-8") as g:
                    f.write(g.read() + "\n")
    with open(os.path.join(home, VERSION_FILE), "w", encoding="utf-8") as f:
        f.write(version() + "\n")
    log.line(f"placed {len(todo)} files, {total} bytes, in {home}")
    return home


def awake(yes):
    """Windows does not go to sleep in the middle of a build"""
    if os.name == "nt":
        import ctypes
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000001 if yes else 0x80000000)


def everything(on, source, update, key, dest, fresh=False):
    """the Start button; returns where the game was put"""
    source, dest = os.path.abspath(source), os.path.abspath(dest)      # the tools run in the port's own folder
    update, key = (os.path.abspath(p) if p else "" for p in (update, key))
    log = Log()
    on.say(f"log: {log.path}")
    log.line(f"version {version()}")
    for k, state, value in check_pc(source):
        log.line(f"{k}: {state} {value}")
        if k == "pc_space" and state == "bad":
            raise Fail("no_space", value)
    awake(True)
    try:
        ready = prepare(on, log, source, update, key, 0, .08)
        start_docker(on)
        build(on, log, .08, .80, fresh)
        home = place(on, log, ready, dest, .88, .12)
        on.progress(1)
        return home
    except (Fail, Stopped, OSError) as e:
        log.line(f"STOPPED: {type(e).__name__} {getattr(e, 'key', '')} {getattr(e, 'more', e)}")
        raise
    finally:
        awake(False)
        log.f.close()
