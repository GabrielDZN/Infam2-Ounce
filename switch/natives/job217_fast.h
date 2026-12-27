/* job217_fast.h -- helpers of the FAST variants of the job 217 enemy kernels (fp3c j217, 2026-12-06). Included by job217_native.c after the three
 * job217_k_<addr>.inc files and before job217_f_<addr>.inc (which job217_gen_fast.py makes from the same lifted functions). Switch build and host test.
 *
 * Why the fast variants are cheaper (run 139: k_46D0 2.16%, k_6740 1.20%, k_5E58 0.42% of all busy samples; dynamic aarch64 instruction counts per call in RESULT.md):
 *   K_LDB / K_STB   a local-store access whose address is an ENTRY base register + a constant (the generator's abstract value, the same one that classifies the
 *                   stores against the constant pool) goes through a pointer made once at the entry: `ldr q, [P, #off]` + `rev32`, where the lifted accessor's
 *                   form is `add` + `and 0x3FFF0` + `ldr` + `rev32` (spu_ls_read128 / spu_ls_write128 mask the address at every access). The base's alignment and
 *                   its range (base + lowest offset >= 0, base + highest offset + 16 <= 0x40000) are checked once at the entry (K_RANGE_BOUNDS); a call that
 *                   fails them is declined before anything is written and the lifted function runs. Inside that range the mask changes nothing, so the
 *                   accesses read and write the same quadwords, in the same order, as before.
 *   K_FI            spu_fi in 19 vector operations instead of 23 (algebra in the comment of k_fi); exhaustively tested against spu_fi_exact (j217/RESULT.md).
 *   K_POOL_OK_F     the three-quadword constant-pool check as three loads and byte compares without the byte swap.
 *   (the generated text also reads the speculation cap and the failure counters through locals: one load of the cap per call instead of one per speculative run.) */
#ifndef JOB217_FAST_H
#define JOB217_FAST_H

#if !(defined(SPU_LS_FASTPATH) && SPU_LS_FASTPATH)
#error "job217_fast.h needs SPU_LS_FASTPATH (the lifted accessors without the debug probes, ctx->ls_store as the store)"
#endif

/* ---- local-store access through a pointer into the store: the body of spu_ls_read128 / spu_ls_write128 (FASTPATH form) without the address mask ---- */
static inline __attribute__((always_inline)) u128 k_ldb(const uint8_t* p)
{
    u128 v;
#if SPU_LS_VEC
    _mm_storeu_si128((__m128i*)v._u8, spu_ls_bswap_words(_mm_loadu_si128((const __m128i*)p)));
#elif defined(__ARM_NEON)
    vst1q_u8(v._u8, vrev32q_u8(vld1q_u8(p)));
#else
    for (int i = 0; i < 4; i++)
        v._u32[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) | ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
#endif
    return v;
}
static inline __attribute__((always_inline)) void k_stb(uint8_t* p, u128 val)
{
#if SPU_LS_VEC
    _mm_storeu_si128((__m128i*)p, spu_ls_bswap_words(_mm_loadu_si128((const __m128i*)val._u8)));
#elif defined(__ARM_NEON)
    vst1q_u8(p, vrev32q_u8(vld1q_u8(val._u8)));
#else
    for (int i = 0; i < 4; i++) {
        const uint32_t w = val._u32[i];
        p[i * 4] = (uint8_t)(w >> 24); p[i * 4 + 1] = (uint8_t)(w >> 16); p[i * 4 + 2] = (uint8_t)(w >> 8); p[i * 4 + 3] = (uint8_t)w;
    }
#endif
}
#define K_LDB(P, off)        k_ldb((P) + (off))
#define K_STB(P, off, val)   k_stb((P) + (off), (val))

/* the accesses at b + lo .. b + hi (quadwords, so hi + 16 is the end) stay inside the 256 KB store (no wrap: the lifted accessor's mask is then the identity) */
static inline int K_RANGE_BOUNDS(uint32_t b, int lo, int hi)
{
    if (b >= 0x40000u) return 0;
    const int64_t a0 = (int64_t)b + lo, a1 = (int64_t)b + hi + 16;
    return a0 >= 0 && a1 <= 0x40000;
}

#ifdef K_VERIFY
/* the claim of the generator: the (masked) address of the lifted access equals the entry base + the offset the fast access uses */
#define K_VER_A(ADDR, E, off, id) do { const uint32_t _a = (uint32_t)(ADDR) & 0x3FFF0u, _b = ((uint32_t)((E) + (uint32_t)(off))) & 0x3FFF0u; if (_a != _b) { \
    fprintf(stderr, "K_VERIFY: access claim %s wrong: %05X against %05X\n", id, _a, _b); abort(); } } while (0)
#endif

/* ---- spu_fi: floating interpolate (the Newton step after frest / frsqest), the lanes of spu_fi's NEON form with fewer operations.
 * With est = the estimate (b) and y = the low 19 bits of the operand (a), spu_fi computes (spu_fi_exact: the 64-bit magnitude, then truncation)
 *     hi = base << 19, base = est bits 10..22;  p = step * y, step = est bits 0..9;  d = hi - p (mod 2^32);  brw = hi < p
 *     frac = (brw ? d >> 8 : d >> 9) & 0x7FFFFF;  e2 = e - brw, e = est bits 23..30;  zero when e == 0 or e2 == 0;
 *     result = sign | e2 << 23 | frac, or +0.
 * Here: hi = (est << 9) & 0xFFF80000 (the same field); d + (d & brw) = d << 1 where brw, so one shift by 9 gives both fractions and the 23-bit
 * width makes the mask unnecessary (bit 8..30 of d where brw: the lifted (d >> 8) & 0x7FFFFF); the exponent field (est & 0x7F800000) minus 1 << 23 where
 * brw is e2 << 23 mod 2^32, and a result is +0 exactly when e2 << 23 is outside 1 << 23 .. 255 << 23 (e = 0 gives 0 or 0xFF800000, e2 = 0 gives 0):
 * (x - 0x00800000) > 0x7F000000, unsigned. Plain vector extensions: the same text runs on the host test and on aarch64. */
static inline __attribute__((always_inline)) u128 k_fi(u128 a, u128 b)
{
    const kv4 est = K_V(b);
    const kv4 y = K_V(a) & (kv4){ 0x7FFFFu, 0x7FFFFu, 0x7FFFFu, 0x7FFFFu };
    const kv4 hi = (est << 9) & (kv4){ 0xFFF80000u, 0xFFF80000u, 0xFFF80000u, 0xFFF80000u };
    const kv4 p = (est & (kv4){ 0x3FFu, 0x3FFu, 0x3FFu, 0x3FFu }) * y;
    const kv4 d = hi - p;
    const kv4 brw = (kv4)(hi < p);                                   /* all ones where the subtraction borrowed */
    const kv4 frac = (d + (d & brw)) >> 9;
    const kv4 e2s = (est & (kv4){ 0x7F800000u, 0x7F800000u, 0x7F800000u, 0x7F800000u }) + (brw << 23);
    const kv4 zero = (kv4)((e2s - (kv4){ 0x00800000u, 0x00800000u, 0x00800000u, 0x00800000u }) > (kv4){ 0x7F000000u, 0x7F000000u, 0x7F000000u, 0x7F000000u });
    const kv4 res = ((est & (kv4){ 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u }) | e2s | frac) & ~zero;
    return K_U(res);
}
#define K_FI(a, b) k_fi((a), (b))

/* For a shufb controlled by cbd/chd/cwd the only bytes selected from a
 * are its low byte, halfword or word. The SPU numbers bytes in a word
 * in the opposite order to the host. Mask off the sub-lane offset. */
K_AI u128 k_insert(u128 a, u128 b, uint32_t pos, unsigned width)
{
    typedef uint8_t bytes16 __attribute__((vector_size(16)));
    const bytes16 index = {3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
    const uint8_t alignment = (uint8_t)(16 - width);
    const bytes16 select = (bytes16)((index & alignment) == (uint8_t)(pos & alignment));
    bytes16 replacement, original;
    __builtin_memcpy(&original, &b, 16);
    if (width == 1) {
        replacement = (bytes16){0} + a._u8[0];
    } else if (width == 2) {
        typedef uint16_t halves8 __attribute__((vector_size(16)));
        replacement = (bytes16)((halves8){0} + a._u16[0]);
    } else {
        replacement = (bytes16)((kv4){0} + a._u32[0]);
    }
    return K_U((kv4)((replacement & select) | (original & ~select)));
}

/* Every fraction entry in spu_frest_fraction_lut and spu_frsqest_fraction_lut
 * has base >= step. Thus step * y <= base * (2^19 - 1) and the subtraction
 * cannot borrow, even if a differs from the original estimate operand.
 * The rsqrt estimate always has exponent 62..189 or 255. A reciprocal
 * estimate can have exponent zero, which must produce +0 in either sign. */
K_AI u128 k_fi_estimate(u128 a, u128 b, int is_rsqrt)
{
    const kv4 est = K_V(b);
    const kv4 y = K_V(a) & 0x7ffffu;
    const kv4 high = (est << 9) & 0xfff80000u;
    const kv4 fraction = (high - (est & 0x3ffu) * y) >> 9;
    kv4 result = (est & 0xff800000u) | fraction;
    if (!is_rsqrt)
        result &= (kv4)((est & 0x7f800000u) != 0u);
#ifdef K_VERIFY
    const u128 full = k_fi(a, b);
    if (memcmp(&result, &full, sizeof full)) abort();
#endif
    return K_U(result);
}

/* ---- the constant pool of 0x46D0 / 0x6740 (the three quadwords of k_pool in job217_native.c) compared on the store's own byte order: three loads, no byte swap ---- */
static inline int K_POOL_OK_F(const spu_context* ctx)
{
    static const uint8_t be[3][16] = {
        { 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13 },
        { 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 },
        { 0x3F, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } };
    const uint8_t* p = &SPU_LS_BASE(ctx)[0x9BE0u];
    uint64_t d = 0;
    for (int q = 0; q < 3; q++) {
        uint64_t a, b, c, e;
        memcpy(&a, p + 16 * q, 8); memcpy(&b, p + 16 * q + 8, 8); memcpy(&c, be[q], 8); memcpy(&e, be[q] + 8, 8);
        d |= (a ^ c) | (b ^ e);
    }
    return d == 0;
}

_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "job 217 fast paths need little-endian lanes");

/* The pool contains three complete quadwords. A narrowed store sets the
 * same flag as a full write to its containing quad. */
K_AI void k_mark_pool_write(uint32_t* dirty, uint32_t offset)
{
    enum { POOL_FIRST = 0x9BE0u, POOL_BYTES = sizeof(k_pool) };
    *dirty |= (uint32_t)(offset - POOL_FIRST < POOL_BYTES);
}

/* The curve's SHUFB masks select byte 3 of the rotated quad. The rotate
 * count is base + 13 + channel. Do not equate step with channel, since
 * the original quad fetch uses a separate register for its offset. */
K_AI u128 k_curve_byte(const spu_context* ctx, uint32_t base, uint32_t step,
                       unsigned channel, u128 previous)
{
    const uint32_t quad = (base + step) & (SPU_LS_SIZE - 16u);
    previous._u8[SPU_W(channel)] = ctx->ls_store[quad | ((base + channel) & 15u)];
    return previous;
}

/* The geometry inserts take a single word or halfword from the first
 * lane. CWD/CHD select a naturally aligned field even for odd positions.
 * The private fast-path store has no observers between load and insert. */
K_AI void k_store_vertex_word(spu_context* ctx, uint32_t at, uint32_t word, uint32_t* dirty)
{
    const uint32_t offset = at & (SPU_LS_SIZE - 4u);
    k_mark_pool_write(dirty, offset);
    const uint32_t value = SPU_BSWAP32(word);
    __builtin_memcpy(ctx->ls_store + offset, &value, sizeof(value));
}

K_AI void k_store_vertex_half(spu_context* ctx, uint32_t at, uint32_t lane, uint32_t* dirty)
{
    const uint32_t offset = at & (SPU_LS_SIZE - 2u);
    k_mark_pool_write(dirty, offset);
    ctx->ls_store[offset] = (uint8_t)(lane >> 8);
    ctx->ls_store[offset + 1u] = (uint8_t)lane;
}

/* The four low bytes replace only the first word of the spilled colour.
 * The other words are live if a later load aliases that frame slot. */
K_AI u128 k_pack_rgba(u128 channels, u128 previous)
{
    previous._u32[0] = (channels._u32[0] << 24) | ((channels._u32[1] & 255u) << 16) |
                       ((channels._u32[2] & 255u) << 8) | (channels._u32[3] & 255u);
    return previous;
}

/* Preserve the first read made before the stack spills. Subsequent byte
 * inserts reload the preceding store with no other local-store access
 * between them. */
K_AI void k_store_rgba(spu_context* ctx, uint32_t at, u128 first, uint32_t rgba, uint32_t* dirty)
{
    const uint32_t quad = at & (SPU_LS_SIZE - 16u);
    k_mark_pool_write(dirty, quad);
    if (!(at & 3u)) {
        first._u32[(at >> 2) & 3u] = rgba;
        spu_ls_write128(ctx, at, first);
        return;
    }
    first._u8[SPU_W(at & 15u)] = (uint8_t)(rgba >> 24);
    spu_ls_write128(ctx, at, first);
    const uint32_t last = (at + 3u) & (SPU_LS_SIZE - 16u);
    k_mark_pool_write(dirty, last);
    ctx->ls_store[(at+1u) & (SPU_LS_SIZE-1u)] = (uint8_t)(rgba >> 16);
    ctx->ls_store[(at+2u) & (SPU_LS_SIZE-1u)] = (uint8_t)(rgba >> 8);
    ctx->ls_store[(at+3u) & (SPU_LS_SIZE-1u)] = (uint8_t)rgba;
}

/* Use one table read only at sites with identical lane bits. Match the
 * estimate instructions, including exponent zero and signed inputs. */
K_AI u128 k_frest_splat(u128 value)
{
#ifdef K_VERIFY
    const uint32_t bits = value._u32[0];
    K_VER_C(value, bits, bits, bits, bits, "46D0 reciprocal broadcast");
#endif
    const uint32_t result = spu__frest_word(value._u32[0]);
    return K128(result, result, result, result);
}

K_AI u128 k_frsqest_splat(u128 value)
{
#ifdef K_VERIFY
    const uint32_t bits = value._u32[0];
    K_VER_C(value, bits, bits, bits, bits, "46D0 reciprocal root broadcast");
#endif
    const uint32_t result = spu__frsqest_word(value._u32[0]);
    return K128(result, result, result, result);
}

#endif /* JOB217_FAST_H */
