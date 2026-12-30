/*
 * PS3RECOMP_ENG_HASH_EPOCH through the engine and the recording backend. Run by test_rsx_hash_epoch.py.
 * Usage: <log file> <case>.
 *
 * Every case warms the vertex and index caches, then in one frame draws a mesh, changes guest memory, does or does
 * not do what a guest's sync would do, and draws the mesh again. The backend log shows which bytes were drawn.
 */
#define main delta_stream_main
#include "test_rsx_draw_delta.c"
#undef main
#include "rsx_hash_epoch.h"

void vm_write32(uint32_t address, uint32_t value);
#include "gcm_publish_label.h"

void vm_write32(uint32_t address, uint32_t value) { put_be32(vm_base + address, value); }

#define WARM_FRAMES        4u
#define DRAWS_AROUND       3u
#define MESH_INDEX_COUNT   12u
#define OTHER_MESH_FIRST   12u
#define MUTATED_VERTEX     1u
#define MUTATED_INDEX      1u
#define MUTATED_INDEX_TO   2u
#define EPOCH_BEFORE_WRAP  1000u
#define LABEL_ADDRESS      0x00E80000u
#define OTHER_KEYS         200u

static void draws(u32 first_index)
{
    for (u32 i = 0; i < DRAWS_AROUND; i++) {
        constants(0, 4);
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, first_index, MESH_INDEX_COUNT);
    }
}

static void change_vertex(void) { put_be32(vm_base + VTX_MAIN + MUTATED_VERTEX * 16u, f2u(0.73f)); }

static void change_index(void)
{
    vm_base[IDX_MAIN + MUTATED_INDEX * 2u] = 0;
    vm_base[IDX_MAIN + MUTATED_INDEX * 2u + 1u] = MUTATED_INDEX_TO;
}

static void warm(void)
{
    rsx_draw_engine_set_backend(&g_rec);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }
    setup_common_scene();
    material(0);
    for (u32 frame = 0; frame < WARM_FRAMES; frame++) {
        draws(0);
        draws(OTHER_MESH_FIRST);
        rsx_draw_engine_present();
    }
    draws(0);
}

static void written(const char* what, void (*change)(void))
{
    if (!strcmp(what, "vertex-sync")) { change(); rsx_hash_epoch_bump(RSX_HE_SEMA); }
    else if (!strcmp(what, "index-sync")) { change(); rsx_hash_epoch_bump(RSX_HE_SEMA); }
    else if (!strcmp(what, "vertex-frame") || !strcmp(what, "index-frame")) { rsx_draw_engine_present(); change(); }
    else change();
}

static void publish_label(void) { hz_gcm_publish_label(LABEL_ADDRESS, 1u); }

/* Enough different meshes to fill the small test cache several times, so the warmed entries' slots are taken. */
static void draw_other_meshes(void)
{
    for (u32 k = 0; k < OTHER_KEYS; k++) {
        constants(0, 4);
        draw_mesh(RSX_PRIMITIVE_TRIANGLES, k % 48u, 3u + 3u * (k / 48u));
    }
}

static void expect(int ok, const char* what)
{
    if (ok) return;
    printf("[FAIL] %s\n", what);
    exit(3);
}

static void run_case(const char* which)
{
    if (!strcmp(which, "forced-off")) {
        expect(rsx_he_mode() == 0, "split mode forces the setting off");
        return;
    }
    const int buffers_fail_at_first = !strcmp(which, "resident-later");
    if (buffers_fail_at_first) setenv("DELTA_VBUF_FAIL", "1", 1);
    warm();
    if (buffers_fail_at_first) {
        unsetenv("DELTA_VBUF_FAIL");
        u8 vertex[4], index[2];
        memcpy(vertex, vm_base + VTX_MAIN + MUTATED_VERTEX * 16u, sizeof vertex);
        memcpy(index, vm_base + IDX_MAIN + MUTATED_INDEX * 2u, sizeof index);
        change_vertex();
        change_index();
        draws(0);
        memcpy(vm_base + VTX_MAIN + MUTATED_VERTEX * 16u, vertex, sizeof vertex);
        memcpy(vm_base + IDX_MAIN + MUTATED_INDEX * 2u, index, sizeof index);
        rsx_hash_epoch_bump(RSX_HE_SEMA);
        draws(0);
    } else if (!strcmp(which, "frame-only")) {
        rsx_draw_engine_present();
        change_vertex();
        change_index();
        rsx_draw_engine_present();
        draws(0);
    } else if (!strcmp(which, "label-after-write")) {
        change_vertex();
        change_index();
        publish_label();
        draws(0);
    } else if (!strcmp(which, "write-after-label")) {
        publish_label();
        change_vertex();
        change_index();
        draws(0);
    } else if (!strcmp(which, "reused-entry")) {
        draw_other_meshes();
        change_vertex();
        draws(0);
    } else if (!strncmp(which, "vertex", 6)) {
        written(which, change_vertex);
        draws(0);
    } else if (!strcmp(which, "index-remap")) {
        change_index();
        g_gcm_xlate_gen++;
        draws(0);
    } else if (!strncmp(which, "index", 5)) {
        written(which, change_index);
        draws(0);
    } else if (!strcmp(which, "wrap")) {
        g_rsx_he_epoch = EPOCH_BEFORE_WRAP;
        draws(0);
        g_rsx_he_epoch = UINT32_MAX;
        draws(OTHER_MESH_FIRST);
        rsx_hash_epoch_bump(RSX_HE_SEMA);
        draws(OTHER_MESH_FIRST);
        change_vertex();
        change_index();
        g_rsx_he_epoch = EPOCH_BEFORE_WRAP - 1u;
        rsx_hash_epoch_bump(RSX_HE_SEMA);
        draws(0);
    } else if (!strcmp(which, "write-back")) {
        const u32 before = g_rsx_he_epoch;
        const int wrote = rsx_draw_engine_write_back_to(1, RT_A_LOCAL, 1024, 0, 0x00E00000u);
        expect(wrote, "the target is written back");
        expect(!rsx_he_mode() || g_rsx_he_epoch != before, "a write-back moves the epoch");
        draws(0);
    } else {
        expect(0, "unknown case");
    }
    rsx_draw_engine_present();
    rsx_draw_engine_shutdown();
}

int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: test_rsx_hash_epoch <log file> <case>\n"); return 2; }
    vm_base = (u8*)calloc(1, GUEST_BYTES);
    if (!vm_base) return 2;
    ppu_vm_size = GUEST_BYTES;
    s_shadow_mode = 1;
    run_case(argv[2]);
    fprintf(stderr, "[test] checks %llu skips %llu mismatches %llu\n", (unsigned long long)g_rsx_he_checks,
            (unsigned long long)g_rsx_he_skips, (unsigned long long)g_rsx_he_mismatches);
    FILE* f = fopen(argv[1], "wb");
    if (!f) return 2;
    fwrite(s_log, 1, s_len, f);
    fclose(f);
    return 0;
}
