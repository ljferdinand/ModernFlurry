/* AudioReactiveWin.cpp — Windows audio capture: WASAPI loopback and ASIO.
 *
 * Feeds AudioAnalyzer from one of two backends.  Interface in
 * AudioReactiveWin.h; the macOS counterpart is macos/AudioReactiveMac.mm.
 *
 * STRUCTURE, TOP TO BOTTOM
 *   • IASIO ABI declaration    — Steinberg's COM interface, redeclared here so
 *                                the project needs no ASIO SDK
 *   • module state             — the analyzer, the capture thread, the request
 *   • ASIO sample conversion   — five sample formats to float
 *   • ASIO callbacks           — what the driver calls on its own thread
 *   • RunWasapiLoopbackLoop    — the default backend, with device recovery
 *   • RunAsioLoop              — the low-latency backend, falling back to the
 *                                above whenever anything is unavailable
 *   • AudioThreadProc          — the capture thread body
 *   • public functions         — enumeration and lifecycle
 *
 * THREADING.  One capture thread, created in Start and joined in Stop.  The
 * WASAPI path does its own polling on that thread.  The ASIO path instead parks
 * that thread in a sleep loop while the DRIVER calls AsioBufferSwitch on a
 * thread of its own — so in ASIO mode there are two threads in play and the
 * capture thread exists only to keep the session alive and watch the stop flag.
 *
 * THINGS FOUND WHILE DOCUMENTING, all since fixed.  Each is marked at the line
 * it concerns:
 *   1. [FIXED] Selecting ASIO could silently deliver WASAPI loopback instead.
 *      Now recorded as AUDIO_BACKEND_ASIO_FELL_BACK; see GetAudioBackendStatusWin.
 *   2. [FIXED] AsioMessageCallback claimed to support driver reset and
 *      buffer-size change, then did nothing about either.  A reset now reopens
 *      the driver; a buffer-size change is declined, as asio.h advises.
 *   3. [FIXED] That same function returned 1 for kAsioEngineVersion, which
 *      declares ASIO 1.0; it now returns 2.
 *   4. [FIXED] Stop ignored its own wait timeout and could leave a second
 *      capture thread running.  Now honoured; see StopAudioReactiveWin.
 *   5. [FIXED] gAsioSession was a bare pointer shared across threads with no
 *      synchronisation; it is now atomic.
 *   6. [FIXED] A registry string read as ANSI was decoded as UTF-8; it is now
 *      decoded as ANSI (CP_ACP).
 *
 * None of them misbehaved in normal use; finding 2 did once a driver asked for
 * a reset, when audio-reactive mode went quiet.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
/* winsock2.h before windows.h, always. windows.h pulls in the ancient
 * winsock.h, and once that is in, winsock2 collides with it. Nothing here uses
 * sockets; this include exists purely to win that ordering race, most likely
 * because something downstream in the build needs it. */
#include <winsock2.h>
#include <windows.h>
#include <objbase.h>        /* COM: CoCreateInstance, CLSIDFromString */
#include <mmdeviceapi.h>    /* WASAPI device enumeration */
#include <audioclient.h>    /* WASAPI capture */
#include <process.h>        /* _beginthreadex */
#include <cstring>
#include <cmath>
#include <algorithm>
#include <atomic>
#include <vector>
#include <string>

#include "AudioReactiveWin.h"

namespace {

/* ───────────────────────────────────────────────────────────────────────────
 * The ASIO interface, declared by hand.
 *
 * ASIO is Steinberg's low-latency audio API. Its SDK is separately licensed
 * and cannot be vendored here, but an ASIO driver is just a COM object with a
 * documented vtable — so redeclaring that vtable is enough to talk to one with
 * no SDK at all. That is what the block below is.
 *
 * THE HAZARD, and it is worth understanding before touching any of it: the
 * compiler cannot check this against anything. The method order in IASIO IS
 * the ABI. Insert a method, reorder two, or change a signature, and every call
 * after that point dispatches to the wrong driver function with the wrong
 * arguments — no compile error, no link error, just undefined behaviour inside
 * someone else's binary. Treat this declaration as fixed. The same applies to
 * the struct layouts and to the sample-type enum values, which are wire
 * constants rather than arbitrary labels.
 * ─────────────────────────────────────────────────────────────────────────── */
// ── Minimal Steinberg IASIO COM ABI definition (zero external SDK required) ──
/* long, not int32_t, deliberately: these mirror the SDK's own typedefs and
 * long is 32-bit on Windows for both 32- and 64-bit builds. */
typedef long ASIOBool;
typedef double ASIOSampleRate;
typedef long ASIOSampleType;

/* Sample formats, as reported per channel by getChannelInfo. The numeric
 * values are from the ASIO specification and must not be renumbered. Only the
 * five little-endian formats the conversion function below handles are listed;
 * a driver reporting anything else (big-endian, or the MSB-aligned variants)
 * falls through to the default case and produces silence. */
enum {
    ASIOSTInt16LSB   = 16,
    ASIOSTInt24LSB   = 17,
    ASIOSTInt32LSB   = 18,
    ASIOSTFloat32LSB = 19,
    ASIOSTFloat64LSB = 20
};

/* Forward declaration only. ASIOTime carries timestamp and position data that
 * this host does not use, so it is never defined and only ever handled as a
 * pointer passed straight back to the driver. */
struct ASIOTime;

/* The four callbacks a host supplies. The driver calls these on ITS OWN
 * thread, not on anything this file creates. Plain function pointers rather
 * than anything richer, because that is what the ABI specifies. */
struct ASIOCallbacks {
    void (*bufferSwitch)(long doubleBufferIndex, ASIOBool directProcess);
    void (*sampleRateDidChange)(ASIOSampleRate sRate);
    long (*asioMessage)(long selector, long value, void* message, double* opt);
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess);
};

/* One channel's buffer pair. ASIO is double-buffered: the driver fills one
 * half while the host reads the other, and bufferSwitch says which. The host
 * fills in isInput and channelNum; createBuffers fills in the two pointers. */
struct ASIOBufferInfo {
    ASIOBool isInput;
    long     channelNum;
    void*    buffers[2];
};

/* Queried per channel to discover its sample format. The 32-byte name is
 * fixed by the ABI. */
struct ASIOChannelInfo {
    long           channel;
    ASIOBool       isInput;
    ASIOBool       isActive;
    long           channelGroup;
    ASIOSampleType type;
    char           name[32];
};

/* `interface` is a Microsoft macro for `struct`, used here to match how the
 * SDK declares it. Deriving from IUnknown gives the three COM methods that
 * precede these in the vtable; the order below is the ABI, as warned above.
 *
 * A note on the original comment's calling convention claim: x64 Windows has
 * only one calling convention, so __thiscall is a 32-bit concern only. The
 * virtual dispatch is correct either way; the remark is just loose. */
// Standard IASIO vtable (inherits IUnknown; methods use __thiscall on x64/x86)
interface IASIO : public IUnknown {
    virtual ASIOBool init(void* sysHandle) = 0;
    virtual void     getDriverName(char* name) = 0;
    virtual long     getDriverVersion() = 0;
    virtual void     getErrorMessage(char* string) = 0;
    virtual long     start() = 0;
    virtual long     stop() = 0;
    virtual long     getChannels(long* numInputChannels, long* numOutputChannels) = 0;
    virtual long     getLatencies(long* inputLatency, long* outputLatency) = 0;
    virtual long     getBufferSize(long* minSize, long* maxSize, long* preferredSize, long* granularity) = 0;
    virtual long     canSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual long     getSampleRate(ASIOSampleRate* sampleRate) = 0;
    virtual long     setSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual long     getClockSources(void* clocks, long* numSources) = 0;
    virtual long     setClockSource(long reference) = 0;
    virtual long     getSamplePosition(void* sPos, void* tStamp) = 0;
    virtual long     getChannelInfo(ASIOChannelInfo* info) = 0;
    virtual long     createBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize, ASIOCallbacks* callbacks) = 0;
    virtual long     disposeBuffers() = 0;
    virtual long     controlPanel() = 0;
    virtual long     future(long selector, void* opt) = 0;
    virtual long     outputReady() = 0;
};

/* ── Module state ─────────────────────────────────────────────────────────── */
/* gRequestedMode and gRequestedAsio are written by the caller's thread in Start
 * and read by the capture thread, with no synchronisation. That is safe only
 * because of the strict ordering Start imposes: it joins any previous thread
 * first, then writes these, then creates the new thread — and thread creation
 * is itself a synchronisation point, so the writes are visible to the new
 * thread by construction. Preserve that ordering if Start is ever restructured.
 *
 * gAudioStopRequested is LONG rather than bool because it is manipulated with
 * the Interlocked* family, which operates on that width. Single writer (Stop),
 * single reader (the capture loops), which is why a plain flag suffices. */
// ── Shared Engine State ──────────────────────────────────────────────────────
static AudioAnalyzer   gAnalyzer;
static HANDLE          gAudioThread        = NULL;
static LONG            gAudioStopRequested = 0;
static AudioSourceMode gRequestedMode      = AUDIO_SOURCE_OFF;
static char            gRequestedAsio[128] = { 0 };

/* Written from the capture thread as it discovers what it can actually do, and
 * from Start/Stop on the caller's thread. LONG and Interlocked* for the same
 * reason as gAudioStopRequested: it is the width that family operates on, and
 * this one genuinely has more than one writer. */
static LONG            gBackendStatus      = AUDIO_BACKEND_IDLE;

/* Everything one ASIO session needs, gathered so the driver's callback can
 * reach it through a single pointer.
 *
 * `interleaved` is the important member: it is sized ONCE in RunAsioLoop, so
 * AsioBufferSwitch never allocates. That matters because the callback runs on
 * a real-time thread where a heap lock would mean dropouts. (The macOS
 * equivalent in AudioReactiveMac.mm does allocate per buffer and is flagged
 * there; this is how it should be done.) */
// Active ASIO session state (single active driver instance)
struct ActiveAsioSession {
    IASIO*                      driver      = nullptr;
    std::vector<ASIOBufferInfo> bufInfos;
    std::vector<ASIOSampleType> chTypes;
    std::vector<float>          interleaved;
    long                        numChannels = 0;
    long                        bufferSize  = 0;
    double                      sampleRate  = 48000.0;
};

/* FINDING 5, FIXED: shared between the capture thread, which publishes it, and
 * the driver's callback thread, which reads it. It was a bare pointer, formally
 * a data race on every access; it is now atomic, published with release and read
 * with acquire, so everything RunAsioLoop set up before publishing is visible to
 * a callback that sees the pointer.
 *
 * The ordering that was already right still matters: it points at a STACK
 * object in RunAsioLoop, and that function calls disposeBuffers before clearing
 * this, so no callback can still be arriving by the time the stack frame dies. */
static std::atomic<ActiveAsioSession*> gAsioSession{nullptr};

/* Set by the driver's thread when it asks for a reset (kAsioResetRequest), and
 * read and cleared by the capture thread, which then closes the session and opens
 * the driver again (FINDING 2). LONG and Interlocked*, as for gAudioStopRequested. */
static LONG gAsioResetRequested = 0;

/* One sample, any of five ASIO formats, to float in [-1, 1).
 *
 * Called per sample per channel from the driver callback, so it is on the
 * hottest path in the ASIO backend. The switch is on a value that is constant
 * for the life of a channel, so the branch predicts perfectly.
 *
 * Divisors are 2^31 and 2^15 — the magnitude of the most negative value, not
 * the most positive — so full-scale negative maps to exactly -1.0, the
 * conventional asymmetric mapping for signed PCM. Same convention as the
 * integer paths in AudioAnalyzer.cpp.
 *
 * An unrecognised format yields 0.0f rather than garbage: silence is the right
 * failure mode here, since the alternative is reinterpreting bytes under a
 * wrong format and feeding noise into the visuals. */
static void ConvertAsioSampleToFloat(const void* src, ASIOSampleType type, long idx, float& outSample)
{
    switch (type) {
        case ASIOSTFloat32LSB: {
            outSample = static_cast<const float*>(src)[idx];
            break;
        }
        case ASIOSTFloat64LSB: {
            outSample = static_cast<float>(static_cast<const double*>(src)[idx]);
            break;
        }
        case ASIOSTInt32LSB: {
            int32_t v = static_cast<const int32_t*>(src)[idx];
            outSample = static_cast<float>(static_cast<double>(v) / 2147483648.0);
            break;
        }
        case ASIOSTInt24LSB: {
            /* 24-bit is packed three bytes to a sample with no padding, so it
             * cannot be indexed as a type — hence the manual byte arithmetic.
             *
             * The shifts look odd and are correct. The three bytes are placed
             * at bits 8, 16 and 24, leaving the low byte zero, which positions
             * the 24-bit value in the TOP 24 bits of the int32. That makes the
             * sign bit land in the right place, so a negative sample is
             * negative without any explicit sign extension, and it lets the
             * same 2^31 divisor as the 32-bit case be reused. Shifting to the
             * bottom instead would need separate sign handling and a different
             * divisor. */
            const uint8_t* p = static_cast<const uint8_t*>(src) + idx * 3;
            int32_t v = (static_cast<int32_t>(p[0]) << 8) |
                        (static_cast<int32_t>(p[1]) << 16) |
                        (static_cast<int32_t>(p[2]) << 24);
            outSample = static_cast<float>(static_cast<double>(v) / 2147483648.0);
            break;
        }
        case ASIOSTInt16LSB: {
            int16_t v = static_cast<const int16_t*>(src)[idx];
            outSample = static_cast<float>(static_cast<double>(v) / 32768.0);
            break;
        }
        default:
            outSample = 0.0f;
            break;
    }
}

/* THE ASIO CAPTURE CALLBACK. Called by the driver, on the driver's thread,
 * once per buffer. Must not block, allocate, or take a lock.
 *
 * Its job is purely transposition: ASIO hands over one buffer per channel
 * (planar), and AudioAnalyzer wants interleaved, so this walks frame-major and
 * writes channel-minor into the preallocated buffer. */
static void AsioBufferSwitch(long doubleBufferIndex, ASIOBool directProcess)
{
    /* directProcess indicates whether the driver wants the work done inline or
     * deferred. This host always does it inline, so the hint is ignored. */
    (void)directProcess;
    /* Copied to a local once, so the rest of the function is not re-reading a
     * pointer another thread could be clearing mid-callback. */
    ActiveAsioSession* s = gAsioSession.load(std::memory_order_acquire);
    if (!s || s->numChannels <= 0 || s->bufferSize <= 0) return;

    const long frames = s->bufferSize;
    const long chs    = s->numChannels;
    const size_t total = static_cast<size_t>(frames) * static_cast<size_t>(chs);
    /* Silently drops the buffer rather than overrunning. Reachable if a driver
     * changes its buffer size behind the host's back — see the kAsioBufferSizeChange
     * note in AsioMessageCallback, which is exactly the case this guard is
     * covering for. */
    if (s->interleaved.size() < total) return;

    for (long f = 0; f < frames; ++f) {
        for (long c = 0; c < chs; ++c) {
            /* `& 1` on the index because ASIO double-buffers: the driver says
             * which half it has just filled. Masking rather than trusting the
             * value guards against a driver passing something out of range. */
            void* buf = s->bufInfos[static_cast<size_t>(c)].buffers[doubleBufferIndex & 1];
            float val = 0.0f;
            /* A null channel buffer means createBuffers did not provide one;
             * that channel contributes silence rather than being skipped, which
             * keeps the interleaved stride correct. */
            if (buf) {
                ConvertAsioSampleToFloat(buf, s->chTypes[static_cast<size_t>(c)], f, val);
            }
            s->interleaved[static_cast<size_t>(f) * static_cast<size_t>(chs) + static_cast<size_t>(c)] = val;
        }
    }

    gAnalyzer.PushInterleavedFloat(s->interleaved.data(), static_cast<size_t>(frames), static_cast<int>(chs), s->sampleRate);
}

/* The driver telling us its clock changed. Retunes the filter bank, which
 * involves trig and exp inside Reset — heavy for a real-time context, but this
 * fires on a device configuration change rather than per buffer. */
static void AsioSampleRateDidChange(ASIOSampleRate sRate)
{
    ActiveAsioSession* s = gAsioSession.load(std::memory_order_acquire);
    if (s && sRate > 0.0) {
        s->sampleRate = sRate;
        gAnalyzer.Reset(sRate);
    }
}

/* The driver asking the host questions. Selectors are ASIO specification
 * constants, written as literals here because the SDK headers that name them
 * are not available.
 *
 * FINDING 2, FIXED: selectors 3 and 4 both answered 1 and nothing followed, so
 * a driver that asked for a reset (its hardware reconfigured, or its control
 * panel used) carried on against stale buffers, and audio-reactive mode went
 * quiet. A reset request (3) now sets gAsioResetRequested; RunAsioLoop's park
 * sees it, the session is torn down, and AudioThreadProc opens the driver again,
 * as the SDK asks of a host that accepts the request. A buffer-size change (4) is
 * answered 0: asio.h itself says hosts do not support it yet and that drivers
 * should use the reset request instead. kAsioSelectorSupported (1) now answers
 * for the selector asked about, rather than 1 for every one.
 *
 * FINDING 3, FIXED: selector 2 is kAsioEngineVersion, and it returned 1, which
 * declares an ASIO 1.0 host and could lead a driver to withhold the 2.0
 * features, bufferSwitchTimeInfo among them, while selector 7 claimed time-info
 * support. The SDK's asio.h describes the answer as the host's ASIO
 * implementation version, "2 or higher", so it is 2 now, and the two answers
 * agree. */
static long AsioMessageCallback(long selector, long value, void* message, double* opt)
{
    (void)message; (void)opt;
    switch (selector) {
        case 1: // kAsioSelectorSupported: is selector `value` one this host answers?
            return (value == 2 || value == 3 || value == 7) ? 1 : 0;
        case 2: return 2; // kAsioEngineVersion: this host implements ASIO 2.0
        case 3:           // kAsioResetRequest: the capture thread reopens the driver
            InterlockedExchange(&gAsioResetRequested, 1);
            return 1;
        case 7: return 1; // kAsioSupportsTimeInfo
        default: return 0; // kAsioBufferSizeChange (4) among them: see FINDING 2
    }
}

/* The ASIO 2.0 form of the capture callback, carrying timing data. This host
 * has no use for the timing, so it forwards to the plain version and hands the
 * parameter block straight back, which is what the ABI expects. Supplying both
 * means a driver can call whichever it prefers. */
static ASIOTime* AsioBufferSwitchTimeInfo(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess)
{
    AsioBufferSwitch(doubleBufferIndex, directProcess);
    return params;
}

/* Handed to createBuffers. Static storage duration because the driver keeps
 * the pointer for the life of the session — a stack local here would dangle
 * the moment RunAsioLoop's frame moved on. */
static ASIOCallbacks gAsioCallbacks = {
    AsioBufferSwitch,
    AsioSampleRateDidChange,
    AsioMessageCallback,
    AsioBufferSwitchTimeInfo
};

/* Register the calling thread with the Multimedia Class Scheduler Service as
 * "Pro Audio", which is how Windows is told to schedule it like audio work
 * rather than like a background task. Without it, the capture thread competes
 * with everything else and glitches under load.
 *
 * Loaded dynamically rather than linked, so the screensaver still runs where
 * avrt.dll is absent — a stripped or very old Windows install — instead of
 * failing to load at all. Every failure path returns NULL and the caller
 * carries on at normal priority.
 *
 * TWO LEAKS, both minor and both deliberate-looking. The avrt.dll handle is
 * not freed on the success path, so the module stays loaded for the process
 * lifetime; that is arguably correct, since the task registration it returned
 * must outlive the call. The returned HANDLE, though, is discarded by the only
 * caller, so AvRevertMmThreadCharacteristics is never called and the
 * registration leaks once per capture-thread start. Bounded by how often the
 * user toggles audio mode, so it never grows far. */
// ── MMCSS "Pro Audio" Thread Priority Helper (dynamically loaded) ────────────
static HANDLE EnableProAudioThreadPriority(DWORD* outTaskIndex)
{
    *outTaskIndex = 0;
    HMODULE hAvrt = LoadLibraryA("avrt.dll");
    if (!hAvrt) return NULL;
    typedef HANDLE (WINAPI *PFN_AvSetMmThreadCharacteristicsA)(LPCSTR, LPDWORD);
    auto pAvSet = reinterpret_cast<PFN_AvSetMmThreadCharacteristicsA>(
        GetProcAddress(hAvrt, "AvSetMmThreadCharacteristicsA"));
    if (!pAvSet) {
        FreeLibrary(hAvrt);
        return NULL;
    }
    return pAvSet("Pro Audio", outTaskIndex);
}

/* ───────────────────────────────────────────────────────────────────────────
 * WASAPI loopback: the default backend.
 *
 * "Loopback" means capturing what the machine is PLAYING rather than a
 * microphone — note the eRender below, a render endpoint opened for capture.
 * It needs no permission, no hardware and no configuration, which is why this
 * is the default and why most users never change it.
 *
 * TWO NESTED LOOPS, and the distinction is the design.
 *
 * The OUTER loop owns a device. Every failure inside it releases everything,
 * waits, and comes back around to acquire the default endpoint again. That is
 * what makes the screensaver survive the user switching output device,
 * unplugging headphones, or a driver restarting: the session dies, the outer
 * loop rebuilds it, and the only visible effect is a brief inactive period.
 *
 * The INNER loop pumps packets from one live device and exits on the stop flag
 * or on device loss.
 * ─────────────────────────────────────────────────────────────────────────── */
// ── WASAPI System Loopback Capture Loop ──────────────────────────────────────
static void RunWasapiLoopbackLoop(LONG* stopFlag)
{
    IMMDeviceEnumerator* enumerator = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
    /* The enumerator outlives individual devices, so it is created once here
     * and released at the very bottom. If this fails there is no audio
     * subsystem to talk to at all and there is nothing to retry. */
    if (FAILED(hr) || !enumerator) return;

    /* InterlockedCompareExchange with 0 and 0 is an atomic READ: compare
     * against 0 and write 0, which changes nothing either way. An idiom for
     * reading a LONG atomically without a dedicated load, used consistently
     * for the stop flag throughout this file. */
    while (InterlockedCompareExchange(stopFlag, 0, 0) == 0) {
        IMMDevice* device = nullptr;
        /* eRender + the LOOPBACK flag below is the whole trick: an output
         * device, opened to capture its own mix. eConsole asks for the
         * endpoint the user thinks of as "the speakers", rather than the
         * communications or multimedia role. */
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        /* Each of the four setup failures below follows the same shape: mark
         * the analyzer inactive so the visuals stop reacting, wait 500 ms so a
         * persistent failure does not spin the CPU, and retry. No audio device
         * at all is an ordinary state, not an error worth giving up over. */
        if (FAILED(hr) || !device) {
            gAnalyzer.SetInactive();
            Sleep(500);
            continue;
        }

        IAudioClient* audioClient = nullptr;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&audioClient));
        /* Released immediately: the audio client holds its own reference, so
         * the device object is not needed past this point. */
        device->Release();
        if (FAILED(hr) || !audioClient) {
            gAnalyzer.SetInactive();
            Sleep(500);
            continue;
        }

        /* Shared-mode capture must use the mix format exactly — the engine will
         * not convert. Whatever the user has configured in Windows is what
         * arrives, which is why the format detection below has to handle
         * several possibilities rather than assuming one. Allocated by WASAPI,
         * freed with CoTaskMemFree on every path out. */
        WAVEFORMATEX* mixFmt = nullptr;
        hr = audioClient->GetMixFormat(&mixFmt);
        if (FAILED(hr) || !mixFmt) {
            audioClient->Release();
            gAnalyzer.SetInactive();
            Sleep(500);
            continue;
        }

        /* REFERENCE_TIME is in 100-nanosecond units, so 200000 is 20 ms. A
         * request, not a guarantee. Generous for analysis: latency is
         * irrelevant here, and a larger buffer means more tolerance for a late
         * poll before samples are lost. */
        // 20 ms buffer duration (in 100-ns units)
        REFERENCE_TIME hnsBufferDuration = 200000;
        hr = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,            /* never exclusive: must not
                                                  * take the device away from
                                                  * whatever is playing */
            AUDCLNT_STREAMFLAGS_LOOPBACK,        /* capture the render mix */
            hnsBufferDuration,
            0,
            mixFmt,
            nullptr
        );

        IAudioCaptureClient* captureClient = nullptr;
        /* Chained on success so one failure check below covers both calls. */
        if (SUCCEEDED(hr)) {
            hr = audioClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&captureClient));
        }

        if (FAILED(hr) || !captureClient) {
            CoTaskMemFree(mixFmt);
            audioClient->Release();
            gAnalyzer.SetInactive();
            Sleep(500);
            continue;
        }

        /* Work out which of the analyzer's three Push overloads this stream
         * needs. Format detection is two-stage because WAVEFORMATEX cannot
         * express modern multichannel formats: anything beyond basic stereo
         * arrives as WAVE_FORMAT_EXTENSIBLE, where the real format sits in a
         * GUID subformat field and wFormatTag says nothing useful. The cbSize
         * check guards the cast — a structure claiming to be extensible but too
         * short to contain the GUID would otherwise be read out of bounds.
         *
         * In practice the Windows mixer almost always presents 32-bit float, so
         * the first branch of the dispatch further down is the live one. */
        const int channels     = static_cast<int>(mixFmt->nChannels);
        const double sampleRate = static_cast<double>(mixFmt->nSamplesPerSec);
        const int bitsPerSample = static_cast<int>(mixFmt->wBitsPerSample);
        bool isFloat = (mixFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
        if (mixFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFmt);
            isFloat = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
        }

        gAnalyzer.Reset(sampleRate);
        /* A stream that fails to start would leave the inner loop polling a
         * stopped stream, which reads as endless zero-length packets: silent, and
         * indistinguishable from nothing playing. So a failure is treated like
         * the setup failures above: release this session, mark the analyzer
         * inactive, wait, and let the outer loop try the default device again. */
        hr = audioClient->Start();
        if (FAILED(hr)) {
            captureClient->Release();
            CoTaskMemFree(mixFmt);
            audioClient->Release();
            gAnalyzer.SetInactive();
            Sleep(500);
            continue;
        }

        bool deviceLost = false;
        /* INNER LOOP: pump this device until told to stop or it goes away.
         *
         * This polls rather than waiting on an event. Initialize was not given
         * AUDCLNT_STREAMFLAGS_EVENTCALLBACK, so there is nothing to wait on and
         * the Sleep(8) below is the pacing. Against a 20 ms buffer that is
         * comfortable. An event-driven stream would wake only when data is
         * ready and would be tidier, at the cost of more setup; polling is a
         * reasonable choice for analysis that tolerates latency. */
        while (InterlockedCompareExchange(stopFlag, 0, 0) == 0 && !deviceLost) {
            UINT32 packetLength = 0;
            hr = captureClient->GetNextPacketSize(&packetLength);
            /* Any failure on this call means the endpoint is gone — device
             * switched, unplugged, driver restarted. Break out to the outer
             * loop, which will re-acquire whatever the default is now. */
            if (FAILED(hr)) {
                deviceLost = true;
                break;
            }

            /* Nothing queued. Note this is also the steady state when NOTHING
             * IS PLAYING: a loopback stream on a silent system produces no
             * packets rather than packets of silence, so this branch is the
             * common case on an idle machine. */
            if (packetLength == 0) {
                Sleep(8);
                continue;
            }

            /* Drain every queued packet before sleeping again. WASAPI hands
             * over one packet per GetBuffer call, so a single call per poll
             * would fall progressively behind a device producing faster than
             * the 8 ms cadence. */
            while (packetLength > 0) {
                BYTE* data = nullptr;
                UINT32 framesAvailable = 0;
                DWORD flags = 0;
                hr = captureClient->GetBuffer(&data, &framesAvailable, &flags, nullptr, nullptr);
                if (FAILED(hr)) {
                    deviceLost = true;
                    break;
                }

                if (framesAvailable > 0) {
                    /* AUDCLNT_BUFFERFLAGS_SILENT means the engine is telling us
                     * the buffer is silent without bothering to write zeros, so
                     * `data` may be meaningless. Treated as inactive rather
                     * than as zeros, which is the better answer: the visuals
                     * fall back to non-reactive behaviour instead of sitting at
                     * a dead zero. */
                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                        gAnalyzer.SetInactive();
                    } else if (isFloat && bitsPerSample == 32) {
                        gAnalyzer.PushInterleavedFloat(reinterpret_cast<const float*>(data), framesAvailable, channels, sampleRate);
                    } else if (!isFloat && bitsPerSample == 32) {
                        gAnalyzer.PushInterleavedInt32(reinterpret_cast<const int32_t*>(data), framesAvailable, channels, sampleRate);
                    } else if (!isFloat && bitsPerSample == 16) {
                        gAnalyzer.PushInterleavedInt16(reinterpret_cast<const int16_t*>(data), framesAvailable, channels, sampleRate);
                    }
                    /* No else: a 24-bit or 64-bit mix format matches nothing
                     * and is dropped silently. Rare — the Windows mixer
                     * normally presents float32 — but a machine configured for
                     * 24-bit output would get no reaction at all, with nothing
                     * to indicate why. */
                }

                /* Must be called for every successful GetBuffer, including the
                 * silent and unhandled-format cases above, or the engine's
                 * queue is never drained. Hence its position outside the
                 * format dispatch. */
                captureClient->ReleaseBuffer(framesAvailable);
                if (FAILED(captureClient->GetNextPacketSize(&packetLength))) {
                    deviceLost = true;
                    break;
                }
            }
        }

        /* Teardown, in reverse order of creation. Reached on stop and on device
         * loss alike, so there is one path rather than two. */
        audioClient->Stop();
        captureClient->Release();
        CoTaskMemFree(mixFmt);
        audioClient->Release();
        gAnalyzer.SetInactive();

        /* A short settle before re-acquiring. When the default endpoint
         * changes, Windows takes a moment to finish promoting the new one, and
         * asking immediately tends to return the device that just vanished.
         * Skipped when stopping, so Stop is not delayed by it. */
        if (deviceLost && InterlockedCompareExchange(stopFlag, 0, 0) == 0) {
            Sleep(250); // Re-acquire default endpoint after device switch
        }
    }

    enumerator->Release();
}

/* ───────────────────────────────────────────────────────────────────────────
 * ASIO: the low-latency backend, for capturing a hardware INPUT.
 *
 * Unlike the WASAPI path, this function does not pump audio. It sets up a
 * session, hands the driver its callbacks, and then parks in a 25 ms sleep
 * loop watching the stop flag while AsioBufferSwitch runs on the driver's own
 * thread. The sleeping is the point: the capture thread exists to keep the
 * session alive and to notice Stop, nothing more.
 *
 * FALLBACKS. There are four paths below that run WASAPI loopback instead of
 * ASIO - no drivers installed, CoCreateInstance failed, init failed, no input
 * channels. Falling back is the right behaviour, but the two backends are not
 * interchangeable to the user: loopback hears what the machine is playing,
 * ASIO hears a hardware input. So each path now records
 * AUDIO_BACKEND_ASIO_FELL_BACK before handing off, and the settings UI can read
 * it through GetAudioBackendStatusWin. (Previously all four were silent.)
 *
 * One silent substitution remains: an ASIO driver NAME that matches nothing
 * quietly selects the first installed driver instead. That one still runs ASIO,
 * so the status reads AUDIO_BACKEND_ASIO, and nothing reports that it is a
 * different device from the one requested.
 * ─────────────────────────────────────────────────────────────────────────── */
// ── ASIO Capture Session Loop (supports Win11 USB Audio 2.0 ASIO + vendor ASIO) ──
static void RunAsioLoop(const char* targetDriverName, LONG* stopFlag)
{
    auto drivers = EnumerateInstalledAsioDrivers();
    if (drivers.empty()) {
        // Fallback to WASAPI loopback if no ASIO drivers exist on this machine
        InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_ASIO_FELL_BACK);
        RunWasapiLoopbackLoop(stopFlag);
        return;
    }

    /* Default to the first driver, then override by name. Case-insensitive
     * because the name round-trips through the registry and a saved preset,
     * and exact-matching it would be brittle. An unmatched name quietly leaves
     * the first driver selected rather than failing — another silent
     * substitution, though a milder one than the fallbacks above. */
    CLSID chosenClsid = drivers[0].clsid;
    if (targetDriverName && targetDriverName[0]) {
        for (const auto& d : drivers) {
            if (_stricmp(d.name.c_str(), targetDriverName) == 0) {
                chosenClsid = d.clsid;
                break;
            }
        }
    }

    IASIO* asio = nullptr;
    /* The CLSID is passed as BOTH the class and the interface ID, which looks
     * like a mistake and is not. ASIO drivers register their interface under
     * the same GUID as their class, so there is no separate IID to ask for.
     * INPROC_SERVER because an ASIO driver is always an in-process DLL. */
    HRESULT hr = CoCreateInstance(chosenClsid, nullptr, CLSCTX_INPROC_SERVER, chosenClsid, reinterpret_cast<void**>(&asio));
    if (FAILED(hr) || !asio) {
        InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_ASIO_FELL_BACK);
        RunWasapiLoopbackLoop(stopFlag);
        return;
    }

    /* init takes the application window handle, used by some drivers to parent
     * their control panel. Null is acceptable and means no parent — this host
     * never opens the control panel. Note init returns ASIOBool, so zero is
     * failure, unlike the long-returning methods below where zero is success.
     * The two conventions sit side by side in this interface. */
    if (!asio->init(nullptr)) {
        asio->Release();
        InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_ASIO_FELL_BACK);
        RunWasapiLoopbackLoop(stopFlag);
        return;
    }

    long inCh = 0, outCh = 0;
    long minBuf = 0, maxBuf = 0, prefBuf = 256, gran = 0;
    ASIOSampleRate sRate = 48000.0;

    /* Zero inputs means an output-only device — real, and useless here. */
    if (asio->getChannels(&inCh, &outCh) != 0 || inCh <= 0) {
        asio->Release();
        InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_ASIO_FELL_BACK);
        RunWasapiLoopbackLoop(stopFlag);
        return;
    }

    /* Take the driver's preferred buffer size rather than asking for one:
     * preferred is the size the hardware is actually built around, and
     * deviating from it costs latency or is refused outright. minBuf, maxBuf
     * and gran are retrieved and unused — they would matter only if this host
     * negotiated a size. The 256 fallbacks cover a driver that reports
     * nonsense. */
    asio->getBufferSize(&minBuf, &maxBuf, &prefBuf, &gran);
    if (prefBuf <= 0) prefBuf = 256;
    if (asio->getSampleRate(&sRate) != 0 || sRate <= 0.0) sRate = 48000.0;

    /* An interface can present a great many inputs, and the analyzer averages
     * everything it is given into mono — so capturing all 64 channels of a
     * large desk would bury the interesting signal under silent ones. Eight is
     * a pragmatic cap. */
    // Monitor up to 8 input channels (covers stereo + multi-channel loopback pairs)
    long activeCh = std::min<long>(inCh, 8);

    /* A STACK object, published to the callback thread through gAsioSession
     * below. Its lifetime is this function, which is why the teardown ordering
     * at the bottom matters so much: disposeBuffers must stop the callbacks
     * before this frame is left. */
    ActiveAsioSession session;
    session.driver      = asio;
    session.numChannels = activeCh;
    session.bufferSize  = prefBuf;
    session.sampleRate  = sRate;
    session.bufInfos.resize(static_cast<size_t>(activeCh));
    session.chTypes.resize(static_cast<size_t>(activeCh));
    /* The allocation that keeps the callback allocation-free. Sized for the
     * driver's preferred buffer times the channel count, once, here. */
    session.interleaved.resize(static_cast<size_t>(prefBuf) * static_cast<size_t>(activeCh), 0.0f);

    for (long c = 0; c < activeCh; ++c) {
        /* The host fills in what it wants; createBuffers fills in the pointers.
         * Nulling them first is not required but makes a failed createBuffers
         * leave the struct in a state AsioBufferSwitch handles safely. */
        session.bufInfos[static_cast<size_t>(c)].isInput    = 1;
        session.bufInfos[static_cast<size_t>(c)].channelNum = c;
        session.bufInfos[static_cast<size_t>(c)].buffers[0] = nullptr;
        session.bufInfos[static_cast<size_t>(c)].buffers[1] = nullptr;

        /* Each channel can have its own sample format, so the type is cached
         * per channel for the callback to use. The return value is unchecked:
         * on failure ci.type stays value-initialised at 0, which matches no
         * case in ConvertAsioSampleToFloat and yields silence on that channel.
         * A safe degradation, though an unintentional-looking one. */
        ASIOChannelInfo ci{};
        ci.channel = c;
        ci.isInput = 1;
        asio->getChannelInfo(&ci);
        session.chTypes[static_cast<size_t>(c)] = ci.type;
    }

    gAnalyzer.Reset(sRate);
    /* Publication point: after this the driver's thread can reach the session.
     * Everything it reads must already be set up, which is why this line comes
     * after all the initialisation above and before createBuffers below. */
    gAsioSession.store(&session, std::memory_order_release);

    /* Nested rather than early-returning, so the cleanup below runs on every
     * path. Zero is success for both calls — the opposite of init above. */
    if (asio->createBuffers(session.bufInfos.data(), activeCh, prefBuf, &gAsioCallbacks) == 0) {
        if (asio->start() == 0) {
            /* The park. All real work is happening on the driver's thread; this
             * one only watches for Stop and for the driver asking for a reset
             * (FINDING 2), which ends the session so AudioThreadProc can open the
             * driver again. 25 ms sets the worst-case shutdown latency,
             * comfortably inside the 2.5 s that Stop waits. */
            while (InterlockedCompareExchange(stopFlag, 0, 0) == 0 &&
                   InterlockedCompareExchange(&gAsioResetRequested, 0, 0) == 0) {
                Sleep(25);
            }
            asio->stop();
        }
        asio->disposeBuffers();
    }

    /* Order is critical and correct: disposeBuffers above guarantees no further
     * callbacks, so clearing the pointer and letting the stack frame die cannot
     * race with one. Reversing these two would open exactly that window. */
    gAsioSession.store(nullptr, std::memory_order_release);
    gAnalyzer.SetInactive();
    asio->Release();
}

/* The capture thread body. Picks a backend from the request globals and stays
 * inside it until the stop flag is set. */
static unsigned __stdcall AudioThreadProc(void* arg)
{
    (void)arg;
    /* COM must be initialised per thread, and both backends create COM objects.
     * APARTMENTTHREADED suits ASIO drivers, which commonly assume an STA; WASAPI
     * is happy either way, though MTA is the more usual choice for it. One
     * apartment model has to serve both, and this is the conservative pick.
     *
     * The result is kept so CoUninitialize is called only if this thread was the
     * one that initialised successfully. */
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    DWORD taskIdx = 0;
    /* Return value discarded — see the leak note on this function. */
    EnableProAudioThreadPriority(&taskIdx);

    /* Optimistic: assume the requested backend works, and let RunAsioLoop
     * downgrade to ASIO_FELL_BACK if it cannot. Set before dispatching so the
     * status is meaningful while the backend is still negotiating. */
    InterlockedExchange(&gBackendStatus,
        (gRequestedMode == AUDIO_SOURCE_ASIO) ? AUDIO_BACKEND_ASIO
                                              : AUDIO_BACKEND_WASAPI_LOOPBACK);

    if (gRequestedMode == AUDIO_SOURCE_ASIO) {
        /* A driver's reset request ends the session (FINDING 2): open the driver
         * again, unless Stop has been asked for meanwhile. The short wait lets the
         * driver settle, and bounds the churn from one that asks again at once. */
        for (;;) {
            InterlockedExchange(&gAsioResetRequested, 0);
            RunAsioLoop(gRequestedAsio, &gAudioStopRequested);
            if (InterlockedCompareExchange(&gAsioResetRequested, 0, 0) == 0 ||
                InterlockedCompareExchange(&gAudioStopRequested, 0, 0) != 0) {
                break;
            }
            Sleep(100);
        }
    } else if (gRequestedMode == AUDIO_SOURCE_WASAPI_LOOPBACK) {
        RunWasapiLoopbackLoop(&gAudioStopRequested);
    }

    /* Back to idle on the way out. Note Stop may already have set WEDGED, but
     * reaching this line means the thread DID exit, so idle is correct and
     * overwriting is what we want. */
    InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_IDLE);
    /* AUDIO_SOURCE_OFF reaches neither branch and the thread exits at once.
     * Start does not create a thread in that case anyway, so this is belt and
     * braces. */

    gAnalyzer.SetInactive();
    if (SUCCEEDED(hrCom)) {
        CoUninitialize();
    }
    return 0;
}

} // namespace

/* Enumerate installed ASIO drivers from the registry.
 *
 * Reads rather than probes, so it is cheap enough to call when the settings
 * dialog opens. Registration lives under HKLM\SOFTWARE\ASIO, one subkey per
 * driver, each carrying a CLSID string and usually a Description.
 *
 * KEY_WOW64_64KEY is essential: without it a 32-bit build is redirected to the
 * WOW6432Node view and sees only 32-bit driver registrations, so a 64-bit
 * driver would be invisible. Forcing the 64-bit view makes both builds see the
 * same list.
 *
 * An empty result is the normal case on a machine with no audio interface and
 * is not an error. */
std::vector<AsioDriverDescriptor> EnumerateInstalledAsioDrivers()
{
    std::vector<AsioDriverDescriptor> list;
    HKEY hAsioRoot = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\ASIO", 0, KEY_READ | KEY_WOW64_64KEY, &hAsioRoot) != ERROR_SUCCESS) {
        return list;
    }

    char subKeyName[128];
    /* Unbounded loop ending on the first enumeration failure, which is how
     * RegEnumKeyExA signals the end (ERROR_NO_MORE_ITEMS). */
    for (DWORD idx = 0; ; ++idx) {
        /* Reset every iteration — RegEnumKeyExA treats this as in/out, writing
         * back the length it produced. Hoisting it out of the loop is a classic
         * way to break this after the first long key name. */
        DWORD nameLen = sizeof(subKeyName);
        if (RegEnumKeyExA(hAsioRoot, idx, subKeyName, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }

        HKEY hDrvKey = NULL;
        if (RegOpenKeyExA(hAsioRoot, subKeyName, 0, KEY_READ | KEY_WOW64_64KEY, &hDrvKey) == ERROR_SUCCESS) {
            char clsidStr[64] = { 0 };
            DWORD clsidSize = sizeof(clsidStr);
            DWORD type = 0;
            /* The type check matters: a key could hold a CLSID value of some
             * other type, and handing non-string bytes to CLSIDFromString would
             * be reading whatever happened to be there. */
            if (RegQueryValueExA(hDrvKey, "CLSID", nullptr, &type, reinterpret_cast<LPBYTE>(clsidStr), &clsidSize) == ERROR_SUCCESS &&
                type == REG_SZ)
            {
                /* FINDING 6, FIXED: the value is read with the ANSI API, so it is
                 * in the system code page, and it is now decoded as such
                 * (CP_ACP); it was decoded as CP_UTF8. That never mattered for a
                 * CLSID, which is pure ASCII, but the pattern would have been
                 * wrong for a value such as the Description below. */
                wchar_t wClsid[64] = { 0 };
                MultiByteToWideChar(CP_ACP, 0, clsidStr, -1, wClsid, 64);
                CLSID clsid{};
                /* A driver whose CLSID will not parse is skipped entirely —
                 * there would be nothing to instantiate it with. */
                if (SUCCEEDED(CLSIDFromString(wClsid, &clsid))) {
                    char desc[128] = { 0 };
                    DWORD descSize = sizeof(desc);
                    /* Prefer the human-readable Description for the UI, and
                     * fall back to the raw subkey name when it is missing,
                     * the wrong type, or empty. Many drivers register both
                     * identically; some leave Description out. */
                    if (RegQueryValueExA(hDrvKey, "Description", nullptr, &type, reinterpret_cast<LPBYTE>(desc), &descSize) != ERROR_SUCCESS ||
                        type != REG_SZ || !desc[0])
                    {
                        /* strncpy with size-1 is safe here only because desc
                         * was zero-initialised, so the final byte is already a
                         * terminator. */
                        strncpy(desc, subKeyName, sizeof(desc) - 1);
                    }
                    list.push_back(AsioDriverDescriptor{ desc, clsid });
                }
            }
            RegCloseKey(hDrvKey);
        }
    }

    RegCloseKey(hAsioRoot);
    return list;
}

void StartAudioReactiveWin(AudioSourceMode mode, const char* asioDriverName, float gain)
{
    /* Unconditional stop first, which makes Start idempotent and means the
     * caller never has to pair it with a Stop. It also establishes the
     * ordering the unsynchronised request globals depend on — see the note on
     * them above — by joining any previous thread before they are written. */
    StopAudioReactiveWin();

    /* FIX 2, second half. If Stop could not join the previous capture thread it
     * leaves gAudioThread set, and starting another here would mean two threads
     * feeding one analyzer with the older one never stopping. Refuse instead.
     * The status stays WEDGED so the dialog can explain why audio is
     * unavailable until the screensaver is restarted. */
    if (gAudioThread) {
        return;
    }

    /* Set before the thread exists, so the first buffer is already at the
     * user's gain rather than at the default. */
    gAnalyzer.SetGain(gain);

    if (mode == AUDIO_SOURCE_OFF) {
        gRequestedMode = AUDIO_SOURCE_OFF;
        return;
    }

    gRequestedMode = mode;
    /* Copied into fixed storage rather than kept as a pointer: the caller's
     * string may not outlive this call, and the capture thread reads it later.
     * The explicit terminator is required because strncpy does not add one when
     * the source fills the buffer. A driver name longer than 127 characters is
     * truncated and will then fail to match in RunAsioLoop, falling back to the
     * first driver. */
    if (asioDriverName && asioDriverName[0]) {
        strncpy(gRequestedAsio, asioDriverName, sizeof(gRequestedAsio) - 1);
        gRequestedAsio[sizeof(gRequestedAsio) - 1] = '\0';
    } else {
        gRequestedAsio[0] = '\0';
    }

    /* Clear the flag before creating the thread, or a stale 1 from the previous
     * session would make the new thread exit immediately. */
    InterlockedExchange(&gAudioStopRequested, 0);
    /* _beginthreadex rather than CreateThread because this thread runs C
     * runtime code; CreateThread would skip the per-thread CRT setup. The
     * return value is unchecked — a failure leaves gAudioThread null, which
     * Stop handles, so the feature silently does nothing. */
    gAudioThread = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, AudioThreadProc, nullptr, 0, nullptr));
}

void StopAudioReactiveWin()
{
    if (!gAudioThread) return;
    InterlockedExchange(&gAudioStopRequested, 1);
    /* FIX 2. The result is now checked. On timeout the thread is still alive,
     * so the handle is deliberately LEAKED rather than closed underneath it,
     * and gAudioThread is left set so Start will refuse to create a second
     * capture thread. One leaked handle per wedged driver, bounded by how often
     * that happens, is a far better outcome than two threads pushing into one
     * analyzer with no way to stop either.
     *
     * 2.5 s is generous: the WASAPI loop checks the stop flag every 8 ms and
     * the ASIO loop every 25 ms, so a timeout means a driver is stuck inside
     * stop() or disposeBuffers(), not that the budget was too tight. */
    if (WaitForSingleObject(gAudioThread, 2500) != WAIT_OBJECT_0) {
        gAnalyzer.SetInactive();
        InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_WEDGED);
        return;
    }

    CloseHandle(gAudioThread);
    gAudioThread = NULL;
    gAnalyzer.SetInactive();
    InterlockedExchange(&gBackendStatus, AUDIO_BACKEND_IDLE);
}

/* Both safe from any thread. Gain is atomic inside the analyzer, and GetFrame
 * is the lock-free read described at length in AudioAnalyzer.cpp — which is
 * what lets the render thread call this one every frame with no coordination
 * with the capture thread at all. */
void SetAudioReactiveGainWin(float gain)
{
    gAnalyzer.SetGain(gain);
}

/* Read the status with the same atomic-read idiom used for the stop flag:
 * InterlockedCompareExchange against 0 and 0 changes nothing and returns the
 * current value. */
AudioBackendStatus GetAudioBackendStatusWin()
{
    return static_cast<AudioBackendStatus>(
        InterlockedCompareExchange(&gBackendStatus, 0, 0));
}

AudioReactiveFrame GetAudioReactiveFrameWin()
{
    return gAnalyzer.GetFrame();
}
