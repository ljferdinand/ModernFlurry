# Installing ModernFlurry

After a successful build (see [BUILD.md](BUILD.md)) there is one thing to
install on each platform:

```
build\Release\ModernFlurry.scr                (Windows: a single file)
~/Builds/ModernFlurry/ModernFlurry.app        (macOS: an app containing the screen saver extension)
```

On macOS, `scripts/install-macos.sh` does the build and the install in one
step; see below.

There are no runtime DLLs, no redirection folders and no third-party
dependencies. Earlier versions of this document described copying Mesa3D
OpenGL libraries alongside the screensaver; that applied to an older OpenGL
build and is obsolete. The Windows build renders with Direct3D 11 and the macOS
build with Metal, both from the system SDK.

---

## Windows 10 / 11

### Install

The simplest route: **right-click `ModernFlurry.scr` and choose "Install"**.
Windows copies it into place and opens Screen Saver Settings with it selected.

To do it by hand instead, from an Administrator Command Prompt:

```cmd
copy build\Release\ModernFlurry.scr C:\Windows\System32\
```

Either way the file ends up at `C:\Windows\System32\ModernFlurry.scr`.

### Select it

1. Right-click the desktop and choose **Personalize**
2. **Lock screen** → **Screen saver**
3. Choose **ModernFlurry** from the dropdown
4. **Settings...** to configure, **Preview** to test fullscreen

### What is in the settings dialog

- **Preset** — the visual style, listed below
- **HDR output** — `Auto`, `Auto - Vivid Glow`, or `Off`. Auto enables the
  scRGB pipeline only when a display is actually in HDR mode; Vivid Glow raises
  the highlight boost. Off forces classic 8-bit SDR output.
- **Multi-monitor mode** — span one flurry across the whole desktop, mirror the
  same flurry onto every display, or run an independent flurry per display
- **Audio-reactive source** — off, WASAPI loopback, or ASIO. Loopback reacts to
  whatever the machine is playing and needs no setup; ASIO captures a hardware
  input at low latency and requires an installed ASIO driver. There is also a
  gain control.
- **Dynamic Lighting** — synchronizes compatible RGB peripherals to the active
  stream colours. Requires **Settings → Personalization → Dynamic Lighting** to
  be enabled, with "Compatible apps in the foreground always control lighting".

The dialog can also be opened directly:

```cmd
C:\Windows\System32\ModernFlurry.scr /c
```

### Presets

The classic presets, with the layers and streams each builds (from
`CreatePresetFlurries` in `src/FlurryClassicPresets.cpp`):

| Preset | |
|---|---|
| Classic | The original Flurry look: 5 Tie-Dye streams |
| Water | 9 one-stream blue layers, calm and flowing |
| Fire | 12 streams on a slow warm colour cycle, at rotation speed 0 |
| Psychedelic | 10 rainbow streams |
| RGB | 3 layers of 3 streams: one red, one green, one blue |
| Binary | 2 layers of 16 Tie-Dye streams, turning at different speeds |
| Intense | 64 Tie-Dye streams |
| Random | One of Classic, Water, Fire, Psychedelic, RGB and Binary, chosen each time it starts |
| Custom | Configure colour mode, stream count, thickness, rotation speed and brightness by hand |

The modern presets are the same on both platforms. Each has four sliders: two
of its own, then **Speed** (the whole preset's clock, 0.25x to 2.00x) and
**Brightness** (exposure, 0.20x to 2.50x). **Reset** returns all four to the
preset as designed.

| Preset | Its own two sliders |
|---|---|
| Lotus | Blooms, Petal size |
| Mandala | Symmetry, Stroke size |
| Choreography | Comet length, Breath |
| Aurora | Travel, Fold depth |
| Abyss | Pulse rhythm, Tentacles |
| Event Horizon | Tilt, Horizon |
| Eclipse | Shadow, Corona |
| Tesla | Crackle, Arc reach |

The slider names, ranges and defaults come from one table,
`src/FlurryModernTuning.h`, which both platforms' options read.

### Uninstall

Pick a different screensaver (or **None**) in Screen Saver Settings first, then
from an Administrator Command Prompt:

```cmd
del C:\Windows\System32\ModernFlurry.scr
```

Nothing else is left behind on disk. Settings are stored in the registry under
the current user and are harmless to leave in place.

---

## macOS 15+ (Apple Silicon)

On macOS, ModernFlurry is an app, `ModernFlurry.app`, that contains the screen
saver as an embedded extension. Installing the app and launching it once makes
the screen saver available.

### Install a local build

```bash
scripts/install-macos.sh              # configure, build and install
scripts/install-macos.sh --test       # also build and run the tests; install only if all pass
scripts/install-macos.sh --no-build   # install the existing build without rebuilding
```

The script builds into `~/Builds/ModernFlurry` (pass another directory as the
last argument to change it). The build has to be outside any cloud-synced folder:
OneDrive and iCloud Drive attach attributes to new files that `codesign` rejects,
so the script warns if the directory is inside one or inside the repository.

It then quits System Settings, replaces `/Applications/ModernFlurry.app` with
the build, unregisters any other copy of the extension, and registers the
installed one with `pluginkit`. It does not re-sign anything: the build has
already signed the app and the extension with the right entitlements, and the
script refuses to install a build whose signature does not verify. It will not
run as root, since `pluginkit` registers extensions per user.

Commit before building a build you mean to test: the build label in Options
names the commit it was built from, with `+dirty` for uncommitted changes.

### Install a downloaded release

Open `ModernFlurry-macOS-arm64.dmg`, drag **ModernFlurry** into
**Applications**, and launch it once to register the extension.

### Select it

Open **System Settings → Screen Saver**, choose **ModernFlurry**, and use
**Options** to configure it. If Options opens nothing after an upgrade, quit
and reopen System Settings.

### Audio reactivity

**Audio Reactivity** can follow an audio input (a microphone or a loopback
device) or **System Audio**, which captures what the Mac is playing. macOS asks
for permission the first time either source starts. If you decline, the feature
does nothing, with no indication why, until you allow it under
**System Settings → Privacy & Security**.

### Uninstall

Choose a different screen saver first, then:

```bash
pluginkit -r /Applications/ModernFlurry.app/Contents/PlugIns/ModernFlurryExtension.appex
rm -rf /Applications/ModernFlurry.app
```

---

## Prebuilt downloads

Released binaries for both platforms are on the
**[Releases](../../releases)** page; see the [README](../README.md).

---

## Reporting a problem

Send reports to **modernflurry@lukeferdinand.com**. Both platforms can gather
what a report needs and put it on the clipboard; nothing is ever sent on its own.

**Windows.** Open the screen saver's **Settings**, click **About...**, then
**Report a Problem...**. It copies the diagnostics (the build, Windows, the GPUs
and displays, the settings, and the end of ModernFlurry's log) and opens a new
email to paste them into. **Copy Diagnostics** copies them without the email.
The log itself is `%LOCALAPPDATA%\ModernFlurry\ModernFlurry.log`. If the screen
saver crashed, Reliability Monitor (run `perfmon /rel`) lists the crash: **View
technical details**, then **Copy to clipboard**, gives its details to paste too.

**macOS.** Open **ModernFlurry** from Applications, and in its **Report a
problem** row click **Email...** (or **Copy Diagnostics**). The diagnostics hold
the build, macOS, the Mac's model and chip, the displays, the screen saver's log
from the past two hours, and the names of any crash reports. Console shows the log
as it happens (choose your Mac, click **Start**, and search for
`subsystem:com.ljferdinand.modernflurry`); for the past two hours, run:

```bash
log show --last 2h --predicate 'subsystem == "com.ljferdinand.modernflurry"'
```

Crash reports are in Console under **Crash Reports**, named
`ModernFlurryExtension-...`; attach the one from around the time of the problem.
