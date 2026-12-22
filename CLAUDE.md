# Model Preview (our fork)

3D models in the Windows preview pane and as thumbnails: STL/3MF (printing), STEP/IGES (CAD), GLB/FBX/OBJ/PLY
(games). A hardened fork of LuckyBelly/model-preview 1.3.0 (MIT: keep LICENSE and its notice).

## Rules

- Follow the rules at the top of `SECURITY.md`: open nothing a file names, keep the sandbox on, check every size and
  offset, limit time and memory. Every fix or new reader gets a broken file in `tests/hostile.cpp`.
- Push, tag or publish only when asked to. `origin` is MrSco/model-preview; the `upstream` remote is fetch-only.
- `main` is the released fork; `upstream/main` is the original.
- Test in RustyFiles as well as File Explorer. RustyFiles starts previewers with a plain `CoCreateInstance`, remembers for
  each file type whether there is a previewer until it is restarted, and shows a still thumbnail when there is none.
  Closing its window leaves it running in the background: use Exit in its "..." menu.

## Build, test, install

```powershell
.\tools\get-occt.ps1                       # once: OpenCascade, for STEP
.\build.cmd third_party\occt               # Release into build\
.\tools\copy-deps.ps1 -Exe .\build\StepMesher.exe -OcctBin .\third_party\occt\bin
ctest --test-dir build --output-on-failure -j4
.\install.ps1                              # replaces the installed copy; needs administrator rights
.\build\previewhost.exe --local out\p a.stl b.3mf   # the pane as RustyFiles starts it; expect integrity 0x1000
.\build\modelrender.exe a.stl a.png 512    # the picture alone
```

AddressSanitizer and fuzzing: see README, Tests.

## Plan

1. ~~GPU drawing~~: done, `src/gpu`. It must keep matching `src/core/render.cpp` (`modelrender --compare`)
2. ~~Textures for GLB and FBX~~: done, `src/core/textures.cpp`. Sampling is written twice, in `render.cpp` and
   `shaders.hlsl`: keep them in step
3. Switching between Bambu/Orca plates
4. Animation
5. Code signing, and perhaps a name of its own
