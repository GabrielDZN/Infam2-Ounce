# Switch source checkpoint 286

The renderer can now reuse an Edge compute job for eligible meshes with four vertex fields, including a tangent. This saves a trip back to the CPU to prepare those vertices. The same change leaves unsupported layouts on the original path. This checkpoint also includes indirect shadow draws, GPU index processing, native job scheduling updates and retention of the previous diagnostic log.

## Building

Follow the [Switch setup](README.md) and [codec preparation](../engine/libs/video/bink_ffmpeg/README.md). Run a fresh `switch/build.sh lift` after updating. A cached translation can lack the new job 204 and Edge hooks. The build leaves GPU blend deferral off if its hook is missing.

The lift regenerates seven C includes from your own game files. They cover the Edge bone transform, the job 204 reject loop, a collision loop, three job 217 kernels and an audio gain block. Use a Linux build directory that supports hard links. The [generator](scripts/generate_natives.py) checks each output before installing it and leaves an identical file untouched. If it reports a conflicting file, save your changes elsewhere before repeating the lift. The generated files are ignored by Git.

The normal source build reports `hz-0.286-src`. The test executable was built with local profile data and additional changes to translated units. Those inputs and the game files are outside this source checkpoint. The source build can produce different performance and diagnostics.

## Testing

Keep your current settings for a baseline. To exercise the new path, save your existing `env.txt` and try [the optional logged profile](env-four.txt.example) with the logged launcher. It includes other experimental options and some diagnostics that depend on the local build. Leave the quiet profile alone. Restore your original file to return to the baseline.

- The profile enables both `PS3_EDGE_TANGENT=1` and `PS3_EDGE_TANGENT4=1`. Set only `PS3_EDGE_TANGENT4=0` for a comparison with the earlier tangent path.
- Use the same save, camera and clock settings for both runs. Compare **base FPS** in a busy street and during an L3 pulse. Report any missing geometry, shadow corruption or stalls.
- Save the logs before another run. A logged launch can rotate the last diagnostics into `stderr.log.prev` and `fault.log.prev`.

Host tests and an emulator run exercised the new path. Hardware performance for this checkpoint remains unverified.
