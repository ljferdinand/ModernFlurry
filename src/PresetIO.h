/* PresetIO.h — Custom preset serialization interface.
 *
 * Defines the in-memory preset struct and two transport strategies:
 *   • JSON string encode/decode used by both platforms (FlurryPresetToJson /
 *     FlurryPresetFromJson).  On macOS the JSON is exchanged via NSPasteboard
 *     because NSSavePanel / NSOpenPanel are blocked inside legacyScreenSaver.appex.
 *   • UTF-8 file helpers (FlurrySavePresetFile / FlurryLoadPresetFile) used on
 *     Windows where GetSaveFileNameW / GetOpenFileNameW are available.
 *
 * The JSON format uses a "format": "ModernFlurryPreset" sentinel so that an
 * accidental paste of unrelated clipboard text is rejected cleanly.
 */
#pragma once

#include <string>

/* FlurryCustomPresetData — the full set of parameters that define a Custom preset.
 * All numeric fields are range-clamped during deserialization (FlurryPresetFromJson)
 * to guard against out-of-bounds values in an imported JSON. */
struct FlurryCustomPresetData {
    std::string name       = "Custom Preset";
    int         colorMode  = 8;      // tiedyeColorMode / default
    int         streams    = 5;      // 1 .. MAX_SPARKS
    double      thickness  = 10000.0;  // 10.0 .. 20000.0 (stream quad expansion)
    double      rotSpeed   = 1.0;    // 0.0 .. 20.0 (star rotation speed)
    double      brightness = 1.0;    // 0.05 .. 10.0
};

// Serializes preset data to a pretty-printed JSON string (no external library).
std::string FlurryPresetToJson(const FlurryCustomPresetData& data);

// Parses and validates a JSON string into `out`.
// Returns false and populates `errorOut` on format mismatch, bad version, or missing fields.
bool FlurryPresetFromJson(const std::string& json, FlurryCustomPresetData& out, std::string& errorOut);

// UTF-8 file helpers used on Windows (legacyScreenSaver.appex blocks file dialogs on macOS).
bool FlurrySavePresetFile(const std::string& utf8Path, const FlurryCustomPresetData& data, std::string& errorOut);
bool FlurryLoadPresetFile(const std::string& utf8Path, FlurryCustomPresetData& out, std::string& errorOut);

/* A modern preset's panel values (FlurryModernTuning.h), for Import and Export. The
 * JSON is the same "ModernFlurryPreset" version 1 document as a Custom preset's, with a
 * "preset" field naming the modern preset by its storage key and the four values under
 * the sliders' own labels, so it reads and edits by hand:
 *     { "format": "ModernFlurryPreset", "version": 1, "preset": "modern_aurora",
 *       "name": "Aurora", "Travel": 0.260, "Fold depth": 0.140, "Speed": 1.000,
 *       "Brightness": 1.000 }
 * An older build, looking for a Custom preset's fields, rejects it cleanly. */
struct FlurryModernPresetData {
    std::string presetKey;         // the preset's storage key, e.g. "modern_aurora"
    float       values[4] = {};    // its four panel values, in slider order
};

// The JSON for a modern preset's values; empty if presetKey names no modern preset.
std::string FlurryModernPresetToJson(const FlurryModernPresetData& data);

/* Parses a modern preset's values. Returns false, with errorOut, for text that is not a
 * ModernFlurryPreset document or names no modern preset (a Custom preset's has no
 * "preset" field). The key may be in any case; out.presetKey is the canonical one. A
 * missing value takes the preset's default, and every value is clamped and snapped as
 * its slider would. */
bool FlurryModernPresetFromJson(const std::string& json, FlurryModernPresetData& out, std::string& errorOut);

// Whole-file UTF-8 text, for Windows' Import and Export of either kind of preset.
bool FlurrySaveTextFile(const std::string& utf8Path, const std::string& text, std::string& errorOut);
bool FlurryLoadTextFile(const std::string& utf8Path, std::string& textOut, std::string& errorOut);
