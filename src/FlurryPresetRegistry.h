#pragma once
#include "FlurryModernPresets.h"
#include <cstddef>
#include <cstring>

namespace FlurryModern {

struct ModernPresetEntry {
    ModernPresetId id;
    const char*    displayName;   // Shown in macOS NSPopUpButton & Windows ComboBox
    const char*    storageKey;    // Stable key for PresetIO / UserDefaults / Registry
};

/* HDR is a capability of every modern preset, not part of its name: the
 * composite uses the display's EDR headroom when the HDR setting and the
 * display allow it, and falls back to SDR otherwise. */
inline constexpr ModernPresetEntry kModernPresets[] = {
    { ModernPresetId::Lotus,   "Lotus",   "modern_lotus"   },
    { ModernPresetId::Mandala, "Mandala", "modern_mandala" },
    { ModernPresetId::Choreography, "Choreography", "modern_choreography" },
    { ModernPresetId::Aurora,  "Aurora",  "modern_aurora"  },
    { ModernPresetId::Abyss,   "Abyss",   "modern_abyss"   },
    { ModernPresetId::EventHorizon, "Event Horizon", "modern_event_horizon" },
    { ModernPresetId::Eclipse, "Eclipse", "modern_eclipse" },
    { ModernPresetId::Tesla,   "Tesla",   "modern_tesla"   },
    /* Listed Dec 1 through Jan 1 only, and the season look or the fireworks by date
     * (FlurryHoliday.h). The menus find it by key and item, not by position, so it
     * need not stay last. */
    { ModernPresetId::Holiday, "Holiday", "modern_holiday" }
    // The proposal's presets are all here now; any new one is appended.
    // Order here sets the unified dropdown order; a storageKey must stay stable
    // once shipped, or saved user selections will no longer resolve. Append only:
    // tests/compare_with_rev.sh compares the presets a reference shares with the
    // working tree by position, and treats ones past its end as new.
};

inline constexpr int kModernPresetCount =
    static_cast<int>(sizeof(kModernPresets) / sizeof(kModernPresets[0]));

/* Presets that run but are never listed: no menu item, no saved key and no panel values
 * of their own. Nothing saved can name one (HolidayRunKey maps the fireworks' key back to
 * Holiday's); the hosts reach them only through HolidayRunKey, and the renderers resolve
 * them like any other (TryModernPresetIdForKey). Never shown, so displayName is only the
 * listed preset they belong to. */
inline constexpr ModernPresetEntry kModernRunOnlyPresets[] = {
    { ModernPresetId::HolidayFireworks, "Holiday", "modern_holiday_fireworks" },
};

/* Whether two preset keys name the same preset, ignoring ASCII case, as the classic
 * names already do (ClassicNameEquals). Every modern-preset key lookup goes through
 * this, so a key saved or typed as "Modern_Aurora" still finds Aurora. */
inline bool ModernKeyEquals(const char* a, const char* b) {
    if (!a || !b) return false;
    for (;; ++a, ++b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
        if (ca == '\0') return true;
    }
}

// A modern preset's position in kModernPresets for its key (any case), or -1.
inline int ModernPresetIndexForKey(const char* key) {
    for (int i = 0; i < kModernPresetCount; ++i) {
        if (ModernKeyEquals(key, kModernPresets[i].storageKey)) return i;
    }
    return -1;
}

/* A run key may carry the day of Holiday's advent count after an '@': "modern_holiday@12"
 * (FlurryHoliday.h, HolidayRunKeyForDate). The day lives only in run keys: menus, saved
 * settings and imports use ModernPresetIndexForKey, which matches whole keys and so never
 * takes one. Splits key into its preset part and its day (-1 when there is none); false if
 * the key is malformed. */
inline bool SplitRunKey(const char* key, char (&base)[64], int& day) {
    day = -1;
    if (!key) return false;
    size_t n = 0;
    while (key[n] && key[n] != '@') {
        if (n + 1 >= sizeof(base)) return false;
        base[n] = key[n];
        ++n;
    }
    base[n] = '\0';
    if (key[n] != '@') return true;
    const char* p = key + n + 1;
    if (!*p) return false;
    int v = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9' || v > 99) return false;
        v = v * 10 + (*p - '0');
    }
    day = v;
    return true;
}

/* The preset a key runs as: a listed preset's key or a run-only one's, any case, with a day
 * only on Holiday's. False for any other key. Menus, settings and imports use
 * ModernPresetIndexForKey instead, which knows only the listed presets' whole keys. */
inline bool TryModernPresetIdForKey(const char* key, ModernPresetId& outId) {
    char base[64];
    int day = -1;
    if (!SplitRunKey(key, base, day)) return false;
    ModernPresetId id = ModernPresetId::Lotus;
    bool found = false;
    const int i = ModernPresetIndexForKey(base);
    if (i >= 0) {
        id = kModernPresets[i].id;
        found = true;
    } else {
        for (const ModernPresetEntry& e : kModernRunOnlyPresets) {
            if (ModernKeyEquals(base, e.storageKey)) { id = e.id; found = true; break; }
        }
    }
    if (!found || (day >= 0 && id != ModernPresetId::Holiday)) return false;
    outId = id;
    return true;
}

// The advent day a run key carries, 0 to 25, or -1 for none.
inline int RunKeyAdventDay(const char* key) {
    char base[64];
    int day = -1;
    if (!SplitRunKey(key, base, day) || day < 0) return -1;
    return (day > 25) ? 25 : day;
}

/**
 * Resolves a unified dropdown index where:
 *   [0 .. classicCount - 1]                         -> Classic Flurry preset (returns false)
 *   [classicCount .. classicCount + modernCount - 1]-> Modern preset (populates outCfg, returns true)
 */
inline bool TryResolveModernPresetByIndex(int selectedIndex,
                                          int classicCount,
                                          FlurryPresetConfig& outCfg) {
    const int modernIdx = selectedIndex - classicCount;
    if (modernIdx < 0 || modernIdx >= kModernPresetCount) {
        outCfg = FlurryPresetConfig{}; // useModernPipeline = false
        return false;
    }
    outCfg = GetModernPresetConfig(kModernPresets[modernIdx].id);
    return true;
}

/**
 * Resolves a modern preset by its saved storageKey (e.g., from PresetIO or NSUserDefaults),
 * ignoring case.
 */
inline bool TryResolveModernPresetByKey(const char* key,
                                        FlurryPresetConfig& outCfg) {
    ModernPresetId id;
    if (!TryModernPresetIdForKey(key, id)) {
        outCfg = FlurryPresetConfig{};
        return false;
    }
    outCfg = GetModernPresetConfig(id);
    const int day = RunKeyAdventDay(key);
    if (day >= 0) outCfg.adventDay = day;
    return true;
}

} // namespace FlurryModern
