#!/usr/bin/env python3
"""vk_edge_glue_check.py [video-dir]: ties the --edge model in test_vk_threaded.c to the real code.

The Edge harness (test_vk_threaded --edge) runs the real vk_edge_gpu.inc and the real recorder, but the backend's own glue
(the draw body, the flush, the two presents, the arena's destruction, the frame-slot advance) is a model of rsx_vulkan_backend.c:
that file needs a whole driver and cannot be linked into a host test. This script checks, in the real source, the few orderings
the model relies on, so a later edit of the backend that breaks one of them fails here rather than only on the console.
Each check is a list of patterns that must occur in one function, in this order. Exit 0 when all hold."""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
V = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(HERE)
BACKEND = os.path.join(V, 'rsx_vulkan_backend.c')
INC = os.path.join(V, 'vk_edge_gpu.inc')
CGI = os.path.join(V, 'vk_const_gpu.inc')
SHADOW = os.path.join(V, 'vk_shadow_instances.inc')
REC = os.path.join(V, 'vk_threaded_rec.h')
BE = os.path.join(V, 'vk_threaded_be.h')
failed = 0


def load(p):
    with open(p, encoding='utf8') as f:
        return f.read()


def body(src, name):
    """the text of the function `name` (a definition: the line starts with `static` and the name is followed by `(`)"""
    m = re.search(r'^static[^\n;]*?\b' + re.escape(name) + r'\s*\([^;{]*?\)\s*\n?\{', src, re.M)
    if not m:
        return None
    i = m.end() - 1
    depth = 0
    j = i
    while j < len(src):
        c = src[j]
        if c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                return src[i:j + 1]
        j += 1
    return None


def strip_comments(s):
    s = re.sub(r'/\*.*?\*/', ' ', s, flags=re.S)
    return re.sub(r'//[^\n]*', ' ', s)


def order(label, text, pats, absent=()):
    global failed
    if text is None:
        print(f'FAIL {label}: the function was not found')
        failed += 1
        return
    t = strip_comments(text)
    pos = 0
    for p in pats:
        m = re.compile(p, re.S).search(t, pos)
        if not m:
            print(f'FAIL {label}: pattern not found after position {pos}: {p}')
            failed += 1
            return
        pos = m.end()
    for p in absent:
        if re.search(p, t, re.S):
            print(f'FAIL {label}: must not contain: {p}')
            failed += 1
            return
    print(f'ok   {label}')


def has(label, src, pat, count=None):
    global failed
    n = len(re.findall(pat, strip_comments(src), re.S))
    good = n >= 1 if count is None else n == count
    print(('ok   ' if good else 'FAIL ') + label + ('' if good else f' ({n} matches of {pat})'))
    if not good:
        failed += 1


bk = load(BACKEND)
inc = load(INC)
cgi = load(CGI)
shadow = load(SHADOW)
rec = load(REC)
be = load(BE)

# --- the mid-frame flush and the synchronous present: the Edge command buffer is recorded after the frame's End and goes first
PASSES = r'passes\[VK_SUBMIT_PASSES\]\s*=\s*\{\s*vk_cg_pre\(\)\s*,\s*vk_eg_pre\(\)\s*,\s*s_vk\.cmd\s*\}'
FIRST = r'vk_submit_passes_first\(&si,\s*ordered,\s*passes\)'
order('vk_submit_and_wait_at: End, then vk_cg_pre and vk_eg_pre, their command buffers first, then the submit, the wait and the constant windows completed',
      body(bk, 'vk_submit_and_wait_at'),
      [r'pvkEndCommandBuffer\(s_vk\.cmd\)', PASSES, FIRST, r'pvkQueueSubmit', r'pvkWaitForFences', r'vk_cg_complete\(\)'])
order('vk_present_window_body: End, then vk_cg_pre and vk_eg_pre, their command buffers first, then the submit; the wait, the constant windows completed, the frames',
      body(bk, 'vk_present_window_body'),
      [r'pvkEndCommandBuffer\(s_vk\.cmd\)', PASSES, FIRST, r'pvkQueueSubmit', r'pvkWaitForFences', r'vk_cg_complete\(\)',
       r'vk_batch_completed\(\)', r'vk_eg_frame\(\)', r'vk_cg_frame\(\)'])
order('vk_submit_and_wait_at: a failure after the dispatch was recorded drops the list; an accepted submit is noted for the counters',
      body(bk, 'vk_submit_and_wait_at'),
      [PASSES, FIRST, r'VK_CHECK_THEN\(pvkResetFences\([^;]*"vkResetFences",\s*vk_cg_abort\(\)\)', r'VK_CHECK_THEN\(pvkQueueSubmit\([^;]*"vkQueueSubmit",\s*vk_cg_abort\(\)\)',
       r'vk_cg_note_submitted\(passes\[0\],\s*VK_CG_PATH_FLUSH\)', r'VK_CHECK_THEN\(pvkWaitForFences\([^;]*"vkWaitForFences",\s*vk_cg_abort\(\)\)', r'vk_cg_complete\(\)'])
order('vk_present_window_body: an accepted submit is noted for the counters, after the failure path of the submit', body(bk, 'vk_present_window_body'),
      [PASSES, FIRST, r'pvkQueueSubmit', r'vk_present_failed\(VK_WINDOW_SUBMIT', r'vk_cg_note_submitted\(passes\[0\],\s*VK_CG_PATH_PRESENT\)', r'pvkWaitForFences'])
order('vk_present_finish: an accepted submit is noted for the counters, after the failure path of the submit', body(bk, 'vk_present_finish'),
      [r'pvkQueueSubmit', r'vk_present_failed\(VK_WINDOW_SUBMIT', r'vk_cg_note_submitted\(cg,\s*VK_CG_PATH_PRESENT_ASYNC\)'])
has('vk_cg_note_submitted is called at exactly three places, one for each way a submit carries the dispatch', bk, r'vk_cg_note_submitted\([^;]*VK_CG_PATH_', 3)
order('vk_cg_note_submitted: finds the slot by its command buffer, counts with atomics (it may run on the recording worker)', body(cgi, 'vk_cg_note_submitted'),
      [r'!cg\s*\|\|\s*path\s*>=\s*VK_CG_PATHS', r's_vkcg\.s\[k\]\.cb\s*!=\s*cg', r'__atomic_load_n\(&s_vkcg\.s\[k\]\.dispatches_in_cb',
       r'__atomic_fetch_add\(&s_vkcg\.dispatches_submitted', r'__atomic_fetch_add\(&s_vkcg\.submits_with_dispatch\[path\]'])
order('vk_submit_passes_first: the null command buffers are left out, the order kept', body(bk, 'vk_submit_passes_first'),
      [r'if\s*\(passes\[i\]\)\s*ordered\[n\+\+\]\s*=\s*passes\[i\]', r'si->commandBufferCount\s*=\s*n', r'si->pCommandBuffers\s*=\s*ordered'])

# --- the asynchronous present: vk_eg_pre on the producer, before the present record; the handle travels in the record; the
#     worker's submit takes it first and never calls vk_eg_pre; the producer waits for the slot's previous present, then advances
order('vk_present_async: the batch closed, vk_eg_pre, vk_cg_pre, tq_alloc(TQ_PRESENT), p->eg and p->cg, commit, fallback gets eg and cg, present wait, advance',
      body(bk, 'vk_present_async'),
      [r'vk_begin\(\)', r'vk_barrier_image', r'const VkCommandBuffer eg\s*=\s*vk_eg_pre\(\)', r'const VkCommandBuffer cg\s*=\s*vk_cg_pre\(\)',
       r'tq_alloc\(TQ_PRESENT', r'p->eg\s*=\s*eg;\s*p->cg\s*=\s*cg',
       r'tq_commit\(', r'vk_present_finish\([^;]*hold,\s*eg,\s*cg\)', r'vk_tq_present_wait\(s_tq_pres_sent\s*-\s*\(p\s*\?\s*1u\s*:\s*0u\)\)',
       r's_tq_nodrain,\s*1,', r'vk_fif_advance\(\)', r's_tq_nodrain,\s*0,'])
order('vk_present_finish: End, then the cg and eg command buffers first, then the submit; no vk_eg_pre or vk_cg_pre on the worker', body(bk, 'vk_present_finish'),
      [r'pvkEndCommandBuffer\(cmd\)', r'passes\[VK_SUBMIT_PASSES\]\s*=\s*\{\s*cg,\s*eg,\s*cmd\s*\}', FIRST, r'pvkQueueSubmit'],
      absent=[r'vk_eg_pre', r'vk_cg_pre'])
order('vk_present_exec: the record\'s eg and cg are passed on', body(bk, 'vk_present_exec'), [r'vk_present_finish\([^;]*r->hold[^;]*r->eg,\s*r->cg\)'])
has('vk_eg_pre is called at exactly three places: the mid-frame flush, the synchronous present, vk_present_async', bk, r'vk_eg_pre\(\)', 3)
has('vk_cg_pre is called at exactly three places: the mid-frame flush, the synchronous present, vk_present_async', bk, r'vk_cg_pre\(\)', 3)

# --- the arena: its destruction tells vk_edge_gpu.inc, after the flush and the waits (vk_destroy_buffer) and before the new one
order('vk_batch_arena: destroy (flush + wait inside), then vk_eg_arena_gone, then the new buffer', body(bk, 'vk_batch_arena'),
      [r'vk_destroy_buffer\(b\)', r'b\s*==\s*&s_batch\.varena\)\s*vk_eg_arena_gone\(\)', r'vk_create_host_buffer\(b'])
order('vk_batch_arena: the uniform arena\'s destruction tells vk_const_gpu.inc, after the destroy and before the new buffer', body(bk, 'vk_batch_arena'),
      [r'vk_destroy_buffer\(b\)', r'b\s*==\s*&s_batch\.uarena\)\s*vk_cg_arena_gone\(\)', r'vk_create_host_buffer\(b'])
order('vk_batch_arena: the window buffer is made right after the uniform arena, of its size', body(bk, 'vk_batch_arena'),
      [r'vk_create_host_buffer\(b,\s*size,\s*usage\)', r'b\s*==\s*&s_batch\.uarena\)\s*vk_cg_make_window_buffer\(size\)', r'return 0'])
has('the uniform arena keeps its 246g usage (a shader never writes it)', bk, r'vk_cg_arena_usage', 0)
has('the window buffer is parked and swapped per frame slot with the other arenas', bk, r'FIF_SW\(uarena\)\s*FIF_SW\(cgarena\)', 1)
has('the window buffer is a storage and uniform buffer', cgi, r'VK_BUFFER_USAGE_STORAGE_BUFFER_BIT\s*\|\s*VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT', 1)
order('vk_cg_make_window_buffer: only when the mode is active, the old buffer destroyed, a host-coherent one made, a failure leaves none',
      body(cgi, 'vk_cg_make_window_buffer'),
      [r'if\s*\(!s_vkcg\.on\)\s*return', r'vk_destroy_buffer\(window\)', r'vk_create_host_buffer\(window,\s*size,\s*vk_cg_window_buffer_usage\(\)\)',
       r'!window->coherent', r'vk_destroy_idle_buffer\(window\)', r'return;', r'window->mem_flags'])
has('no CPU code names the window buffer\'s mapping (the dispatch writes it, the CPU reads it only in verify mode through the submit)', bk, r'cgarena\.ptr', 0)
has('only the diagnostic\'s write and the CPU replay of a dispatch that could not be recorded name the window buffer\'s mapping', cgi, r'cgarena\.ptr', 4)
has('vk_cg_diag_serve names the window buffer\'s mapping (the diagnostic\'s CPU write)', body(cgi, 'vk_cg_diag_serve'), r'cgarena\.ptr', 2)
has('vk_cg_replay_on_cpu names the window buffer\'s mapping (the CPU replay)', body(cgi, 'vk_cg_replay_on_cpu'), r'cgarena\.ptr', 2)
has('the window buffer\'s mapping is passed to the host library read-only, once, at the submit', cgi, r'\(const u8\*\)window->ptr', 1)
order('vk_cg_batch_set: the vertex binding is the window buffer or the arena, the fragment binding always the arena', body(cgi, 'vk_cg_batch_set'),
      [r'vk_eng_batch_set\(vertex_window_is_gpu_written\s*\?\s*s_batch\.cgarena\.buf\s*:\s*s_batch\.uarena\.buf,\s*s_batch\.uarena\.buf\)'])
order('vk_eng_write_set: binding 0 names the vertex buffer, binding 1 the fragment buffer', body(bk, 'vk_eng_write_set'),
      [r'\{\s*vbuf,\s*0,', r'\{\s*ubuf,\s*0,', r'RSX_SPIRV_VPCONST_BINDING', r'&bi\[0\]', r'RSX_SPIRV_PSCONST_BINDING', r'&bi\[1\]'])
has('the descriptor set memo and its table key include the vertex buffer', bk, r'VkBuffer\s+vbuf,\s*ubuf;', 2)
has('the persistent set key includes the vertex buffer', load(os.path.join(V, 'vk_dset_persist.inc')), r'vk_pset_key_make\(vk_pset_key\*\s*k,\s*VkBuffer\s*vbuf,\s*VkBuffer\s*ubuf', 1)
has('vk_abort_recording drops the slot\'s unsubmitted windows', body(bk, 'vk_abort_recording'), r'vk_cg_abort\(\)', 1)
order('vk_cg_abort: inert when the mode is off; else both lists dropped and the reusable windows forgotten', body(cgi, 'vk_cg_abort'),
      [r'if\s*\(!s_vkcg\.on\)\s*return', r'rcg_host_drop_pending\(&s_vkcg\.host,\s*s_fif_cur\)', r'rcg_host_drop_submitted\(&s_vkcg\.host,\s*s_fif_cur\)', r'vk_cg_forget_windows\(\)'])
order('vk_cg_forget_windows: the reusable vertex window is forgotten', body(cgi, 'vk_cg_forget_windows'), [r's_cm\.vs_ok\s*=\s*0'])
order('vk_eng_cwin: a miss offers its window to the constant dispatch, and only a refused one is copied, rows and tail, into the arena',
      body(bk, 'vk_eng_cwin'),
      [r'vs_gpu\s*=\s*vk_cg_serve_window\(base\)', r'if\s*\(!vs_gpu\)', r'vk_staging_copy\(u\s*\+\s*s_e2\.vs_first\s*\*\s*16u',
       r'memcpy\(u\s*\+\s*s_e2\.vs_tail_off,\s*s_e2\.vs_tail,\s*s_e2\.vs_tail_bytes\)', r'uoff\s*=\s*base'])
order('vk_eng_cwin: a hit names the buffer its window is in, a miss remembers it', body(bk, 'vk_eng_cwin'),
      [r'vs_gpu\s*=\s*s_cm\.vs_gpu', r's_cm\.vs_gpu\s*=\s*vs_gpu', r'\*vs_gpu_out\s*=\s*vs_gpu'])
order('vk_eng_draw_ex_body: the set is made before the window in the 246g order, after it when the mode is active, for the buffer the window is in',
      body(bk, 'vk_eng_draw_ex_body'),
      [r'!vk_cg_active\(\)\s*&&\s*!\(set\s*=\s*vk_eng_batch_set\(s_batch\.uarena\.buf,\s*s_batch\.uarena\.buf\)\)', r'vk_eng_cwin\([^;]*&vs_gpu\)',
       r'vk_cg_note_unranged\(\)', r'if\s*\(vk_cg_active\(\)\)\s*\{\s*if\s*\(!\(set\s*=\s*vk_cg_batch_set\(vs_gpu\)\)\)\s*return'])
order('vk_fd_check: the token is void when the window buffer changed', body(bk, 'vk_fd_check'),
      [r's_batch\.cgarena\.buf\s*!=\s*s_fdt\.cgbuf\)\s*return 4'])
order('vk_fd_record: a window of the other buffer than the token\'s takes the other set', body(bk, 'vk_fd_record'),
      [r'vk_eng_cwin\([^;]*&vs_gpu\)', r'vs_gpu\s*!=\s*s_fdt\.vs_gpu', r'vk_cg_batch_set\(vs_gpu\)'])
has('byte-compare reuse of the vertex window is off in const-gpu mode: the two vertex reuse sites ask the active flag', bk, r'vk_byte_reuse_on\(\)', 2)
has('the byte reuse gate reads the active flag', bk, r'return s_constant_byte_reuse\s*&&\s*!vk_cg_active\(\)', 1)
has('the fragment bytes\' reuse (CPU copies in the uniform arena) is not gated by the active flag: one site, one gate', bk, r'vk_ps_byte_reuse_on\(\)', 1)
has('the fragment bytes\' reuse gate is the byte-reuse flag alone', bk, r'vk_ps_byte_reuse_on\(void\)\s*\{\s*return s_constant_byte_reuse;\s*\}', 1)
order('vk_eng_cwin: the fragment bytes\' compare asks its own gate', body(bk, 'vk_eng_cwin'),
      [r'vk_ps_byte_reuse_on\(\)\s*&&\s*ps_window_matches'])
has('the backend never reads the environment\'s mode: a failed init behaves as 246g', bk, r'rcg_env_mode', 0)
has('the shadow instances never read the environment\'s mode', shadow, r'rcg_env_mode', 0)
has('the environment\'s mode is read once, by the init', cgi, r'rcg_env_mode\(\)', 1)
has('the diagnostic is read from the environment once, by the init', cgi, r'getenv\("PS3_VK_CONST_GPU_DIAG"\)', 1)
has('the diagnostic function is called once, by the init', cgi, r'vk_cg_diag_from_env\(\)', 1)
has('the backend never reads the diagnostic', bk, r'PS3_VK_CONST_GPU_DIAG', 0)
has('the shadow instances never read the diagnostic', shadow, r'PS3_VK_CONST_GPU_DIAG', 0)
order('vk_cg_init: a diagnostic forces mode 1 and its value is on the init line', body(cgi, 'vk_cg_init'),
      [r'const int diag\s*=\s*vk_cg_diag_from_env\(\)', r'const int mode\s*=\s*diag\s*\?\s*RCG_MODE_ON\s*:\s*requested_mode',
       r's_vkcg\.diag\s*=\s*diag', r'diag=%d', r'vk_cg_diag_name\(diag\)'])
order('vk_cg_diag_serve: the CPU writes the window into the window buffer; 1 stops there, 2 records the window as well', body(cgi, 'vk_cg_diag_serve'),
      [r'!s_batch\.cgarena\.ptr', r'rcg_window_write\(', r'written\s*!=\s*RCG_RECORDED', r's_vkcg\.diag_windows\+\+',
       r's_vkcg\.diag\s*==\s*VK_CG_DIAG_CPU_WRITE\)\s*return 1', r'rcg_host_serve\(host,\s*s_fif_cur,\s*w\)'])
order('vk_previous_vs_rows_equal: no CPU read of an old window while the mode is active', body(bk, 'vk_previous_vs_rows_equal'),
      [r'if\s*\(vk_cg_active\(\)\)\s*return 0'])
order('vk_sparse_note: the row compare of the verify flag only while the mode is inactive', body(bk, 'vk_sparse_note'),
      [r'\(flags\s*&\s*2\)\s*&&\s*!vk_cg_active\(\)', r'memcmp\(dst'])
order('vk_destroy_buffer: the batch is flushed, the other slot waited for, then destroyed', body(bk, 'vk_destroy_buffer'),
      [r's_batch\.recording\s*&&\s*b->buf\)\s*vk_batch_flush\(\)', r'vk_fif_wait_other\(\)', r'vk_destroy_idle_buffer\(b\)'])
order('vk_fif_wait_other: the present of the other slot is submitted before its fence is waited for', body(bk, 'vk_fif_wait_other'),
      [r'vk_tq_present_wait\(s_tq_pres_sent\)'])

# --- append the jobs before selecting which rows still need a CPU copy
has('batched vertex upload keeps the full copy fallback', bk,
    r'if\s*\(!__builtin_expect\(s_vkeg\.take\s*!=\s*0,\s*0\)\s*\|\|\s*!vk_edge_stage_vertices\(dst,\s*vertices,\s*voff,\s*vertex_count,\s*stride\)\)\s*vk_staging_copy\(dst,\s*vertices,\s*\(size_t\)vbytes\)', 1)
order('append before the partial fallback', body(bk, 'vk_edge_stage_vertices'),
      [r'result\s*=\s*vk_eg_append\(voff,\s*stride,\s*vertices\)',
       r'if\s*\(result\s*==\s*VK_EG_OWNED\)\s*return 1',
       r'if\s*\(!s_batch\.edge_partial\.enabled\)\s*return 0',
       r'if\s*\(result\s*==\s*VK_EG_TRY_PARTIAL\s*&&\s*vk_edge_partial_copy\([^;]*\)\)\s*return 1',
       r's_batch\.edge_partial\.fallback\+\+', r'return 0'])
has('only the dual-aware selector calls the ordinary shader selector', inc, r'\bvk_eg_select_pipeline\s*\(', 2)
has('no external shader selector in the backend', bk, r'\bvk_eg_select_pipeline\s*\(', 0)
order('configure both ownership guards before choosing the Edge shader', body(inc, 'vk_eg_init'),
      [r's_vkeg\.skip_owned_rows\s*=', r's_vkeg\.reuse_mode\s*=',
       r'vk_eg_dual_setting\(getenv\("PS3_VK_EDGE_DUAL"\)\)', r'vk_eg_select_output\('])
order('dual commands require a compatible pipeline and exclusive hints', body(inc, 'vk_eg_select_output'),
      [r's_vkeg\.dual_mode\s*=\s*0', r'!s_vkeg\.skip_owned_rows\s*\|\|\s*s_vkeg\.reuse_mode\)\s*requested\s*=\s*0',
       r'if\s*\(requested\s*==\s*VK_EG_DUAL_MERGE\)', r'if\s*\(vk_eg_build_pipeline\(k_edge_dual_spv,',
       r's_vkeg\.dual_mode\s*=\s*VK_EG_DUAL_MERGE', r'return 1',
       r'if\s*\(!vk_eg_select_pipeline\(want_planes\)\)\s*return 0', r's_vkeg\.dual_mode\s*=\s*VK_EG_DUAL_CHECK'])
has('vk_eng_draw hands the pending jobs to the draw body (take = npend)', body(bk, 'vk_eng_draw') or '', r's_vkeg\.take\s*=\s*s_vkeg\.npend', 1)
has('vk_eng_draw_vertices_ib hands the pending jobs to the draw body (PS3_EDGE_IDX_GPU: a resident index list draws an item)',
    body(bk, 'vk_eng_draw_vertices_ib') or '', r's_vkeg\.take\s*=\s*s_vkeg\.npend', 1)
order('vk_eng_draw_vertices_ib: the jobs are taken before the draw body and counted dropped when it did not record', body(bk, 'vk_eng_draw_vertices_ib'),
      [r's_vkeg\.take\s*=\s*s_vkeg\.npend', r's_vkeg\.npend\s*=\s*0', r'vk_eng_draw_ex\(', r's_vkeg\.dropped\s*\+=\s*s_vkeg\.take'],
      absent=[r'vk_eg_drop_pending\(\)'])
for dropping in ('vk_eng_draw_vbuf', 'vk_eng_draw_vbuf_ib'):
    order(dropping + ': a draw from resident vertexes still drops the pending jobs', body(bk, dropping), [r'vk_eg_drop_pending\(\)'])
order('vk_fif_advance: the slot\'s fence waited for, its constant windows completed, the batch completed, then vk_eg_frame and vk_cg_frame', body(bk, 'vk_fif_advance'),
      [r's_fif_cur\s*=\s*in', r'pvkWaitForFences', r'vk_cg_complete\(\)', r'vk_batch_completed\(\)', r'vk_eg_frame\(\)', r'vk_cg_frame\(\)'])

# --- vk_edge_gpu.inc: the gate no longer names the recorder; the slot's recording
order('vk_eng_edge_jobs: no recording-worker gate', body(inc, 'vk_eng_edge_jobs'),
      [r's_vkeg\.on', r'vk_batch_on\(\)', r'vk_batch_shadow\(\)'], absent=[r's_tq\.'])
order('vk_eg_arena_gone: the current slot\'s binding-3 buffer forgotten', body(inc, 'vk_eg_arena_gone'),
      [r's_vkeg\.s\[s_fif_cur\]\.arena\s*=\s*VK_NULL_HANDLE'])
order('vk_eg_append: the current slot\'s jobs and groups, counters bumped after the bounds check', body(inc, 'vk_eg_append'),
      [r'vk_eg_slot\*\s*S\s*=\s*&s_vkeg\.s\[s_fif_cur\]', r'varena\.size', r'S->nj\+\+'])
order('vk_eg_pre: counters cleared first, binding 3 rewritten when the arena changed, raw entry points, one command buffer', body(inc, 'vk_eg_pre'),
      [r'S->nj\s*=\s*S->ng\s*=\s*0', r'S->arena\s*!=\s*s_batch\.varena\.buf', r'pvkUpdateDescriptorSets', r'S->arena\s*=\s*s_batch\.varena\.buf',
       r'\(pvkResetCommandBuffer\)\(S->cb', r'\(pvkBeginCommandBuffer\)\(S->cb', r'\(pvkCmdBindPipeline\)\(S->cb', r'\(pvkCmdBindDescriptorSets\)\(S->cb',
       r'\(pvkCmdPushConstants\)\(S->cb', r'\(pvkCmdDispatch\)\(S->cb', r'\(pvkCmdPipelineBarrier\)\(S->cb', r'\(pvkEndCommandBuffer\)\(S->cb', r'return S->cb'])
order('vk_eg_frame: the table\'s frame', body(inc, 'vk_eg_frame'), [r'spu_egpu_frame\(\)'])

# --- the recorder: the dispatch is a ring record, the present record carries the Edge command buffer, and the BT layer leaves
#     edge_jobs unset (the producer cannot judge the worker's arena)
has('TQ_FNS names vkCmdDispatch', rec, r'X\(vkCmdDispatch\)', 1)
has('TQ_DISPATCH exists in the record kinds and in the executor', rec, r'case\s+TQ_DISPATCH:\s*\{[^}]*rvkCmdDispatch\(cb,\s*r->a,\s*r->b,\s*r->c\)', 1)
has('the dispatch thunk records TQ_DISPATCH (and calls the driver only when no record is possible)', rec,
    r'tq_vkCmdDispatch\([^)]*\)\s*\{\s*u8\*\s*p\s*=\s*tq_alloc\(TQ_DISPATCH,\s*sizeof\(tq_draw\),\s*cb\);\s*if\s*\(!p\)\s*\{\s*rvkCmdDispatch\(cb,\s*x,\s*y,\s*z\);\s*return;\s*\}', 1)
has('tq_present_rec carries the Edge command buffer', rec, r'typedef struct \{[^}]*VkCommandBuffer eg;\s*\}\s*tq_present_rec', 1)
has('tq_present_rec carries the constant-window command buffer', rec, r'typedef struct \{[^}]*VkCommandBuffer cg;\s*VkCommandBuffer eg;\s*\}\s*tq_present_rec', 1)
has('PS3RECOMP_VK_BT keeps edge_jobs unset', be, r's_bt_be\.edge_jobs\s*=\s*NULL', 1)
has('vk_tq_sync reads s_tq_nodrain with an atomic load (the producer stores it while the worker runs)', rec, r'__atomic_load_n\(&s_tq_nodrain,\s*__ATOMIC_RELAXED\)', 1)

# --- vk_const_gpu.inc: the dispatch's command buffer, the barrier, the lifetime of a slot's list
order('vk_cg_pre: the pending windows become the submitted list, binding 1 rewritten when the arena changed, raw entry points, one command buffer',
      body(cgi, 'vk_cg_pre'),
      [r'rcg_host_submit\(', r'window->usage\s*&\s*VK_BUFFER_USAGE_STORAGE_BUFFER_BIT', r'S->window_buffer\s*!=\s*window->buf', r'pvkUpdateDescriptorSets',
       r'S->window_buffer\s*=\s*window->buf',
       r'\(pvkResetCommandBuffer\)\(S->cb', r'\(pvkBeginCommandBuffer\)\(S->cb', r'\(pvkCmdBindPipeline\)\(S->cb', r'\(pvkCmdBindDescriptorSets\)\(S->cb',
       r'rcg_fill_push_constants', r'vk_cg_record_dispatch\(S->cb,\s*fill,', r'\(pvkCmdPipelineBarrier\)\(S->cb,\s*VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,\s*VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT',
       r'rcg_push_constants', r'vk_cg_record_dispatch\(S->cb,\s*push,',
       r'VK_PIPELINE_STAGE_VERTEX_SHADER_BIT', r'VK_ACCESS_UNIFORM_READ_BIT',
       r'VK_ACCESS_SHADER_WRITE_BIT', r'\(pvkCmdPipelineBarrier\)\(S->cb,\s*VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT', r'\(pvkEndCommandBuffer\)\(S->cb',
       r'__atomic_store_n\(&S->dispatches_in_cb', r's_vkcg\.cbs_recorded\+\+', r's_vkcg\.dispatches_recorded\s*\+=', r'return S->cb',
       r'failed:\s*\{\s*const int replayed\s*=\s*vk_cg_replay_on_cpu\(list\);\s*if\s*\(!replayed\)\s*\{\s*rcg_host_drop_submitted\(&s_vkcg\.host,\s*slot\);\s*vk_cg_forget_windows\(\)'],
      absent=[r'[^(]pvkCmd(Bind|Dispatch|Push)'])
order('vk_cg_pre: the verify-mode poison is a GPU fill, and the CPU never writes the window buffer', body(cgi, 'vk_cg_pre'),
      [r'RCG_MODE_VERIFY', r'rcg_fill_push_constants'], absent=[r'memset', r'memcpy'])
order('vk_cg_record_dispatch: raw entry points, push constants then the dispatch', body(cgi, 'vk_cg_record_dispatch'),
      [r'\(pvkCmdPushConstants\)\(cb', r'\(pvkCmdDispatch\)\(cb'], absent=[r'[^(]pvkCmd'])
order('vk_cg_complete: the current slot\'s list is completed', body(cgi, 'vk_cg_complete'), [r'rcg_host_complete\(&s_vkcg\.host,\s*s_fif_cur'])
order('vk_cg_arena_gone: the slot\'s binding-1 buffer forgotten, its windows dropped, the reusable windows forgotten, then its window buffer destroyed',
      body(cgi, 'vk_cg_arena_gone'),
      [r'if\s*\(!s_vkcg\.on\)\s*return', r's_vkcg\.s\[s_fif_cur\]\.window_buffer\s*=\s*VK_NULL_HANDLE', r'rcg_host_drop_pending\(&s_vkcg\.host,\s*s_fif_cur\)',
       r'rcg_host_drop_submitted\(&s_vkcg\.host,\s*s_fif_cur\)', r'vk_cg_forget_windows\(\)', r'vk_destroy_buffer\(&s_batch\.cgarena\)'])
has('vk_cg_serve_window files the window with the current frame slot\'s list', cgi, r'rcg_host_serve\(host,\s*s_fif_cur,\s*&w\)', 1)
order('vk_cg_serve_window: inert when the mode is off; the fast-draw verify, missing rows, a missing window buffer and a bound range past the capped buffer are copies; the diagnostic before the record',
      body(cgi, 'vk_cg_serve_window'),
      [r'if\s*\(!s_vkcg\.on\)\s*return 0', r's_fdb\.verify', r'!s_e2\.vs_rows', r'!s_batch\.cgarena\.buf',
       r's_e2\.vs_bytes\s*>\s*s_batch\.cgarena\.size\s*-\s*base\)\s*\{\s*host->count\.fallbacks\[RCG_BAD_WINDOW\]\+\+',
       r'if\s*\(s_vkcg\.diag\)\s*return vk_cg_diag_serve\(&w\)', r'rcg_host_serve'])
order('vk_cg_make_window_buffer: the buffer is the arena\'s size capped by PS3_VK_CONST_GPU_WINDOW_MB', body(cgi, 'vk_cg_make_window_buffer'),
      [r'arena_size\s*<\s*s_vkcg\.window_cap_bytes\s*\?\s*arena_size\s*:\s*s_vkcg\.window_cap_bytes'])
has('the window buffer cap is read from the environment once, by the init', cgi, r'"PS3_VK_CONST_GPU_WINDOW_MB"', 1)
order('vk_cg_active: the mode is on only after a successful init', body(cgi, 'vk_cg_active'), [r'return s_vkcg\.on'])

# --- shadow instancing: in const-gpu mode the packed rows come from the engine's file, never from the arena's window
order('vk_shadow_join: a group whose first draw reads the window buffer packs its rows into the arena and binds a set naming the arena', body(shadow, 'vk_shadow_join'),
      [r'shadow_group\.vs_gpu', r'instanced_set\s*=\s*vk_cg_batch_set\(0\)', r'shadow_group\.instanced_set\s*=\s*instanced_set'])
order('vk_shadow_join: while the mode is active the first draw\'s rows come from the group\'s copy and the later draws\' from the engine\'s file', body(shadow, 'vk_shadow_join'),
      [r'vk_cg_active\(\)\)\s*memcpy\([^;]*shadow_group\.first_rows', r'vk_cg_active\(\)\)\s*vk_shadow_engine_rows_copy\(joined_rows,\s*layout\)'])
order('vk_shadow_engine_row: a ranged bind reads a row at or past the tail offset from the tail, bounded by its length, and the others from the 512 rows of the file',
      body(shadow, 'vk_shadow_engine_row'),
      [r'!s_e2\.vs_ranged\)\s*return s_batch\.shadow\s*\+\s*byte', r'byte\s*>=\s*s_e2\.vs_tail_off', r'into_tail\s*\+\s*16u\s*<=\s*s_e2\.vs_tail_bytes\s*\?\s*s_e2\.vs_tail\s*\+\s*into_tail',
       r'byte\s*\+\s*16u\s*<=\s*RSX_CONSTANT_ROWS\s*\*\s*16u\s*\?\s*s_e2\.vs_rows\s*\+\s*byte'])
order('vk_shadow_flush_group: the instanced draw binds the group\'s instanced set, the restore the first draw\'s own', body(shadow, 'vk_shadow_flush_group'),
      [r'&shadow_group\.instanced_set', r'&shadow_group\.set'])
order('vk_shadow_draw: the first draw\'s rows are copied from the engine\'s file when the group starts', body(shadow, 'vk_shadow_draw'),
      [r'vk_cg_active\(\)', r'vk_shadow_prepare\(p\)', r'vk_shadow_engine_rows_copy\(shadow_group\.first_rows,\s*&variants->layout\)',
       r'shadow_group\.set\s*=\s*set;\s*shadow_group\.instanced_set\s*=\s*set;\s*shadow_group\.vs_gpu\s*=\s*vs_gpu'])

print('GLUE_CHECK_OK' if not failed else f'GLUE_CHECK_FAIL {failed}')
sys.exit(1 if failed else 0)
