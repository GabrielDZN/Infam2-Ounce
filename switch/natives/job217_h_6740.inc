/* job217_h_6740.inc -- 0x6740 written by hand: it builds one arc as a chain of points (PS3_J217_FAST bit 8). Include after job217_fast.h, job217_arc.h and
 * job217_arc_cache.h.
 *
 * Exact in the sense of the header of job217_native.c. Three parts: the frame and the constants of the arc (once, with the exact SPU helpers), the
 * point loop (this is where the time goes), and the half-float tail (once, exact helpers).
 *
 * The loop keeps nothing in the store but what a caller or the next call can see: the points, the generator's table, state and last output, the
 * last step (in the frame) and the callee's back chain. The entry test makes sure that the points cannot overwrite anything the loop keeps in a
 * register, so constants are read once and the state is written once.
 *
 * The bounds of the plain arithmetic (arc_direction). Entry: |cos limit| <= 4 and |spread bounds| <= 2^10, else every point takes the exact
 * helpers. Each point: every lane of the step vector v and of the previous direction is <= 2^20 in magnitude, and |v.xyz|^2 >= 2^-20. Then:
 *   length = |v| <= 2^21 and >= 2^-11; a = v / length has xyz about 1 and |w| <= 2^31.
 *   random vector: x = r * 2^-30 + 1e-4 is in [1e-4, 1.0001], y and z are within 3 * 2^10, w = z. Its squared length is in [2^-27, 2^26], so its
 *   normalised form b has every lane about 1.
 *   blend(a, b): |dot| <= 4; the divisor is in [1e-4, 5]; the unclamped weight is below 2^17; a - b and the interpolation are below 2^33. The
 *   squared length of the result is checked to be >= 2^-40, so its reciprocal root is <= 2^21 and c has xyz about 1 and |w| <= 2^54.
 *   blend(previous, c): |dot| <= 2^22; the divisor is in [1e-4, 2^23]; the interpolation is below 2^55, its xyz squared length below 2^44 and again
 *   checked to be >= 2^-40, so the result is below 2^76.
 * Nothing comes near the largest finite number. A point that fails a test is computed again from the same inputs with the exact helpers; no
 * store and no draw depends on which way it went. The position and the step to the target are not bounded by this, so they use the exact helpers. */

#define ARC_STEP_LIMIT      0x1p20f
#define ARC_STEP_MIN_SQ     0x1p-20f
#define ARC_BLEND_MIN_SQ    0x1p-40f
#define ARC_COS_LIMIT       4.0f
#define ARC_SPREAD_LIMIT    0x1p10f
#define ARC_UNIT_PER_DRAW   0x1p-30f
#define ARC_SPREAD_FLOOR    0x38D1B717u                      /* 1e-4: the floor of the random vector's x and of the blend's divisor */
#define ARC_FRAME_BELOW     592
#define ARC_FRAME_ABOVE     32
#define ARC_CONSTANTS_LO    0x9BE0u                          /* the constant pool, the module's constants and the generator: */
#define ARC_CONSTANTS_HI    0xA000u                          /* everything the loop reads or keeps at a fixed address */

#ifdef ARC_STATS
static unsigned long long arc_stat_points, arc_stat_exact_points;
#define ARC_STAT(counter) ((counter)++)
#else
#define ARC_STAT(counter) ((void)0)
#endif
#ifndef ARC_FAULT
#define ARC_FAULT(n) 0                                       /* the tests plant faults here */
#endif

typedef struct {
    u128 step, previous;                                     /* the vector towards the target, and the direction of the point before */
    u128 cosine;                                             /* the blend limit, splat */
    uint32_t spread_x, spread_y, spread_z;                   /* three draws */
    float spread_low, spread_high;                           /* the range of the random vector's y and z */
} arc_point_in;
typedef struct { u128 direction; float length; } arc_point_out;

K_AI u128 arc_splat_word(uint32_t w) { return K128(w, w, w, w); }
K_AI u128 arc_splat_float(float f) { return arc_splat_word(arc_bits(f)); }

/* 0x4078 with plain arithmetic: lerp from `to` towards `from` until the dot product with `from` reaches the limit, then normalise */
K_AI int arc_blend(arc_v4 from, arc_v4 to, float cosine, arc_v4* out)
{
    const float dot = arc_dot3(from, to);
    float divisor = arc_sub(1.0f, dot);
    const float gap = arc_sub(cosine, dot);
    const float floor_value = arc_float(ARC_SPREAD_FLOOR);
    if (floor_value > divisor) divisor = floor_value;
    const float raw = arc_mul(arc_reciprocal(divisor), gap);
    const float weight = raw > 1.0f ? 1.0f : raw > 0.0f ? raw : 0.0f;
    const arc_v4 mixed = arc_vmadd(arc_vsub(from, to), arc_vsplat(ARC_FAULT(1) ? raw : weight), to);
    const float squared = arc_dot3(mixed, mixed);
    if (__builtin_expect(!(squared >= ARC_BLEND_MIN_SQ), 0)) return 0;
    *out = arc_vmul(mixed, arc_vsplat(arc_rsqrt(squared)));
    return 1;
}

/* the new direction and the distance left, with plain arithmetic; 0 = outside the bounds above, nothing decided */
K_AI int arc_direction(const arc_point_in* in, arc_point_out* out)
{
    if (__builtin_expect(!arc_both_within(in->step, in->previous, ARC_STEP_LIMIT), 0)) return 0;
    const arc_v4 step = arc_vfrom(in->step);
    const float squared = arc_dot3(step, step);
    if (__builtin_expect(!(squared >= ARC_STEP_MIN_SQ), 0)) return 0;
    const float length = arc_mul(arc_rsqrt(squared), squared);
    const arc_v4 towards = arc_vmul(arc_vsplat(arc_reciprocal(length)), step);

    const float width = arc_sub(in->spread_high, in->spread_low);
    const float x = arc_madd((float)(int32_t)in->spread_x, ARC_UNIT_PER_DRAW, arc_float(ARC_SPREAD_FLOOR));
    const float y = arc_madd(width, arc_mul((float)(int32_t)in->spread_y, ARC_UNIT_PER_DRAW), in->spread_low);
    const float z = arc_madd(width, arc_mul((float)(int32_t)in->spread_z, ARC_UNIT_PER_DRAW), in->spread_low);
    const arc_v4 spread = { x, y, z, ARC_FAULT(2) ? y : z };
    const arc_v4 random = arc_vmul(spread, arc_vsplat(arc_rsqrt(arc_dot3(spread, spread))));

    const float cosine = arc_float(in->cosine._u32[0]);
    arc_v4 turned, result;
    if (__builtin_expect(!arc_blend(towards, random, cosine, &turned), 0)) return 0;
    if (__builtin_expect(!arc_blend(arc_vfrom(in->previous), turned, cosine, &result), 0)) return 0;
    out->direction = arc_flush(arc_vto(result));
    out->length = length;
    return 1;
}

/* ---- the same with the exact SPU helpers, statement for statement as the job has them ---- */
static inline u128 arc_dot3_exact(u128 a, u128 b)
{
    const u128 product = spu_fm(a, b);
    const u128 sum = spu_fa(spu_fa(product, K_ROTW(product, 1)), K_ROTW(product, 2));
    return K_SHW(sum, sum, 0, 0, 0, 0);
}
static inline u128 arc_newton_reciprocal_exact(u128 x)
{
    const u128 y = K_FI(x, spu_frest(x));
    return spu_fma(spu_fnms(y, x, arc_splat_float(1.0f)), y, y);
}
static inline u128 arc_newton_rsqrt_exact(u128 x)
{
    const u128 y = K_FI(x, spu_frsqest(x));
    return spu_fma(spu_fnms(x, spu_fm(y, y), arc_splat_float(1.0f)), spu_fm(y, arc_splat_float(0.5f)), y);
}
static __attribute__((noinline)) u128 arc_blend_exact(u128 from, u128 to, u128 cosine)
{
    const u128 one = arc_splat_float(1.0f), floor_value = arc_splat_word(ARC_SPREAD_FLOOR), zero = spu_il(0);
    const u128 dot = arc_dot3_exact(from, to);
    u128 divisor = spu_fs(one, dot);
    const u128 gap = spu_fs(cosine, dot);
    divisor = spu_selb(divisor, floor_value, spu_fcgt(floor_value, divisor));
    u128 weight = spu_fm(arc_newton_reciprocal_exact(divisor), gap);
    weight = spu_selb(weight, one, spu_fcgt(weight, one));
    weight = spu_selb(zero, weight, spu_fcgt(weight, zero));
    const u128 mixed = spu_fma(spu_fs(from, to), weight, to);
    const u128 squared = arc_dot3_exact(mixed, mixed);
    const u128 long_enough = spu_fcgt(squared, arc_splat_word(0x0DA2425Fu));
    const u128 unit = arc_flush(spu_fm(mixed, arc_newton_rsqrt_exact(squared)));
    return spu_selb(from, spu_and(long_enough, unit), long_enough);
}
static __attribute__((noinline)) arc_point_out arc_direction_exact(const arc_point_in* in)
{
    const u128 per_draw = arc_splat_float(ARC_UNIT_PER_DRAW), one = arc_splat_float(1.0f);
    const u128 squared = arc_dot3_exact(in->step, in->step);
    const u128 rooted = spu_fm(arc_newton_rsqrt_exact(squared), squared);
    const u128 length = spu_selb(spu_il(0), arc_flush(rooted), spu_fcgt(squared, arc_splat_word(0x00800000u)));

    const u128 low = arc_splat_float(in->spread_low), width = spu_fs(arc_splat_float(in->spread_high), low);
    const u128 x = spu_fma(spu_csflt(arc_splat_word(in->spread_x), 155), per_draw, arc_splat_word(ARC_SPREAD_FLOOR));
    const u128 y = spu_fma(width, spu_fm(spu_csflt(arc_splat_word(in->spread_y), 155), per_draw), low);
    const u128 z = spu_fma(width, spu_fm(spu_csflt(arc_splat_word(in->spread_z), 155), per_draw), low);
    const u128 spread = K128(x._u32[0], y._u32[0], z._u32[0], z._u32[0]);

    const u128 inverse = K_FI(length, spu_frest(length));
    const u128 towards = spu_fm(spu_fma(spu_fnms(inverse, length, one), inverse, inverse), in->step);
    const u128 random = spu_fm(spread, arc_newton_rsqrt_exact(arc_dot3_exact(spread, spread)));
    arc_point_out out;
    out.direction = arc_blend_exact(in->previous, arc_blend_exact(towards, random, in->cosine), in->cosine);
    out.length = arc_float(length._u32[0]);
    return out;
}

/* ---- once per arc, the exact helpers ---- */
/* cos(x) of lane 0, splat: range reduction by pi/2 and the sine or cosine polynomial of the quadrant */
static inline u128 arc_cosine(u128 x)
{
    const u128 sign = spu_ilhu(0x8000), one = spu_ilhu(0x3F80);
    const u128 scaled = spu_fm(x, arc_splat_word(0x3F22F983u));                  /* 2 / pi */
    const u128 half = spu_selb(spu_ilhu(0x3F00), scaled, sign);
    const u128 quadrant = spu_cflts(spu_fa(scaled, half), 173);
    const u128 turns = spu_csflt(quadrant, 155);
    const u128 reduced = spu_fnms(turns, arc_splat_word(0x33A22168u), spu_fnms(turns, arc_splat_word(0x3FC90FD9u), x));
    const u128 offset = spu_ai(spu_andi(quadrant, 3), 1);
    const u128 squared = spu_fm(reduced, reduced);
    u128 even = spu_fma(squared, arc_splat_word(0xBAB24992u), arc_splat_word(0x3D2AA035u));
    u128 odd = spu_fma(squared, arc_splat_word(0xB94C8C6Du), arc_splat_word(0x3C088342u));
    const u128 cubed = spu_fm(squared, reduced);
    even = spu_fma(spu_fma(even, squared, arc_splat_word(0xBEFFFFDFu)), squared, one);
    odd = spu_fma(spu_fma(odd, squared, arc_splat_word(0xBE2AAAA1u)), cubed, reduced);
    const u128 value = arc_flush(spu_selb(even, odd, spu_ceqi(spu_andi(offset, 1), 0)));
    const u128 signed_value = spu_selb(spu_xor(value, sign), value, spu_ceqi(spu_andi(offset, 2), 0));
    return K_SHW(signed_value, signed_value, 0, 0, 0, 0);
}
/* 0x9800: the half float in the upper halfword of each word to a float */
static inline u128 arc_half_to_float(spu_context* ctx, u128 half_in_word)
{
    const u128 shifted = spu_shli(half_in_word, 16);
    const u128 no_sign = spu_ls_read128(ctx, 0x9D40), keep = spu_ls_read128(ctx, 0x9D60), bias = spu_ls_read128(ctx, 0x9D80);
    const u128 body = spu_rotmai(shifted, -3);
    const u128 non_zero = spu_clgti(spu_andc(shifted, no_sign), 0);
    return spu_a(spu_andc(body, keep), spu_and(non_zero, bias));
}
/* 0x97C0: a float to a half float in the low halfword of each word */
static inline u128 arc_float_to_half(spu_context* ctx, u128 value)
{
    const u128 bias = spu_ls_read128(ctx, 0x9D80), sign_bits = spu_ls_read128(ctx, 0x9D30);
    const u128 limit = spu_ls_read128(ctx, 0x9D70), saturated = spu_ls_read128(ctx, 0x9D50);
    const u128 shifted = spu_rotqbii(spu_sf(bias, value), 3);
    const u128 magnitude = spu_andc(value, sign_bits);
    const u128 in_range = spu_selb(saturated, shifted, spu_clgth(limit, magnitude));
    const u128 signed_value = spu_selb(in_range, value, sign_bits);
    return spu_rotmi(spu_andc(signed_value, spu_clgth(bias, magnitude)), -16);
}
/* (y - x * scale) less the multiple of 1/4096 the job picks for it */
static inline u128 arc_snap_residue(u128 x, u128 scale, u128 y)
{
    const u128 sign = spu_ilhu(0x8000);
    const u128 difference = arc_flush(spu_fnms(x, scale, y));
    const u128 scaled = spu_fm(difference, arc_splat_word(0x3F7FF800u));
    const u128 magnitude = spu_andc(difference, sign);
    const u128 finite = spu_fcmgt(spu_ilhu(0x7F80), difference);
    const u128 doubled = spu_fa(magnitude, magnitude);
    const u128 rounded = arc_flush(spu_fma(scaled, arc_splat_word(0x39002000u), scaled));
    const u128 small = spu_fcmgt(spu_ilhu(0x4980), rounded);
    const u128 integer = spu_cflts(spu_andc(rounded, sign), 173);
    const u128 here = spu_csflt(integer, 155);
    const u128 above = spu_csflt(spu_ai(integer, 1), 155);
    const u128 below = spu_csflt(spu_ai(integer, -1), 155);
    const u128 step_down = spu_selb(here, below, spu_fcgt(magnitude, spu_fs(doubled, here)));
    const u128 chosen = spu_selb(above, step_down, spu_fcgt(magnitude, spu_fs(doubled, above)));
    const u128 with_sign = spu_selb(chosen, rounded, sign);
    const u128 residue = arc_flush(spu_fs(difference, with_sign));
    return spu_selb(spu_fsmbi(0x0), residue, spu_and(small, finite));
}

/* the kernel. 0 = not taken and nothing changed: the caller runs another version */
static int k_6740h(spu_context* ctx)
{
    const uint32_t entry_sp = ctx->gpr[1]._u32[0];
    const uint32_t object = ctx->gpr[3]._u32[0];
    const uint32_t arc = ctx->gpr[7]._u32[0];
    const uint32_t points = ctx->gpr[8]._u32[0] & 0x3FFF0u;

    if ((entry_sp | object | arc) & 15u) return 0;
    if (!K_RANGE_OK(entry_sp, -ARC_FRAME_BELOW, 16) || !K_RANGE_OK(arc, 64, 64) || !K_POOL_OK_F(ctx)) return 0;
    if (!K_RANGE_BOUNDS(entry_sp, -ARC_FRAME_BELOW, 16) || !K_RANGE_BOUNDS(object, 288, 624) || !K_RANGE_BOUNDS(arc, 48, 96)) return 0;
    uint8_t* const ls = SPU_LS_BASE(ctx);
    uint8_t* const frame = ls + (entry_sp - ARC_FRAME_BELOW);
    const uint8_t* const object_data = ls + object;
    uint8_t* const arc_data = ls + arc;
    {
        const uint32_t count = k_ldb(arc_data + 96)._u32[0] & 255u;
        const uint32_t points_end = points + 16u * count;
        const arc_span written = { points, points_end }, constants = { ARC_CONSTANTS_LO, ARC_CONSTANTS_HI };
        const arc_span stack = { entry_sp - ARC_FRAME_BELOW, entry_sp + ARC_FRAME_ABOVE }, parameters = { arc + 48u, arc + (ARC_FAULT(3) ? 96u : 112u) };
        if (points_end > 0x40000u) return 0;
        if (count && (!arc_apart(written, constants) || !arc_apart(written, stack) || !arc_apart(written, parameters))) return 0;
        if (!arc_apart(stack, constants) || !arc_apart(stack, parameters) || !arc_apart(parameters, constants)) return 0;
    }

    /* ---- the frame: what the job saves, in the job's places ---- */
    const u128 angle = k_ldb(object_data + 624);
    for (int r = 80; r <= 109; r++) k_stb(frame + ARC_FRAME_BELOW - 16 * (r - 79), ctx->gpr[r]);
    k_stb(frame + ARC_FRAME_BELOW + 16, ctx->gpr[0]);
    const u128 sp = spu_a(ctx->gpr[1], spu_il(-544));
    k_stb(frame + 48, ctx->gpr[1]);                          /* back chain */
    uint8_t* const fixed_step_slot = frame + 80;             /* sp + 32 */
    uint8_t* const step_slot = frame + 96;                   /* sp + 48 */

    /* ---- the constants of this arc ---- */
    const u128 cosine = arc_cosine(angle);
    const u128 header = k_ldb(arc_data + 96);
    const u128 seed = k_ldb(arc_data + 48);
    const u128 count_lanes = spu_cuflt(spu_andi(header, 255), 155);
    const u128 count_float = K_SHW(count_lanes, count_lanes, 0, 0, 0, 0);
    const u128 constant_9EB0 = spu_ls_read128(ctx, 0x9EB0);
    const u128 first_direction = spu_ls_read128(ctx, 0x9C50);
    const u128 fixed_step = arc_flush(spu_fm(spu_fm(arc_newton_reciprocal_exact(count_float), constant_9EB0), first_direction));
    if (ARC_FAULT(10)) k_stb(fixed_step_slot, fixed_step);
    const u128 lengths = k_ldb(object_data + 608);           /* before the store: the object may lie over the stack frame, and the SPU code loads first */
    k_stb(fixed_step_slot, fixed_step);

    const u128 zero = spu_il(0);
    const u128 target = K_SHW(constant_9EB0, zero, 0, 5, 6, 7);
    u128 length_pair;
    {
        const u128 rotated = K_ROTW(lengths, 1);
        const u128 first = K_SHW(lengths, zero, 0, 5, 6, 7);
        const u128 second = K_SHW(rotated, first, 4, 0, 6, 7);
        const u128 third = K_SHW(rotated, second, 4, 5, 0, 7);
        length_pair = K_SHW(rotated, third, 4, 5, 6, 0);
    }

    /* 0x9BC8: seed the generator from the arc */
    spu_ls_write128(ctx, ARC_RNG_STATE, K_ROTW(seed, 3));
    spu_ls_write128(ctx, 0x9F60, zero);

    const uint32_t count = k_ldb(arc_data + 96)._u32[0] & 255u;
    if (count) {
        const u128 flags = spu_ceqbi(spu_rotqbyi(header, 1), -1);
        const u128 slot_choice = spu_selb(spu_ai(sp, 48), spu_ai(sp, 32), spu_fsm(spu_ceqhi(spu_xsbh(flags), 0)));
        const int uses_fixed_step = slot_choice._u32[0] == sp._u32[0] + 32u;
        const u128 length_low = K_SHW(length_pair, length_pair, 0, 0, 0, 0);
        const u128 length_high = K_SHW(length_pair, length_pair, 1, 1, 1, 1);
        const u128 length_width = spu_fs(length_high, length_low);
        const u128 spread = spu_ls_read128(ctx, 0x9EE0);
        arc_point_in in;
        in.cosine = cosine;
        in.spread_low = arc_float(spread._u32[0]);
        in.spread_high = arc_float(spread._u32[1]);
        const int plain = arc_within(arc_float(cosine._u32[0]), ARC_COS_LIMIT) && arc_within(in.spread_low, ARC_SPREAD_LIMIT)
                          && arc_within(in.spread_high, ARC_SPREAD_LIMIT);
        in.previous = first_direction;
        u128 position = zero, step = zero;
        arc_rng rng;
        k_stb(frame, sp);                                    /* the back chain 0x4078 writes */
        const arc_cache_places places = { ls + points, step_slot, ls + ARC_RNG_STATE, ls + ARC_CACHE_GENERATOR };
        arc_cache_key key;
        int table = 0, found = 0;
        if (s_arc_cache_on) {
            table = count <= ARC_CACHE_MAX_POINTS;
            if (table) {
                key = arc_cache_make_key(count, uses_fixed_step, fixed_step, cosine, length_low, length_high, seed, constant_9EB0, first_direction, spread);
                found = arc_cache_restore(&key, count, places);
            } else t_arc_cache.over_count++;
        }
        uint32_t i = 0;
        if (!found) do {
            const float remaining = (float)(int32_t)(count - i);
            step = arc_flush(spu_fm(arc_splat_float(arc_reciprocal(remaining)), spu_fs(target, position)));
            in.step = uses_fixed_step ? fixed_step : step;
            if (i == 0) {                                    /* the first draw fills the table */
                j217_model(ctx);
                in.spread_x = ctx->gpr[3]._u32[0];
                rng = arc_rng_begin(ctx);
            } else in.spread_x = arc_rng_next(&rng);
            if (ARC_FAULT(4) && i) (void)arc_rng_next(&rng);
            in.spread_y = arc_rng_next(&rng);
            in.spread_z = arc_rng_next(&rng);

            arc_point_out out;
            ARC_STAT(arc_stat_points);
            if (__builtin_expect(!plain || !arc_direction(&in, &out), 0)) {
                ARC_STAT(arc_stat_exact_points);
                out = arc_direction_exact(&in);
            }
            const float along = arc_mul((float)(int32_t)arc_rng_next(&rng), ARC_UNIT_PER_DRAW);
            const u128 scale = spu_fma(length_width, arc_splat_float(along), length_low);
            const u128 segment = spu_fm(spu_fm(arc_splat_float(out.length), out.direction), scale);
            position = spu_fa(position, segment);
            spu_ls_write128(ctx, points + 16u * (ARC_FAULT(5) ? i ^ 1u : i), arc_flush(segment));
            if (!ARC_FAULT(6)) in.previous = out.direction;
        } while (++i < count - (uint32_t)(ARC_FAULT(7) && count > 1));
        if (!found) {
            if (!ARC_FAULT(8)) k_stb(step_slot, step);
            if (!ARC_FAULT(9)) arc_rng_end(ctx, &rng);
            if (table) arc_cache_keep(&key, count, places);
        }
    }

    /* ---- the tail: (length parameter - reference), snapped and stored as a half float in the arc ---- */
    const u128 packed = k_ldb(arc_data + 64);
    const u128 base = arc_half_to_float(ctx, K_ROTW(packed, 2));
    const u128 rate = arc_half_to_float(ctx, spu_rotqbyi(k_ldb(arc_data + 64), 10));
    const u128 reference = K_ROTW(k_ldb(object_data + 288), 1);
    const u128 result = arc_float_to_half(ctx, arc_snap_residue(rate, reference, base));
    k_stb(arc_data + 64, spu_shufb(result, k_ldb(arc_data + 64), K128(0x10111213U, 0x14151617U, 0x18190203U, 0x1C1D1E1FU)));

    ctx->gpr[0] = k_ldb(frame + ARC_FRAME_BELOW + 16);
    ctx->gpr[3] = result;
    for (int r = 80; r <= 109; r++) ctx->gpr[r] = k_ldb(frame + ARC_FRAME_BELOW - 16 * (r - 79));
    return 1;
}
