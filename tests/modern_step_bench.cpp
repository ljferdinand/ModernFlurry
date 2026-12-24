/* modern_step_bench.cpp — how long the CPU half of each modern preset takes per frame.
 *
 * Times ModernSimulation::Step: emission, the particle update with its curl noise,
 * and the vertex pack. That all runs on the render thread before anything reaches the
 * GPU, so it is the part a CPU-bound preset spends its frame in. It answers review item
 * 2-6, whether a preset is CPU-bound, before anyone changes the vertex layout. It does
 * not time the upload, the GPU passes or presenting.
 *
 * Each preset is warmed up for 30 s of simulated time at 120 Hz, so its pool is full,
 * then timed over 1200 frames (10 s). Reported per preset: mean, median and
 * 95th-percentile milliseconds per Step, live particles, and the vertex bytes the
 * backend uploads each frame (drawn symmetryAxes times on the GPU; that is not here).
 *
 *   c++ -std=c++17 -O2 -Isrc tests/modern_step_bench.cpp -o /tmp/mf_bench && /tmp/mf_bench
 *   /tmp/mf_bench 3024 1964    width and height; the default is the MacBook Pro panel
 *
 * On Windows, from a Developer Command Prompt (/Fo keeps the .obj out of the repo):
 *   cl /nologo /std:c++17 /O2 /EHsc /Isrc tests\modern_step_bench.cpp /Fo%TEMP%\ /Fe:%TEMP%\mf_bench.exe && %TEMP%\mf_bench.exe
 *
 * The times are wall-clock, shared with whatever else the machine is doing. Run it
 * twice, and compare presets with one another rather than numbers across machines.
 * Silence is fed throughout; audio changes the motion, not the particle count.
 */
#include "FlurryModernSimulation.h"
#include "FlurryPresetRegistry.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char** argv) {
    const uint32_t width  = (argc > 2) ? static_cast<uint32_t>(std::atoi(argv[1])) : 3024u;
    const uint32_t height = (argc > 2) ? static_cast<uint32_t>(std::atoi(argv[2])) : 1964u;
    if (width == 0 || height == 0) {
        std::fprintf(stderr, "usage: %s [width height]\n", argv[0]);
        return 2;
    }
    constexpr float kDt            = 1.0f / 120.0f;
    constexpr int   kWarmupFrames  = 120 * 30;
    constexpr int   kMeasureFrames = 1200;

    std::printf("%ux%u at 120 Hz: %d frames timed after %d s of warm-up\n\n",
                width, height, kMeasureFrames, kWarmupFrames / 120);
    std::printf("%-14s %9s %9s %9s %9s %11s\n", "preset", "mean ms", "median", "p95", "live", "vertex KB");

    const AudioReactiveFrame silence{};   // active == false
    using Clock = std::chrono::steady_clock;

    for (int i = 0; i < FlurryModern::kModernPresetCount; ++i) {
        const FlurryModern::ModernPresetEntry& entry = FlurryModern::kModernPresets[i];
        FlurryPresetConfig cfg{};
        if (!FlurryModern::TryResolveModernPresetByKey(entry.storageKey, cfg)) continue;

        FlurryModern::ModernSimulation sim;
        sim.SetPreset(cfg);
        sim.SetHueSeed(17.0f);   // the same colours every run
        FlurryModern::ModernFrame frame;
        for (int f = 0; f < kWarmupFrames; ++f) sim.Step(kDt, silence, width, height, frame);

        std::vector<double> ms;
        ms.reserve(kMeasureFrames);
        for (int f = 0; f < kMeasureFrames; ++f) {
            const Clock::time_point t0 = Clock::now();
            sim.Step(kDt, silence, width, height, frame);
            const Clock::time_point t1 = Clock::now();
            ms.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }

        size_t live = 0;
        for (const ModernSmokeParticle& p : sim.PoolForTesting()) live += p.alive ? 1u : 0u;

        double sum = 0.0;
        for (double v : ms) sum += v;
        std::sort(ms.begin(), ms.end());
        const double mean   = sum / static_cast<double>(ms.size());
        const double median = ms[ms.size() / 2];
        const double p95    = ms[(ms.size() * 95) / 100];
        const double vertKB = static_cast<double>(frame.vertexCount * sizeof(ModernSmokeGPUVertex)) / 1024.0;
        std::printf("%-14s %9.3f %9.3f %9.3f %9zu %11.0f\n",
                    entry.displayName, mean, median, p95, live, vertKB);
    }

    std::printf("\nThe whole frame's budget, of which this is one part: %.2f ms at 120 Hz, %.2f ms at 60 Hz.\n",
                1000.0 / 120.0, 1000.0 / 60.0);
    return 0;
}
