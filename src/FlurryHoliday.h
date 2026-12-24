#pragma once
/* FlurryHoliday.h: the Holiday preset's calendar (C12.17.2026b, 2026-12-17).
 *
 * Luke's spec: Holiday is in the preset list from Dec 1 00:00 through Jan 1 23:59:59
 * local time, and becomes a fireworks show from Dec 31 00:00 through Jan 1 23:59:59.
 * Both windows are whole local days, so the month and day decide everything: no year,
 * no seconds, and daylight saving cannot move an edge.
 *
 * One saved key, modern_holiday, stands for both looks. What a run shows is worked out
 * once, when the run starts, and held to its end (Luke: no switching mid-run, "let them
 * have their joy"):
 *   - the host reads the local date (HolidayPhaseNow) when a run starts;
 *   - HolidayRunKey turns the saved key into the key that runs: the season look, the
 *     fireworks, or Classic out of season, which keeps modern_holiday saved for next
 *     December without a setting of its own;
 *   - the fireworks run under a key of their own, modern_holiday_fireworks, which no
 *     menu lists and nothing saves (kModernRunOnlyPresets), so anything that rebuilds
 *     on a key change, such as the Mac's shared simulation, sees the switch.
 * The panel's four values are the saved key's, so both looks share one slider set.
 *
 * The shared code never reads the clock; only HolidayPhaseNow does, and only the hosts
 * call it. So no test depends on the date (tests/holiday_calendar_check.cpp).
 *
 * The menus list Holiday only in season. The Mac hides its menu item, which keeps every
 * position; Windows leaves it out and finds presets by item data, not position. Neither
 * depends on where Holiday sits in kModernPresets. On Dec 31 and Jan 1 the menus name it
 * Happy New Year (HolidayMenuName), a label only: the saved key and the registry's name stay.
 *
 * Testing out of season: a build configured with -DFLURRY_HOLIDAY_DATE=MMDD runs as if
 * the local date were that day (CMakeLists.txt). Jan 1 is 101: a leading zero would make
 * it an octal number. Shipping builds leave it unset.
 */
#include "FlurryPresetRegistry.h"
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>

namespace FlurryModern {

enum class HolidayPhase : uint8_t {
    OffSeason = 0,  // not listed; a saved Holiday runs Classic
    Season,         // Dec 1 through Dec 30: listed, the season look
    Fireworks       // Dec 31 and Jan 1: listed, the fireworks
};

// The phase for a local calendar date (month 1..12, day 1..31).
constexpr HolidayPhase HolidayPhaseFor(int month, int day) {
    return ((month == 12 && day == 31) || (month == 1 && day == 1)) ? HolidayPhase::Fireworks
         : (month == 12)                                             ? HolidayPhase::Season
                                                                     : HolidayPhase::OffSeason;
}

// Whether the menus list Holiday in this phase: Dec 1 through Jan 1.
constexpr bool HolidayListed(HolidayPhase phase) {
    return phase != HolidayPhase::OffSeason;
}

/* Advent (Luke, 2026-12-17): from Dec 1 one bright star a day joins the season look's sky;
 * on Dec 25 a comet arrives instead of a 25th star, and all of it stays until the fireworks
 * replace it on Dec 31. The count for a date: the day of December, at most 25; 0 otherwise. */
constexpr int AdventDayFor(int month, int day) {
    return (month == 12) ? ((day < 1) ? 0 : ((day > 25) ? 25 : day)) : 0;
}

inline constexpr const char* kHolidayKey          = "modern_holiday";            // the one saved key
inline constexpr const char* kHolidayFireworksKey = "modern_holiday_fireworks";  // run only, never saved
inline constexpr const char* kHolidayOffSeasonKey = "classic";                   // what a saved Holiday runs out of season

namespace holiday_detail {
constexpr bool SameKey(const char* a, const char* b) {
    return *a == *b && (*a == '\0' || SameKey(a + 1, b + 1));
}
constexpr int RegistryIndex() {
    for (int i = 0; i < kModernPresetCount; ++i)
        if (kModernPresets[i].id == ModernPresetId::Holiday) return i;
    return -1;
}
constexpr bool FireworksRunOnly() {
    for (const ModernPresetEntry& e : kModernRunOnlyPresets)
        if (e.id == ModernPresetId::HolidayFireworks) return SameKey(e.storageKey, kHolidayFireworksKey);
    return false;
}
} // namespace holiday_detail

// Holiday's position in kModernPresets: its menu item is kClassicPresetCount past it.
inline constexpr int kHolidayModernIndex = holiday_detail::RegistryIndex();
static_assert(kHolidayModernIndex >= 0, "Holiday must be in kModernPresets");
static_assert(holiday_detail::SameKey(kModernPresets[kHolidayModernIndex].storageKey, kHolidayKey),
              "the registry's Holiday key and kHolidayKey must match");
static_assert(holiday_detail::FireworksRunOnly(),
              "the fireworks must be in kModernRunOnlyPresets under kHolidayFireworksKey");

/* What the menus call Holiday in a phase (Luke, 2026-12-18): Happy New Year while the
 * fireworks run, Dec 31 and Jan 1, and the registry's name otherwise. A label only, like
 * every rename here: the saved key stays modern_holiday, and an exported preset keeps the
 * registry's name (PresetIO, and the Windows export's file name), since one file stands for
 * both looks and imports the same on any day. The hosts ask each time the options open, as
 * they do for HolidayListed, and use it for the menu item and the Parameters heading. */
inline constexpr const char* kHolidayFireworksMenuName = "Happy New Year";

constexpr const char* HolidayMenuName(HolidayPhase phase) {
    return (phase == HolidayPhase::Fireworks) ? kHolidayFireworksMenuName
                                              : kModernPresets[kHolidayModernIndex].displayName;
}

// The name the menus show for the modern preset at an index of kModernPresets in a phase:
// Holiday's from HolidayMenuName, every other preset's from the registry.
constexpr const char* ModernPresetMenuName(int modernIndex, HolidayPhase phase) {
    return (modernIndex == kHolidayModernIndex) ? HolidayMenuName(phase)
                                                : kModernPresets[modernIndex].displayName;
}
static_assert(HolidayMenuName(HolidayPhase::Fireworks) == kHolidayFireworksMenuName &&
              HolidayMenuName(HolidayPhase::Season) == kModernPresets[kHolidayModernIndex].displayName,
              "Happy New Year on fireworks days, the registry's name otherwise");

/* The key a run uses for a saved key (any case) in a phase. Every key but Holiday's
 * comes back unchanged. The fireworks' own key is treated as Holiday's, so a hand-edited
 * setting cannot run them out of season. */
inline const char* HolidayRunKey(const char* savedKey, HolidayPhase phase) {
    if (!ModernKeyEquals(savedKey, kHolidayKey) && !ModernKeyEquals(savedKey, kHolidayFireworksKey)) return savedKey;
    switch (phase) {
        case HolidayPhase::Season:    return kHolidayKey;
        case HolidayPhase::Fireworks: return kHolidayFireworksKey;
        case HolidayPhase::OffSeason:
        default:                      return kHolidayOffSeasonKey;
    }
}

/* The key a run uses on a date (MMDD, as HolidayDateNow gives it): HolidayRunKey's, with the
 * advent count's day added for the season look, "modern_holiday@12" on Dec 12. The day lives
 * only in the run key, never in settings, so the run key alone says what runs, and anything
 * that rebuilds on a new key (the Mac's shared simulation) rebuilds on a new day. buf holds
 * the result when a day is added, and needs room for 24 characters. */
inline const char* HolidayRunKeyForDate(const char* savedKey, int mmdd, char* buf, size_t bufSize) {
    const int month = mmdd / 100, day = mmdd % 100;
    const char* key = HolidayRunKey(savedKey, HolidayPhaseFor(month, day));
    if (!ModernKeyEquals(key, kHolidayKey) || !buf || bufSize < 24) return key;
    std::snprintf(buf, bufSize, "%s@%d", kHolidayKey, AdventDayFor(month, day));
    return buf;
}

#ifdef FLURRY_HOLIDAY_DATE
static_assert((FLURRY_HOLIDAY_DATE) / 100 >= 1 && (FLURRY_HOLIDAY_DATE) / 100 <= 12 &&
              (FLURRY_HOLIDAY_DATE) % 100 >= 1 && (FLURRY_HOLIDAY_DATE) % 100 <= 31,
              "FLURRY_HOLIDAY_DATE is MMDD without a leading zero: 1231, or 101 for Jan 1 (0101 is octal)");
#pragma message("FLURRY_HOLIDAY_DATE is set: this build runs the Holiday preset as if it were that date. Do not ship it.")
#endif

/* Today's local date as MMDD (1217 for Dec 17). For the hosts only, once when a run starts
 * and when the options open; shared code and tests use HolidayPhaseFor and AdventDayFor. A
 * build made with FLURRY_HOLIDAY_DATE uses that date instead. If the clock cannot be read,
 * 0, which is out of season. */
inline int HolidayDateNow() {
#ifdef FLURRY_HOLIDAY_DATE
    return FLURRY_HOLIDAY_DATE;
#else
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    if (::localtime_s(&local, &now) != 0) return 0;
#else
    if (!::localtime_r(&now, &local)) return 0;
#endif
    return (local.tm_mon + 1) * 100 + local.tm_mday;
#endif
}

// Today's phase by the local clock (HolidayDateNow).
inline HolidayPhase HolidayPhaseNow() {
    const int mmdd = HolidayDateNow();
    return HolidayPhaseFor(mmdd / 100, mmdd % 100);
}

} // namespace FlurryModern
