#pragma once
#include "FlurryPresetConfig.h"

namespace FlurryModern {

enum class ModernPresetId : uint8_t {
    Lotus = 0,
    EventHorizon,
    Aurora,
    Mandala,
    Abyss,
    Tesla,
    Choreography,  // cousin preset (C12.14.2026b): the figure-eight three-body orbit
    Eclipse,       // from Luke's 12/14 accident (note 5969f1db), C12.15.2026a
    Holiday,       // listed Dec 1 through Jan 1: the season look (FlurryHoliday.h)
    HolidayFireworks  // Holiday on Dec 31 and Jan 1; run only, never listed or saved
};

inline FlurryPresetConfig MakeLotusPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Lotus";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 9;       // three lotuses at a time, three whorls of petals each
    cfg.maxSmokeParticles    = 6000;    // a third of the original 18000: trails now carry the length
    cfg.particleBaseSize     = 11.0f;   // fuller petals; smaller than the single Lotus's 14
    cfg.particleGrowth       = 3.0f;    // smoke widens to 3x over its life, thinning as it spreads
    cfg.particleSoftness     = 1.0f;    // soft glow rather than a firm disc
    cfg.particleAspect       = 2.35f;
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::PolarRose;
    cfg.symmetryAxes         = 1;       // each lotus is its own rose; copies about the screen centre would scatter the pond
    cfg.mirrorAlternateAxes  = false;
    cfg.exclusionRadius      = 0.0f;

    cfg.streamSpeed          = 0.90f;
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 1.15f;
    cfg.buoyancyY            = 0.0f;
    cfg.curlStrength         = 18.0f;
    cfg.curlFrequency        = 0.0035f;
    cfg.curlEvolutionSpeed   = 0.22f;
    cfg.smokeLifetime        = 2.4f;

    cfg.rosePetalsK          = 2.5f;
    cfg.bloomPulseSpeed      = 0.42f;
    cfg.bloomPulseAmplitude  = 0.12f;   // gentle: each bloom already opens and closes
    /* A pond in time-lapse: lotuses bloom one after another along a Vogel sunflower
     * spiral, so they, and the light they leave, cover the pond evenly. See UpdatePondBloom. */
    cfg.pondBlooms           = 3;
    cfg.pondBloomSeconds     = 36.0f;   // a new lotus opens every 12 s
    cfg.pondFlowerRadius     = 0.35f;

    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 4.5f;    // classic tie-dye (Luke, 2026-12-17: every modern preset cycles vivid colour; was 20)
    cfg.ageGradient[0]       = { 0.00f, 1.00f, 0.95f, 0.78f, 0.95f };
    cfg.ageGradient[1]       = { 0.28f, 1.00f, 0.68f, 0.22f, 0.85f };
    cfg.ageGradient[2]       = { 0.65f, 0.92f, 0.14f, 0.58f, 0.65f };
    cfg.ageGradient[3]       = { 1.00f, 0.28f, 0.04f, 0.48f, 0.00f };

    cfg.velocityColorBoost   = 0.0025f;
    cfg.hdrIntensity         = 0.20f;   // tuned by render: heads ~2.2 into EDR headroom (no six-fold copies now)
    cfg.trailDecayRate       = 1.5f;    // trail time constant ~0.67 s
    cfg.bloomThreshold       = 0.80f;
    cfg.bloomStrength        = 0.55f;
    cfg.bokehStrength        = 0.0022f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.12f;

    cfg.audioBloomResponse   = 0.65f;
    cfg.audioShimmerResponse = 0.50f;
    /* Beats in light (2026-12-15, starting values). Lotus's motion hides most of its
     * sound response, so a beat also leaves a brighter whorl rising out of the bloom,
     * with a soft swell of glow. Kept low: the pond should stay ethereal. */
    cfg.audioBeatGlow        = 0.60f;
    cfg.audioBeatBloom       = 0.20f;
    return cfg;
}

/* Mandala: a 4-stream classic Flurry orbit mirrored and rotated across 8 axes.
 * Per the original spec, jewel tones with crisp smaller sprites so the geometric
 * intersections stay legible instead of blowing out to white. The chaos comes
 * from the 2002 orbit underneath; the symmetry is applied per instance in the
 * vertex shader, so 8 axes cost 8 draw instances and no extra CPU work.
 * rosePetalsK, bloomPulseSpeed and bloomPulseAmplitude are inert for
 * ClassicStar and stay at their struct defaults. */
inline FlurryPresetConfig MakeMandalaPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Mandala";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 4;
    cfg.maxSmokeParticles    = 6000;    // same pool as Lotus, so the same 36k-vertex repack
    cfg.particleBaseSize     = 8.5f;    // smaller than Lotus's 14.0 for legible intersections
    cfg.particleGrowth       = 3.0f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 1.35f;   // near-round, not Lotus's 2.35 ribbon
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::ClassicStar;
    cfg.symmetryAxes         = 8;
    cfg.mirrorAlternateAxes  = true;
    cfg.exclusionRadius      = 0.0f;

    cfg.streamSpeed          = 0.85f;   // time multiplier on the classic orbit, 1.0 = original rate
    cfg.starGravity          = 0.0f;    // not read by the modern path
    cfg.fluidDrag            = 0.90f;
    cfg.buoyancyY            = 0.0f;
    cfg.curlStrength         = 6.0f;    // low: the orbit supplies the chaos, curl would muddy the geometry
    cfg.curlFrequency        = 0.0030f;
    cfg.curlEvolutionSpeed   = 0.18f;
    cfg.smokeLifetime        = 2.6f;    // up from 1.8 so each comet stroke sweeps further

    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 4.5f;    // classic tie-dye
    cfg.ageGradient[0]       = { 0.00f, 0.10f, 0.34f, 0.95f, 0.92f }; // sapphire
    cfg.ageGradient[1]       = { 0.34f, 1.00f, 0.66f, 0.14f, 0.82f }; // amber
    cfg.ageGradient[2]       = { 0.68f, 0.86f, 0.08f, 0.22f, 0.62f }; // ruby
    cfg.ageGradient[3]       = { 1.00f, 0.24f, 0.02f, 0.16f, 0.00f }; // fade out

    cfg.velocityColorBoost   = 0.0012f;
    cfg.hdrIntensity         = 0.224f;  // tuned by render: median lit pixel ~0.3, heads ~6 into EDR headroom
    cfg.trailDecayRate       = 1.5f;    // trail time constant ~0.67 s
    cfg.bloomThreshold       = 0.88f;
    cfg.bloomStrength        = 0.38f;
    cfg.bokehStrength        = 0.0010f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.05f;   // nearly frontal; a mandala should not drift much

    cfg.audioBloomResponse   = 0.45f;
    cfg.audioShimmerResponse = 0.35f;
    return cfg;
}

/* Choreography: a cousin preset by C12.14.2026b (2026-12-14), from Luke's invitation
 * to design something mathematically unexpected and beautiful. Three comets ride
 * the figure-eight solution of the three-body problem, a third of a period apart,
 * brightest where they slingshot through the crossing. Their hues sit a third of
 * the colour wheel apart, because the classic colour engine is itself a three-phase
 * choreography: R, G and B chase one another a third of a cycle apart (Spark.cpp).
 * Design notes and render-tuning history: note 72cba48d in the cousin note store. */
inline FlurryPresetConfig MakeChoreographyPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Choreography";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 3;       // the three bodies
    cfg.maxSmokeParticles    = 6000;
    cfg.particleBaseSize     = 9.0f;
    cfg.particleGrowth       = 3.0f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 1.6f;
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::Choreography;
    cfg.symmetryAxes         = 1;       // one curve: symmetry copies would break the mathematics
    cfg.mirrorAlternateAxes  = false;
    cfg.exclusionRadius      = 0.0f;

    cfg.streamSpeed          = 1.0f;    // one period every 9 s
    cfg.emitterMomentumInherit = 0.12f; // smoke keeps a little of each body's momentum, so it stays on the curve
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 0.90f;
    cfg.buoyancyY            = 0.0f;
    cfg.curlStrength         = 3.0f;    // a breath of feathering; the orbit is the subject
    cfg.curlFrequency        = 0.0030f;
    cfg.curlEvolutionSpeed   = 0.18f;
    cfg.smokeLifetime        = 1.4f;    // short tails: three distinct comets, not a lit curve

    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 12.0f;   // the triad turns slowly
    cfg.hueStreamSpread      = 1.0f;    // the bodies sit 120 degrees apart on the wheel
    // Comet profile: under ClassicHueCycle only level and alpha matter, so grey stops.
    cfg.ageGradient[0]       = { 0.00f, 1.00f, 1.00f, 1.00f, 1.00f }; // bright nucleus
    cfg.ageGradient[1]       = { 0.12f, 0.60f, 0.60f, 0.60f, 0.80f };
    cfg.ageGradient[2]       = { 0.45f, 0.28f, 0.28f, 0.28f, 0.45f };
    cfg.ageGradient[3]       = { 1.00f, 0.08f, 0.08f, 0.08f, 0.00f }; // fade out

    cfg.velocityColorBoost   = 0.005f;  // brighter through the crossing; px/s, tuned for a 1964-px-tall display
    cfg.hdrIntensity         = 0.20f;
    cfg.trailDecayRate       = 1.8f;
    cfg.bloomThreshold       = 0.88f;
    cfg.bloomStrength        = 0.38f;
    cfg.bokehStrength        = 0.0010f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.0f;    // a planar orbit, seen face on
    // The dance stays exact; the performance moves. That is also what keeps an OLED
    // pixel from retracing one bright curve forever (see note 72cba48d).
    cfg.keplerBreath         = 0.15f;   // the orbit tightens to 85% and quickens, per Kepler's third law
    cfg.sceneRockDegrees     = 20.0f;   // a revolving stage
    cfg.sceneDriftFraction   = 0.08f;   // a wandering stage, which also moves the crossing, the hottest spot

    cfg.audioBloomResponse   = 0.45f;   // bass gently breathes the orbit
    cfg.audioShimmerResponse = 0.35f;
    /* Beats in light (2026-12-15, starting values): each beat sends a brighter pulse
     * down the comets' tails, and the glow swells with it. Mandala has neither; its
     * eight mirrored copies already make its motion response strongly visible. */
    cfg.audioBeatGlow        = 0.90f;
    cfg.audioBeatBloom       = 0.25f;
    return cfg;
}

/* Aurora (C12.15.2026a, 2026-12-15), from the proposal's "wide lower-screen wave with
 * upward buoyancy", in the spirit Luke asked for: the original Flurry's smoke, more
 * fantastical. Curtains of light low across the sky. Six streams sweep a folding
 * curtain (HorizontalWave); the smoke rises off it, so a particle's age is its height,
 * and the age gradient paints an aurora's own layering: oxygen green at the base, teal,
 * then violet and red-violet at the top, where it fades. Tall strokes along the rise,
 * a slow sway from broad curl, and a gentle wander against burn-in. A beat brightens
 * the curtain, like a substorm. Starting values, to tune by eye. */
inline FlurryPresetConfig MakeAuroraPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Aurora";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 6;
    cfg.maxSmokeParticles    = 6000;
    cfg.particleBaseSize     = 7.0f;
    cfg.particleGrowth       = 2.2f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 3.2f;    // tall strokes, stretched along the rise
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::HorizontalWave;
    cfg.symmetryAxes         = 1;
    cfg.mirrorAlternateAxes  = false;
    cfg.exclusionRadius      = 0.0f;

    cfg.streamSpeed          = 0.26f;   // one sweep there and back every 24 s (Luke: 25% slower than the first 0.35)
    cfg.emitterMomentumInherit = 0.06f; // smoke keeps a little of the sweep, then rises
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 0.60f;
    cfg.buoyancyY            = 165.0f;  // rises about 0.9 worldRadius over its life
    cfg.curlStrength         = 5.0f;    // a slow sway
    cfg.curlFrequency        = 0.0020f;
    cfg.curlEvolutionSpeed   = 0.15f;
    cfg.smokeLifetime        = 3.0f;

    cfg.waveBaseline         = -0.34f;  // the middle of the curtain's travel
    cfg.waveAmplitude        = 0.14f;
    cfg.waveHalfWidth        = 1.55f;
    /* Luke, 2026-12-15: the streams should move slowly about the screen, not sit on
     * one row. The curtain travels from near the bottom (-0.60) to just below the
     * centre (-0.08) and back every 83 s, and each stream wanders 0.10 above and below
     * it on its own period, so the ribbons part and rejoin. */
    cfg.waveDrift            = 0.26f;
    cfg.waveStreamWander     = 0.10f;

    /* Colour (Luke, 2026-12-17): every modern preset cycles through vivid colour, as the
     * classic presets do. Each ribbon sits at its own point on the wheel, and the wheel
     * turns slowly, at classic cyclic's pace. The gradient below now sets only brightness
     * and fade (its brightest channel, EvalCycledColor), so the curtain keeps its shape. */
    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 20.0f;
    cfg.hueStreamSpread      = 1.0f;
    cfg.ageGradient[0]       = { 0.00f, 0.20f, 1.00f, 0.45f, 0.75f }; // oxygen green
    cfg.ageGradient[1]       = { 0.35f, 0.08f, 0.90f, 0.70f, 0.80f }; // teal
    cfg.ageGradient[2]       = { 0.70f, 0.55f, 0.22f, 1.00f, 0.55f }; // violet
    cfg.ageGradient[3]       = { 1.00f, 0.60f, 0.08f, 0.45f, 0.00f }; // red-violet, fading

    cfg.velocityColorBoost   = 0.0f;
    cfg.hdrIntensity         = 0.20f;
    cfg.trailDecayRate       = 1.2f;    // longer trails than the others: a smoother curtain
    cfg.bloomThreshold       = 0.82f;
    cfg.bloomStrength        = 0.50f;
    cfg.bokehStrength        = 0.0008f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.0f;
    cfg.sceneRockDegrees     = 3.0f;    // against burn-in: the curtain tilts a little
    cfg.sceneDriftFraction   = 0.04f;   // and wanders a little (most of the motion is waveDrift's)

    cfg.audioBloomResponse   = 0.40f;   // bass deepens the folds
    cfg.audioShimmerResponse = 0.40f;   // treble stirs the sway
    cfg.audioBeatGlow        = 0.50f;   // a beat brightens the curtain
    cfg.audioBeatBloom       = 0.20f;
    return cfg;
}

/* Abyss (C12.15.2026a, 2026-12-15), from the proposal's inverted wave with a velocity
 * pulse: a deep sea of luminous jellyfish. Five bells drift slowly on the curtain
 * layout, high on the screen and wandering widely, each pulsing on a rhythm of its own.
 * A contraction sheds a ring of smoke from the bell's rim; the smoke sinks slowly
 * through heavy drag and trails beneath it like tentacles, cyan-white at the rim, then
 * blue, then indigo as it fades. Contractions flash brighter, because faster smoke is
 * brighter; a bell lifts a little as it contracts; and a beat makes every bell pulse
 * at once. Starting values, to tune by eye. */
inline FlurryPresetConfig MakeAbyssPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Abyss";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 5;       // five bells
    cfg.maxSmokeParticles    = 6000;
    cfg.particleBaseSize     = 6.0f;
    cfg.particleGrowth       = 2.6f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 1.8f;    // strands, stretched along their drift
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::HorizontalWave;
    cfg.symmetryAxes         = 1;
    cfg.mirrorAlternateAxes  = false;
    cfg.exclusionRadius      = 0.0f;

    cfg.streamSpeed          = 0.10f;   // the bells drift slowly across, about a minute each way
    cfg.emitterMomentumInherit = 0.15f; // the shed smoke carries a little of the bell's drift
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 1.40f;   // heavy water
    cfg.buoyancyY            = -70.0f;  // sinking: tentacles hang about 0.33 worldRadius below the bell
    cfg.curlStrength         = 4.0f;    // slow currents
    cfg.curlFrequency        = 0.0025f;
    cfg.curlEvolutionSpeed   = 0.10f;
    cfg.smokeLifetime        = 4.0f;

    cfg.waveBaseline         = 0.30f;   // the upper half of the screen
    cfg.waveAmplitude        = 0.06f;   // a gentle undulation, not a curtain's folds
    cfg.waveHalfWidth        = 1.40f;
    cfg.waveDrift            = 0.22f;   // the shoal rises and sinks over 83 s
    cfg.waveStreamWander     = 0.18f;   // and each bell wanders widely on its own
    cfg.pulsePeriod          = 3.2f;
    cfg.pulseSpread          = 0.22f;   // a contraction's ring spreads to about 0.4 worldRadius across

    /* Colour (Luke, 2026-12-17): each bell its own colour, the wheel turning slowly at
     * classic cyclic's pace. The gradient sets only brightness and fade now. */
    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 20.0f;
    cfg.hueStreamSpread      = 1.0f;
    cfg.ageGradient[0]       = { 0.00f, 0.55f, 1.00f, 1.00f, 0.90f }; // cyan-white at the rim
    cfg.ageGradient[1]       = { 0.25f, 0.10f, 0.75f, 1.00f, 0.80f }; // cyan
    cfg.ageGradient[2]       = { 0.60f, 0.10f, 0.25f, 0.85f, 0.50f }; // deep blue
    cfg.ageGradient[3]       = { 1.00f, 0.25f, 0.10f, 0.55f, 0.00f }; // indigo, fading

    cfg.velocityColorBoost   = 0.0015f; // contractions flash: faster smoke is brighter
    cfg.hdrIntensity         = 0.22f;
    cfg.trailDecayRate       = 1.0f;    // long trails: tentacles
    cfg.bloomThreshold       = 0.80f;
    cfg.bloomStrength        = 0.55f;
    cfg.bokehStrength        = 0.0012f; // a little depth of field in the water
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.03f;
    cfg.sceneRockDegrees     = 2.0f;
    cfg.sceneDriftFraction   = 0.04f;

    cfg.audioBloomResponse   = 0.30f;
    cfg.audioShimmerResponse = 0.30f;
    cfg.audioBeatGlow        = 0.60f;   // a beat lights the shed ring
    cfg.audioBeatBloom       = 0.25f;
    cfg.audioBeatPulse       = 0.80f;   // and makes every bell contract
    return cfg;
}

/* Event Horizon (C12.15.2026a, 2026-12-15), from the proposal's "accretion disk with
 * central dark exclusion zone": a black hole and its disk, after Interstellar's
 * Gargantua. Eight streams orbit at Kepler's speeds, inner ones fastest, under real
 * 1/r^2 gravity a little stronger than holds them, so the smoke they shed spirals
 * inward and is swallowed at the horizon. Light dims as it nears the edge; the far side
 * of the disk is hidden behind the shadow while the near side crosses in front; the
 * side swinging toward the viewer glows brighter (Doppler beaming); and a thin photon
 * ring circles just outside the horizon. The disk precesses and its orbits breathe, so
 * nothing on the screen stays lit for long, and the shadow itself is black. White-gold
 * at birth, through orange to deep red; faster smoke is brighter, so the inner disk
 * runs hottest. Starting values, to tune by eye. */
inline FlurryPresetConfig MakeEventHorizonPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Event Horizon";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 9;       // the photon ring and eight disk orbits
    cfg.maxSmokeParticles    = 7000;
    cfg.particleBaseSize     = 6.0f;
    cfg.particleGrowth       = 2.0f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 2.2f;    // streaks along the orbit
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::Ring;
    cfg.symmetryAxes         = 1;
    cfg.mirrorAlternateAxes  = false;
    cfg.exclusionRadius      = 0.14f;   // the horizon
    cfg.photonRing           = true;
    cfg.diskTilt             = 72.0f;   // steep, nearly edge-on, as Gargantua is seen
    cfg.diskOuterRadius      = 0.95f;
    cfg.dopplerBeaming       = 0.55f;

    cfg.streamSpeed          = 0.55f;   // angular speed at worldRadius; 3.3 rad/s at the inner edge
    cfg.emitterMomentumInherit = 1.0f;  // smoke leaves on its stream's orbit
    cfg.starGravity          = 1.08f;   // a little more than holds the orbits: the smoke spirals in
    cfg.fluidDrag            = 0.15f;
    cfg.buoyancyY            = 0.0f;
    cfg.curlStrength         = 2.0f;    // a little turbulence in the disk
    cfg.curlFrequency        = 0.0040f;
    cfg.curlEvolutionSpeed   = 0.20f;
    cfg.smokeLifetime        = 3.0f;

    /* Colour (Luke, 2026-12-17: no need to be realistic): the photon ring and each orbit
     * sit at their own points on the wheel, turning at tie-dye pace, so the disk is a
     * spinning rainbow. The gradient sets only brightness and fade now; the inner disk
     * still runs brightest, and Doppler beaming still brightens the near side. */
    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 4.5f;
    cfg.hueStreamSpread      = 1.0f;
    cfg.ageGradient[0]       = { 0.00f, 1.00f, 0.85f, 0.55f, 0.90f }; // white-gold
    cfg.ageGradient[1]       = { 0.30f, 1.00f, 0.55f, 0.18f, 0.80f }; // orange
    cfg.ageGradient[2]       = { 0.70f, 0.75f, 0.18f, 0.06f, 0.50f }; // deep red
    cfg.ageGradient[3]       = { 1.00f, 0.35f, 0.05f, 0.02f, 0.00f }; // fading

    cfg.velocityColorBoost   = 0.0010f; // the fast inner disk runs hottest
    cfg.hdrIntensity         = 0.20f;
    cfg.trailDecayRate       = 1.4f;
    cfg.bloomThreshold       = 0.80f;
    cfg.bloomStrength        = 0.60f;
    cfg.bokehStrength        = 0.0008f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.0f;    // the disk precesses itself (EvalEmitterPosition, Ring)
    cfg.sceneRockDegrees     = 0.0f;    // the shadow stays centred: gravity pulls toward the origin
    cfg.sceneDriftFraction   = 0.0f;

    cfg.audioBloomResponse   = 0.30f;
    cfg.audioShimmerResponse = 0.30f;
    cfg.audioBeatGlow        = 0.50f;   // a beat flares the disk
    cfg.audioBeatBloom       = 0.25f;
    return cfg;
}

/* Eclipse (C12.15.2026a, 2026-12-16), from Luke's 12/14 accident (note 5969f1db): a
 * NaN in the composite blacked out Mandala's densest cores while their rims kept their
 * colour and the bloom spread a coloured glow around them. "Looks pretty cool... might
 * be worth hanging on to for something, but not 'Flurry'." So it is its own preset,
 * done deliberately: the composite turns light brighter than eclipseLo toward shadow,
 * black by eclipseHi, after the bloom is added, so each dense core becomes a dark disc
 * ringed by its own corona. Built on Mandala, whose cores run tens of times over 1.0,
 * so the threshold falls inside each shape rather than at its edge: six axes instead
 * of eight, a calmer orbit, slower colour, and a wider, stronger bloom for the corona,
 * which flares on the beat. Derived from MakeMandalaPreset, so it follows Mandala's
 * motion if that is retuned. Starting values, to tune by eye. */
inline FlurryPresetConfig MakeEclipsePreset() {
    FlurryPresetConfig cfg = MakeMandalaPreset();
    cfg.name                 = "Eclipse";
    cfg.symmetryAxes         = 6;
    cfg.streamSpeed         *= 0.80f;   // a calmer orbit
    cfg.hueCycleSeconds     *= 1.60f;   // slower colour
    cfg.eclipseLo            = 5.0f;    // the recipe's starting values: the accident's hard edge was near 7.5
    cfg.eclipseHi            = 9.0f;
    cfg.bloomStrength       *= 1.60f;   // the corona
    cfg.bloomThreshold      *= 0.80f;   // and wider
    cfg.audioBeatGlow        = 0.0f;    // a brighter core would only eclipse further
    cfg.audioBeatBloom       = 0.35f;   // the corona flares on the beat
    return cfg;
}

/* Tesla (C12.15.2026a, 2026-12-16), from the proposal's "ClassicStar plus a directional
 * jitter term": the original Flurry's five streams on the classic 2002 orbit, without
 * Mandala's mirrors, drawn as thin crisp filaments that crackle like electric arcs.
 * The jitter is arcs rather than noise: arcRate times a second, all at once, the smoke
 * is kicked sideways across its own motion, in patches that all jump the same way, so
 * stretches of trail kink together into jagged, lightning-like zigzags (UpdateDualPath).
 * Heavy drag stops each kick short, which keeps the kinks sharp; kicked smoke moves
 * faster and so flashes brighter. Blue-white through electric blue to violet, fading
 * fast. A beat is a discharge: the kicks strengthen and the glow flares. Starting
 * values, to tune by eye. */
inline FlurryPresetConfig MakeTeslaPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Tesla";
    cfg.useModernPipeline    = true;

    cfg.numStreams           = 5;       // the original Flurry's five
    cfg.maxSmokeParticles    = 6000;
    cfg.particleBaseSize     = 4.5f;    // thin filaments
    cfg.particleGrowth       = 1.6f;
    cfg.particleSoftness     = 0.7f;    // crisper than the others' soft glow
    cfg.particleAspect       = 3.2f;    // long streaks, so a kink reads as a corner
    cfg.useSplineEmission    = true;

    cfg.layout               = EmitterLayout::ClassicStar;
    cfg.symmetryAxes         = 1;
    cfg.mirrorAlternateAxes  = false;
    cfg.exclusionRadius      = 0.0f;

    cfg.streamSpeed          = 1.0f;    // the classic orbit at its original rate
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 2.2f;    // stops each kick short: sharp kinks, not a scatter
    cfg.buoyancyY            = 0.0f;
    cfg.curlStrength         = 1.5f;    // hardly any: arcs, not smoke
    cfg.curlFrequency        = 0.0030f;
    cfg.curlEvolutionSpeed   = 0.20f;
    cfg.smokeLifetime        = 1.6f;    // crisp, quickly gone

    cfg.arcRate              = 12.0f;   // kicks per second
    cfg.arcKick              = 0.08f;   // each throws the smoke about 0.03 worldRadius before the drag stops it
    cfg.arcCell              = 0.12f;

    /* Colour (Luke, 2026-12-17): the five streams share one hue, as the original Flurry's
     * do, cycling at classic rainbow's quick pace to suit the crackle. The gradient sets
     * only brightness and fade now. */
    cfg.colorSource          = ModernColorSource::ClassicHueCycle;
    cfg.hueCycleSeconds      = 1.5f;
    cfg.ageGradient[0]       = { 0.00f, 0.85f, 0.92f, 1.00f, 1.00f }; // blue-white
    cfg.ageGradient[1]       = { 0.25f, 0.45f, 0.70f, 1.00f, 0.85f }; // electric blue
    cfg.ageGradient[2]       = { 0.60f, 0.55f, 0.30f, 1.00f, 0.55f }; // violet
    cfg.ageGradient[3]       = { 1.00f, 0.35f, 0.10f, 0.70f, 0.00f }; // fading

    cfg.velocityColorBoost   = 0.0030f; // kicked smoke flashes
    cfg.hdrIntensity         = 0.22f;
    cfg.trailDecayRate       = 2.2f;    // short trails, so the arcs flicker rather than smear
    cfg.bloomThreshold       = 0.75f;
    cfg.bloomStrength        = 0.55f;
    cfg.bokehStrength        = 0.0008f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.04f;
    cfg.sceneRockDegrees     = 6.0f;    // against burn-in, with the orbit's own wandering
    cfg.sceneDriftFraction   = 0.06f;

    cfg.audioBloomResponse   = 0.40f;
    cfg.audioShimmerResponse = 0.40f;
    cfg.audioBeatGlow        = 0.70f;   // a discharge flashes
    cfg.audioBeatBloom       = 0.35f;
    cfg.audioBeatDischarge   = 2.5f;    // and throws the arcs 3.5 times as far
    return cfg;
}

/* Holiday's season look (C12.17.2026b, 2026-12-17): Luke's choice, snow and string lights
 * together. Three strands of twenty-four bulbs swag across the upper sky, and a fourth
 * across the lower third (Luke, 2026-12-24: the bottom of every screen looked empty),
 * swinging slowly and further on bass, in the colours of a classic 1960s filament strand (red, green, blue,
 * orange, warm white; Luke), each drifting slowly within its family, and twinkling on its own rhythm, while snow falls through and in front of them with depth:
 * near flakes larger, faster and softly out of focus, far ones small and crisp. Bloom
 * gives every bulb its halo. A beat makes the halos swell, and the flakes born on it
 * glint for the rest of their fall. The layout's workings: StepSnowAndLights
 * (FlurryModernEmitters.h). Starting values, to tune by eye.
 * On Dec 31 and Jan 1 the fireworks replace it completely (Luke: the surprise of a
 * familiar screen saver becoming something else).
 * The sky is an advent calendar (Luke): a twinkling starfield, one bright advent star more
 * each day from Dec 1, and on Dec 25 a comet, the brightest thing in the sky, its tails
 * shedding grains; all of it sways slowly about a pole above the screen. The run key
 * carries the day ("modern_holiday@12", FlurryHoliday.h); a key without one, as the tests
 * and the render tool use, shows the whole sky, comet and all. */
inline FlurryPresetConfig MakeHolidayPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Holiday";
    cfg.useModernPipeline    = true;

    cfg.layout               = EmitterLayout::SnowAndLights;
    cfg.numStreams           = 96;      // the bulbs: four strands of twenty-four, close enough that each swag reads
    cfg.lightStrands         = 4;       // three across the upper sky, one across the lower third
    cfg.lightSway            = 0.05f;
    /* The bulbs and their wire, and room for every flake on screen: Event Horizon's 7000, and
     * 168 more for the fourth strand's 24 bulbs and their wire (7 particles a bulb), so the
     * snow keeps exactly the room it had. */
    cfg.maxSmokeParticles    = 7168;
    cfg.particleBaseSize     = 3.4f;    // a flake's radius at middle depth; a bulb is 4 times this
    cfg.particleGrowth       = 1.0f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 1.0f;
    cfg.symmetryAxes         = 1;
    cfg.mirrorAlternateAxes  = false;

    cfg.streamSpeed          = 1.0f;    // unused by this layout's colours (kBulbFamilies)
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 0.80f;
    cfg.buoyancyY            = -36.0f;  // with the drag, a fall of 1 settles to 0.09 worldRadius a second
    cfg.curlStrength         = 20.0f;   // the flakes' flutter (render, 12/17: 28 herded them into lanes)
    cfg.curlFrequency        = 0.0022f;
    cfg.curlEvolutionSpeed   = 0.35f;   // the field changes before flakes can gather along it
    cfg.smokeLifetime        = 16.0f;   // nominal: each flake lives until it has fallen past the bottom
    cfg.snowPerSecond        = 60.0f;
    cfg.adventDay            = 25;      // the whole sky unless the run key carries a day (RunKeyAdventDay)

    cfg.colorSource          = ModernColorSource::ClassicHueCycle;   // a particle's colour is its own hue times the gradient's level
    cfg.hueCycleSeconds      = 20.0f;   // unused: the bulbs drift within their own families
    cfg.hueStreamSpread      = 1.0f;    // unused, as above
    // Flat, then a short fade from stop 2: flakes keep their light until they are off the
    // screen, and a bulb's twinkle is its place on the fade.
    cfg.ageGradient[0]       = { 0.00f, 1.00f, 1.00f, 1.00f, 1.00f };
    cfg.ageGradient[1]       = { 0.50f, 1.00f, 1.00f, 1.00f, 1.00f };
    cfg.ageGradient[2]       = { 0.97f, 1.00f, 1.00f, 1.00f, 1.00f };
    cfg.ageGradient[3]       = { 1.00f, 0.00f, 0.00f, 0.00f, 0.00f };

    cfg.velocityColorBoost   = 0.0f;
    cfg.hdrIntensity         = 2.6f;    // a bulb's core; a flake is about an eighth of it
    cfg.trailDecayRate       = 0.0f;    // none: a trail drew every flake as a streak of rain (render, 12/17)
    cfg.bloomThreshold       = 0.70f;
    cfg.bloomStrength        = 1.00f;   // the halos
    cfg.bokehStrength        = 0.0020f; // near flakes soften
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.0f;
    cfg.sceneRockDegrees     = 0.0f;
    cfg.sceneDriftFraction   = 0.03f;

    cfg.audioBloomResponse   = 0.60f;   // bass swings the strands
    cfg.audioShimmerResponse = 0.50f;   // treble stirs the flurry
    cfg.audioBeatGlow        = 0.60f;   // flakes born on a beat glint
    cfg.audioBeatBloom       = 0.35f;   // and the halos swell
    return cfg;
}

/* Holiday's fireworks, Dec 31 and Jan 1 (C12.17.2026b, 2026-12-17): they replace the season
 * look completely. Rockets climb from below the screen trailing gold sparks and burst into
 * peonies, two-colour peonies, rings and gold willows, each with a white flash; the long
 * trail draws every star's streak, and the bloom their glow. Every three minutes a
 * twelve-second finale; a beat launches an extra shell. The layout's workings:
 * StepFireworks (FlurryModernEmitters.h). Starting values, to tune by eye. */
inline FlurryPresetConfig MakeHolidayFireworksPreset() {
    FlurryPresetConfig cfg{};
    cfg.name                 = "Holiday";
    cfg.useModernPipeline    = true;

    cfg.layout               = EmitterLayout::Fireworks;
    cfg.numStreams           = 8;       // the rocket slots (ModernEmitterSystem::kMaxRockets)
    cfg.maxSmokeParticles    = 5000;    // a finale's stars and sparks, for as long as a willow lives
    cfg.particleBaseSize     = 2.4f;    // kFireworksBaseSize: the panel's Size scales the bursts from here
    cfg.particleGrowth       = 1.0f;
    cfg.particleSoftness     = 1.0f;
    cfg.particleAspect       = 1.0f;
    cfg.symmetryAxes         = 1;
    cfg.mirrorAlternateAxes  = false;

    cfg.streamSpeed          = 1.0f;
    cfg.starGravity          = 0.0f;
    cfg.fluidDrag            = 1.10f;   // the stars brake
    cfg.buoyancyY            = -60.0f;  // and fall, each by its own fall
    cfg.curlStrength         = 4.0f;    // a breath of air
    cfg.curlFrequency        = 0.0020f;
    cfg.curlEvolutionSpeed   = 0.20f;
    cfg.smokeLifetime        = 2.5f;    // nominal: every star, spark and flash carries its own life
    cfg.densityScale         = 1.0f;    // the panel's Density: the launch rate

    cfg.colorSource          = ModernColorSource::ClassicHueCycle;   // each star's own colour times the gradient's level
    cfg.hueCycleSeconds      = 20.0f;   // unused: a shell's colours are its own
    cfg.hueStreamSpread      = 1.0f;
    // Full, then easing to an ember, then out.
    cfg.ageGradient[0]       = { 0.00f, 1.00f, 1.00f, 1.00f, 1.00f };
    cfg.ageGradient[1]       = { 0.12f, 1.00f, 1.00f, 1.00f, 1.00f };
    cfg.ageGradient[2]       = { 0.55f, 0.60f, 0.60f, 0.60f, 0.80f };
    cfg.ageGradient[3]       = { 1.00f, 0.00f, 0.00f, 0.00f, 0.00f };

    cfg.velocityColorBoost   = 0.0f;
    cfg.hdrIntensity         = 2.8f;    // 2.2 left the blues dim (render, 12/17)
    cfg.trailDecayRate       = 2.2f;    // long: the trail draws each star's streak
    cfg.bloomThreshold       = 0.55f;
    cfg.bloomStrength        = 1.00f;
    cfg.bokehStrength        = 0.0006f;
    cfg.focalDepth           = 0.0f;
    cfg.cameraOrbitSpeed     = 0.0f;
    cfg.sceneRockDegrees     = 0.0f;
    cfg.sceneDriftFraction   = 0.0f;    // nothing stays put: every burst lands somewhere new

    cfg.audioBloomResponse   = 0.0f;
    cfg.audioShimmerResponse = 0.30f;
    cfg.audioBeatGlow        = 0.60f;   // stars born on a beat glint (and a beat launches a shell)
    cfg.audioBeatBloom       = 0.40f;
    return cfg;
}

inline FlurryPresetConfig GetModernPresetConfig(ModernPresetId id) {
    switch (id) {
        case ModernPresetId::Mandala:
            return MakeMandalaPreset();
        case ModernPresetId::Choreography:
            return MakeChoreographyPreset();
        case ModernPresetId::Aurora:
            return MakeAuroraPreset();
        case ModernPresetId::Abyss:
            return MakeAbyssPreset();
        case ModernPresetId::EventHorizon:
            return MakeEventHorizonPreset();
        case ModernPresetId::Eclipse:
            return MakeEclipsePreset();
        case ModernPresetId::Tesla:
            return MakeTeslaPreset();
        case ModernPresetId::Holiday:
            return MakeHolidayPreset();
        case ModernPresetId::HolidayFireworks:
            return MakeHolidayFireworksPreset();
        /* An id with no case here returns Lotus rather than failing. Every declared id
         * has a case today. Add the case with the registry entry for any new one, or
         * the new preset will silently render as Lotus. */
        case ModernPresetId::Lotus:
        default:
            return MakeLotusPreset();
    }
}

} // namespace FlurryModern
