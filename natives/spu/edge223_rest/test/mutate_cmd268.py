"""usage: [MUTANT_ONLY=<name part>,<name part>] mutate_cmd268.py <work dir> <ref dir> <lifted spu_recomp.c> [cases per mutant]

Mutation check of natives/spu/edge223_cmd.h: every mutant below is a one-place change of the recorder, built into test_cmd268 and run in mode 1 (native builder
against the lifted function) and mode 2 (check run). A mutant counts as caught when either run reports a difference or crashes; the exit status is 1 if a mutant
survives. A survivor is either a gap of the test or an equivalent mutant: the list names which.
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HEADER = os.path.join(HERE, '..', '..', 'edge223_cmd.h')

MUTANTS = [
    ('method step shift', 'EDGE_CMD_METHOD_STEP_SHIFT 2u', 'EDGE_CMD_METHOD_STEP_SHIFT 1u'),
    ('location flag shift', 'EDGE_CMD_LOCATION_FLAG_SHIFT 31u', 'EDGE_CMD_LOCATION_FLAG_SHIFT 30u'),
    ('ring offset not added', 'ring_offset + edge_cmd_byte(ls, entry + EDGE_CMD_ENTRY_OFFSET_BYTE)', 'edge_cmd_byte(ls, entry + EDGE_CMD_ENTRY_OFFSET_BYTE)'),
    ('ring flag word', 'EDGE_CMD_RING_FLAG_WORD 2u', 'EDGE_CMD_RING_FLAG_WORD 3u'),
    ('ring offset word', 'EDGE_CMD_RING_OFFSET_WORD 1u', 'EDGE_CMD_RING_OFFSET_WORD 0u'),
    ('cursor advance', 'plan->cursor + plan->count * EDGE_CMD_QUAD_BYTES);\n}', 'plan->cursor + plan->count * EDGE_CMD_WORD_BYTES);\n}'),
    ('cursor word not stored', 'if (plan->count) edge_cmd_store_word(ls + plan->state_cursor_address', 'if (plan->count > 100u) edge_cmd_store_word(ls + plan->state_cursor_address'),
    ('spill slot of r83', 'sp - 0x40u, args->saved[3]', 'sp - 0x40u, args->saved[2]'),
    ('spill slot of r0', 'sp + 0x10u, args->r0', 'sp + 0x20u, args->r0'),
    ('spill of r1 dropped', 'spu_ls_write128(ctx, sp - 0x90u, args->r1);', ''),
    ('stride shift', 'EDGE_CMD_STRIDE_SHIFT 8u', 'EDGE_CMD_STRIDE_SHIFT 7u'),
    ('components shift', 'EDGE_CMD_COMPONENTS_SHIFT 4u', 'EDGE_CMD_COMPONENTS_SHIFT 3u'),
    ('stride byte of list', 'EDGE_CMD_LIST_STRIDE_BYTE 1u', 'EDGE_CMD_LIST_STRIDE_BYTE 2u'),
    ('attribute byte of entry', 'EDGE_CMD_ENTRY_ATTRIBUTE_BYTE 13u', 'EDGE_CMD_ENTRY_ATTRIBUTE_BYTE 12u'),
    ('type byte of entry', 'EDGE_CMD_ENTRY_TYPE_BYTE 9u', 'EDGE_CMD_ENTRY_TYPE_BYTE 8u'),
    ('header word', 'EDGE_CMD_ONE_ARGUMENT_HEADER 0x00040000u', 'EDGE_CMD_ONE_ARGUMENT_HEADER 0x00080000u'),
    ('format method base', 'EDGE_CMD_FORMAT_METHOD_BASE 0x1740u', 'EDGE_CMD_FORMAT_METHOD_BASE 0x1744u'),
    ('offset method base', 'EDGE_CMD_OFFSET_METHOD_BASE 0x1680u', 'EDGE_CMD_OFFSET_METHOD_BASE 0x1684u'),
    ('format byte position', 'EDGE_CMD_RECORD_FORMAT_BYTE 4u', 'EDGE_CMD_RECORD_FORMAT_BYTE 5u'),
    ('list pointer word', 'EDGE_CMD_RECORD_LIST_WORD 3u', 'EDGE_CMD_RECORD_LIST_WORD 2u'),
    ('table words check removed', 'if (!edge_cmd_tables_hold_expected_words(ls)) return EDGE_CMD_DECLINE_TABLES;', ''),
    ('table ranges not read-protected', 'read_set[read_ranges++] = (edge_cmd_range){ EDGE_CMD_JUMP_TABLE_ADDRESS, EDGE_CMD_JUMP_TABLE_ADDRESS + EDGE_CMD_TABLE_FORMATS * EDGE_CMD_WORD_BYTES };', ''),
    ('stride table range not read-protected', 'read_set[read_ranges++] = (edge_cmd_range){ EDGE_CMD_STRIDE_TABLE_ADDRESS, EDGE_CMD_STRIDE_TABLE_ADDRESS + EDGE_CMD_TABLE_FORMATS * EDGE_CMD_WORD_BYTES };', ''),
    ('layout 0 stride', '{ 12, 1, kEdgeCmdFormatZero }', '{ 16, 1, kEdgeCmdFormatZero }'),
    ('layout 1 stride', '{ 20, 3, kEdgeCmdFormatOne }', '{ 24, 3, kEdgeCmdFormatOne }'),
    ('layout 2 stride', '{ 24, 3, kEdgeCmdFormatTwo }', '{ 20, 3, kEdgeCmdFormatTwo }'),
    ('layout 3 count', '{ 24, 4, kEdgeCmdFormatThree }', '{ 24, 3, kEdgeCmdFormatThree }'),
    ('layout 3 last offset', '{ 15, 1, 6, 20 }', '{ 15, 1, 6, 16 }'),
    ('layout 2 last type', '{ 14, 4, 1, 16 }', '{ 14, 4, 2, 16 }'),
    ('layout 0 type', 'kEdgeCmdFormatZero[] = { { 0, 3, 2, 0 } }', 'kEdgeCmdFormatZero[] = { { 0, 3, 3, 0 } }'),
    ('layout 4 not empty', '{ 24, 4, kEdgeCmdFormatThree }, { 0, 0, NULL }', '{ 24, 4, kEdgeCmdFormatThree }, { 0, 1, kEdgeCmdFormatZero }'),
    ('custom stride decline removed', 'if (edge_cmd_word(ls, stride_quad, EDGE_CMD_RECORD_STRIDE_FUNCTION_WORD) != 0) return EDGE_CMD_DECLINE_CUSTOM_STRIDE;', ''),
    ('custom builder decline removed', 'if (edge_cmd_word(ls, stride_quad, EDGE_CMD_RECORD_BUILDER_WORD) != 0) return EDGE_CMD_DECLINE_CUSTOM_BUILDER;', ''),
    ('written against spilled overlap removed', 'if (edge_cmd_ranges_meet(written, spilled)) return EDGE_CMD_DECLINE_OVERLAP;', ''),
    ('spilled against read overlap removed', 'if (edge_cmd_ranges_meet(spilled, read_set[i])) return EDGE_CMD_DECLINE_OVERLAP;', ''),
    ('written against read overlap removed', 'if (edge_cmd_ranges_meet(written, read_set[i])) return EDGE_CMD_DECLINE_OVERLAP;', ''),
    ('list range not read-protected', 'read_set[read_ranges++] = (edge_cmd_range){ header, list + entries * EDGE_CMD_LIST_ENTRY_BYTES + EDGE_CMD_QUAD_BYTES + EDGE_CMD_QUAD_BYTES };', ''),
    ('record range not read-protected', 'edge_cmd_range read_set[8] = { edge_cmd_quad_range(record), edge_cmd_quad_range(ring), edge_cmd_quad_range(state) };',
     'edge_cmd_range read_set[8] = { edge_cmd_quad_range(ring), edge_cmd_quad_range(ring), edge_cmd_quad_range(state) };'),
    ('alignment decline removed', 'if ((stack | state) & (EDGE_CMD_QUAD_BYTES - 1u)) return EDGE_CMD_DECLINE_ALIGNMENT;', ''),
    ('cursor range check weakened', 'plan->cursor + bytes + EDGE_CMD_QUAD_BYTES > EDGE_CMD_LS_SIZE', 'plan->cursor + bytes > EDGE_CMD_LS_SIZE'),
    ('too many entries accepted', 'if (entries > EDGE_CMD_MAX_EMITS) return EDGE_CMD_DECLINE_TOO_MANY;', ''),
]


def run(command, env, log):
    return subprocess.run(command, env=env, capture_output=True, text=True, timeout=1800)


def main():
    work, ref, lifted = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3])
    cases = sys.argv[4] if len(sys.argv) > 4 else '40000'
    source = open(HEADER).read()
    os.makedirs(work, exist_ok=True)
    survivors = []
    only = [word for word in os.environ.get('MUTANT_ONLY', '').split(',') if word]
    for index, (name, old, new) in enumerate(MUTANTS):
        if only and not any(word in name for word in only):
            continue
        if source.count(old) != 1:
            print('MUTANT %-44s PATTERN NOT FOUND (%d)' % (name, source.count(old)))
            survivors.append(name)
            continue
        directory = os.path.join(work, 'm%02d' % index)
        os.makedirs(directory, exist_ok=True)
        open(os.path.join(directory, 'edge223_cmd.h'), 'w').write(source.replace(old, new))
        env = dict(os.environ, LIFTED=lifted, HDRDIR=directory)
        build = run(['bash', os.path.join(HERE, 'build_cmd268.sh'), directory, ref], env, None)
        if build.returncode != 0:
            print('MUTANT %-44s DOES NOT COMPILE (counts as caught)' % name)
            continue
        caught = False
        detail = []
        for mode in ('1', '2'):
            result = run([os.path.join(directory, 'test_cmd268'), mode, cases, '5'], env, None)
            last = [line for line in result.stdout.split('\n') if line.startswith('test_cmd268')]
            if result.returncode != 0:
                caught = True
            detail.append('mode %s: %s' % (mode, 'exit %d' % result.returncode + (' ' + last[-1].split('DIFFER')[-1].strip() if last else ' (no summary)')))
        print('MUTANT %-44s %s  [%s]' % (name, 'caught' if caught else 'SURVIVED', '; '.join(detail)))
        if not caught:
            survivors.append(name)
    print('%d mutants, %d survived%s' % (len(MUTANTS), len(survivors), (': ' + ', '.join(survivors)) if survivors else ''))
    sys.exit(1 if survivors else 0)


main()
