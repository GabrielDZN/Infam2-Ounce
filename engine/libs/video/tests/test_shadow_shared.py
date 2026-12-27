"""Verify the structured shadow shader against synthetic and optional cached modules."""
import argparse
from collections import Counter
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

MATRIX = (256, 257, 258, 259)


def instructions(data):
    words = struct.unpack(f"<{len(data) // 4}I", data)
    assert words[0] == 0x07230203
    start = 5
    while start < len(words):
        n = words[start] >> 16
        assert n and start + n <= len(words)
        yield words[start] & 65535, words[start + 1:start + n]
        start += n


class Shader:
    def __init__(self, data):
        self.literal = {}
        self.ops = {}
        self.instance = None
        self.access = {}
        binding = None
        for op, args in instructions(data):
            if op == 71 and args[1:] == (33, 0):  # Binding 0
                assert binding is None
                binding = args[0]
            elif op == 71 and args[1:] == (11, 43):  # BuiltIn InstanceIndex
                assert self.instance is None
                self.instance = args[0]
            elif op == 43 and len(args) == 3:  # OpConstant
                self.literal[args[1]] = args[2]
            elif op in (61, 128, 132):  # OpLoad, OpIAdd, OpIMul
                self.ops[args[1]] = op, args[2:]
            elif op == 65 and args[2] == binding:  # OpAccessChain
                self.access[args[1]] = args[0], args[3:]
        assert binding and self.access

    def value(self, key, instance):
        if key in self.literal:
            return self.literal[key]
        op, args = self.ops[key]
        if op == 61:
            assert args == (self.instance,)
            return instance
        a, b = [self.value(x, instance) for x in args]
        return a + b if op == 128 else a * b


def check(source, product, order):
    original, shader = Shader(source), Shader(product)
    assert original.instance is None and shader.instance is not None
    assert shader.access.keys() == original.access.keys()
    fixed = len(order) - len(MATRIX)
    assert fixed > 0 and order[fixed:] == MATRIX
    touched = set()
    for key, (kind, path) in original.access.items():
        member = original.literal[path[0]]
        row = 511 + member if member else original.literal[path[1]]
        suffix = path[1:] if member else path[2:]
        out_kind, rewritten = shader.access[key]
        assert out_kind == kind and rewritten[2:] == suffix
        assert shader.literal[rewritten[0]] == 0
        addr = rewritten[1]
        touched.add(row)
        if row not in MATRIX:
            assert shader.literal[addr] == order.index(row)
        else:
            for instance in range(64):
                actual = shader.value(addr, instance)
                expected = fixed + 4 * instance + MATRIX.index(row)
                assert actual == expected and 0 <= actual < 512
    assert touched == set(order)


def cases(source):
    yield "example", source, True
    yield "partial", source.replace("vp.c[258].x", "vp.c[256].x"), False
    yield "dynamic", source.replace("vp.c[19]", "vp.c[gl_VertexIndex]"), False
    yield "instance", source.replace("vertex.w", "float(gl_InstanceIndex)"), False
    yield "all_matrix", source.replace("vp.c[19]", "vp.c[259]").replace("vp.scale", "vp.c[258]").replace(
        "vp.offset", "vp.c[257]"), False
    for extra in (1, 57, 58):
        reads = "".join(f"    mark += vp.c[{511-i}];\n" for i in range(extra))
        reads += "    mark += vp.c[257] + vp.c[19];\n"
        yield f"rows_{7+extra}", source.replace("\n}", "\n" + reads + "}"), extra <= 57


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--corpus", type=Path)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    tests = Path(__file__).resolve().parent
    compiler = os.getenv("GLSLANG_VALIDATOR") or shutil.which("glslangValidator") or "glslang"
    flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if args.sanitize else []
    with tempfile.TemporaryDirectory() as work:
        path = Path(work)
        exe = path / "transform"
        product = path / "packed.spv"
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", *flags, "-I", tests.parent,
                        tests / "test_shadow_shared_transform.c", "-o", exe], check=True)

        def run(module):
            result = subprocess.run([exe, module, product], check=True, text=True, stdout=subprocess.PIPE)
            ordinary, packed = [tuple(map(int, x.split())) for x in result.stdout.splitlines()]
            common = tuple(x for x in ordinary if x not in MATRIX)
            eligible = bool(common) and all(x in ordinary for x in MATRIX)
            assert bool(packed) == eligible, (module.name, ordinary, packed)
            if eligible:
                assert packed == common + MATRIX, (module.name, packed)
                subprocess.run(["spirv-val", "--target-env", "vulkan1.0", product], check=True)
                check(module.read_bytes(), product.read_bytes(), packed)
            return "shared" if packed else "ordinary" if ordinary else "rejected"

        source = (tests / "shadow_indirect.vert").read_text()
        for name, shader, eligible in cases(source):
            file = path / f"{name}.vert"
            file.write_text(shader)
            module = file.with_suffix(".spv")
            subprocess.run([compiler, "-V", "--target-env", "vulkan1.0", file, "-o", module],
                           check=True, stdout=subprocess.DEVNULL)
            assert (run(module) == "shared") == eligible, name
        print("PASS synthetic shared shadow shader accesses and rejections", flush=True)
        if args.corpus:
            stats = Counter(run(file) for file in sorted(args.corpus.glob("*.spv")))
            assert stats["shared"] > 0
            print(f"PASS {sum(stats.values())} cached modules, {dict(stats)}")


if __name__ == "__main__":
    main()
