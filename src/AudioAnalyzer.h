/* AudioAnalyzer.h — Platform-independent audio feature extraction for the
 * audio-reactive mode.
 *
 * Takes raw PCM from whatever capture backend the platform provides and reduces
 * it to five numbers the simulation can modulate itself with.  It defines:
 *   • AudioReactiveFrame — the published snapshot: bass, mid, treble, overall,
 *                          beat pulse, and whether capture is live
 *   • AudioAnalyzer      — the analyzer itself: filter bank, envelope
 *                          followers, automatic gain control, beat detection
 *   • AudioAnalyzer::Biquad — the second-order IIR section the filter bank is
 *                          built from
 *
 * No platform headers here.  AudioReactiveWin.cpp (WASAPI / ASIO) and
 * AudioReactiveMac.mm (AVAudioEngine) own the capture and feed this class;
 * Flurry.cpp consumes GetFrame() once per frame.
 *
 * TWO THREADS, ONE OBJECT.  This is the thing to hold in mind while reading.
 * The Push* methods and everything they touch run on the audio callback
 * thread, which must never block — a stall there is an audible dropout.  The
 * render thread only ever calls GetFrame().  The split is marked below: the
 * envelope and AGC members are audio-thread-only and are plain doubles with no
 * synchronisation, which is correct precisely because nothing else reads them.
 * Only m_gain, m_seq and m_published cross the boundary, with m_writing and
 * m_lastPublishNs (C12.19.2026b, 2026-12-20): see the notes on those two below.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

/* One analysis snapshot, published by the audio thread and copied by the
 * render thread.  Plain data, trivially copyable, which is what lets GetFrame
 * return it by value.
 *
 * Note the "1.0+" in the band comments: these are NOT clamped to 1.0.  After
 * automatic gain control a loud transient can overshoot, and consumers are
 * expected to cope — so treat 1.0 as nominal full scale rather than a ceiling,
 * and clamp at the point of use if a parameter needs a hard bound. */
struct AudioReactiveFrame {
    float bass;       // 0.0 .. 1.0+ (20 - 250 Hz smoothed energy)
    float mid;        // 0.0 .. 1.0+ (250 Hz - 4 kHz smoothed energy)
    float treble;     // 0.0 .. 1.0+ (4 - 16 kHz smoothed energy)
    float overall;    // 0.0 .. 1.0+ combined RMS energy
    float beatPulse;  // 0.0 .. 1.0  transient onset decay
    /* The reason the simulation needs more than "all bands are zero": silence
     * and no-capture-at-all look identical in the numbers but should not look
     * identical on screen.  False here means fall back to non-reactive
     * behaviour rather than freezing at zero. */
    bool  active;     // true when audio capture is running and receiving signal
};

class AudioAnalyzer {
public:
    AudioAnalyzer();

    /* Reset clears all filter and envelope state and reconfigures for a new
     * sample rate.  Call it when capture starts or the device changes; the
     * Push* methods also pass their own sampleRate each call so a mid-stream
     * change is noticed rather than silently detuning the filters. */
    void Reset(double sampleRate = 48000.0);
    /* Stored as an atomic so the settings UI can change it live without
     * touching anything the audio thread owns outright. */
    void SetGain(float gain); // 0.25 .. 2.50 (default 1.0)

    /* Three input formats because three backends deliver three things: WASAPI
     * loopback hands over float32, most ASIO drivers int32, and older ones
     * int16.  Converting at the edge keeps every stage downstream working in
     * one representation.
     *
     * All three take INTERLEAVED samples and a channel count, and downmix to
     * mono internally — the analysis is monophonic, so stereo width is
     * discarded before any filtering happens. frameCount is frames, not
     * samples: the buffer holds frameCount * channels values. */

    // Interleaved float32 PCM (-1.0 .. +1.0) from WASAPI, ASIO, or CoreAudio
    void PushInterleavedFloat(const float* samples, size_t frameCount, int channels, double sampleRate);

    // Interleaved 32-bit signed integer PCM (common in ASIO drivers: ASIOSTInt32LSB)
    void PushInterleavedInt32(const int32_t* samples, size_t frameCount, int channels, double sampleRate);

    // Interleaved 16-bit signed integer PCM (fallback for legacy drivers)
    void PushInterleavedInt16(const int16_t* samples, size_t frameCount, int channels, double sampleRate);

    /* Publishes a frame with active = false. Distinct from simply not calling
     * Push: it tells the render thread to stop reacting, rather than leaving
     * it to act on an increasingly stale last frame. */
    // Called when capture stops or encounters silence/error
    void SetInactive();

    /* Read side of the thread boundary. Returns by value, so the caller gets a
     * stable copy rather than a reference into state the audio thread is still
     * writing. m_seq exists to make that copy coherent — see the note on
     * m_published below. */
    // Lock-free snapshot read from render thread
    AudioReactiveFrame GetFrame() const;

    /* One second-order IIR section. Three of these make the filter bank.
     *
     * Process implements transposed direct form II: the output depends on the
     * current input and two stored state values, and the state is updated
     * using the output just computed. That form is chosen over the direct
     * implementation because it needs only two state variables per section and
     * behaves better numerically at the low corner frequencies this uses — a
     * 250 Hz corner at 48 kHz is a very short distance around the unit circle,
     * which is where naive forms lose precision.
     *
     * The a0 coefficient is absent because the coefficients are pre-normalised
     * so a0 == 1, which removes a division from the inner loop. Note also the
     * sign convention: a1 and a2 are SUBTRACTED in Process, so they are stored
     * as the positive denominator coefficients. Anyone computing coefficients
     * from a cookbook that assumes the other sign will get an unstable filter.
     *
     * No state is shared between sections, and all of it is audio-thread-only.
     * ResetState clears the history without disturbing the coefficients, which
     * is what you want on a discontinuity in the stream rather than a change of
     * sample rate. */
    struct Biquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0;   /* numerator (feed-forward) */
        double a1 = 0.0, a2 = 0.0;             /* denominator (feedback) */
        double z1 = 0.0, z2 = 0.0;             /* delay state */

        void ResetState() { z1 = 0.0; z2 = 0.0; }
        double Process(double x) {
            double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

private:
    /* ConfigureFilters recomputes the three sections' coefficients for a
     * sample rate. ProcessMonoSample runs one downmixed sample through the
     * bank and advances every envelope. PublishBlock writes the result out to
     * m_published once per buffer rather than once per sample — the render
     * thread reads at frame rate, so per-sample publishing would be thousands
     * of pointless stores. */
    void ConfigureFilters(double sampleRate);
    void ProcessMonoSample(double mono);
    void PublishBlock(size_t frameCount);
    /* Reset and SetInactive without taking m_writing: for callers that already hold it
     * (a Push that notices a change of sample rate, and Reset itself). */
    void ResetLocked(double sampleRate);
    void SetInactiveLocked();

    double m_sampleRate = 48000.0;
    /* The filter bank: three parallel paths splitting the mono signal into the
     * three bands of AudioReactiveFrame. The band edges here are the authority
     * for the ranges quoted in that struct's comments. */
    Biquad m_lowPass;      // < 250 Hz
    Biquad m_bandPassMid;  // 250 Hz - 4000 Hz
    Biquad m_highPass;     // > 4000 Hz

    /* Everything from here to m_beatDecay is written only by the audio thread
     * and read only by it, which is why none of it is atomic.
     *
     * The m_env* values are envelope followers: rectified band energy smoothed
     * with a fast attack and a slow release (m_attCoeff, m_relCoeff), so a hit
     * registers immediately and then decays rather than flickering off between
     * samples. m_slowEnergy is a much longer average (m_slowCoeff) that serves
     * as the reference a transient is judged against — a beat is current energy
     * well above the running average, which is what makes the detection work on
     * both a quiet passage and a loud one.
     *
     * m_agcPeak is the automatic gain control's running estimate of peak level,
     * bleeding down by m_agcDecay so the analyzer re-normalises when the
     * material gets quieter. The initialiser of 0.08 is a floor, not a
     * measurement: starting at zero would make the first division by it
     * explode, and an unreasonably small floor would make the opening moments
     * of quiet audio read as full scale.
     *
     * m_beatPulse is the published pulse decaying at m_beatDecay. */
    // Envelope & AGC state (audio thread only)
    double m_envBass    = 0.0;
    double m_envMid     = 0.0;
    double m_envTreble  = 0.0;
    double m_envOverall = 0.0;
    double m_slowEnergy = 0.0;
    double m_agcPeak    = 0.08;
    double m_beatPulse  = 0.0;

    /* Per-sample smoothing coefficients, all derived from the sample rate in
     * ConfigureFilters. They are zero here rather than at sensible defaults
     * because Reset/ConfigureFilters is expected to run before any audio
     * arrives; a Push on a never-configured analyzer would smooth with
     * coefficient zero. */
    double m_attCoeff     = 0.0;
    double m_relCoeff     = 0.0;
    double m_slowCoeff    = 0.0;
    double m_agcDecay     = 0.0;
    double m_beatDecay    = 0.0;

    /* The three members that cross the thread boundary.
     *
     * m_gain is written by the UI and read by the audio thread.
     *
     * m_seq and m_published together are a sequence-counter handoff: the
     * reader can tell whether the struct it copied was torn by a concurrent
     * write, because m_published itself is NOT atomic and a copy of it is not
     * one indivisible operation. The pattern only holds if the writer bumps
     * m_seq both before and after the store and the reader checks it both
     * before and after the copy, retrying on a mismatch or an odd value. That
     * discipline lives in PublishBlock and GetFrame, not here — worth reading
     * both in AudioAnalyzer.cpp before relying on it, since the type
     * declarations alone cannot show whether the protocol is actually
     * followed. The payoff is that the audio thread never blocks and never
     * takes a lock the render thread could be holding. */
    std::atomic<float>    m_gain{1.0f};
    std::atomic<uint32_t> m_seq{0};
    AudioReactiveFrame    m_published{};

    /* One writer at a time (C12.19.2026b, 2026-12-20, from Gemini's review). The
     * sequence counter above assumes a single writer, but Reset and SetInactive can be
     * called from another thread than the audio callback's: the Mac's capture queue
     * tears down and restarts there while a callback from the engine it just stopped
     * may still be inside Push, and a Windows ASIO driver may report a sample-rate
     * change on a thread of its own. So a Push that finds a write under way drops its
     * buffer rather than wait (the audio thread never blocks), and Reset and
     * SetInactive wait the few microseconds a Push takes. */
    std::atomic<bool>     m_writing{false};
    /* When the last frame was published, in steady-clock nanoseconds. GetFrame treats
     * a frame as inactive once nothing has been published for half a second, so audio
     * that simply stops arriving (a device unplugged or gone to sleep without the
     * capture code noticing) stops the reaction rather than freezing it on the last
     * frame. Silence that keeps arriving is unaffected: PublishBlock's noise-floor
     * gate already publishes it inactive. */
    std::atomic<int64_t>  m_lastPublishNs{0};
};
