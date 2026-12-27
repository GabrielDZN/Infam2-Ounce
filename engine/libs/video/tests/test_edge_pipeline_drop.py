"""Exercise the actual draw wrapper, rejection and reporting code with controlled handles.

The successful path consumes its jobs in place of vk_eg_append. That function
has its own staging tests. There are no Vulkan calls or full draws here.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

video = Path(__file__).resolve().parents[1]
gpu = (video / 'vk_edge_gpu.inc').read_text()
draw = (video / 'rsx_vulkan_backend.c').read_text()


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


src = r"""
#include <stdio.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"
#include "rsx_edge_decode.h"
#include "rsx_gpu_vertices.h"
#include "vk_staging_copy.h"
typedef struct { void* ptr; VkBuffer buf; VkDeviceSize size; int coherent; } vk_buffer;
#define VK_FIF_MAX 2
#define VK_LOG(...) printf(__VA_ARGS__)
#define spu_egpu_frame() ((void)0)
#define rsx_draw_engine_egpu_report() ((void)0)
static unsigned s_fif_cur;
static int pipe, rp, fb, recorded;
"""
src += section(gpu, '#define VK_EG_JOBS', 'static int vk_eg_env(')
src += section(gpu, 'static void vk_eg_frame(void)\n{', '\n}\n') + '\n}\n'
src += r"""
static void vk_eng_draw_ex(rsx_topology topology, const void* vertices, VkBuffer pvb, VkDeviceSize pvo,
                           u32 vertex_count, u32 stride, const u32* indices, VkBuffer pib, VkDeviceSize pio,
                           u32 index_count)
{
"""
reject = '    if (!pipe || !rp || !fb)'
assert draw.count(reject) == 1
src += section(draw, reject, '    VK_BST(2);')
src += """
    recorded += s_vkeg.take;
    s_vkeg.take = 0;
}
"""
src += section(draw, 'static void vk_eng_draw(void* user,', 'static void vk_eng_draw_vbuf(')
src += r"""
static int vk_vb_get(u32 ib, VkDeviceSize size, VkBuffer* b, VkDeviceSize* offset)
{
    *b = VK_NULL_HANDLE;
    *offset = 0;
    return ib != 0;
}
"""
src += section(draw, 'static void vk_eng_draw_vertices_ib(void* user,', '\n}\n') + '\n}\n'
src += r"""
static void submit(unsigned n, int pipeline, int pass, int framebuffer)
{
    pipe = pipeline; rp = pass; fb = framebuffer;
    s_vkeg.npend = n;
    vk_eng_draw(NULL, RSX_TOPOLOGY_TRIANGLES, &pipe, 3, 16, NULL, 0);
    if (s_vkeg.take || s_vkeg.npend) exit(3);
}
int main(void)
{
    s_vkeg.on = 1;
    s_vkeg.skip_owned_rows = 1;
    submit(3, 1, 1, 1);
    submit(0, 0, 1, 1);
    for (unsigned i = 0; i < 60; ++i) vk_eg_frame();
    submit(4, 0, 1, 1);
    submit(1, 1, 0, 1);
    submit(2, 1, 1, 0);
    submit(2, 1, 1, 1);
    for (unsigned i = 0; i < 60; ++i) vk_eg_frame();
    submit(2, 0, 0, 0);
    for (unsigned index = 0; index < 2; ++index) {
        s_vkeg.npend = 3;
        vk_eng_draw_vertices_ib(NULL, RSX_TOPOLOGY_TRIANGLES, &pipe, 3, 16, index, 3);
        if (s_vkeg.take || s_vkeg.npend) exit(4);
    }
    for (unsigned i = 0; i < 60; ++i) vk_eg_frame();
    return recorded != 5 || s_vkeg.dropped != 15;
}
"""
def check(work, headers):
    binary = Path(work) / 'check'
    subprocess.run(['gcc', '-std=gnu11', '-O2', '-Werror=format', '-Werror=implicit-function-declaration',
                    '-Wall', '-I', headers/'include', '-I', headers/'libs/video', '-x', 'c', '-', '-o', binary],
                   input=src, text=True, check=True, timeout=30)
    for logging in ('1', '0'):
        output = subprocess.run([binary], env={**os.environ, 'PS3RECOMP_EDGE_GPUSKIN_LOG': logging},
                                text=True, capture_output=True, check=True, timeout=10).stdout.splitlines()
        assert logging == '1' or not output, output
        losses = [line for line in output if '[edge-pipe]' in line]
        expected = ['[edge-pipe] frame=120 missing=4 dropped=7',
                    '[edge-pipe] frame=180 missing=9 dropped=15']
        assert losses == (expected if logging == '1' else []), losses
        rows = [line.split('dropped=')[1] for line in output if '[edge-rows]' in line]
        assert rows == (['0 failed=0', '7 failed=0', '15 failed=0'] if logging == '1' else []), rows


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        check(directory, Path(sys.argv[1]) if len(sys.argv) > 1 else video.parents[1])
    print("PASS both index paths, missing-pipeline jobs, other refusals, cumulative totals and quiet logging")
