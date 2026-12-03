#include "AppState.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

// The DLL was built against the same contract (see Source.cpp's static_asserts
// and UI.Config's marshalled offsets). These must stay in lockstep.
static_assert(sizeof(UiConfig) == 56, "UiConfig must match ExternalConfig");
static_assert(offsetof(UiConfig, ManualKeys) == 0, "UiConfig.ManualKeys offset");
static_assert(offsetof(UiConfig, Keys) == 8, "UiConfig.Keys offset");
static_assert(offsetof(UiConfig, TargetHz) == 40, "UiConfig.TargetHz offset");
static_assert(offsetof(UiConfig, LegitMode) == 44, "UiConfig.LegitMode offset");
static_assert(offsetof(UiConfig, Greats) == 48, "UiConfig.Greats offset");
static_assert(offsetof(UiConfig, ForceGreats) == 52, "UiConfig.ForceGreats offset");
static_assert(offsetof(UiConfig, ExactTiming) == 53, "UiConfig.ExactTiming offset");

namespace {
    // Characters whose Roblox KeyCode name is not just the upper-cased glyph.
    const std::map<std::string, std::string>& CharNames() {
        static const std::map<std::string, std::string> names {
            { ",", "Comma" },
            { "-", "Minus" },
            { ".", "Period" },
            { "0", "Zero" },
            { "1", "One" },
            { "2", "Two" },
            { "3", "Three" },
            { "4", "Four" },
            { "5", "Five" },
            { "6", "Six" },
            { "7", "Seven" },
            { "8", "Eight" },
            { "9", "Nine" },
            { ";", "Semicolon" },
            { "=", "Equals" },
            { "[", "LeftBracket" },
            { "\\", "BackSlash" },
            { "/", "Slash" },
            { "`", "Backquote" }
        };
        return names;
    }

    std::string Trim(const std::string& value) {
        size_t start = 0, end = value.size();
        while (start < end && std::isspace((unsigned char)value[start]))
            start++;
        while (end > start && std::isspace((unsigned char)value[end - 1]))
            end--;
        return value.substr(start, end - start);
    }

    // Position of the first non-space character after `key":`.
    const char* ValueAfter(const std::string& text, const std::string& key) {
        const std::string needle = "\"" + key + "\"";
        size_t pos = text.find(needle);
        if (pos == std::string::npos)
            return nullptr;
        pos = text.find(':', pos + needle.size());
        if (pos == std::string::npos)
            return nullptr;
        const char* value = text.c_str() + pos + 1;
        while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n')
            value++;
        return value;
    }

    bool ReadBool(const std::string& text, const std::string& key, bool& out) {
        const char* value = ValueAfter(text, key);
        if (!value)
            return false;
        if (strncmp(value, "true", 4) == 0) {
            out = true;
            return true;
        }
        if (strncmp(value, "false", 5) == 0) {
            out = false;
            return true;
        }
        return false;
    }

    bool ReadInt(const std::string& text, const std::string& key, int& out) {
        const char* value = ValueAfter(text, key);
        if (!value)
            return false;
        char* end = nullptr;
        long parsed = strtol(value, &end, 10);
        if (end == value)
            return false;
        out = (int)parsed;
        return true;
    }

    // Reads one JSON string starting at the opening quote. Returns false if the
    // text does not hold a complete, terminated string.
    bool ReadString(const char*& cursor, std::string& out) {
        if (*cursor != '"')
            return false;
        cursor++;
        out.clear();
        while (*cursor && *cursor != '"') {
            if (*cursor == '\\' && cursor[1]) {
                cursor++;
                switch (*cursor) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                default: out += *cursor; break; // \" \\ \/ and anything unknown
                }
                cursor++;
                continue;
            }
            out += *cursor++;
        }
        if (*cursor != '"')
            return false;
        cursor++;
        return true;
    }

    std::string Escape(const std::string& value) {
        std::string out;
        out.reserve(value.size());
        for (char c : value) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out += c; break;
            }
        }
        return out;
    }

    const std::array<std::string, 4>& DefaultKeys() {
        static const std::array<std::string, 4> defaults { "A", "S", "L", "Semicolon" };
        return defaults;
    }
}

std::string KeyToEnum(const std::string& typed) {
    const std::string trimmed = Trim(typed);
    if (trimmed.empty())
        return {};

    auto match = CharNames().find(trimmed);
    if (match != CharNames().end())
        return match->second;

    if (trimmed.size() == 1)
        return std::string(1, (char)std::toupper((unsigned char)trimmed[0]));

    return trimmed;
}

std::string KeyToDisplay(const std::string& stored) {
    for (const auto& entry : CharNames()) {
        if (entry.second == stored)
            return entry.first;
    }
    return stored;
}

std::string SerializeConfig(const AppState& state) {
    std::string out = "{\"ManualKeys\":";
    out += state.ManualKeys ? "true" : "false";
    out += ",\"Keys\":[";
    for (size_t i = 0; i < state.Keys.size(); i++) {
        if (i)
            out += ',';
        out += '"' + Escape(state.Keys[i]) + '"';
    }
    out += "],\"TargetHz\":";
    out += std::to_string(state.TargetHz);
    out += ",\"LegitMode\":";
    out += state.LegitMode ? "true" : "false";
    out += ",\"Greats\":";
    out += std::to_string(state.Greats);
    out += ",\"ForceGreats\":";
    out += state.ForceGreats ? "true" : "false";
    out += ",\"ExactTiming\":";
    out += state.ExactTiming ? "true" : "false";
    out += ",\"MixPerfect\":";
    out += std::to_string(state.MixPerfect);
    out += ",\"MixGreat\":";
    out += std::to_string(state.MixGreat);
    out += ",\"MixOkay\":";
    out += std::to_string(state.MixOkay);
    out += ",\"MixMiss\":";
    out += std::to_string(state.MixMiss);
    out += '}';
    return out;
}

bool DeserializeConfig(const std::string& text, AppState& state) {
    if (Trim(text).empty())
        return false;

    bool any = false;

    bool flag = false;
    if (ReadBool(text, "ManualKeys", flag)) {
        state.ManualKeys = flag;
        any = true;
    }
    if (ReadBool(text, "LegitMode", flag)) {
        state.LegitMode = flag;
        any = true;
    }
    if (ReadBool(text, "ForceGreats", flag)) {
        state.ForceGreats = flag;
        any = true;
    }
    if (ReadBool(text, "ExactTiming", flag)) {
        state.ExactTiming = flag;
        any = true;
    }

    int number = 0;
    if (ReadInt(text, "TargetHz", number)) {
        state.TargetHz = std::clamp(number, 30, 1000);
        any = true;
    }
    if (ReadInt(text, "Greats", number)) {
        state.Greats = std::clamp(number, 0, 50);
        any = true;
    }

    if (ReadInt(text, "MixPerfect", number)) {
        state.MixPerfect = std::clamp(number, 0, 100);
        any = true;
    }
    if (ReadInt(text, "MixGreat", number)) {
        state.MixGreat = std::clamp(number, 0, 100);
        any = true;
    }
    if (ReadInt(text, "MixOkay", number)) {
        state.MixOkay = std::clamp(number, 0, 100);
        any = true;
    }
    if (ReadInt(text, "MixMiss", number)) {
        state.MixMiss = std::clamp(number, 0, 100);
        any = true;
    }

    // Keys is an array of strings. Anything missing keeps the current value.
    const char* cursor = ValueAfter(text, "Keys");
    if (cursor && *cursor == '[') {
        cursor++;
        for (size_t i = 0; i < state.Keys.size(); i++) {
            while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n' || *cursor == ',')
                cursor++;
            if (*cursor == ']' || *cursor == '\0')
                break;
            std::string key;
            if (!ReadString(cursor, key))
                break;
            if (!key.empty())
                state.Keys[i] = KeyToEnum(key);
            any = true;
        }
    }

    return any;
}

bool LoadConfig(const char* path, AppState& state) {
    FILE* file = nullptr;
    if (fopen_s(&file, path, "rb") != 0 || !file)
        return false;

    std::string text;
    char buffer[4096];
    size_t read = 0;
    while ((read = fread(buffer, 1, sizeof(buffer), file)) > 0)
        text.append(buffer, read);
    fclose(file);

    return DeserializeConfig(text, state);
}

void SaveConfig(const char* path, const AppState& state) {
    FILE* file = nullptr;
    if (fopen_s(&file, path, "wb") != 0 || !file)
        return;
    const std::string text = SerializeConfig(state);
    fwrite(text.data(), 1, text.size(), file);
    fclose(file);
}

void BuildExternalConfig(const AppState& state,
                         std::array<std::array<char, 24>, 4>& storage,
                         UiConfig& out) {
    out.ManualKeys = state.ManualKeys;
    out.TargetHz = state.TargetHz;
    out.LegitMode = state.LegitMode;
    out.Greats = state.Greats;
    out.ForceGreats = state.ForceGreats;
    out.ExactTiming = state.ExactTiming;

    for (size_t i = 0; i < storage.size(); i++) {
        std::snprintf(storage[i].data(), storage[i].size(), "%s",
                      i < state.Keys.size() ? state.Keys[i].c_str() : DefaultKeys()[i].c_str());
        out.Keys[i] = storage[i].data();
    }
}
