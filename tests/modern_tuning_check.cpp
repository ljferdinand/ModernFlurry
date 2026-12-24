/* modern_tuning_check.cpp: checks the options panel's modern-preset parameters
 * (src/FlurryModernTuning.h).
 *
 *   - The table: every slot has a label and a format, its default lies inside its
 *     range, and the default survives SnapTuningValue unchanged.
 *   - The defaults change nothing: each preset with its four defaults applied runs 600
 *     frames byte for byte as the preset itself, vertices and uniforms.
 *   - Every slot at its minimum and at its maximum, the others at their defaults: the
 *     preset still runs, with smoke on screen and every vertex finite.
 *   - Speed is the preset's clock: at Speed 0.5 with 1/60 s frames, positions and
 *     colours match Speed 1 with 1/120 s frames exactly, since both move by the same
 *     simulated time. Only alpha differs, by one constant ratio, because the trail
 *     fades by the real frame time.
 *   - Brightness is exposure: at 1.5, every colour channel is 1.5 times the default's
 *     and nothing else changes.
 *
 *   c++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/modern_tuning_check.cpp -o /tmp/mf_tune && /tmp/mf_tune
 */
#include "FlurryModernSimulation.h"
#include "FlurryModernTuning.h"
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace FlurryModern;

namespace {

AudioReactiveFrame Audio(int n)
{
    AudioReactiveFrame a{};
    a.active    = true;
    a.bass      = 0.45f + 0.30f * static_cast<float>(std::sin(n * 0.050));
    a.mid       = 0.40f;
    a.treble    = 0.40f + 0.25f * static_cast<float>(std::sin(n * 0.083));
    a.overall   = 0.50f;
    a.beatPulse = (n % 50 < 5) ? 1.0f : 0.0f;
    return a;
}

struct Pair {
    ModernSimulation a, b;
    Pair(const FlurryPresetConfig& ca, const FlurryPresetConfig& cb) {
        a.SetPreset(ca); a.SetHueSeed(137.5f);
        b.SetPreset(cb); b.SetHueSeed(137.5f);
    }
};

bool Finite(const ModernFrame& f)
{
    for (size_t v = 0; v < f.vertexCount; ++v) {
        const ModernSmokeGPUVertex& x = f.vertices[v];
        const float vals[] = { x.centerPos[0], x.centerPos[1], x.centerPos[2], x.colorHDR[0], x.colorHDR[1],
                               x.colorHDR[2], x.colorHDR[3], x.radius, x.tangentDir[0], x.tangentDir[1] };
        for (float s : vals) if (!std::isfinite(s)) return false;
    }
    return true;
}

} // namespace

int main()
{
    bool ok = true;
    for (int p = 0; p < kModernPresetCount; ++p) {
        const ModernPresetId id   = kModernPresets[p].id;
        const char*          name = kModernPresets[p].displayName;
        const ModernTuningSpec& spec = GetModernTuningSpec(id);
        const FlurryPresetConfig base = GetModernPresetConfig(id);
        const ModernTuning defaults = DefaultModernTuning(id);

        // 1. The table.
        bool tableOk = true;
        for (int s = 0; s < kModernTuningSlots; ++s) {
            const ModernTuningSlot& slot = spec.slots[s];
            if (!slot.label || !slot.label[0] || !slot.format || !slot.format[0] ||
                slot.defaultValue < slot.minValue || slot.defaultValue > slot.maxValue ||
                SnapTuningValue(slot, slot.defaultValue) != slot.defaultValue) tableOk = false;
        }

        // 2. The defaults change nothing.
        bool sameOk = true;
        {
            Pair s(base, ApplyModernTuning(id, base, defaults));
            for (int n = 0; n < 600 && sameOk; ++n) {
                ModernFrame fa{}, fb{};
                s.a.Step(1.0f / 60.0f, Audio(n), 3024, 1964, fa);
                s.b.Step(1.0f / 60.0f, Audio(n), 3024, 1964, fb);
                sameOk = fa.vertexCount == fb.vertexCount &&
                         std::memcmp(&fa.uniforms, &fb.uniforms, sizeof(fa.uniforms)) == 0 &&
                         (fa.vertexCount == 0 ||
                          std::memcmp(fa.vertices, fb.vertices, fa.vertexCount * sizeof(ModernSmokeGPUVertex)) == 0);
            }
        }

        // 3. Each slot at its minimum and its maximum.
        bool rangeOk = true;
        for (int s = 0; s < kModernTuningSlots && rangeOk; ++s) {
            for (int end = 0; end < 2 && rangeOk; ++end) {
                ModernTuning t = defaults;
                t.values[s] = end ? spec.slots[s].maxValue : spec.slots[s].minValue;
                ModernSimulation sim;
                sim.SetPreset(ApplyModernTuning(id, base, t));
                ModernFrame f{};
                for (int n = 0; n < 300; ++n) sim.Step(1.0f / 60.0f, Audio(n), 3024, 1964, f);
                if (f.vertexCount == 0 || !Finite(f)) {
                    rangeOk = false;
                    std::printf("%-13s %s at %s gives %s\n", name, spec.slots[s].label, end ? "maximum" : "minimum",
                                f.vertexCount == 0 ? "no smoke" : "a non-finite vertex");
                }
            }
        }

        // 4. Speed is the clock; 5. Brightness is exposure.
        ModernTuning slow = defaults;   slow.values[2] = 0.5f;
        ModernTuning bright = defaults; bright.values[3] = 1.5f;
        bool speedOk = true, brightOk = true;
        double alphaRatio = 0.0;
        {
            Pair sp(ApplyModernTuning(id, base, slow), base);
            Pair br(ApplyModernTuning(id, base, bright), base);
            for (int n = 0; n < 600 && (speedOk || brightOk); ++n) {
                ModernFrame fs{}, fn{}, fbr{}, fbase{};
                sp.a.Step(1.0f / 60.0f,  Audio(n), 3024, 1964, fs);    // Speed 0.5, real 1/60 s
                sp.b.Step(1.0f / 120.0f, Audio(n), 3024, 1964, fn);    // Speed 1,   real 1/120 s
                br.a.Step(1.0f / 60.0f,  Audio(n), 3024, 1964, fbr);
                br.b.Step(1.0f / 60.0f,  Audio(n), 3024, 1964, fbase);
                if (fs.vertexCount != fn.vertexCount) speedOk = false;
                for (size_t v = 0; speedOk && v < fs.vertexCount; ++v) {
                    const ModernSmokeGPUVertex& x = fs.vertices[v];
                    const ModernSmokeGPUVertex& y = fn.vertices[v];
                    if (std::memcmp(x.centerPos, y.centerPos, sizeof(x.centerPos)) ||
                        std::memcmp(x.colorHDR, y.colorHDR, sizeof(float) * 3) || x.radius != y.radius) speedOk = false;
                    if (y.colorHDR[3] > 1e-6f) {
                        const double r = static_cast<double>(x.colorHDR[3]) / y.colorHDR[3];
                        if (alphaRatio == 0.0) alphaRatio = r;
                        else if (std::fabs(r - alphaRatio) > 1e-4 * alphaRatio) speedOk = false;
                    }
                }
                if (fbr.vertexCount != fbase.vertexCount ||
                    std::memcmp(&fbr.uniforms, &fbase.uniforms, sizeof(fbr.uniforms))) brightOk = false;
                for (size_t v = 0; brightOk && v < fbr.vertexCount; ++v) {
                    const ModernSmokeGPUVertex& x = fbr.vertices[v];
                    const ModernSmokeGPUVertex& y = fbase.vertices[v];
                    if (std::memcmp(x.centerPos, y.centerPos, sizeof(x.centerPos)) || x.colorHDR[3] != y.colorHDR[3]) brightOk = false;
                    for (int c = 0; c < 3 && brightOk; ++c) {
                        if (y.colorHDR[c] > 1e-9f &&
                            std::fabs(static_cast<double>(x.colorHDR[c]) / y.colorHDR[c] - 1.5) > 1e-5) brightOk = false;
                    }
                }
            }
        }

        const bool pass = tableOk && sameOk && rangeOk && speedOk && brightOk;
        std::printf("%-13s %s  table %s; defaults %s; ends of every range %s; Speed 0.5 %s (trail alpha x%.4f); "
                    "Brightness 1.5 %s\n",
                    name, pass ? "ok  " : "FAIL", tableOk ? "ok" : "BAD", sameOk ? "byte-identical" : "DIFFER",
                    rangeOk ? "run" : "FAIL", speedOk ? "matches Speed 1 at half the frame time" : "DIFFERS",
                    alphaRatio, brightOk ? "scales colour only" : "CHANGES MORE");
        ok = ok && pass;
    }
    std::printf("%s\n", ok ? "PASS: the panel's defaults are the presets, and Speed and Brightness do only what they say"
                           : "FAIL");
    return ok ? 0 : 1;
}
