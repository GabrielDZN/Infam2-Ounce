"""Which instructions of the busiest functions took the time: a console sampling profile (logs/profile-N.bin, both layouts of
hz_profile.py) laid over the disassembly of the same build's ELF.

    hz_hot.py <profile.bin> <build.elf> [--threads 4:8,3:4] [--bin /opt/devkitpro/devkitA64/bin/aarch64-none-elf-]

--threads 4:8 = the 8 busiest functions of guest thread 4. A line per instruction near a sample, its samples in front; "..."
where nothing was sampled. A cache miss shows on the instruction after the load that missed, or on the one that uses it."""
import bisect
import collections
import struct
import subprocess
import sys

NEAR = 10      # instructions shown before and after a sampled one
args = sys.argv[1:]
wanted = args[args.index("--threads") + 1] if "--threads" in args else "4:8,3:4"
tools = args[args.index("--bin") + 1] if "--bin" in args else "/opt/devkitpro/devkitA64/bin/aarch64-none-elf-"
data = open(args[0], "rb").read()
elf = args[1]
magic, code_ref, _, _ = struct.unpack_from("<8sQQQ", data, 0)
assert magic.startswith((b"HZPROF1", b"HZPROF2")), "not a profile file"
head, record = struct.unpack_from("<II", data, 32) if magic.startswith(b"HZPROF2") else (32, 24)

symbols = []
for line in subprocess.run([tools + "nm", "-n", "--defined-only", elf], capture_output=True, text=True).stdout.splitlines():
    p = line.split(None, 2)
    if len(p) == 3 and p[1] in "tTwW" and not p[2].startswith("$"):
        symbols.append((int(p[0], 16), p[2]))
symbols.sort()
starts = [a for a, _ in symbols]
base = code_ref - next(a for a, n in symbols if n == "__libnx_exception_handler")

at = collections.defaultdict(collections.Counter)      # thread -> address in the ELF -> samples
for i in range((len(data) - head) // record):
    thread, _, pc = struct.unpack_from("<IIQ", data, head + i * record)
    at[thread][pc - base] += 1

for part in wanted.split(","):
    thread, count = (int(x) for x in part.split(":"))
    total = sum(at[thread].values())
    by_function = collections.Counter()
    for a, n in at[thread].items():
        k = bisect.bisect_right(starts, a) - 1
        if 0 <= k < len(symbols) - 1 and not symbols[k][1].startswith("svc"):
            by_function[k] += n
    for k, n in by_function.most_common(count):
        lo, hi = symbols[k][0], next(a for a in starts[k + 1:] if a > symbols[k][0])
        print(f"\n######## thread {thread}: {symbols[k][1]}  {100 * n / total:.1f}%  ({n} samples, {hi - lo} bytes)")
        text = subprocess.run([tools + "objdump", "-d", "--no-show-raw-insn", f"--start-address={lo}", f"--stop-address={hi}", elf],
                              capture_output=True, text=True).stdout
        lines = []
        for line in text.splitlines():
            a, colon, rest = line.strip().partition(":")
            if colon and rest.startswith("\t"):
                lines.append((int(a, 16), rest.strip().expandtabs()))
        near = set()
        for j, (a, _) in enumerate(lines):
            if at[thread][a]:
                near.update(range(max(0, j - NEAR), min(len(lines), j + NEAR + 1)))
        last = -1
        for j in sorted(near):
            if j != last + 1:
                print("      ...")
            a, rest = lines[j]
            print(f"{at[thread][a] or '':>5} {a - lo:6x}  {rest}")
            last = j
