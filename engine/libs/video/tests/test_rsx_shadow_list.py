"""Builds and runs test_rsx_shadow_list.c.

--root may repeat; earlier roots shadow later ones, so a tree of changed files can sit on top of an unchanged tree.
--recordings is a directory of job 204 recordings (*.jrec); the type 2 (shadow) lists in them are tested as well as the synthetic ones."""
import argparse
import pathlib
import struct
import subprocess
import sys
import tempfile

RECORDING_HEADER = struct.Struct("<8s4Ii4I3IQQ6IQQ8I")
RECORDING_EVENT = struct.Struct("<BBH4I2I")
LOCAL_STORE_BYTES = 0x40000
REGISTER_BYTES = 128 * 16
EVENT_DMA = 4
DMA_PUT = 0x20
JOB_HEADER_BYTES = 0x180
JOB_TYPE_SHADOW = 2
BLOCK_BYTES = 4096
RETURN_WORD = 0x00020000
# A job that reuses the header already in its local store does not fetch it again. The job's two buffer sets put the header
# and the 32-byte result record at fixed places, so the record's local address says which header is current.
RECORD_BYTES = 32
HEADER_BY_RECORD_LOCAL_ADDRESS = {0x22800: 0x1E780, 0x24C00: 0x1A380}
JUMP_TYPE = 1


def read_recording(path):
    """The starting local store and (channel, local address, address, size, bytes) of every DMA."""
    data = path.read_bytes()
    header = RECORDING_HEADER.unpack_from(data, 0)
    assert header[0] == b"PS3JREC1", path
    header_bytes, state_bytes, event_bytes = header[2:5]
    event_count, data_bytes = header[10:12]
    local_store_at = header_bytes + state_bytes + REGISTER_BYTES
    offset = local_store_at + LOCAL_STORE_BYTES
    events = [RECORDING_EVENT.unpack_from(data, offset + i * event_bytes) for i in range(event_count)]
    payload = data[offset + event_count * event_bytes:][:data_bytes]
    transfers = [(channel, local, address, size, payload[at:at + length])
                 for kind, _stream, channel, local, address, size, _d, length, at in events if kind == EVENT_DMA]
    return data[local_store_at:offset], transfers


def used_bytes(block):
    position = 0
    while position < len(block):
        word = struct.unpack_from(">I", block, position)[0]
        if word == RETURN_WORD or word >> 29 == JUMP_TYPE:
            return position + 4, word
        position += 4 + 4 * ((word >> 18) & 0x7FF)
    return BLOCK_BYTES, 0


def job_header_of(local_store, transfers):
    for _channel, _local, _address, size, payload in transfers:
        if size == JOB_HEADER_BYTES:
            return payload
    for channel, local, _address, size, _payload in transfers:
        if channel == DMA_PUT and size == RECORD_BYTES and local in HEADER_BY_RECORD_LOCAL_ADDRESS:
            return local_store[HEADER_BY_RECORD_LOCAL_ADDRESS[local]:][:JOB_HEADER_BYTES]
    return None


def shadow_list(path):
    local_store, transfers = read_recording(path)
    blocks = [(address, payload) for channel, _local, address, size, payload in transfers
              if channel == DMA_PUT and size == BLOCK_BYTES]
    job_header = job_header_of(local_store, transfers)
    if job_header is None or struct.unpack_from(">I", job_header, 4)[0] != JOB_TYPE_SHADOW or not blocks:
        return None
    parsed, delta = [], None
    for index, (address, payload) in enumerate(blocks):
        used, last = used_bytes(payload)
        if index + 1 < len(blocks) and last >> 29 == JUMP_TYPE:
            delta = (last & 0x1FFFFFFC) - blocks[index + 1][0]
        parsed.append((address, payload[:used]))
    if delta is None:
        delta = BLOCK_BYTES - (blocks[0][0] & ~(BLOCK_BYTES - 1))
    out = struct.pack("<II", len(parsed), delta & 0xFFFFFFFF)
    for address, payload in parsed:
        out += struct.pack("<II", address, len(payload)) + payload
    return out


def find(roots, relative):
    for root in roots:
        if (root / relative).exists():
            return root / relative
    sys.exit(f"missing {relative} under {', '.join(map(str, roots))}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", action="append", type=pathlib.Path)
    parser.add_argument("--recordings", type=pathlib.Path)
    parser.add_argument("--source", type=pathlib.Path, help="decoder source to test instead of the one under the roots")
    parser.add_argument("--sanitize", action="store_true")
    arguments = parser.parse_args()
    roots = arguments.root or [pathlib.Path(__file__).resolve().parents[4]]
    video = pathlib.Path("engine/libs/video")
    includes = []
    for root in roots:
        includes += [f"-I{root / 'engine/include'}", f"-I{root / video}"]
    with tempfile.TemporaryDirectory() as work:
        binary = pathlib.Path(work) / "test"
        command = ["gcc", "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", "-pthread", *includes,
                   str(find(roots, video / "tests/test_rsx_shadow_list.c")),
                   str(arguments.source or find(roots, video / "rsx_shadow_list.c")),
                   str(find(roots, video / "rsx_dispatch.c")),
                   str(find(roots, video / "rsx_job204_handoff.c")), "-o", str(binary), "-lm"]
        if arguments.sanitize:
            command[1:1] = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        subprocess.run(command, check=True)
        run = [str(binary)]
        if arguments.recordings:
            lists = [shadow_list(p) for p in sorted(arguments.recordings.glob("*.jrec"))]
            corpus = pathlib.Path(work) / "lists.bin"
            corpus.write_bytes(b"".join(x for x in lists if x))
            run.append(str(corpus))
        sys.exit(subprocess.run(run, timeout=600).returncode)


if __name__ == "__main__":
    main()
