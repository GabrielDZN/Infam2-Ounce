# PyInstaller: `pyinstaller switch2/app/infam2.spec` from the repository's root -> dist/Infam2-Ounce/
#   Infam2-Ounce Setup.exe   the window          infam2-tools.exe   the same program with a console: the "Python" that runs the port's
#   tools (infam2.py's -I). Both belong at the root of the port's folder, beside engine/, switch2/ ...
import ast, os
root = os.path.abspath(os.path.join(SPECPATH, "..", ".."))
need = {"Crypto.Cipher.AES", "Crypto.Hash.SHA1", "Crypto.Hash.CMAC", "Crypto.Hash.HMAC"}
for p in ("tools/ps3tool.py", "tools/sony_files.py", "tools/game_source.py", "switch2/tools/prepare.py", "switch2/tools/prepare_psn.py", "switch2/tools/prepare_disc.py"):
    for n in ast.walk(ast.parse(open(os.path.join(root, p), encoding="utf-8").read())):
        if isinstance(n, ast.Import):
            need.update(a.name for a in n.names)
        elif isinstance(n, ast.ImportFrom) and n.module and not n.level:
            need.add(n.module)
need -= {"game_source", "sony_files", "prepare_psn", "prepare"}
a = Analysis([os.path.join(SPECPATH, "infam2.py")], pathex=[SPECPATH], hiddenimports=sorted(need), excludes=["numpy", "PIL", "matplotlib"])
pyz = PYZ(a.pure)
icon = os.path.join(SPECPATH, "infam2.ico")
common = dict(exclude_binaries=True, contents_directory="infam2-runtime", icon=icon if os.path.isfile(icon) else None, upx=False)
exe = EXE(pyz, a.scripts, [], name="Infam2-Ounce Setup", console=False, **common)
tools = EXE(pyz, a.scripts, [], name="infam2-tools", console=True, **common)
COLLECT(exe, tools, a.binaries, a.datas, name="Infam2-Ounce", upx=False)
