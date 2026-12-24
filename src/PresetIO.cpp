/* PresetIO.cpp — Custom preset JSON serialization (no external JSON library).
 *
 * Implements a hand-rolled JSON encoder (EscapeJsonString + FlurryPresetToJson)
 * and a minimal parser (FindJsonKeyValueStart + ExtractJsonNumber/String +
 * FlurryPresetFromJson).  A full DOM parser is unnecessary because the preset
 * schema is small and fixed; a hand-rolled implementation keeps the binary small
 * and avoids adding a third-party dependency to both Windows and macOS builds.
 *
 * All deserialized numeric values are clamped via ClampVal to prevent user-edited
 * or corrupted presets from crashing the physics simulation.
 */
#include "PresetIO.h"
#include "FlurryModernTuning.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <locale.h>
#if defined(__APPLE__)
#include <xlocale.h>   // newlocale and strtod_l; after <cstdlib>, whose declarations it extends
#endif
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX   // std::min and std::max, not windows.h's macros
#endif
#include <windows.h>   // MultiByteToWideChar, for the preset files' paths
#include <climits>
#endif

namespace {

/* EscapeJsonString — returns a copy of `s` with JSON-special characters escaped.
 * Handles the five standard control escapes plus printable byte passthrough.
 * Control characters below 0x20 are silently dropped; full Unicode escaping is
 * not needed because preset names are expected to be ASCII. */
std::string EscapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c >= 0x20) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

/* FindJsonKeyValueStart: the start of the value for a named key in a JSON object,
 * past the colon and any whitespace after it. Suitable for the flat preset schema;
 * nested objects and arrays are not understood.
 *
 * It walks the document one string at a time, so a key is only ever a string with a
 * colon after it, and a string VALUE is stepped over whole, escapes included. An
 * earlier version searched for the text "key" anywhere, so a value holding that text
 * came first and won: a Custom preset named "thickness" read its thickness from the
 * next colon along, the colorMode's. A document without such a value reads as it did
 * before. */
bool FindJsonKeyValueStart(const std::string& json, const std::string& key, size_t& posOut) {
    const size_t n = json.size();
    size_t i = 0;
    while (i < n) {
        if (json[i] != '"') { ++i; continue; }
        const size_t open = i++;
        while (i < n && json[i] != '"') i += (json[i] == '\\') ? 2 : 1;   // over \" and \\ as well
        if (i >= n) return false;   // an unterminated string
        const size_t close = i++;
        size_t j = i;
        while (j < n && std::isspace(static_cast<unsigned char>(json[j]))) ++j;
        if (j < n && json[j] == ':') {   // a key
            if (json.compare(open + 1, close - open - 1, key) == 0) {
                ++j;
                while (j < n && std::isspace(static_cast<unsigned char>(json[j]))) ++j;
                if (j >= n) return false;
                posOut = j;
                return true;
            }
            i = j + 1;   // its value follows
        }
    }
    return false;
}

/* strtod in the "C" locale, whatever setlocale has made the current one. The locale
 * object is made once, on first use; if it cannot be made, this is plain strtod. */
double StrtodC(const char* s, char** end) {
#if defined(_WIN32)
    static const _locale_t c = _create_locale(LC_NUMERIC, "C");
    if (c) return _strtod_l(s, end, c);
#else
    static const locale_t c = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (c) return strtod_l(s, end, c);
#endif
    return std::strtod(s, end);
}

/* ExtractJsonNumber: a floating-point JSON value for the given key, read in the "C"
 * locale; infinity and NaN are rejected.
 *
 * Plain strtod takes its decimal separator from LC_NUMERIC, so under a comma locale
 * it stopped at the '.' in "1.500" and returned 1: a saved brightness of 0.80 read
 * back as 0, then clamped to 0.05. Nothing in either app sets such a locale, which is
 * why it was never seen; StrtodC removes the dependence. The writers imbue their
 * streams with the classic locale for the same reason, so both sides use '.'
 * whatever setlocale or std::locale::global have been told. */
bool ExtractJsonNumber(const std::string& json, const std::string& key, double& valOut) {
    size_t pos = 0;
    if (!FindJsonKeyValueStart(json, key, pos)) return false;
    const char* start = json.c_str() + pos;
    char* end = nullptr;
    double v = StrtodC(start, &end);
    if (end == start || !std::isfinite(v)) return false;
    valOut = v;
    return true;
}

/* ExtractJsonString — extracts a quoted JSON string value for the given key.
 * Handles the five standard backslash escapes; unknown escapes pass through as-is. */
bool ExtractJsonString(const std::string& json, const std::string& key, std::string& valOut) {
    size_t pos = 0;
    if (!FindJsonKeyValueStart(json, key, pos)) return false;
    if (json[pos] != '"') return false;
    ++pos;
    std::string result;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '"') {
            valOut = result;
            return true;
        }
        if (c == '\\' && pos < json.size()) {
            char esc = json[pos++];
            switch (esc) {
                case '"':  result.push_back('"');  break;
                case '\\': result.push_back('\\'); break;
                case 'n':  result.push_back('\n'); break;
                case 'r':  result.push_back('\r'); break;
                case 't':  result.push_back('\t'); break;
                default:   result.push_back(esc);  break;
            }
        } else {
            result.push_back(c);
        }
    }
    return false;
}

template <typename T>
T ClampVal(T v, T lo, T hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

/* The preset files, opened from a UTF-8 path (C12.19.2026b, 2026-12-20, from Gemini's
 * review). On Windows a narrow path is read in the ANSI code page, not UTF-8, so a preset in
 * a folder with a non-ASCII name (C:\Users\José\...) could not be opened; there the path is
 * widened first. A path that is not valid UTF-8, or holds a NUL, opens nothing. Making UTF-8
 * the whole process's code page in the manifest would also do it, but it would change it for
 * the third-party DLLs loaded into the screen saver too, the ASIO drivers among them, and does
 * nothing before Windows 10 1903. A stream that could not be opened is returned failed. */
#if defined(_WIN32)
bool Utf8PathToWide(const std::string& utf8Path, std::wstring& wideOut) {
    if (utf8Path.empty() || utf8Path.size() > static_cast<size_t>(INT_MAX) ||
        utf8Path.find('\0') != std::string::npos) {
        return false;
    }
    const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path.data(),
                                        static_cast<int>(utf8Path.size()), nullptr, 0);
    if (len <= 0) return false;
    wideOut.resize(static_cast<size_t>(len));
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Path.data(),
                            static_cast<int>(utf8Path.size()), &wideOut[0], len) != len) {
        wideOut.clear();
        return false;
    }
    return true;
}
#endif

std::ifstream OpenInFile(const std::string& utf8Path) {
#if defined(_WIN32)
    std::wstring widePath;
    if (Utf8PathToWide(utf8Path, widePath)) return std::ifstream(widePath.c_str(), std::ios::binary);
    std::ifstream failed;
    failed.setstate(std::ios::failbit);
    return failed;
#else
    return std::ifstream(utf8Path, std::ios::binary);
#endif
}

std::ofstream OpenOutFile(const std::string& utf8Path) {
#if defined(_WIN32)
    std::wstring widePath;
    if (Utf8PathToWide(utf8Path, widePath)) return std::ofstream(widePath.c_str(), std::ios::binary | std::ios::trunc);
    std::ofstream failed;
    failed.setstate(std::ios::failbit);
    return failed;
#else
    return std::ofstream(utf8Path, std::ios::binary | std::ios::trunc);
#endif
}

} // namespace

/* FlurryPresetToJson — serializes a preset to a human-readable JSON string.
 * The "format" and "version" sentinel fields are written first so that
 * FlurryPresetFromJson can reject clipboard text that isn't a preset before
 * attempting to parse numeric fields. */
std::string FlurryPresetToJson(const FlurryCustomPresetData& data) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());   // a '.' whatever the global locale (see ExtractJsonNumber)
    oss << std::fixed << std::setprecision(3);
    oss << "{\n"
        << "  \"format\": \"ModernFlurryPreset\",\n"
        << "  \"version\": 1,\n"
        << "  \"name\": \"" << EscapeJsonString(data.name) << "\",\n"
        << "  \"colorMode\": " << data.colorMode << ",\n"
        << "  \"streams\": " << data.streams << ",\n"
        << "  \"thickness\": " << data.thickness << ",\n"
        << "  \"rotSpeed\": " << data.rotSpeed << ",\n"
        << "  \"brightness\": " << data.brightness << "\n"
        << "}\n";
    return oss.str();
}

/* FlurryPresetFromJson — deserializes and validates a preset JSON string.
 * Validation order: format sentinel → version → required numeric fields.
 * All numeric fields are clamped to their legal ranges before being written to
 * `out`, so a hand-edited or corrupted preset cannot produce a crash in the
 * simulation (e.g. negative streams, NaN brightness). */
bool FlurryPresetFromJson(const std::string& json, FlurryCustomPresetData& out, std::string& errorOut) {
    std::string fmt;
    if (!ExtractJsonString(json, "format", fmt) || fmt != "ModernFlurryPreset") {
        errorOut = "Invalid preset file: missing or unrecognized \"format\" field.";
        return false;
    }

    double version = 0.0;
    if (!ExtractJsonNumber(json, "version", version) || static_cast<int>(version) != 1) {
        errorOut = "Unsupported preset version.";
        return false;
    }

    FlurryCustomPresetData parsed;
    ExtractJsonString(json, "name", parsed.name);

    double colorMode = 0.0, streams = 0.0, thickness = 0.0, rotSpeed = 0.0, brightness = 0.0;
    if (!ExtractJsonNumber(json, "colorMode", colorMode) ||
        !ExtractJsonNumber(json, "streams", streams) ||
        !ExtractJsonNumber(json, "thickness", thickness) ||
        !ExtractJsonNumber(json, "rotSpeed", rotSpeed) ||
        !ExtractJsonNumber(json, "brightness", brightness)) {
        errorOut = "Preset file is missing one or more required numeric fields.";
        return false;
    }

    parsed.colorMode  = ClampVal(static_cast<int>(std::llround(colorMode)), 0, 12);
    parsed.streams    = ClampVal(static_cast<int>(std::llround(streams)), 1, 64);
    parsed.thickness  = ClampVal(thickness, 10.0, 20000.0);
    parsed.rotSpeed   = ClampVal(rotSpeed, 0.0, 20.0);
    parsed.brightness = ClampVal(brightness, 0.05, 10.0);

    out = parsed;
    return true;
}

/* FlurrySavePresetFile — writes JSON to a UTF-8 file path (Windows only in practice).
 * On macOS, NSSavePanel is blocked inside legacyScreenSaver.appex, so the clipboard
 * path (FlurryPresetToJson → NSPasteboard) is used instead of this function. */
bool FlurrySavePresetFile(const std::string& utf8Path, const FlurryCustomPresetData& data, std::string& errorOut) {
    std::ofstream ofs = OpenOutFile(utf8Path);
    if (!ofs) {
        errorOut = "Could not open file for writing.";
        return false;
    }
    const std::string payload = FlurryPresetToJson(data);
    ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    if (!ofs.good()) {
        errorOut = "Failed while writing preset file.";
        return false;
    }
    return true;
}

/* FlurryLoadPresetFile — reads a UTF-8 JSON file and delegates to FlurryPresetFromJson. */
bool FlurryLoadPresetFile(const std::string& utf8Path, FlurryCustomPresetData& out, std::string& errorOut) {
    std::ifstream ifs = OpenInFile(utf8Path);
    if (!ifs) {
        errorOut = "Could not open file for reading.";
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return FlurryPresetFromJson(oss.str(), out, errorOut);
}

/* FlurryModernPresetToJson — a modern preset's panel values, under the sliders' own
 * labels from FlurryModernTuning.h, so a person can read and edit the file. */
std::string FlurryModernPresetToJson(const FlurryModernPresetData& data) {
    const int m = FlurryModern::ModernPresetIndexForKey(data.presetKey.c_str());
    if (m < 0) return std::string();
    const FlurryModern::ModernPresetEntry& entry = FlurryModern::kModernPresets[m];
    const FlurryModern::ModernTuningSpec& spec = FlurryModern::GetModernTuningSpec(entry.id);

    std::ostringstream oss;
    oss.imbue(std::locale::classic());   // as in FlurryPresetToJson
    oss << std::fixed << std::setprecision(3);
    oss << "{\n"
        << "  \"format\": \"ModernFlurryPreset\",\n"
        << "  \"version\": 1,\n"
        << "  \"preset\": \"" << EscapeJsonString(entry.storageKey) << "\",\n"
        << "  \"name\": \"" << EscapeJsonString(entry.displayName) << "\"";
    for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) {
        oss << ",\n  \"" << EscapeJsonString(spec.slots[i].label) << "\": "
            << FlurryModern::SnapTuningValue(spec.slots[i], data.values[i]);
    }
    oss << "\n}\n";
    return oss.str();
}

/* FlurryModernPresetFromJson — the same sentinel and version checks as a Custom preset,
 * then the "preset" field, which a Custom preset does not have. The key is matched
 * ignoring case; each value is found under its slider's label, takes the preset's
 * default if missing, and is clamped and snapped as the slider would. */
bool FlurryModernPresetFromJson(const std::string& json, FlurryModernPresetData& out, std::string& errorOut) {
    std::string fmt;
    if (!ExtractJsonString(json, "format", fmt) || fmt != "ModernFlurryPreset") {
        errorOut = "Invalid preset file: missing or unrecognized \"format\" field.";
        return false;
    }
    double version = 0.0;
    if (!ExtractJsonNumber(json, "version", version) || static_cast<int>(version) != 1) {
        errorOut = "Unsupported preset version.";
        return false;
    }
    std::string key;
    if (!ExtractJsonString(json, "preset", key)) {
        errorOut = "Not a modern preset: there is no \"preset\" field.";
        return false;
    }
    const int m = FlurryModern::ModernPresetIndexForKey(key.c_str());
    if (m < 0) {
        errorOut = "Unknown modern preset \"" + key + "\".";
        return false;
    }
    const FlurryModern::ModernPresetEntry& entry = FlurryModern::kModernPresets[m];
    const FlurryModern::ModernTuningSpec& spec = FlurryModern::GetModernTuningSpec(entry.id);

    FlurryModernPresetData parsed;
    parsed.presetKey = entry.storageKey;
    for (int i = 0; i < FlurryModern::kModernTuningSlots; ++i) {
        const FlurryModern::ModernTuningSlot& slot = spec.slots[i];
        double v = 0.0;
        parsed.values[i] = ExtractJsonNumber(json, slot.label, v)
            ? FlurryModern::SnapTuningValue(slot, static_cast<float>(v))
            : slot.defaultValue;
    }
    out = parsed;
    return true;
}

bool FlurrySaveTextFile(const std::string& utf8Path, const std::string& text, std::string& errorOut) {
    std::ofstream ofs = OpenOutFile(utf8Path);
    if (!ofs) {
        errorOut = "Could not open file for writing.";
        return false;
    }
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!ofs.good()) {
        errorOut = "Failed while writing preset file.";
        return false;
    }
    return true;
}

bool FlurryLoadTextFile(const std::string& utf8Path, std::string& textOut, std::string& errorOut) {
    std::ifstream ifs = OpenInFile(utf8Path);
    if (!ifs) {
        errorOut = "Could not open file for reading.";
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    textOut = oss.str();
    return true;
}
