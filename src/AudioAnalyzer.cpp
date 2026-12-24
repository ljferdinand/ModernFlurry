/* AudioAnalyzer.cpp — Implementation of the audio feature extractor.
 *
 * Turns a stream of PCM into the five numbers in AudioReactiveFrame.  The
 * chain, in order, is:
 *
 *   downmix to mono  ->  three parallel biquad bands  ->  envelope followers
 *   ->  automatic gain control  ->  onset detection  ->  publish a snapshot
 *
 * Everything from the Push* entry points down to PublishBlock runs on the
 * audio callback thread.  GetFrame, at the bottom, is the only thing the
 * render thread touches.  See the thread note in AudioAnalyzer.h.
 *
 * The anonymous namespace at the top holds the filter coefficient maths, kept
 * out of the class because it is pure arithmetic with no state.
 *
 * TWO THINGS FOUND WHILE DOCUMENTING THIS FILE, neither changed:
 *
 *   1. The band edges here do not match the ones annotated in AudioAnalyzer.h.
 *      The header advertises 20-250 / 250-4000 / 4000-16000 Hz; the filters
 *      below are a 240 Hz low pass, a bandpass CENTRED at 1200 Hz with Q 0.65
 *      (so roughly 280-2100 Hz at -3 dB), and a 4200 Hz high pass with no
 *      upper limit at all.  The header's figures are nominal intent, not what
 *      the code implements.  Detail at ConfigureFilters.
 *
 *   2. The sequence-counter handoff in PublishBlock / GetFrame has the right
 *      shape but two formal holes in its memory ordering.  It will work on
 *      x86 and ARM as compiled today.  Detail at PublishBlock.
 *
 * Neither is a bug you would see on screen, which is exactly why both are
 * worth writing down rather than fixing quietly.
 */
#include "AudioAnalyzer.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

/* MSVC does not define M_PI unless _USE_MATH_DEFINES is set before <cmath>,
 * and this file is compiled on both toolchains. Defining it here is simpler
 * than managing that macro across platforms. */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace {

/* The three factory functions below are the Audio EQ Cookbook formulas (Robert
 * Bristow-Johnson), the standard way to get biquad coefficients for a given
 * corner frequency and Q. They share a preamble worth reading once:
 *
 *   w0    - the corner frequency as an angle, radians per sample. This is why
 *           every filter must be rebuilt when the sample rate changes: the same
 *           Hz value is a different angle at a different fs.
 *   alpha - sets the bandwidth, derived from Q. Larger Q means smaller alpha
 *           means a sharper, more resonant filter.
 *   a0    - the normalising divisor. Every coefficient is divided by it here so
 *           that Biquad::Process needs no division at run time, which is what
 *           lets the header omit an a0 member entirely.
 *
 * Note the sign convention on a1 and a2: they are stored exactly as the
 * cookbook gives them, and Biquad::Process SUBTRACTS them. Coefficients taken
 * from a source using the opposite convention would produce an unstable filter.
 *
 * Each returns by value; the compiler elides the copy. These are called only
 * from ConfigureFilters, so never in the per-sample path. */

AudioAnalyzer::Biquad MakeLowPass(double fs, double fc, double q)
{
    AudioAnalyzer::Biquad b;
    double w0 = 2.0 * M_PI * fc / fs;
    double cosw = std::cos(w0);
    double sinw = std::sin(w0);
    double alpha = sinw / (2.0 * q);
    double a0 = 1.0 + alpha;
    /* Low pass numerator: (1-cos) scaled, symmetric about b1. The b0/b1/b2
     * ratio of 1:2:1 is the signature of a second-order low pass - it puts a
     * double zero at Nyquist, so the response rolls off to nothing there. */
    b.b0 = ((1.0 - cosw) * 0.5) / a0;
    b.b1 = (1.0 - cosw) / a0;
    b.b2 = ((1.0 - cosw) * 0.5) / a0;
    b.a1 = (-2.0 * cosw) / a0;
    b.a2 = (1.0 - alpha) / a0;
    return b;
}

AudioAnalyzer::Biquad MakeHighPass(double fs, double fc, double q)
{
    AudioAnalyzer::Biquad b;
    double w0 = 2.0 * M_PI * fc / fs;
    double cosw = std::cos(w0);
    double sinw = std::sin(w0);
    double alpha = sinw / (2.0 * q);
    double a0 = 1.0 + alpha;
    /* High pass is the low pass with the numerator mirrored: 1:-2:1 instead of
     * 1:2:1, which moves the double zero to DC. The denominator is identical,
     * which is why both share the same a1/a2 lines. */
    b.b0 = ((1.0 + cosw) * 0.5) / a0;
    b.b1 = -(1.0 + cosw) / a0;
    b.b2 = ((1.0 + cosw) * 0.5) / a0;
    b.a1 = (-2.0 * cosw) / a0;
    b.a2 = (1.0 - alpha) / a0;
    return b;
}

AudioAnalyzer::Biquad MakeBandPass(double fs, double fCenter, double q)
{
    AudioAnalyzer::Biquad b;
    double w0 = 2.0 * M_PI * fCenter / fs;
    double cosw = std::cos(w0);
    double sinw = std::sin(w0);
    double alpha = sinw / (2.0 * q);
    double a0 = 1.0 + alpha;
    /* Band pass, constant-peak-gain variant: zeros at both DC and Nyquist
     * (b1 == 0, b0 == -b2), unity gain at the centre frequency.
     *
     * Worth knowing when reading ConfigureFilters: for a band pass Q is
     * f0/bandwidth, so a LOW Q here means a WIDE band, which is the opposite of
     * the intuition that low Q means a gentle filter. The Q of 0.65 used below
     * is deliberately wide. */
    b.b0 = alpha / a0;
    b.b1 = 0.0;
    b.b2 = -alpha / a0;
    b.a1 = (-2.0 * cosw) / a0;
    b.a2 = (1.0 - alpha) / a0;
    return b;
}

/* Clamp to [0, 1.5] and narrow to float.
 *
 * The ceiling is 1.5, not 1.0, which is what the "0.0 .. 1.0+" annotations in
 * AudioReactiveFrame are pointing at. Headroom above nominal full scale is
 * deliberate: a transient that overshoots should read as louder than one that
 * merely reaches full scale, so the visuals can respond to it. Consumers that
 * need a hard 0-1 bound must clamp again themselves.
 *
 * The first test is written !(v > 0.0) rather than v <= 0.0 so that NaN, which
 * fails every comparison, also maps to 0 instead of falling through to the cast.
 * ProcessMonoSample guards the input against NaN; this catches one arising later
 * in the chain, in any value passed through here. */
inline float ClampUnit(double v)
{
    if (!(v > 0.0)) return 0.0f;
    if (v >= 1.5) return 1.5f;
    return static_cast<float>(v);
}

/* The steady clock in nanoseconds, for m_lastPublishNs. Cheap enough for the audio
 * thread on both platforms (mach_absolute_time, QueryPerformanceCounter), and never
 * set back, unlike the wall clock. */
inline int64_t SteadyNowNs()
{
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

/* How long a published frame stays live without another (see m_lastPublishNs in
 * AudioAnalyzer.h). Buffers arrive every 10 to 100 ms on every backend, so half a
 * second only ever passes when the audio has stopped arriving. */
constexpr int64_t kStaleNs = 500000000;

} // namespace

AudioAnalyzer::AudioAnalyzer()
{
    /* 48 kHz is a guess that Reset will correct: every Push* compares the rate
     * it was handed against m_sampleRate and reconfigures on a mismatch, so
     * constructing with the wrong rate costs one reset rather than a session of
     * detuned filters. */
    Reset(48000.0);
}

void AudioAnalyzer::Reset(double sampleRate)
{
    /* Waits out a Push in progress on the audio thread (m_writing in AudioAnalyzer.h):
     * this may be called from another thread, and only one writer may run at a time. */
    while (m_writing.exchange(true, std::memory_order_acquire)) std::this_thread::yield();
    ResetLocked(sampleRate);
    m_writing.store(false, std::memory_order_release);
}

void AudioAnalyzer::ResetLocked(double sampleRate)
{
    /* Clamped because the rate arrives from a driver, and a bad or zero value
     * would divide by zero in w0 and poison every coefficient with NaN. The
     * bounds are generous on purpose: 8 kHz covers telephony-grade inputs,
     * 384 kHz covers high-rate ASIO hardware. */
    if (sampleRate < 8000.0)   sampleRate = 8000.0;
    if (sampleRate > 384000.0) sampleRate = 384000.0;
    m_sampleRate = sampleRate;

    ConfigureFilters(sampleRate);

    /* Clear every follower. Note this zeroes the filters' coefficients' inputs
     * but NOT Biquad::z1/z2 - ConfigureFilters assigns whole new Biquad values
     * above, and those are default-constructed with zero state, so the delay
     * lines are cleared as a side effect of being replaced. */
    m_envBass    = 0.0;
    m_envMid     = 0.0;
    m_envTreble  = 0.0;
    m_envOverall = 0.0;
    m_slowEnergy = 0.0;
    m_agcPeak    = 0.08;
    m_beatPulse  = 0.0;

    /* Publish an inactive frame immediately, so the render thread does not keep
     * reacting to the last frame from before the reset. Brief: the next
     * PublishBlock replaces it. */
    SetInactiveLocked();
}

void AudioAnalyzer::ConfigureFilters(double fs)
{
    /* MISNAMED: the Nyquist frequency is fs/2, not fs*0.45. This is 90% of
     * Nyquist, used as a ceiling on corner frequencies. The margin matters
     * because the bilinear transform behind the cookbook formulas warps badly
     * as the corner approaches Nyquist, so a 4200 Hz high pass at an 8 kHz
     * sample rate would be both wrong and possibly unstable. Clamping keeps the
     * filters well-behaved at low rates at the cost of the bands no longer
     * meaning what they say - which at 8 kHz they cannot anyway. */
    double nyquist = fs * 0.45;
    /* THESE DO NOT MATCH THE HEADER. AudioAnalyzer.h annotates the three bands
     * as < 250 Hz, 250 Hz - 4 kHz, and > 4 kHz, and AudioReactiveFrame quotes
     * 20-250 / 250-4000 / 4000-16000. What is actually built:
     *
     *   bass   - low pass at 240 Hz, Q 0.707 (Butterworth, maximally flat).
     *            Close enough to the advertised figure.
     *   mid    - band pass CENTRED at 1200 Hz with Q 0.65. Since Q is
     *            f0/bandwidth for a band pass, the bandwidth is about 1850 Hz,
     *            putting the -3 dB points near 280 Hz and 2100 Hz. The
     *            advertised upper edge of 4 kHz is roughly an octave high.
     *   treble - high pass at 4200 Hz, Q 0.707, with NO upper limit. The
     *            advertised "4 - 16 kHz" has no 16 kHz rolloff; the real upper
     *            bound is Nyquist, so at 96 kHz this band includes content up
     *            to 48 kHz.
     *
     * None of this is visible as a defect - the bands overlap and leak either
     * way, and the output drives a particle system rather than a meter. But the
     * header states the ranges with more precision than the code delivers, and
     * anyone tuning the response from those numbers would be working from the
     * wrong figures. Left alone because changing either the filters or the
     * comments alters what someone else may already have tuned against. */
    m_lowPass     = MakeLowPass(fs, std::min(240.0, nyquist), 0.707);
    m_bandPassMid = MakeBandPass(fs, std::min(1200.0, nyquist), 0.65);
    m_highPass    = MakeHighPass(fs, std::min(4200.0, nyquist), 0.707);

    /* One-pole smoothing coefficients, each exp(-1 / (fs * seconds)).
     *
     * That expression is the standard conversion from a time constant to a
     * per-sample decay factor: after `seconds` have elapsed the value has
     * fallen to 1/e of its starting point. Dividing by fs is what makes the
     * behaviour identical at any sample rate, which is the whole reason these
     * are recomputed here rather than being constants.
     *
     * The chosen times are what give the output its feel:
     *   attack 8 ms    - fast enough that a drum hit registers on the frame it
     *                    happens, slow enough to ignore single-sample spikes
     *   release 140 ms - the visible decay. Much shorter would flicker; much
     *                    longer would smear separate hits together
     *   slow 280 ms    - the baseline a transient is compared against, roughly
     *                    two beats at 120 bpm, so it tracks the music's level
     *                    without tracking individual beats
     *   AGC 3.5 s      - deliberately long, so loudness normalisation responds
     *                    to a change of track rather than to a quiet bar
     *   beat 160 ms    - how long a detected onset stays visible */
    m_attCoeff  = std::exp(-1.0 / (fs * 0.008));  // ~8 ms attack
    m_relCoeff  = std::exp(-1.0 / (fs * 0.140));  // ~140 ms release
    m_slowCoeff = std::exp(-1.0 / (fs * 0.280));  // ~280 ms beat baseline
    m_agcDecay  = std::exp(-1.0 / (fs * 3.500));  // ~3.5 s AGC window
    m_beatDecay = std::exp(-1.0 / (fs * 0.160));  // ~160 ms beat pulse decay
}

void AudioAnalyzer::SetGain(float gain)
{
    /* Clamped wider than the 0.25 - 2.50 the header documents as the UI range,
     * so a value from a hand-edited preset file is bounded but not silently
     * snapped into the narrower band.
     *
     * relaxed ordering is right here: this is a single independent value with
     * no other state depending on when it lands. The audio thread picking it up
     * a few buffers late is imperceptible. */
    if (gain < 0.10f) gain = 0.10f;
    if (gain > 4.00f) gain = 4.00f;
    m_gain.store(gain, std::memory_order_relaxed);
}

/* The per-sample core. Called once per frame of audio, so on the order of
 * 48,000 times a second per channel-pair - everything here is in the hot path
 * and nothing in it allocates, branches unpredictably, or calls out. */
void AudioAnalyzer::ProcessMonoSample(double mono)
{
    /* Two guards, for two different problems.
     *
     * isfinite catches NaN and infinity from a misbehaving driver. Without it a
     * single NaN sample would propagate into the filter delay lines and every
     * envelope, and because NaN survives arithmetic the analyzer would stay
     * dead until the next Reset.
     *
     * The 1e-12 test flushes denormals to zero. Denormal arithmetic can be
     * dramatically slower than normal floating point on some CPUs, and an IIR
     * filter decaying towards silence generates them continuously - so without
     * this, the analyzer gets MORE expensive the quieter the audio gets, which
     * is exactly backwards. */
    // Guard against NaN/denormals from drivers
    if (!std::isfinite(mono)) mono = 0.0;
    if (std::abs(mono) < 1e-12) mono = 0.0;

    /* Three parallel filters on the same input, then rectify. abs() is a crude
     * full-wave rectifier: it discards phase and leaves magnitude, which is all
     * an envelope follower needs. `o` skips the filters entirely and takes the
     * broadband level. */
    double b = std::abs(m_lowPass.Process(mono));
    double m = std::abs(m_bandPassMid.Process(mono));
    double t = std::abs(m_highPass.Process(mono));
    double o = std::abs(mono);

    /* Four envelope followers, each a one-pole smoother that picks its
     * coefficient by direction: the fast attack coefficient when the new value
     * is above the envelope, the slow release coefficient when it is below.
     *
     * That asymmetry is the whole point. Symmetric smoothing either tracks
     * transients and flickers, or is smooth and misses them. Fast-up/slow-down
     * gives a value that jumps on a hit and then falls away, which is what
     * reads as "responding to the music" rather than "jittering".
     *
     * The repetition across four lines is deliberate rather than looped - these
     * are four separate members, not an array, and at this call rate the
     * straight-line form avoids any indirection. */
    m_envBass    = (b > m_envBass)    ? (m_attCoeff * m_envBass    + (1.0 - m_attCoeff) * b)
                                      : (m_relCoeff * m_envBass    + (1.0 - m_relCoeff) * b);
    m_envMid     = (m > m_envMid)     ? (m_attCoeff * m_envMid     + (1.0 - m_attCoeff) * m)
                                      : (m_relCoeff * m_envMid     + (1.0 - m_relCoeff) * m);
    m_envTreble  = (t > m_envTreble)  ? (m_attCoeff * m_envTreble  + (1.0 - m_attCoeff) * t)
                                      : (m_relCoeff * m_envTreble  + (1.0 - m_relCoeff) * t);
    m_envOverall = (o > m_envOverall) ? (m_attCoeff * m_envOverall + (1.0 - m_attCoeff) * o)
                                      : (m_relCoeff * m_envOverall + (1.0 - m_relCoeff) * o);

    /* Automatic gain control: track the loudest band so PublishBlock can divide
     * by it, making quiet and loud material drive the visuals equally hard.
     *
     * The 1.35 on treble is a spectral tilt correction. Music has far less
     * energy at high frequencies than low, so an untilted peak would almost
     * always come from bass and the treble band would sit near zero. Weighting
     * it up here lets it contribute to the peak it will later be measured
     * against. A second, larger correction is applied at publish time.
     *
     * Rise is instant, fall is exponential over m_agcDecay (3.5 s): the
     * analyzer adapts immediately to something louder, but takes seconds to
     * conclude things have gone quiet. Without that asymmetry a gap between
     * tracks would ramp the gain up and the next note would clip.
     *
     * The 0.015 floor stops the divisor from approaching zero on near-silence,
     * where gain/m_agcPeak would otherwise explode and amplify the noise floor
     * into full-scale output. Note it differs from the 0.08 that Reset seeds:
     * the seed is a plausible starting level, this is a hard minimum. */
    // AGC tracks peak energy across all bands
    double instPeak = std::max({ m_envBass, m_envMid, m_envTreble * 1.35, m_envOverall });
    if (instPeak > m_agcPeak) {
        m_agcPeak = instPeak;
    } else {
        m_agcPeak = std::max(0.015, m_agcPeak * m_agcDecay);
    }

    /* Onset detection, which is what drives beatPulse.
     *
     * `punch` is a bass-weighted mix, 3:1 over mid. Kick drums and bass notes
     * carry most of the rhythmic information in most material, and leaving
     * treble out entirely keeps cymbals and sibilance from registering as
     * beats.
     *
     * The method is energy-above-baseline: m_slowEnergy is punch smoothed over
     * 280 ms, and an onset is declared when the instantaneous value exceeds it
     * by 38%. Comparing against a running average rather than a fixed threshold
     * is what makes this work on quiet and loud passages alike.
     *
     * Three details worth noting:
     *   - The 0.004 gate suppresses detection on near-silence, where the 1.38
     *     ratio is trivially satisfied by noise.
     *   - strength is normalised by how far above baseline the excess is, so a
     *     hard hit reports larger than a soft one, capped at 1.
     *   - The result is taken only if it EXCEEDS the current decaying pulse, so
     *     a strong beat is never overwritten by a weaker one arriving while the
     *     first is still audible. The decay happens unconditionally one line
     *     above, every sample.
     *
     * This detects onsets, not tempo. There is no beat tracking, no phase, no
     * prediction - it cannot tell you where the next beat will fall. That is
     * the right trade for driving visuals and worth knowing before anyone tries
     * to sync something to it. */
    // Onset / beat impulse detector
    double punch = m_envBass * 0.75 + m_envMid * 0.25;
    m_slowEnergy = m_slowCoeff * m_slowEnergy + (1.0 - m_slowCoeff) * punch;
    m_beatPulse *= m_beatDecay;

    if (m_slowEnergy > 0.004 && punch > m_slowEnergy * 1.38) {
        double strength = std::min(1.0, (punch - m_slowEnergy) / (m_slowEnergy * 0.85));
        if (strength > m_beatPulse) {
            m_beatPulse = strength;
        }
    }
}

/* Called once per buffer, not once per sample. The render thread reads at frame
 * rate - sixty times a second against the audio thread's tens of thousands - so
 * publishing per sample would be almost entirely wasted stores. */
void AudioAnalyzer::PublishBlock(size_t frameCount)
{
    if (frameCount == 0) return;

    /* norm is the AGC divisor folded together with the user's gain, computed
     * once here rather than per band. The 1e-5 test is belt and braces: the
     * 0.015 floor in ProcessMonoSample already prevents m_agcPeak getting this
     * small, so the fallback branch should be unreachable. */
    double gain = static_cast<double>(m_gain.load(std::memory_order_relaxed));
    double norm = (m_agcPeak > 1e-5) ? (gain / m_agcPeak) : gain;

    /* Without this gate, AGC would amplify digital silence into visible noise:
     * dividing a tiny envelope by a floored peak still yields something, and
     * the visuals would shimmer against a silent track. Below the threshold the
     * frame is published inactive rather than zeroed-but-active, so the
     * simulation falls back to its non-reactive behaviour. */
    // Noise-floor gate so digital silence produces crisp 0.0
    bool hasSignal = (m_envOverall > 0.0005);

    /* The 1.15 and 1.55 multipliers are the second half of the spectral tilt
     * correction begun in the AGC. Mid gets a little, treble a lot, because
     * high-frequency energy in real material is a fraction of low-frequency
     * energy and the bands would otherwise be wildly unequal on screen. These
     * are tuned by eye, like the rest of the feel constants.
     *
     * next is value-initialised, so the else branch leaves every band at 0.0f
     * and only has to set active - no risk of publishing stale numbers with an
     * inactive flag. */
    AudioReactiveFrame next{};
    if (hasSignal) {
        next.bass      = ClampUnit(m_envBass    * norm);
        next.mid       = ClampUnit(m_envMid     * norm * 1.15);
        next.treble    = ClampUnit(m_envTreble  * norm * 1.55);
        next.overall   = ClampUnit(m_envOverall * norm);
        /* beatPulse bypasses the AGC entirely - it is already normalised to
         * 0-1 by construction - and takes gain directly, capped at 1.5 so a
         * high gain setting cannot drive it past the ClampUnit ceiling. */
        next.beatPulse = ClampUnit(m_beatPulse  * std::min(1.5, gain));
        next.active    = true;
    } else {
        next.active    = false;
    }

    /* THE WRITE SIDE OF THE SEQUENCE-COUNTER HANDOFF.
     *
     * The protocol the header described is genuinely implemented: the counter
     * is bumped to an odd value before the payload is written and to the next
     * even value after, so a reader can detect that it read mid-write. Paired
     * with the retry loop in GetFrame, the audio thread never blocks and never
     * holds a lock the render thread might want. That answers the open question
     * left in AudioAnalyzer.h.
     *
     * MEMORY ORDERING (FIX 4). This is the canonical seqlock writer, after
     * Boehm, "Can Seqlocks Get Along With Programming Language Memory Models?"
     *
     *   1. store the odd marker RELAXED
     *   2. release FENCE
     *   3. write the payload
     *   4. store the even marker with release
     *
     * Step 2 is the one that was missing. The marker used to be stored with
     * release ordering directly, which points the wrong way: a release store
     * stops EARLIER operations drifting after it but does nothing to stop LATER
     * ones - here the payload write - drifting before it. A release fence
     * orders every prior operation before every subsequent STORE, which is what
     * actually pins the payload after the odd marker. Step 4 keeps the payload
     * before the even marker. The reader in GetFrame has the mirror-image
     * requirement and is fixed the same way.
     *
     * STILL OPEN, deliberately: m_published remains a non-atomic object read
     * concurrently in GetFrame, which by the letter of the C++ memory model is
     * a data race and so undefined behaviour - the fences order the accesses
     * but cannot make a racing non-atomic access defined. In practice the
     * fences are exactly what stops a compiler reordering these plain accesses,
     * which is the failure that could actually occur. Making it strictly
     * conforming means turning each AudioReactiveFrame field into a relaxed
     * std::atomic, which costs nothing at run time on x86 or ARM and would make
     * the class clean under ThreadSanitizer, but changes the header's types and
     * is left as a separate decision. */
    uint32_t s = m_seq.load(std::memory_order_relaxed);
    m_seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    m_published = next;
    m_seq.store(s + 2, std::memory_order_release);
    m_lastPublishNs.store(SteadyNowNs(), std::memory_order_release);
}

/* The three Push* overloads are near-identical and differ only in input type
 * and scale factor. Written out rather than templated, which costs some
 * duplication and keeps each one trivially readable; a change to the downmix
 * or the rate check has to be made three times.
 *
 * Each does the same four things: reject a bad call, notice a sample-rate
 * change, downmix every frame to mono and run it through the analyzer, then
 * publish once.
 *
 * On the rate check - the 1.0 Hz tolerance distinguishes a real device change
 * (44100 to 48000) from floating-point noise in a reported rate. Note that
 * Reset, called from here, runs trig and exp for the filter coefficients, which
 * is heavy for an audio callback. Acceptable because it happens only on an
 * actual device change, but worth knowing it is not free.
 *
 * On the downmix - summing channels and dividing by the count is a plain
 * average. It is not phase-aware, so material with an out-of-phase channel
 * partially cancels; correct stereo handling would analyse channels separately.
 * For driving visuals, averaging is the right trade.
 *
 * Each also takes m_writing for its whole run, and drops the buffer if a Reset or
 * SetInactive from another thread holds it: a missed buffer is invisible, a block
 * on the audio thread would be an audible dropout (C12.19.2026b, 2026-12-20). */
void AudioAnalyzer::PushInterleavedFloat(const float* samples, size_t frameCount, int channels, double sampleRate)
{
    if (!samples || frameCount == 0 || channels <= 0) return;
    if (m_writing.exchange(true, std::memory_order_acquire)) return;
    if (std::abs(sampleRate - m_sampleRate) > 1.0) {
        ResetLocked(sampleRate);
    }

    /* Reciprocal computed once outside the loop: a multiply per frame instead
     * of a divide. Float input needs no scaling, so this is only the channel
     * average - the integer overloads fold their fixed-point conversion into
     * the same constant. */
    const double invCh = 1.0 / static_cast<double>(channels);
    for (size_t i = 0; i < frameCount; ++i) {
        double sum = 0.0;
        const float* frame = samples + i * static_cast<size_t>(channels);
        for (int c = 0; c < channels; ++c) {
            sum += static_cast<double>(frame[c]);
        }
        ProcessMonoSample(sum * invCh);
    }
    PublishBlock(frameCount);
    m_writing.store(false, std::memory_order_release);
}

void AudioAnalyzer::PushInterleavedInt32(const int32_t* samples, size_t frameCount, int channels, double sampleRate)
{
    if (!samples || frameCount == 0 || channels <= 0) return;
    if (m_writing.exchange(true, std::memory_order_acquire)) return;
    if (std::abs(sampleRate - m_sampleRate) > 1.0) {
        ResetLocked(sampleRate);
    }

    /* 2147483648.0 is 2^31, the magnitude of the most negative int32. Dividing
     * by that rather than by INT32_MAX means full-scale negative maps to
     * exactly -1.0 and full-scale positive to a hair under +1.0, which is the
     * conventional asymmetric mapping for signed PCM. Folded into invCh so the
     * inner loop still costs one multiply. */
    constexpr double kScale = 1.0 / 2147483648.0;
    const double invCh = kScale / static_cast<double>(channels);
    for (size_t i = 0; i < frameCount; ++i) {
        double sum = 0.0;
        const int32_t* frame = samples + i * static_cast<size_t>(channels);
        for (int c = 0; c < channels; ++c) {
            sum += static_cast<double>(frame[c]);
        }
        ProcessMonoSample(sum * invCh);
    }
    PublishBlock(frameCount);
    m_writing.store(false, std::memory_order_release);
}

void AudioAnalyzer::PushInterleavedInt16(const int16_t* samples, size_t frameCount, int channels, double sampleRate)
{
    if (!samples || frameCount == 0 || channels <= 0) return;
    if (m_writing.exchange(true, std::memory_order_acquire)) return;
    if (std::abs(sampleRate - m_sampleRate) > 1.0) {
        ResetLocked(sampleRate);
    }

    /* 32768.0 is 2^15, the int16 equivalent of the scale above. Summing in
     * double before scaling means the channel sum cannot overflow regardless of
     * channel count. */
    constexpr double kScale = 1.0 / 32768.0;
    const double invCh = kScale / static_cast<double>(channels);
    for (size_t i = 0; i < frameCount; ++i) {
        double sum = 0.0;
        const int16_t* frame = samples + i * static_cast<size_t>(channels);
        for (int c = 0; c < channels; ++c) {
            sum += static_cast<double>(frame[c]);
        }
        ProcessMonoSample(sum * invCh);
    }
    PublishBlock(frameCount);
    m_writing.store(false, std::memory_order_release);
}

/* Publish a value-initialised frame, which means active == false and every band
 * zero. Uses the same counter protocol as PublishBlock - see the long note
 * there - because it writes the same non-atomic member.
 *
 * Called on capture stop or error, and from Reset. It does not touch the
 * envelopes or filters: this says "stop reacting", not "forget everything". */
void AudioAnalyzer::SetInactive()
{
    // From any thread: waits out a Push in progress, as Reset does.
    while (m_writing.exchange(true, std::memory_order_acquire)) std::this_thread::yield();
    SetInactiveLocked();
    m_writing.store(false, std::memory_order_release);
}

void AudioAnalyzer::SetInactiveLocked()
{
    /* Same ordering as PublishBlock - see FIX 4 there. Both writers must
     * follow the protocol or the reader's guarantee is void. */
    uint32_t s = m_seq.load(std::memory_order_relaxed);
    m_seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    m_published = AudioReactiveFrame{};
    m_seq.store(s + 2, std::memory_order_release);
}

/* THE READ SIDE, and the only member the render thread calls.
 *
 * Read the counter, bail out of this attempt if it is odd (a write is in
 * progress), copy the payload, then read the counter again. If it is unchanged,
 * no write overlapped the copy and the frame is coherent.
 *
 * MEMORY ORDERING (FIX 4), the mirror image of the writer in PublishBlock:
 *
 *   1. load the counter with ACQUIRE  - nothing below may move above it
 *   2. read the payload
 *   3. acquire FENCE                  - the payload read may not move below it
 *   4. load the counter RELAXED
 *
 * Both counter loads used to be acquire, and that left a hole. An acquire load
 * stops LATER operations moving before it, but does nothing to stop the
 * EARLIER payload read sinking below it - so the copy of m_published could be
 * performed after the second counter check, during a subsequent write, and
 * still pass. The acquire fence orders every prior load before every
 * subsequent load or store, which is what keeps the copy between the two
 * checks. With the fence doing that work, the second load no longer needs its
 * own acquire.
 *
 * On the retry budget of 8: the write window is three stores and a struct copy,
 * so losing eight races in a row would require the audio thread to be
 * publishing continuously while this thread makes no progress at all. It should
 * never happen. The bound exists so that if it somehow does, the render thread
 * returns rather than spinning - a frame of stale visuals beats a stalled
 * frame.
 *
 * What it returns on exhaustion is worth being precise about, because the two
 * failure paths differ. If every attempt saw an odd counter, `continue` skipped
 * the copy entirely and `out` is still value-initialised: active == false, the
 * safe fallback. If attempts copied but saw the counter move, `out` holds the
 * last copy, which may be torn - a mix of two frames. Torn here means
 * mismatched band values, not corruption, and the next frame corrects it.
 *
 * m_seq wraps at 2^32 and is never reset. Harmless: the protocol only compares
 * two reads for equality and tests parity, and wrapping preserves both. */
AudioReactiveFrame AudioAnalyzer::GetFrame() const
{
    AudioReactiveFrame out{};
    for (int attempt = 0; attempt < 8; ++attempt) {
        uint32_t s1 = m_seq.load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        out = m_published;
        std::atomic_thread_fence(std::memory_order_acquire);
        uint32_t s2 = m_seq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            /* A live frame nothing has followed for half a second is stale: the audio has
             * stopped arriving without SetInactive (m_lastPublishNs in AudioAnalyzer.h). */
            if (out.active &&
                SteadyNowNs() - m_lastPublishNs.load(std::memory_order_acquire) > kStaleNs) {
                return AudioReactiveFrame{};
            }
            return out;
        }
    }
    return out;
}
