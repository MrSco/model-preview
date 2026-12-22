<img src="installer/brand/icon-512.png" width="72" align="right" alt="">

# Model Preview: 3D models in Windows Explorer

> **No longer developed.** The work continues in [MrSco/ShellThumbs](https://github.com/MrSco/ShellThumbs), which previews
> these 3D formats and many other file types. Run `uninstall.ps1` or the uninstaller here before you switch.

Windows 11 no longer ships 3D Viewer, so File Explorer can't show what's in a model file any more.
Model Preview brings that back for 3D printing, CAD and 3D scene files:

- **Thumbnails** for STL, 3MF, STEP, IGES, GLB/glTF, FBX, OBJ and PLY files, in the colours the file carries
  (such as a 3MF's filament colours).
- **A preview pane you can turn** (Alt+P): drag to rotate, right-drag to pan, scroll to zoom,
  double-click to reset. It shows the part's size in mm, so you can tell which version you're looking at.
- Works alongside your slicer or viewer. Double-clicking still opens files in whatever app you use.

![File Explorer showing thumbnails of a STEP bracket, an STL gear and a two-colour 3MF vase, with the vase in the preview pane](docs/explorer-3mf.jpg)

Shared under the MIT licence. Bug reports and pull requests are welcome.

## How this fork differs from the original

This is a fork of [LuckyBelly/model-preview](https://github.com/LuckyBelly/model-preview) by Chainreactor, who wrote
the original: the readers, the STEP support, the installer and the viewer all started there. Compared with its latest
version, 1.3.0 (December 2026):

![The same GLB crate in both: a flat white box in the original, wooden planks with red lettering in this fork](docs/fork-textures.png)

| | Original 1.3.0 | This fork |
|---|---|---|
| **GLB and FBX surfaces** | One flat colour per material | The model's own textures, when they're stored in the file |
| **Drawing** | Processor only; big models get rougher while you drag | Graphics card, sharp while you drag, with the processor as a fallback |
| **Time per frame, 5.7 million triangles** \* | About 300 ms | 15 ms or less |
| **Sandbox** | The preview pane turns Windows' low-integrity sandbox off | On, and also in file managers that start previewers without it, such as RustyFiles |
| **Files that name other files** | A STEP file could make it open others, even on a network server | Never opened |
| **Damaged or hostile files** | Some could read outside the file, run for ever or use up memory | Sizes and offsets are checked; time and memory are limited |
| **Long, thin triangles** | Can leave dark streaks across flat faces | Drawn correctly |
| **Tests** | A smoke test | 59 tests, most of them damaged or hostile files, plus a fuzzer |

\* A full-quality frame at 640 × 720, with this fork's processor and graphics card renderers, on a Ryzen 7 9850X3D and an
RTX 5080. Opening a file takes about as long in both.

[SECURITY.md](SECURITY.md) lists every security fix and the known limits. The two share the same Windows registrations,
so installing one replaces the other. Please report problems with this version here, not to the original author.

## Install

1. Download `ModelPreviewSetup-<version>.exe` from [Releases](https://github.com/MrSco/model-preview/releases/latest).
2. Run it, choose the options and click **Install**, then approve the administrator prompt. Until the installer is
   code-signed, Windows SmartScreen may say it "prevented an unrecognized app from starting": click
   **More info → Run anyway**.
3. In File Explorer press Alt+P to show the preview pane, then select a model.

The two options:

- **Open these files with Model Preview** (off unless you tick it): double-clicking an STL, 3MF, STEP or IGES file opens
  it in Model Preview's own window, with the same rotate, pan and zoom as the pane. Your slicer stays in
  *Open with*, and you can switch back any time in Settings → Apps → Default apps. Some Windows 11 builds won't
  let an installer set the default app; then setup opens Default apps at Model Preview's page, where one click
  per file type sets it. GLB, glTF, FBX, OBJ and PLY files keep opening in whatever app you use for them
  (Blender, a game engine), since those are usually opened to be edited. Either way Model Preview is added to
  *Open with* for every type it reads.
- **Restart File Explorer when done** (on): so files that already had thumbnails from another tool, such as F3D,
  get new ones. Open folder windows close.

`ModelPreviewSetup-<version>-classic.exe` is the same installer with the standard Windows setup wizard, for PCs
where Smart App Control or a strict SmartScreen blocks the branded one. Uninstall from Settings → Apps →
*Model Preview*; anything it replaced (for example F3D's or another tool's thumbnails) is put back. Installing a
newer version over an old one upgrades it. Needs 64-bit Windows 10 or 11.

### If the pane still shows a flat picture

Some apps (F3D, for example) register their own thumbnail for these files, and Explorer then shows that picture
in the pane instead of a model you can turn. Model Preview takes these over when it installs, but if one still
wins, run this in PowerShell:

```powershell
& "C:\Program Files\Model Preview\ModelPreview.exe" --diagnose
```

It opens a short report of which handler Explorer picks for each file type and where each one is registered.
Paste it into an [issue](https://github.com/MrSco/model-preview/issues). Ticking **Open these files with
Model Preview** also fixes it, because Explorer looks at the default app's file type first.

### Why does it say the file "could harm your computer"?

Windows marks files that came from the internet: anything a browser downloads, email attachments, and files
unpacked from a downloaded zip with Windows' own zip tool. Since the October 2025 updates, the preview pane won't
preview a marked file until you click **Preview anyway**, whichever previewer is installed. PDFs and Office files
get the same message. This guards against booby-trapped files that make a previewer contact a website and leak
your Windows sign-in.

Model Preview only reads the shapes in the file. It never follows links or loads anything named inside it, so it's
safe to click **Preview anyway** for models you trust. Files you export yourself from a slicer or CAD program are
never marked.

To remove the mark from one file, right-click it, choose **Properties**, tick **Unblock** and click OK. To
remove it from every model in your Downloads folder (wherever you've moved it), run this in PowerShell:

```powershell
$downloads = (New-Object -ComObject Shell.Application).NameSpace('shell:Downloads').Self.Path
Get-ChildItem $downloads -Recurse -Include *.stl,*.3mf,*.step,*.stp | Unblock-File
```

For another folder, run the second line with that folder's path in place of `$downloads`.

Model Preview never turns this check off by itself, because Windows applies it to every previewer.

## What it reads

| Format | Details |
|---|---|
| STL | Binary and ASCII. |
| 3MF | Core spec, components, production extension (multi-file projects), base materials and colour groups. Bambu Studio and OrcaSlicer projects: filament colours, modifier parts skipped, multi-plate projects show plate 1. Sliced `.gcode.3mf` with no model falls back to the slicer's own plate image. |
| STEP | Meshed by `StepMesher.exe` (OpenCascade 7.8.1) in its own process, with face and part colours. Results are cached in `%USERPROFILE%\AppData\LocalLow\ModelPreview\cache` (capped at about 512 MB), so a file is only meshed once. |
| IGES (`.igs`, `.iges`) | Meshed by `StepMesher.exe` the same way as STEP, with colours. |
| GLB, glTF | Read with [cgltf](https://github.com/jkuhlmann/cgltf). Meshes in their scene positions, each material's base colour and its picture (PNG or JPEG), vertex colours. A `.gltf` must have its data embedded: a preview only gets the one file, so a separate `.bin` can't be opened. Draco- and meshopt-compressed files aren't read yet. |
| FBX | Binary and ASCII, read with [ufbx](https://github.com/ufbx/ufbx), so Autodesk's SDK isn't needed. Meshes in their rest pose, material colours, vertex colours, and pictures (PNG or JPEG) if they were embedded when the file was exported; pictures kept in separate files can't be opened. |
| OBJ | Polygons of any size, negative indices, vertex colours. The `.mtl` material file can't be read (same one-file limit), so OBJ models show in one colour. Coordinates are used as they are, so a model saved Y-up lies on its back. |
| PLY | ASCII and binary, any value types, vertex colours. Point clouds (scans, Gaussian splats) have no surfaces to draw. |

Smooth shading, shine and bump maps, see-through materials and animation aren't drawn: models show with visible
facets, and animated models in their starting pose. WebP and KTX2 pictures aren't read, so those surfaces show in a
flat colour.

The preview pane draws with Direct3D 11 and falls back to a multithreaded CPU rasterizer, which also draws the first picture and all thumbnails. The two give the same picture (`modelrender --compare <model>` checks and times them). On the CPU, a 3.4-million-triangle, 162 MB STL loads in about 70 ms and renders in about 220 ms.

## Release a new version

1. Bump `VERSION` in the `project()` line of `CMakeLists.txt` (the installer reads it from the built DLL).
2. Push a tag: `git tag v<version>` then `git push origin v<version>`. The GitHub Actions workflow
   (`.github/workflows/build.yml`) builds the installer and attaches it to a draft release; check it and publish.

To build the installer locally instead, run `.\package.cmd`, which writes `dist\ModelPreviewSetup-<version>.exe`
(needs Inno Setup 6: `winget install JRSoftware.InnoSetup`).

Branding: `python tools\make-brand.py` regenerates the icon and installer images in `installer\brand\`. `tools\make-demo-models.py` builds the demo models in the screenshot (needs build123d).

## Build

Needs Visual Studio 2022+ Build Tools (C++ workload, which includes CMake and Ninja).

```powershell
.\build.cmd                                   # everything except STEP and IGES
.\build.cmd C:\code\model-preview\third_party\occt   # also StepMesher.exe (STEP, IGES)
.\tools\copy-deps.ps1 -Exe .\build\StepMesher.exe -OcctBin .\third_party\occt\bin
```

`third_party\occt` holds `include\`, `lib\` and `bin\` from the PyPI wheels
`netgen-occt-devel==7.8.1` and `netgen-occt==7.8.1` (`tools\get-occt.ps1` downloads
them, checked against fixed hashes).

## Tests

```powershell
ctest --test-dir build --output-on-failure -j4          # broken and hostile files, one process each
cmake -S . -B build-asan -DMP_FUZZ=ON                   # the same with AddressSanitizer, plus a fuzzer
cmake --build build-asan --config Release --target hostile fuzz_load
build-asan\Release\hostile.exe --dump corpus            # existing folder; then:
build-asan\Release\fuzz_load.exe corpus -max_total_time=60 -rss_limit_mb=4096
```

## Install from a build folder (development)

```powershell
.\install.ps1 -ClearThumbnailCache
```

Copies the files to `%LOCALAPPDATA%\Programs\ModelPreview\<version>` and registers the handlers machine-wide,
which takes one administrator approval. A per-user registration is not enough on Windows 11:

- Explorer's preview host (`prevhost.exe`) and its isolated thumbnail host only load machine-wide COM classes.
- Explorer only follows machine-wide file type mappings (`HKLM\Software\Classes\.stl\shellex\...`), even though
  other programs, and `AssocQueryString`, see per-user ones. With only per-user mappings, the pane falls back to
  "Microsoft Preview Creator", which just shows the file's thumbnail.

If another tool already owns the thumbnail or preview mapping for `.stl`, `.3mf`, `.step` or `.stp`, its entry
is saved under `HKLM\Software\ModelPreview\ReplacedHandlers` and put back on uninstall.

`-ClearThumbnailCache` restarts Explorer and deletes cached thumbnails, so files another tool already
thumbnailed get new ones. Without it, those files keep their old thumbnails until they change.

`.\uninstall.ps1` removes everything (one administrator approval).

To diagnose the handlers inside Explorer, create an empty
`%USERPROFILE%\AppData\LocalLow\ModelPreview\debug.txt`; calls are appended to it while it exists. (In testing
the `prevhost.exe` instance did not manage to write to it, so this covers the thumbnail host and the test tools.)

## Testing tools

- `build\modelrender.exe <model> <out.png> [size] [yawDeg pitchDeg]` renders a file exactly as the thumbnail would.
- `build\previewhost.exe <model> <outPrefix>` resolves the registered handlers the way Explorer does, hosts the
  preview handler, simulates a drag, and saves `_pane.png`, `_drag.png` and `_thumb.png`.
  With `--dll <ModelPreview.dll>` in front it uses that file directly, with nothing registered.

## Layout

- `src/core`: ZIP and inflate, the STL, 3MF, glTF, FBX, OBJ and PLY readers, renderer (no Windows dependencies
  beyond the CRT), and `textures.cpp`, which decodes models' pictures with Windows' own PNG and JPEG decoders.
- `src/vendor`: cgltf and ufbx, both MIT-licensed single-file libraries, with their licences.
- `src/shell`: the COM DLL: preview handler, thumbnail provider, bridge to the STEP/IGES mesher, registration.
- `src/app`: `ModelPreview.exe`, the viewer window (it hosts the preview handler), plus the per-user
  association, diagnostics and Explorer-restart commands the installer runs.
- `src/stepmesher`: the OpenCascade mesher process for STEP and IGES.
- `src/tools`: the two test tools.
- `installer`: the Inno Setup script and its artwork; `installer/setup` is the branded setup window, built by
  `tools/wrap-installer.ps1` with the .NET Framework compiler that ships with Windows.
