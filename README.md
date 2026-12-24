# ModernFlurry

A hardware-accelerated modernization of the classic **Flurry** particle screensaver for **Windows 10/11 (x64)** and **macOS 15+ (Apple Silicon)**.

Built on a shared C++17 simulation core with native **Direct3D 11 / DXGI 1.6** rendering on Windows and native **Metal** rendering on macOS, with no third-party runtime dependencies on either.

---

## Features

- **Native GPU rendering:** Direct3D 11 on Windows (`ModernFlurry.scr`) and Metal on macOS (`ModernFlurry.app`, which embeds the screen saver extension).
- **HDR and EDR:**
  - **Windows:** a 16-bit floating-point scRGB pipeline, calibrated to each display's SDR white level (`Auto`, `Auto - Vivid Glow`, `Off`).
  - **macOS:** extended linear sRGB, calibrated to the display's live EDR headroom, with a dithered 8-bit SDR fallback.
- **Every screen shape:** each preset adapts to the screen it is on, from portrait to ultrawide, and never stretches.
- **Multi-monitor:** span one flurry across every display, mirror the same flurry onto each, or run a separate one per display.
- **17 presets: 9 classic and 8 modern.**
  - **Classic:** `Classic`, `Water`, `Fire`, `Psychedelic`, `RGB`, `Binary`, `Intense`, `Random`, and `Custom` (Color Mode, Stream Count `1–64`, Thickness `50–10000`, Rotation Speed `0.00x–4.00x`, Brightness `0.20x–2.50x`).
  - **Modern:** `Lotus`, `Mandala`, `Choreography`, `Aurora`, `Abyss`, `Event Horizon`, `Eclipse` and `Tesla`, drawn through a GPU pipeline with bloom. Each has four sliders in the options: two of its own (Lotus's Blooms and Petal size, Tesla's Crackle and Arc reach, and so on), plus Speed and Brightness. Presets can be exported and imported.
- **Audio-reactive mode:** follows WASAPI loopback or an ASIO input on Windows, and System Audio or an audio input on macOS. In the classic presets the sound widens the streams, speeds their rotation and lifts their brightness; each modern preset answers in its own way (in Tesla, a beat is a discharge).
- **Windows 11 Dynamic Lighting:** compatible RGB keyboards, mice and peripherals follow the stream colours while it plays.
- **Kind to OLED screens:** every pattern drifts slowly, so no pixel is lit in the same place for long.
- **Display and battery aware:** ProMotion (120 Hz) and high-refresh displays, per-monitor DPI, a dark-mode settings dialog on Windows, and lighter work on battery.

## One more thing

There is a preset that isn't in the menu. It keeps its own calendar, and what it does is better seen than described. If the menu ever shows an entry you haven't seen before, choose it and let it run.

---

## Installation

Download the latest release from the **[Releases](../../releases)** page. To build from source instead, see [docs/BUILD.md](docs/BUILD.md).

### Windows 10 / 11 (x64)

1. Download **`ModernFlurry.scr`**.
2. Right-click it and choose **Install** (or copy it to `C:\Windows\System32\`).
3. Open **Screen Saver Settings**, select **ModernFlurry**, and click **Settings...** to choose a preset, HDR output, multi-monitor mode, audio reactivity or Dynamic Lighting.

> [!WARNING]
> **The Windows build is not code-signed, so Windows SmartScreen will warn about it.** A screen saver is a program, and Windows is wary of programs from publishers it does not recognize. The warning can come at two points:
>
> - **When you download it:** your browser may say that `ModernFlurry.scr` isn't commonly downloaded, or that this type of file can harm your computer. In Edge, open the download's **...** menu and choose **Keep**, then **Show more** and **Keep anyway**. Other browsers have a similar **Keep** choice.
> - **When you install or run it:** a blue **Windows protected your PC** box. Choose **More info**, then **Run anyway**.
>
> Once it has downloaded, you can check that your copy is the one released here. Every release lists SHA-256 checksums in `SHA256SUMS.txt`, and in PowerShell, `Get-FileHash .\ModernFlurry.scr` should print the same value as that file's line for it (ignoring upper and lower case).
>
> Then, to avoid the second warning, right-click the downloaded `ModernFlurry.scr` before installing it, choose **Properties**, tick **Unblock** at the bottom of the **General** tab, and click **OK**.

> **Dynamic Lighting** needs **Settings -> Personalization -> Dynamic Lighting -> Use Dynamic Lighting on my devices**, and **Compatible apps in the foreground always control lighting**. It is Windows 11 only.

### macOS 15+ (Apple Silicon)

1. Download **`ModernFlurry-macOS-arm64.dmg`**, open it, and drag **ModernFlurry** into **Applications**.
2. Launch **ModernFlurry** once from Applications. This registers the screen saver extension it contains, and its window has a button that opens Screen Saver settings.
3. Open **System Settings -> Screen Saver**, select **ModernFlurry**, and use **Options** to choose a preset, EDR output, multi-monitor behaviour or audio reactivity.

> **If Options opens nothing after installing a new version,** quit and reopen System Settings. A running System Settings keeps the extension that was installed when it launched.

> **Audio reactivity** can follow an audio input (a microphone or a loopback device) or **System Audio**, which captures what the Mac is playing. macOS asks for permission the first time either starts; if you decline, it stays silent until you allow it under **System Settings -> Privacy & Security**.

> **Presets travel by clipboard on macOS:** the Options panel copies and pastes preset JSON rather than saving and opening files. The Windows build uses ordinary file dialogs.

More detail, including uninstalling, is in [docs/INSTALL.md](docs/INSTALL.md).

## Reporting a problem

Email **modernflurry@lukeferdinand.com**. On Windows, **Report a Problem...** in the screen saver's About box, and on the Mac, **Email...** in the ModernFlurry app window, put the diagnostics on the clipboard and open the email for you; nothing is sent on its own. Details, including the logs and crash reports, are in [docs/INSTALL.md](docs/INSTALL.md#reporting-a-problem).

## Credits and license

Flurry was created by **Calum Robinson** for Mac OS X in 2002. ModernFlurry grew from **Phuong LeCong**'s Windows port, Flurry32, which was based on **Tobias Sargeant**'s port to xscreensaver. ModernFlurry is by **Luke Ferdinand**. The whole project is distributed under the 3-clause BSD license; see [LICENSE](LICENSE).

ModernFlurry was built with AI assistants working alongside Luke. Comments in the code signed with an ID like *C12.19.2026b* mark work done in a session with Claude, Anthropic's AI assistant: the date, and a letter for each session that day. Comments signed *Luke* mark his decisions. Together they record who chose what, and when.
