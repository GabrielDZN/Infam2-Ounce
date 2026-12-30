"""Multi-draw (PS3_VK_MDI): the grouping model, the SPIR-V rewriter, and the rewritten shaders on every Vulkan device."""
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
VIDEO = TESTS.parent
DEV_IMAGE = "local/autorun-switch-dev-safe:2026.10.01"
SOURCES_THAT_DECLARE_VARIANT_INPUT = ["rsx_vulkan_backend.c", "vk_pipe_async.inc", "vk_shadow_instances.inc", "vk_mdi_resources.inc"]
NO_VULKAN_DEVICE_EXIT = 3
MODEL_SEEDS = "200"


def compile_test(source, output, *extra):
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable", "-pthread",
                    *extra, str(TESTS / source), "-o", str(output)], check=True)


def docker_has_dev_image():
    if not shutil.which("docker"):
        return False
    probe = subprocess.run(["docker", "image", "inspect", DEV_IMAGE], capture_output=True)
    return probe.returncode == 0


def run_in_dev_image(work, script, readonly_source=None):
    command = ["docker", "run", "--rm", "--memory=1g", "--network", "none", "--user", f"{os.getuid()}:{os.getgid()}",
               "-v", f"{work}:/output"]
    if readonly_source:
        command += ["-v", f"{readonly_source}:/source:ro"]
    return subprocess.run(command + [DEV_IMAGE, "sh", "-ec", script], capture_output=True, text=True)


def extract_braced(text, start_marker):
    """The text from start_marker through the brace that closes the first block after it."""
    start = text.index(start_marker)
    depth, index = 0, text.index("{", start)
    while True:
        depth += {"{": 1, "}": -1}.get(text[index], 0)
        if depth == 0:
            return text[start:index + 1]
        index += 1


def extract_variant_input_definitions(backend):
    end = backend.index("} vk_ev_in;") + len("} vk_ev_in;")
    return backend[backend.rfind("typedef struct", 0, end):end], extract_braced(backend, "static void vk_ev_from(")


UNINITIALISED_VARIANT_INPUT_HARNESS = """
#include <stddef.h>
#include <string.h>
typedef unsigned int u32;
typedef void *VkShaderModule;
typedef void *VkPipelineLayout;
#define VK_NULL_HANDLE ((void *)0)
typedef struct { int unused; } rsx_be_render_state;
typedef struct { VkShaderModule vs, fs, fs_neg; rsx_be_render_state rs; u32 nslots, stride, rt_count, sblend, fbf_in; } vk_eng_pipe;
%(input_type)s
%(from_function)s
int main(void)
{
    vk_eng_pipe pipe;
    memset(&pipe, 0x11, sizeof pipe);
    vk_ev_in in;
    memset(&in, 0xAA, sizeof in);
    vk_ev_from(&pipe, 3, 0, 0, &in);
    volatile VkPipelineLayout layout = in.layout;
    return layout != VK_NULL_HANDLE;
}
"""


CONST_GPU_SETUP_HARNESS = """
#include <stdio.h>
static int s_mdi_features_ok, const_gpu_is_active, environment_reads, log_lines;
static int vk_cg_active(void) { return const_gpu_is_active; }
static void vk_mdi_read_environment(void) { environment_reads++; }
#define VK_LOG(...) (log_lines++)
@FUNCTION@
int main(void)
{
    static const struct { int features, const_gpu, expected_features, expected_reads, expected_log_lines; } cases[] = {
        { 0, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0 }, { 1, 0, 1, 1, 0 }, { 1, 1, 0, 0, 1 },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof *cases; c++) {
        s_mdi_features_ok = cases[c].features;
        const_gpu_is_active = cases[c].const_gpu;
        environment_reads = log_lines = 0;
        vk_mdi_setup_after_const_gpu();
        if (s_mdi_features_ok != cases[c].expected_features || environment_reads != cases[c].expected_reads ||
            log_lines != cases[c].expected_log_lines) {
            fprintf(stderr, "case %u: features %d, environment reads %d, log lines %d\\n", c, s_mdi_features_ok, environment_reads, log_lines);
            return 1;
        }
    }
    return 0;
}
"""


def build_and_run_variant_input_harness(work, name, input_type, from_function):
    source = work / f"{name}.c"
    source.write_text(UNINITIALISED_VARIANT_INPUT_HARNESS % {"input_type": input_type, "from_function": from_function})
    build = subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror=maybe-uninitialized", str(source), "-o", str(work / name)],
                           capture_output=True, text=True)
    if build.returncode:
        return build
    return subprocess.run([str(work / name)], capture_output=True, text=True)


class MultiDraw(unittest.TestCase):
    def test_variant_input_layout_is_always_initialised(self):
        for name in SOURCES_THAT_DECLARE_VARIANT_INPUT:
            text = (VIDEO / name).read_text()
            self.assertIsNone(re.search(r"\bvk_ev_in\s+\w+\s*;", text), f"{name} declares a vk_ev_in without an initialiser")
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        input_type, from_function = extract_variant_input_definitions(backend)
        self.assertIn("in->layout = VK_NULL_HANDLE;", from_function)
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            fixed = build_and_run_variant_input_harness(work, "fixed", input_type, from_function)
            self.assertEqual(fixed.returncode, 0, fixed.stdout + fixed.stderr)
            unfixed_function = from_function.replace("in->layout = VK_NULL_HANDLE;", "")
            unfixed = build_and_run_variant_input_harness(work, "unfixed", input_type, unfixed_function)
            self.assertNotEqual(unfixed.returncode, 0, "the harness cannot tell a missing layout assignment from a present one")

    def test_variant_pipelines_never_build_on_the_recording_thread(self):
        resources = (VIDEO / "vk_mdi_resources.inc").read_text()
        poll = extract_braced(resources, "static enum vk_mdi_reason vk_mdi_variant_poll(")
        for forbidden in ("vk_mdi_build_modules", "mdi_rewrite_spirv", "vkCreateShaderModule", "vk_eng_variant_build", "vk_mdi_worker_build"):
            self.assertNotIn(forbidden, poll, f"vk_mdi_variant_poll runs on the recording thread and must not call {forbidden}")
        self.assertIn("vk_pa_request_mdi", poll)
        self.assertIsNone(re.search(r"vk_eng_variant_build\([^;]*,\s*0\s*\)", resources), "a variant is built with background 0")
        pipe_async = (VIDEO / "vk_pipe_async.inc").read_text()
        self.assertIn("vk_pa_request_mdi", pipe_async)
        self.assertIn("vk_mdi_job_request", extract_braced(pipe_async, "static int vk_pa_request_mdi("))

    def test_a_multi_draw_build_never_takes_the_programs_own_job(self):
        pipe_async = (VIDEO / "vk_pipe_async.inc").read_text()
        resources = (VIDEO / "vk_mdi_resources.inc").read_text()
        for plain_path in ("static void vk_pa_run(", "static int vk_pa_request_mdi(", "static void vk_pa_enqueue_locked("):
            body = extract_braced(pipe_async, plain_path)
            self.assertNotIn("vk_mdi_worker_build", body, f"{plain_path} is the plain variants' path")
            self.assertNotIn("pa_mdi", body)
        for mdi_path in ("static void vk_mdi_job_run(", "static int vk_mdi_job_request(", "static void vk_mdi_job_forget("):
            body = extract_braced(resources, mdi_path)
            for plain_state in ("pa_job", "pa_want", "pa_done"):
                self.assertNotIn(plain_state, body, f"{mdi_path} must not use the program's {plain_state}")
        self.assertNotIn("VK_PA_MDI_BITS", pipe_async)
        worker = extract_braced(pipe_async, "static void* vk_pa_worker(")
        self.assertLess(worker.index("vk_pa_run(P, spv, log, sizeof log, 1)"), worker.index("vk_mdi_job_take_locked()"))
        self.assertLess(worker.index("vk_mdi_job_take_locked()"), worker.index("s_pw.next < s_pw.npw"))
        self.assertIn("vk_mdi_job_run(", worker)

    def test_a_release_waits_for_a_multi_draw_build_in_flight(self):
        pipe_async = (VIDEO / "vk_pipe_async.inc").read_text()
        resources = (VIDEO / "vk_mdi_resources.inc").read_text()
        self.assertIn("vk_mdi_job_forget(P->mdi)", extract_braced(pipe_async, "static void vk_pa_forget("))
        release = extract_braced(resources, "static void vk_mdi_release(")
        self.assertLess(release.index("vk_mdi_job_forget(variants)"), release.index("pvkDestroyPipeline"))
        forget = extract_braced(resources, "static void vk_mdi_job_forget(")
        self.assertIn("vk_pa_yield()", forget)

    def test_block_is_written_through_the_arena_the_group_opened_on(self):
        groups = (VIDEO / "vk_mdi_groups.inc").read_text()
        record = extract_braced(groups, "static enum vk_mdi_reason vk_mdi_record_multi(")
        write = record.index("vk_mdi_write_block(")
        for arena_still_the_groups in ("s_batch.uarena.buf != mdi_group.uniforms", "(u8 *)s_batch.uarena.ptr != mdi_group.uniform_pointer"):
            self.assertLess(record.index(arena_still_the_groups), write)
        self.assertIn("vk_mdi_write_block(mdi_group.uniform_pointer + at", record)
        self.assertNotIn("(u8 *)s_batch.uarena.ptr +", record)
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        self.assertIn("reservation_end", extract_braced(backend, "static int vk_eng_cwin("))

    def test_backend_wiring(self):
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        self.assertRegex(backend, r"#define pvkCmdDrawIndexedIndirect\(\.\.\.\)\s+\(VK_ORDER_SHADOW\(\)")
        self.assertRegex(backend, r'getenv\("PS3_VK_MDI"\)')
        self.assertRegex(backend, r"on = value && value\[0\] == '1' && !value\[1\];")
        self.assertIn('#include "vk_mdi_groups.inc"', backend)
        self.assertIn('#include "vk_mdi_resources.inc"', backend)
        self.assertEqual(len(re.findall(r"vk_mdi_join\(", backend)), 2)
        self.assertEqual(len(re.findall(r"vk_mdi_draw\(", backend)), 2)
        recorder = (VIDEO / "vk_threaded_rec.h").read_text()
        self.assertIn("X(vkCmdDrawIndexedIndirect)", recorder)

    def test_grouping_model_with_random_breaks(self):
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "model"
            compile_test("test_mdi_model.c", binary, "-fsanitize=address,undefined", "-lm")
            result = subprocess.run([str(binary), MODEL_SEEDS], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("MDI_MODEL_OK", result.stdout)

    def test_rewriter_output_is_valid_spirv(self):
        if not docker_has_dev_image():
            self.skipTest("requires docker and the dev image for spirv-val")
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            binary = work / "rewriter"
            compile_test("test_mdi_spirv.c", binary, "-fsanitize=address,undefined")
            ran = subprocess.run([str(binary), str(work)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            validated = run_in_dev_image(
                work, "for f in vs_slot vs_plain_fs ps_slot; do spirv-val --target-env vulkan1.0 /output/$f.spv; done")
            self.assertEqual(validated.returncode, 0, validated.stderr)

    def test_rewriter_on_real_engine_shader_modules(self):
        corpus = os.environ.get("MDI_SPIRV_CORPUS")
        if not corpus or not Path(corpus).is_dir():
            self.skipTest("set MDI_SPIRV_CORPUS to a directory of the engine's cached .spv modules")
        if not docker_has_dev_image():
            self.skipTest("requires docker and the dev image for spirv-val")
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            binary = work / "corpus"
            compile_test("test_mdi_corpus.c", binary, "-fsanitize=address,undefined")
            (work / "out").mkdir()
            ran = subprocess.run([str(binary), corpus, str(work / "out")], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertRegex(ran.stdout, r"vertex: ok=[1-9]\d* no_block=\d+ bad_module=0 bad_block=0 bad_access=0 builtin=0")
            self.assertRegex(ran.stdout, r"fragment: ok=[1-9]\d* no_block=\d+ bad_module=0 bad_block=0 bad_access=0 builtin=0")
            validated = run_in_dev_image(
                work / "out", 'for f in /output/*.spv; do spirv-val --target-env vulkan1.0 "$f" || exit 1; done')
            self.assertEqual(validated.returncode, 0, validated.stderr)

    def test_test_shaders_match_their_sources(self):
        if not docker_has_dev_image():
            self.skipTest("requires docker and the dev image for glslangValidator")
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            regenerated = work / "regenerated.h"
            subprocess.run(["python3", "-I", str(TESTS / "make_mdi_test_spv.py"), str(work), str(regenerated)], check=True)
            self.assertEqual(regenerated.read_text(), (TESTS / "mdi_test_spv.h").read_text())

    def test_constant_rows_test_shader_is_the_test_shader_with_its_dynamic_row_made_constant(self):
        with tempfile.TemporaryDirectory() as temp:
            regenerated = Path(temp) / "regenerated.h"
            subprocess.run(["python3", "-I", str(TESTS / "make_mdi_constant_rows_spv.py"), str(regenerated)], check=True)
            self.assertEqual(regenerated.read_text(), (TESTS / "mdi_test_constant_rows_spv.h").read_text())

    def test_the_settings_are_read_once_at_device_setup_by_no_draw_path_and_the_shadow_switch_defaults_off(self):
        groups = (VIDEO / "vk_mdi_groups.inc").read_text()
        self.assertEqual(groups.count('getenv("PS3_VK_MDI_SHADOW")'), 1)
        read = extract_braced(groups, "static void vk_mdi_read_environment(")
        self.assertIn("s_mdi.takes_shadow_draws = shadow_text && shadow_text[0] == '1' && !shadow_text[1];", read)
        self.assertEqual(groups.count("getenv("), read.count("getenv("), "an environment variable is read outside vk_mdi_read_environment")
        self.assertEqual(groups.count("vk_mdi_read_environment("), 1, "this file defines it and calls it nowhere")
        self.assertNotIn("cap_read", groups)
        owns = extract_braced(groups, "static int vk_mdi_shadow_owns_draw(")
        self.assertIn("!s_mdi.takes_shadow_draws &&", owns)
        for draw_path in ("static int vk_mdi_draw(", "static int vk_mdi_join("):
            self.assertNotIn("vk_mdi_read_environment", extract_braced(groups, draw_path))
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        self.assertEqual(backend.count("vk_mdi_read_environment("), 1)
        setup = extract_braced(backend, "static void vk_mdi_setup_after_const_gpu(")
        self.assertIn("vk_mdi_read_environment()", setup)
        init = extract_braced(backend, "static int vk_init_all(")
        self.assertLess(init.index("vk_cg_init();"), init.index("vk_mdi_setup_after_const_gpu();"))

    def test_multi_draw_gives_way_to_const_gpu_with_one_log_line_and_reads_its_settings_only_when_on(self):
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        function = extract_braced(backend, "static void vk_mdi_setup_after_const_gpu(")
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            outcomes = {}
            for name, text in (("production", function),
                               ("never_gives_way", function.replace("s_mdi_features_ok = 0;", "")),
                               ("reads_when_const_gpu_is_on", function.replace("        return;\n    }\n    vk_mdi_read_environment();", "    }\n    vk_mdi_read_environment();"))):
                source = work / f"{name}.c"
                source.write_text(CONST_GPU_SETUP_HARNESS.replace("@FUNCTION@", text))
                built = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(work / name)], capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stderr)
                outcomes[name] = subprocess.run([str(work / name)], capture_output=True, text=True)
            self.assertEqual(outcomes["production"].returncode, 0, outcomes["production"].stderr)
            for mutant in ("never_gives_way", "reads_when_const_gpu_is_on"):
                self.assertNotEqual(outcomes[mutant].returncode, 0, f"the harness cannot tell the {mutant} mutant from the production function")

    def test_multi_draw_takes_no_draw_whose_vertex_constants_come_from_the_gpu_window(self):
        backend = (VIDEO / "rsx_vulkan_backend.c").read_text()
        self.assertRegex(backend, r"const int mdi_candidate=[^;]*&& !vs_gpu;")
        self.assertRegex(backend, r"const int mdi_fast=[^;]*&& !vs_gpu;")
        self.assertRegex(backend, r"vk_mdi_join\(P,pipe,set,")
        self.assertRegex(backend, r"vk_mdi_join\(p,s_fdt\.pipe,set,")
        self.assertRegex(backend, r"vk_mdi_draw\(mdi_fast,p,s_fdt\.topology-1u,s_fdt\.pipe,set,")
        self.assertEqual(len(re.findall(r"vk_shadow_draw\([^;]*,ps_dyn,vs_gpu\);", backend)), 2)

    def test_the_default_path_counts_nothing(self):
        groups = (VIDEO / "vk_mdi_groups.inc").read_text()
        draw = extract_braced(groups, "static int vk_mdi_draw(")
        self.assertRegex(draw, r"if \(!eligible\) \{\s*if \(vk_mdi_on\(\)\) \{[^}]*\}\s*return 0;\s*\}")
        before_the_first_exit = draw[:draw.index("return 0;")]
        self.assertEqual(before_the_first_exit.count("++s_mdi.stats"), 2)

    def test_multi_draw_images_match_plain_draws_on_every_device(self):
        if not shutil.which("vulkaninfo"):
            self.skipTest("requires a Vulkan loader")
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "gpu"
            build = subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", str(TESTS / "test_mdi_gpu_vk.c"), "-o", str(binary), "-lvulkan"],
                                   capture_output=True, text=True)
            if build.returncode:
                self.skipTest("requires the Vulkan headers and loader: " + build.stderr[:200])
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            if result.returncode == NO_VULKAN_DEVICE_EXIT:
                self.skipTest("no Vulkan device with multiDrawIndirect and drawIndirectFirstInstance")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("MDI_GPU_OK", result.stdout)

    def test_production_grouping_and_resources_record_identical_images_on_every_device(self):
        if not shutil.which("vulkaninfo"):
            self.skipTest("requires a Vulkan loader")
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "replay"
            build = subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable",
                                    str(TESTS / "test_mdi_replay_vk.c"), "-o", str(binary), "-lvulkan"], capture_output=True, text=True)
            if build.returncode:
                self.skipTest("requires the Vulkan headers and loader: " + build.stderr[:200])
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            if result.returncode == NO_VULKAN_DEVICE_EXIT:
                self.skipTest("no Vulkan device with multiDrawIndirect and drawIndirectFirstInstance")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("MDI_REPLAY_OK", result.stdout)


if __name__ == "__main__":
    unittest.main()
