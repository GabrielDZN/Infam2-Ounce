/*
 * PS3_RSX_MATERIAL_MEMO and PS3_RSX_OBJECT_RUN through the engine and the recording backend. Run by
 * test_rsx_round278_engine.py. Usage: <log file> <case>.
 */
#define main delta_stream_main
#include "test_rsx_draw_delta.c"
#undef main

#define MATERIAL_FRAMES      12u
#define DRAWS_A_FRAME        200u
#define MATERIALS_SHARED     6u
#define MATERIALS_OWN        12u
#define MATERIAL_FP_BASE     0x00002000u
#define MATERIAL_FP_STRIDE   0x00000100u
#define MATERIAL_TEX_BASE    0x00050000u
#define MATERIAL_TEX_STRIDE  0x00000400u
#define MESHES               3000u
#define MESH_FRAMES          24u
#define MESH_VERTICES        8u
#define MESH_INDICES         24u
#define MESH_VTX_BASE        0x00400000u
#define MESH_IDX_BASE        0x00500000u
#define WALK_MESHES          12u
#define WALK_FRAMES          40u

static u8 s_vertex_program[5 * 16];
static u32 s_words[1u << 17];
static u32 s_n;

static void w32(u32 v) { s_words[s_n++] = __builtin_bswap32(v); }

static void build_vertex_program(void)
{
    rsx_test_vp_mov_out(s_vertex_program, 0, RSX_TEST_VP_SWZ_IDENT, 1, 0);
    for (u32 i = 0; i < 4; i++) {
        u8* p = s_vertex_program + (1u + i) * 16u;
        rsx_test_vp_mov_out(p, 0, RSX_TEST_VP_SWZ_IDENT, 0, i == 3);
        u32 d1, d2; memcpy(&d1, p + 4, 4); memcpy(&d2, p + 8, 4);
        d1 = (d1 & ~(0x3FFu << 12)) | ((256u + i) << 12);
        d2 = (d2 & ~(3u << 23)) | (3u << 23);
        memcpy(p + 4, &d1, 4); memcpy(p + 8, &d2, 4);
    }
}

/* The recorder has no volume textures; with them the engine tells a volume unit from a 2D one. Never called: the
 * only volume unit here is one no program reads. */
static rsx_draw_backend s_volume_backend;
static void unused_volume_call(void) { abort(); }

static void setup(void)
{
    s_volume_backend = g_rec;
    void (*unused)(void) = unused_volume_call;
    memcpy(&s_volume_backend.texture_create_3d, &unused, sizeof unused);
    memcpy(&s_volume_backend.texture_upload_3d, &unused, sizeof unused);
    rsx_draw_engine_set_backend(&s_volume_backend);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }
    sh_build();
    build_vertex_program();
    upload_vp(16, s_vertex_program, 5);
    m(0x1EA0, 16);
    rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + FP_A_LOCAL, RSX_TEST_FP_SWZ_IDENT);
    for (u32 i = 0; i < 4096u * MATERIALS_OWN; i++) vm_base[MATERIAL_TEX_BASE + i] = (u8)(i * 13u);
    m(0x1740, 2u | (3u << 4) | (SH_STRIDE << 8));
    m(0x1820, 1u | (1u << 4));
    surface(RT_A_LOCAL);
}

typedef enum { SAME_PROGRAMS, VERTEX_UPLOADED, OWN_PROGRAM_COPIES, PROGRAMS_IN_TURN } material_case;

static u32 material_program(u32 k) { return MATERIAL_FP_BASE + k * MATERIAL_FP_STRIDE; }

static void run_materials(material_case which)
{
    const u32 materials = which == SAME_PROGRAMS || which == VERTEX_UPLOADED ? MATERIALS_SHARED : MATERIALS_OWN;
    for (u32 k = 0; k < MATERIALS_OWN; k++) {
        u8* at = vm_base + GUEST_LOCAL_EA + material_program(k);
        if (which == PROGRAMS_IN_TURN)
            rsx_test_fp_mov_r0_col0(at, (RSX_TEST_FP_SWZ_IDENT ^ k) & 0xFFu);
        else
            rsx_test_fp_tex_r0_tc0(at, 0);
    }
    for (u32 frame = 0; frame < MATERIAL_FRAMES; frame++) {
        sh_state(0);
        for (u32 draw = 0; draw < DRAWS_A_FRAME; draw++) {
            const u32 k = draw % materials;
            if (which == VERTEX_UPLOADED) {
                upload_vp(100, s_vertex_program + ((frame * DRAWS_A_FRAME + draw) & 1u) * 16u, 4);
                upload_vp(16, s_vertex_program, 5);
            }
            m(0x08E4, material_program(which == OWN_PROGRAM_COPIES || which == PROGRAMS_IN_TURN ? k : 0) | 1u);
            bind_tex(0, MATERIAL_TEX_BASE + (which == PROGRAMS_IN_TURN ? 0 : k * MATERIAL_TEX_STRIDE), 8);
            sh_draw_mesh(&s_shm[0]);
        }
        rsx_draw_engine_present();
    }
}

static void object(u32 vertex_offset, u32 index_offset, u32 indices)
{
    w32((17u << 18) | 0x1EFCu); w32(256);
    for (u32 i = 0; i < 16; i++) w32(f2u((float)rnd(1000) / 500.0f - 1.0f));
    w32(0x00041680u); w32(0x80000000u | vertex_offset);
    w32(0x0008181Cu); w32(index_offset); w32(0x11u);
    w32(0x00041808u); w32(5);
    const u32 batches = (indices + 255u) / 256u;
    w32(0x40001824u | (batches << 18));
    for (u32 first = 0; first < indices; first += 256u) {
        const u32 n = indices - first > 256u ? 256u : indices - first;
        w32(first | ((n - 1u) << 24));
    }
    w32(0x00041808u); w32(0);
}

static void walk(int offer)
{
    for (u32 at = 0; at < s_n;) {
        const u32 header = __builtin_bswap32(s_words[at]);
        const u32 count = (header >> 18) & 0x7FFu;
        if (offer) rsx_draw_engine_object_offer(s_words + at, s_n - at, 0);
        rsx_draw_engine_burst(header & 0x1FFCu, (header >> 29) == 0, s_words + at + 1, count);
        at += 1 + count;
    }
    s_n = 0;
}

static void run_object_walk(void)
{
    const int offer = rsx_draw_engine_object_run_counting(0);
    for (u32 frame = 0; frame < WALK_FRAMES; frame++) {
        for (u32 pass = 0; pass < 2; pass++) {
            m(0x0214, pass ? 0x0F2F0000u : SH_ZETA); m(0x0220, pass ? 0 : 1);
            sh_state(0);
            sh_draw_mesh(&s_shm[0]);
            for (u32 k = 0; k < WALK_MESHES; k++)
                if (!s_shm[k].cutout) object(s_shm[k].voff, s_shm[k].ioff, s_shm[k].nidx);
            walk(offer);
        }
        rsx_draw_engine_present();
    }
}

static u32 mesh_vertices(u32 k) { return MESH_VTX_BASE + k * MESH_VERTICES * SH_STRIDE; }
static u32 mesh_indices(u32 k) { return MESH_IDX_BASE + k * ((MESH_INDICES * 2u + 15u) & ~15u); }

static void run_many_meshes(void)
{
    for (u32 k = 0; k < MESHES; k++) {
        sh_put_vertices(mesh_vertices(k), MESH_VERTICES, k);
        for (u32 i = 0; i < MESH_INDICES; i++) {
            vm_base[mesh_indices(k) + i * 2u] = 0;
            vm_base[mesh_indices(k) + i * 2u + 1u] = (u8)(i % MESH_VERTICES);
        }
    }
    const int offer = rsx_draw_engine_object_run_counting(0);
    for (u32 frame = 0; frame < MESH_FRAMES; frame++) {
        m(0x0214, SH_ZETA); m(0x0220, 1);
        sh_state(0);
        sh_draw_mesh(&s_shm[0]);
        for (u32 k = 0; k < MESHES; k++) {
            object(mesh_vertices(k), mesh_indices(k), MESH_INDICES);
            walk(offer);
        }
        rsx_draw_engine_present();
    }
}

#define INPUT_FRAMES         4u
#define INPUT_DRAWS          40u
#define INPUT_TEX            MATERIAL_TEX_BASE
#define INPUT_FP_TEX         0x00002000u
#define INPUT_FP_COLOUR      0x00002100u
#define INPUT_FP_CONSTANT    0x00002200u
#define INPUT_FP_BEM         0x00002300u
#define INPUT_VP_SLOT        40u
#define UNREAD_UNIT          5u
#define TEX_REG(unit, word)  (0x1A00u + (unit) * 0x20u + (word) * 4u)
#define VTEX_REG(word)       (0x0900u + (word) * 4u)
#define TEX_FORMAT_2D        (2u | (2u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16))
#define TEX_FORMAT_CUBE      (TEX_FORMAT_2D | 4u)
#define TEX_FORMAT_VOLUME    (2u | (3u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16))
#define TEX_FORMAT_DEPTH     (2u | (2u << 4) | ((0x90u | 0x20u) << 8) | (1u << 16))
#define FP_OP_TEXBEM         0x33u

typedef enum {
    IN_NOTHING, IN_VERTEX_PROGRAM, IN_FRAGMENT_PROGRAM, IN_FRAGMENT_CONSTANT, IN_SHADER_CONTROL, IN_DEPTH_EXPORT,
    IN_SHADER_PACKER, IN_USER_CLIP, IN_TEX_OFFSET, IN_TEX_FORMAT, IN_TEX_WRAP, IN_TEX_CONTROL0, IN_TEX_REMAP,
    IN_TEX_FILTER, IN_TEX_SIZE, IN_TEX_PITCH, IN_TEX_BORDER, IN_TEX_GAMMA, IN_TEX_EXPAND, IN_SHADOW_COMPARE,
    IN_UNREAD_ENABLE, IN_UNREAD_CUBE, IN_UNREAD_VOLUME, IN_SAMPLED_NOT_BOUND, IN_VERTEX_UNIT, IN_VERTEX_UNIT_OFFSET,
    IN_BLEND, IN_DEPTH_FUNC, IN_ALPHA_TEST, IN_ALPHA_REF, IN_COLOUR_MASK, IN_CULL, IN_TARGET, IN_TARGET_COUNT,
    IN_COLOUR_FORMAT, IN_ZETA, IN_ATTRIBUTE_STRIDE,
    IN_ATTRIBUTE_FORMAT, IN_TOPOLOGY, IN_DEPTH_BOUNDS, IN_COUNT
} input_case;

static const char* const s_input_names[IN_COUNT] = {
    "nothing", "vertex-program", "fragment-program", "fragment-constant", "shader-control", "depth-export",
    "shader-packer", "user-clip", "texture-offset", "texture-format", "texture-wrap", "texture-control0",
    "texture-remap", "texture-filter", "texture-size", "texture-pitch", "texture-border", "texture-gamma",
    "texture-expand", "shadow-compare", "unread-unit-enable", "unread-unit-cube", "unread-unit-volume",
    "sampled-not-bound-unit", "vertex-unit", "vertex-unit-offset", "blend", "depth-func", "alpha-test", "alpha-ref",
    "colour-mask", "cull", "target", "target-count", "colour-format", "zeta", "attribute-stride",
    "attribute-format",
    "topology", "depth-bounds" };

static void unread_unit(u32 enabled, u32 format)
{
    m(TEX_REG(UNREAD_UNIT, 0), INPUT_TEX + MATERIAL_TEX_STRIDE);
    m(TEX_REG(UNREAD_UNIT, 1), format);
    m(TEX_REG(UNREAD_UNIT, 2), 0x00030303u);
    m(TEX_REG(UNREAD_UNIT, 3), enabled ? 0x80000000u : 0u);
    m(TEX_REG(UNREAD_UNIT, 4), 0xAAE4u);
    m(TEX_REG(UNREAD_UNIT, 5), (2u << 24) | (2u << 16));
    m(TEX_REG(UNREAD_UNIT, 6), (8u << 16) | 8u);
    m(0x1840u + UNREAD_UNIT * 4u, format == TEX_FORMAT_VOLUME ? 32u | (4u << 20) : 32u);
}

static void constant_program(float value)
{
    u8* at = vm_base + GUEST_LOCAL_EA + INPUT_FP_CONSTANT;
    rsx_test_fp_instr(at, RSX_TEST_FP_OPC(RSX_TEST_FP_OP_MOV) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_END,
                      2u | RSX_TEST_FP_SWZ_IDENT);
    for (u32 i = 0; i < 4u; i++) rsx_test_fp_put_word(at + 16u + i * 4u, f2u(value));
}

/* Every register an input case touches, at its base value. */
static void input_base(input_case which)
{
    sh_state(0);
    surface(RT_A_LOCAL);
    m(0x1EA0, 16);
    m(0x1D60, 0); m(0x1FEC, 0); m(0x1478, 0);
    m(0x08E4, (which == IN_SAMPLED_NOT_BOUND ? INPUT_FP_BEM
               : which == IN_FRAGMENT_CONSTANT ? INPUT_FP_CONSTANT : INPUT_FP_TEX) | 1u);
    bind_tex(0, INPUT_TEX, 8);
    m(TEX_REG(0, 7), 0);
    if (which == IN_SHADOW_COMPARE) m(TEX_REG(0, 1), TEX_FORMAT_DEPTH);
    unread_unit(which == IN_UNREAD_CUBE || which == IN_UNREAD_VOLUME, TEX_FORMAT_2D);
    m(VTEX_REG(3), 0);
    m(0x0310, 0); m(0x0A6C, 0x0201u); m(0x0304, 0); m(0x0308, 0x0207u); m(0x030C, 0);
    m(0x0324, 0x01010101u); m(0x183C, 0); m(0x0380, 0);
    m(0x1740, 2u | (3u << 4) | (SH_STRIDE << 8));
    m(0x1760, 0);
}

static void input_vary(input_case which)
{
    switch (which) {
    case IN_NOTHING: case IN_COUNT: break;
    case IN_VERTEX_PROGRAM: m(0x1EA0, INPUT_VP_SLOT); break;
    case IN_FRAGMENT_PROGRAM: m(0x08E4, INPUT_FP_COLOUR | 1u); break;
    case IN_FRAGMENT_CONSTANT: constant_program(0.75f); break;
    case IN_SHADER_CONTROL: m(0x1D60, 0x40u); break;
    case IN_DEPTH_EXPORT: m(0x1D60, 0x0Eu); break;
    case IN_SHADER_PACKER: m(0x1FEC, 1u); break;
    case IN_USER_CLIP: m(0x1478, 1u); break;
    case IN_TEX_OFFSET: m(TEX_REG(0, 0), INPUT_TEX + 2u * MATERIAL_TEX_STRIDE); break;
    case IN_TEX_FORMAT: m(TEX_REG(0, 1), TEX_FORMAT_2D ^ (0x1Bu << 8)); break;
    case IN_TEX_WRAP: m(TEX_REG(0, 2), 0x00010101u); break;
    case IN_TEX_CONTROL0: m(TEX_REG(0, 3), 0x80000000u | (0x100u << 7)); break;
    case IN_TEX_REMAP: m(TEX_REG(0, 4), 0xAA39u); break;
    case IN_TEX_FILTER: m(TEX_REG(0, 5), (1u << 24) | (1u << 16)); break;
    case IN_TEX_SIZE: m(TEX_REG(0, 6), (4u << 16) | 4u); break;
    case IN_TEX_PITCH: m(0x1840, 64u); break;
    case IN_TEX_BORDER: m(TEX_REG(0, 7), 0xFFFFFFFFu); break;
    case IN_TEX_GAMMA: case IN_SAMPLED_NOT_BOUND: m(TEX_REG(0, 2), 0x00030303u | (7u << 20)); break;
    case IN_TEX_EXPAND: m(TEX_REG(0, 2), 0x00030303u | (1u << 12)); break;
    case IN_SHADOW_COMPARE: m(TEX_REG(0, 2), 0x00030303u | (3u << 28)); break;
    case IN_UNREAD_ENABLE: unread_unit(1, TEX_FORMAT_2D); break;
    case IN_UNREAD_CUBE: unread_unit(1, TEX_FORMAT_CUBE); break;
    case IN_UNREAD_VOLUME: unread_unit(1, TEX_FORMAT_VOLUME); break;
    case IN_VERTEX_UNIT: case IN_VERTEX_UNIT_OFFSET:
        m(VTEX_REG(0), INPUT_TEX + (which == IN_VERTEX_UNIT_OFFSET ? MATERIAL_TEX_STRIDE : 0u));
        m(VTEX_REG(1), TEX_FORMAT_2D); m(VTEX_REG(3), 0x80000000u); m(VTEX_REG(4), 32u);
        m(VTEX_REG(6), (8u << 16) | 8u); break;
    case IN_BLEND: m(0x0310, 1u); break;
    case IN_DEPTH_FUNC: m(0x0A6C, 0x0203u); break;
    case IN_ALPHA_TEST: m(0x0304, 1u); m(0x0308, 0x0204u); break;
    case IN_ALPHA_REF: m(0x030C, 0x80u); break;
    case IN_COLOUR_MASK: m(0x0324, 0x00010101u); break;
    case IN_CULL: m(0x183C, 1u); break;
    case IN_TARGET: m(0x0210, RT_B_LOCAL); break;
    case IN_TARGET_COUNT: m(0x0218, RT_B_LOCAL); m(0x019C, 0xFEED0000u); m(0x0220, 0x13u); break;
    case IN_COLOUR_FORMAT: m(0x0208, 3u | (2u << 5) | (1u << 8)); break;
    case IN_ZETA: m(0x0214, SH_ZETA); break;
    case IN_ATTRIBUTE_STRIDE: m(0x1740, 2u | (3u << 4) | (16u << 8)); break;
    case IN_ATTRIBUTE_FORMAT: m(0x1760, 2u | (4u << 4) | (SH_STRIDE << 8)); break;
    case IN_TOPOLOGY: break;
    case IN_DEPTH_BOUNDS: m(0x0380, 1u); m(0x0384, f2u(0.25f)); m(0x0388, f2u(0.75f)); break;
    }
}

static void input_draw(u32 topology)
{
    u32 word = 0x80000000u | s_shm[0].voff;
    mbw(0x1680, 1, &word, 1);
    word = s_shm[0].ioff;
    mbw(0x181C, 1, &word, 1);
    sh_constants(256, 4);
    word = topology;
    mbw(0x1808, 0, &word, 1);
    word = 23u << 24;
    mbw(0x1824, 0, &word, 1);
    word = 0;
    mbw(0x1808, 0, &word, 1);
}

static void run_input(input_case which)
{
    u8 other[5 * 16];
    memcpy(other, s_vertex_program, sizeof other);
    rsx_test_vp_mov_out(other, 0, RSX_TEST_VP_SWZ_IDENT, 2, 0);
    upload_vp(INPUT_VP_SLOT, other, 5);
    rsx_test_fp_tex_r0_tc0(vm_base + GUEST_LOCAL_EA + INPUT_FP_TEX, 0);
    rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + INPUT_FP_COLOUR, RSX_TEST_FP_SWZ_IDENT);
    rsx_test_fp_instr(vm_base + GUEST_LOCAL_EA + INPUT_FP_BEM,
                      RSX_TEST_FP_OPC(FP_OP_TEXBEM) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_TC0 |
                          RSX_TEST_FP_TEXU(0) | RSX_TEST_FP_END,
                      RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    for (u32 frame = 0; frame < INPUT_FRAMES; frame++) {
        for (u32 draw = 0; draw < INPUT_DRAWS; draw++) {
            constant_program(0.25f);
            input_base(which);
            if (draw & 1u) input_vary(which);
            input_draw(which == IN_TOPOLOGY && (draw & 1u) ? RSX_PRIMITIVE_POINTS : RSX_PRIMITIVE_TRIANGLES);
        }
        rsx_draw_engine_present();
    }
}

int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: test_rsx_round278_engine <log file> <case>\n"); return 2; }
    vm_base = (u8*)calloc(1, GUEST_BYTES);
    if (!vm_base) return 2;
    ppu_vm_size = GUEST_BYTES;
    s_shadow_mode = 1;
    setup();
    if (!strcmp(argv[2], "same-programs")) run_materials(SAME_PROGRAMS);
    else if (!strcmp(argv[2], "vertex-uploaded")) run_materials(VERTEX_UPLOADED);
    else if (!strcmp(argv[2], "own-program-copies")) run_materials(OWN_PROGRAM_COPIES);
    else if (!strcmp(argv[2], "programs-in-turn")) run_materials(PROGRAMS_IN_TURN);
    else if (!strcmp(argv[2], "object-walk")) run_object_walk();
    else if (!strcmp(argv[2], "many-meshes")) run_many_meshes();
    else {
        u32 which = 0;
        while (which < IN_COUNT && strcmp(argv[2], s_input_names[which])) which++;
        if (which == IN_COUNT) return 2;
        run_input((input_case)which);
    }
    rsx_draw_engine_shutdown();
    FILE* f = fopen(argv[1], "wb");
    if (!f) return 2;
    fwrite(s_log, 1, s_len, f);
    fclose(f);
    return 0;
}
