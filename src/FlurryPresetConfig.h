#pragma once
#include <cstdint>

enum class EmitterLayout : uint8_t {
    ClassicStar = 0,  // Original orbiting star + chaotic trig-driven sparks
    PolarRose,        // r = a * cos(k * theta) with breathing bloom (Lotus)
    Ring,             // Accretion disk with central dark exclusion zone (Event Horizon)
    HorizontalWave,   // Wide lower-screen wave with upward buoyancy (Aurora)
    Lissajous3D,      // 3D knot trajectories
    Choreography,     // Figure-eight three-body orbit: N streams share one curve, a period/N apart
    SnowAndLights,    // Holiday's season look: strands of bulbs across the upper sky, snow falling through them
    Fireworks         // Holiday on Dec 31 and Jan 1: rockets rise and burst into shells of stars
};

// Where a modern particle's colour comes from (FlurryPresetConfig::colorSource).
enum class ModernColorSource : uint8_t {
    AgeGradient = 0,  // Colour read from ageGradient as each particle ages
    ClassicHueCycle   // Original Flurry spark colouring; ageGradient sets brightness and fade only
};

struct ColorStop {
    float position = 0.0f; // Normalized [0.0 = birth/slow, 1.0 = death/fast]
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

/**
 * Master configuration struct for both Classic and Modern Flurry presets.
 * When `useModernPipeline` is false, the engine routes directly to the
 * original 8-bit sRGB additive render path and skips all modern physics fields.
 */
struct FlurryPresetConfig {
    const char* name = "Classic";

    // 1. Scale, Density & Catmull-Rom Spline Emission
    int   numStreams          = 5;
    int   maxSmokeParticles   = 1800;
    float particleBaseSize    = 32.0f;   // radius in pixels at a worldRadius of 500; scales with the surface
    float particleAspect      = 1.0f;
    float particleGrowth      = 1.0f;    // radius multiple reached at end of life (classic streamExpansion); 1 = fixed
    float particleSoftness    = 0.25f;   // sprite edge: 0.25 = firm disc, 1.0 = soft glow from the centre

    // 2. Shader-Side Symmetry & Layout Parameters
    int   symmetryAxes        = 1;       // 1 = off; 2..16 = instanced rotational copies
    float exclusionRadius     = 0.0f;    // Ring (Event Horizon): the black hole's horizon, a fraction of worldRadius; 0 = none

    // 3. Physics, Fluid Drag & 3D Curl Noise
    float streamSpeed         = 1.0f;
    float emitterMomentumInherit = 0.0f; // > 0: smoke leaves with this fraction of its emitter's velocity instead of drifting outward
    float starGravity         = 1.0f;
    float fluidDrag           = 0.0f;    // Exponential velocity damping (0.0 = classic)
    float buoyancyY           = 0.0f;    // Constant vertical acceleration (+up, -down), per s^2 at a worldRadius of 500; scales with the surface
    float curlStrength        = 0.0f;    // 0.0 = bypasses 3D curl noise completely
    float curlFrequency       = 0.004f;
    float curlEvolutionSpeed  = 0.25f;
    float smokeLifetime       = 2.0f;

    // 4. Layout-Specific Modulation (PolarRose, Ring, Wave)
    float rosePetalsK         = 5.0f;
    float bloomPulseSpeed     = 0.35f;
    float bloomPulseAmplitude = 0.25f;
    // Lotus pond (PolarRose only): above 1, the single central flower becomes a pond of
    // this many concurrent blooms placed along a Vogel sunflower spiral (UpdatePondBloom).
    int   pondBlooms          = 0;
    float pondBloomSeconds    = 36.0f;   // life of one bloom: bud, open, close
    float pondFlowerRadius    = 0.35f;   // full-bloom radius, as a fraction of worldRadius
    // HorizontalWave (Aurora, Abyss): each stream sweeps back and forth along a curtain
    // whose line folds where two slow waves cross. All five are fractions of worldRadius.
    float waveBaseline        = -0.45f;  // the curtain's height; negative is below the centre
    float waveAmplitude       = 0.16f;   // the depth of its folds
    float waveHalfWidth       = 1.55f;   // half its width; 1.6 reaches the edges of a 16:10 screen
    float waveDrift           = 0.0f;    // the curtain travels this far above and below waveBaseline, every 83 s
    float waveStreamWander    = 0.0f;    // each stream wanders this far above and below the curtain, on its own period
    // Pulsing bells (Abyss): each stream contracts on a rhythm of its own, shedding a
    // ring of smoke, then glides. 0 = off, as for every other preset.
    float pulsePeriod         = 0.0f;    // seconds per contraction, spread +-15% across the streams
    float pulseSpread         = 0.0f;    // how fast the shed ring leaves, as a fraction of worldRadius per second
    /* Ring (Event Horizon): an accretion disk round a black hole whose horizon is
     * exclusionRadius. starGravity is the pull toward the centre as a multiple of what
     * holds the streams' circular orbits: 1 orbits steadily, above 1 the smoke spirals in. */
    float diskTilt            = 70.0f;   // degrees from face-on; the disk nods +-8 degrees about this
    float diskOuterRadius     = 0.95f;   // the disk's edge, a fraction of worldRadius
    float dopplerBeaming      = 0.0f;    // the side swinging toward the viewer brighter, the other dimmer; 0 = off
    /* Arcs (Tesla): arcRate times a second, all at once, the smoke is kicked sideways
     * across its own motion, in patches arcCell worldRadius across that all jump the
     * same way, so the trails break into jagged, lightning-like zigzags. 0 = off. */
    float arcRate             = 0.0f;    // kicks per second
    float arcKick             = 0.0f;    // kick speed, a fraction of worldRadius per second
    float arcCell             = 0.12f;   // patch size, a fraction of worldRadius
    /* SnowAndLights (Holiday's season look, C12.17.2026b): numStreams bulbs on lightStrands
     * strands swagged across the upper sky, and snow falling through them. Flakes fall
     * under buoyancyY (negative) against fluidDrag; each flake's own fall scales it by
     * depth. See ModernEmitterSystem::StepSnowAndLights. */
    int   lightStrands        = 3;       // strands of bulbs, 1 to 4; numStreams is shared among them
    float lightSway           = 0.05f;   // how far the lowest bulbs swing, a fraction of worldRadius; bass swings them further
    float snowPerSecond       = 0.0f;    // flakes a second across a 16:10 screen, at Density 1; wider screens get more
    float densityScale        = 1.0f;    // the panel's Density for Holiday: the snowfall's rate
    /* Advent (Luke, 2026-12-17): how many advent stars are lit, 1 to 24, and from 25 all of
     * them and the comet. It comes from the run key's day ("modern_holiday@12", FlurryHoliday.h),
     * never from saved settings. */
    int   adventDay           = 0;

    // 5. Color Gradients, HDR Bloom & Analytic Bokeh
    ColorStop ageGradient[4]  = {};
    float hueCycleSeconds     = 4.5f;    // ClassicHueCycle period: rainbow 1.5, tiedye 4.5, cyclic 20, slowCyclic 120
    float hueStreamSpread     = 0.0f;    // ClassicHueCycle: 0 = streams share the global hue (classic); 1 = evenly spaced on the wheel
    float velocityColorBoost  = 0.0f;
    float hdrIntensity        = 1.0f;
    float bloomThreshold      = 0.85f;
    float bloomStrength       = 0.45f;
    float bokehStrength       = 0.0f;
    float focalDepth          = 0.0f;
    float cameraOrbitSpeed    = 0.0f;
    float sceneRockDegrees    = 0.0f;    // slow rocking of the whole pattern about the centre, against OLED burn-in
    float sceneDriftFraction  = 0.0f;    // slow wander of the pattern's centre, as a fraction of worldRadius
    float keplerBreath        = 0.0f;    // Choreography: the orbit's size dips by this fraction and back; tempo follows Kepler's third law
    float trailDecayRate      = 0.0f;    // per-second fade of the persistent scene; 0 = cleared every frame (no trails)

    // 6. System Audio Reactivity Mapping
    float audioBloomResponse   = 0.5f;   // bass: swells the emitter's shape and the smoke's drift (not the bloom pass)
    float audioShimmerResponse = 0.5f;   // treble: stirs the curl turbulence
    /* Beats, in light. Both 0 = off, as every preset was before 2026-12-15.
     * audioBeatGlow:  smoke born on a beat is brighter by up to this fraction and keeps
     *                 it for life, so a beat travels through the pattern as a brighter
     *                 band and fades with the smoke rather than flashing the screen.
     * audioBeatBloom: the bloom swells by up to this fraction with the beat and settles
     *                 with it. The beat is the analyser's beatPulse, 0 to 1. */
    float audioBeatGlow        = 0.0f;
    float audioBeatBloom       = 0.0f;
    float audioBeatPulse       = 0.0f;   // pulsing presets: a beat makes every bell contract (0 to 1)
    float audioBeatDischarge   = 0.0f;   // arcing presets: during a beat the kicks are (1 + this) times stronger

    // 7. The options panel (FlurryModernTuning.h)
    float timeScale            = 1.0f;   // Speed: scales the preset's clock; trails still fade in real time

    /* 8. Eclipse, in the composite: light brighter than eclipseLo turns toward shadow,
     * black by eclipseHi, measured on the brightest channel after the bloom is added,
     * so the bloom glows on around the shadows as a corona. Both 0 = off. From Luke's
     * 12/14 accident (note 5969f1db), when a NaN blacked out Mandala's densest cores. */
    float eclipseLo            = 0.0f;
    float eclipseHi            = 0.0f;

    // Compact Flags & Enums
    EmitterLayout layout      = EmitterLayout::ClassicStar;
    bool  useModernPipeline   = false;   // Master gate: false = 100% classic 2002 path
    bool  useSplineEmission   = false;   // true = Catmull-Rom curve; false = classic lerp
    bool  mirrorAlternateAxes = false;   // true = kaleidoscope reflection on odd instances
    bool  photonRing          = false;   // Ring: stream 0 becomes the photon ring, 1.5 horizons out in the screen's plane
    ModernColorSource colorSource = ModernColorSource::AgeGradient;
};
