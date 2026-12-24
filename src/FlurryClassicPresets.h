#pragma once
/* FlurryClassicPresets.h — the classic Flurry presets, shared by both platforms.
 *
 * Everything that decides what a classic preset is and how it moves lives here:
 * the preset table, building a preset's flurries, stepping them each frame with
 * audio, the per-frame trail fade and brightness, the Custom preset's parameters,
 * defaults and ranges, and the names the settings interfaces show. The platform
 * hosts (Flurry.cpp on Windows, FlurryMac.mm on macOS) keep their windows,
 * renderers, settings storage and interface widgets, and supply the two clocks the
 * simulation core already calls (currentTime and TimeInSecondsSinceStart).
 *
 * Moved from the hosts' copies at d77aec6, which matched apart from these seams,
 * now settled one way for both:
 *   - preset names match ignoring case (Windows' rule; the Mac matched exactly);
 *   - "random" draws from rand() (Windows'; the Mac used random());
 *   - the audio frame is passed in, read once per frame, instead of each flurry
 *     reading its own a few microseconds apart;
 *   - the Custom preset is passed in on both (Windows read a global);
 *   - NewFlurryInfo's seed uses the Mac's RandFlt(0.0, 300.0) in double (Windows
 *     wrote 0.0f and 300.0f, which rounds the same random draw slightly differently).
 * tests/classic_presets_equivalence.cpp checks the result against the Mac's copy.
 */
#include "Flurry.h"
#include "AudioAnalyzer.h"

/* The Custom preset's five parameters. Interfaces show thickness on a base-200
 * scale (ClassicThicknessFromUnit). */
typedef struct ClassicCustomPreset {
    int        streams;      // 1 .. MAX_SPARKS
    ColorModes colorMode;    // redColorMode .. darkColorMode
    float      thickness;    // streamExpansion, 50 .. 10000
    float      rotSpeed;     // 0 .. 4
    double     brightness;   // 0.2 .. 2.5
} ClassicCustomPreset;

ClassicCustomPreset ClassicCustomPresetDefaults(void);   // 5 streams, Tie-Dye, 10000, 1.0, 1.0
// Brings each field into its range; an unknown colour mode becomes Tie-Dye, and a NaN
// the low end of its field's range.
ClassicCustomPreset ClampClassicCustomPreset(ClassicCustomPreset c);

/* The thickness slider's scale: a power law, so most of the slider's travel covers
 * the narrow streams, where small changes show. */
float  ClassicThicknessFromUnit(double t);       // [0, 1] -> [50, 10000]; a NaN gives 50
double ClassicUnitFromThickness(float thickness);  // [50, 10000] -> [0, 1]; a NaN gives 0

// ASCII comparison ignoring case, for preset keys.
constexpr char ClassicLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
constexpr bool ClassicNameEquals(const char* a, const char* b) {
    for (;; ++a, ++b) {
        if (ClassicLower(*a) != ClassicLower(*b)) return false;
        if (*a == '\0') return true;
    }
}

/* The classic presets in the order both settings interfaces list them. storageKey
 * is what settings store; displayName is what the menus show. */
struct ClassicPresetInfo {
    const char* storageKey;
    const char* displayName;
};
inline constexpr ClassicPresetInfo kClassicPresets[] = {
    {"classic",     "Classic"},
    {"water",       "Water"},
    {"fire",        "Fire"},
    {"psychedelic", "Psychedelic"},
    {"rgb",         "RGB"},
    {"binary",      "Binary"},
    {"insane",      "Intense"},
    {"random",      "Random"},
    {"custom",      "Custom"},
};
inline constexpr int kClassicPresetCount = static_cast<int>(sizeof(kClassicPresets) / sizeof(kClassicPresets[0]));
inline constexpr int kClassicCustomPresetIndex = 8;
static_assert(ClassicNameEquals(kClassicPresets[kClassicCustomPresetIndex].storageKey, "custom"),
              "kClassicCustomPresetIndex must point at the Custom preset");

// Index of a classic preset's storage key, ignoring case; -1 if it isn't one.
inline int ClassicPresetIndex(const char* key) {
    if (!key) return -1;
    for (int i = 0; i < kClassicPresetCount; ++i)
        if (ClassicNameEquals(key, kClassicPresets[i].storageKey)) return i;
    return -1;
}

// Colour mode names for the Custom preset's menu, indexed by ColorModes.
inline constexpr const char* kClassicColorModeNames[] = {
    "Red", "Magenta", "Blue", "Cyan", "Green", "Yellow",
    "Slow Cyclic", "Cyclic", "Tie-Dye", "Rainbow",
    "White", "Multi", "Dark",
};
inline constexpr int kClassicColorModeCount =
    static_cast<int>(sizeof(kClassicColorModeNames) / sizeof(kClassicColorModeNames[0]));
static_assert(kClassicColorModeCount == static_cast<int>(darkColorMode) + 1,
              "one name per ColorModes value");

/* Building, stepping and freeing a preset's flurries. A preset is a linked list of
 * flurry_info_t layers drawn additively (RGB is three). */
flurry_info_t* NewFlurryInfo(global_info_t* global, int streams, ColorModes colour, float thickness,
                             float speed, double bf);
void DeleteFlurryInfo(flurry_info_t* flurry);   // frees what the flurry owns, not the flurry
void FreeFlurryList(flurry_info_t* list);
/* preset: a storage key, matched ignoring case; NULL, empty or unknown is Classic.
 * custom: the Custom preset's parameters; NULL means the defaults. */
flurry_info_t* CreatePresetFlurries(global_info_t* global, const char* preset, const ClassicCustomPreset* custom);
// One simulation step for every layer, with this frame's audio.
void UpdateFlurryList(global_info_t* global, flurry_info_t* list, const AudioReactiveFrame& audio);

/* The classic trail fade and brightness for one frame. dt is the real time since the
 * last frame; it is clamped to [0, 0.05] here and returned as used. alpha is the
 * fade pass's opacity; brite scales the smoke (multiply by each layer's briteFactor).
 * The host handles the first frame itself, with alpha 1 and brite 0. */
struct ClassicFrameFade {
    float  alpha;
    double brite;
    double dt;
};
ClassicFrameFade ClassicFadeForFrame(double dt, const AudioReactiveFrame& audio);
