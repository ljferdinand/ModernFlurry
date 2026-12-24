#pragma once
/* FlurryModernTuning.h: the four sliders of the options panel, for the modern presets.
 *
 * The panel's sliders were the classic Custom preset's: Streams, Thickness, Speed and
 * Brightness. For a modern preset they come alive with that preset's own parameters
 * (Luke, 2026-12-15, the "hybrid"): the last two keep their meaning everywhere, the
 * first two are the preset's own.
 *   - Slots 0 and 1, per preset: what makes that preset itself (Aurora's travel and
 *     fold depth, Abyss's pulse rhythm and tentacle length, and so on).
 *   - Slot 2, Speed: the preset's whole clock (FlurryPresetConfig::timeScale), so every
 *     motion keeps its relation to every other. Trails still fade in real time.
 *   - Slot 3, Brightness: exposure (hdrIntensity).
 * Each preset keeps its own four values; Reset returns them to the defaults below,
 * which are the preset's designed values, so the defaults change nothing at all
 * (tests/modern_tuning_check.cpp proves it, byte for byte). Both platforms' panels
 * read this one table, so their labels, ranges and formats cannot drift apart.
 */
#include "FlurryPresetRegistry.h"
#include <cmath>
#include <cstring>

namespace FlurryModern {

struct ModernTuningSlot {
    const char* label;        // shown beside the slider, without the colon
    float       minValue;
    float       maxValue;
    float       defaultValue; // the preset as designed
    float       step;         // 0 = continuous; otherwise values snap to minValue + n * step
    const char* format;       // printf format for the value shown beside the slider
};

constexpr int kModernTuningSlots = 4;

struct ModernTuningSpec {
    ModernTuningSlot slots[kModernTuningSlots];
};

struct ModernTuning {
    float values[kModernTuningSlots];
};

// Speed and Brightness, the same for every preset (the Custom preset's ranges).
#define FLURRY_TUNING_SPEED      { "Speed",      0.25f, 2.0f, 1.0f, 0.0f, "%.2fx" }
#define FLURRY_TUNING_BRIGHTNESS { "Brightness", 0.2f,  2.5f, 1.0f, 0.0f, "%.2fx" }

inline const ModernTuningSpec& GetModernTuningSpec(ModernPresetId id) {
    /* Each preset's defaults are its own designed values, exactly, so that a preset
     * at its defaults is the preset (see ApplyModernTuning). Keep them in step with
     * FlurryModernPresets.h. */
    static const ModernTuningSpec kLotus = {{
        { "Blooms",       2.0f, 5.0f,  3.0f,  1.0f, "%.0f"  },   // lotuses open at once (pondBlooms)
        { "Petal size",   0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kMandala = {{
        { "Symmetry",     4.0f, 12.0f, 8.0f,  2.0f, "%.0f"  },   // mirrored axes, even so each has its mirror
        { "Stroke size",  0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kChoreography = {{
        { "Comet length", 0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },   // the tails' lifetime
        { "Breath",       0.0f, 0.30f, 0.15f, 0.0f, "%.2f"  },   // how far the orbit tightens (keplerBreath)
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kAurora = {{
        { "Travel",       0.0f, 0.40f, 0.26f, 0.0f, "%.2f"  },   // how far the curtain roams (waveDrift)
        { "Fold depth",   0.0f, 0.30f, 0.14f, 0.0f, "%.2f"  },   // waveAmplitude
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kAbyss = {{
        { "Pulse rhythm", 1.6f, 6.0f,  3.2f,  0.0f, "%.1f s" },  // seconds per contraction (pulsePeriod)
        { "Tentacles",    0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },   // how far the shed smoke sinks
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kEventHorizon = {{
        { "Tilt",         30.0f, 85.0f, 72.0f, 0.0f, "%.0f deg" }, // the disk's tilt from face-on (diskTilt)
        { "Horizon",      0.08f, 0.22f, 0.14f, 0.0f, "%.2f"  },     // the black hole's size (exclusionRadius)
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kEclipse = {{
        { "Shadow",       0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },   // more: dimmer cores go dark too
        { "Corona",       0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },   // the glow around the shadows (bloomStrength)
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    static const ModernTuningSpec kTesla = {{
        { "Crackle",      4.0f, 24.0f, 12.0f, 0.0f, "%.0f /s" }, // arc kicks a second (arcRate)
        { "Arc reach",    0.25f, 2.5f, 1.0f,  0.0f, "%.2fx" },   // how far each kick throws the smoke (arcKick)
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    /* Holiday: one slider set for both looks, saved under modern_holiday. Density is the
     * snowfall now and the shells later; Size scales the flakes and bulbs now, the bursts
     * later. */
    static const ModernTuningSpec kHoliday = {{
        { "Density",      0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },   // densityScale
        { "Size",         0.5f, 2.0f,  1.0f,  0.0f, "%.2fx" },   // particleBaseSize
        FLURRY_TUNING_SPEED, FLURRY_TUNING_BRIGHTNESS }};
    switch (id) {
        case ModernPresetId::Mandala:      return kMandala;
        case ModernPresetId::Choreography: return kChoreography;
        case ModernPresetId::Aurora:       return kAurora;
        case ModernPresetId::Abyss:        return kAbyss;
        case ModernPresetId::EventHorizon: return kEventHorizon;
        case ModernPresetId::Eclipse:      return kEclipse;
        case ModernPresetId::Tesla:        return kTesla;
        case ModernPresetId::Holiday:
        case ModernPresetId::HolidayFireworks: return kHoliday;
        case ModernPresetId::Lotus:
        default:                           return kLotus;   // as GetModernPresetConfig falls back to Lotus
    }
}

#undef FLURRY_TUNING_SPEED
#undef FLURRY_TUNING_BRIGHTNESS

inline ModernTuning DefaultModernTuning(ModernPresetId id) {
    const ModernTuningSpec& spec = GetModernTuningSpec(id);
    ModernTuning t{};
    for (int i = 0; i < kModernTuningSlots; ++i) t.values[i] = spec.slots[i].defaultValue;
    return t;
}

// A value as the slider may hold it: clamped to the range and snapped to the step.
inline float SnapTuningValue(const ModernTuningSlot& slot, float v) {
    if (!(v == v)) v = slot.defaultValue;   // NaN, from a damaged setting
    v = (v < slot.minValue) ? slot.minValue : ((v > slot.maxValue) ? slot.maxValue : v);
    if (slot.step > 0.0f) {
        v = slot.minValue + std::round((v - slot.minValue) / slot.step) * slot.step;
        if (v > slot.maxValue) v = slot.maxValue;
    }
    return v;
}

/* The preset with the panel's four values applied. At the defaults every assignment
 * below writes the value the preset already has, and every multiplier is exactly 1,
 * so the result is the preset unchanged. */
inline FlurryPresetConfig ApplyModernTuning(ModernPresetId id, FlurryPresetConfig cfg, const ModernTuning& t) {
    const ModernTuningSpec& spec = GetModernTuningSpec(id);
    float v[kModernTuningSlots];
    for (int i = 0; i < kModernTuningSlots; ++i) v[i] = SnapTuningValue(spec.slots[i], t.values[i]);

    switch (id) {
        case ModernPresetId::Holiday:
        case ModernPresetId::HolidayFireworks:   // Density: the snowfall, or the launch rate; Size: flakes and bulbs, or the bursts
            cfg.densityScale      = v[0];
            cfg.particleBaseSize *= v[1];
            break;
        case ModernPresetId::Lotus: {
            // Three whorls per lotus, and the pool grows with the pond so each lotus keeps its density.
            const int blooms = static_cast<int>(std::lround(v[0]));
            cfg.pondBlooms        = blooms;
            cfg.numStreams        = 3 * blooms;
            cfg.maxSmokeParticles = 2000 * blooms;
            cfg.particleBaseSize *= v[1];
            break;
        }
        case ModernPresetId::Mandala:
            cfg.symmetryAxes      = static_cast<int>(std::lround(v[0]));
            cfg.particleBaseSize *= v[1];
            break;
        case ModernPresetId::Choreography:
            cfg.smokeLifetime    *= v[0];
            cfg.keplerBreath      = v[1];
            break;
        case ModernPresetId::Aurora:
            cfg.waveDrift         = v[0];
            cfg.waveAmplitude     = v[1];
            break;
        case ModernPresetId::Abyss:
            cfg.pulsePeriod       = v[0];
            cfg.buoyancyY        *= v[1];   // sinking faster draws the tentacles longer
            break;
        case ModernPresetId::EventHorizon:
            cfg.diskTilt          = v[0];
            cfg.exclusionRadius   = v[1];
            break;
        case ModernPresetId::Eclipse:
            // More shadow lowers both thresholds together, so the edge keeps its softness.
            cfg.eclipseLo        /= v[0];
            cfg.eclipseHi        /= v[0];
            cfg.bloomStrength    *= v[1];
            break;
        case ModernPresetId::Tesla:
            cfg.arcRate           = v[0];
            cfg.arcKick          *= v[1];
            break;
        default:
            break;
    }
    cfg.timeScale     = v[2];
    cfg.hdrIntensity *= v[3];
    return cfg;
}

/* Resolves a preset's key (any case), a listed preset's or a run-only one's, with its
 * panel values applied: four values, or nullptr for the defaults. Returns false, with a
 * classic configuration, for a key that names no modern preset, as
 * TryResolveModernPresetByKey does. Both renderers resolve through this. */
inline bool TryResolveTunedModernPresetByKey(const char* key, const float* values, FlurryPresetConfig& outCfg) {
    outCfg = FlurryPresetConfig{};
    ModernPresetId id;
    if (!TryModernPresetIdForKey(key, id)) return false;
    ModernTuning t = DefaultModernTuning(id);
    if (values) {
        for (int s = 0; s < kModernTuningSlots; ++s) t.values[s] = values[s];
    }
    outCfg = ApplyModernTuning(id, GetModernPresetConfig(id), t);
    // Holiday's advent day, when the run key carries one ("modern_holiday@12").
    const int day = RunKeyAdventDay(key);
    if (day >= 0) outCfg.adventDay = day;
    return true;
}

} // namespace FlurryModern
