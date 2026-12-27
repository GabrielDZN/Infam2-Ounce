"""Fill the native reject-loop template from the player's job 204 translation.

An @rows directive names a function, local label, zero-based starting assignment
and count. Count only SPU register operations, so native entry hooks and trace
lines never shift a range. generate_natives checks the complete result before use.
"""
from pathlib import Path
import re
import sys


FUNCTION = re.compile(r"void jobmod_3af9ed8fe0d4_e14ff0_spu_func_([0-9A-F]{8})\(")
LABEL = re.compile(r"loc_([0-9A-F]{8}):")
ASSIGNMENT = re.compile(r"\s*ctx->gpr\[\d+\] = spu_")
ROWS = re.compile(r"( *)@rows ([0-9A-F]{8}) ([0-9A-F]{8}) (\d+) (\d+)")


def assignments(source):
    blocks = {}
    function = None
    for line in source.splitlines():
        if match := FUNCTION.match(line):
            function = label = match[1]
        elif match := LABEL.fullmatch(line):
            label = match[1]
        elif function and ASSIGNMENT.match(line):
            operation = re.sub(r"ctx->gpr\[(\d+)\]", r"G(\1)", line.strip())
            blocks.setdefault((function, label), []).append(operation)
    return blocks


def expand(template, blocks):
    for line in template.splitlines():
        if not (match := ROWS.fullmatch(line)):
            yield line
            continue
        indent, function, label, first, count = match.groups()
        start, length = int(first), int(count)
        rows = blocks.get((function, label), [])[start:start + length]
        if len(rows) != length:
            raise SystemExit(f"Missing job 204 register operations at {function}/{label}")
        for operation in rows:
            yield indent + operation


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("Usage: generate_job204_skip.py <spu_recomp.c> <template> <output>")
    source, template, output = map(Path, sys.argv[1:])
    lines = expand(template.read_text(), assignments(source.read_text()))
    with output.open("x") as stream:
        stream.writelines(line + "\n" for line in lines)
