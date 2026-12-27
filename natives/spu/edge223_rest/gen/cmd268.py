#!/usr/bin/env python3
"""cmd268.py <edge223_rest_k_5740.inc> [--write] [--check]

Puts the hooks of the native command block recorder (natives/spu/edge223_cmd.h) into the generated driver of the lifted function 0x5740
after instrument254.py has run. Every added line ends in the marker /* cmd268 */, so the text before this pass is recovered by dropping them
(strip()); --check proves that and that the added lines are exactly what this script produces.

One site is hooked, the call out to the lifted function 0x6A40 (the vertex-format part of the command block):
  - before the call out: while PS3_EDGE_CMD_NATIVE is not 0, edge_cmd_enter() either builds the command quadwords natively (the call out
    is skipped) or leaves the call out to run (declined call, or a check run that keeps its prediction);
  - after the call out: in a check run, edge_cmd_leave() compares what the lifted function wrote with the prediction.
The gate is one relaxed load of the mode; with the switch off the driver does the same work as before."""
import re, sys

MARK = "/* cmd268 */"
CALLOUT_START = re.compile(r"^    \{   /\* call out to the lifted function 0x6A40 ")
CALLOUT_END = "    }"
DONE_LABEL = "cmd268_done:;"

BEFORE_LINES = [
    "    if (__builtin_expect(edge_cmd_mode_fast() != EDGE_CMD_OFF, 0)) {",
    "        const edge_cmd_args cmd268_in = { R[0], R[1], R[3]._u32[0], R[4]._u32[0], R[5]._u32[0], { R[80], R[81], R[82], R[83], R[84], R[85], R[86] } };",
    "        if (edge_cmd_enter(ctx, &cmd268_in)) goto cmd268_done;",
    "    }",
]
AFTER_LINES = [
    "    if (__builtin_expect(edge_cmd_mode_fast() == EDGE_CMD_CHECK, 0)) edge_cmd_leave(ctx);",
    "    " + DONE_LABEL,
]

def marked(line):
    return "%s %s" % (line, MARK)

def strip_cmd268(text):
    return "\n".join(line for line in text.split("\n") if not line.rstrip().endswith(MARK))

def build(text):
    lines = text.split("\n")
    sites = [i for i, line in enumerate(lines) if CALLOUT_START.match(line)]
    assert len(sites) == 1, "expected one call out to 0x6A40, found %d" % len(sites)
    start = sites[0]
    end = next(i for i in range(start + 1, len(lines)) if lines[i] == CALLOUT_END)
    out = lines[:start] + [marked(l) for l in BEFORE_LINES] + lines[start:end + 1] + [marked(l) for l in AFTER_LINES] + lines[end + 1:]
    return "\n".join(out)

if __name__ == "__main__":
    path = sys.argv[1]
    current = open(path).read()
    base = strip_cmd268(current)
    rebuilt = build(base)
    if "--check" in sys.argv[2:]:
        same = rebuilt == current
        print("%s: text before this pass recovered by strip_cmd268(); added lines %s" % (path, "are what cmd268.py produces" if same else "DIFFER from cmd268.py"))
        sys.exit(0 if same else 1)
    if "--write" in sys.argv[2:]:
        open(path, "w").write(rebuilt)
        print("wrote %s: %d lines added" % (path, rebuilt.count("\n") - base.count("\n")))
