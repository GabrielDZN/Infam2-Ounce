#!/usr/bin/env python3
"""The pass on sample text: stretches and groups (labels, calls, r1 changes, page spans), facts, refusals, byte identity."""
import collections
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[5] / "switch" / "scripts"))
import ppu_codegen_post as cg  # noqa: E402

PREAMBLE = '#include "ppu_recomp.h"\n#include "ppu_vmx.h"\n\n'


def unit(*body):
    return PREAMBLE + "void func_00000000(ppu_context* ctx) {\n        PPU_MM_SNAP\n" + "".join(
        ("" if l.endswith(":") else "        ") + l + "\n" for l in body) + "}\n"


def rewrite(text, parts=("stores", "vmx"), mode=1):
    stats, refusals = collections.Counter(), collections.Counter()
    return cg.rewrite_unit("ppu_recomp_000.cpp", text, mode, list(parts), stats, refusals), stats, refusals


def stores(*offsets):
    return ["vm_write64(r1 + %s, r%d);" % (offset, i + 3) for i, offset in enumerate(offsets)]


class Stores(unittest.TestCase):
    def test_three_stores_form_one_group_with_their_span(self):
        out, stats, _ = rewrite(unit(*stores("-0x30", "-0x28", "-0x10")))
        self.assertEqual(stats["groups"], 1)
        self.assertIn("_cg_lo = (uint32_t)(r1 + (-48)); _cg_s = ppu_sr_begin(_cg_lo, 40u);", out)
        self.assertIn("_cg_o[] = {8, 136, 520}; ppu_sr_end(_cg_s, _cg_lo, 40u, _cg_o, 3);", out)
        self.assertEqual(out.count("ppu_sr_st64(&_mm, _cg_s, "), 3)

    def test_two_stores_are_left_alone(self):
        out, stats, refusals = rewrite(unit(*stores("-0x30", "-0x28")))
        self.assertEqual(out, unit(*stores("-0x30", "-0x28")))
        self.assertEqual(refusals["stores: fewer than three in the stretch"], 2)

    def test_label_call_branch_and_loop_end_a_stretch(self):
        for barrier in ("loc_1:", "func_00000010(ctx);", "if (cr6 & 2) goto loc_1;", "for (;;) {", "PPU_FENCE();",
                        "ppu_stwcx32(r3, r4, r5);", "lv2_syscall(ctx);", "DRAIN_TRAMPOLINE(ctx);", "return;"):
            with self.subTest(barrier=barrier):
                _, stats, _ = rewrite(unit(*stores("-8", "-16"), barrier, *stores("-24", "-32")))
                self.assertEqual(stats["groups"], 0)

    def test_r1_adjustments_are_tracked(self):
        out, stats, _ = rewrite(unit("vm_write64(r1 + -0x90, r1); r1 += -0x90;", "vm_write64(r1 + 0x70, r30);",
                                     "r1 = r1 + (int64_t)(0x40);", "vm_write64(r1 + 0x30, r31);"))
        self.assertEqual(stats["groups"], 1)
        self.assertIn("_cg_lo = (uint32_t)(r1 + (-144)); _cg_s = ppu_sr_begin(_cg_lo, 120u);", out)
        self.assertIn("_cg_o[] = {8, 1800, 1800}", out)

    def test_unknown_r1_write_ends_a_stretch(self):
        _, stats, _ = rewrite(unit(*stores("-8", "-16"), "r1 = vm_read64(r1 + 0);", *stores("-24", "-32")))
        self.assertEqual(stats["groups"], 0)

    def test_span_limit_covers_a_page_crossing_group_and_no_wider(self):
        _, stats, _ = rewrite(unit(*stores("0", "8", "0xFF0")))
        self.assertEqual(stats["groups"], 1)
        _, stats, refusals = rewrite(unit(*stores("0", "8", "0xFF8")))
        self.assertEqual(stats["groups"], 0)
        self.assertEqual(refusals["stores: group wider than 4088 bytes"], 3)

    def test_brace_less_body_is_not_part_of_a_stretch(self):
        _, stats, _ = rewrite(unit(*stores("-8", "-16"), "if (x)", "vm_write64(r1 + -24, r3);"))
        self.assertEqual(stats["groups"], 0)


class Vectors(unittest.TestCase):
    def facts_of_last_add(self, *body):
        out, _, _ = rewrite(unit(*body, "vmx_vaddfp(&v9, &v1, &v1, ctx->vscr);"))
        last = [l for l in out.split("\n") if "&v9" in l][-1]
        return last.split("ctx->vscr, ")[1].split(")")[0] if "PPU_CG_" in last else None

    def test_producers(self):
        add = "vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);"
        self.assertEqual(self.facts_of_last_add(add), "3u, 3u")
        self.assertEqual(self.facts_of_last_add("vmx_vrefp(&v1, &v2, ctx->vscr);"), "1u, 1u")

    def test_load_label_call_and_halfword_shift_drop_the_facts(self):
        add = "vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);"
        for spoiler in ("{ uint64_t ea = (r3) & ~0xFULL; vm_raw_ld16(&v1, ea); }", "loc_1:", "func_00000010(ctx);",
                        "{ uint8_t tmp[32]; memcpy(tmp, &v1, 16); memcpy(tmp+16, &v1, 16); memcpy(&v1, tmp + 2, 16); }",
                        "hz_anim_permute(&v1, &v1, &v2);", "something_new(&v1);"):
            with self.subTest(spoiler=spoiler):
                self.assertIsNone(self.facts_of_last_add(add, spoiler))

    def test_word_shift_keeps_the_facts(self):
        self.assertEqual(self.facts_of_last_add(
            "vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);",
            "{ uint8_t tmp[32]; memcpy(tmp, &v1, 16); memcpy(tmp+16, &v1, 16); memcpy(&v1, tmp + 8, 16); }"), "3u, 3u")

    def test_each_form_takes_the_vscr_of_its_statement_and_adds_no_line_after_a_call(self):
        out, _, _ = rewrite(unit("vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);", "vmx_vaddfp(&v9, &v1, &v1, ctx->vscr);",
                                 "func_00000010(ctx);"), parts=("vmx",))
        self.assertIn("PPU_CG_VADDFP(&v9, &v1, &v1, ctx->vscr, 3u, 3u);", out)
        self.assertIn("func_00000010(ctx);\n}", out)

    def test_an_unknown_vscr_use_stops_the_pass(self):
        for body in ("ctx->vscr = 0;", "vmx_mtvscr(&v1, &ctx->vscr);", "f(ctx->vscr & 1);"):
            with self.subTest(body=body), self.assertRaises(cg.Refused):
                rewrite(unit(body))


class Safety(unittest.TestCase):
    TEXT = unit(*stores("-8", "-16", "-24"), "#ifdef __SWITCH__", *stores("-32", "-40", "-48"), "#endif",
                "hz_anim_permute(&v1, &v2, &v3);", "vmx_vmaddfp(&v1, &v2, &v3, &v4, ctx->vscr);",
                "vmx_vaddfp(&v9, &v1, &v1, ctx->vscr);")

    def test_hand_lines_stay_and_the_rewrite_can_be_undone(self):
        out, _, _ = rewrite(self.TEXT)
        block = self.TEXT[self.TEXT.index("#ifdef"):self.TEXT.index("#endif")]
        self.assertIn(block, out)
        self.assertIn("        hz_anim_permute(&v1, &v2, &v3);\n", out)
        self.assertEqual(cg.undo(out), self.TEXT)
        self.assertNotEqual(out, self.TEXT)

    def test_a_listed_function_keeps_that_part_of_its_text(self):
        stats, refusals = collections.Counter(), collections.Counter()
        out = cg.rewrite_unit("ppu_recomp_000.cpp", self.TEXT, 1, ["stores", "vmx"], stats, refusals,
                              {("vmx", "func_00000000")})
        self.assertNotIn("PPU_CG_V", out)
        self.assertIn("ppu_sr_st64", out)
        self.assertEqual(refusals["vmx: function on the skip list"], 1)

    def test_rewritten_input_is_refused(self):
        with self.assertRaises(cg.Refused):
            rewrite(rewrite(self.TEXT)[0])

    def test_mode_0_copies_every_byte(self):
        with tempfile.TemporaryDirectory() as folder:
            source, output = Path(folder) / "in", Path(folder) / "out"
            source.mkdir()
            (source / "ppu_recomp_000.cpp").write_bytes(self.TEXT.encode() + b"\xff\r\n")
            cg.run(source, output, 0, ["stores", "vmx"])
            self.assertEqual((output / "ppu_recomp_000.cpp").read_bytes(), (source / "ppu_recomp_000.cpp").read_bytes())


if __name__ == "__main__":
    unittest.main()
