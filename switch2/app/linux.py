"""The build's own Linux on Windows, without Docker: a WSL distribution named NAME that lives in work/linux, made from the same
image and the same steps as the Docker build (the two Dockerfiles are read, not repeated). dentro.sh is its other half.
Removed with remove(): nothing of it stays outside the port's folder but its name in WSL's list."""
import hashlib
import json
import os
import re
import shutil
import subprocess
import tarfile
import time
import urllib.request

NAME = "Infam2-Ounce"
LEARN = "https://learn.microsoft.com/windows/wsl/install"
RAW = "https://raw.githubusercontent.com/ouncebrew/ounce-devkit/"
KINDS = ", ".join(("application/vnd.oci.image.index.v1+json", "application/vnd.docker.distribution.manifest.list.v2+json",
                   "application/vnd.oci.image.manifest.v1+json", "application/vnd.docker.distribution.manifest.v2+json"))
NO_WINDOW = {"creationflags": 0x08000000} if os.name == "nt" else {}
ENV = {**os.environ, "WSL_UTF8": "1"}


def wsl():
    p = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "wsl.exe")
    return p if os.name == "nt" and os.path.isfile(p) else shutil.which("wsl")


def said(raw):      # an older wsl.exe writes UTF-16 whatever it is asked
    return raw.decode("utf-16-le" if b"\0" in raw else "utf-8", "replace").replace("\ufeff", "").replace("\r", "").strip()


def ask(*a, timeout=60):
    """(exit code, what it said) of wsl.exe"""
    exe = wsl()
    if not exe:
        return 127, ""
    try:
        r = subprocess.run([exe, *a], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, env=ENV, timeout=timeout, **NO_WINDOW)
        return r.returncode, said(r.stdout)
    except (OSError, subprocess.TimeoutExpired) as e:
        return 126, str(e)


def available():
    return ask("--status")[0] == 0


def turn_on():
    """Windows' own installer of WSL, which asks for permission by itself; a restart follows. False = it was refused"""
    import ctypes
    return ctypes.windll.shell32.ShellExecuteW(None, "runas", wsl() or "wsl.exe", "--install --no-distribution", None, 1) > 32


def listed():
    return NAME in ask("--list", "--quiet")[1].split("\n")


def disk():
    """where Windows says our distribution's disk is, or None"""
    if os.name != "nt":
        return os.environ.get("INFAM2_FAKE_DISK")
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Lxss") as top:
            for i in range(winreg.QueryInfoKey(top)[0]):
                with winreg.OpenKey(top, winreg.EnumKey(top, i)) as k:
                    try:
                        if winreg.QueryValueEx(k, "DistributionName")[0] == NAME:
                            return os.path.join(re.sub(r"^\\\\\?\\", "", winreg.QueryValueEx(k, "BasePath")[0]), "ext4.vhdx")
                    except OSError:
                        continue
    except OSError:
        pass
    return None


def memory():
    """GB that WSL gives by default: half of the PC's"""
    try:
        if os.name == "nt":
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [("size", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [(n, ctypes.c_ulonglong) for n in "abcdefg"]
            s = Status()
            s.size = ctypes.sizeof(s)
            ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s))
            return s.a / 2 / (1 << 30)
        return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") / 2 / (1 << 30)
    except (AttributeError, OSError, ValueError):
        return 0


def inside(root, *a):
    """the command that runs dentro.sh in there, from the port's folder"""
    return [wsl(), "-d", NAME, "-u", "root", "--cd", root, "--exec", "/bin/bash", "switch2/app/dentro.sh", *a]


def stop():
    ask("--terminate", NAME)


def remove():
    return ask("--unregister", NAME, timeout=300)[0] == 0


# ---- the image ---------------------------------------------------------------------------------------------------------------
def get(url, headers=None):
    return urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "Infam2-Ounce", **(headers or {})}), timeout=60)


def fetch_image(on, ref, folder, base, share):
    """The layers of a public image, each checked against its SHA-256, as files in folder: ([paths], its config)"""
    host = os.environ.get("INFAM2_REGISTRY", "https://registry-1.docker.io")
    name, tag = ref.removeprefix("docker.io/").rsplit(":", 1)
    head = {}
    if "INFAM2_REGISTRY" not in os.environ:
        with get(f"https://auth.docker.io/token?service=registry.docker.io&scope=repository:{name}:pull") as r:
            head["Authorization"] = "Bearer " + json.load(r)["token"]

    def manifest(what):
        with get(f"{host}/v2/{name}/manifests/{what}", {**head, "Accept": KINDS}) as r:
            return json.load(r)
    m = manifest(tag)
    if "manifests" in m:
        m = manifest(next(x["digest"] for x in m["manifests"] if x["platform"]["architecture"] == "amd64" and x["platform"]["os"] == "linux"))
    os.makedirs(folder, exist_ok=True)
    total, done, paths = sum(x["size"] for x in m["layers"]) or 1, 0, []
    for x in [m["config"], *m["layers"]]:
        want = x["digest"].split(":")[1]
        path = os.path.join(folder, want)
        paths.append(path)
        if os.path.isfile(path) and os.path.getsize(path) == x["size"]:
            done += x["size"]
            continue
        for attempt in range(4):
            sha, at = hashlib.sha256(), 0
            try:
                # The storage behind the registry refuses the registry's own token: urllib drops it only when it goes to another host as below.
                with opener().open(urllib.request.Request(f"{host}/v2/{name}/blobs/{x['digest']}", headers=head), timeout=60) as r, open(path + ".part", "wb") as f:
                    while b := r.read(1 << 20):
                        if on.stopped():
                            raise InterruptedError
                        f.write(b)
                        sha.update(b)
                        at += len(b)
                        on.progress(base + share * min(1, (done + at) / total))
                if sha.hexdigest() != want:
                    raise OSError("a part of the tools arrived damaged")
                break
            except InterruptedError:
                raise
            except OSError:
                if attempt == 3:
                    raise
                time.sleep(3)
        os.replace(path + ".part", path)
        done += x["size"]
        on.say(f"{done >> 20} / {total >> 20} MB")
    with open(paths[0], encoding="utf-8") as f:
        return paths[1:], json.load(f).get("config", {})


class Elsewhere(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new and urllib.request.urlparse(newurl).netloc != urllib.request.urlparse(req.full_url).netloc:
            new.headers.pop("Authorization", None)
        return new


def opener():
    return urllib.request.build_opener(Elsewhere)


def flatten(on, layers, out):
    """The layers as one .tar: from the newest down, what a newer one replaced or took away is left out."""
    taken, gone, closed = set(), set(), set()    # paths written; removed; written as something else than a folder
    with tarfile.open(out, "w", format=tarfile.PAX_FORMAT) as to:
        for path in reversed(layers):
            mine, removed, blocks, first = set(), set(), set(), {}
            with tarfile.open(path, "r:*") as layer:
                for m in layer:
                    if on.stopped():
                        raise InterruptedError
                    name = m.name.removeprefix("./").strip("/")
                    if not name or name == ".":
                        continue
                    top, _, last = name.rpartition("/")
                    if last == ".wh..wh..opq":
                        removed.add(top + "/*")
                        continue
                    if last.startswith(".wh."):
                        removed.add((top + "/" if top else "") + last[4:])
                        continue
                    ups = [name[:i] for i, c in enumerate(name) if c == "/"]
                    if name in taken or name in gone or any(u in gone or u in closed or u + "/*" in gone for u in ups):
                        continue
                    data = None
                    m.name = name
                    if m.islnk():
                        target = m.linkname.removeprefix("./").strip("/")
                        if target in first:
                            m.linkname = first[target]
                        elif target in mine:
                            m.linkname = target
                        else:                     # the name it shares is another file by now: this one gets the content
                            real = layer.getmember(m.linkname)
                            first[target] = name
                            m.type, m.size, data = tarfile.REGTYPE, real.size, layer.extractfile(real)
                    elif m.isreg():
                        data = layer.extractfile(m)
                    m.pax_headers = {k: v for k, v in m.pax_headers.items() if k.startswith("SCHILY.xattr.")}
                    to.addfile(m, data)
                    mine.add(name)
                    if not m.isdir():
                        blocks.add(name)
            taken |= mine
            gone |= removed
            closed |= blocks


# ---- the steps ---------------------------------------------------------------------------------------------------------------
def steps_of(dockerfile, files):
    """(FROM's image, [(kind, text)]): kind env = a line for the environment, run = a shell script, name = a file's place"""
    lines = "\n".join(x for x in dockerfile.replace("\r", "").split("\n") if not x.lstrip().startswith("#"))
    base, steps = None, []
    for s in re.sub(r"\\\n", " ", lines).split("\n"):
        word, _, rest = s.strip().partition(" ")
        rest = rest.strip()
        if word == "FROM":
            base = rest
        elif word == "ARG" and "=" in rest:
            k, v = rest.split("=", 1)
            steps.append(("env", f'export {k}="{v}"'))
        elif word == "ENV":
            for k, v in re.findall(r'(\w+)=("[^"]*"|\S+)', rest):
                v = v.strip('"')
                steps.append(("env", f'export {k}="{v}"'))
        elif word == "RUN":
            steps.append(("run", rest))
        elif word == "COPY":
            a, b = rest.split()
            steps.append(("run", f"cat > {b} <<'INFAM2_END'\n{files[a]}\nINFAM2_END"))
        elif word:
            raise ValueError(f"a step of the Dockerfile that is not known here: {word}")
    return base, steps


def recipe(root, devkit):
    texts = {}
    for f in ("Dockerfile", "install.sh"):
        p = os.path.join(root, "work", "linux-setup", f"{devkit[:12]}-{f}")
        if not os.path.isfile(p):
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with get(os.environ.get("INFAM2_RAW", RAW) + f"{devkit}/{f}") as r, open(p + ".part", "wb") as g:
                g.write(r.read())
            os.replace(p + ".part", p)
        with open(p, encoding="utf-8") as g:
            texts[f] = g.read().replace("\r", "")
    base, first = steps_of(texts["Dockerfile"], texts)
    with open(os.path.join(root, "switch2", "docker", "Dockerfile"), encoding="utf-8") as g:
        return base, first + steps_of(g.read(), {})[1]


def make(on, run, root, devkit, base, share):
    """The distribution, ready to build: what is missing of it. run(cmd) -> (exit code, last lines); returns why it failed, or None"""
    image, steps = recipe(root, devkit)
    setup = os.path.join(root, "work", "linux-setup")
    here = os.path.join(root, "work", "linux")
    if listed() and disk() and not os.path.isfile(disk()):      # its folder was deleted by hand
        remove()
    if not listed():
        layers, config = fetch_image(on, image, os.path.join(setup, "image"), base, share * .5)
        on.say("unpacking the tools")
        tar = os.path.join(setup, "linux.tar")
        flatten(on, layers, tar)
        os.makedirs(here, exist_ok=True)
        with open(os.path.join(setup, "base.env"), "w", encoding="utf-8", newline="\n") as f:
            for e in config.get("Env", []):
                k, v = e.split("=", 1)
                f.write(f"export {k}='" + v.replace("'", "'\\''") + "'\n")
        code, text = ask("--import", NAME, here, tar, "--version", "2", timeout=1800)
        os.remove(tar)
        if code:
            return text or f"wsl --import: {code}"
        shutil.rmtree(os.path.join(setup, "image"), ignore_errors=True)
    env, n, last = "", 0, ""
    runs = [s for k, s in steps if k == "run"]
    for kind, s in steps:
        if kind == "env":
            env += s + "\n"
            continue
        n += 1
        last = hashlib.sha256((last + env + s).encode()).hexdigest()[:16]
        for name, data in (("step.env", env), ("step.sh", "set -e\n" + s + "\n")):
            with open(os.path.join(setup, name), "w", encoding="utf-8", newline="\n") as f:
                f.write(data)
        code, lines = run(inside(root, "setup", last))
        if code:
            return "\n".join(lines[-6:]) or f"step {n}: {code}"
        on.progress(base + share * (.5 + .5 * n / len(runs)))
    with open(os.path.join(setup, "step.env"), "w", encoding="utf-8", newline="\n") as f:
        f.write(env)
    code, lines = run(inside(root, "ready"))
    return "\n".join(lines[-6:]) if code else None
