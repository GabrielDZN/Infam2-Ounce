/* Synchronous backend input. Keep draw fields contiguous for indirect reads
 * and describe resident buffer changes separately, in original draw order. */
typedef struct {
    rsx_be_shadow_draw draws[SHADOW_DRAW_GROUP_MAX];
    rsx_be_shadow_binding changes[SHADOW_DRAW_GROUP_MAX - 1];
} shadow_packet;

static rsx_be_shadow_group shadow_make_group(shadow_packet* packet, const uint32_t* const* matrices,
                                              const shadow_command* commands, uint32_t count)
{
    if (!count || count > SHADOW_DRAW_GROUP_MAX) return (rsx_be_shadow_group){0};
    const shadow_mesh* first = commands[0].mesh;
    rsx_be_shadow_group group = {
        .topology = RSX_TOPOLOGY_TRIANGLES, .stride = first->stride,
        .vertex_buffer = first->vertex_buffer - 1u, .index_buffer = first->index_buffer - 1u,
        .matrices = matrices, .draws = packet->draws, .draw_count = count, .changes = packet->changes,
    };
    for (uint32_t c = 0; c < count; ++c) {
        const shadow_mesh* mesh = commands[c].mesh;
        packet->draws[c] = (rsx_be_shadow_draw){
            .first_index = mesh->first_index, .vertex_offset = mesh->vertex_offset,
            .index_count = mesh->index_count, .first_instance = commands[c].first_instance,
            .instances = commands[c].instances,
        };
        group.instances += commands[c].instances;
        if (c && !shadow_same_binding(commands[c-1].mesh, mesh)) {
            if (mesh->stride != group.stride) return (rsx_be_shadow_group){0};
            packet->changes[group.change_count++] = (rsx_be_shadow_binding){
                .first_draw = c, .vertex_buffer = mesh->vertex_buffer - 1u, .index_buffer = mesh->index_buffer - 1u,
            };
        }
    }
    return group;
}
