/* AudioReactiveWin.h — Windows audio capture for the audio-reactive mode.
 *
 * The Windows capture backend; macos/AudioReactiveMac.h is its counterpart.
 * Both exist only to feed AudioAnalyzer, which does the actual analysis and is
 * platform-independent.  This file defines:
 *   • AudioSourceMode        — off, WASAPI loopback, or ASIO
 *   • AsioDriverDescriptor   — one installed ASIO driver, for the settings UI
 *   • Start / Stop / SetGain — lifecycle, called from Flurry.cpp and settings
 *   • GetAudioReactiveFrameWin — the per-frame read
 *
 * MODULE-LEVEL SINGLETON.  These are free functions with no handle parameter,
 * so the capture thread, the device, and the AudioAnalyzer instance are all
 * file-static state in AudioReactiveWin.cpp.  One capture session per process.
 * Calling Start twice without a Stop is the caller's problem to avoid.
 *
 * The two backends answer different questions.  WASAPI loopback captures what
 * the machine is PLAYING, so the screensaver reacts to the user's music with no
 * setup at all — this is the default and the one most people want.  ASIO
 * captures a hardware INPUT at low latency, which is what you want if the
 * sound is coming from an instrument or an external mixer rather than from the
 * PC.  macOS has no loopback equivalent; see AudioReactiveMac.h.
 */
#pragma once

#include "AudioAnalyzer.h"
#include <windows.h>
#include <string>
#include <vector>

/* Which capture backend to use.  Persisted to the registry alongside the other
 * settings, so these values are positional — append only, never renumber or
 * reorder, the same constraint as HdrMode and ColorModes. */
enum AudioSourceMode {
    AUDIO_SOURCE_OFF             = 0,
    AUDIO_SOURCE_WASAPI_LOOPBACK = 1,
    AUDIO_SOURCE_ASIO            = 2
};

/* What the capture backend is ACTUALLY doing, as opposed to what was asked
 * for. The two differ whenever ASIO was requested and could not be used, which
 * RunAsioLoop handles by falling back to WASAPI loopback - previously without
 * recording it anywhere.
 *
 * That distinction matters to the user rather than only to the code: loopback
 * reacts to whatever the machine is playing, where ASIO reacts to a hardware
 * input. Silently substituting one for the other leaves the feature apparently
 * working while listening to the wrong thing.
 *
 * Unlike AudioSourceMode these values are never persisted, so they may be
 * renumbered freely. */
enum AudioBackendStatus {
    AUDIO_BACKEND_IDLE            = 0,  /* no capture thread running */
    AUDIO_BACKEND_WASAPI_LOOPBACK = 1,  /* loopback, as requested */
    AUDIO_BACKEND_ASIO            = 2,  /* ASIO, as requested */
    AUDIO_BACKEND_ASIO_FELL_BACK  = 3,  /* ASIO asked for, loopback running */
    AUDIO_BACKEND_WEDGED          = 4   /* a previous thread would not exit */
};

/* Safe to call from any thread and at any time. The settings dialog should
 * surface ASIO_FELL_BACK as an explanation rather than leaving the user to
 * wonder why an instrument is not driving the visuals, and WEDGED as the
 * reason audio cannot be restarted without a restart of the screensaver. */
AudioBackendStatus GetAudioBackendStatusWin();

/* One installed ASIO driver.  The name is what goes in the settings dropdown;
 * the CLSID is what actually instantiates it, since ASIO drivers are COM
 * objects registered under their own class ID rather than loaded by path.
 * Keeping both together means the UI never has to re-read the registry to act
 * on a selection. */
struct AsioDriverDescriptor {
    std::string name;
    CLSID       clsid;
};

/* Reads the registry rather than probing, so it is cheap enough to call when
 * the settings dialog opens.  Returns an empty vector when no ASIO driver is
 * installed, which is the common case on a stock machine and is not an error —
 * the UI should fall back to offering loopback only.
 *
 * The Windows 11 note matters: historically ASIO meant a vendor driver shipped
 * with an audio interface, so this list was empty for most users.  The
 * class-compliant USB Audio 2.0 driver changed that, and a plain USB interface
 * may now appear here with no vendor software installed. */
// Enumerates installed ASIO drivers from HKLM\SOFTWARE\ASIO
// (includes Windows 11 class-compliant USB Audio 2.0 ASIO and vendor ASIO drivers).
std::vector<AsioDriverDescriptor> EnumerateInstalledAsioDrivers();

/* Start spins up the capture thread and begins feeding the analyzer; Stop
 * tears it down and must be reached on every exit path, since the thread
 * outlives the call that created it.  asioDriverName is ignored unless mode is
 * AUDIO_SOURCE_ASIO, and is matched against AsioDriverDescriptor::name.
 *
 * Note Start returns void: a failure to open the device cannot be reported
 * here.  It surfaces instead as AudioReactiveFrame::active staying false, which
 * is why that field exists — the caller finds out by reading a frame, not by
 * checking a return code. */
// Lifecycle & control (called from Flurry.cpp render thread / settings)
void StartAudioReactiveWin(AudioSourceMode mode, const char* asioDriverName, float gain);
void StopAudioReactiveWin();
void SetAudioReactiveGainWin(float gain);

/* The read side, called once per frame.  Safe to call whether or not capture
 * is running: with no session it returns a frame with active == false rather
 * than failing.  See the thread-boundary note in AudioAnalyzer.h for how the
 * snapshot is kept coherent without a lock. */
// Lock-free snapshot read by UpdateFlurryList() each frame
AudioReactiveFrame GetAudioReactiveFrameWin();
