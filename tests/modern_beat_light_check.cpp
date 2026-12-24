/* modern_beat_light_check.cpp: checks the beat light channel (FlurryPresetConfig's
 * audioBeatGlow and audioBeatBloom).
 *
 * Two simulations of each modern preset run on the same seed with the same audio,
 * except that one gets a single beat (beatPulse 1) at frame 900, 15 s in. The beat
 * must change light only, never motion, and exactly as specified:
 *   - before the beat, the two are identical, byte for byte;
 *   - on the beat frame, the bloom strength is (1 + audioBeatBloom) times the other's,
 *     and back to equal the frame after;
 *   - the particles born on the beat frame, and only they, carry a birth glow, read from
 *     the pool itself: none before the beat, none in the quiet run, and no particle
 *     gains one after the beat. (Counting bright particles by their colour cannot say
 *     this: Event Horizon hides what passes behind its shadow, and 0 times 1.8 is 0.)
 *     Wherever a glowing particle is visible, every colour channel is exactly
 *     (1 + audioBeatGlow) times the quiet run's, alpha unchanged;
 *   - positions, directions, sizes and alpha of every particle match throughout.
 * Control: with both settings 0 the beat changes nothing at all, which is every
 * preset's setting until it opts in.
 *
 *   c++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/modern_beat_light_check.cpp -o /tmp/mf_beat && /tmp/mf_beat
 */
#include "FlurryModernSimulation.h"
#include "FlurryPresetRegistry.h"
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace FlurryModern;

namespace {

constexpr int kBeatFrame = 900;
constexpr int kFrames    = 960;

AudioReactiveFrame Audio(bool beat)
{
    AudioReactiveFrame a{};
    a.active    = true;
    a.bass      = 0.5f;
    a.mid       = 0.4f;
    a.treble    = 0.5f;
    a.overall   = 0.5f;
    a.beatPulse = beat ? 1.0f : 0.0f;
    return a;
}

struct Result {
    const char* fail = nullptr;   // the first thing that went wrong, if anything
    int    failFrame = -1;
    int    bornBright = 0;        // particles carrying a birth glow on the beat frame
    int    stillBright = 0;       // ... and on the frame after
    int    lastBright = 0;        // ... and on the last frame
    int    shownBright = 0;       // visible brighter particles on the beat frame
    double bloomRatio = 1.0;      // bloom strength on the beat frame, with beat / without
};

Result Run(FlurryPresetConfig cfg, float glow, float bloom)
{
    cfg.audioBeatGlow  = glow;
    cfg.audioBeatBloom = bloom;
    // A beat's effect on motion (audioBeatPulse and audioBeatDischarge, Abyss and Tesla) is
    // by design, and not what this checks: it isolates the two light channels.
    cfg.audioBeatPulse     = 0.0f;
    cfg.audioBeatDischarge = 0.0f;
    ModernSimulation quiet, beat;
    quiet.SetPreset(cfg);
    quiet.SetHueSeed(137.5f);
    beat.SetPreset(cfg);
    beat.SetHueSeed(137.5f);

    Result r;
    int prevBright = 0;
    auto failAt = [&](const char* why, int n) { if (!r.fail) { r.fail = why; r.failFrame = n; } };

    for (int n = 1; n <= kFrames && !r.fail; ++n) {
        ModernFrame fq{}, fb{};
        quiet.Step(1.0f / 60.0f, Audio(false), 3024, 1964, fq);
        beat.Step(1.0f / 60.0f, Audio(n == kBeatFrame), 3024, 1964, fb);
        if (fq.vertexCount != fb.vertexCount) { failAt("particle counts differ", n); break; }

        ModernGPUUniforms uq = fq.uniforms, ub = fb.uniforms;
        if (n == kBeatFrame) {
            r.bloomRatio = (uq.bloomStrength > 0.0f) ? static_cast<double>(ub.bloomStrength) / uq.bloomStrength : 1.0;
        } else if (ub.bloomStrength != uq.bloomStrength) {
            failAt("bloom differs away from the beat", n);
        }
        ub.bloomStrength = uq.bloomStrength;
        if (std::memcmp(&uq, &ub, sizeof(uq)) != 0) failAt("uniforms other than bloom differ", n);

        int bright = 0;
        for (size_t v = 0; v < fq.vertexCount && !r.fail; v += 6) {   // six corners per particle
            const ModernSmokeGPUVertex& a = fq.vertices[v];
            const ModernSmokeGPUVertex& b = fb.vertices[v];
            if (std::memcmp(a.centerPos, b.centerPos, sizeof(a.centerPos)) ||
                std::memcmp(a.tangentDir, b.tangentDir, sizeof(a.tangentDir)) ||
                a.radius != b.radius || a.aspect != b.aspect || a.colorHDR[3] != b.colorHDR[3]) {
                failAt("motion, size or alpha differs", n);
                break;
            }
            if (std::memcmp(a.colorHDR, b.colorHDR, sizeof(float) * 3) == 0) continue;
            for (int c = 0; c < 3; ++c) {
                if (a.colorHDR[c] <= 1e-12f) continue;
                const double ratio = static_cast<double>(b.colorHDR[c]) / a.colorHDR[c];
                if (std::fabs(ratio - (1.0 + glow)) > 1e-5) failAt("a brighter particle is not 1 + audioBeatGlow brighter", n);
            }
            ++bright;
        }
        if (n < kBeatFrame && bright > 0) failAt("brighter particles before the beat", n);
        if (n == kBeatFrame) r.shownBright = bright;

        // Which particles carry a birth glow, from the pool itself (see the header).
        int glowing = 0;
        for (const ModernSmokeParticle& pp : beat.PoolForTesting()) {
            if (pp.alive && pp.glow != 1.0f) ++glowing;
        }
        for (const ModernSmokeParticle& pp : quiet.PoolForTesting()) {
            if (pp.alive && pp.glow != 1.0f) failAt("a particle glows in the quiet run", n);
        }
        if (n < kBeatFrame && glowing > 0) failAt("glowing particles before the beat", n);
        if (n > kBeatFrame && glowing > prevBright) failAt("a particle gained a glow after the beat", n);
        if (n == kBeatFrame) r.bornBright = glowing;
        if (n == kBeatFrame + 1) r.stillBright = glowing;
        r.lastBright = glowing;
        prevBright = glowing;
    }
    return r;
}

} // namespace

int main()
{
    bool ok = true;
    for (int p = 0; p < kModernPresetCount; ++p) {
        const FlurryPresetConfig cfg = GetModernPresetConfig(kModernPresets[p].id);

        const Result on = Run(cfg, 0.8f, 0.3f);
        const bool passOn = !on.fail && on.bornBright > 0 && on.shownBright > 0 && on.stillBright == on.bornBright &&
                            std::fabs(on.bloomRatio - 1.3) < 1e-5;
        std::printf("%-13s glow 0.8, bloom 0.3: %s  born glowing on the beat %d (%d visible), a frame later %d, "
                    "a second later %d; bloom on the beat x%.6f",
                    kModernPresets[p].displayName, passOn ? "ok  " : "FAIL", on.bornBright, on.shownBright,
                    on.stillBright, on.lastBright, on.bloomRatio);
        if (on.fail) std::printf("; %s at frame %d", on.fail, on.failFrame);
        std::printf("\n");

        const Result off = Run(cfg, 0.0f, 0.0f);
        const bool passOff = !off.fail && off.bornBright == 0 && off.bloomRatio == 1.0;
        std::printf("%-13s off (both 0):        %s  the beat changed nothing%s\n", "", passOff ? "ok  " : "FAIL",
                    off.fail ? "" : (off.bornBright == 0 ? "" : " (but particles brightened)"));
        ok = ok && passOn && passOff;
    }
    std::printf("%s\n", ok ? "PASS: a beat brightens exactly the smoke born on it, and the bloom, and nothing else"
                           : "FAIL");
    return ok ? 0 : 1;
}
