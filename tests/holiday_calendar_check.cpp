/* holiday_calendar_check.cpp: the Holiday preset's calendar and keys (src/FlurryHoliday.h).
 *
 *   - The phase at every edge of Luke's two windows: listed Dec 1 through Jan 1, the
 *     fireworks on Dec 31 and Jan 1, out of season otherwise; then every day of a leap
 *     year against the rule written out the long way.
 *   - What a saved key runs as in each phase: Holiday becomes its season look, its
 *     fireworks or Classic; every other preset is untouched; any case matches; and the
 *     fireworks' own key, which nothing should save, is treated as Holiday's.
 *   - The registry: Holiday is listed and the fireworks are not, both resolve to modern
 *     presets, out of season Holiday resolves to the classic path, and the two looks
 *     share one set of panel values.
 *   - Import (PresetIO): a file naming Holiday reads, and one naming the fireworks' key
 *     is refused, so no import can select or save a run-only preset.
 *   - Advent: the count for a date (0, then the day of December, at most 25), the run key
 *     that carries it ("modern_holiday@12"), the resolvers that read it into adventDay, a
 *     key without a day showing the whole sky, and every malformed or misplaced day refused,
 *     by the resolvers and by import alike.
 *   - The menu name: Happy New Year on Dec 31 and Jan 1, Holiday on every other day, and
 *     every other preset's name untouched.
 * No clock is read here: HolidayPhaseNow belongs to the hosts.
 *
 *   c++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/holiday_calendar_check.cpp src/PresetIO.cpp -o /tmp/mf_holiday && /tmp/mf_holiday
 */
#include "FlurryHoliday.h"
#include "FlurryModernSimulation.h"
#include "FlurryModernTuning.h"
#include "PresetIO.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace FlurryModern;

namespace {

int gFailures = 0;

void Report(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++gFailures;
}

const char* PhaseName(HolidayPhase p)
{
    switch (p) {
        case HolidayPhase::Season:    return "season";
        case HolidayPhase::Fireworks: return "fireworks";
        default:                      return "off season";
    }
}

bool SameSpec(const ModernTuningSpec& a, const ModernTuningSpec& b)
{
    for (int s = 0; s < kModernTuningSlots; ++s) {
        const ModernTuningSlot& x = a.slots[s];
        const ModernTuningSlot& y = b.slots[s];
        if (std::strcmp(x.label, y.label) || std::strcmp(x.format, y.format) || x.minValue != y.minValue ||
            x.maxValue != y.maxValue || x.defaultValue != y.defaultValue || x.step != y.step) return false;
    }
    return true;
}

} // namespace

// The rule holds at compile time too.
static_assert(HolidayPhaseFor(11, 30) == HolidayPhase::OffSeason, "Nov 30 is out of season");
static_assert(HolidayPhaseFor(12, 1)  == HolidayPhase::Season,    "Dec 1 is listed");
static_assert(HolidayPhaseFor(12, 31) == HolidayPhase::Fireworks, "Dec 31 is fireworks");
static_assert(HolidayPhaseFor(1, 1)   == HolidayPhase::Fireworks, "Jan 1 is fireworks");
static_assert(HolidayPhaseFor(1, 2)   == HolidayPhase::OffSeason, "Jan 2 is out of season");

int main()
{
    using P = HolidayPhase;

    // 1. The edges, and dates no clock gives.
    struct Edge { int month, day; P want; };
    const Edge edges[] = {
        { 11, 30, P::OffSeason }, { 12,  1, P::Season    }, { 12, 30, P::Season    },
        { 12, 31, P::Fireworks }, {  1,  1, P::Fireworks }, {  1,  2, P::OffSeason },
        {  2, 29, P::OffSeason }, {  6, 15, P::OffSeason }, {  0,  1, P::OffSeason },
        { 13,  1, P::OffSeason },
    };
    bool edgesOk = true;
    for (const Edge& e : edges) {
        const P got = HolidayPhaseFor(e.month, e.day);
        if (got != e.want) {
            edgesOk = false;
            std::printf("     %d/%d gives %s, expected %s\n", e.month, e.day, PhaseName(got), PhaseName(e.want));
        }
    }
    Report(edgesOk, "the edges: Nov 30 out, Dec 1 and Dec 30 listed, Dec 31 and Jan 1 fireworks, Jan 2 out");

    // 2. Every day of a leap year, against the rule written out the long way.
    static const int kDays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int listed = 0, fireworks = 0;
    bool yearOk = true;
    for (int m = 1; m <= 12; ++m) {
        for (int d = 1; d <= kDays[m - 1]; ++d) {
            const bool wantListed = (m == 12) || (m == 1 && d == 1);
            const bool wantShow   = (m == 12 && d == 31) || (m == 1 && d == 1);
            const P p = HolidayPhaseFor(m, d);
            if (HolidayListed(p) != wantListed || (p == P::Fireworks) != wantShow) yearOk = false;
            listed    += HolidayListed(p) ? 1 : 0;
            fireworks += (p == P::Fireworks) ? 1 : 0;
        }
    }
    Report(yearOk && listed == 32 && fireworks == 2, "every day of a leap year: listed on 32, fireworks on 2");

    // 3. What a saved key runs as.
    struct Run { const char* saved; P phase; const char* want; };
    const Run runs[] = {
        { "modern_holiday",           P::OffSeason, "classic"                  },
        { "modern_holiday",           P::Season,    "modern_holiday"           },
        { "modern_holiday",           P::Fireworks, "modern_holiday_fireworks" },
        { "Modern_Holiday",           P::Fireworks, "modern_holiday_fireworks" },
        { "modern_holiday_fireworks", P::OffSeason, "classic"                  },
        { "modern_holiday_fireworks", P::Season,    "modern_holiday"           },
        { "modern_aurora",            P::Fireworks, "modern_aurora"            },
        { "water",                    P::Season,    "water"                    },
        { "",                         P::Fireworks, ""                         },
    };
    bool runsOk = true;
    for (const Run& r : runs) {
        const char* got = HolidayRunKey(r.saved, r.phase);
        if (!got || std::strcmp(got, r.want) != 0) {
            runsOk = false;
            std::printf("     \"%s\" %s runs \"%s\", expected \"%s\"\n", r.saved, PhaseName(r.phase), got ? got : "(null)", r.want);
        }
    }
    runsOk = runsOk && HolidayRunKey(nullptr, P::Season) == nullptr;
    Report(runsOk, "run keys: Holiday by phase, its fireworks key treated as Holiday's, every other key untouched");

    // 4. The registry.
    ModernPresetId id{};
    const bool listedOk = ModernPresetIndexForKey(kHolidayKey) == kHolidayModernIndex &&
                          kModernPresets[kHolidayModernIndex].id == ModernPresetId::Holiday &&
                          std::strcmp(GetModernPresetConfig(ModernPresetId::Holiday).name,
                                      kModernPresets[kHolidayModernIndex].displayName) == 0;
    bool runOnlyOk = ModernPresetIndexForKey(kHolidayFireworksKey) < 0 &&
                     TryModernPresetIdForKey(kHolidayFireworksKey, id) && id == ModernPresetId::HolidayFireworks;
    for (const ModernPresetEntry& e : kModernRunOnlyPresets) {
        if (ModernPresetIndexForKey(e.storageKey) >= 0) runOnlyOk = false;   // never also listed
        for (int i = 0; i < kModernPresetCount; ++i) if (kModernPresets[i].id == e.id) runOnlyOk = false;
    }
    Report(listedOk, "Holiday is listed, under modern_holiday, named as its menu item");
    Report(runOnlyOk, "the fireworks are run only: not listed, so no menu, setting or import can name them");

    FlurryPresetConfig season{}, show{}, off{};
    const bool rs = TryResolveTunedModernPresetByKey(HolidayRunKey(kHolidayKey, P::Season),    nullptr, season);
    const bool rf = TryResolveTunedModernPresetByKey(HolidayRunKey(kHolidayKey, P::Fireworks), nullptr, show);
    const bool ro = TryResolveTunedModernPresetByKey(HolidayRunKey(kHolidayKey, P::OffSeason), nullptr, off);
    Report(rs && season.useModernPipeline && rf && show.useModernPipeline && !ro && !off.useModernPipeline,
           "the renderers' resolver: season look and fireworks are modern, out of season the classic path");

    const bool sharedOk = SameSpec(GetModernTuningSpec(ModernPresetId::Holiday),
                                   GetModernTuningSpec(ModernPresetId::HolidayFireworks));
    Report(sharedOk, "the two looks share one slider set (saved under modern_holiday)");

    // 5. Import.
    auto file = [](const char* key) {
        return std::string("{\n  \"format\": \"ModernFlurryPreset\",\n  \"version\": 1,\n  \"preset\": \"") + key + "\"\n}\n";
    };
    FlurryModernPresetData data;
    std::string err;
    const bool holidayReads = FlurryModernPresetFromJson(file(kHolidayKey), data, err) &&
                              data.presetKey == kHolidayKey;
    err.clear();
    const bool fireworksRefused = !FlurryModernPresetFromJson(file(kHolidayFireworksKey), data, err) &&
                                  err.rfind("Unknown modern preset", 0) == 0;
    Report(holidayReads && fireworksRefused, "import: a Holiday file reads, a file naming the fireworks is refused");

    // 6. Advent.
    struct Adv { int month, day, want; };
    const Adv adv[] = { { 11, 30, 0 }, { 12, 1, 1 }, { 12, 24, 24 }, { 12, 25, 25 }, { 12, 30, 25 },
                        { 12, 31, 25 }, { 1, 1, 0 }, { 6, 15, 0 } };
    bool advOk = true;
    for (const Adv& a : adv) {
        if (AdventDayFor(a.month, a.day) != a.want) {
            advOk = false;
            std::printf("     %d/%d gives %d advent stars, expected %d\n", a.month, a.day, AdventDayFor(a.month, a.day), a.want);
        }
    }
    Report(advOk, "advent count: none before Dec 1, then the day of December, at most 25");

    struct DayKey { const char* saved; int mmdd; const char* want; };
    const DayKey dayKeys[] = {
        { "modern_holiday", 1205, "modern_holiday@5" },  { "modern_holiday", 1225, "modern_holiday@25" },
        { "modern_holiday", 1230, "modern_holiday@25" }, { "modern_holiday", 1231, "modern_holiday_fireworks" },
        { "modern_holiday", 1130, "classic" },           { "modern_aurora",  1205, "modern_aurora" },
    };
    bool dayKeysOk = true;
    for (const DayKey& k : dayKeys) {
        char buf[64];
        const char* got = HolidayRunKeyForDate(k.saved, k.mmdd, buf, sizeof(buf));
        if (!got || std::strcmp(got, k.want) != 0) {
            dayKeysOk = false;
            std::printf("     \"%s\" on %d runs \"%s\", expected \"%s\"\n", k.saved, k.mmdd, got ? got : "(null)", k.want);
        }
    }
    Report(dayKeysOk, "run keys on a date: the season look carries its day; fireworks, off season and other presets do not");

    FlurryPresetConfig c12{}, c0{};
    const bool readsDay = TryResolveTunedModernPresetByKey("Modern_Holiday@12", nullptr, c12) && c12.adventDay == 12 &&
                          TryResolveModernPresetByKey("modern_holiday@0", c0) && c0.adventDay == 0 &&
                          GetModernPresetConfig(ModernPresetId::Holiday).adventDay == 25;
    ModernPresetId any{};
    err.clear();
    const bool refusesDay = !TryModernPresetIdForKey("modern_aurora@3", any) &&
                            !TryModernPresetIdForKey("modern_holiday@", any) &&
                            !TryModernPresetIdForKey("modern_holiday@x1", any) &&
                            !TryModernPresetIdForKey("modern_holiday_fireworks@3", any) &&
                            ModernPresetIndexForKey("modern_holiday@12") < 0 &&
                            !FlurryModernPresetFromJson(file("modern_holiday@12"), data, err);
    Report(readsDay && refusesDay, "advent day: the resolvers read it, a plain key shows the whole sky, a misplaced day is refused");

    /* 7. The fireworks, which no generic test runs (they are not listed): 20 s in silence.
     * Shells must burst, every particle stay finite, and a second run match the first. */
    FlurryPresetConfig fw{};
    const bool fwResolves = TryResolveTunedModernPresetByKey(kHolidayFireworksKey, nullptr, fw) &&
                            fw.layout == EmitterLayout::Fireworks;
    auto runFireworks = [&](std::vector<FlurryVec3>& endPositions, size_t& peakAlive) {
        ModernSimulation sim;
        sim.SetPreset(fw);
        const AudioReactiveFrame quiet{};
        ModernFrame frame;
        peakAlive = 0;
        for (int f = 0; f < 1200; ++f) {   // 20 s at 60 Hz
            sim.Step(1.0f / 60.0f, quiet, 1512, 982, frame);
            size_t alive = 0;
            for (const ModernSmokeParticle& p : sim.PoolForTesting()) alive += p.alive ? 1 : 0;
            peakAlive = (std::max)(peakAlive, alive);
        }
        endPositions.clear();
        for (const ModernSmokeParticle& p : sim.PoolForTesting())
            if (p.alive) endPositions.push_back(p.pos);
    };
    std::vector<FlurryVec3> runA, runB;
    size_t peakA = 0, peakB = 0;
    runFireworks(runA, peakA);
    runFireworks(runB, peakB);
    bool fwFinite = !runA.empty();
    for (const FlurryVec3& q : runA)
        if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z)) fwFinite = false;
    bool fwRepeats = runA.size() == runB.size() && peakA == peakB;
    for (size_t i = 0; fwRepeats && i < runA.size(); ++i)
        fwRepeats = runA[i].x == runB[i].x && runA[i].y == runB[i].y && runA[i].z == runB[i].z;
    std::printf("     fireworks: %zu particles at the busiest, %zu at the end\n", peakA, runA.size());
    Report(fwResolves && peakA > 150 && fwFinite && fwRepeats,
           "fireworks: shells burst, every particle stays finite, and a run repeats exactly");

    /* 8. The menu name (Luke, 2026-12-18): Happy New Year while the fireworks run, Holiday
     * otherwise. A label only, so the registry's name stays Holiday. */
    struct MenuName { int month, day; const char* want; };
    const MenuName menuNames[] = {
        { 12,  1, "Holiday" },        { 12, 30, "Holiday" }, { 12, 31, "Happy New Year" },
        {  1,  1, "Happy New Year" }, {  1,  2, "Holiday" },
    };
    bool menuNamesOk = std::strcmp(kModernPresets[kHolidayModernIndex].displayName, "Holiday") == 0;
    for (const MenuName& n : menuNames) {
        const char* got = ModernPresetMenuName(kHolidayModernIndex, HolidayPhaseFor(n.month, n.day));
        if (!got || std::strcmp(got, n.want) != 0) {
            menuNamesOk = false;
            std::printf("     %d/%d names Holiday \"%s\", expected \"%s\"\n", n.month, n.day, got ? got : "(null)", n.want);
        }
    }
    for (int i = 0; i < kModernPresetCount; ++i) {
        if (i == kHolidayModernIndex) continue;
        for (P p : { P::OffSeason, P::Season, P::Fireworks })
            if (ModernPresetMenuName(i, p) != kModernPresets[i].displayName) menuNamesOk = false;
    }
    Report(menuNamesOk, "menu name: Happy New Year on Dec 31 and Jan 1, Holiday otherwise; every other preset untouched");

    std::printf("%s\n", gFailures == 0 ? "PASS: Holiday's calendar and keys" : "FAIL");
    return gFailures == 0 ? 0 : 1;
}
