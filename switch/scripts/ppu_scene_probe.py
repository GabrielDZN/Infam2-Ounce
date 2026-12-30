#!/usr/bin/env python3
"""Emit six read-only build overlays from the completed stores,vmx mode 1 units."""
from pathlib import Path
import argparse
import hashlib
import tempfile

# Timer IDs match hz_scene283.inc. Use a whole call, including any drain.
SITES = (
    ("004", "001EF3AC", "func_0016B674(ctx); DRAIN_TRAMPOLINE(ctx);", 11341970,
     "029d70545f393bcaa3546ced10c920e954e3a8527c060b6e790aa8c7f42f1914"),
    ("006", "0030A0F8", "ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);", 10299572,
     "0ce0efc3555d6d11d6cea0e43e9761b574cfdd7e729e2efa026df659528fec5c"),
    ("002", "00109048", "func_001081B8(ctx); DRAIN_TRAMPOLINE(ctx);", 10650102,
     "29f6964d15933b458af0d74d0c29fac59910959acee5294b86c4f3586e24abcb"),
    ("011", "00531B00", "func_002B9A88(ctx);", 9729153,
     "7fea1d6c26465207941500a5e204f75fb4400a40a4399b7710fd1098f02b622d"),
    ("005", "002B6ED8", "func_001BFDA4(ctx); DRAIN_TRAMPOLINE(ctx);", 10684295,
     "fa0045870cc72ce02282ab2289a32a83ee5017226e461e9e98be632456b90d22"),
    ("015", "00718CF4", "func_001F4594(ctx);", 8686554,
     "d415a5de856be8b347d51c11e3df9e30d844b672a11b559a0703dad761566a53"),
)
# Subcalls below the 00531B00 branch. 002B6ED8 is the existing factory
# measurement. 002B9640 identifies a conditional call in an inlined body.
DETAIL_005 = (
    ("002B6F98", "func_002B5A94(ctx);"),
    ("002B7280", "func_004EB804(ctx);"),
    ("002B92AC", "func_000B0910(ctx);"),
    ("002B9344", "func_00079AA4(ctx);"),
    ("002B9388", "func_000B3E3C(ctx);"),
    ("002B93A8", "func_002B681C(ctx);"),
    ("002B94C0", "func_002B6BF4(ctx);"),
    ("002B94E0", "func_002B7A44(ctx);"),
    ("002B9510", "func_0004C80C(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B9544", "ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B95A0", "func_002B6D74(ctx);"),
    ("002B95B8", "func_002B6B4C(ctx);"),
    ("002B95C4", "func_002B64BC(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B95DC", "func_002B6394(ctx);"),
    ("002B960C", "ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B9638", "func_002B87E0(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B9664", "func_0007AA3C(ctx);"),
    ("002B9680", "func_002B7B30(ctx);"),
    ("002B96A0", "func_002B7B30(ctx);"),
    ("002B9788", "func_004E9C38(ctx);"),
    ("002B97B0", "func_002B5FFC(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B97BC", "func_004CF28C(ctx);"),
    ("002B97DC", "func_004CF35C(ctx);"),
    ("002B9808", "func_00328940(ctx);"),
    ("002B9864", "func_002B9224(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B9640", "func_0007A010(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B6558", "ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B6584", "func_001BE00C(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B65D0", "func_002B6114(ctx);"),
    ("002B8898", "func_0010F2D8(ctx);"),
    ("002B88D4", "ps3_indirect_call(ctx); DRAIN_TRAMPOLINE(ctx);"),
    ("002B8970", "func_002B866C(ctx);"),
)
INCLUDE = b'#include "ppu_recomp.h"\n'
DECLARATIONS = (b'extern "C" uint64_t hz_scene283_begin(unsigned, unsigned);\n'
                b'extern "C" void hz_scene283_end(unsigned, uint64_t);\n')


def scope(source, site, lr, call):
    anchor = f"ctx->lr = 0x{lr};".encode("ascii")
    if source.count(anchor) != 1:
        raise ValueError(f"{lr}: missing or duplicate insertion point")
    first = source.index(anchor)
    if lr == "002B9640":
        if not source.startswith(anchor + b"  /* PPU_XINLINE func_0007A198 */\n", first):
            raise ValueError(f"{lr}: missing inline body")
        for _ in range(5):
            first = source.index(b"\n", first) + 1
        prefix = b"        { ctx->gpr[3] = r3; "
        if not source.startswith(prefix + call, first):
            raise ValueError(f"{lr}: missing conditional call")
    line = source[first:source.index(b"\n", first)]
    if line.count(call) != 1:
        raise ValueError(f"{lr}: missing or duplicate call")
    if b"DRAIN_TRAMPOLINE" in line.split(call, 1)[1]:
        raise ValueError(f"{lr}: omitted drain")
    timed = (b"{ const uint64_t scene283_start = hz_scene283_begin((unsigned)ctx->thread_id, "
             + f"{site}u); ".encode("ascii") + call
             + f" if (scene283_start) hz_scene283_end({site}u, scene283_start); }}".encode("ascii"))
    at = first + line.index(call)
    return at, call, timed


def measure(source, site, lr, call, detail=()):
    if source.count(INCLUDE) != 1 or b"hz_scene283_" in source:
        raise ValueError(f"{lr}: missing header or repeated instrumentation")
    changes = [scope(source, site, lr, call)]
    for subsite, (link, child) in enumerate(detail, len(SITES)):
        changes.append(scope(source, subsite, link, child.encode("ascii")))
    result = bytearray()
    cursor = 0
    for at, original, timed in sorted(changes):
        if at < cursor:
            raise ValueError(f"{lr}: overlapping calls")
        result.extend(source[cursor:at])
        result.extend(timed)
        cursor = at + len(original)
    result.extend(source[cursor:])
    result = bytes(result).replace(INCLUDE, INCLUDE+DECLARATIONS)
    restored = result.replace(DECLARATIONS, b"")
    for _, original, timed in changes:
        if restored.count(timed) != 1:
            raise ValueError(f"{lr}: missing or duplicate scope")
        restored = restored.replace(timed, original)
    if restored != source:
        raise ValueError(f"{lr}: inserted scope does not round trip")
    return result


def check_detail_sites(sites):
    # The main-thread clocks in hz_scene283.inc use these exact ranges.
    links = ("6F98 7280 92AC 9344 9388 93A8 94C0 94E0 9510 9544 95A0 "
             "95B8 95C4 95DC 960C 9638 9664 9680 96A0 9788 97B0 97BC 97DC 9808 9864 "
             "9640 6558 6584 65D0 8898 88D4 8970").split()
    if (len(SITES) != 6 or len(sites) + len(SITES) != 38 or
            [lr for lr, _ in sites] != ["002B" + link for link in links]):
        raise ValueError("unexpected scene clock identifiers")


def generate(folder, output):
    check_detail_sites(DETAIL_005)
    if folder.is_symlink() or not folder.is_dir() or output.is_symlink() or output.exists():
        raise ValueError("need a source directory and a fresh destination")
    if folder.resolve() in output.resolve().parents:
        raise ValueError("destination inside source")
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        target = Path(tmp)/"sites"
        target.mkdir()
        for index, (unit, lr, call, length, digest) in enumerate(SITES):
            path = folder / f"ppu_recomp_{unit}.cpp"
            if path.is_symlink() or not path.is_file() or path.stat().st_size != length:
                raise ValueError(f"unexpected input for {unit}")
            original = path.read_bytes()
            if hashlib.sha256(original).hexdigest() != digest:
                raise ValueError(f"changed generated unit {unit}")
            detail = DETAIL_005 if unit == "005" else ()
            result = measure(original, index, lr, call.encode("ascii"), detail)
            with (target/path.name).open("xb") as dest:
                dest.write(result)
            print(index, lr, path.name, hashlib.sha256(result).hexdigest())
        # Claim only a fresh directory. On any failure the build stops
        # before creating the compiler mounts, even if a partial set exists.
        output.mkdir()
        for path in target.iterdir():
            path.rename(output / path.name)
    print(f"verified {len(SITES)} scene sites and {len(DETAIL_005)} nested calls")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        generate(args.folder, args.output)
    except (OSError, ValueError) as error:
        raise SystemExit(f"scene overlay refused: {error}")
