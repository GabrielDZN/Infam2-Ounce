"""mutate_dec_loops.py <copy of aud_dec_loops.h> <number> -- plants one deliberate error for run_test_dec.sh (MUTATE=<number>).
Where the NEON and the x86 forms differ, both are changed. Every text must be found, or the script fails."""
import sys

MUTATIONS = {
    9: ("a swapped lane in the radix-8 pass", [("AUDQ_PICK(a, b, 6, 1, 4, 3)", "AUDQ_PICK(a, b, 4, 1, 6, 3)")]),
    10: ("a plain multiply-add for the fused one, quadwords",
         [("return vfmaq_f32(c, a, b); }\nAUD_INL audq audq_fms", "return vaddq_f32(c, vmulq_f32(a, b)); }\nAUD_INL audq audq_fms"),
          ("return _mm_fmadd_ps(a, b, c); }\nAUD_INL audq audq_fms", "return _mm_add_ps(_mm_mul_ps(a, b), c); }\nAUD_INL audq audq_fms")]),
    11: ("a plain multiply-add for the fused one, pairs",
         [("return vfma_f32(c, a, b); }", "return vadd_f32(c, vmul_f32(a, b)); }"),
          ("AUD_INL audp audp_fma(audp a, audp b, audp c) { return _mm_fmadd_ps(a, b, c); }",
           "AUD_INL audp audp_fma(audp a, audp b, audp c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }")]),
    12: ("the verdict dropped, quadwords",
         [("return vmaxvq_u32(m) < AUD_LIMIT;", "(void)m; return 1;"),
          ("return _mm_testz_si128(_mm_cmpgt_epi32(m, _mm_set1_epi32((int)AUD_LIMIT - 1)), _mm_set1_epi32(-1));", "(void)m; return 1;")]),
    13: ("the verdict dropped, pairs",
         [("return vmaxv_u32(m) < AUD_LIMIT;", "(void)m; return 1;"),
          ("AUD_INL int audp_mag_ok(audp_mag m) { return audq_mag_ok(m); }", "AUD_INL int audp_mag_ok(audp_mag m) { (void)m; return 1; }")]),
    14: ("the negative-zero flush lost, quadword stores",
         [("vreinterpretq_u8_u32(vandq_u32(x, vtstq_u32(x, vdupq_n_u32(0x7F800000u))))", "vreinterpretq_u8_u32(x)"),
          ("aud_bswap4(aud_flushv(_mm_castps_si128(v)))); }", "aud_bswap4(_mm_castps_si128(v))); }")]),
    15: ("the negative-zero flush lost, word stores",
         [("vreinterpret_u8_u32(vand_u32(x, vtst_u32(x, vdup_n_u32(0x7F800000u))))", "vreinterpret_u8_u32(x)"),
          ("const __m128i b = aud_bswap4(aud_flushv(_mm_castps_si128(v)));", "const __m128i b = aud_bswap4(_mm_castps_si128(v));")]),
    16: ("one pass too many, the falling pair loops", [("while (end <= data - 16u) {", "while (end <= data) {")]),
    17: ("one pass too many, loop 0x3E90", [("while (end > count) {", "while (end + stride > count) {")]),
    18: ("one pass too many, loop 0x4068", [("while (end > data + 16u) {", "while (end > data) {")]),
    19: ("a wrong twiddle step, loop 0x3E90", [("tw_one += stride;", "tw_one += stride + 16u;")]),
    20: ("a wrong twiddle step, loop 0x4068", [("offset += stride;\n        passes++;\n    }\n    aud_advance_by(&R[32]",
                                                "offset += 2u * stride;\n        passes++;\n    }\n    aud_advance_by(&R[32]")]),
    21: ("a wrong twiddle step, the butterfly loops", [("tw += stride;\n        count += stride;", "tw += stride + 16u;\n        count += stride;")]),
    22: ("a wrong twiddle step, the pair loops", [("data -= 16u;\n        tw += stride;", "data -= 16u;\n        tw += stride + 8u;")]),
    23: ("a carried register not moved on", [("    aud_advance(&R[12], &R[stride_reg], passes);\n", "")]),
    24: ("one pass too many, loop 0x37C8", [("while (end <= high - 16u) {", "while (end <= high) {")]),
    25: ("one pass too many, the butterfly loops", [("end > count) {\n        if", "end + stride > count) {\n        if")]),
    26: ("one pass too many, loop 0x3F68", [("while (high - 16u > low + 16u) {", "while (high > low + 16u) {")]),
}


def main(path, number):
    what, changes = MUTATIONS[number]
    text = open(path).read()
    for old, new in changes:
        if text.count(old) != 1:
            sys.exit("mutation %d (%s): found %d times: %s" % (number, what, text.count(old), old))
        text = text.replace(old, new)
    open(path, "w").write(text)
    print("mutation %d: %s" % (number, what))


if __name__ == "__main__":
    main(sys.argv[1], int(sys.argv[2]))
