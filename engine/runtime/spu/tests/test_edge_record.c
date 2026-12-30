/* Host test of the identity proof (spu_edge_record.h): arming, proving, expiry, noted and unnoted writes, distrust. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../spu_edge_record.h"

enum {
    GUEST_BYTES = 1 << 16,
    PAGE_SHIFT = 12,
    STREAM_EA = 0x2000,
    STREAM_BYTES = 864,
    UNWATCHED_OFFSET = 100,
    TRUST_USES = 3,
    STRIKES_TO_GIVE_UP = SPU_EGPU_RECORD_STRIKE_LIMIT
};

static uint8_t g_guest[GUEST_BYTES];
static uint64_t g_version[GUEST_BYTES >> PAGE_SHIFT];
static unsigned g_distrusted_calls;
static int g_arm_refuses;

static int fake_arm(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    if (g_arm_refuses) return 0;
    uint64_t total = 0;
    for (uint32_t page = ea >> PAGE_SHIFT; page <= (ea + bytes - 1) >> PAGE_SHIFT; page++) {
        if (g_version[page] == UINT64_MAX) return 0;
        if (!g_version[page]) g_version[page] = 1;
        total += g_version[page];
    }
    *stamp += total;
    return 1;
}

static int fake_query(uint32_t ea, uint32_t bytes, uint64_t *stamp)
{
    uint64_t total = 0;
    for (uint32_t page = ea >> PAGE_SHIFT; page <= (ea + bytes - 1) >> PAGE_SHIFT; page++) {
        if (!g_version[page] || g_version[page] == UINT64_MAX) return 0;
        total += g_version[page];
    }
    *stamp += total;
    return 1;
}

static const uint8_t *fake_guest(uint32_t ea, uint32_t bytes)
{
    return ea + bytes <= GUEST_BYTES ? g_guest + ea : NULL;
}

static void fake_distrust(uint32_t ea, uint32_t bytes)
{
    g_distrusted_calls++;
    for (uint32_t page = ea >> PAGE_SHIFT; page <= (ea + bytes - 1) >> PAGE_SHIFT; page++) g_version[page] = UINT64_MAX;
}

static void note_write(uint32_t ea, uint32_t bytes)
{
    for (uint32_t page = ea >> PAGE_SHIFT; page <= (ea + bytes - 1) >> PAGE_SHIFT; page++)
        if (g_version[page] && g_version[page] != UINT64_MAX) g_version[page]++;
}

static const spu_egpu_record_tracker k_tracker = { fake_arm, fake_query, fake_guest, fake_distrust };
static const spu_egpu_record_range k_range = { STREAM_EA, STREAM_BYTES };

typedef struct {
    uint8_t entry[STREAM_BYTES], live[STREAM_BYTES];
    spu_egpu_proof proof;
} Fixture;

static void reset_world(void)
{
    memset(g_version, 0, sizeof g_version);
    g_distrusted_calls = 0;
    g_arm_refuses = 0;
    for (size_t i = 0; i < sizeof g_guest; i++) g_guest[i] = (uint8_t)(i * 2654435761u >> 24);
}

static void make_fixture(Fixture *f)
{
    memset(f, 0, sizeof *f);
    memcpy(f->entry, g_guest + STREAM_EA, STREAM_BYTES);
    memcpy(f->live, g_guest + STREAM_EA, STREAM_BYTES);
}

static int verdict_of(Fixture *f)
{
    return spu_egpu_proof_verdict(&f->proof, &k_tracker, k_range, TRUST_USES, f->entry, f->live);
}

static void arm_fixture(Fixture *f)
{
    assert(spu_egpu_proof_arm(&f->proof, &k_tracker, k_range, f->entry));
    assert(f->proof.state == SPU_EGPU_PROOF_ARMED);
}

static void test_a_stream_is_not_proved_before_it_is_armed(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_NOT_ARMED);
}

static void test_an_armed_stream_with_no_noted_write_is_proved_until_its_uses_are_spent(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    arm_fixture(&f);
    for (unsigned use = 0; use < TRUST_USES; use++) assert(verdict_of(&f) == SPU_EGPU_PROOF_SAME);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_USES_SPENT);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_NOT_ARMED);
    arm_fixture(&f);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_SAME);
}

static void test_a_noted_write_anywhere_on_the_pages_ends_the_proof(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    arm_fixture(&f);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_SAME);
    note_write(STREAM_EA + STREAM_BYTES + 100, 4);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_STAMP_MOVED);
    assert(f.proof.state == SPU_EGPU_PROOF_UNARMED && f.proof.strikes == 1);
    arm_fixture(&f);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_SAME);
}

static void test_a_stream_at_another_address_or_length_is_not_proved(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    arm_fixture(&f);
    spu_egpu_record_range moved = k_range;
    moved.ea += 16;
    assert(spu_egpu_proof_verdict(&f.proof, &k_tracker, moved, TRUST_USES, f.entry, f.live) == SPU_EGPU_PROOF_OTHER_RANGE);
    spu_egpu_record_range shorter = k_range;
    shorter.bytes -= 16;
    assert(spu_egpu_proof_verdict(&f.proof, &k_tracker, shorter, TRUST_USES, f.entry, f.live) == SPU_EGPU_PROOF_OTHER_RANGE);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_SAME);
}

static void test_a_changed_sentinel_with_a_quiet_stamp_is_a_missed_write_and_distrusts_the_pages(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    arm_fixture(&f);
    f.live[0] ^= 1;
    assert(verdict_of(&f) == SPU_EGPU_PROOF_SENTINEL_DIFFERS);
    assert(f.proof.state == SPU_EGPU_PROOF_GIVEN_UP && g_distrusted_calls == 1);
    f.live[0] ^= 1;
    assert(verdict_of(&f) == SPU_EGPU_PROOF_GAVE_UP);
    uint64_t stamp = 0;
    assert(!fake_query(STREAM_EA, STREAM_BYTES, &stamp));
}

static void test_a_change_between_the_sentinel_windows_is_accepted_by_the_proof_and_found_by_the_byte_compare(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    arm_fixture(&f);
    f.live[UNWATCHED_OFFSET] ^= 1;
    assert(verdict_of(&f) == SPU_EGPU_PROOF_SAME);
    assert(memcmp(f.entry, f.live, STREAM_BYTES));
}

static void test_arming_needs_the_entry_to_equal_the_guest_bytes(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    f.entry[UNWATCHED_OFFSET] ^= 1;
    for (unsigned attempt = 1; attempt < STRIKES_TO_GIVE_UP; attempt++) {
        assert(!spu_egpu_proof_arm(&f.proof, &k_tracker, k_range, f.entry));
        assert(f.proof.state == SPU_EGPU_PROOF_UNARMED && f.proof.strikes == attempt);
    }
    assert(!spu_egpu_proof_arm(&f.proof, &k_tracker, k_range, f.entry));
    assert(f.proof.state == SPU_EGPU_PROOF_GIVEN_UP);
    f.entry[UNWATCHED_OFFSET] ^= 1;
    assert(!spu_egpu_proof_arm(&f.proof, &k_tracker, k_range, f.entry));
}

static void test_arming_is_refused_when_the_pages_cannot_be_tracked(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    g_arm_refuses = 1;
    assert(!spu_egpu_proof_arm(&f.proof, &k_tracker, k_range, f.entry));
    assert(f.proof.state == SPU_EGPU_PROOF_UNARMED && f.proof.strikes == 1);
    g_arm_refuses = 0;
    arm_fixture(&f);
}

static void test_no_tracker_or_no_range_is_untracked(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    assert(spu_egpu_proof_verdict(&f.proof, NULL, k_range, TRUST_USES, f.entry, f.live) == SPU_EGPU_PROOF_UNTRACKED);
    assert(spu_egpu_proof_verdict(&f.proof, &k_tracker, (spu_egpu_record_range){0, STREAM_BYTES}, TRUST_USES, f.entry, f.live) ==
           SPU_EGPU_PROOF_UNTRACKED);
    assert(spu_egpu_proof_verdict(&f.proof, &k_tracker, (spu_egpu_record_range){STREAM_EA, 0}, TRUST_USES, f.entry, f.live) ==
           SPU_EGPU_PROOF_UNTRACKED);
    assert(!spu_egpu_proof_arm(&f.proof, NULL, k_range, f.entry));
}

static void test_pages_distrusted_by_someone_else_end_a_proof_at_its_next_query(void)
{
    reset_world();
    Fixture f;
    make_fixture(&f);
    arm_fixture(&f);
    fake_distrust(STREAM_EA, STREAM_BYTES);
    assert(verdict_of(&f) == SPU_EGPU_PROOF_UNTRACKED);
    assert(f.proof.state == SPU_EGPU_PROOF_UNARMED);
    assert(!spu_egpu_proof_arm(&f.proof, &k_tracker, k_range, f.entry));
}

static void test_a_short_stream_is_checked_whole_by_the_sentinel(void)
{
    uint8_t entry[40], live[40];
    memset(entry, 7, sizeof entry);
    memcpy(live, entry, sizeof live);
    assert(spu_egpu_record_sentinel_equal(entry, live, sizeof entry));
    live[20] ^= 1;
    assert(!spu_egpu_record_sentinel_equal(entry, live, sizeof entry));
}

static void test_the_sentinel_watches_the_first_middle_and_last_windows_of_a_long_stream(void)
{
    uint8_t entry[STREAM_BYTES], live[STREAM_BYTES];
    memset(entry, 3, sizeof entry);
    const uint32_t watched[] = { 0, SPU_EGPU_RECORD_SENTINEL_BYTES - 1, STREAM_BYTES / 2, STREAM_BYTES - 1 };
    for (unsigned i = 0; i < sizeof watched / sizeof watched[0]; i++) {
        memcpy(live, entry, sizeof live);
        live[watched[i]] ^= 1;
        assert(!spu_egpu_record_sentinel_equal(entry, live, STREAM_BYTES));
    }
    memcpy(live, entry, sizeof live);
    live[UNWATCHED_OFFSET] ^= 1;
    assert(spu_egpu_record_sentinel_equal(entry, live, STREAM_BYTES));
}

int main(void)
{
    test_a_stream_is_not_proved_before_it_is_armed();
    test_an_armed_stream_with_no_noted_write_is_proved_until_its_uses_are_spent();
    test_a_noted_write_anywhere_on_the_pages_ends_the_proof();
    test_a_stream_at_another_address_or_length_is_not_proved();
    test_a_changed_sentinel_with_a_quiet_stamp_is_a_missed_write_and_distrusts_the_pages();
    test_a_change_between_the_sentinel_windows_is_accepted_by_the_proof_and_found_by_the_byte_compare();
    test_arming_needs_the_entry_to_equal_the_guest_bytes();
    test_arming_is_refused_when_the_pages_cannot_be_tracked();
    test_no_tracker_or_no_range_is_untracked();
    test_pages_distrusted_by_someone_else_end_a_proof_at_its_next_query();
    test_a_short_stream_is_checked_whole_by_the_sentinel();
    test_the_sentinel_watches_the_first_middle_and_last_windows_of_a_long_stream();
    puts("test_edge_record: ALL PASS");
    return 0;
}
