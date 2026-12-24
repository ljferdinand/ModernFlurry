/* preset_io_check.cpp: checks Import and Export of the modern presets' panel values
 * (PresetIO.h) and that every modern preset key matches ignoring case
 * (FlurryPresetRegistry.h, FlurryModernTuning.h).
 *
 *   - Round trip: for every modern preset, values away from the defaults are written by
 *     FlurryModernPresetToJson and read back by FlurryModernPresetFromJson unchanged, to
 *     the file's three decimals, with the canonical key.
 *   - A key in any case ("MODERN_AURORA") imports, as the canonical "modern_aurora".
 *   - A value missing from the file takes the preset's default; one out of range is
 *     clamped, and a stepped one (Blooms) snaps.
 *   - A Custom preset's file is not a modern one, and still imports as a Custom preset;
 *     a modern file is not a Custom one, so an older build rejects it cleanly.
 *   - An unknown modern preset, unrelated text, and a wrong version are all rejected.
 *   - ModernKeyEquals, ModernPresetIndexForKey and both TryResolve functions accept any
 *     case and reject other keys.
 *   - A key's text inside a string value is not taken for the key: a Custom preset
 *     named "thickness" keeps its own thickness.
 *   - Numbers read and write with a '.' under a comma-decimal locale, when one of the
 *     usual names is installed (reported as skipped otherwise).
 *
 *   c++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/preset_io_check.cpp src/PresetIO.cpp -o /tmp/mf_io && /tmp/mf_io
 */
#include "PresetIO.h"
#include "FlurryModernTuning.h"
#include <clocale>
#include <cmath>
#include <cstdio>
#include <exception>
#include <locale>
#include <string>

using namespace FlurryModern;

namespace {

int gFailures = 0;

void Check(bool ok, const char* what)
{
    if (!ok) {
        std::printf("  FAIL: %s\n", what);
        ++gFailures;
    }
}

std::string Replace(std::string s, const std::string& from, const std::string& to)
{
    const size_t at = s.find(from);
    if (at != std::string::npos) s.replace(at, from.size(), to);
    return s;
}

} // namespace

int main()
{
    // 1. Round trip, every preset, values away from the defaults.
    int roundTrips = 0;
    for (int p = 0; p < kModernPresetCount; ++p) {
        const ModernTuningSpec& spec = GetModernTuningSpec(kModernPresets[p].id);
        FlurryModernPresetData out;
        out.presetKey = kModernPresets[p].storageKey;
        for (int i = 0; i < kModernTuningSlots; ++i) {
            const ModernTuningSlot& s = spec.slots[i];
            out.values[i] = SnapTuningValue(s, s.minValue + 0.37f * (s.maxValue - s.minValue));
        }
        const std::string json = FlurryModernPresetToJson(out);
        FlurryModernPresetData back;
        std::string err;
        const bool ok = FlurryModernPresetFromJson(json, back, err);
        Check(ok, "a written modern preset reads back");
        Check(back.presetKey == out.presetKey, "the key reads back");
        for (int i = 0; ok && i < kModernTuningSlots; ++i) {
            Check(std::fabs(back.values[i] - out.values[i]) <= 0.0006f, "each value reads back to three decimals");
        }
        FlurryCustomPresetData custom;
        Check(!FlurryPresetFromJson(json, custom, err), "a modern file is not a Custom one (older builds reject it)");
        ++roundTrips;
    }
    std::printf("round trip: %d presets written and read back\n", roundTrips);

    // 2. Any case, a missing value, clamping and snapping (Lotus: Blooms is stepped).
    {
        FlurryModernPresetData d;
        d.presetKey = "modern_lotus";
        d.values[0] = 4.0f; d.values[1] = 1.5f; d.values[2] = 1.25f; d.values[3] = 0.8f;
        std::string json = FlurryModernPresetToJson(d);
        json = Replace(json, "\"modern_lotus\"", "\"MODERN_Lotus\"");
        json = Replace(json, "\"Blooms\": 4.000", "\"Blooms\": 9.7");       // out of range: clamps to 5
        json = Replace(json, "\"Petal size\": 1.500", "\"Petal size\": 1.26"); // continuous: kept
        json = Replace(json, ",\n  \"Brightness\": 0.800", "");              // missing: the default
        FlurryModernPresetData back;
        std::string err;
        const bool ok = FlurryModernPresetFromJson(json, back, err);
        Check(ok, "a key in another case imports");
        Check(back.presetKey == "modern_lotus", "as the canonical key");
        Check(back.values[0] == 5.0f, "an out-of-range stepped value clamps to the end of its range");
        Check(std::fabs(back.values[1] - 1.26f) < 1e-6f, "a continuous value in range is kept");
        Check(std::fabs(back.values[2] - 1.25f) < 1e-6f, "Speed reads back");
        Check(back.values[3] == GetModernTuningSpec(ModernPresetId::Lotus).slots[3].defaultValue,
              "a missing value takes the default");
        json = Replace(FlurryModernPresetToJson(d), "\"Blooms\": 4.000", "\"Blooms\": 3.6");
        Check(FlurryModernPresetFromJson(json, back, err) && back.values[0] == 4.0f, "a stepped value snaps");
    }

    // 3. A Custom preset's file stays a Custom one.
    {
        FlurryCustomPresetData c;
        c.streams = 7;
        const std::string json = FlurryPresetToJson(c);
        FlurryModernPresetData m;
        FlurryCustomPresetData back;
        std::string err;
        Check(!FlurryModernPresetFromJson(json, m, err), "a Custom file is not a modern one");
        Check(FlurryPresetFromJson(json, back, err) && back.streams == 7, "a Custom file still imports as Custom");
    }

    // 4. Rejections.
    {
        FlurryModernPresetData d;
        d.presetKey = "modern_tesla";
        const std::string good = FlurryModernPresetToJson(d);
        FlurryModernPresetData back;
        std::string err;
        Check(!FlurryModernPresetFromJson(Replace(good, "\"modern_tesla\"", "\"modern_nonesuch\""), back, err) &&
              err.rfind("Unknown modern preset", 0) == 0, "an unknown modern preset is rejected by name");
        Check(!FlurryModernPresetFromJson("just some clipboard text", back, err), "unrelated text is rejected");
        Check(!FlurryModernPresetFromJson(Replace(good, "\"version\": 1", "\"version\": 2"), back, err),
              "another version is rejected");
        d.presetKey = "classic";
        Check(FlurryModernPresetToJson(d).empty(), "a classic key writes nothing");
    }

    // 5. Every key lookup ignores case.
    {
        Check(ModernKeyEquals("Modern_Event_HORIZON", "modern_event_horizon"), "ModernKeyEquals ignores case");
        Check(!ModernKeyEquals("modern_aurora", "modern_auror"), "ModernKeyEquals is not a prefix match");
        Check(!ModernKeyEquals(nullptr, "modern_aurora"), "ModernKeyEquals rejects a null key");
        Check(ModernPresetIndexForKey("MODERN_ECLIPSE") >= 0, "ModernPresetIndexForKey ignores case");
        Check(ModernPresetIndexForKey("classic") < 0, "a classic key is not a modern preset");
        FlurryPresetConfig cfg;
        Check(TryResolveModernPresetByKey("Modern_Abyss", cfg) && cfg.useModernPipeline,
              "TryResolveModernPresetByKey ignores case");
        Check(TryResolveTunedModernPresetByKey("MODERN_TESLA", nullptr, cfg) && cfg.useModernPipeline,
              "TryResolveTunedModernPresetByKey ignores case");
        Check(!TryResolveTunedModernPresetByKey("water", nullptr, cfg) && !cfg.useModernPipeline,
              "a classic key resolves to no modern preset");
    }

    // 6. A key's text in a string value is not the key: a Custom preset named "thickness".
    {
        FlurryCustomPresetData c;
        c.name      = "thickness";
        c.colorMode = 3;
        c.thickness = 777.0;
        const std::string json = FlurryPresetToJson(c);
        FlurryCustomPresetData back;
        std::string err;
        const bool ok = FlurryPresetFromJson(json, back, err);
        Check(ok && back.name == "thickness", "a preset named after a field imports, with its name");
        Check(ok && back.thickness == 777.0, "its thickness is its own, not the value after its name");
        Check(ok && back.colorMode == 3, "and its colour mode is untouched");
    }

    // 7. Numbers keep their '.' under a comma-decimal locale, read and written.
    {
        const char* const commaLocales[] = { "de_DE.UTF-8", "de_DE", "de-DE", "fr_FR.UTF-8", "fr-FR",
                                             "German_Germany.1252" };
        const char* found = nullptr;
        for (const char* name : commaLocales) {
            if (std::setlocale(LC_NUMERIC, name) && std::localeconv()->decimal_point[0] == ',') {
                found = name;
                break;
            }
        }
        if (!found) {
            std::setlocale(LC_NUMERIC, "C");
            std::printf("comma locale: skipped, none of the usual names is installed here\n");
        } else {
            FlurryModernPresetData d;
            d.presetKey = "modern_lotus";
            d.values[0] = 4.0f; d.values[1] = 1.5f; d.values[2] = 1.25f; d.values[3] = 0.8f;
            const std::string json = FlurryModernPresetToJson(d);
            FlurryModernPresetData back;
            std::string err;
            const bool ok = FlurryModernPresetFromJson(json, back, err);
            std::setlocale(LC_NUMERIC, "C");
            Check(ok && std::fabs(back.values[1] - 1.5f) < 1e-6f && std::fabs(back.values[3] - 0.8f) < 1e-6f,
                  "under a comma-decimal C locale, 1.500 and 0.800 read back whole");

            const char* writing = "checked";
            bool wrote = true;
            try {
                std::locale::global(std::locale(found));   // sets the C locale as well
                wrote = FlurryModernPresetToJson(d).find("\"Petal size\": 1.500") != std::string::npos;
            } catch (const std::exception&) {
                writing = "not checked (no C++ locale of that name)";
            }
            std::locale::global(std::locale::classic());
            std::setlocale(LC_ALL, "C");
            Check(wrote, "under a comma-decimal global C++ locale, the file still says 1.500");
            std::printf("comma locale: %s; reading checked, writing %s\n", found, writing);
        }
    }

    std::printf("%s\n", gFailures == 0 ? "PASS: modern presets import and export, and their keys match in any case"
                                       : "FAIL");
    return gFailures == 0 ? 0 : 1;
}
