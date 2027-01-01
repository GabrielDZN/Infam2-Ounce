"""The zip people download: empacotar.py <folder> <zip>. Every date in it is 26 hours ago: a zip's times have no time zone, the hour of
the machine that made it is still to come for a player west of it, and a file from the future stops the build (relogio.sh)."""
import os
import sys
import time
import zipfile

top, out = sys.argv[1].rstrip("/\\"), sys.argv[2]
then = time.localtime(time.time() - 26 * 3600)[:6]
count = 0
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for dp, dn, fn in os.walk(top):
        dn.sort()
        for f in sorted(fn):
            p = os.path.join(dp, f)
            info = zipfile.ZipInfo(os.path.relpath(p, os.path.dirname(top) or ".").replace(os.sep, "/"), then)
            info.compress_type, info.external_attr = zipfile.ZIP_DEFLATED, 0o644 << 16
            with open(p, "rb") as r, z.open(info, "w") as w:
                while b := r.read(1 << 20):
                    w.write(b)
            count += 1
with zipfile.ZipFile(out) as z:
    bad = z.testzip()
    late = [i.filename for i in z.infolist() if i.date_time > then]
print(count, "files,", os.path.getsize(out) >> 20, "MB, dated", "%d-%02d-%02d %02d:%02d:%02d" % then)
sys.exit(bool(bad or late or not count))
