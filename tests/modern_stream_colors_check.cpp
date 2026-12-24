/* modern_stream_colors_check.cpp: checks ModernSimulation::StreamColors, the colours
 * Windows Dynamic Lighting shows on RGB devices for a modern preset.
 *
 * Every modern preset runs 60 s of 60 Hz frames, sampled once a second:
 *   - one entry per stream, brightest channel 1, weights in [0, 1];
 *   - each present stream's colour (weight over 0.5) matches a particle that stream
 *     spawned in that frame: some vertex whose colour, scaled to brightest channel 1,
 *     equals it to 1e-4. So the lamps show the hues on screen, not an approximation.
 *     For an age-gradient preset the lamp colour is a newborn's, at age 0, while the
 *     youngest particle on screen has aged a frame along the gradient, so the match
 *     there is to 0.02 (since 2026-12-17 every modern preset cycles colour, so none is);
 *     a stream whose newest smoke is behind Event Horizon's black hole has nothing on
 *     screen to match, and is counted as hidden rather than unmatched, up to a tenth;
 *     Control: the same colours with their channels rotated must mostly fail to match;
 *   - Lotus's weights rise and fall with its blooms, and Holiday's with its bulbs'
 *     twinkle; every other preset's stay at 1;
 *   - Choreography's three comets stay apart on the colour wheel (mean gap over 90).
 *
 *   c++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/modern_stream_colors_check.cpp -o /tmp/mf_colors && /tmp/mf_colors
 */
#include "FlurryModernSimulation.h"
#include "FlurryPresetRegistry.h"
#include <cmath>
#include <cstdio>

using namespace FlurryModern;

namespace {

double HueDegrees(const float c[3])
{
    const double r = c[0], g = c[1], b = c[2];
    const double mx = std::fmax(r, std::fmax(g, b)), mn = std::fmin(r, std::fmin(g, b));
    const double d = mx - mn;
    if (d < 1e-6) return 0.0;
    double h;
    if (mx == r)      h = std::fmod((g - b) / d, 6.0);
    else if (mx == g) h = (b - r) / d + 2.0;
    else              h = (r - g) / d + 4.0;
    h *= 60.0;
    if (h < 0.0) h += 360.0;
    return h;
}

double HueGap(double a, double b)
{
    const double d = std::fabs(a - b);
    return (d > 180.0) ? 360.0 - d : d;
}

// Is there a vertex whose colour, scaled to brightest channel 1, is c (to tol)?
bool OnScreen(const ModernFrame& f, const float c[3], float tol)
{
    for (size_t v = 0; v < f.vertexCount; v += 6) {   // six corners per particle, one colour
        const float* vc = f.vertices[v].colorHDR;
        const float vm = std::fmax(vc[0], std::fmax(vc[1], vc[2]));
        if (vm <= 1e-8f) continue;
        if (std::fabs(vc[0] / vm - c[0]) < tol && std::fabs(vc[1] / vm - c[1]) < tol &&
            std::fabs(vc[2] / vm - c[2]) < tol) return true;
    }
    return false;
}

/* Event Horizon: is this stream's newest smoke behind the black hole? Smoke on the far
 * side (z < 0) inside the shadow's disc on screen is drawn black (FlurryModernIntegration.h),
 * so a stream passing behind it has nothing on screen for its lamp colour to match. The
 * shadow is exclusionRadius * worldRadius across, and dark inside 0.92 of that; 1.1 leaves
 * a margin for the spread of one frame's births. Used only to excuse a failed match. */
bool BehindShadow(const FlurryPresetConfig& cfg, const FlurryVec3& head, float worldRadius)
{
    if (cfg.layout != EmitterLayout::Ring || cfg.exclusionRadius <= 0.0f) return false;
    const float rh = cfg.exclusionRadius * worldRadius;
    return head.z < 0.0f && std::sqrt(head.x * head.x + head.y * head.y) < 1.1f * rh;
}

} // namespace

int main()
{
    bool ok = true;
    const AudioReactiveFrame silence{};
    for (int p = 0; p < kModernPresetCount; ++p) {
        const FlurryPresetConfig cfg = GetModernPresetConfig(kModernPresets[p].id);
        const bool pond = (cfg.layout == EmitterLayout::PolarRose && cfg.pondBlooms > 1);
        const bool twinkles = (cfg.layout == EmitterLayout::SnowAndLights);   // Holiday's bulbs dim and return
        const int expected = (std::min)((std::max)(cfg.numStreams, 1), 16);
        const float tol = (cfg.colorSource == ModernColorSource::ClassicHueCycle) ? 1e-4f : 0.02f;

        ModernSimulation sim;
        sim.SetPreset(cfg);
        sim.SetHueSeed(137.5f);
        ModernFrame f{};
        int samples = 0, badShape = 0, checks = 0, unmatched = 0, hidden = 0, controlMatched = 0;
        int weightLow = 0, weightHigh = 0, weightMid = 0;
        double gapSum = 0.0;
        int gapCount = 0;

        for (int n = 1; n <= 3600; ++n) {
            sim.Step(1.0f / 60.0f, silence, 3024, 1964, f);
            if (n % 60 != 0) continue;
            ++samples;
            float colors[16][4];
            const int count = sim.StreamColors(colors, 16);
            if (count != expected) ++badShape;
            for (int i = 0; i < count; ++i) {
                const float* c = colors[i];
                const float m  = std::fmax(c[0], std::fmax(c[1], c[2]));
                const float lo = std::fmin(c[0], std::fmin(c[1], c[2]));
                if (std::fabs(m - 1.0f) > 1e-5f || lo < 0.0f || c[3] < 0.0f || c[3] > 1.0f) ++badShape;
                if (c[3] < 0.05f) ++weightLow; else if (c[3] > 0.95f) ++weightHigh; else ++weightMid;
                if (c[3] <= 0.5f) continue;
                ++checks;
                if (!OnScreen(f, c, tol)) {
                    // The surface below is 3024 x 1964, so worldRadius is half of 1964.
                    if (BehindShadow(cfg, sim.EmitterHeadForTesting(static_cast<size_t>(i)), 0.5f * 1964.0f)) ++hidden;
                    else ++unmatched;
                }
                const float rotated[3] = { c[1], c[2], c[0] };
                if (OnScreen(f, rotated, tol)) ++controlMatched;
            }
            if (cfg.layout == EmitterLayout::Choreography && count == 3) {
                const double h0 = HueDegrees(colors[0]), h1 = HueDegrees(colors[1]), h2 = HueDegrees(colors[2]);
                gapSum += HueGap(h0, h1) + HueGap(h1, h2) + HueGap(h0, h2);
                gapCount += 3;
            }
        }

        // A hidden stream is excused, but only rarely: an orbit spends a small part of each turn behind the hole.
        bool pass = badShape == 0 && checks > 0 && unmatched == 0 && hidden * 10 < checks && controlMatched * 2 < checks;
        if (pond || twinkles) pass = pass && weightLow > 0 && (weightHigh + weightMid) > 0;
        else      pass = pass && weightLow == 0 && weightMid == 0;
        const double meanGap = gapCount ? gapSum / gapCount : 0.0;
        if (cfg.layout == EmitterLayout::Choreography) pass = pass && meanGap > 90.0;

        std::printf("%-13s %s: %d samples, %d streams; %d colours checked against the particles, %d unmatched "
                    "(control, channels rotated: %d matched); weights absent %d / partial %d / full %d",
                    kModernPresets[p].displayName, pass ? "ok  " : "FAIL", samples, expected, checks, unmatched,
                    controlMatched, weightLow, weightMid, weightHigh);
        if (cfg.layout == EmitterLayout::Choreography) std::printf("; mean hue gap %.0f degrees", meanGap);
        if (cfg.layout == EmitterLayout::Ring) std::printf("; %d behind the black hole, excused", hidden);
        std::printf("%s\n", badShape ? "; BAD SHAPE" : "");
        ok = ok && pass;
    }
    std::printf("%s\n", ok ? "PASS: every present stream's colour is on screen" : "FAIL");
    return ok ? 0 : 1;
}
