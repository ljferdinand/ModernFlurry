#pragma once
#include "FlurryModernMath.h"
#include <vector>

struct alignas(16) ModernSmokeParticle {
    FlurryVec3      pos;
    float           age     = 0.0f;
    FlurryVec3      vel;
    float           radius  = 18.0f;
    FlurryVec3      tangent = {1.0f, 0.0f, 0.0f};
    float           aspect  = 1.0f;
    FlurryColorRGBA color;
    uint32_t        alive   = 0;
    float           hue[3]  = {1.0f, 1.0f, 1.0f}; // ClassicHueCycle hue (max channel 1)
    float           glow    = 1.0f;               // brightness set at birth (audioBeatGlow); multiplies the colour for life
    /* Set at birth by the layout (C12.17.2026b, 2026-12-17). The layouts before Holiday's
     * give every particle the preset's smokeLifetime and a fall of 1, so their smoke moves
     * exactly as it always has. A layout with two kinds of particle gives each kind its
     * own: snow lives long and falls while a bulb's glow is brief and stays put; a rocket's
     * trail is brief while a burst's stars live long and fall. */
    float           life    = 2.0f;               // seconds until it dies
    float           fall    = 1.0f;               // its share of buoyancyY: 0 none, 1 the preset's
};

struct ModernSmokeGPUVertex {
    float centerPos[3];   // POSITION / attribute(0)
    float cornerUV[2];    // TEXCOORD0 / attribute(1) in [-1, 1]
    float tangentDir[2];  // TEXCOORD1 / attribute(2) normalized 2D tangent
    float colorHDR[4];    // COLOR0 / attribute(3) linear HDR RGBA
    float radius;         // TEXCOORD2 / attribute(4)
    float aspect;         // TEXCOORD3 / attribute(5)
};

struct alignas(16) ModernGPUUniforms {
    float projectionMatrix[16];
    float timeSec;
    int   symmetryAxes;
    int   mirrorAlternateAxes;
    float bokehStrength;
    float focalDepth;
    float cameraOrbitSpeed;
    float bloomThreshold;
    float bloomStrength;
    float texelSize[2];
    float kawaseOffset;
    int   passIdx;
    /* Composite output, set per frame by the renderer. Codes match the classic
     * present shader: 0 = 8-bit SDR, 1 = FP16 SDR, 2 = FP16 EDR. Keep this
     * block in step with ModernUniforms in both shader sources. */
    float outputMode;
    float edrHeadroom;
    float hdrBoost;
    float particleSoftness;   // was pad0; sprite edge softness, see FlurryPresetConfig
};

namespace FlurryModern {

/* A well-mixed 32-bit hash of a patch of space and a moment (Tesla's arcs): the same
 * inputs always give the same kick, so runs stay reproducible, as the tests require. */
inline uint32_t ArcHash(int32_t x, int32_t y, long long slot) {
    uint32_t h = static_cast<uint32_t>(x) * 0x8da6b343u ^ static_cast<uint32_t>(y) * 0xd8163841u ^
                 static_cast<uint32_t>(slot) * 0xcb1ab31fu ^ static_cast<uint32_t>(slot >> 32) * 0x9e3779b9u;
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

/* elapsedTime is double, as the simulation's clock is: it only reaches the curl
 * field, which splits it into whole noise cells and a fraction (EvalCurlNoise3D).
 * worldScale is worldRadius / 500, the reference size buoyancyY is given at, so a
 * rising or sinking preset covers the same share of any screen. audioBeat is the
 * step's beat, 0 to 1, for audioBeatDischarge. */
template <typename ClassicUpdateFn, typename ModernEmitterFn>
inline void UpdateDualPath(
    const FlurryPresetConfig& cfg,
    float dt,
    double elapsedTime,
    float audioBass,
    float audioTreble,
    float audioBeat,
    float worldScale,
    std::vector<ModernSmokeParticle>& modernPool,
    ClassicUpdateFn&& classicUpdateFn,
    ModernEmitterFn&& modernEmitterFn
) {
    if (!cfg.useModernPipeline) {
        classicUpdateFn();
        return;
    }

    modernEmitterFn(dt, audioBass);

    /* Tesla's arcs: does a kick fall in this step? arcRate kicks a second, on a clock of
     * slots, so at most one per step; the beat strengthens them (audioBeatDischarge). */
    bool      arcEvent     = false;
    long long arcSlot      = 0;
    float     arcKickSpeed = 0.0f;
    float     arcCellSize  = 1.0f;
    if (cfg.arcRate > 0.0f && cfg.arcKick > 0.0f && dt > 0.0f) {
        const float wr = worldScale * 500.0f;   // 500 = kReferenceWorldRadius
        arcSlot      = static_cast<long long>(std::floor(elapsedTime * cfg.arcRate));
        arcEvent     = arcSlot != static_cast<long long>(std::floor((elapsedTime - dt) * cfg.arcRate));
        arcKickSpeed = cfg.arcKick * wr * (1.0f + cfg.audioBeatDischarge * ClampVal(audioBeat, 0.0f, 1.0f));
        arcCellSize  = (std::max)(cfg.arcCell * wr, 1.0f);
    }

    /* The same for every particle this step, so computed once here rather than per
     * particle. Each is the exact expression the loop used before, so the results are
     * bit-identical (tests/compare_with_rev.sh --exact checks this). */
    const float growthStep = (cfg.particleGrowth != 1.0f)
        ? std::pow(cfg.particleGrowth, dt / cfg.smokeLifetime) : 1.0f;
    const float curlScale  = cfg.curlStrength * (1.0f + audioTreble * cfg.audioShimmerResponse) * dt;
    const float dragStep   = (cfg.fluidDrag > 0.0f) ? std::exp(-cfg.fluidDrag * dt) : 1.0f;

    for (auto& p : modernPool) {
        if (!p.alive) continue;
        p.age += dt;
        if (p.age >= p.life) {
            p.alive = 0;
            continue;
        }

        /* Classic streamExpansion: the sprite widens over its life, compounding to
         * particleGrowth at death. Its brightness is divided by the area gained
         * (below), so the same light spreads thinner, as smoke does. growthStep is
         * for the preset's own lifetime; a particle with another works out its own. */
        if (cfg.particleGrowth != 1.0f) {
            p.radius *= (p.life == cfg.smokeLifetime) ? growthStep : std::pow(cfg.particleGrowth, dt / p.life);
        }

        if (cfg.curlStrength > 0.0f) {
            const FlurryVec3 curlVel = EvalCurlNoise3D(p.pos, elapsedTime, cfg);
            p.vel = p.vel + curlVel * curlScale;
        }

        if (arcEvent) {
            /* An arc kick: sideways across the particle's own motion, by a sign and a
             * strength shared by every particle in its patch, so a stretch of trail
             * jumps together and the trail breaks into a zigzag. A particle barely
             * moving across the screen gets a direction from the hash instead. */
            const uint32_t h = ArcHash(static_cast<int32_t>(std::floor(p.pos.x / arcCellSize)),
                                       static_cast<int32_t>(std::floor(p.pos.y / arcCellSize)), arcSlot);
            const float across = std::sqrt(p.vel.x * p.vel.x + p.vel.y * p.vel.y);
            FlurryVec3 side;
            if (across > 1e-3f * arcCellSize) {
                side = FlurryVec3{ -p.vel.y / across, p.vel.x / across, 0.0f };
            } else {
                const float a = static_cast<float>(h >> 16) * static_cast<float>(kTwoPiD / 65536.0);
                side = FlurryVec3{ std::cos(a), std::sin(a), 0.0f };
            }
            const float sign = (h & 1u) ? 1.0f : -1.0f;
            const float reach = 0.3f + 0.7f * static_cast<float>((h >> 1) & 0x7FFFu) / 32767.0f;
            p.vel = p.vel + side * (sign * reach * arcKickSpeed);
        }

        if (cfg.layout == EmitterLayout::Ring && cfg.starGravity > 0.0f) {
            /* Event Horizon: gravity toward the centre, falling off as 1/r^2. The streams
             * orbit at angular speed streamSpeed * (worldRadius / r)^1.5 (Kepler's third
             * law), so this pull at starGravity 1 is exactly what holds their circular
             * orbits; above 1 the smoke they shed spirals inward. 500 is
             * kReferenceWorldRadius, so wr is the worldRadius worldScale came from. */
            const float wr  = worldScale * 500.0f;
            const float rSq = (std::max)(p.pos.x * p.pos.x + p.pos.y * p.pos.y + p.pos.z * p.pos.z,
                                         1e-4f * wr * wr);
            const float r   = std::sqrt(rSq);
            const float a   = cfg.starGravity * cfg.streamSpeed * cfg.streamSpeed * wr * wr * wr / rSq;
            p.vel = p.vel - p.pos * (a * dt / r);
        }

        /* A particle's fall scales the preset's buoyancy. At a fall of 1 the statement is
         * the one it always was, written the same way, so a compiler that fuses the
         * multiply and add does it exactly as before (compare_with_rev.sh --exact). */
        if (p.fall == 1.0f) p.vel.y += cfg.buoyancyY * worldScale * dt;
        else                p.vel.y += cfg.buoyancyY * worldScale * dt * p.fall;
        if (cfg.fluidDrag > 0.0f) {
            p.vel = p.vel * dragStep;
        }

        p.pos = p.pos + p.vel * dt;

        // Event Horizon: smoke that crosses the horizon is gone.
        if (cfg.layout == EmitterLayout::Ring && cfg.exclusionRadius > 0.0f) {
            const float rh = cfg.exclusionRadius * worldScale * 500.0f;
            if (p.pos.x * p.pos.x + p.pos.y * p.pos.y + p.pos.z * p.pos.z < rh * rh) {
                p.alive = 0;
                continue;
            }
        }

        const float speedSq = p.vel.x * p.vel.x + p.vel.y * p.vel.y + p.vel.z * p.vel.z;
        const float speed   = std::sqrt(speedSq);   // one square root, used three times below
        if (speedSq > 1e-6f) {
            const float invSpeed = 1.0f / speed;
            p.tangent = p.vel * invSpeed;
        }

        const float ageFrac = p.age / p.life;
        p.color = (cfg.colorSource == ModernColorSource::ClassicHueCycle)
            ? EvalCycledColor(p.hue, ageFrac, speed, cfg)
            : EvalAgeVelocityColor(ageFrac, speed, cfg);
        if (cfg.particleGrowth != 1.0f) {
            const float grown  = std::pow(cfg.particleGrowth, ageFrac);
            const float spread = 1.0f / (grown * grown);
            p.color.r *= spread;
            p.color.g *= spread;
            p.color.b *= spread;
        }
        // Smoke born on a beat stays brighter for life (audioBeatGlow), fading with it.
        if (p.glow != 1.0f) {
            p.color.r *= p.glow;
            p.color.g *= p.glow;
            p.color.b *= p.glow;
        }
        if (cfg.layout == EmitterLayout::Ring && cfg.exclusionRadius > 0.0f) {
            /* Light near the horizon dims as it is redshifted, out to 1.6 horizons; and the
             * black hole hides what lies behind it, so smoke on the far side (z < 0, away
             * from the viewer) that falls within the shadow's disc on screen is dark. The
             * near side of the disk still crosses in front of the shadow. */
            const float rh   = cfg.exclusionRadius * worldScale * 500.0f;
            const float r    = std::sqrt(p.pos.x * p.pos.x + p.pos.y * p.pos.y + p.pos.z * p.pos.z);
            const float rs   = ClampVal((r - rh) / (0.6f * rh), 0.0f, 1.0f);
            float light      = rs * rs * (3.0f - 2.0f * rs);
            if (p.pos.z < 0.0f) {
                const float onScreen = std::sqrt(p.pos.x * p.pos.x + p.pos.y * p.pos.y);
                const float os = ClampVal((onScreen - 0.92f * rh) / (0.16f * rh), 0.0f, 1.0f);
                light *= os * os * (3.0f - 2.0f * os);
            }
            p.color.r *= light;
            p.color.g *= light;
            p.color.b *= light;
        }
        if (cfg.dopplerBeaming > 0.0f && speedSq > 1e-6f) {
            /* Doppler beaming: smoke moving toward the viewer (+z) is brighter, smoke
             * moving away dimmer, so one side of a tilted disk outshines the other. */
            const float toward = p.vel.z / speed;
            float beam = ClampVal(1.0f + cfg.dopplerBeaming * toward, 0.3f, 2.0f);
            beam *= beam;
            p.color.r *= beam;
            p.color.g *= beam;
            p.color.b *= beam;
        }
    }
}

inline size_t PackModernRenderVertices(
    const std::vector<ModernSmokeParticle>& modernPool,
    std::vector<ModernSmokeGPUVertex>& outVertices
) {
    outVertices.clear();
    outVertices.reserve(modernPool.size() * 6);

    constexpr float kQuadCorners[6][2] = {
        {-1.0f, -1.0f}, { 1.0f, -1.0f}, { 1.0f,  1.0f},
        {-1.0f, -1.0f}, { 1.0f,  1.0f}, {-1.0f,  1.0f}
    };

    for (const auto& p : modernPool) {
        if (!p.alive) continue;

        float tx = p.tangent.x;
        float ty = p.tangent.y;
        const float tLenSq = tx * tx + ty * ty;
        if (tLenSq > 1e-6f) {
            const float inv = 1.0f / std::sqrt(tLenSq);
            tx *= inv;
            ty *= inv;
        } else {
            tx = 1.0f;
            ty = 0.0f;
        }

        for (int c = 0; c < 6; ++c) {
            ModernSmokeGPUVertex v{};
            v.centerPos[0]  = p.pos.x;
            v.centerPos[1]  = p.pos.y;
            v.centerPos[2]  = p.pos.z;
            v.cornerUV[0]   = kQuadCorners[c][0];
            v.cornerUV[1]   = kQuadCorners[c][1];
            v.tangentDir[0] = tx;
            v.tangentDir[1] = ty;
            v.colorHDR[0]   = p.color.r;
            v.colorHDR[1]   = p.color.g;
            v.colorHDR[2]   = p.color.b;
            v.colorHDR[3]   = p.color.a;
            v.radius        = p.radius;
            v.aspect        = p.aspect;
            outVertices.push_back(v);
        }
    }
    return outVertices.size();
}

} // namespace FlurryModern
