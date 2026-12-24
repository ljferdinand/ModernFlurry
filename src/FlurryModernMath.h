#pragma once
#include "FlurryPresetConfig.h"
#include <cmath>
#include <algorithm>
#include <cstdint>

struct FlurryVec2 {
    float x = 0.0f, y = 0.0f;
};

struct FlurryVec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;

    inline FlurryVec3 operator+(const FlurryVec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    inline FlurryVec3 operator-(const FlurryVec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    inline FlurryVec3 operator*(float s)             const { return {x * s,   y * s,   z * s};   }
};

struct FlurryColorRGBA {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
};

namespace FlurryModern {

inline int FastFloor(float x) {
    const int xi = static_cast<int>(x);
    return (x < static_cast<float>(xi)) ? (xi - 1) : xi;
}

template <typename T>
inline T ClampVal(T v, T lo, T hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

constexpr double kTwoPiD = 6.283185307179586;

/* An angle computed in double and reduced to [0, 2*pi) before it becomes a float.
 * Any argument that grows with the clock goes through here, so it stays exact however
 * long the saver runs: as a float, an angle near 1e5 rad (Mandala's fastest term after
 * about a day) has a resolution of only 0.008 rad. */
inline float WrapAngle(double radians) {
    double r = std::fmod(radians, kTwoPiD);
    if (r < 0.0) r += kTwoPiD;
    return static_cast<float>(r);
}

// =============================================================================
// 1. CATMULL-ROM SPLINE TRAIL EMISSION
// =============================================================================
inline FlurryVec3 EvalCatmullRomPos(const FlurryVec3& p0, const FlurryVec3& p1,
                                    const FlurryVec3& p2, const FlurryVec3& p3, float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;

    const FlurryVec3 a = (p1 * 2.0f);
    const FlurryVec3 b = (p2 - p0) * t;
    const FlurryVec3 c = (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2;
    const FlurryVec3 d = (p1 * 3.0f - p0 - p2 * 3.0f + p3) * t3;

    return (a + b + c + d) * 0.5f;
}

inline FlurryVec3 EvalCatmullRomTangent(const FlurryVec3& p0, const FlurryVec3& p1,
                                        const FlurryVec3& p2, const FlurryVec3& p3, float t) {
    const float t2 = t * t;

    const FlurryVec3 b = (p2 - p0);
    const FlurryVec3 c = (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * (2.0f * t);
    const FlurryVec3 d = (p1 * 3.0f - p0 - p2 * 3.0f + p3) * (3.0f * t2);

    const FlurryVec3 tangent = (b + c + d) * 0.5f;
    const float lenSq = tangent.x * tangent.x +
                        tangent.y * tangent.y +
                        tangent.z * tangent.z;
    if (lenSq > 1e-10f) {
        return tangent * (1.0f / std::sqrt(lenSq));
    }
    return {1.0f, 0.0f, 0.0f};
}

// =============================================================================
// 2. DIVERGENCE-FREE 3D CURL NOISE
// =============================================================================
inline float Hash3D(int x, int y, int z) {
    uint32_t n = static_cast<uint32_t>(x) * 374761393u +
                 static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2147483647u;
    n = (n ^ (n >> 13)) * 1274126177u;
    n = n ^ (n >> 16);
    return (static_cast<float>(n & 0x7fffffffu) / 1073741823.5f) - 1.0f;
}

/* zLattice shifts the noise's Z lattice by whole cells. The curl field's time axis
 * runs along Z, so the whole part of the time goes here and only the fraction is added
 * to z, which keeps z, and the finite differences taken across it, at full float
 * precision at any time. */
inline float SmoothValueNoise3D(float x, float y, float z, int zLattice = 0) {
    const int xi = FastFloor(x);
    const int yi = FastFloor(y);
    const int zc = FastFloor(z);

    const float xf = x - static_cast<float>(xi);
    const float yf = y - static_cast<float>(yi);
    const float zf = z - static_cast<float>(zc);
    const int   zi = zc + zLattice;

    const float u = xf * xf * xf * (xf * (xf * 6.0f - 15.0f) + 10.0f);
    const float v = yf * yf * yf * (yf * (yf * 6.0f - 15.0f) + 10.0f);
    const float w = zf * zf * zf * (zf * (zf * 6.0f - 15.0f) + 10.0f);

    const float c000 = Hash3D(xi,     yi,     zi);
    const float c100 = Hash3D(xi + 1, yi,     zi);
    const float c010 = Hash3D(xi,     yi + 1, zi);
    const float c110 = Hash3D(xi + 1, yi + 1, zi);
    const float c001 = Hash3D(xi,     yi,     zi + 1);
    const float c101 = Hash3D(xi + 1, yi,     zi + 1);
    const float c011 = Hash3D(xi,     yi + 1, zi + 1);
    const float c111 = Hash3D(xi + 1, yi + 1, zi + 1);

    const float x00 = c000 + u * (c100 - c000);
    const float x10 = c010 + u * (c110 - c010);
    const float x01 = c001 + u * (c101 - c001);
    const float x11 = c011 + u * (c111 - c011);

    const float y0  = x00 + v * (x10 - x00);
    const float y1  = x01 + v * (x11 - x01);

    return y0 + w * (y1 - y0);
}

inline FlurryVec3 SamplePotentialField(const FlurryVec3& p, float timeFrac, int timeLattice) {
    return {
        SmoothValueNoise3D(p.x + 11.3f, p.y + 27.1f, p.z + timeFrac, timeLattice),
        SmoothValueNoise3D(p.x + 53.7f, p.y + 89.2f, p.z + timeFrac + 31.4f, timeLattice),
        SmoothValueNoise3D(p.x + 97.1f, p.y + 13.9f, p.z + timeFrac + 67.8f, timeLattice)
    };
}

inline FlurryVec3 EvalCurlNoise3D(const FlurryVec3& pos, double timeSec,
                                  const FlurryPresetConfig& cfg) {
    constexpr float eps = 0.01f;
    constexpr float inv2Eps = 1.0f / (2.0f * eps);

    const FlurryVec3 p = pos * cfg.curlFrequency;
    // Noise time, split into whole lattice cells and the fraction (see SmoothValueNoise3D).
    const double tNoise = timeSec * static_cast<double>(cfg.curlEvolutionSpeed);
    const double tWhole = std::floor(tNoise);
    const int    tCells = static_cast<int>(tWhole);
    const float  t      = static_cast<float>(tNoise - tWhole);

    const FlurryVec3 dx = (SamplePotentialField({p.x + eps, p.y, p.z}, t, tCells) -
                           SamplePotentialField({p.x - eps, p.y, p.z}, t, tCells)) * inv2Eps;
    const FlurryVec3 dy = (SamplePotentialField({p.x, p.y + eps, p.z}, t, tCells) -
                           SamplePotentialField({p.x, p.y - eps, p.z}, t, tCells)) * inv2Eps;
    const FlurryVec3 dz = (SamplePotentialField({p.x, p.y, p.z + eps}, t, tCells) -
                           SamplePotentialField({p.x, p.y, p.z - eps}, t, tCells)) * inv2Eps;

    return {
        dy.z - dz.y,
        dz.x - dx.z,
        dx.y - dy.x
    };
}

// =============================================================================
// 3. MULTI-STOP AGE & VELOCITY COLOR GRADIENT
// =============================================================================
inline FlurryColorRGBA EvalAgeVelocityColor(float normalizedAge, float speed,
                                            const FlurryPresetConfig& cfg) {
    const float u = ClampVal(normalizedAge, 0.0f, 1.0f);

    const ColorStop* s0 = &cfg.ageGradient[0];
    const ColorStop* s1 = &cfg.ageGradient[3];
    for (int i = 0; i < 3; ++i) {
        if (u >= cfg.ageGradient[i].position && u <= cfg.ageGradient[i + 1].position) {
            s0 = &cfg.ageGradient[i];
            s1 = &cfg.ageGradient[i + 1];
            break;
        }
    }

    const float span = (std::max)(s1->position - s0->position, 1e-5f);
    const float f = ClampVal((u - s0->position) / span, 0.0f, 1.0f);
    const float hdrScale = cfg.hdrIntensity * (1.0f + speed * cfg.velocityColorBoost);

    return {
        (s0->r + (s1->r - s0->r) * f) * hdrScale,
        (s0->g + (s1->g - s0->g) * f) * hdrScale,
        (s0->b + (s1->b - s0->b) * f) * hdrScale,
        (s0->a + (s1->a - s0->a) * f)
    };
}

// =============================================================================
// 4. CLASSIC HUE CYCLE (the colour half of UpdateSpark in Spark.cpp)
// =============================================================================
// A global base hue sweeps the colour wheel every cycleSeconds, with R, G and B a
// third of a cycle apart; each stream then adds a wobble driven by its own phase,
// which is what lets streams differ at the same moment. The result is normalised
// so its brightest channel is exactly 1.0: it carries hue and saturation only.
// Brightness, fade and HDR headroom stay with the age gradient and hdrIntensity.
// colorTime and thisAngle grow with the clock, so they arrive as double and every
// angle is reduced before it becomes a float (WrapAngle).
inline void EvalClassicCycledHue(double colorTime, float cycleSeconds,
                                 float streamPhase, double thisAngle, float out[3]) {
    const double turns = colorTime / static_cast<double>((std::max)(cycleSeconds, 0.1f));

    float r = 0.109375f * (std::cos(WrapAngle(kTwoPiD * turns)) + 1.0f);
    float g = 0.109375f * (std::cos(WrapAngle(kTwoPiD * (turns + 1.0 / 3.0))) + 1.0f);
    float b = 0.109375f * (std::cos(WrapAngle(kTwoPiD * (turns + 2.0 / 3.0))) + 1.0f);

    const double sp = static_cast<double>(streamPhase);
    r += 0.0625f * (0.5f + std::cos(WrapAngle(15.0 * (sp + 3.0 * thisAngle))) +
                           std::sin(WrapAngle(7.0 * (sp + thisAngle))));
    g += 0.0625f * (0.5f + std::sin(WrapAngle(sp + thisAngle)));
    b += 0.0625f * (0.5f + std::cos(WrapAngle(37.0 * (sp + thisAngle))));

    r = (std::max)(r, 0.0f);
    g = (std::max)(g, 0.0f);
    b = (std::max)(b, 0.0f);
    const float m = (std::max)((std::max)(r, g), b);
    if (m < 1e-4f) { out[0] = out[1] = out[2] = 1.0f; return; }
    out[0] = r / m;
    out[1] = g / m;
    out[2] = b / m;
}

// ClassicHueCycle colour at a given age: hue from the stored cycle value, level and
// alpha from the age gradient. The level is the gradient's brightest channel, which
// already includes hdrIntensity and the velocity boost, so a particle peaks at the
// same value it would under AgeGradient and the preset's HDR exposure is unchanged.
inline FlurryColorRGBA EvalCycledColor(const float hue[3], float normalizedAge,
                                       float speed, const FlurryPresetConfig& cfg) {
    const FlurryColorRGBA g = EvalAgeVelocityColor(normalizedAge, speed, cfg);
    const float level = (std::max)((std::max)(g.r, g.g), g.b);
    return { hue[0] * level, hue[1] * level, hue[2] * level, g.a };
}

} // namespace FlurryModern
