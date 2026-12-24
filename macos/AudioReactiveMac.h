/* AudioReactiveMac.h — macOS audio capture for the audio-reactive mode.
 *
 * The macOS capture backend; src/AudioReactiveWin.h is its counterpart.  Both
 * exist only to feed AudioAnalyzer, which does the analysis and is
 * platform-independent.  Implemented in AudioReactiveMac.mm, over AVAudioEngine
 * for an input device and a Core Audio process tap for the system's output.
 *
 * TWO SOURCES, AS ON WINDOWS.  MAC_AUDIO_SOURCE_INPUT captures the microphone or
 * a line input through AVAudioEngine.  MAC_AUDIO_SOURCE_LOOPBACK captures what
 * the machine is playing, as WASAPI loopback does on Windows: a Core Audio
 * process tap over every process's output (CATapDescription, macOS 14.2 and
 * later), read through a private aggregate device (StartLoopbackTapOnQueue in
 * the .mm).  The tap is unmuted, so playback is unaffected.  This comment used
 * to say macOS could offer input only, which was true before process taps and
 * stopped being true when the loopback source was added.
 *
 * MICROPHONE PERMISSION.  Input capture is gated by TCC, so the first start
 * triggers a system consent prompt and a denial is permanent until the user
 * changes it in System Settings.  (Capturing the system's output can ask for a
 * consent of its own, separate from the microphone's.)  Both the AVAudioEngine
 * setup and the TCC check must stay off the main thread — doing either
 * synchronously there hangs System Settings while it is hosting the screensaver
 * preview, which is a real fault this project has already had to fix.  Keep
 * that in mind before moving any of this work around.
 *
 * MODULE-LEVEL SINGLETON, as on Windows: free functions, no handle, so the
 * engine, the tap and the analyzer are file-static in the .mm.  One session per
 * process.
 */
#pragma once

#include "../src/AudioAnalyzer.h"

/* Off, an input device, or the system's output.  Persisted with the other
 * settings, so the values are positional: append only.  They are stored in
 * ScreenSaverDefaults, separately from Windows' registry values, so they need
 * not match Windows' AudioSourceMode numbers. */
enum MacAudioSourceMode {
    MAC_AUDIO_SOURCE_OFF      = 0,
    MAC_AUDIO_SOURCE_INPUT    = 1,
    MAC_AUDIO_SOURCE_LOOPBACK = 2
};

/* extern "C" for LINKAGE, not for C compatibility.  It stops the names being
 * mangled so FlurryMac.mm can call them across translation units compiled as
 * Objective-C++ — but this header is not includable from plain C regardless,
 * because AudioAnalyzer.h above it uses classes, templates and <atomic>.  Do
 * not read the guard as a promise that a C caller would work.
 *
 * AudioReactiveFrame crosses this boundary by value, which is sound only
 * because it is plain data with standard layout.  Adding a non-trivial member
 * to it would break these signatures silently. */
#ifdef __cplusplus
extern "C" {
#endif

/* Start takes an int rather than MacAudioSourceMode so the signature survives
 * extern "C" cleanly; pass a MacAudioSourceMode value.  As on Windows it
 * returns void, so a device that fails to open — or a user who denies the
 * microphone prompt — surfaces as AudioReactiveFrame::active staying false
 * rather than as an error here.  Stop must be reached on every teardown path,
 * since the audio tap outlives the call that installed it. */
void StartAudioReactiveMac(int mode, float gain);
void StopAudioReactiveMac(void);
void SetAudioReactiveGainMac(float gain);

/* Read once per frame.  Safe with no session running: returns a frame with
 * active == false.  See the thread-boundary note in AudioAnalyzer.h for how the
 * snapshot stays coherent without a lock. */
AudioReactiveFrame GetAudioReactiveFrameMac(void);

#ifdef __cplusplus
}
#endif
