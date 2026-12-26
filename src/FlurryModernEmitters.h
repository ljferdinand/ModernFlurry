#pragma once
#include "FlurryModernIntegration.h"
#include <vector>
#include <cmath>
#include <random>
#include <array>

namespace FlurryModern {

constexpr float kTwoPi = 6.28318530718f;

// Classic spark angular rate (Spark.cpp: rotationsPerSecond = 2*pi*fieldSpeed/MAXANGLES),
// shared by the ClassicStar orbit and the ClassicHueCycle colour wobble.
constexpr float kMaxAngles  = 16384.0f;   // MAXANGLES, Spark.cpp
constexpr float kFieldSpeed = 12.0f;      // fieldSpeed, Flurry.h
constexpr float kRotPerSec  = kTwoPi * kFieldSpeed / kMaxAngles;

// Particle sizes in presets are pixels at this world radius (a 1000-pixel-tall
// surface) and scale with the surface, as the classic scales smoke quads to a
// 1024-pixel reference, so the preview tile and the full screen look alike.
constexpr float kReferenceWorldRadius = 500.0f;

/* Figure-eight three-body choreography (Moore 1993; proved by Chenciner and
 * Montgomery 2000): three equal masses chase one another around one closed curve,
 * each a third of a period behind the next. Initial conditions from Simo, G = m = 1.
 * Integrated once per process with RK4 over one period; the table holds body 1's
 * position at kFigureEightSamples evenly spaced times. Checked 2026-12-14: closure
 * after one period 2e-8, energy drift 2e-14, and bodies 2 and 3 match body 1 at
 * 2T/3 and T/3 in both position and velocity. */
constexpr double kFigureEightPeriod  = 6.32591398;
constexpr int    kFigureEightSamples = 8192;
constexpr double kChoreographySeconds = 9.0;   // one period of the dance at full size and streamSpeed 1
constexpr float  kChoreographyScale   = 1.2f;  // orbit units to worldRadius
// The breath lasts the dance's period times phi^5 (about 99.8 s). The ratio is
// irrational, so breath and dance never fall into step.
constexpr double kChoreographyBreathSeconds = kChoreographySeconds * 11.090169943749474;

inline const std::vector<float>& FigureEightOrbit() {
    static const std::vector<float> table = [] {
        using State = std::array<double, 6>;   // x0, y0, x1, y1, x2, y2
        const auto accel = [](const State& p) {
            State a{};
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    if (i == j) continue;
                    const double dx = p[2 * j] - p[2 * i], dy = p[2 * j + 1] - p[2 * i + 1];
                    const double r2 = dx * dx + dy * dy, inv3 = 1.0 / (r2 * std::sqrt(r2));
                    a[2 * i]     += dx * inv3;
                    a[2 * i + 1] += dy * inv3;
                }
            }
            return a;
        };
        const auto axpy = [](const State& x, double s, const State& y) {
            State r{};
            for (int k = 0; k < 6; ++k) r[k] = x[k] + s * y[k];
            return r;
        };
        State P = { 0.97000436, -0.24308753, -0.97000436, 0.24308753, 0.0, 0.0 };
        State V = { 0.466203685, 0.43236573, 0.466203685, 0.43236573, -0.93240737, -0.86473146 };
        const double h = kFigureEightPeriod / kFigureEightSamples;
        std::vector<float> out(2 * kFigureEightSamples);
        for (int n = 0; n < kFigureEightSamples; ++n) {
            out[2 * n]     = static_cast<float>(P[0]);
            out[2 * n + 1] = static_cast<float>(P[1]);
            const State k1p = V,                   k1v = accel(P);
            const State k2p = axpy(V, h / 2, k1v), k2v = accel(axpy(P, h / 2, k1p));
            const State k3p = axpy(V, h / 2, k2v), k3v = accel(axpy(P, h / 2, k2p));
            const State k4p = axpy(V, h, k3v),     k4v = accel(axpy(P, h, k3p));
            for (int k = 0; k < 6; ++k) {
                P[k] += h / 6 * (k1p[k] + 2 * k2p[k] + 2 * k3p[k] + k4p[k]);
                V[k] += h / 6 * (k1v[k] + 2 * k2v[k] + 2 * k3v[k] + k4v[k]);
            }
        }
        return out;
    }();
    return table;
}

// Body 1's position at orbit time tau, linearly interpolated, z = 0.
inline FlurryVec3 SampleFigureEight(double tau) {
    const std::vector<float>& t = FigureEightOrbit();
    double u = std::fmod(tau / kFigureEightPeriod, 1.0);
    if (u < 0.0) u += 1.0;
    u *= kFigureEightSamples;
    const int   i0 = static_cast<int>(u) % kFigureEightSamples;
    const int   i1 = (i0 + 1) % kFigureEightSamples;
    const float f  = static_cast<float>(u - std::floor(u));
    return { t[2 * i0]     + (t[2 * i1]     - t[2 * i0])     * f,
             t[2 * i0 + 1] + (t[2 * i1 + 1] - t[2 * i0 + 1]) * f,
             0.0f };
}

/* Slow whole-pattern motion against OLED burn-in. A pattern that never moves
 * retraces the same pixels indefinitely, and OLED pixels age with use. The pattern
 * rocks about the screen centre by up to sceneRockDegrees, and its centre wanders by
 * up to sceneDriftFraction * worldRadius, on periods of 197, 173 and 251 s. Those are
 * primes, so the motion repeats exactly only after their product, about 99 days.
 * Rocking spreads the outer pattern; only the wander moves the centre itself. */
inline FlurryVec3 ApplySceneMotion(FlurryVec3 p, const FlurryPresetConfig& cfg,
                                   double elapsedTime, float worldRadius) {
    if (cfg.sceneRockDegrees > 0.0f) {
        const float a = cfg.sceneRockDegrees * (kTwoPi / 360.0f) *
                        std::sin(WrapAngle(kTwoPiD * (elapsedTime / 197.0)));
        const float c = std::cos(a), s = std::sin(a);
        p = FlurryVec3{ p.x * c - p.y * s, p.x * s + p.y * c, p.z };
    }
    if (cfg.sceneDriftFraction > 0.0f) {
        const float d = cfg.sceneDriftFraction * worldRadius;
        p.x += d * std::sin(WrapAngle(kTwoPiD * (elapsedTime / 173.0)));
        p.y += d * std::sin(WrapAngle(kTwoPiD * (elapsedTime / 251.0) + 1.3));
    }
    return p;
}

struct ModernSparkEmitter {
    FlurryVec3 history[4] = {};
    /* PolarRose's angle along the rose. double, because it grows without bound: as a
     * float, Lotus's (0.9 rad/s) reached 131072 rad after 39 h at 120 Hz, where a
     * frame's step is under half a float ulp, and the rose stopped turning. */
    double     theta       = 0.0;
    float      phaseOffset = 0.0f;
    float      radiusScale = 1.0f;
    float      emitAccum   = 0.0f;
    bool       initialized = false;
    // Lotus pond: the flower this stream belongs to and that flower's current state,
    // refreshed every step by UpdatePondBloom. Neutral for every other layout.
    int        slot        = 0;
    int        stream      = 0;
    long long  bloomIndex  = -1;
    FlurryVec3 centre      = {};
    float      bloomOpen   = 1.0f;
    float      bloomGain   = 1.0f;
    float      bloomTurn   = 0.0f;
    float      hueOffset   = 0.0f;
    // Pulsing bells (Abyss): this step's contraction, 0 to 1, and how many rings of smoke
    // the bell has shed, which places the next one on its golden-angle ring. Neutral
    // (0) for every other preset.
    float      pulse       = 0.0f;
    long long  shed        = 0;

    inline void PushPosition(const FlurryVec3& newPos) {
        if (!initialized) {
            history[0] = history[1] = history[2] = history[3] = newPos;
            initialized = true;
            return;
        }
        history[0] = history[1];
        history[1] = history[2];
        history[2] = history[3];
        history[3] = newPos;
    }
};

/* Lotus pond: a pond in time-lapse. Lotuses bloom one after another, each at the next
 * point of a Vogel sunflower spiral: point m sits at radius sqrt((m + 0.5) / 89) and
 * angle m * 137.5 degrees (the golden angle), 89 being a Fibonacci number like the
 * spiral counts of a sunflower head. Those points have equal-area spacing, so the
 * blooms cover the pond evenly, and so does the light they leave: no OLED pixel wears
 * faster than its neighbours. A new bloom opens every pondBloomSeconds / pondBlooms
 * seconds and lives pondBloomSeconds (bud, open, close). Over 89 blooms the pond fills
 * outward from the centre the way a sunflower head forms, then begins again. Each
 * bloom's hue sits a golden fraction of the colour wheel past the one before. The pond
 * spans 1.10 x 0.50 worldRadius, so even an outermost flower stays on a 16:10 screen.
 * On a portrait screen its ellipse runs up the screen instead, and on one with no room
 * for it either way (4:3, square) it draws in to fit (StepAndEmit, pondSpread_). */
inline float PondSmooth(float e0, float e1, float x) {
    const float t = ClampVal((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline void UpdatePondBloom(const FlurryPresetConfig& cfg, ModernSparkEmitter& e,
                            double elapsedTime, float worldRadius,
                            double spreadX = 1.10, double spreadY = 0.50) {   // the pond's half-axes, in worldRadius
    constexpr int    kPondPoints  = 89;
    constexpr double kGoldenAngle = 2.399963229728653;   // 2*pi*(1 - 1/phi): 137.5 degrees
    constexpr double kGoldenFrac  = 0.6180339887498949;  // 1/phi
    const int    blooms = (std::max)(cfg.pondBlooms, 1);
    const double life   = (std::max)(static_cast<double>(cfg.pondBloomSeconds), 4.0);
    const double start  = static_cast<double>(e.slot) * life / blooms;
    const double t      = elapsedTime;
    if (t < start) {      // this flower's first bloom has not begun
        e.bloomGain = 0.0f;
        return;
    }
    const long long cycle = static_cast<long long>(std::floor((t - start) / life));
    const long long n     = e.slot + static_cast<long long>(blooms) * cycle;
    const float     u     = static_cast<float>((t - start) / life - static_cast<double>(cycle));
    if (n != e.bloomIndex) {      // a new bloom, elsewhere on the pond: restart the
        e.bloomIndex  = n;        // emitter's history, so its spline does not streak
        e.initialized = false;    // across the pond to get there
    }
    const int    m = static_cast<int>(n % kPondPoints);
    const double r = std::sqrt((m + 0.5) / kPondPoints);
    const double a = m * kGoldenAngle;
    e.centre    = FlurryVec3{ static_cast<float>(worldRadius * spreadX * r * std::cos(a)),
                              static_cast<float>(worldRadius * spreadY * r * std::sin(a)), 0.0f };
    e.bloomGain = PondSmooth(0.0f, 0.25f, u) * (1.0f - PondSmooth(0.75f, 1.0f, u));
    e.bloomOpen = (0.35f + 0.65f * PondSmooth(0.0f, 0.4f, u)) * (1.0f - 0.35f * PondSmooth(0.7f, 1.0f, u));
    e.bloomTurn = static_cast<float>(std::fmod(static_cast<double>(n) * kGoldenAngle, 6.283185307179586));
    e.hueOffset = static_cast<float>(std::fmod(static_cast<double>(n) * kGoldenFrac, 1.0)) * cfg.hueCycleSeconds;
}

/* How much wider or narrower than tuned a curtain (Aurora; Abyss inverted) runs on a
 * surface halfW wide (its half-width, in world units), as a factor on its tuned width.
 * Wider than the MacBook panel's shape it was tuned on, 3024 x 1964 (1.54), it widens in
 * proportion. Narrower, a curtain tuned to stay inside the edges (waveHalfWidth under
 * 1.54: Abyss's shoal, 1.40) draws in just enough to keep the margin it was tuned with,
 * since its bells keep their size; one tuned to run past them (Aurora's, 1.55) stays as
 * it is. From 1.53 to 1.54, which takes in the tuned shape itself (1.5397), it is exactly
 * 1. StepAndEmit widens or narrows the curtain by it, and FitPoolToSurface sizes the
 * curtain's pool by it. */
inline float CurtainReach(const FlurryPresetConfig& cfg, float worldRadius, float halfW) {
    constexpr float kTunedAspect  = 1.54f;   // 3024 / 1964 = 1.5397, just under
    constexpr float kNarrowAspect = 1.53f;   // and just over: the tuned shape stays exactly 1
    const float aspect = halfW / worldRadius;
    if (cfg.waveHalfWidth < kTunedAspect && aspect < kNarrowAspect)
        return (std::max)(0.25f, 1.0f - (kNarrowAspect - aspect) / cfg.waveHalfWidth);
    return (std::max)(1.0f, aspect / kTunedAspect);
}

class ModernEmitterSystem {
public:
    void Reset(const FlurryPresetConfig& cfg,
               std::vector<ModernSmokeParticle>& pool) {
        emitters_.clear();
        emitters_.resize(static_cast<size_t>((std::max)(cfg.numStreams, 1)));

        for (size_t i = 0; i < emitters_.size(); ++i) {
            auto& e = emitters_[i];
            e.phaseOffset = (kTwoPi * static_cast<float>(i)) /
                            static_cast<float>(emitters_.size());
            e.theta       = e.phaseOffset;
            e.radiusScale = 0.62f + 0.19f * static_cast<float>(i % 3);
            e.emitAccum   = 0.0f;
            e.initialized = false;
            // Lotus pond: which flower this stream belongs to, and its place within it.
            const int blooms    = (cfg.pondBlooms > 1) ? cfg.pondBlooms : 1;
            const int perFlower = (std::max)(static_cast<int>(emitters_.size()) / blooms, 1);
            e.slot       = (std::min)(static_cast<int>(i) / perFlower, blooms - 1);
            e.stream     = static_cast<int>(i) % perFlower;
            e.bloomIndex = -1;
            e.centre     = FlurryVec3{0.0f, 0.0f, 0.0f};
            e.bloomOpen  = 1.0f;
            e.bloomGain  = 1.0f;
            e.bloomTurn  = 0.0f;
            e.hueOffset  = 0.0f;
        }

        pool.assign(static_cast<size_t>((std::max)(cfg.maxSmokeParticles, 256)),
                    ModernSmokeParticle{});
        writeCursor_ = 0;
        // SnowAndLights: the bulbs and their wire keep the first slots; the snow rings through the rest.
        snowCursor_ = (std::min)(emitters_.size() * static_cast<size_t>(1 + kWireBeads), pool.size());
        snowAccum_  = 0.0f;
        flakeIndex_ = 0;
        snowPrimed_ = false;
        cometAccum_[0] = cometAccum_[1] = cometAccum_[2] = 0.0f;
        cometIndex_ = 0;
        tailCursor_ = 0;
        // Fireworks: every rocket slot free, the first launch a moment after the start.
        shells_.assign(static_cast<size_t>(kMaxRockets), Shell{});
        nextLaunch_ = 0.35;
        shellIndex_ = 0;
        sparkIndex_ = 0;
        prevBeat_   = 0.0f;
        fwCursor_   = 0;

        // Like the classic flurryRandomSeed (RandFlt(0, 300)): separate instances,
        // such as one per monitor, start at different points on the colour wheel.
        std::random_device rd;
        hueSeed_ = std::uniform_real_distribution<float>(0.0f, 300.0f)(rd);
        orbitTau_   = 0.0;
        orbitScale_ = 1.0f;
        danceFit_      = 1.0f;
        danceUpright_  = false;
        pondSpread_[0] = 1.10;
        pondSpread_[1] = 0.50;
        curtainReach_  = 1.0f;
        curtainTall_   = 1.0f;
    }

    /* Replaces the colour-wheel offset Reset drew at random. For tests that run two
     * simulations side by side and need them on the same seed; the screensaver never
     * calls it. Call after Reset, which draws a new seed. */
    void SetHueSeed(float seed) { hueSeed_ = seed; }

    /* The curtains' smoke budget (C12.19.2026a, 2026-12-19). The pool holds one lifetime
     * of smoke (targetPerSec in StepAndEmit), and it is a ring: each new particle takes
     * the oldest slot whether or not that particle has lived out its life. So a curtain
     * widened to fill a wider screen needs a pool as much larger as the curtain is wider,
     * and Abyss's shoal, drawn in on a narrower screen, a pool as much smaller.
     * Emitting more into the tuned pool instead, as the first version did, recycled each
     * particle partway through its life and cut off the rays: a particle lived about 64%
     * of its life at 21:9, 43% at 32:9 and 29% across three 16:9 screens. With the pool
     * sized by the reach, targetPerSec follows it, so each stretch of curtain gets the
     * smoke it had as tuned and every particle lives its whole life. Both backends grow
     * their vertex buffers on demand (EnsureVertexBuffer in FlurryModernMetalPass.h and
     * FlurryModernD3D11Pass.h). On the tuned shape the reach is exactly 1 and the pool
     * stays as Reset made it. The fireworks' pool grows the same way with their launches
     * on a very wide screen (FireworksWideFactor, C12.19.2026b), and stays as made up to
     * 2.4 times as wide as tall. Call before the step that emits (ModernSimulation::Step),
     * never during it: a resize can move the pool. */
    void FitPoolToSurface(const FlurryPresetConfig& cfg, std::vector<ModernSmokeParticle>& pool,
                          float worldRadius, float halfW, float halfH) {
        if (halfW <= 0.0f || halfH <= 0.0f) return;
        float reach = 1.0f;
        if (cfg.layout == EmitterLayout::HorizontalWave) reach = CurtainReach(cfg, worldRadius, halfW);
        else if (cfg.layout == EmitterLayout::Fireworks) reach = FireworksWideFactor(worldRadius, halfW);
        else return;
        const size_t base  = static_cast<size_t>((std::max)(cfg.maxSmokeParticles, 256));
        const size_t want  = (reach != 1.0f)
            ? (std::max)(static_cast<size_t>(std::ceil(static_cast<double>(base) * static_cast<double>(reach))),
                         static_cast<size_t>(256))
            : base;
        if (pool.size() == want) return;
        pool.resize(want, ModernSmokeParticle{});
        if (writeCursor_ >= pool.size()) writeCursor_ = 0;
    }

    /* Tests only: moves every emitter's own phase on as if `seconds` had passed at
     * the preset's speed, so a test can look at hour 40 without simulating it. The
     * clock itself is the caller's (ModernSimulation::AdvanceForTesting). */
    void AdvanceForTesting(const FlurryPresetConfig& cfg, double seconds) {
        for (auto& e : emitters_) e.theta += static_cast<double>(cfg.streamSpeed) * seconds;
        orbitTau_ += seconds * cfg.streamSpeed * (kFigureEightPeriod / kChoreographySeconds);
    }

    // Tests only: each emitter's newest position.
    size_t     EmitterCount() const { return emitters_.size(); }
    FlurryVec3 EmitterHead(size_t i) const { return emitters_[i].history[3]; }

    /* Each stream's colour now, for lighting that follows the screen (Windows Dynamic
     * Lighting): the hue a particle spawned at elapsedTime takes, brightest channel 1,
     * and a weight in [0, 1] for how present the stream is. A pond lotus's streams fade
     * in and out with its bloom; every other stream is always 1. Returns the number of
     * entries written, one per stream up to maxCount. Call with the time of the last
     * step, so the hues are the ones that step spawned. */
    int StreamColors(const FlurryPresetConfig& cfg, double elapsedTime, float out[][4], int maxCount) const {
        /* Holiday's bulbs (SnowAndLights): each bulb's colour now, and its twinkle as the
         * weight, exactly as StepSnowAndLights gives them to the bulbs' particles. */
        if (cfg.layout == EmitterLayout::SnowAndLights) {
            int nb = 0;
            for (size_t i = 0; i < emitters_.size() && nb < maxCount; ++i, ++nb) {
                float rgb[3];
                BulbHue(cfg, i, elapsedTime, rgb);
                out[nb][0] = rgb[0];
                out[nb][1] = rgb[1];
                out[nb][2] = rgb[2];
                out[nb][3] = BulbTwinkle(i, elapsedTime);
            }
            return nb;
        }
        /* Holiday's fireworks: each rocket slot's latest shell colour, its weight fading over
         * about a second from the burst, so lighting that follows the screen flashes with them. */
        if (cfg.layout == EmitterLayout::Fireworks) {
            int nf = 0;
            for (size_t i = 0; i < shells_.size() && i < emitters_.size() && nf < maxCount; ++i, ++nf) {
                const Shell& sh = shells_[i];
                out[nf][0] = sh.hueA[0];
                out[nf][1] = sh.hueA[1];
                out[nf][2] = sh.hueA[2];
                const double since = elapsedTime - sh.burstAt;
                out[nf][3] = (sh.burstAt >= 0.0 && since >= 0.0) ? static_cast<float>(std::exp(-since / 0.9)) : 0.0f;
            }
            return nf;
        }
        const bool pond = (cfg.layout == EmitterLayout::PolarRose && cfg.pondBlooms > 1);
        int n = 0;
        for (const auto& e : emitters_) {
            if (n >= maxCount) break;
            float rgb[3] = { 1.0f, 1.0f, 1.0f };
            if (cfg.colorSource == ModernColorSource::ClassicHueCycle) {
                // As StepAndEmit colours a new particle.
                const float streamHueOffset =
                    (e.phaseOffset / kTwoPi) * cfg.hueCycleSeconds * cfg.hueStreamSpread;
                EvalClassicCycledHue(elapsedTime + hueSeed_ + streamHueOffset + e.hueOffset, cfg.hueCycleSeconds,
                                     e.phaseOffset, elapsedTime * cfg.streamSpeed * kRotPerSec, rgb);
            } else {
                const FlurryColorRGBA c = EvalAgeVelocityColor(0.0f, 0.0f, cfg);   // a newborn particle
                const float m = (std::max)((std::max)(c.r, c.g), c.b);
                if (m > 1e-6f) { rgb[0] = c.r / m; rgb[1] = c.g / m; rgb[2] = c.b / m; }
            }
            out[n][0] = rgb[0];
            out[n][1] = rgb[1];
            out[n][2] = rgb[2];
            out[n][3] = pond ? ClampVal(e.bloomGain, 0.0f, 1.0f) : 1.0f;
            ++n;
        }
        return n;
    }

    /* elapsedTime is double: it grows without bound, and every angle taken from it is
     * reduced in double before it becomes a float (WrapAngle). audioBeat is this
     * step's beat, 0 to 1, for audioBeatGlow. */
    void StepAndEmit(const FlurryPresetConfig& cfg,
                     float dt,
                     double elapsedTime,
                     float audioBass,
                     float audioBeat,
                     float worldRadius,
                     std::vector<ModernSmokeParticle>& pool,
                     float halfW = 0.0f,      // the surface's half-width and half-height in world
                     float halfH = 0.0f) {    // units; 0 = 16:10 at this worldRadius
        if (emitters_.empty() || pool.empty()) return;
        if (cfg.layout == EmitterLayout::SnowAndLights) {
            StepSnowAndLights(cfg, dt, elapsedTime, audioBass, audioBeat, worldRadius, halfW, halfH, pool);
            return;
        }
        if (cfg.layout == EmitterLayout::Fireworks) {
            StepFireworks(cfg, dt, elapsedTime, audioBeat, worldRadius, halfW, halfH, pool);
            return;
        }

        const float safeDt = ClampVal(dt, 0.0001f, 0.05f);
        const float targetPerSec =
            (static_cast<float>(pool.size()) / (std::max)(cfg.smokeLifetime, 0.25f)) /
            static_cast<float>(emitters_.size());
        // Smoke born now: brighter on a beat, for life (exactly 1 while audioBeatGlow is 0).
        const float birthGlow = 1.0f + cfg.audioBeatGlow * ClampVal(audioBeat, 0.0f, 1.0f);

        /* Choreography's Kepler breathing: the orbit's size dips to 1 - keplerBreath and
         * back over kChoreographyBreathSeconds, and the tempo follows Kepler's third law
         * (period proportional to size^1.5), so a tighter dance is a faster one. At every
         * instant it is the exact figure-eight at that size, at the true speed for it. */
        if (cfg.layout == EmitterLayout::Choreography) {
            const double breath = 0.5 * (1.0 - std::cos(kTwoPi * std::fmod(
                elapsedTime / kChoreographyBreathSeconds, 1.0)));
            orbitScale_ = 1.0f - cfg.keplerBreath * static_cast<float>(breath);
            orbitTau_  += static_cast<double>(safeDt) * cfg.streamSpeed *
                          (kFigureEightPeriod / kChoreographySeconds) /
                          std::pow(static_cast<double>(orbitScale_), 1.5);
        }

        /* Fitting the dance and the pond to the screen's shape (Luke, 2026-12-18). Both were
         * laid out for a wide screen. On a portrait screen they turn to run along its long
         * side: the figure-eight stands upright, and the pond's ellipse runs up the screen.
         * Where neither way has room (4:3, square) they draw in just far enough to fit.
         * Wherever they fit already, they stay exactly as they were: 16:10 and wider, and
         * Luke's 3024 x 1964 panel, the size tests/compare_with_rev.sh runs at. */
        if (cfg.layout == EmitterLayout::Choreography ||
            (cfg.layout == EmitterLayout::PolarRose && cfg.pondBlooms > 1)) {
            const float hw   = (halfW > 0.0f) ? halfW : 1.6f * worldRadius;
            const float hh   = (halfH > 0.0f) ? halfH : worldRadius;
            const bool  tall = hh > hw;
            const float longSide  = (std::max)(hw, hh) / worldRadius;   // each side's half, in worldRadius
            const float shortSide = (std::min)(hw, hh) / worldRadius;
            if (cfg.layout == EmitterLayout::Choreography) {
                // The lobe tips at full size (1.081 orbit units), the stage's wander, and a little room.
                const float need = 1.081f * kChoreographyScale + cfg.sceneDriftFraction + 0.03f;
                danceUpright_ = tall;
                danceFit_     = (std::min)(1.0f, longSide / need);
            } else {
                // A flower reaches past its centre by its radius at the top of its breath.
                const double reach   = static_cast<double>(cfg.pondFlowerRadius) * (1.0 + cfg.bloomPulseAmplitude) +
                                       cfg.sceneDriftFraction;
                const double onLong  = (std::max)((std::min)(1.10, longSide  - reach), 0.15);
                const double onShort = (std::max)((std::min)(0.50, shortSide - reach), 0.15);
                pondSpread_[0] = tall ? onShort : onLong;
                pondSpread_[1] = tall ? onLong  : onShort;
            }
        }
        /* The curtains (Aurora; Abyss inverted) fill any screen (Luke, 2026-12-18). Wider than
         * the shape they were tuned on, the MacBook panel's 3024 x 1964 (1.54), the curtain
         * widens in proportion, so it keeps the same relation to the edges it was tuned to:
         * Aurora's runs just past them, Abyss's shoal stays a little inside. Its folds keep
         * their spacing, and a pool grown in proportion (FitPoolToSurface) keeps it as full.
         * Narrower, Abyss's shoal draws in to keep the margin it was tuned with, and
         * Aurora's curtain, tuned to run past the edges, stays as it is (CurtainReach).
         * Taller, its travel up and down follows the height. On the tuned shape both stay
         * exactly 1, and so they do when no screen size is given (a test calling this
         * directly). */
        if (cfg.layout == EmitterLayout::HorizontalWave && halfW > 0.0f && halfH > 0.0f) {
            curtainReach_ = CurtainReach(cfg, worldRadius, halfW);
            curtainTall_  = (std::max)(1.0f, halfH / worldRadius);
        }

        for (size_t i = 0; i < emitters_.size(); ++i) {
            auto& e = emitters_[i];
            float emitGain = 1.0f;
            if (cfg.layout == EmitterLayout::PolarRose && cfg.pondBlooms > 1) {
                UpdatePondBloom(cfg, e, elapsedTime, worldRadius, pondSpread_[0], pondSpread_[1]);
                emitGain = e.bloomGain;
            }
            if (cfg.pulsePeriod > 0.0f) {
                /* A pulsing bell (Abyss). Each stream contracts on a rhythm of its own:
                 * pulsePeriod spread +-15% by a golden-ratio sequence, at its own phase.
                 * A contraction takes the first 30% of the cycle (a sin^2 swell), then the
                 * bell glides. Its smoke comes mostly during the contraction, at the same
                 * average rate as an unpulsed stream, so the pool's budget holds. A beat
                 * makes every bell contract (audioBeatPulse). */
                constexpr double kWindow = 0.30;   // the contraction's share of the cycle
                constexpr float  kFloor  = 0.30f;  // the share of emission kept through the glide
                const double idx    = static_cast<double>(i);
                const double period = cfg.pulsePeriod * (0.85 + 0.30 * std::fmod(idx * 0.6180339887498949, 1.0));
                const double u      = std::fmod(elapsedTime / period + std::fmod(idx * 0.3819660112501051, 1.0), 1.0);
                const double swell  = (u < kWindow) ? std::sin(3.141592653589793 * u / kWindow) : 0.0;
                const float  contraction = static_cast<float>(swell * swell);
                e.pulse  = (std::max)(contraction, cfg.audioBeatPulse * ClampVal(audioBeat, 0.0f, 1.0f));
                // The contraction averages kWindow / 2 over a cycle, so this gain averages 1.
                emitGain *= kFloor + (1.0f - kFloor) * e.pulse / static_cast<float>(0.5 * kWindow);
            }
            const FlurryVec3 nextPos = ApplySceneMotion(
                EvalEmitterPosition(cfg, e, safeDt, elapsedTime, audioBass, worldRadius),
                cfg, elapsedTime, worldRadius);
            /* The emitter's velocity over the last step, for momentum inheritance.
             * Zero on the first step, before there is a previous position. */
            const FlurryVec3 emitterVel = e.initialized
                ? (nextPos - e.history[3]) * (1.0f / safeDt)
                : FlurryVec3{0.0f, 0.0f, 0.0f};
            e.PushPosition(nextPos);

            e.emitAccum += targetPerSec * safeDt * emitGain;
            const int spawnCount = static_cast<int>(e.emitAccum);
            if (spawnCount <= 0) continue;
            e.emitAccum -= static_cast<float>(spawnCount);

            const float invCount = 1.0f / static_cast<float>(spawnCount);
            for (int s = 0; s < spawnCount; ++s) {
                const float t = (static_cast<float>(s) + 0.5f) * invCount;

                FlurryVec3 spawnPos;
                FlurryVec3 tangent;
                if (cfg.useSplineEmission) {
                    spawnPos = EvalCatmullRomPos(
                        e.history[0], e.history[1], e.history[2], e.history[3], t);
                    tangent = EvalCatmullRomTangent(
                        e.history[0], e.history[1], e.history[2], e.history[3], t);
                } else {
                    spawnPos = e.history[1] + (e.history[2] - e.history[1]) * t;
                    const FlurryVec3 diff = e.history[2] - e.history[1];
                    const float lenSq = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
                    tangent = (lenSq > 1e-8f) ? (diff * (1.0f / std::sqrt(lenSq)))
                                              : FlurryVec3{1.0f, 0.0f, 0.0f};
                }

                // Outward from the emitter's own centre: the screen's, or its lotus's.
                const float relX = spawnPos.x - e.centre.x, relY = spawnPos.y - e.centre.y;
                const float rLenSq = relX * relX + relY * relY;
                FlurryVec3 radialDir{0.0f, 0.0f, 0.0f};
                if (rLenSq > 1e-4f) {
                    const float invR = 1.0f / std::sqrt(rLenSq);
                    radialDir = {relX * invR, relY * invR, 0.0f};
                }

                // In a pond, smoke drifts in proportion to its own lotus's size.
                const float driftScale = (cfg.layout == EmitterLayout::PolarRose && cfg.pondBlooms > 1)
                    ? (cfg.pondFlowerRadius / 0.78f) * e.bloomOpen : 1.0f;
                const float driftSpeed = worldRadius * 0.08f * driftScale * (1.0f + audioBass * cfg.audioBloomResponse);
                ModernSmokeParticle& p = pool[writeCursor_];
                writeCursor_ = (writeCursor_ + 1) % pool.size();

                p.pos     = spawnPos;
                /* Smoke drifts outward by default. With momentum inheritance it
                 * leaves with a fraction of its emitter's velocity instead, so it
                 * stays on the emitter's path (Choreography). */
                if (cfg.pulsePeriod > 0.0f) {
                    /* A pulsing bell sheds smoke in a ring, each spawn a golden angle
                     * round from the last, flattened and tilted downward like a bell's
                     * rim: fast while the bell contracts, slow as it glides. The smoke
                     * then sinks and trails below the bell like tentacles. */
                    const float a    = static_cast<float>(std::fmod(static_cast<double>(e.shed++) * 2.399963229728653,
                                                                    kTwoPiD));
                    const float ringSpeed = worldRadius * cfg.pulseSpread * (0.25f + e.pulse);
                    p.vel = FlurryVec3{ std::cos(a) * ringSpeed, (0.55f * std::sin(a) - 0.25f) * ringSpeed, 0.0f } +
                            emitterVel * cfg.emitterMomentumInherit;
                } else {
                    p.vel = (cfg.emitterMomentumInherit > 0.0f)
                        ? emitterVel * cfg.emitterMomentumInherit
                        : tangent * (driftSpeed * 0.45f) + radialDir * (driftSpeed * 0.55f);
                }
                const float spawnSpeed = (cfg.pulsePeriod > 0.0f || cfg.emitterMomentumInherit > 0.0f)
                    ? std::sqrt(p.vel.x * p.vel.x + p.vel.y * p.vel.y + p.vel.z * p.vel.z)
                    : driftSpeed;
                p.tangent = tangent;
                p.radius  = cfg.particleBaseSize * (worldRadius / kReferenceWorldRadius);
                p.aspect  = cfg.particleAspect;
                p.age     = 0.0f;
                p.alive   = 1;
                p.glow    = birthGlow;
                p.life    = cfg.smokeLifetime;   // every layout here: one lifetime and the preset's fall
                p.fall    = 1.0f;
                if (cfg.colorSource == ModernColorSource::ClassicHueCycle) {
                    /* hueStreamSpread offsets each stream's place on the colour wheel by
                     * its share of the cycle: 0 keeps the classic shared hue, 1 spaces N
                     * streams evenly (120 degrees apart for Choreography's three). */
                    const float streamHueOffset =
                        (e.phaseOffset / kTwoPi) * cfg.hueCycleSeconds * cfg.hueStreamSpread;
                    EvalClassicCycledHue(elapsedTime + hueSeed_ + streamHueOffset + e.hueOffset, cfg.hueCycleSeconds,
                                         e.phaseOffset,
                                         elapsedTime * cfg.streamSpeed * kRotPerSec, p.hue);
                    p.color = EvalCycledColor(p.hue, 0.0f, spawnSpeed, cfg);
                } else {
                    p.color = EvalAgeVelocityColor(0.0f, spawnSpeed, cfg);
                }
            }
        }
    }

private:
    /* SnowAndLights: Holiday's season look (C12.17.2026b, 2026-12-17). Two kinds of
     * particle share the pool, each with its own life and fall (ModernSmokeParticle):
     *   - Bulbs: pool[0 .. numStreams - 1], one particle per bulb that never dies. Each
     *     step it is put back on its bulb with the bulb's colour, and given an age whose
     *     place on the age gradient is the bulb's twinkle: the gradient is flat, then fades
     *     to dark over its last stretch (from stop 2), so a dimmer bulb is an older one.
     *     One particle per bulb glows the same at any frame rate. Its glow stays 1, so a
     *     beat never touches it: only smoke born on a beat brightens, and the bloom
     *     (tests/modern_beat_light_check.cpp).
     *   - Snow: the rest of the pool, as a ring. Flakes start just above the top edge, at
     *     places and depths from a hash of their number, already at the speed their fall
     *     settles to, and live exactly long enough to fall past the bottom edge, so the
     *     pool holds only flakes on screen. Depth sets size, speed and brightness: near
     *     flakes are larger, fall faster and sit out of focus (bokeh).
     * A bulb swings on an ellipse, across the screen and in depth, at a steady pace, so it
     * never stops (a stop reads as a stalled clock to tests/modern_clock_check.cpp); its
     * strand also roams a slow circle, its swags deepen and ease over minutes, and the
     * bulbs creep along their strand one place every four minutes, wrapping round off
     * screen, so no pixel stays lit for long. Everything is a function of the simulation
     * clock and a flake's number, never real time or a random device, so a run repeats
     * exactly. Starting values, to tune by eye. */
    static constexpr float kBulbLife  = 4.0f;   // a bulb particle's life; its age is its twinkle
    static constexpr float kBulbScale = 4.0f;   // a bulb's radius, in particleBaseSize
    static constexpr int   kWireBeads = 6;      // faint beads of wire between one bulb and the next
    static constexpr int   kSkyStars  = 300;    // the starfield, over the screen and the margin the sway brings in
    static constexpr int   kAdventStars = 24;   // one a day, Dec 1 to 24; Dec 25 brings the comet

    /* The sky's sway about its pole above the screen, in radians: up to 12.6 degrees either
     * way over 5.2 hours, so at its fastest it turns as fast as the real sky (once a
     * sidereal day), yet never carries the advent stars off the screen, however long a run
     * lasts. A full turn would. Simulation time, so every run starts with the sky level. */
    static double SkySway(double t) {
        constexpr double kSiderealDay = 86164.0905;
        constexpr double kSwing       = 0.22;
        return kSwing * std::sin(WrapAngle(kTwoPiD * t / (kSwing * kSiderealDay)));
    }

    // A number in [0, 1) from a flake's number and a salt.
    static float Hash01(long long n, int salt) {
        return static_cast<float>(ArcHash(salt, 0x5eed, n) >> 8) * (1.0f / 16777216.0f);
    }

    /* A bulb's twinkle at time t, 0 dark to 1 lit. Each bulb has a rhythm of its own,
     * 2.6 to 6 s by a golden-ratio sequence, at its own phase: lit for most of it, then a
     * smooth dip that is fully dark through its middle. */
    static float BulbTwinkle(size_t i, double t) {
        constexpr double kDip = 0.30;   // the dip's share of the rhythm
        const double g      = std::fmod(static_cast<double>(i) * 0.6180339887498949, 1.0);
        const double period = 2.6 + 3.4 * g;
        const double phase  = std::fmod(static_cast<double>(i) * 0.3819660112501051 + 0.5 * g, 1.0);
        const double u      = std::fmod(t / period + phase, 1.0);
        if (u < 1.0 - kDip) return 1.0f;
        const double v = (u - (1.0 - kDip)) / kDip;          // 0 to 1 across the dip
        const double s = 0.5 - 0.5 * std::cos(kTwoPiD * v);  // 0, up to 1, back to 0
        const double b = 1.0 - (std::min)(s / 0.85, 1.0);    // dark through the dip's middle
        return static_cast<float>(b * b * (3.0 - 2.0 * b));
    }

    /* The classic 1960s filament strand (Luke, 2026-12-17): red, green, blue, orange and
     * white, in that order along each strand, each strand starting at its own place in
     * it. Painted glass over a warm filament, so the colours are deep and the white is
     * warm; blue glass passes the least light (kBulbGlass). Inspired, not copied (Luke):
     * each bulb drifts slowly within its colour's family, on a period of its own, from one
     * end below to the other and back. Each family keeps its brightest channel at 1 at
     * both ends, so a drifting colour still has it at 1, as StreamColors requires. */
    static constexpr float kBulbFamilies[5][2][3] = {
        { { 1.00f, 0.08f, 0.04f }, { 1.00f, 0.22f, 0.32f } },   // red: deep red to rose
        { { 0.10f, 1.00f, 0.30f }, { 0.42f, 1.00f, 0.10f } },   // green: emerald to spring green
        { { 0.16f, 0.32f, 1.00f }, { 0.42f, 0.24f, 1.00f } },   // blue: cobalt to violet
        { { 1.00f, 0.56f, 0.05f }, { 1.00f, 0.36f, 0.04f } },   // orange: amber to tangerine
        { { 1.00f, 0.84f, 0.60f }, { 1.00f, 0.92f, 0.80f } },   // white: warm to soft white
    };
    static constexpr float kBulbGlass[5] = { 0.95f, 0.85f, 0.70f, 1.00f, 1.00f };   // each colour's brightness when lit

    int BulbColorIndex(const FlurryPresetConfig& cfg, size_t i) const {
        int k = 0, j = 0, perStrand = 1;
        BulbStrand(cfg, i, k, j, perStrand);
        return (j + 2 * k) % 5;
    }

    // A bulb's colour at time t, brightest channel 1: its family's, drifting over 47 to 84 s.
    void BulbHue(const FlurryPresetConfig& cfg, size_t i, double t, float out[3]) const {
        const int    c      = BulbColorIndex(cfg, i);
        const double g      = std::fmod(static_cast<double>(i) * 0.6180339887498949, 1.0);
        const double period = 47.0 + 37.0 * g;
        const double phase  = kTwoPiD * std::fmod(static_cast<double>(i) * 0.3819660112501051, 1.0);
        const float  s      = static_cast<float>(0.5 + 0.5 * std::sin(WrapAngle(kTwoPiD * t / period + phase)));
        const float* lo = kBulbFamilies[c][0];
        const float* hi = kBulbFamilies[c][1];
        for (int k = 0; k < 3; ++k) out[k] = lo[k] + (hi[k] - lo[k]) * s;
    }

    // Bulb i's strand k, and its place j along it; perStrand bulbs to a strand.
    void BulbStrand(const FlurryPresetConfig& cfg, size_t i, int& k, int& j, int& perStrand) const {
        const int strands = ClampVal(cfg.lightStrands, 1, 4);
        perStrand = (std::max)(static_cast<int>(emitters_.size()) / strands, 1);
        k = (std::min)(static_cast<int>(i) / perStrand, strands - 1);
        j = static_cast<int>(i) - k * perStrand;
    }

    /* A point on strand k at place q, at time t: bulb j hangs at q = j, and the wire between
     * it and the next at the fractions in between. hw and hh: the surface's half-width and
     * half-height. */
    FlurryVec3 StrandPoint(const FlurryPresetConfig& cfg, int k, double q, int perStrand, double t,
                           float audioBass, float wr, float hw, float hh) const {
        constexpr double kPiD = 3.141592653589793;
        constexpr double kSwags[4] = { 2.0, 3.0, 2.0, 3.0 };            // swags across the screen
        /* The hook line, a fraction of hh, with gaps between strands. The first three swag across
         * the upper sky; the fourth hangs below the centre, so its bulbs sit in the lower third
         * (Luke, 2026-12-24: the bottom of every screen looked empty), with open sky between
         * for the advent stars, the lowest of which are 0.59 hh below the centre. The whole set
         * sits 0.14 hh lower than the three-strand one did (Luke, the same day: it was
         * top-justified), so on a landscape screen there is the same room, about 0.22 hh, above
         * the top strand's hooks as below the bottom strand's swags. */
        constexpr float  kHook[4]  = { 0.78f, 0.44f, 0.10f, -0.58f };
        constexpr float  kSag[4]   = { 0.24f, 0.22f, 0.26f, 0.20f };    // swag depth, a fraction of wr
        constexpr float  kDepth[4] = { 0.06f, -0.05f, 0.10f, 0.0f };    // z, a fraction of wr
        constexpr double kSwing[4] = { 7.3, 8.9, 6.1, 9.7 };            // seconds per swing
        constexpr double kCrawlSeconds = 240.0;   // the bulbs move one place along their strand this often

        // The place along the strand, 0 to 1 from the left anchor to the right; both anchors
        // are off screen, so the wrap from 1 back to 0 happens out of sight.
        const double u    = std::fmod((q + 0.5) / perStrand + t / (kCrawlSeconds * perStrand) + 0.37 * k, 1.0);
        const float  sw   = std::sin(WrapAngle(kPiD * kSwags[k] * u));
        const float  hang = sw * sw;   // 0 at a hook, 1 at the bottom of a swag
        const float  sag  = wr * kSag[k] * (1.0f + 0.25f * std::sin(WrapAngle(kTwoPiD * t / (293.0 + 41.0 * k))));
        const float  hook = hh * kHook[k] + wr * 0.05f * std::sin(WrapAngle(kTwoPiD * t / (347.0 + 29.0 * k) + k));
        // The swing: an ellipse, across the screen and in depth, at a steady pace. Points
        // near a hook swing less; bass swings every strand further.
        const float  amp   = wr * cfg.lightSway * (0.3f + 0.7f * hang) * (1.0f + audioBass * cfg.audioBloomResponse);
        const float  swing = WrapAngle(kTwoPiD * (t / kSwing[k] - 0.35 * u) + 1.7 * k);
        // The strand's slow circle, at constant speed.
        const float  roam  = WrapAngle(kTwoPiD * t / (181.0 + 23.0 * k) + 2.1 * k);
        const FlurryVec3 pos{
            (2.0f * static_cast<float>(u) - 1.0f) * hw * 1.12f + amp * std::cos(swing) + wr * 0.04f * std::cos(roam),
            hook - sag * hang + wr * 0.03f * std::sin(roam),
            wr * kDepth[k] + 0.6f * amp * std::sin(swing)
        };
        return ApplySceneMotion(pos, cfg, t, wr);
    }

    FlurryVec3 BulbPosition(const FlurryPresetConfig& cfg, size_t i, double t, float audioBass,
                            float wr, float hw, float hh) const {
        int k = 0, j = 0, perStrand = 1;
        BulbStrand(cfg, i, k, j, perStrand);
        return StrandPoint(cfg, k, static_cast<double>(j), perStrand, t, audioBass, wr, hw, hh);
    }

    void StepSnowAndLights(const FlurryPresetConfig& cfg, float dt, double elapsedTime,
                           float audioBass, float audioBeat, float wr, float halfW, float halfH,
                           std::vector<ModernSmokeParticle>& pool) {
        const float  ws    = wr / kReferenceWorldRadius;
        const float  hw    = (halfW > 0.0f) ? halfW : 1.6f * wr;
        const float  hh    = (halfH > 0.0f) ? halfH : wr;
        const size_t bulbs = (std::min)(emitters_.size(), pool.size());
        const float  stepDt = (std::max)(dt, 0.0f);

        // The bulbs. Twinkle as age: lit at the gradient's knee (stop 2), dark at its end.
        const float knee = ClampVal(cfg.ageGradient[2].position, 0.0f, 0.99f);
        for (size_t i = 0; i < bulbs; ++i) {
            const FlurryVec3 pos = BulbPosition(cfg, i, elapsedTime, audioBass, wr, hw, hh);
            emitters_[i].PushPosition(pos);
            // The twinkle times the glass: a lit blue bulb is dimmer than a lit white one.
            const float twinkle = BulbTwinkle(i, elapsedTime) * kBulbGlass[BulbColorIndex(cfg, i)];
            ModernSmokeParticle& p = pool[i];
            p.pos     = pos;
            p.vel     = FlurryVec3{0.0f, 0.0f, 0.0f};
            p.tangent = FlurryVec3{1.0f, 0.0f, 0.0f};
            p.radius  = cfg.particleBaseSize * kBulbScale * ws;
            p.aspect  = 1.0f;
            p.alive   = 1;
            p.glow    = 1.0f;
            p.life    = kBulbLife;
            p.fall    = 0.0f;
            // The update adds this step's dt to the age before reading the gradient.
            p.age     = kBulbLife * (knee + (0.9999f - knee) * (1.0f - twinkle)) - stepDt;
            BulbHue(cfg, i, elapsedTime, p.hue);
            p.color   = EvalCycledColor(p.hue, p.age / p.life, 0.0f, cfg);
        }

        /* The wire: faint beads between each bulb and the next along its strand, so a swag
         * still reads while its bulbs twinkle. Kept like the bulbs, in the slots after them. */
        const size_t wire = (std::min)(bulbs * static_cast<size_t>(kWireBeads), pool.size() - bulbs);
        constexpr float kWire[3] = { 0.016f, 0.020f, 0.015f };   // a dark green-grey, barely there
        for (size_t w = 0; w < wire; ++w) {
            int k = 0, j = 0, perStrand = 1;
            BulbStrand(cfg, w / kWireBeads, k, j, perStrand);
            const double q = j + static_cast<double>(w % kWireBeads + 1) / static_cast<double>(kWireBeads + 1);
            ModernSmokeParticle& p = pool[bulbs + w];
            p.pos     = StrandPoint(cfg, k, q, perStrand, elapsedTime, audioBass, wr, hw, hh);
            p.vel     = FlurryVec3{0.0f, 0.0f, 0.0f};
            p.tangent = FlurryVec3{1.0f, 0.0f, 0.0f};
            p.radius  = cfg.particleBaseSize * 0.8f * ws;
            p.aspect  = 1.0f;
            p.alive   = 1;
            p.glow    = 1.0f;
            p.life    = kBulbLife;
            p.fall    = 0.0f;
            p.age     = 0.0f;
            p.hue[0]  = kWire[0];
            p.hue[1]  = kWire[1];
            p.hue[2]  = kWire[2];
            p.color   = EvalCycledColor(p.hue, 0.0f, 0.0f, cfg);
        }
        /* The sky (Luke, 2026-12-17): a twinkling starfield behind the strands; the advent
         * stars, one a day from Dec 1, the newest the brightest; and from Dec 25 the comet's
         * head. All of it sways about a pole above the screen (SkySway), against burn-in.
         * Kept like the bulbs, in the slots after the wire; a star's twinkle is its age. */
        size_t slot = bulbs + wire;
        const double skyAngle = SkySway(elapsedTime);
        const float  poleY = hh + 0.8f * wr;
        const float  skyC  = std::cos(static_cast<float>(skyAngle));
        const float  skyS  = std::sin(static_cast<float>(skyAngle));
        auto turn = [&](float x, float y) {
            const float dy = y - poleY;
            return FlurryVec3{ x * skyC - dy * skyS, poleY + x * skyS + dy * skyC, 0.0f };
        };
        auto keep = [&](ModernSmokeParticle& p, const FlurryVec3& pos, float radius, float lit,
                        const float tint[3], float level) {
            p.pos     = pos;
            p.vel     = FlurryVec3{0.0f, 0.0f, 0.0f};
            p.tangent = FlurryVec3{1.0f, 0.0f, 0.0f};
            p.radius  = radius;
            p.aspect  = 1.0f;
            p.alive   = 1;
            p.glow    = 1.0f;
            p.life    = kBulbLife;
            p.fall    = 0.0f;
            p.age     = kBulbLife * (knee + (0.9999f - knee) * (1.0f - ClampVal(lit, 0.0f, 1.0f))) - stepDt;
            p.hue[0]  = tint[0] * level;
            p.hue[1]  = tint[1] * level;
            p.hue[2]  = tint[2] * level;
            p.color   = EvalCycledColor(p.hue, p.age / p.life, 0.0f, cfg);
        };

        // The starfield: mostly dim, a few bright, thinning toward the bottom, each scintillating.
        const size_t stars = (std::min)(static_cast<size_t>(kSkyStars), pool.size() - slot);
        constexpr float kStarTints[4][3] = {
            { 0.78f, 0.86f, 1.00f }, { 1.00f, 1.00f, 1.00f }, { 1.00f, 0.93f, 0.76f }, { 1.00f, 0.80f, 0.70f } };
        for (size_t s = 0; s < stars; ++s) {
            const long long n  = static_cast<long long>(s);
            const float x      = (2.0f * Hash01(n, 11) - 1.0f) * hw * 1.45f;
            const float y      = hh + 0.10f * wr - (2.0f * hh + 0.30f * wr) * std::pow(Hash01(n, 12), 1.35f);
            const float bright = 0.35f + 0.65f * Hash01(n, 15) * Hash01(n, 15);
            const double p1 = 0.7 + 1.6 * Hash01(n, 16), p2 = 1.1 + 2.3 * Hash01(n, 17);
            const float twinkle = static_cast<float>(0.78 + 0.22 *
                std::sin(WrapAngle(kTwoPiD * elapsedTime / p1 + 6.0 * Hash01(n, 18))) *
                std::sin(WrapAngle(kTwoPiD * elapsedTime / p2 + 6.0 * Hash01(n, 19))));
            const float* tint = kStarTints[static_cast<int>(Hash01(n, 13) * 4.0f) & 3];
            const float size  = 0.22f + 0.28f * Hash01(n, 14) * Hash01(n, 14);   // pinpoints, smaller than the far flakes
            keep(pool[slot + s], turn(x, y), cfg.particleBaseSize * ws * size, bright * twinkle, tint, 0.38f);
        }
        slot += stars;

        /* The advent stars, on low-discrepancy (R2) places: well spread, the same every year,
         * more of them in the open sky below the upper strands and above the lowest. Each is a crisp silver-white core
         * with a four-point flare (two thin spikes, across and up), so it reads as a star
         * among the round bulbs (render, 12/17: plain round ones passed for white bulbs). */
        const int    adventLit = ClampVal(cfg.adventDay, 0, 25);
        const int    lit       = (std::min)(adventLit, kAdventStars);
        const size_t advent    = (std::min)(static_cast<size_t>(kAdventStars) * 3, pool.size() - slot);
        constexpr float kAdventTint[3] = { 0.86f, 0.92f, 1.00f };   // silver-white, cooler than any bulb
        /* A spike is a particle stretched along its tangent (aspect). The update turns a
         * particle's tangent to its velocity, and the curl nudges even a kept particle, so a
         * spike is given a velocity along its own direction, far stronger than the nudge,
         * and set back by one step's travel so the update brings it to its place. */
        const float spikeHold = (std::max)(0.15f * wr, 60.0f);
        for (size_t q = 0; q < advent; ++q) {
            const size_t d    = q / 3;
            const int    part = static_cast<int>(q % 3);   // 0 the core, 1 the spike across, 2 the spike up
            ModernSmokeParticle& p = pool[slot + q];
            if (static_cast<int>(d) >= lit) { p.alive = 0; continue; }
            const double k1 = static_cast<double>(d + 1);
            const float  u  = static_cast<float>(std::fmod(0.5 + k1 * 0.7548776662466927, 1.0));
            const float  v  = static_cast<float>(std::fmod(0.5 + k1 * 0.5698402909980532, 1.0));
            const bool   newest = static_cast<int>(d) == lit - 1 && adventLit <= kAdventStars;
            const float  breath = 0.90f + 0.10f * std::sin(WrapAngle(kTwoPiD * elapsedTime / (5.0 + 0.37 * k1) + k1));
            const float  shine  = (newest ? 1.0f : 0.82f) * breath;
            // Down 0.14 hh with the strands (kHook in StrandPoint), keeping their open sky.
            const FlurryVec3 at = turn((2.0f * u - 1.0f) * 0.62f * hw, -0.59f * hh + 1.15f * hh * v);
            if (part == 0) {
                keep(p, at, cfg.particleBaseSize * ws * 1.6f, shine, kAdventTint, 1.20f);
                continue;
            }
            const float dx = (part == 1) ? 1.0f : 0.0f;
            const float dy = (part == 1) ? 0.0f : 1.0f;
            keep(p, FlurryVec3{ at.x - dx * spikeHold * stepDt, at.y - dy * spikeHold * stepDt, at.z },
                 cfg.particleBaseSize * ws * 1.4f, shine, kAdventTint, 0.35f);
            p.vel     = FlurryVec3{ dx * spikeHold, dy * spikeHold, 0.0f };
            p.tangent = FlurryVec3{ dx, dy, 0.0f };
            p.aspect  = 7.0f;
        }
        slot += advent;

        /* The comet's head from Dec 25: a bright nucleus inside a soft blue-white coma, gliding
         * head first, away from its tails (Luke, 2026-12-25: a still comet looked painted on). A
         * pass runs kCometPass seconds down and to the right, along the line its tails point back
         * up, kCometTrack of a worldRadius in all: about 3 px a second on the MacBook panel, slow
         * enough to stay a comet and quick enough to see. Its whole path keeps to the open sky
         * between the third strand and the fourth (kHook in StrandPoint). It fades in over a
         * pass's first eighth and out over its last, slipping back unseen to come round again,
         * and sheds its tails in proportion, so they thin with it. The tails are particles shed
         * as it goes, so they stream out behind it of themselves. A run starts a third of the way
         * into a pass, with the comet already lit. */
        constexpr double kCometPass  = 160.0;
        constexpr float  kCometTrack = 0.50f;
        constexpr double kCometStart = 0.35;
        const bool comet = adventLit >= 25;
        const float tailAngle = 2.618f + static_cast<float>(skyAngle);   // 150 degrees, away from a sun below the horizon
        const float heading   = tailAngle - 3.14159265f;                 // head first, away from its tails
        const float pass      = static_cast<float>(std::fmod(elapsedTime / kCometPass + kCometStart, 1.0));
        const float along     = (pass - 0.5f) * kCometTrack * wr;
        const FlurryVec3 path = turn(0.28f * hw, -0.37f * hh);
        const FlurryVec3 head{ path.x + along * std::cos(heading), path.y + along * std::sin(heading), path.z };
        const float fadeIn    = ClampVal(pass / 0.125f, 0.0f, 1.0f);
        const float fadeOut   = ClampVal((1.0f - pass) / 0.125f, 0.0f, 1.0f);
        const float cometShine = fadeIn * fadeIn * (3.0f - 2.0f * fadeIn) * fadeOut * fadeOut * (3.0f - 2.0f * fadeOut);
        const size_t cometKept = (std::min)(static_cast<size_t>(2), pool.size() - slot);
        constexpr float kNucleus[3] = { 0.95f, 0.97f, 1.00f };
        constexpr float kComa[3]    = { 0.55f, 0.75f, 1.00f };
        for (size_t c = 0; c < cometKept; ++c) {
            ModernSmokeParticle& p = pool[slot + c];
            if (!comet || cometShine <= 0.0f) { p.alive = 0; continue; }
            if (c == 0) keep(p, head, cfg.particleBaseSize * ws * 4.5f, cometShine, kNucleus, 1.60f);
            else        keep(p, head, cfg.particleBaseSize * ws * 14.0f, cometShine, kComa, 0.28f);
        }
        slot += cometKept;
        const size_t kept = slot;
        /* Two rings after the kept slots: the snow's, and from Dec 25 the comet's tails',
         * so the tails' quick turnover never overwrites a flake still falling (render, 12/17:
         * one shared ring had lost the lower half's snow within 20 s). The tails' ring holds
         * 458 particles a second for 5.4 s, the longest a grain lives, before it wraps. */
        constexpr size_t kTailSlots = 2600;
        const size_t tailSlots = comet ? (std::min)(kTailSlots, (pool.size() - kept) / 2) : 0;
        const size_t snowEnd   = pool.size() - tailSlots;
        if (snowCursor_ < kept || snowCursor_ >= snowEnd) snowCursor_ = kept;
        if (tailCursor_ < snowEnd || tailCursor_ >= pool.size()) tailCursor_ = snowEnd;

        // The snow, in its ring.
        const size_t snowSlots = snowEnd - kept;
        if (snowSlots == 0) return;
        const float drag   = (std::max)(cfg.fluidDrag, 0.05f);
        const float vt     = (std::max)(std::fabs(cfg.buoyancyY) * ws / drag, 0.02f * wr);   // a fall of 1 settles to this
        const float top    = hh + 0.06f * wr;
        const float bottom = -hh - 0.10f * wr;   // past the edge, so a flake's last fade is out of sight
        // A flake lives about (top - bottom) / (0.8 vt) on average; the ring must hold them all.
        const float meanLife = (top - bottom) / (0.8f * vt);
        float rate = cfg.snowPerSecond * cfg.densityScale * (hw / (1.6f * wr));
        rate = (std::min)(rate, 0.9f * static_cast<float>(snowSlots) / meanLife);
        snowAccum_ += rate * stepDt;
        int spawn = static_cast<int>(snowAccum_);
        snowAccum_ -= static_cast<float>(spawn);
        /* The first step fills the sky, so the screen saver does not open on a clear night
         * that takes half a minute to fill: as many flakes as the snowfall keeps on screen,
         * spread from the top to the bottom. */
        int fill = 0;
        if (!snowPrimed_) {
            snowPrimed_ = true;
            fill = static_cast<int>(rate * meanLife);
        }

        constexpr float kSnow[3] = { 0.117f, 0.123f, 0.142f };   // a cool white, about an eighth of a bulb
        const float birthGlow = 1.0f + cfg.audioBeatGlow * ClampVal(audioBeat, 0.0f, 1.0f);
        for (int s = 0; s < fill + spawn; ++s) {
            const bool  anywhere = s < fill;   // the first step's fill, at any height
            const long long n = flakeIndex_++;
            const float depth = std::pow(Hash01(n, 2), 1.6f);   // 0 far to 1 near; most flakes are far
            const float fall  = 0.55f + depth;                  // near flakes fall faster
            ModernSmokeParticle& p = pool[snowCursor_];
            snowCursor_ = (snowCursor_ + 1 < snowEnd) ? snowCursor_ + 1 : kept;
            p.pos     = FlurryVec3{ (2.0f * Hash01(n, 1) - 1.0f) * hw * 1.08f,
                                    anywhere ? bottom + (top - bottom) * Hash01(n, 3) : top + 0.12f * wr * Hash01(n, 3),
                                    wr * (0.85f * depth - 0.35f) };
            p.vel     = FlurryVec3{ 0.0f, -vt * fall, 0.0f };
            p.tangent = FlurryVec3{ 0.0f, -1.0f, 0.0f };
            p.radius  = cfg.particleBaseSize * ws * (0.45f + 1.4f * depth);
            p.aspect  = 1.0f;
            p.age     = 0.0f;
            p.alive   = 1;
            p.glow    = birthGlow;
            p.fall    = fall;
            p.life    = (p.pos.y - bottom) / (vt * fall);
            const float white = 0.75f + 0.5f * depth;   // nearer flakes a little brighter
            p.hue[0]  = kSnow[0] * white;
            p.hue[1]  = kSnow[1] * white;
            p.hue[2]  = kSnow[2] * white;
            p.color   = EvalCycledColor(p.hue, 0.0f, vt * fall, cfg);
        }

        /* The comet's tails, from Dec 25: a narrow, straight ion tail in faint blue; a broad
         * dust tail in white-gold that droops a little as it goes (its fall); and grains shed
         * off the dust tail that drift down, flutter in the snow's curl and fade. A tail
         * particle spends its whole life on the gradient's last stretch (its age starts at
         * the knee), so it fades from birth to end and the tails thin with distance. Rates
         * are per second, so a tail looks the same at any frame rate; a beat makes the
         * particles born on it glint, as it does the flakes. */
        if (comet) {
            struct Tail { float rate, speed, spread, life, fall, radius, aspect, level; float tint[3]; };
            // More, larger and fainter than a first try's (render, 12/17), so each tail blends into
            // one glow; 458 a second in all, which the tails' ring is sized for (kTailSlots).
            static constexpr Tail kTails[3] = {
                { 180.0f, 0.90f, 0.04f, 2.2f, 0.0f, 2.0f, 4.0f, 0.36f, { 0.45f, 0.70f, 1.00f } },   // ion
                { 260.0f, 0.55f, 0.25f, 3.0f, 1.4f, 3.2f, 2.0f, 0.26f, { 1.00f, 0.88f, 0.62f } },   // dust
                {  18.0f, 0.35f, 0.45f, 4.5f, 2.2f, 1.0f, 1.0f, 0.90f, { 1.00f, 0.92f, 0.75f } },   // grains
            };
            for (int k = 0; k < 3; ++k) {
                const Tail& tl = kTails[k];
                cometAccum_[k] += tl.rate * cometShine * stepDt;   // shed as brightly as the head shines
                const int count = static_cast<int>(cometAccum_[k]);
                cometAccum_[k] -= static_cast<float>(count);
                for (int c = 0; c < count; ++c) {
                    const long long n  = cometIndex_++;
                    const float a      = tailAngle + tl.spread * (2.0f * Hash01(n, 21) - 1.0f);
                    const float speed  = wr * tl.speed * (0.7f + 0.6f * Hash01(n, 22));
                    const float jr     = wr * 0.012f * Hash01(n, 23);
                    const float ja     = kTwoPi * Hash01(n, 24);
                    const float life   = tl.life * (0.8f + 0.4f * Hash01(n, 25));
                    ModernSmokeParticle& p = pool[tailCursor_];
                    tailCursor_ = (tailCursor_ + 1 < pool.size()) ? tailCursor_ + 1 : snowEnd;
                    p.pos     = FlurryVec3{ head.x + jr * std::cos(ja), head.y + jr * std::sin(ja), 0.0f };
                    p.vel     = FlurryVec3{ speed * std::cos(a), speed * std::sin(a), 0.0f };
                    p.tangent = FlurryVec3{ std::cos(a), std::sin(a), 0.0f };
                    p.radius  = cfg.particleBaseSize * ws * tl.radius;
                    p.aspect  = tl.aspect;
                    p.alive   = 1;
                    p.glow    = birthGlow;
                    p.fall    = tl.fall;
                    p.life    = life / (1.0f - knee);   // its whole visible life on the fade
                    p.age     = knee * p.life;
                    p.hue[0]  = tl.tint[0] * tl.level;
                    p.hue[1]  = tl.tint[1] * tl.level;
                    p.hue[2]  = tl.tint[2] * tl.level;
                    p.color   = EvalCycledColor(p.hue, knee, speed, cfg);
                }
            }
        }
    }

    /* Fireworks: Holiday on Dec 31 and Jan 1 (C12.17.2026b, 2026-12-17), replacing the season
     * look completely (Luke: the surprise of a familiar screen saver becoming something
     * else). Rockets rise from below the screen, slowing as they climb and trailing gold
     * sparks, and burst at their apex: a white flash, then a shell of stars flung outward
     * that brake under fluidDrag and fall under buoyancyY (negative) by their own fall,
     * while the long trail (trailDecayRate) draws every star's streak. Shells: a peony (a
     * sphere of one colour), a two-colour peony, a ring (a tilted circle) and a gold willow
     * (slow, long-lived, drooping). Launches come on a schedule at the panel's Density, and
     * every three minutes a twelve-second finale launches four times as fast: the saver
     * knows the date but not the hour, so the finale is periodic rather than at midnight.
     * A beat launches an extra shell. That changes motion on a beat, which
     * modern_beat_light_check forbids, but it checks only the listed presets and the
     * fireworks are not listed; the stars born on a beat glint, as the snow's do. Rockets
     * keep the pool's first slots, one each; everything else rings through the rest. Shell and
     * spark numbers seed the hashes, so a run repeats exactly. Starting values, to tune by eye. */
    static constexpr int    kMaxRockets        = 8;
    static constexpr float  kFireworksBaseSize = 2.4f;   // MakeHolidayFireworksPreset's particleBaseSize; Size scales from it
    static constexpr double kMeanLaunch        = 0.75;   // seconds between launches at Density 1 (1.25 left the sky empty, render 12/17)
    static constexpr double kFinaleEvery       = 180.0;
    static constexpr double kFinaleLength      = 12.0;
    /* Very wide screens (C12.19.2026b, 2026-12-19). Up to 2.4 times as wide as tall the show
     * runs as tuned: Luke's 3440 x 1440 ultrawide (2.39) and 21:9 already look full. Wider, a
     * 32:9 screen or a span across several, the same shells spread thin, so past 2.4 the
     * launches, the rocket slots and the pool grow with the width (FireworksWideFactor), and
     * every stretch of sky is as busy as on the ultrawide. Bounded for very long spans. */
    static constexpr float  kFireworksFullAspect = 2.4f;
    static constexpr float  kMaxWideFactor       = 4.0f;
    static constexpr int    kMaxRocketsWide      = 32;
    static constexpr float  kShellColors[8][3] = {
        { 1.00f, 0.16f, 0.10f }, { 0.20f, 1.00f, 0.28f }, { 0.26f, 0.46f, 1.00f }, { 1.00f, 0.80f, 0.30f },
        { 0.76f, 0.30f, 1.00f }, { 0.22f, 0.90f, 1.00f }, { 1.00f, 0.95f, 0.90f }, { 1.00f, 0.26f, 0.76f } };

    struct Shell {
        double    launch  = -1.0;   // when it was launched; below 0, the slot is free
        double    flight  = 1.3;    // seconds from launch to burst
        double    burstAt = -1.0;   // when it last burst, for StreamColors
        float     x0 = 0.0f, xA = 0.0f, yA = 0.0f;   // launch and burst x (fractions of hw), burst y (of hh)
        int       type = 0;         // 0 peony, 1 two-colour peony, 2 ring, 3 willow
        float     hueA[3] = { 1.0f, 1.0f, 1.0f };
        float     hueB[3] = { 1.0f, 1.0f, 1.0f };
        long long id = 0;           // its number, for its hashes
        float     sparks = 0.0f;    // trail sparks owed
    };

    // Starts a shell on its way at time t, its course, kind and colours from its number.
    void LaunchShell(Shell& sh, double t) {
        const long long n = shellIndex_++;
        sh.id     = n;
        sh.launch = t;
        sh.flight = 1.1 + 0.6 * Hash01(n, 41);
        sh.x0     = 1.6f * Hash01(n, 42) - 0.8f;
        sh.xA     = sh.x0 + 0.24f * (Hash01(n, 43) - 0.5f);
        sh.yA     = 0.05f + 0.65f * Hash01(n, 44);
        const float pick = Hash01(n, 45);
        sh.type   = (pick < 0.35f) ? 0 : (pick < 0.60f) ? 1 : (pick < 0.75f) ? 2 : 3;
        const int a = static_cast<int>(Hash01(n, 46) * 8.0f) & 7;
        const int b = (a + 1 + static_cast<int>(Hash01(n, 47) * 7.0f) % 7) & 7;   // never a
        for (int k = 0; k < 3; ++k) {
            sh.hueA[k] = kShellColors[a][k];
            sh.hueB[k] = kShellColors[b][k];
        }
        if (sh.type == 3) { sh.hueA[0] = 1.0f; sh.hueA[1] = 0.72f; sh.hueA[2] = 0.30f; }   // willows are gold
        sh.sparks = 0.0f;
    }

    // A shell's burst at `at`: its stars, and the flash. next() hands out ring slots.
    template <typename Next>
    void BurstShell(const FlurryPresetConfig& cfg, const Shell& sh, const FlurryVec3& at, float ws, float wr,
                    float size, float birthGlow, Next& next) {
        struct Kind { int stars; float speed, life, fall, radius, level; };
        // Wider, fuller and brighter than a first try's (render, 12/17: small, sparse bursts).
        static constexpr Kind kKinds[4] = {
            { 180, 0.62f, 2.1f, 1.0f, 1.1f, 1.00f },   // peony
            { 180, 0.62f, 2.1f, 1.0f, 1.1f, 1.00f },   // two-colour peony
            { 100, 0.68f, 2.0f, 1.0f, 1.1f, 1.00f },   // ring
            { 120, 0.40f, 3.8f, 1.7f, 1.0f, 0.75f },   // willow
        };
        constexpr float kPiF = 3.14159265f;
        const Kind& kd = kKinds[ClampVal(sh.type, 0, 3)];
        // A ring's plane, tilted at random so it shows as an ellipse.
        const float tilt  = kPiF * 0.42f * Hash01(sh.id, 61);
        const float spin  = kTwoPi * Hash01(sh.id, 62);
        const FlurryVec3 ru{ std::cos(spin), std::sin(spin), 0.0f };
        const FlurryVec3 rv{ -std::sin(spin) * std::cos(tilt), std::cos(spin) * std::cos(tilt), std::sin(tilt) };
        for (int k = 0; k < kd.stars; ++k) {
            const long long n = sh.id * 4096 + k;
            FlurryVec3 dir;
            if (sh.type == 2) {
                const float a = kTwoPi * (static_cast<float>(k) + 0.3f * Hash01(n, 63)) / static_cast<float>(kd.stars);
                dir = FlurryVec3{ ru.x * std::cos(a) + rv.x * std::sin(a), ru.y * std::cos(a) + rv.y * std::sin(a),
                                  rv.z * std::sin(a) };
            } else {
                const float z = 2.0f * Hash01(n, 64) - 1.0f;   // even over the sphere
                const float a = kTwoPi * Hash01(n, 65);
                const float r = std::sqrt((std::max)(1.0f - z * z, 0.0f));
                dir = FlurryVec3{ r * std::cos(a), r * std::sin(a), z };
            }
            const float speed = wr * kd.speed * size * (0.92f + 0.16f * Hash01(n, 66));
            const float* hue  = (sh.type == 1 && (k & 1)) ? sh.hueB : sh.hueA;
            const float dl    = std::sqrt(dir.x * dir.x + dir.y * dir.y);
            ModernSmokeParticle& p = next();
            p.pos     = at;
            p.vel     = FlurryVec3{ dir.x * speed, dir.y * speed, dir.z * speed };
            p.tangent = (dl > 1e-4f) ? FlurryVec3{ dir.x / dl, dir.y / dl, 0.0f } : FlurryVec3{ 1.0f, 0.0f, 0.0f };
            p.radius  = cfg.particleBaseSize * ws * kd.radius;
            p.aspect  = 1.4f;
            p.alive   = 1;
            p.glow    = birthGlow;
            p.life    = kd.life * (0.85f + 0.30f * Hash01(n, 67));
            p.fall    = kd.fall;
            p.age     = 0.0f;
            p.hue[0]  = hue[0] * kd.level;
            p.hue[1]  = hue[1] * kd.level;
            p.hue[2]  = hue[2] * kd.level;
            p.color   = EvalCycledColor(p.hue, 0.0f, speed, cfg);
        }
        // The flash: large, white and brief.
        ModernSmokeParticle& f = next();
        f.pos     = at;
        f.vel     = FlurryVec3{ 0.0f, 0.0f, 0.0f };
        f.tangent = FlurryVec3{ 1.0f, 0.0f, 0.0f };
        f.radius  = cfg.particleBaseSize * ws * 12.0f * size;
        f.aspect  = 1.0f;
        f.alive   = 1;
        f.glow    = birthGlow;
        f.life    = 0.16f;
        f.fall    = 0.0f;
        f.age     = 0.0f;
        f.hue[0]  = 1.60f;
        f.hue[1]  = 1.52f;
        f.hue[2]  = 1.36f;
        f.color   = EvalCycledColor(f.hue, 0.0f, 0.0f, cfg);
    }

    // How many times busier than tuned the show runs on a surface halfW wide: exactly 1 up to
    // kFireworksFullAspect times as wide as tall, then in proportion to the width, at most kMaxWideFactor.
    static float FireworksWideFactor(float worldRadius, float halfW) {
        if (worldRadius <= 0.0f || halfW <= 0.0f) return 1.0f;
        const float aspect = halfW / worldRadius;
        return (aspect > kFireworksFullAspect) ? (std::min)(aspect / kFireworksFullAspect, kMaxWideFactor) : 1.0f;
    }

    void StepFireworks(const FlurryPresetConfig& cfg, float dt, double t, float audioBeat,
                       float wr, float halfW, float halfH, std::vector<ModernSmokeParticle>& pool) {
        const float  ws      = wr / kReferenceWorldRadius;
        const float  hw      = (halfW > 0.0f) ? halfW : 1.6f * wr;
        const float  hh      = (halfH > 0.0f) ? halfH : wr;
        const float  stepDt  = (std::max)(dt, 0.0f);
        /* A very wide screen has more rockets in the air at once (FireworksWideFactor): more
         * slots, each keeping a pool slot for its head. Slots only grow; one a narrower screen
         * no longer uses is freed, so it cannot burst later where it was left. */
        const float  wide    = FireworksWideFactor(wr, hw);
        size_t slots = static_cast<size_t>(kMaxRockets);
        if (wide > 1.0f) {
            slots = (std::min)(static_cast<size_t>(kMaxRocketsWide),
                               static_cast<size_t>(std::ceil(static_cast<float>(kMaxRockets) * wide)));
            if (shells_.size() < slots)   shells_.resize(slots, Shell{});
            if (emitters_.size() < slots) emitters_.resize(slots);
        }
        const size_t rockets = (std::min)((std::min)((std::min)(shells_.size(), emitters_.size()), pool.size()), slots);
        for (size_t s = rockets; s < shells_.size(); ++s) shells_[s].launch = -1.0;
        if (rockets >= pool.size()) return;
        if (fwCursor_ < rockets || fwCursor_ >= pool.size()) fwCursor_ = rockets;
        auto next = [&]() -> ModernSmokeParticle& {
            ModernSmokeParticle& p = pool[fwCursor_];
            fwCursor_ = (fwCursor_ + 1 < pool.size()) ? fwCursor_ + 1 : rockets;
            return p;
        };
        const float size      = cfg.particleBaseSize / kFireworksBaseSize;   // the panel's Size
        const float beat      = ClampVal(audioBeat, 0.0f, 1.0f);
        const float birthGlow = 1.0f + cfg.audioBeatGlow * beat;

        // Launches: on the schedule, four times as often in a finale, and one more on a beat.
        const bool finale   = std::fmod(t, kFinaleEvery) > kFinaleEvery - kFinaleLength;
        const bool due      = t >= nextLaunch_;
        const bool beatEdge = beat > 0.6f && prevBeat_ <= 0.6f;
        prevBeat_ = beat;
        if (due || beatEdge) {
            /* One shell; on a beat across a very wide screen, about one for each ultrawide's
             * width the screen spans (wide, rounded), so the whole sky answers the beat. */
            int launches = 1;
            if (beatEdge && wide > 1.0f) launches = (std::max)(1, static_cast<int>(std::lround(wide)));
            for (size_t s = 0; s < rockets && launches > 0; ++s) {
                if (shells_[s].launch < 0.0) { LaunchShell(shells_[s], t); --launches; }
            }
            if (due) {
                // Past 2.4 times as wide as tall, as much more often as the screen is wider (wide; 1 up to 2.4).
                nextLaunch_ = t + kMeanLaunch / (std::max)(static_cast<double>(cfg.densityScale), 0.1) /
                                  static_cast<double>(wide) *
                                  (finale ? 0.25 : 1.0) * (0.4 + 1.2 * Hash01(shellIndex_, 48));
            }
        }

        // The rockets in flight, and their bursts.
        constexpr float kRocketHue[3] = { 1.00f, 0.82f, 0.52f };   // gold
        const float floorY = -hh - 0.05f * wr;                      // just below the screen
        for (size_t s = 0; s < rockets; ++s) {
            Shell& sh = shells_[s];
            ModernSmokeParticle& head = pool[s];
            if (sh.launch < 0.0) { head.alive = 0; continue; }
            const double tau = (t - sh.launch) / sh.flight;
            if (tau >= 1.0) {
                BurstShell(cfg, sh, FlurryVec3{ hw * sh.xA, hh * sh.yA, 0.0f }, ws, wr, size, birthGlow, next);
                sh.burstAt = t;
                sh.launch  = -1.0;
                head.alive = 0;
                continue;
            }
            const float u     = static_cast<float>(tau);
            const float rise  = hh * sh.yA - floorY;
            const float ease  = 1.0f - (1.0f - u) * (1.0f - u);   // slows as it climbs
            const float fl    = static_cast<float>(sh.flight);
            const FlurryVec3 at { hw * (sh.x0 + (sh.xA - sh.x0) * u), floorY + rise * ease, 0.0f };
            const FlurryVec3 vel{ hw * (sh.xA - sh.x0) / fl, rise * 2.0f * (1.0f - u) / fl, 0.0f };
            const float speed = std::sqrt(vel.x * vel.x + vel.y * vel.y);
            emitters_[s].PushPosition(at);
            // Set back by one step's travel, so the update brings it to its place (as the advent spikes are).
            head.pos     = FlurryVec3{ at.x - vel.x * stepDt, at.y - vel.y * stepDt, 0.0f };
            head.vel     = vel;
            head.tangent = (speed > 1e-3f) ? FlurryVec3{ vel.x / speed, vel.y / speed, 0.0f } : FlurryVec3{ 0.0f, 1.0f, 0.0f };
            head.radius  = cfg.particleBaseSize * ws * 1.3f;
            head.aspect  = 3.0f;
            head.alive   = 1;
            head.glow    = 1.0f;
            head.life    = 4.0f;
            head.fall    = 0.0f;
            head.age     = 0.0f;
            head.hue[0]  = kRocketHue[0] * 0.9f;
            head.hue[1]  = kRocketHue[1] * 0.9f;
            head.hue[2]  = kRocketHue[2] * 0.9f;
            head.color   = EvalCycledColor(head.hue, 0.0f, speed, cfg);
            // Its trail of sparks, 70 a second, falling away behind it.
            sh.sparks += 70.0f * stepDt;
            const int count = static_cast<int>(sh.sparks);
            sh.sparks -= static_cast<float>(count);
            for (int c = 0; c < count; ++c) {
                const long long n = sparkIndex_++;
                const float a  = kTwoPi * Hash01(n, 51);
                const float sp = wr * 0.05f * Hash01(n, 52);
                ModernSmokeParticle& p = next();
                p.pos     = at;
                p.vel     = FlurryVec3{ -vel.x * 0.12f + sp * std::cos(a), -vel.y * 0.12f + sp * std::sin(a), 0.0f };
                p.tangent = FlurryVec3{ 0.0f, -1.0f, 0.0f };
                p.radius  = cfg.particleBaseSize * ws * 0.6f;
                p.aspect  = 1.0f;
                p.alive   = 1;
                p.glow    = birthGlow;
                p.life    = 0.35f + 0.45f * Hash01(n, 53);
                p.fall    = 1.0f;
                p.age     = 0.0f;
                p.hue[0]  = kRocketHue[0] * 0.55f;
                p.hue[1]  = kRocketHue[1] * 0.55f;
                p.hue[2]  = kRocketHue[2] * 0.55f;
                p.color   = EvalCycledColor(p.hue, 0.0f, sp, cfg);
            }
        }
    }

    FlurryVec3 EvalEmitterPosition(const FlurryPresetConfig& cfg,
                                   ModernSparkEmitter& e,
                                   float dt,
                                   double elapsedTime,
                                   float audioBass,
                                   float worldRadius) {
        switch (cfg.layout) {
            case EmitterLayout::PolarRose: {
                e.theta += static_cast<double>(cfg.streamSpeed) * dt;

                const float breath = 1.0f + cfg.bloomPulseAmplitude *
                    std::sin(WrapAngle(elapsedTime * cfg.bloomPulseSpeed + e.phaseOffset * 0.5f));
                const float audioScale = 1.0f + audioBass * cfg.audioBloomResponse * 0.35f;
                if (cfg.pondBlooms > 1) {
                    /* One lotus of the pond: the same rose at its own centre, size and
                     * turn. Its streams sit evenly around the rose, as the single
                     * Lotus's three did, and trace nested whorls (radiusScale). */
                    const int    perFlower = (std::max)(cfg.numStreams / cfg.pondBlooms, 1);
                    const float  flowerR   = worldRadius * cfg.pondFlowerRadius * e.bloomOpen;
                    const double theta     = (e.theta - e.phaseOffset) +
                        kTwoPi * static_cast<float>(e.stream) / static_cast<float>(perFlower);
                    const float  r         = flowerR * e.radiusScale * breath * audioScale *
                                             std::cos(WrapAngle(cfg.rosePetalsK * theta));
                    const float  angle     = WrapAngle(theta + elapsedTime * 0.08f + e.bloomTurn);
                    const float  zCup      = std::sin(WrapAngle(2.0f * cfg.rosePetalsK * theta)) * (flowerR * 0.282f);
                    return { e.centre.x + r * std::cos(angle), e.centre.y + r * std::sin(angle), zCup };
                }
                const float maxR = worldRadius * 0.78f * e.radiusScale * breath * audioScale;

                const float petalWave = std::cos(WrapAngle(cfg.rosePetalsK * e.theta));
                const float r = maxR * petalWave;

                const float angle = WrapAngle(e.theta + elapsedTime * 0.08f);   // the rose plus a slow global spin
                const float zCup = std::sin(WrapAngle(2.0f * cfg.rosePetalsK * e.theta)) * (worldRadius * 0.22f);

                return {
                    r * std::cos(angle),
                    r * std::sin(angle),
                    zCup
                };
            }
            case EmitterLayout::ClassicStar: {
                /* Port of UpdateSpark (src/Spark.cpp): the original 2002 orbit,
                 * re-expressed in worldRadius units instead of absolute world
                 * units. The classic path is a closed form in (time, mystery):
                 * its only noise term is RandBell(5.0f * fieldCoherence) and
                 * Flurry.h defines fieldCoherence as 0, so the orbit is fully
                 * deterministic and needs no Star or Spark state here.
                 * seraphDistance is omitted: it is a pure additive Z offset for
                 * the classic camera, applied after every rotation pass, and the
                 * modern projection does not want it.
                 * kClassicXYScale is a first-pass value to tune by eye. */
                constexpr float kClassicXYScale = 0.32f;      // worldRadius fraction per normalized unit
                /* Z-to-XY ratio of the original: the classic path multiplies X and
                 * Y by cf (up to ~2.5) but leaves Z unscaled, so Z spans roughly
                 * 0.4 of the XY extent. This is a fidelity figure, not a clip
                 * defence; BuildOrthoProjection owns the frustum. */
                constexpr float kClassicZScale  = 0.45f;

                const double thisAngle = elapsedTime * cfg.streamSpeed * kRotPerSec;

                // Amplitude envelope: three summed cosines, as in the original (~1.5 to 2.5)
                float cf = std::cos(WrapAngle(7.0  * thisAngle)) +
                           std::cos(WrapAngle(3.0  * thisAngle)) +
                           std::cos(WrapAngle(13.0 * thisAngle));
                cf /= 6.0f;
                cf += 2.0f;

                /* mysteryFrac is the original's mystery / BIGMYSTERY. Even emitter
                 * spacing gives phaseOffset = 2*pi*i/N, so dividing by 2*pi*180
                 * reproduces the classic spread of mystery 0..10 over 1800:
                 * neighbouring streams stay nearly in phase and braid, instead of
                 * scattering as a full 0..2*pi offset would make them. */
                const float mysteryFrac        = e.phaseOffset / (kTwoPi * 180.0f);
                const float thisPointInRadians = kTwoPi * mysteryFrac;

                const float audioScale = 1.0f + audioBass * cfg.audioBloomResponse * 0.22f;
                const float amp        = worldRadius * kClassicXYScale * e.radiusScale * audioScale;

                // Stage 1: 3D Lissajous at frequencies 11, 12, 23
                const float px = cf * std::cos(WrapAngle(11.0 * (thisPointInRadians + 3.0  * thisAngle)));
                const float py = cf * std::sin(WrapAngle(12.0 * (thisPointInRadians + 4.0  * thisAngle)));
                const float pz =      std::cos(WrapAngle(23.0 * (thisPointInRadians + 12.0 * thisAngle)));

                // Stage 2: three rotation passes (XY, XZ, YZ), angle evolving with time
                float rot = WrapAngle(thisAngle * 0.501f + 5.01f * mysteryFrac);
                float cr  = std::cos(rot);
                float sr  = std::sin(rot);

                const float x1 = px * cr - py * sr;
                const float y1 = py * cr + px * sr;
                const float z1 = pz;

                const float x2 = x1 * cr - z1 * sr;
                const float y2 = y1;
                const float z2 = z1 * cr + x1 * sr;

                const float x3 = x2;
                const float y3 = y2 * cr - z2 * sr;
                const float z3 = z2 * cr + y2 * sr;

                // Stage 3: a second, faster XY rotation pass
                rot = WrapAngle(thisAngle * 2.501f + 85.01f * mysteryFrac);
                cr  = std::cos(rot);
                sr  = std::sin(rot);

                return {
                    (x3 * cr - y3 * sr) * amp,
                    (y3 * cr + x3 * sr) * amp,
                    z3 * amp * kClassicZScale
                };
            }

            case EmitterLayout::Choreography: {
                /* Figure-eight three-body choreography. Stream i rides the curve a
                 * fraction i/N of a period ahead (phaseOffset = 2*pi*i/N), so with
                 * N = 3 the three streams are the three bodies. The shared phase and
                 * size come from the Kepler breathing in StepAndEmit, and bass adds a
                 * gentle swell. At full size the lobe tips reach 1.081 * 1.2 = 1.30
                 * worldRadius; with the stage's rocking and wander that fits 16:10 and
                 * wider, and it is left exactly as it is there. On a portrait screen the
                 * eight stands upright, so the infinity sign becomes an 8, and where
                 * neither way has room the dance draws in to fit (danceFit_, StepAndEmit). */
                const double tau = orbitTau_ + static_cast<double>(e.phaseOffset / kTwoPi) * kFigureEightPeriod;
                const float audioScale = 1.0f + audioBass * cfg.audioBloomResponse * 0.15f;
                const FlurryVec3 p = SampleFigureEight(tau) * (worldRadius * kChoreographyScale * orbitScale_ * audioScale);
                if (!danceUpright_ && danceFit_ >= 1.0f) return p;
                const FlurryVec3 q = p * danceFit_;
                return danceUpright_ ? FlurryVec3{ -q.y, q.x, q.z } : q;
            }
            case EmitterLayout::HorizontalWave: {
                /* A curtain (Aurora; Abyss inverted). Each stream sweeps back and forth
                 * along it at constant speed, a triangle wave, so the curtain is drawn
                 * evenly out to its ends, and N streams start evenly spaced along the
                 * sweep. The curtain's line folds where two slow waves travelling in
                 * opposite directions cross, so its shape never settles into a repeat;
                 * each stream rides a slightly different phase of the second wave, which
                 * gives the curtain some thickness. Bass deepens the folds. Smoke leaves
                 * the curtain under buoyancyY and sways in the curl field. */
                constexpr double kPiD    = 3.141592653589793;
                constexpr double kHalfPi = 1.5707963267948966;
                e.theta += static_cast<double>(cfg.streamSpeed) * dt;
                // asin(sin(theta)) is a triangle wave over [-pi/2, pi/2]: constant speed along the curtain.
                const float xn    = static_cast<float>(std::asin(std::sin(WrapAngle(e.theta))) / kHalfPi);   // -1 .. 1
                // curtainReach_ (StepAndEmit) widens the curtain to fill a wider screen, or draws
                // Abyss's shoal in on a narrower one; xs keeps its folds at the spacing they have
                // on the screen it was tuned on.
                const float xs    = xn * curtainReach_;
                const float halfW = worldRadius * cfg.waveHalfWidth * curtainReach_;
                const float foldA = worldRadius * cfg.waveAmplitude *
                                    (1.0f + audioBass * cfg.audioBloomResponse * 0.30f);
                const float fold  = 0.62f * std::sin(WrapAngle(2.3 * kPiD * xs + 0.21 * elapsedTime)) +
                                    0.38f * std::sin(WrapAngle(5.1 * kPiD * xs - 0.37 * elapsedTime +
                                                               0.35 * e.phaseOffset));
                const float depth = std::sin(WrapAngle(1.7 * kPiD * xs + 0.13 * elapsedTime));
                /* The curtain has no home row. It travels slowly above and below
                 * waveBaseline (waveDrift, an 83 s round trip), and each stream wanders
                 * above and below the curtain on a period of its own (waveStreamWander,
                 * 41 to 73 s, all primes, so the streams never fall into step): they part
                 * into separate ribbons, cross, and drift back together. Between them no
                 * band of the screen stays lit for long, which is also the burn-in guard. */
                constexpr double kWanderSeconds[8] = { 41.0, 47.0, 53.0, 59.0, 61.0, 67.0, 71.0, 73.0 };
                const double drift  = std::sin(WrapAngle(kTwoPiD * elapsedTime / 83.0));
                const double wander = std::sin(WrapAngle(kTwoPiD * elapsedTime / kWanderSeconds[e.stream % 8] +
                                                         e.phaseOffset));
                // On a taller screen the travel follows the height (curtainTall_, StepAndEmit).
                const float  rowY   = worldRadius * curtainTall_ *
                                      static_cast<float>(cfg.waveBaseline + cfg.waveDrift * drift +
                                                         cfg.waveStreamWander * wander);
                float y = rowY + foldA * fold;
                if (cfg.pulsePeriod > 0.0f) y += worldRadius * 0.04f * e.pulse;   // a bell lifts as it contracts
                return { halfW * xn,
                         y,
                         worldRadius * 0.12f * depth };
            }
            case EmitterLayout::Ring: {
                /* Event Horizon: an accretion disk round a black hole, seen at a tilt. The
                 * streams orbit at their own radii, from twice the horizon out to the
                 * disk's edge, inner ones faster, as Kepler's third law has it: angular
                 * speed streamSpeed * (worldRadius / r)^1.5, which is also what the gravity
                 * in UpdateDualPath holds steady. Each radius breathes +-10% on a prime
                 * period of its own, and the disk precesses, its tilt nodding +-8 degrees
                 * over 211 s and its long axis turning once every 307 s, so no part of the
                 * screen stays lit for long. With photonRing, stream 0 instead circles 1.5
                 * horizons out in the screen's own plane: the thin bright ring around a
                 * black hole's shadow, where its gravity bends light into orbit. */
                constexpr double kPiD      = 3.141592653589793;
                constexpr double kBreath[8] = { 53.0, 59.0, 61.0, 67.0, 71.0, 73.0, 79.0, 83.0 };
                const float rh    = worldRadius * (std::max)(cfg.exclusionRadius, 0.01f);
                const bool  ring  = cfg.photonRing && e.stream == 0;
                const int   first = cfg.photonRing ? 1 : 0;            // the first disk stream
                const int   disk  = static_cast<int>(emitters_.size()) - first;
                float r;
                if (ring) {
                    r = 1.5f * rh;
                } else {
                    const int   k  = e.stream - first;
                    const float u  = (disk > 1) ? static_cast<float>(k) / static_cast<float>(disk - 1) : 0.0f;
                    const float r0 = 2.0f * rh + (worldRadius * cfg.diskOuterRadius - 2.0f * rh) * std::pow(u, 0.8f);
                    r = r0 * (1.0f + 0.10f * std::sin(WrapAngle(kTwoPiD * elapsedTime / kBreath[k % 8] + e.phaseOffset)));
                }
                e.theta += static_cast<double>(cfg.streamSpeed) *
                           std::pow(static_cast<double>(worldRadius) / static_cast<double>(r), 1.5) * dt;
                float x = r * std::cos(WrapAngle(e.theta));
                float y = r * std::sin(WrapAngle(e.theta));
                float z = 0.0f;
                if (!ring) {
                    const double tilt = (cfg.diskTilt + 8.0 * std::sin(WrapAngle(kTwoPiD * elapsedTime / 211.0))) *
                                        (kPiD / 180.0);
                    z = y * static_cast<float>(std::sin(tilt));
                    y = y * static_cast<float>(std::cos(tilt));
                }
                const float turn = WrapAngle(kTwoPiD * elapsedTime / 307.0);   // the long axis turns
                const float ct = std::cos(turn), st = std::sin(turn);
                return { x * ct - y * st, x * st + y * ct, z };
            }
            /* NOT IMPLEMENTED. Listed explicitly rather than left to `default` so the
             * gap is visible at the call site: a preset whose layout lands here pins
             * every emitter at the world origin, which compiles, registers and renders a
             * dot at screen centre with no diagnostic. Implement the case before
             * shipping a preset that uses it.
             *   Lissajous3D    -> no preset currently specifies it */
            case EmitterLayout::Lissajous3D:
            default:
                return {0.0f, 0.0f, 0.0f};
        }
    }

    std::vector<ModernSparkEmitter> emitters_;
    size_t writeCursor_ = 0;
    float  hueSeed_     = 0.0f;   // per-instance colour-wheel offset, set in Reset
    double orbitTau_    = 0.0;    // Choreography: accumulated orbit phase, at Kepler tempo
    float  orbitScale_  = 1.0f;   // Choreography: current breath scale
    float  danceFit_    = 1.0f;   // Choreography: how far the dance draws in to fit the screen; 1 = not at all
    bool   danceUpright_ = false; // Choreography: the eight stands upright on a portrait screen
    double pondSpread_[2] = { 1.10, 0.50 };   // Lotus pond: its ellipse's half-axes, across and up, in worldRadius
    float  curtainReach_ = 1.0f;  // Aurora, Abyss: how much wider (Abyss: or narrower) than tuned the curtain runs; 1 = as tuned
    float  curtainTall_  = 1.0f;  // Aurora, Abyss: how much taller than tuned the curtain travels
    size_t    snowCursor_ = 0;     // SnowAndLights: the next snow slot (the bulbs keep the first ones)
    float     snowAccum_  = 0.0f;  // SnowAndLights: flakes owed, carried between steps
    long long flakeIndex_ = 0;     // SnowAndLights: the next flake's number, for its hash
    bool      snowPrimed_ = false; // SnowAndLights: the first step's fill is done
    float     cometAccum_[3] = { 0.0f, 0.0f, 0.0f };   // SnowAndLights: tail particles owed, per tail
    long long cometIndex_ = 0;     // SnowAndLights: the next tail particle's number, for its hash
    size_t    tailCursor_ = 0;     // SnowAndLights: the next slot in the comet tails' ring
    std::vector<Shell> shells_;    // Fireworks: one per rocket slot
    double    nextLaunch_ = 0.0;   // Fireworks: when the next scheduled launch is due
    long long shellIndex_ = 0;     // Fireworks: the next shell's number
    long long sparkIndex_ = 0;     // Fireworks: the next spark's number
    float     prevBeat_   = 0.0f;  // Fireworks: the last step's beat, to launch on its rising edge
    size_t    fwCursor_   = 0;     // Fireworks: the next slot in the ring
};

} // namespace FlurryModern
