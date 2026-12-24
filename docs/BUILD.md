# Building ModernFlurry

ModernFlurry builds from one CMake project into two very different artifacts:

| Platform | Output | Renderer |
|---|---|---|
| Windows 10/11 x64 | `ModernFlurry.scr` | Direct3D 11 / DXGI 1.6 |
| macOS 15+ Apple Silicon | `ModernFlurry.app` (embeds `ModernFlurryExtension.appex`) | Metal |

Both share the simulation core in `src/`: the classic simulation (`Smoke`,
`Spark`, `Star`, `Texture`, `FlurryClassicPresets`), the modern presets'
simulation (`FlurryModern*.h`), `PresetIO` and `AudioAnalyzer`. Only the renderer
and the audio capture backend differ. There are **no third-party runtime
dependencies on either platform** — everything links against the system SDK.

Requires CMake 3.20 or newer and a C++17 compiler.

---

## Windows 10 / 11 (x64)

### Prerequisites

**Visual Studio 2022** with the **"Desktop development with C++"** workload.
That single workload supplies everything needed: the MSVC compiler, the Windows
SDK, CMake, and `scrnsave.lib`. Nothing else has to be installed.

The Community edition is free: https://visualstudio.microsoft.com/vs/community/

### Build

From the repository root, in PowerShell or any Developer Command Prompt:

```powershell
cmake -B build -S . -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The screensaver is written to **`build\Release\ModernFlurry.scr`**.

`-A x64` is **mandatory**. `CMakeLists.txt` fails configuration outright on a
32-bit target rather than producing a broken binary.

`build/` is listed in `.gitignore`, so building in place leaves the working tree
clean.

### In one step

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-windows.ps1 -Test
```

`scripts\build-windows.ps1` configures `build\` the first time, builds
`ModernFlurry.scr`, and with `-Test` builds and runs the tests below as well;
`-BuildDir` names another build directory. It takes CMake from PATH, or else from
the Visual Studio installation, and installs nothing. The `-ExecutionPolicy Bypass`
form runs it even where PowerShell's policy blocks scripts.

### Run the tests

The build also compiles seven regression tests (configure with
`-DFLURRY_BUILD_TESTS=OFF` to skip them). Run them with:

```powershell
ctest --test-dir build -C Release --output-on-failure
```

Run one after another they take about 80 seconds on an M4 Pro Mac, and longer on
slower machines. Adding `--parallel` with your CPU count runs them side by side, as
both scripts do, so the slowest test sets the time. Two more tools live in `tests/`
but are not part of the suite: `modern_step_bench.cpp` times each modern preset's
simulation step (its header has the build command), and `compare_with_rev.sh`
checks that the modern simulation is unchanged against an earlier commit (it needs
`sh` and a `c++` compiler, so it runs on macOS).

### Test before installing

```powershell
cd build\Release
.\ModernFlurry.scr /s      # run fullscreen; any key or mouse movement exits
.\ModernFlurry.scr /c      # open the settings dialog
```

A screensaver executable takes `/s` to run, `/c` to configure and `/p` to draw
the small preview. Running it with no arguments does nothing useful.

### What gets linked

All from the Windows SDK:

`scrnsave.lib` (screensaver entry point), `comctl32.lib` (settings dialog),
`d3d11.lib` `dxgi.lib` `d3dcompiler.lib` (rendering), `ole32.lib` and
`comdlg32.lib` (COM and file dialogs), `ws2_32.lib`.

---

## macOS 15+ (Apple Silicon)

### Prerequisites

Xcode with the command line tools, and CMake. macOS deployment target is
**15.0**, set and forced by the build. The build signs its output; see
[signing](#what-the-build-does-after-compiling) below for how the identity is
chosen.

### Build and install

The usual route builds and installs in one step:

```bash
scripts/install-macos.sh            # configure, build into ~/Builds/ModernFlurry, install
scripts/install-macos.sh --test     # the same, but install only if all the tests pass
```

To build by hand instead, use a directory outside any cloud-synced folder (see
Troubleshooting):

```bash
cmake -B ~/Builds/ModernFlurry -S . -DCMAKE_BUILD_TYPE=Release
cmake --build ~/Builds/ModernFlurry --target ModernFlurryBundle --parallel
```

The result is **`~/Builds/ModernFlurry/ModernFlurry.app`**, with the screen saver itself
embedded at `Contents/PlugIns/ModernFlurryExtension.appex`. There is no
standalone `.saver` bundle; on macOS, ModernFlurry ships only as this app.

The tests are built by a plain `cmake --build ~/Builds/ModernFlurry --parallel`
(the `ModernFlurryBundle` target alone skips them) and run with
`ctest --test-dir ~/Builds/ModernFlurry --output-on-failure`.

**Apple Silicon only.** `CMakeLists.txt` forces `CMAKE_OSX_ARCHITECTURES` to
`arm64` and fails with a fatal error if an x86_64 build is requested. This is
enforced before `project()` runs, so it takes effect before the compilers are
even configured.

### What the build does after compiling

- `ModernFlurryExtension` copies `resources/macos/thumbnail.png` and
  `thumbnail@2x.png` (180 x 112 and 360 x 224) into the extension's
  `Contents/Resources/`. The app's own window shows them. System Settings is meant to
  use them for the screen saver's tile, but macOS 26 and later show a cached or
  generic tile for third-party screen savers whatever the bundle holds; PNGs and a
  compiled asset catalog were both tried here on macOS 27.3 (December 2026), and
  Apple's developer forums report the same (thread 806641). Nothing to fix in the
  build.
- `ModernFlurryBundle` copies the extension into the app's `Contents/PlugIns/`
  and signs both, inside-out, with the hardened runtime and the entitlements in
  `macos/appex/`. The signing identity is chosen when CMake configures:
  `FLURRY_CODESIGN_IDENTITY` if it is set; otherwise a **Developer ID
  Application** identity found in the keychain; otherwise ad-hoc (`-`), with a
  warning. An ad-hoc signature changes with every build, so macOS privacy grants
  (System Audio Recording, the microphone) do not survive a rebuild. The
  configure output names the choice (`macOS code signing identity: …`), and a
  build directory keeps whatever value it first cached. To set one explicitly,
  configure with
  `-DFLURRY_CODESIGN_IDENTITY="Developer ID Application: Name (TEAMID)"`.

The local signature has no secure timestamp, so it runs on your own Mac but
cannot be notarized. Release builds are re-signed with a timestamp, packaged as
a DMG, and notarized by CI (`.github/workflows/release.yml`). That re-sign must
pass the same entitlements files; CI fails the build if the extension ends up
without its sandbox entitlement.

### Render a preset to an image

`modernflurry-render` draws a modern preset through the screen saver's own Metal pass
into a PNG, with no window and no screen capture (macOS will not let a screen capture
see a running screen saver). It made the current thumbnail and app icon, from Event
Horizon. It is not part of the app and is built only when asked for:

```bash
cmake --build ~/Builds/ModernFlurry --target modernflurry-render
~/Builds/ModernFlurry/modernflurry-render modern_event_horizon eh.png 3024 1964 20
```

The arguments are the preset's storage key (run it with none to list them), the output
file, the size in pixels, and how many seconds to run before the frame is taken. The
image is SDR, as with HDR set to Off.

### Install the local build

`scripts/install-macos.sh` (above) quits System Settings, replaces
`/Applications/ModernFlurry.app`, and registers the extension with `pluginkit`;
`--no-build` installs an existing build without rebuilding. See
[INSTALL.md](INSTALL.md).

### Frameworks

`ScreenSaver`, `Cocoa`, `Metal`, `QuartzCore`, `CoreGraphics`,
`UniformTypeIdentifiers`, `AVFoundation`, `CoreAudio`, `AudioToolbox`.

`AVFoundation`, `CoreAudio` and `AudioToolbox` serve the audio-reactive mode.
Objective-C++ sources are compiled with ARC (`-fobjc-arc`).

---

## Trying the Holiday preset out of season

Holiday follows the local date (`src/FlurryHoliday.h`). It is listed from Dec 1
through Jan 1. Through Dec 30 it shows the season look: strands of lights, snow, and
a starfield that gains one advent star a day, with a comet from Dec 25. On Dec 31 and
Jan 1 the fireworks replace all of it. The rest of the year it is not listed, and a
saved Holiday runs Classic.

To see a phase on another day, configure a build with `FLURRY_HOLIDAY_DATE` set to
that day, as MMDD with no leading zero:

| Value | Shows |
|---|---|
| `1205` | the season look, with five advent stars |
| `1225` | the season look, with all 24 advent stars and the comet |
| `1231` or `101` | the fireworks (`101` is Jan 1; `0101` would be octal, and is refused) |
| `1130` | out of season: Holiday is not listed |

Give it a build directory of its own. The value stays in that directory's CMake
cache, so everything built there runs as if it were that day, on every day, until it
is cleared with `-DFLURRY_HOLIDAY_DATE=`. Configuring prints a warning naming the
date, and every file that includes the calendar prints a reminder as it compiles, so
a test build is hard to mistake for a normal one. Never ship one.

**macOS.** Build and install the test build, then reinstall the normal one when done:

```bash
cmake -B ~/Builds/ModernFlurry-1231 -S . -DCMAKE_BUILD_TYPE=Release -DFLURRY_HOLIDAY_DATE=1231
scripts/install-macos.sh ~/Builds/ModernFlurry-1231
# ... watch it ...
scripts/install-macos.sh
```

While the test build is installed, Holiday runs as that date both in System Settings
and as the screen saver.

For a still frame no test build is needed: `modernflurry-render` (above) takes the
key a run uses, so `modern_holiday_fireworks` renders the fireworks and
`modern_holiday@25` the season look on Dec 25 (the number after `@` is the advent
day).

**Windows.** The test build runs from its own folder, so nothing is installed and
nothing needs undoing (`build-*/` is in `.gitignore`):

```powershell
cmake -B build-1231 -S . -G "Visual Studio 17 2022" -A x64 -DFLURRY_HOLIDAY_DATE=1231
cmake --build build-1231 --config Release
build-1231\Release\ModernFlurry.scr /s
```

`/c` opens its settings dialog, which lists Holiday as it would on that date. The
dialog saves to the same settings as the installed screen saver, so a preset chosen
there becomes the installed one's choice as well.

---

## Version and build numbers

`CMakeLists.txt` derives the build number from `git rev-list --count HEAD` and
the short hash from `git rev-parse --short HEAD`, writing both into
`<build-dir>/generated/BuildInfo.h` via `cmake/BuildInfo.h.in`.

Both lookups are `ERROR_QUIET` with fallbacks, so building from a source archive
rather than a git checkout works fine — the build number becomes `0` and the
hash becomes `local`. If you see those values, that is why.

---

## Troubleshooting

**Configuration fails on `scrnsave.lib`**

The "Desktop development with C++" workload is missing or incomplete. Re-run the
Visual Studio installer and add it.

**"Only 64-bit (x64) Windows builds are supported"**

Configure with `-A x64`. If you are using a Developer Command Prompt, use the
**x64** Native Tools variant rather than the default x86 one.

**The screensaver runs but the screen stays black**

This is most likely a **runtime shader compilation failure**.

The five HLSL shaders are embedded as a string literal in
`src/D3D11Renderer.cpp` and compiled by `D3DCompile` when the screensaver
starts, not at build time. So a shader error cannot fail the build — instead
`CompileShader` returns NULL, `CreatePipelinesAndBuffers` returns 0,
`D3D11Renderer_Init` tears everything down, and nothing is drawn.

`CompileShader` passes the compiler's message to the debugger
(`OutputDebugStringA`; Sysinternals DebugView shows it without one) and, when a
compile fails, writes it to the log, **`%LOCALAPPDATA%\ModernFlurry\ModernFlurry.log`**
(`src/FlurryLogWin.h`), so that is the first place to look. The modern presets' shaders
log their failures there too, as does a shader or input layout that compiled but could
not be created, and any failed `Present` (once per error code). Each run also opens
with the build, the Windows version and the GPU, and a lost device is logged with the
reason Windows gives, then its rebuild, including whether it landed on the software
renderer. Each line is marked `s` (the screen saver), `p` (the preview in Screen Saver
Settings) or `c` (the settings dialog). Past 256 KB the log becomes
`ModernFlurry.old.log` and starts again.

A black screen can also mean the device could not be created at all, though
that is less likely — `D3D11Renderer_Init` falls back to the WARP software
rasterizer when no hardware device is available, specifically so that remote
desktop sessions and virtual machines still render.

**macOS: "resource fork, Finder information, or similar detritus not allowed"**

The repository is in a cloud-synced folder (OneDrive or iCloud Drive), and the sync
client has attached attributes to newly built files, which `codesign` rejects. Build
outside the synced folder; the source can stay where it is.
`scripts/install-macos.sh` already builds into `~/Builds/ModernFlurry`, and warns
if it is given a directory inside a synced folder or the repository. By hand:

```bash
cmake -B ~/Builds/ModernFlurry -S . -DCMAKE_BUILD_TYPE=Release
cmake --build ~/Builds/ModernFlurry --target ModernFlurryBundle --parallel
scripts/install-macos.sh --no-build ~/Builds/ModernFlurry
```

**macOS: Options does nothing after installing a new build**

Quit System Settings and open it again. A running System Settings keeps a
reference to the extension that was installed when it launched and does not
pick up a replaced bundle. `scripts/install-macos.sh` quits it for you.

---

See [INSTALL.md](INSTALL.md) for installation after a successful build, and the
[README](../README.md) for the feature list and prebuilt downloads.
