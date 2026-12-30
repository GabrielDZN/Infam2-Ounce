#ifndef JOB204_DIRECT_H
#define JOB204_DIRECT_H

#include <stdbool.h>
#include <stdint.h>

struct spu_context;
typedef struct job204_render_product job204_render_product;

typedef struct {
    const job204_render_product* product;
    uint32_t out_ea;
    uint32_t carry_lsa;
    bool compared;          /* false: the staged run left the native builder before the comparison */
    bool main_matches;
    bool destination_matches;
    bool empty_lists;       /* what the product was built with, for the repeat of a failed check */
    bool differed_once;     /* main_matches only after that repeat */
} job204_direct_shadow;

extern _Thread_local job204_direct_shadow* wws_job204_direct_shadow;

enum { JOB204_HEADER_BYTES = 16, JOB204_DIRECT_FREE_REPEATS = 8, JOB204_DIRECT_CHECKS_PER_REPEAT = 1024 };

/* A check that matches only when repeated from the staged run's inputs is no proof of the inputs the direct path gathered itself. A game write
 * between the two builds does that now and then; a larger share means the direct path reads its inputs wrongly. */
static inline bool job204_direct_repeats_are_rare(uint64_t repeats, uint64_t verified)
{
    return repeats <= JOB204_DIRECT_FREE_REPEATS || repeats * JOB204_DIRECT_CHECKS_PER_REPEAT <= verified;
}

static inline uint32_t job204_header_word(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* The range selection is modelled for these inputs, whatever the object type. */
static inline bool job204_direct_inputs(const uint8_t* material, const uint8_t* partition)
{
    const uint32_t bucket = job204_header_word(material) & 0xFFu;
    const uint32_t parts = job204_header_word(partition);
    const uint32_t part = job204_header_word(partition + 4);
    return bucket <= (512 - 0x12) / 2 &&
           !job204_header_word(partition + 12) &&
           (material[0x0A] || (parts && parts <= 64 && part < parts));
}

/* The direct builder's first rejection test needs only these two quads.
 * The scheduler passes the same snapshots on to the full builder.
 * Only types 0 and 2 can be drawn natively. A list whose objects are all rejected
 * writes nothing but its result record for every type, so with empty_lists set the
 * type does not matter here: the builder declines at the first accepted object. */
static inline bool job204_direct_shape(const uint8_t* material, const uint8_t* partition, bool empty_lists)
{
    const uint32_t type = job204_header_word(material + 4);
    return (empty_lists || type == 0 || type == 2) && job204_direct_inputs(material, partition);
}

/* Keep the input views live through comparison. The calling thread owns the
 * product until its next direct prepare. With empty_lists set, a list that draws
 * nothing is a product too: a result record and no command blocks. */
job204_render_product* job204_prepare_direct(const uint8_t* input, const uint8_t* material,
                                             const uint8_t* partition, bool empty_lists);
bool job204_direct_is_empty(const job204_render_product* product);
bool job204_direct_result_matches(const job204_render_product* product, const uint8_t* result);
void job204_publish_direct(job204_render_product* product, struct spu_context* worker,
                           uint32_t out_ea, uint32_t carry_lsa);

#endif
