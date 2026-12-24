/* modern_sim_compare.cpp — compares the modern simulation between two builds.
 *
 * tests/compare_with_rev.sh builds this file twice: once against a git revision's
 * src/ (the reference) and once against the working tree. The reference runs `trace`
 * and streams every frame to stdout; the working tree runs `compare`, steps its own
 * simulation through the same schedule and checks each frame against the stream. It
 * uses only ModernSimulation's public API (SetPreset, SetHueSeed, IsModern,
 * InvalidateScene, Step), which every revision since f86e38d6 has.
 *
 * The schedule: every registered modern preset, 1200 frames each, at 120 Hz and 60 Hz
 * with jitter, 0.05 s steps out to about 37 s (far enough to reach the pond's bloom
 * changes), a zero step and a 0.2 s step, audio that drops out and overshoots 1.0, a
 * resize at frame 600, a zero-size frame at 700, and the preset changes between them.
 *
 * Default: tolerances, for a change meant to alter only rounding (the double clock).
 *   Spawn counts, trail values and every uniform but timeSec must match exactly;
 *   particle positions within 0.5 px; colours within 1e-3 of the brightest channel;
 *   the camera angle sin(timeSec * cameraOrbitSpeed) within 1e-4. A sprite's
 *   direction (tangentDir) is the 2D part of its velocity, normalised, so it is
 *   ill-conditioned for a particle moving almost along z or barely moving: there a
 *   rounding-level change can turn it noticeably, in either build. Directions are
 *   reported, not judged. Positions integrate the velocities, so they already bound
 *   them, and a direction check can't tell an error from that noise better than
 *   positions do. The report shows which it is: noise from a near-zero 2D vector
 *   thins out about 100x per decade (the share of particles slower than v falls as
 *   v^2), while a formula error would put many particles far off. First run against
 *   f86e38d6 (2026-12-15): Mandala 17756, 163 and 1 of 6.2M particles over 1e-3,
 *   1e-2 and 1e-1; Lotus 904, 14 and 0 of 0.52M.
 * --exact: every byte must match, for a pure refactor.
 *
 * A spawn can fall on the other side of a frame once rounding differs, after which the
 * two pools hold different particles in the same slots. The tool reports the first such
 * frame and stops comparing that preset there; it must not come before frame 240.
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

constexpr uint32_t kMagic   = 0x5254464Du;   // "MFTR"
constexpr int      kFrames  = 1200;
constexpr float    kSeed    = 137.5f;
constexpr int      kMinSameFrames = 240;

float FrameDt(int n) {
    if (n < 300)  return 1.0f / 120.0f + 0.0004f * std::sin(0.7f * n);   // 120 Hz with jitter
    if (n < 900)  return 0.05f;    // long steps, to reach the pond's bloom changes at 12, 24 and 36 s
    if (n == 950) return 0.0f;     // a zero step
    if (n == 951) return 0.2f;     // longer than the emitters' 0.05 s clamp
    return 1.0f / 60.0f + 0.0008f * std::sin(1.3f * n);                   // 60 Hz with jitter
}

AudioReactiveFrame FrameAudio(int n) {
    AudioReactiveFrame a{};
    a.active    = ((n / 97) % 4) != 3;                                   // capture drops out now and then
    a.bass      = (std::max)(0.0f, 0.55f + 0.7f * std::sin(0.031f * n)); // overshoots 1.0, as AGC can
    a.treble    = 0.5f + 0.5f * std::sin(0.11f * n + 1.0f);
    a.mid       = 0.4f;
    a.overall   = 0.5f * (a.bass + a.treble);
    a.beatPulse = (n % 50 < 5) ? 1.0f : 0.0f;
    return a;
}

void FrameSize(int n, uint32_t& w, uint32_t& h) {
    if (n == 700) { w = 0; h = 0; return; }        // a surface with no area
    if (n < 600)  { w = 3024; h = 1964; }          // Luke's MacBook Pro panel
    else          { w = 1512; h = 982;  }          // a resize at frame 600
}

// What a backend does around Step: tell the simulation when the scene texture is recreated.
struct Backend {
    ModernSimulation sim;
    bool     haveScene = false;
    uint32_t sceneW = 0, sceneH = 0;

    bool Frame(float dt, const AudioReactiveFrame& audio, uint32_t w, uint32_t h, ModernFrame& out) {
        if (sim.IsModern() && w > 0 && h > 0 && (!haveScene || sceneW != w || sceneH != h)) {
            haveScene = true;
            sceneW = w;
            sceneH = h;
            sim.InvalidateScene();
        }
        return sim.Step(dt, audio, w, h, out);
    }
};

// One frame on the stream; the particles follow, one vertex each (its quad's first corner).
struct FrameHeader {
    uint32_t drew;
    uint32_t vertexCount;
    uint32_t keepTrail;
    float    trailFade;
    ModernGPUUniforms uniforms;
};

FrameHeader MakeHeader(bool drew, const ModernFrame& f) {
    FrameHeader h;
    std::memset(&h, 0, sizeof(h));
    h.drew = drew ? 1u : 0u;
    if (drew) {
        h.vertexCount = static_cast<uint32_t>(f.vertexCount);
        h.keepTrail   = f.keepTrail ? 1u : 0u;
        h.trailFade   = f.trailFade;
        h.uniforms    = f.uniforms;
    }
    return h;
}

void Particles(const ModernFrame& f, std::vector<ModernSmokeGPUVertex>& out) {
    out.clear();
    for (size_t i = 0; i < f.vertexCount; i += 6) out.push_back(f.vertices[i]);
}

template <typename OnPreset, typename OnFrame>
bool RunSchedule(int presetCount, OnPreset&& onPreset, OnFrame&& onFrame) {
    Backend b;
    for (int p = 0; p < presetCount; ++p) {
        b.sim.SetPreset(GetModernPresetConfig(kModernPresets[p].id));
        b.sim.SetHueSeed(kSeed);
        if (!onPreset(p)) return false;
        for (int n = 0; n < kFrames; ++n) {
            uint32_t w = 0, h = 0;
            FrameSize(n, w, h);
            ModernFrame f{};
            const bool drew = b.Frame(FrameDt(n), FrameAudio(n), w, h, f);
            if (!onFrame(p, n, drew, f)) return false;
        }
    }
    return true;
}

void PresetName(int p, char out[32]) {
    std::memset(out, 0, 32);
    std::strncpy(out, kModernPresets[p].displayName, 31);
}

int Trace() {
    std::vector<ModernSmokeGPUVertex> parts;
    const int32_t count = kModernPresetCount;
    std::fwrite(&kMagic, sizeof(kMagic), 1, stdout);
    std::fwrite(&count, sizeof(count), 1, stdout);
    const bool ok = RunSchedule(kModernPresetCount,
        [&](int p) {
            char name[32];
            PresetName(p, name);
            return std::fwrite(name, 1, 32, stdout) == 32;
        },
        [&](int, int, bool drew, const ModernFrame& f) {
            const FrameHeader h = MakeHeader(drew, f);
            if (std::fwrite(&h, sizeof(h), 1, stdout) != 1) return false;
            if (!drew) return true;
            Particles(f, parts);
            return parts.empty() ||
                   std::fwrite(parts.data(), sizeof(ModernSmokeGPUVertex), parts.size(), stdout) == parts.size();
        });
    std::fflush(stdout);
    return ok ? 0 : 2;
}

struct Stats {
    int    compared = 0;
    int    splitFrame = -1;          // first frame where the pools stopped holding the same particles
    const char* splitWhy = "";
    double maxPos = 0.0, maxCol = 0.0, maxAlpha = 0.0, maxRadius = 0.0, maxTangent = 0.0, maxCamera = 0.0;
    int    maxPosFrame = -1;
    long long particles = 0;           // particle comparisons
    long long tangentOver3 = 0;        // directions that differ by over 1e-3
    long long tangentOver2 = 0;        //                         ... over 1e-2
    long long tangentOver1 = 0;        //                         ... over 1e-1
    int    uniformMismatches = 0;    // any uniform other than timeSec
    bool   exactMismatch = false;
};

int Compare(bool exact) {
    uint32_t magic = 0;
    int32_t  count = 0;
    if (std::fread(&magic, sizeof(magic), 1, stdin) != 1 || magic != kMagic ||
        std::fread(&count, sizeof(count), 1, stdin) != 1) {
        std::printf("FAIL: no reference trace on stdin\n");
        return 2;
    }
    /* Presets are appended to the registry, never reordered (FlurryPresetRegistry.h),
     * so the reference's presets are this build's first `count`. Any after them are
     * new here and have nothing to compare against. */
    if (count > kModernPresetCount) {
        std::printf("FAIL: the reference registers %d modern presets, this build only %d\n", count, kModernPresetCount);
        return 1;
    }

    std::vector<Stats> stats(static_cast<size_t>(count));
    std::vector<ModernSmokeGPUVertex> mine, theirs;
    bool streamOk = true, namesOk = true;
    const size_t kTimeOffset = offsetof(ModernGPUUniforms, timeSec);

    RunSchedule(count,
        [&](int p) {
            char name[32], ref[32];
            PresetName(p, name);
            if (std::fread(ref, 1, 32, stdin) != 32) { streamOk = false; return false; }
            if (std::memcmp(name, ref, 32) != 0) {
                std::printf("FAIL: preset %d is %s here but %.31s in the reference\n", p, name, ref);
                namesOk = false;
                return false;
            }
            return true;
        },
        [&](int p, int n, bool drew, const ModernFrame& f) {
            FrameHeader ref;
            if (std::fread(&ref, sizeof(ref), 1, stdin) != 1) { streamOk = false; return false; }
            theirs.resize(ref.drew ? ref.vertexCount / 6 : 0);
            if (!theirs.empty() &&
                std::fread(theirs.data(), sizeof(ModernSmokeGPUVertex), theirs.size(), stdin) != theirs.size()) {
                streamOk = false;
                return false;
            }
            Stats& s = stats[static_cast<size_t>(p)];
            if (s.splitFrame >= 0) return true;   // past the split: keep reading, stop comparing

            const FrameHeader h = MakeHeader(drew, f);
            if (h.drew != ref.drew)               { s.splitFrame = n; s.splitWhy = "drew"; return true; }
            if (!drew) { ++s.compared; return true; }
            if (h.vertexCount != ref.vertexCount) { s.splitFrame = n; s.splitWhy = "spawn count"; return true; }
            Particles(f, mine);

            if (std::memcmp(&h, &ref, sizeof(h)) != 0 ||
                (!mine.empty() && std::memcmp(mine.data(), theirs.data(), mine.size() * sizeof(ModernSmokeGPUVertex)) != 0)) {
                s.exactMismatch = true;
            }
            if (h.keepTrail != ref.keepTrail ||
                std::memcmp(&h.trailFade, &ref.trailFade, sizeof(float)) != 0) ++s.uniformMismatches;
            {
                const unsigned char* a = reinterpret_cast<const unsigned char*>(&h.uniforms);
                const unsigned char* b = reinterpret_cast<const unsigned char*>(&ref.uniforms);
                if (std::memcmp(a, b, kTimeOffset) != 0 ||
                    std::memcmp(a + kTimeOffset + sizeof(float), b + kTimeOffset + sizeof(float),
                                sizeof(ModernGPUUniforms) - kTimeOffset - sizeof(float)) != 0) ++s.uniformMismatches;
            }
            const float camSpeed = h.uniforms.cameraOrbitSpeed;
            if (camSpeed > 0.0f) {
                const double d = std::fabs(std::sin(static_cast<double>(h.uniforms.timeSec) * camSpeed) -
                                           std::sin(static_cast<double>(ref.uniforms.timeSec) * camSpeed));
                if (d > s.maxCamera) s.maxCamera = d;
            }
            for (size_t i = 0; i < mine.size(); ++i) {
                const ModernSmokeGPUVertex& a = mine[i];
                const ModernSmokeGPUVertex& b = theirs[i];
                const double dx = a.centerPos[0] - b.centerPos[0];
                const double dy = a.centerPos[1] - b.centerPos[1];
                const double dz = a.centerPos[2] - b.centerPos[2];
                const double dp = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dp > s.maxPos) { s.maxPos = dp; s.maxPosFrame = n; }
                const double level = (std::max)({ static_cast<double>(b.colorHDR[0]), static_cast<double>(b.colorHDR[1]),
                                                  static_cast<double>(b.colorHDR[2]), 1e-3 });
                for (int c = 0; c < 3; ++c) {
                    const double dc = std::fabs(static_cast<double>(a.colorHDR[c]) - b.colorHDR[c]) / level;
                    if (dc > s.maxCol) s.maxCol = dc;
                }
                const double da = std::fabs(static_cast<double>(a.colorHDR[3]) - b.colorHDR[3]);
                if (da > s.maxAlpha) s.maxAlpha = da;
                const double dr = std::fabs(static_cast<double>(a.radius) - b.radius) / (std::max)(static_cast<double>(b.radius), 1e-6);
                if (dr > s.maxRadius) s.maxRadius = dr;
                const double dt0 = std::fabs(static_cast<double>(a.tangentDir[0]) - b.tangentDir[0]);
                const double dt1 = std::fabs(static_cast<double>(a.tangentDir[1]) - b.tangentDir[1]);
                const double dtan = (std::max)(dt0, dt1);
                if (dtan > s.maxTangent) s.maxTangent = dtan;
                if (dtan > 1e-3) ++s.tangentOver3;
                if (dtan > 1e-2) ++s.tangentOver2;
                if (dtan > 1e-1) ++s.tangentOver1;
                ++s.particles;
            }
            ++s.compared;
            return true;
        });

    if (!namesOk) return 1;
    if (!streamOk) {
        std::printf("FAIL: the reference trace ended early or was unreadable\n");
        return 2;
    }

    bool ok = true;
    for (int p = 0; p < count; ++p) {
        const Stats& s = stats[static_cast<size_t>(p)];
        bool pass;
        if (exact) {
            pass = !s.exactMismatch && s.splitFrame < 0;
        } else {
            pass = (s.splitFrame < 0 || s.splitFrame >= kMinSameFrames) && s.uniformMismatches == 0 &&
                   s.maxPos <= 0.5 && s.maxCol <= 1e-3 && s.maxAlpha <= 1e-4 && s.maxRadius <= 1e-6 &&
                   s.maxCamera <= 1e-4;
        }
        std::printf("%-13s %s: %d frames compared", kModernPresets[p].displayName, pass ? "ok  " : "FAIL", s.compared);
        if (s.splitFrame >= 0) std::printf(" (pools split at frame %d: %s)", s.splitFrame, s.splitWhy);
        if (exact) {
            std::printf(", %s\n", s.exactMismatch ? "bytes differ" : "byte for byte");
        } else {
            std::printf(", position %.2g px (frame %d), colour %.2g, alpha %.2g, radius %.2g, camera %.2g, "
                        "uniform mismatches %d\n"
                        "%-13s       directions (reported, not judged): max %.2g; of %lld particles, %lld differ "
                        "by over 1e-3, %lld over 1e-2, %lld over 1e-1\n",
                        s.maxPos, s.maxPosFrame, s.maxCol, s.maxAlpha, s.maxRadius, s.maxCamera,
                        s.uniformMismatches, "", s.maxTangent, s.particles, s.tangentOver3, s.tangentOver2,
                        s.tangentOver1);
        }
        ok = ok && pass;
    }
    for (int p = count; p < kModernPresetCount; ++p) {
        std::printf("%-13s new in this build, not in the reference: not compared\n", kModernPresets[p].displayName);
    }
    std::printf("%s\n", ok ? (exact ? "PASS: identical to the reference, byte for byte"
                                    : "PASS: matches the reference within tolerance")
                           : "FAIL");
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "trace") == 0) return Trace();
    if (argc >= 2 && std::strcmp(argv[1], "compare") == 0)
        return Compare(argc >= 3 && std::strcmp(argv[2], "--exact") == 0);
    std::fprintf(stderr, "usage: %s trace > ref.bin | %s compare [--exact] < ref.bin\n", argv[0], argv[0]);
    return 2;
}
