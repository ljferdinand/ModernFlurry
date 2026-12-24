/* modern_clock_check.cpp — checks that the modern presets move as smoothly in their
 * fortieth hour, and their thirtieth day, as in their first seconds.
 *
 * Every clock-driven value is sampled for 2 s at 120 Hz at three ages: just after the
 * start, 40 h in (past the 39 h at which Lotus's float rose angle used to stop), and
 * 30 days in. The ages are reached with ModernSimulation::AdvanceForTesting, not
 * simulated. Sampled: each emitter's position, the curl field at eight fixed points,
 * each stream's classic hue, and the camera orbit's angle.
 *
 * A clock that has lost precision shows two ways: steps where a value barely moves
 * (stalls, judged against how far it moves per frame in the first seconds), and steps
 * that alternate short and long (roughness: the median change from one step to the
 * next, relative to the larger of the two; near 0 for smooth motion, 1 for a value
 * that moves every other frame). Each late age must look like the first seconds, and
 * the camera's per-frame turn must match cameraOrbitSpeed * dt.
 *
 * Two controls show the check can fail: the hue and curl samples taken with time
 * rounded to float, as the old clock was, at 40 h; and the simulation stepped with
 * alternating zero and double frames.
 *
 *   c++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/modern_clock_check.cpp -o /tmp/mf_clock && /tmp/mf_clock
 *   /tmp/mf_clock --sweep      stalls by group and age (see Sweep)
 *   /tmp/mf_clock --explain    the motion around each stall, report only (see Explain)
 */
#include "FlurryModernSimulation.h"
#include "FlurryPresetRegistry.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace FlurryModern;

namespace {

constexpr double   kHz      = 120.0;
constexpr int      kWarmup  = 120;
constexpr int      kSamples = 240;
constexpr float    kSeed    = 137.5f;
constexpr uint32_t kW = 3024, kH = 1964;
constexpr double   kHour = 3600.0;

using Series = std::vector<FlurryVec3>;

struct Run {
    std::vector<Series> emitters, curl, hue;
    double cameraError = 0.0;   // worst |turn - cameraOrbitSpeed * dt|, rad
};

const FlurryVec3 kCurlPoints[8] = {
    {-600.0f, -300.0f,  40.0f}, { 450.0f, -200.0f, -60.0f}, {-150.0f,  350.0f,   0.0f}, { 700.0f,  500.0f,  90.0f},
    {   0.0f,    0.0f,   0.0f}, {-800.0f,  100.0f, -30.0f}, { 300.0f, -450.0f,  70.0f}, {-350.0f, -600.0f, -80.0f},
};

/* One sampling run at `age` seconds. juddered steps the simulation with alternating
 * zero and double frames; floatTime rounds the hue and curl sample times to float. */
Run Sample(const FlurryPresetConfig& cfg, double age, bool juddered, bool floatTime) {
    Run run;
    ModernSimulation sim;
    sim.SetPreset(cfg);
    sim.SetHueSeed(kSeed);
    if (age > 0.0) sim.AdvanceForTesting(age);

    const AudioReactiveFrame silence{};
    ModernFrame f{};
    for (int n = 0; n < kWarmup; ++n) sim.Step(static_cast<float>(1.0 / kHz), silence, kW, kH, f);

    const size_t emitters = sim.EmitterCountForTesting();
    const int    streams  = (std::min)((std::max)(cfg.numStreams, 1), 4);
    run.emitters.assign(emitters, Series{});
    run.curl.assign(8, Series{});
    run.hue.assign(static_cast<size_t>(streams), Series{});

    double clock = age + kWarmup / kHz;
    double lastAngle = 0.0;
    for (int n = 0; n < kSamples; ++n) {
        const double dt = juddered ? ((n % 2) ? 2.0 / kHz : 0.0) : 1.0 / kHz;
        clock += dt;
        sim.Step(static_cast<float>(dt), silence, kW, kH, f);
        for (size_t i = 0; i < emitters; ++i) run.emitters[i].push_back(sim.EmitterHeadForTesting(i));

        if (cfg.cameraOrbitSpeed > 0.0f) {
            const double angle = static_cast<double>(f.uniforms.timeSec) * cfg.cameraOrbitSpeed;
            if (n > 0 && !juddered) {
                double turn = angle - lastAngle;
                if (turn < -3.14159265358979) turn += kTwoPiD;   // timeSec wrapped to the next period
                const double err = std::fabs(turn - cfg.cameraOrbitSpeed * dt);
                if (err > run.cameraError) run.cameraError = err;
            }
            lastAngle = angle;
        }

        const double t = floatTime ? static_cast<double>(static_cast<float>(clock)) : clock;
        for (int k = 0; k < 8; ++k) run.curl[static_cast<size_t>(k)].push_back(EvalCurlNoise3D(kCurlPoints[k], t, cfg));
        for (int s = 0; s < streams; ++s) {
            const float phase = kTwoPi * static_cast<float>(s) / static_cast<float>(streams);
            float hue[3];
            EvalClassicCycledHue(t + kSeed + s * cfg.hueCycleSeconds / streams, cfg.hueCycleSeconds, phase,
                                 t * cfg.streamSpeed * kRotPerSec, hue);
            run.hue[static_cast<size_t>(s)].push_back(FlurryVec3{hue[0], hue[1], hue[2]});
        }
    }
    return run;
}

std::vector<double> Steps(const Series& s) {
    std::vector<double> d;
    for (size_t n = 1; n < s.size(); ++n) {
        const double dx = s[n].x - s[n - 1].x, dy = s[n].y - s[n - 1].y, dz = s[n].z - s[n - 1].z;
        d.push_back(std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    return d;
}

double Median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
    return v[v.size() / 2];
}

struct Verdict {
    int    steps = 0, stalls = 0;
    double roughness = 0.0;   // worst series
    double slowest   = 1e9;   // smallest step, as a fraction of its series' usual step
};

/* scales: each series' median step in the first seconds. A series that did not move
 * then is not judged. A step over ten times that is a pond bloom moving to its next
 * place, and is left out of the roughness. perSeries, if given, receives each series'
 * stall count. */
Verdict Judge(const std::vector<Series>& series, const std::vector<double>& scales,
              std::vector<int>* perSeries = nullptr) {
    Verdict v;
    if (perSeries) perSeries->assign(series.size(), 0);
    for (size_t i = 0; i < series.size(); ++i) {
        const double scale = scales[i];
        if (scale < 1e-9) continue;
        const std::vector<double> d = Steps(series[i]);
        std::vector<double> change;
        for (size_t n = 0; n < d.size(); ++n) {
            ++v.steps;
            v.slowest = (std::min)(v.slowest, d[n] / scale);
            if (d[n] < 0.05 * scale) {
                ++v.stalls;
                if (perSeries) ++(*perSeries)[i];
            }
            if (n == 0 || d[n] > 10.0 * scale || d[n - 1] > 10.0 * scale) continue;
            const double big = (std::max)(d[n], d[n - 1]);
            if (big > 1e-12) change.push_back(std::fabs(d[n] - d[n - 1]) / big);
        }
        v.roughness = (std::max)(v.roughness, Median(change));
    }
    return v;
}

std::vector<double> Scales(const std::vector<Series>& series) {
    std::vector<double> s;
    for (const Series& x : series) s.push_back(Median(Steps(x)));
    return s;
}

std::vector<Series> Join(std::vector<Series> a, const std::vector<Series>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

std::vector<Series> All(const Run& r) { return Join(Join(r.emitters, r.curl), r.hue); }

bool Smooth(const Verdict& late, const Verdict& base) {
    return late.stalls <= base.stalls + late.steps / 100 &&
           late.roughness <= (std::max)(2.0 * base.roughness, 0.05);
}

bool Caught(const Verdict& v) { return v.stalls > v.steps / 4 || v.roughness > 0.3; }

/* --sweep: where stalls come from. The three sample groups are judged apart, at early
 * ages where even a float clock was precise as well as late ones, with the slowest
 * step of each group and the series that stalled. A clock that has lost precision
 * stalls more with age and stands still (slowest step near 0); a slow stretch of the
 * motion itself can turn up at any age and still moves a few percent of its usual
 * step. */
void PrintStalled(const char* group, const std::vector<int>& perSeries) {
    for (size_t i = 0; i < perSeries.size(); ++i)
        if (perSeries[i] > 0) std::printf("  %s #%zu: %d", group, i, perSeries[i]);
}

int Sweep() {
    const struct { double age; const char* label; } ages[] = {
        {0.0, "first seconds"}, {10.0, "10 s"}, {60.0, "1 min"}, {300.0, "5 min"}, {1200.0, "20 min"},
        {kHour, "1 h"}, {10.0 * kHour, "10 h"}, {40.0 * kHour - 60.0, "40 h - 1 min"}, {40.0 * kHour, "40 h"},
        {40.0 * kHour + 60.0, "40 h + 1 min"}, {100.0 * kHour, "100 h"}, {30.0 * 24.0 * kHour, "30 days"},
    };
    for (int p = 0; p < kModernPresetCount; ++p) {
        const FlurryPresetConfig cfg = GetModernPresetConfig(kModernPresets[p].id);
        const Run base = Sample(cfg, 0.0, false, false);
        const std::vector<double> se = Scales(base.emitters), sc = Scales(base.curl), sh = Scales(base.hue);
        std::printf("%s: stalls (slowest step, as a fraction of usual)\n", kModernPresets[p].displayName);
        for (const auto& a : ages) {
            const Run r = Sample(cfg, a.age, false, false);
            std::vector<int> pe, pc, ph;
            const Verdict ve = Judge(r.emitters, se, &pe), vc = Judge(r.curl, sc, &pc), vh = Judge(r.hue, sh, &ph);
            std::printf("  %-13s emitters %3d/%-4d (%.3f)  curl %3d/%-4d (%.3f)  hue %3d/%-4d (%.3f)",
                        a.label, ve.stalls, ve.steps, ve.slowest, vc.stalls, vc.steps, vc.slowest,
                        vh.stalls, vh.steps, vh.slowest);
            PrintStalled("emitter", pe);
            PrintStalled("curl", pc);
            PrintStalled("hue", ph);
            std::printf("\n");
        }
    }
    return 0;
}

/* --explain: the motion around each stall, to test whether the few stalls left at 40 h
 * (and those the sweep finds at 10 s and 20 min) are the motion's own slow moments
 * rather than lost precision. Recorded 12/15 as unconfirmed. Report only, nothing is
 * judged: a threshold guessed before seeing the numbers is what failed last time.
 *
 * Per stall:
 *   dip     the steps from 4 before the stall to 4 after, as fractions of the series'
 *           usual step. A slowdown in the motion itself falls and rises over several
 *           steps; a clock that has lost precision alternates instead (0, 2, 0, 2).
 *   min at  where the window's smallest step falls, relative to the stall.
 *   bumpy   the window's largest second difference, as a fraction of the usual step:
 *           small for a smooth slowdown, about 4 for the alternating pattern.
 *   fine    curl only: the distance the noise travels over the step, taken as 8
 *           sub-steps, against the step itself. Near 1, the noise really is moving
 *           slowly; well above 1, it turns back on itself within the step.
 *
 * Result, 2026-12-17 (Windows): every stall at all three ages is a slowdown of the
 * motion itself. Each falls and rises over several steps (bumpy 0.003 to 0.051,
 * against about 4 for a clock that has lost precision), none drops below 0.02 of its
 * usual step, and they turn up at 10 s and 20 min as well as at 40 h. The 40 h ones
 * are Mandala's emitter #3 and curl point #1 of Mandala, Choreography and Eclipse,
 * which share curlFrequency and curlEvolutionSpeed: one slow moment of the noise,
 * counted once per preset. The 12/15 "lattice planes" idea is not needed. */
void ExplainGroup(const char* group, const std::vector<Series>& series, const std::vector<double>& scales,
                  const FlurryPresetConfig* curlCfg, double clock0) {
    int shown = 0, total = 0;
    for (size_t i = 0; i < series.size(); ++i) {
        const double scale = scales[i];
        if (scale < 1e-9) continue;
        const std::vector<double> d = Steps(series[i]);
        for (size_t n = 0; n < d.size(); ++n) {
            if (d[n] >= 0.05 * scale) continue;
            ++total;
            if (shown >= 8) continue;
            ++shown;
            const size_t lo = (n >= 4) ? n - 4 : 0, hi = (std::min)(d.size() - 1, n + 4);
            size_t argmin = lo;
            double bumpy = 0.0;
            for (size_t m = lo; m <= hi; ++m) {
                if (d[m] < d[argmin]) argmin = m;
                if (m > lo && m < hi) bumpy = (std::max)(bumpy, std::fabs(d[m + 1] - 2.0 * d[m] + d[m - 1]) / scale);
            }
            std::printf("    %s #%zu step %3zu: dip", group, i, n);
            for (size_t m = lo; m <= hi; ++m) std::printf(" %.2f", d[m] / scale);
            std::printf("  min at %+d  bumpy %.3f", static_cast<int>(argmin) - static_cast<int>(n), bumpy);
            if (curlCfg) {
                // Step n runs from sample n to sample n + 1; sample n is taken at clock0 + (n + 1) / kHz.
                const double t0 = clock0 + static_cast<double>(n + 1) / kHz, h = 1.0 / (8.0 * kHz);
                double path = 0.0;
                FlurryVec3 prev = EvalCurlNoise3D(kCurlPoints[i], t0, *curlCfg);
                for (int j = 1; j <= 8; ++j) {
                    const FlurryVec3 cur = EvalCurlNoise3D(kCurlPoints[i], t0 + j * h, *curlCfg);
                    const double dx = cur.x - prev.x, dy = cur.y - prev.y, dz = cur.z - prev.z;
                    path += std::sqrt(dx * dx + dy * dy + dz * dz);
                    prev = cur;
                }
                std::printf("  fine %.2f", (d[n] > 1e-15) ? path / d[n] : 0.0);
            }
            std::printf("\n");
        }
    }
    if (total > shown) std::printf("    %s: %d more stalls not shown\n", group, total - shown);
}

int Explain() {
    const struct { double age; const char* label; } ages[] = {
        {10.0, "10 s"}, {1200.0, "20 min"}, {40.0 * kHour, "40 h"},
    };
    for (int p = 0; p < kModernPresetCount; ++p) {
        const FlurryPresetConfig cfg = GetModernPresetConfig(kModernPresets[p].id);
        const Run base = Sample(cfg, 0.0, false, false);
        const std::vector<double> se = Scales(base.emitters), sc = Scales(base.curl), sh = Scales(base.hue);
        for (const auto& a : ages) {
            const Run r = Sample(cfg, a.age, false, false);
            const double clock0 = a.age + kWarmup / kHz;
            std::printf("%s, %s\n", kModernPresets[p].displayName, a.label);
            ExplainGroup("emitter", r.emitters, se, nullptr, clock0);
            ExplainGroup("curl", r.curl, sc, &cfg, clock0);
            ExplainGroup("hue", r.hue, sh, nullptr, clock0);
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--sweep") == 0) return Sweep();
    if (argc > 1 && std::strcmp(argv[1], "--explain") == 0) return Explain();
    bool ok = true;
    const struct { double age; const char* label; } ages[] = { {40.0 * kHour, "+40 h"}, {30.0 * 24.0 * kHour, "+30 days"} };

    for (int p = 0; p < kModernPresetCount; ++p) {
        const FlurryPresetConfig cfg = GetModernPresetConfig(kModernPresets[p].id);
        const Run base = Sample(cfg, 0.0, false, false);
        const std::vector<double> scales = Scales(All(base));
        const Verdict vb = Judge(All(base), scales);
        std::printf("%-13s first seconds: %zu emitters, 8 curl points, %zu hue streams; stalls %d/%d, "
                    "roughness %.3f, camera %.1e rad\n",
                    kModernPresets[p].displayName, base.emitters.size(), base.hue.size(), vb.stalls, vb.steps,
                    vb.roughness, base.cameraError);

        for (const auto& a : ages) {
            const Run late = Sample(cfg, a.age, false, false);
            const Verdict vl = Judge(All(late), scales);
            const bool pass = Smooth(vl, vb) && late.cameraError <= 1e-5;
            std::printf("%-13s %-13s stalls %d/%d, roughness %.3f, camera %.1e rad  %s\n", "", a.label, vl.stalls,
                        vl.steps, vl.roughness, late.cameraError, pass ? "ok" : "FAIL");
            ok = ok && pass;
        }

        // Control 1: the old clock's rounding, on the hue and curl samples at 40 h.
        const Run old = Sample(cfg, 40.0 * kHour, false, true);
        const std::vector<double> directScales(scales.begin() + static_cast<std::ptrdiff_t>(base.emitters.size()), scales.end());
        const Verdict vo = Judge(Join(old.curl, old.hue), directScales);
        const bool caughtOld = Caught(vo);
        std::printf("%-13s %-13s stalls %d/%d, roughness %.3f  %s\n", "", "control: float clock at +40 h", vo.stalls,
                    vo.steps, vo.roughness, caughtOld ? "caught, as it should be" : "NOT CAUGHT");

        // Control 2: frames that alternate between zero and double length.
        const Run jud = Sample(cfg, 0.0, true, false);
        const std::vector<double> emitterScales(scales.begin(), scales.begin() + static_cast<std::ptrdiff_t>(base.emitters.size()));
        const Verdict vj = Judge(jud.emitters, emitterScales);
        const bool caughtJudder = Caught(vj);
        std::printf("%-13s %-13s stalls %d/%d, roughness %.3f  %s\n", "", "control: juddered frames", vj.stalls,
                    vj.steps, vj.roughness, caughtJudder ? "caught, as it should be" : "NOT CAUGHT");
        ok = ok && caughtOld && caughtJudder;
    }

    std::printf("%s\n", ok ? "PASS: every preset moves as smoothly at 40 h and 30 days as in its first seconds"
                           : "FAIL");
    return ok ? 0 : 1;
}
