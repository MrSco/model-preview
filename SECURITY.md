# Security

A preview runs as soon as someone selects a file, so every model is treated as hostile. The rules:

1. Nothing a model names is ever opened: no other files, no network paths, no web addresses.
2. Windows' own protections stay on: the low-integrity preview host, the separate thumbnail host, and the
   block on previewing files marked as downloaded.
3. Every size, count and offset in a file is checked before use, and time and memory are limited.
4. Each fix comes with a broken file in `tests/hostile.cpp`.

## Changed from upstream 1.3.0

| Problem | Fix |
| --- | --- |
| A STEP file could make StepMesher open other files, including `//server/share` paths, which can send the user's Windows sign-in hash to that server | The model is read as a stream and OpenCascade's file system refuses every other file |
| The preview pane opted out of the low-integrity sandbox, and file managers other than Explorer start the preview host without one | No opt-out, and the previewer drops its own process to low integrity before reading a file. It has a preview host to itself, so other previewers aren't affected |
| Unelevated registration loaded thumbnails inside Explorer | Unelevated registration is refused |
| GLB: counts and offsets were trusted, so a crafted file read outside its data | Every accessor is checked, without overflow, before use |
| ZIP: 64-bit offsets could wrap and read outside the file; decompressed size was not limited | Overflow-safe checks; hard limits per entry and per file |
| 3MF, GLB, FBX: a small file could ask for billions of copies | Limits on total work, vertices and triangles |
| PLY: colours on only some vertices read outside the colour list; empty rows looped for ever | One colour per vertex always; empty rows skipped |
| Compiler `.obj` files, and random data, were taken for STL | Object files recognised; STL numbers must be believable |
| Infinite or NaN coordinates left the view blank | Those triangles are dropped |
| Very large dimensions overflowed the caption, which ends the preview process | The caption is cut short instead |
| Slicer pictures were decoded by any image codec on the PC | PNG only |
| Pictures in GLB and FBX files (new in this fork) are one more thing to attack | Only Windows' own PNG and JPEG decoders, never by file name; size checked before decoding; limits on pictures, pixels, JPEG passes, memory and time. One that fails leaves a flat colour |
| StepMesher had no limits | Memory limit, no child processes, ten-minute limit |
| OpenCascade downloads and build actions were not pinned | Pinned by hash |

## Known limits

- `ModelPreview.exe`, the double-click viewer, runs the same readers without the low-integrity sandbox.
- Thumbnails are made in Windows' separate thumbnail host, which runs with the user's normal rights.
- Low integrity stops a process changing the user's files, not reading them or using the network.
- If a file manager loads the previewer into itself instead of using the preview host, there is no sandbox.
- OpenCascade itself has not been fuzzed here. It runs in its own process, inside the caller's sandbox.
- The CAD mesh cache is named by a 64-bit hash that is not collision-proof: a crafted file could show another
  cached model's shape.
