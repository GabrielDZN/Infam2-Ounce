"""Mutation check for the production multi-draw code: each mutation is applied to a scratch copy of the video sources, the model and
replay tests are rebuilt against the copy, and at least one of them must fail. A mutation that survives is an error unless it is
listed as equivalent with the reason. Usage: mutation_check_mdi.py [model|replay|both]. Exit 0 when every outcome is as expected."""
import pathlib, shutil, subprocess, sys, tempfile

VIDEO = pathlib.Path(__file__).resolve().parent.parent
MEMORY_CAPPED = ["systemd-run", "--user", "--scope", "-q", "-p", "MemoryMax=4G"]
GROUPS, RESOURCES = "vk_mdi_groups.inc", "vk_mdi_resources.inc"
MODEL_SEEDS = "20"
TEST_TIMEOUT_SECONDS = 300
COPIED_TEST_FILES = ("test_mdi_model.c", "test_mdi_replay_vk.c", "mdi_test_vk.h", "mdi_test_spv.h", "mdi_test_constant_rows_spv.h")
EQUIVALENT_PIPELINE_CHECK = ("a different pipeline needs a pipeline bind first, and that bind flushes the group before the join runs")

MUTATIONS = [
    ("arena pointer change not detected before the flush", GROUPS,
     "(u8 *)s_batch.uarena.ptr != mdi_group.uniform_pointer ||\n        ", "", None),
    ("blocks sized for the cap, not the draws held", GROUPS,
     "const VkDeviceSize bytes = vk_mdi_block_bytes(count);", "const VkDeviceSize bytes = vk_mdi_block_bytes(mdi_group.capacity);", None),
    ("block cursor not advanced", GROUPS, "    s_batch.ucur = at + bytes;\n", "", None),
    ("replayed draws never rebind their windows", GROUPS,
     "if (windows[0] != bound[0] || windows[1] != bound[1]) {", "if (0) {", None),
    ("replayed draws drop their first index", GROUPS,
     "(pvkCmdDrawIndexed)(cmd, draws[i].index_count, 1, draws[i].first_index, draws[i].vertex_offset, 0);",
     "(pvkCmdDrawIndexed)(cmd, draws[i].index_count, 1, 0, draws[i].vertex_offset, 0);", None),
    ("minimum group size ignored", GROUPS, "if (count >= s_mdi.min_group) {", "if (count >= 2) {", None),
    ("set handle may differ within a group", GROUPS, "    if (set != mdi_group.set) {", "    if (0) {", None),
    ("pipeline may differ within a group", GROUPS,
     "if (program != mdi_group.program || pipe != mdi_group.original) return vk_mdi_refuse(VK_MDI_R_BREAK_PIPELINE);", "",
     EQUIVALENT_PIPELINE_CHECK),
    ("every eligible draw is deferred", GROUPS,
     "const int deferrable = (repeats && program->mdi_retry_epoch != s_mdi.epoch) || program->mdi_hint >= VK_MDI_HINT_DEFERS;",
     "const int deferrable = 1;", None),
    ("no prediction from a repeat", GROUPS,
     "const int deferrable = (repeats && program->mdi_retry_epoch != s_mdi.epoch) || program->mdi_hint >= VK_MDI_HINT_DEFERS;",
     "const int deferrable = program->mdi_hint >= VK_MDI_HINT_DEFERS;", None),
    ("negative vertex offsets allowed", GROUPS, "if (first_vertex < 0 || first_vertex > INT32_MAX)", "if (first_vertex > INT32_MAX)", None),
    ("fixed pixel window not enforced", GROUPS,
     "if (mdi_group.fs_mode == VK_MDI_FS_FIXED_WINDOW && ps != mdi_group.first_ps_window)", "if (0)", None),
    ("pipeline not restored after the group", GROUPS,
     "if (replaced != VK_SHADOW_PIPELINE_REPLACED)\n        (pvkCmdBindPipeline)(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mdi_group.original);", "", None),
    ("a held group is not recorded before the next draw decides its binds", GROUPS,
     "static void vk_mdi_settle_group_before_binds(void)\n{\n    if (!vk_mdi_flush_hook) return;",
     "static void vk_mdi_settle_group_before_binds(void)\n{\n    return;", None),
    ("a replayed group leaves the memo of descriptor offsets stale", GROUPS,
     "    s_ecs.descriptor_offsets[0] = bound[0];\n    s_ecs.descriptor_offsets[1] = bound[1];\n", "", None),
    ("pending variant treated as ready", RESOURCES, "return VK_MDI_R_VARIANT_PENDING;", "return VK_MDI_OK;", None),
    ("a pending shadow group is not recorded before a multi-draw group opens", GROUPS,
     "    if (vk_shadow_pending_count) {\n        vk_mdi_flush_cause = VK_MDI_CAUSE_NEXT_DRAW;",
     "    if (vk_mdi_flush_hook) {\n        vk_mdi_flush_cause = VK_MDI_CAUSE_NEXT_DRAW;", None),
    ("groups held on the engine thread while the worker records", GROUPS, "    if (s_bt_on && !t_tq_worker) return 0;\n", "", None),
    ("a program without SPIR-V is refused for good", GROUPS, " && !vk_mdi_spirv_retry_due(program->mdi)) {", ") {", None),
    ("a program without SPIR-V is never looked at again", RESOURCES,
     "    if (__atomic_load_n(&variants->modules, __ATOMIC_ACQUIRE) < 0 && vk_mdi_spirv_retry_due(variants))\n        vk_mdi_spirv_retry(variants, program);\n",
     "", None),
    ("the looks for SPIR-V are not bounded", GROUPS, "variants->spirv_attempts < VK_MDI_SPIRV_ATTEMPTS &&", "", None),
    ("the stats line zeroes the worker counters instead of taking back what it printed", GROUPS,
     "    __atomic_fetch_sub(&s_mdi.worker_stats.variant_builds, variant_builds, __ATOMIC_RELAXED);\n"
     "    __atomic_fetch_sub(&s_mdi.worker_stats.variant_failures, variant_failures, __ATOMIC_RELAXED);\n",
     "    memset(&s_mdi.worker_stats, 0, sizeof s_mdi.worker_stats);\n", None),
    ("a release does not wait for the build in flight", RESOURCES, "        if (state == VK_MDI_JOB_IDLE) return;\n", "        return;\n", None),
    ("a release leaves the pairs not yet started to the worker", RESOURCES,
     "        variants->job_want = __atomic_load_n(&variants->built, __ATOMIC_ACQUIRE);\n", "", None),
    ("the shadow switch is ignored", GROUPS,
     "return !s_mdi.takes_shadow_draws && vk_mdi_instancer_could_take_draw(program);", "return vk_mdi_instancer_could_take_draw(program);", None),
    ("the instancer keeps no shadow draw", GROUPS,
     "return !s_mdi.takes_shadow_draws && vk_mdi_instancer_could_take_draw(program);", "return 0;", None),
    ("a cap above the largest safe group is reset instead of clamped", GROUPS,
     "        cap = VK_MDI_CAP_MAX;\n    } else if", "        cap = VK_MDI_CAP_DEFAULT;\n    } else if", None),
    ("the device's draw count limit is not applied", GROUPS, "        if (!reason) reason = vk_mdi_fit_capacity_to_device();\n", "", None),
    ("shadow draws in groups are not counted", GROUPS,
     "    if (mdi_group.in_shadow_pass) s_mdi.stats.shadow_draws_in_groups += count;\n", "", None),
    ("the instancer-owned exit is not counted", GROUPS, "        ++s_mdi.stats.shadow_owned;\n", "", None),
    ("the not-deferrable exit is not counted", GROUPS, "        ++s_mdi.stats.not_deferrable;\n", "", None),
    ("the joins are not counted", GROUPS, "    ++s_mdi.stats.joined;\n", "", None),
    ("the ineligible exit is counted with the multi-draw path off", GROUPS,
     "if (vk_mdi_on()) { ++s_mdi.stats.considered; ++s_mdi.stats.not_eligible; }", "{ ++s_mdi.stats.considered; ++s_mdi.stats.not_eligible; }", None),
]


def build(work, name, extra):
    binary = work / name
    command = ["cc", "-std=gnu11", "-O1", "-g", "-w", "-pthread", str(work / "tests" / f"{name}.c"), "-o", str(binary)] + extra
    return subprocess.run(command, capture_output=True, text=True), binary


def run_tests(work, which):
    outcomes = []
    for name, extra in (("test_mdi_model", []), ("test_mdi_replay_vk", ["-lvulkan"])):
        if which != "both" and which not in name:
            continue
        built, binary = build(work, name, extra)
        if built.returncode:
            return "COMPILE_ERROR " + built.stderr[:300]
        arguments = [MODEL_SEEDS] if "model" in name else []
        ran = subprocess.run(MEMORY_CAPPED + [str(binary)] + arguments, capture_output=True, text=True, timeout=TEST_TIMEOUT_SECONDS)
        outcomes.append((name, ran.returncode))
    failed = [name for name, code in outcomes if code]
    return ("KILLED by " + ",".join(failed)) if failed else "SURVIVED"


def prepare_copy(scratch, number):
    work = scratch / f"m{number}"
    (work / "tests").mkdir(parents=True)
    for path in list(VIDEO.glob("*.inc")) + list(VIDEO.glob("*.h")):
        shutil.copy(path, work / path.name)
    for name in COPIED_TEST_FILES:
        shutil.copy(VIDEO / "tests" / name, work / "tests" / name)
    return work


def main():
    which = sys.argv[1] if len(sys.argv) > 1 else "both"
    unexpected = 0
    with tempfile.TemporaryDirectory(prefix="mdi-mutation-") as temp:
        scratch = pathlib.Path(temp)
        for number, (label, target, old, new, equivalent_reason) in enumerate(MUTATIONS):
            work = prepare_copy(scratch, number)
            text = (work / target).read_text()
            if text.count(old) != 1:
                print(f"{number:2d} {label}: BAD MUTATION (the text matches {text.count(old)} times)")
                unexpected += 1
                continue
            (work / target).write_text(text.replace(old, new))
            outcome = run_tests(work, which)
            expected = outcome.startswith("SURVIVED") if equivalent_reason else outcome.startswith("KILLED")
            note = f" (equivalent mutant: {equivalent_reason})" if equivalent_reason and outcome.startswith("SURVIVED") else ""
            print(f"{number:2d} {label}: {outcome}{note}")
            unexpected += not expected
            shutil.rmtree(work)
    print("unexpected outcomes:", unexpected)
    return 1 if unexpected else 0


sys.exit(main())
