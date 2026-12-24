#pragma once
/* FlurryModernSimulation.h — the platform-neutral half of a modern preset.
 *
 * Everything that decides how a modern preset behaves lives here: its configuration,
 * emitters, particle pool and clock, the per-frame update, the trail fade, the
 * projection, and the shader settings taken from the preset. A GPU backend
 * (FlurryModernMetalPass on macOS, FlurryModernD3D11Pass on Windows) owns one
 * ModernSimulation, calls Step once per frame, and only uploads and draws what it
 * returns. Render targets, buffers, pipelines and the display's output encoding
 * (EDR on macOS, scRGB on Windows) stay with the backend. A new preset, or a change
 * to how presets behave, is therefore written once and reaches both platforms.
 *
 * The clock is a double, and every angle taken from it is reduced in double before it
 * becomes a float (WrapAngle in FlurryModernMath.h), so a preset moves the same in
 * its fortieth hour as in its first. tests/compare_with_rev.sh compares this
 * simulation against any git revision, and tests/modern_clock_check.cpp checks it
 * at late hours. No platform headers here, and std::min/std::max stay parenthesised
 * against the Windows max macro.
 */
#include "FlurryModernPresets.h"
#include "FlurryModernEmitters.h"
#include "AudioAnalyzer.h"   // AudioReactiveFrame only: plain data, nothing to link
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace FlurryModern {

/* One frame of a modern preset, as Step returns it. The vertex pointer stays valid
 * until the next Step or SetPreset. */
struct ModernFrame {
    const ModernSmokeGPUVertex* vertices = nullptr;   // vertexCount of them, trail fade already in alpha
    size_t vertexCount = 0;
    /* Filled from the preset: projection, time, symmetry and mirroring, bokeh, camera
     * orbit, bloom, Kawase offset and particle softness. The backend sets the rest:
     * outputMode, edrHeadroom and hdrBoost for the display, and passIdx and texelSize
     * for each fullscreen pass. */
    ModernGPUUniforms uniforms{};
    /* true: keep the persistent scene and draw the trail fade over it at alpha
     * trailFade before the particles. false: clear the scene to black first. */
    bool  keepTrail = false;
    float trailFade = 0.0f;
    /* Eclipse: the composite turns light brighter than eclipseLo toward shadow, fully
     * black by eclipseHi, after the bloom, so the bloom still glows around the
     * shadows (the corona). Both 0 = off. Carried here rather than in the uniforms, so
     * the uniform block keeps its layout. The backend hands them to the composite. */
    float eclipseLo = 0.0f;
    float eclipseHi = 0.0f;
    /* The roam: how far the backend's composite shifts this frame's finished picture, in
     * world units, x right and y up (see Step). The vertices and the projection are
     * unpanned, so trails build up around the figure. 0 when the preset does not roam,
     * and on the tuned shape and narrower. A backend takes it to texture coordinates by
     * the projection it draws with: u = x * projection[0] / 2, v = -y * projection[5] / 2
     * (v runs down). */
    float viewOffset[2] = { 0.0f, 0.0f };
};

/* Orthographic, with clip.w fixed at 1. X and Y map the drawable to NDC, so their
 * visible extent scales with the surface. Z previously used a fixed -1/1000 with a
 * +0.5 bias, which clips at |z| > 500 in absolute world units no matter how large the
 * drawable is, while the emitters build Z from worldRadius (min(w,h) * 0.5 in backing
 * pixels). On a Retina or 5K surface that clipped whole particles at the depth
 * extremes, since all six corners of a quad share pos.z and a quad is therefore
 * clipped entire. Widening the range is free: the smoke pass has no depth attachment,
 * so there is no depth test and no depth write, and the bokeh term reads pos.z
 * directly before projection. Clip.z is used for nothing but the near and far bound.
 * Both Metal and D3D11 clip z to [0, 1], so one matrix serves both. */
inline void BuildModernOrthoProjection(float w, float h, float out[16]) {
    std::memset(out, 0, sizeof(float) * 16);
    const float minDim = (w < h) ? w : h;
    const float zHalf  = 8.0f * minDim;   // 16x worldRadius, comfortably past any orbit bleed
    out[0]  = 2.0f / w;
    out[5]  = 2.0f / h;
    out[10] = -1.0f / zHalf;
    out[14] = 0.5f;
    out[15] = 1.0f;
}

/* Whether a preset roams on a screen wider or taller than the shape it was tuned on (see
 * ModernSimulation::Step): every layout but those laid out across the whole screen, the
 * curtains and Holiday's two looks. */
inline bool PresetRoams(const FlurryPresetConfig& cfg) {
    return cfg.layout != EmitterLayout::HorizontalWave &&
           cfg.layout != EmitterLayout::SnowAndLights &&
           cfg.layout != EmitterLayout::Fireworks;
}

/* How far the roam can carry the picture each way on a view viewW x viewH world units
 * across, at worldRadius: across (out[0]) and up (out[1]), by as much as the view is wider
 * or taller than the MacBook panel's shape the presets were tuned on (3024 x 1964, 1.54),
 * so that at either end a figure sits as far from the edge as it does centred there.
 * 0 on the tuned shape and narrower, and for a preset that does not roam. */
inline void RoamReach(const FlurryPresetConfig& cfg, float viewW, float viewH, float worldRadius, float out[2]) {
    out[0] = 0.0f;
    out[1] = 0.0f;
    if (!PresetRoams(cfg)) return;
    constexpr float kTunedAspect = 1.54f;   // 3024 / 1964 = 1.5397, just under
    const float ax = 0.5f * viewW - kTunedAspect * worldRadius;
    const float ay = 0.5f * viewH - kTunedAspect * worldRadius;
    if (ax > 0.0f) out[0] = ax;
    if (ay > 0.0f) out[1] = ay;
}

class ModernSimulation {
public:
    /* Starts a preset from the beginning: new emitters, an empty pool, the clock at
     * zero, and no trail carried over from the previous preset. */
    void SetPreset(const FlurryPresetConfig& cfg) {
        cfg_ = cfg;
        emitters_.Reset(cfg_, pool_);
        elapsedTime_ = 0.0;
        sceneNeedsClear_ = true;
    }

    const FlurryPresetConfig& Preset() const { return cfg_; }
    bool IsModern() const { return cfg_.useModernPipeline; }

    /* Tests only: puts the colour wheel on a fixed seed. Call after SetPreset. */
    void SetHueSeed(float seed) { emitters_.SetHueSeed(seed); }

    /* The backend calls this whenever it recreates the scene texture, whose contents
     * are then undefined, so the next frame clears instead of fading old trails. */
    void InvalidateScene() { sceneNeedsClear_ = true; }

    /* Whether Step scales each vertex's alpha by its trail fade (the default). A
     * simulation shared by several displays turns this off: each display then fades
     * and deposits its own trail by its own frame time (FlurryModernMetalPass), so a
     * 120 Hz and a 60 Hz display show the same brightness. */
    void SetBakeTrailFade(bool bake) { bakeTrailFade_ = bake; }

    /* Tests only: moves the clock, and every emitter's own phase, on by `seconds`, as
     * if the saver had been running that long, so a test can look at hour 40 without
     * simulating it. Call after SetPreset. */
    void AdvanceForTesting(double seconds) {
        elapsedTime_ += seconds;
        emitters_.AdvanceForTesting(cfg_, seconds);
    }

    // Tests only: each emitter's newest position.
    size_t     EmitterCountForTesting() const { return emitters_.EmitterCount(); }
    FlurryVec3 EmitterHeadForTesting(size_t i) const { return emitters_.EmitterHead(i); }
    // Tests only: the particle pool, to read what a particle carries (its birth glow, say).
    const std::vector<ModernSmokeParticle>& PoolForTesting() const { return pool_; }

    /* Each stream's colour after the last Step, and how present it is, for lighting
     * that follows the screen. See ModernEmitterSystem::StreamColors. */
    int StreamColors(float out[][4], int maxCount) const {
        return emitters_.StreamColors(cfg_, elapsedTime_, out, maxCount);
    }

    /* The roam's offset now, for a view viewW x viewH world units across that shows this
     * simulation at worldRadius: what Step puts in viewOffset for a surface of that size
     * (C12.19.2026b, 2026-12-19). In Mirror each display shows its own centre of one
     * simulation, stepped at a size that covers every display, and roams by its own shape
     * with this, so a figure on a narrower display never passes out of its view. Call it
     * after Step, with the worldRadius that Step used. */
    void RoamOffsetFor(float viewW, float viewH, float worldRadius, float out[2]) const {
        float reach[2];
        RoamReach(cfg_, viewW, viewH, worldRadius, reach);
        out[0] = (reach[0] > 0.0f)
            ? reach[0] * static_cast<float>(std::sin(kTwoPiD * std::fmod(elapsedTime_ / 97.0, 1.0)))
            : 0.0f;
        out[1] = (reach[1] > 0.0f)
            ? reach[1] * static_cast<float>(std::sin(kTwoPiD * std::fmod(elapsedTime_ / 89.0, 1.0) + 1.3))
            : 0.0f;
    }

    /* Advances the preset by dt seconds and fills `out`. Returns false, leaving `out`
     * untouched, when the preset is not a modern one or the surface has no area.
     * width and height are the drawable's size in pixels. Audio counts only while
     * capture is active; otherwise the preset runs as if in silence.
     *
     * worldRadiusOverride, when above 0, is the preset's scale, which is otherwise half the
     * surface's shorter side (C12.19.2026b, 2026-12-19). Mirror over displays of different
     * shapes steps one simulation at a size that covers all of them; with portrait and
     * landscape displays mixed that size is nearly square, its shorter side longer than any
     * one display's, and everything would draw larger. The hosts pass half the first
     * display's shorter side instead. With displays all one way round the two are equal. */
    bool Step(float dt, const AudioReactiveFrame& audio,
              uint32_t width, uint32_t height, ModernFrame& out, float worldRadiusOverride = 0.0f) {
        if (!cfg_.useModernPipeline) return false;
        if (width == 0 || height == 0) return false;

        const float audioBass   = audio.active ? audio.bass   : 0.0f;
        const float audioTreble = audio.active ? audio.treble : 0.0f;
        const float audioBeat   = audio.active ? ClampVal(audio.beatPulse, 0.0f, 1.0f) : 0.0f;

        /* The panel's Speed (timeScale) runs the preset's clock faster or slower: its
         * motion, emission and particle ages all move by simDt. The trail below still
         * fades by the real dt, so slow motion keeps the smoke's persistence on screen
         * instead of smearing it. At timeScale 1, simDt is dt exactly. */
        const float simDt = dt * cfg_.timeScale;
        elapsedTime_ += simDt;
        const float worldRadius = (worldRadiusOverride > 0.0f)
            ? worldRadiusOverride
            : static_cast<float>((std::min)(width, height)) * 0.5f;

        // The curtains' pool follows the screen's width (FitPoolToSurface): resized here, before
        // the update that emits into it, never during it. Every other layout is untouched.
        emitters_.FitPoolToSurface(cfg_, pool_, worldRadius,
                                   0.5f * static_cast<float>(width), 0.5f * static_cast<float>(height));

        UpdateDualPath(
            cfg_, simDt, elapsedTime_, audioBass, audioTreble, audioBeat, worldRadius / kReferenceWorldRadius, pool_,
            [](){},
            [&](float stepDt, float bass) {
                emitters_.StepAndEmit(cfg_, stepDt, elapsedTime_, bass, audioBeat, worldRadius, pool_,
                                      0.5f * static_cast<float>(width), 0.5f * static_cast<float>(height));
            }
        );

        const size_t vertCount = PackModernRenderVertices(pool_, cpuVerts_);

        /* Trail buffer, the classic method (FlurryMac.mm: decay = 1 - e^(-5dt),
         * brite = decay * ...): the scene persists, is faded by 1 - e^(-k*dt)
         * before drawing, and this frame's particles are deposited at that same
         * fraction. A still pattern therefore settles at its untrailed brightness
         * at any frame rate, while a moving one leaves a decaying echo. */
        const bool  trails    = cfg_.trailDecayRate > 0.0f;
        const float trailFade = trails ? 1.0f - std::exp(-cfg_.trailDecayRate * (std::max)(dt, 0.0f)) : 0.0f;
        if (trails && bakeTrailFade_) {
            for (auto& v : cpuVerts_) v.colorHDR[3] *= trailFade;
        }

        ModernGPUUniforms& u = out.uniforms;
        u = ModernGPUUniforms{};
        BuildModernOrthoProjection(static_cast<float>(width), static_cast<float>(height), u.projectionMatrix);
        /* The roam (Luke, 2026-12-18): the round presets fill a screen wider (or taller) than
         * the MacBook panel's shape they were tuned on (3024 x 1964, 1.54) by drifting along its
         * long side, as far as the screen is wider than that shape, so at either end a figure
         * sits as far from the edge as it does centred on the tuned screen. A sine, 97 s across
         * and 89 s up and down, so it eases to a stop at each end. The picture moves, not the
         * particles: Mandala's copies turn about the centre on the GPU and Event Horizon's
         * gravity pulls toward it, so all of it stays together. The presets laid out across
         * the whole screen do not roam: the curtains and Holiday's two looks. The Lotus pond
         * roams too: it keeps its few flowers together rather than spreading them thin across
         * a wide screen. On the tuned shape and narrower there is no roam.
         *
         * The frame is drawn unpanned, and the backend's composite shifts the finished picture
         * by viewOffset (C12.19.2026a, 2026-12-19), so the trail buffer, which persists in
         * screen space, builds up around the figure as it does on the tuned screen. Panning
         * the projection instead, as the first version did, left each frame's trail where it
         * was drawn while the figure moved on: a smear along the pan, plain mid-sweep on a
         * 21:9 screen and worse on wider ones. */
        RoamOffsetFor(static_cast<float>(width), static_cast<float>(height), worldRadius, out.viewOffset);
        /* The shaders read timeSec only as sin(timeSec * cameraOrbitSpeed), so it is sent
         * wrapped to one camera period: the same angle, at full float precision. With
         * no camera orbit it is unused. */
        u.timeSec = (cfg_.cameraOrbitSpeed > 0.0f)
            ? static_cast<float>(std::fmod(elapsedTime_, kTwoPiD / static_cast<double>(cfg_.cameraOrbitSpeed)))
            : 0.0f;
        u.symmetryAxes        = (std::max)(cfg_.symmetryAxes, 1);
        u.mirrorAlternateAxes = cfg_.mirrorAlternateAxes ? 1 : 0;
        u.bokehStrength       = cfg_.bokehStrength;
        u.focalDepth          = cfg_.focalDepth;
        u.cameraOrbitSpeed    = cfg_.cameraOrbitSpeed;
        u.bloomThreshold      = cfg_.bloomThreshold;
        // The bloom swells with the beat and settles with it (exactly cfg_.bloomStrength while audioBeatBloom is 0).
        u.bloomStrength       = cfg_.bloomStrength * (1.0f + cfg_.audioBeatBloom * audioBeat);
        u.kawaseOffset        = 1.5f;
        u.particleSoftness    = cfg_.particleSoftness;

        out.vertices    = (vertCount > 0) ? cpuVerts_.data() : nullptr;
        out.vertexCount = vertCount;
        out.keepTrail   = trails && !sceneNeedsClear_;
        out.trailFade   = trailFade;
        out.eclipseLo   = cfg_.eclipseLo;
        out.eclipseHi   = cfg_.eclipseHi;
        sceneNeedsClear_ = false;
        return true;
    }

private:
    FlurryPresetConfig cfg_{};
    ModernEmitterSystem emitters_;
    std::vector<ModernSmokeParticle> pool_;
    std::vector<ModernSmokeGPUVertex> cpuVerts_;
    double elapsedTime_ = 0.0;   // seconds since SetPreset
    bool  sceneNeedsClear_ = true;
    bool  bakeTrailFade_ = true;
};

} // namespace FlurryModern
