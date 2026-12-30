// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fss::compat {
namespace detail {

constexpr std::size_t kMaxSettingsBytes = 2u * 1024u * 1024u;
constexpr int kMaxJsonDepth = 32;

inline void SkipWs(std::string_view s, std::size_t& i) noexcept {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
}

inline std::optional<std::string> ParseString(std::string_view s, std::size_t& i) {
    SkipWs(s, i);
    if (i >= s.size() || s[i] != '"') return std::nullopt;
    ++i;
    std::string out;
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '"') return out;
        if (c == '\\') {
            if (i >= s.size()) return std::nullopt;
            const char e = s[i++];
            switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u':
                if (i + 4 > s.size()) return std::nullopt;
                i += 4;
                out.push_back('?');
                break;
            default:
                out.push_back(e);
                break;
            }
        } else {
            out.push_back(c);
        }
    }
    return std::nullopt;
}

inline bool SkipValue(std::string_view s, std::size_t& i, int depth = 0) noexcept {
    if (depth > kMaxJsonDepth) return false;
    SkipWs(s, i);
    if (i >= s.size()) return false;
    const char c = s[i];
    if (c == '"') {
        ++i;
        while (i < s.size()) {
            const char ch = s[i++];
            if (ch == '"') return true;
            if (ch == '\\') {
                if (i >= s.size()) return false;
                ++i;
            }
        }
        return false;
    }
    if (c == '{') {
        ++i;
        SkipWs(s, i);
        if (i < s.size() && s[i] == '}') {
            ++i;
            return true;
        }
        for (;;) {
            if (!SkipValue(s, i, depth + 1)) return false;
            SkipWs(s, i);
            if (i >= s.size() || s[i] != ':') return false;
            ++i;
            if (!SkipValue(s, i, depth + 1)) return false;
            SkipWs(s, i);
            if (i >= s.size()) return false;
            if (s[i] == '}') {
                ++i;
                return true;
            }
            if (s[i] != ',') return false;
            ++i;
        }
    }
    if (c == '[') {
        ++i;
        SkipWs(s, i);
        if (i < s.size() && s[i] == ']') {
            ++i;
            return true;
        }
        for (;;) {
            if (!SkipValue(s, i, depth + 1)) return false;
            SkipWs(s, i);
            if (i >= s.size()) return false;
            if (s[i] == ']') {
                ++i;
                return true;
            }
            if (s[i] != ',') return false;
            ++i;
        }
    }
    const std::size_t start = i;
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' && s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n') ++i;
    return i > start;
}

inline std::string_view TrimJson(std::string_view s) noexcept {
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF && static_cast<unsigned char>(s[1]) == 0xBB && static_cast<unsigned char>(s[2]) == 0xBF)
        s.remove_prefix(3);
    std::size_t i = 0;
    SkipWs(s, i);
    s.remove_prefix(i);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

// Finds the value slice for the last top-level member in `obj` whose key matches `keyA` or `keyB`.
inline std::optional<std::string_view> FindMember(std::string_view obj, std::string_view keyA, std::string_view keyB = {}) {
    obj = TrimJson(obj);
    std::size_t i = 0;
    if (obj.empty() || obj[0] != '{') return std::nullopt;
    ++i;
    SkipWs(obj, i);
    if (i < obj.size() && obj[i] == '}') return std::nullopt;
    std::optional<std::string_view> found;
    for (;;) {
        const auto key = ParseString(obj, i);
        if (!key) return found;
        SkipWs(obj, i);
        if (i >= obj.size() || obj[i] != ':') return found;
        ++i;
        SkipWs(obj, i);
        const std::size_t start = i;
        if (!SkipValue(obj, i)) return found;
        const std::size_t end = i;
        if (*key == keyA || (!keyB.empty() && *key == keyB)) found = obj.substr(start, end - start);
        SkipWs(obj, i);
        if (i >= obj.size()) return found;
        if (obj[i] == '}') return found;
        if (obj[i] != ',') return found;
        ++i;
    }
}

inline std::optional<bool> ParseBool(std::string_view val) noexcept {
    val = TrimJson(val);
    if (val == "true") return true;
    if (val == "false") return false;
    if (val.empty()) return std::nullopt;
    std::size_t i = (val[0] == '-' || val[0] == '+') ? 1 : 0;
    if (i >= val.size()) return std::nullopt;
    bool nonZero = false;
    for (; i < val.size(); ++i) {
        if (val[i] < '0' || val[i] > '9') return std::nullopt;
        if (val[i] != '0') nonZero = true;
    }
    return nonZero;
}

inline std::vector<std::string> ParseStringArray(std::string_view arr) {
    arr = TrimJson(arr);
    std::vector<std::string> out;
    if (arr.empty() || arr[0] != '[') return out;
    std::size_t i = 1;
    SkipWs(arr, i);
    if (i < arr.size() && arr[i] == ']') return out;
    for (;;) {
        if (auto item = ParseString(arr, i)) {
            out.push_back(std::move(*item));
        } else {
            if (!SkipValue(arr, i)) return out;
        }
        SkipWs(arr, i);
        if (i >= arr.size() || arr[i] == ']') return out;
        if (arr[i] != ',') return out;
        ++i;
    }
}

inline std::optional<std::string> ReadFileBounded(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return std::nullopt;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > kMaxSettingsBytes) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::string text(static_cast<std::size_t>(size), '\0');
    in.read(text.data(), static_cast<std::streamsize>(size));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return text;
}

inline bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

inline bool EndsWithIgnoreCase(std::string_view s, std::string_view suffix) noexcept {
    return s.size() >= suffix.size() && EqualsIgnoreCase(s.substr(s.size() - suffix.size()), suffix);
}

inline bool SafePackId(std::string_view id) noexcept {
    if (id.empty() || id == "." || id == "..") return false;
    for (const char c : id)
        if (c == '/' || c == '\\' || c == ':' || c == '\0') return false;
    return id.find("..") == std::string_view::npos;
}

inline bool MetadataEnabled(std::string_view root) {
    const auto meta = FindMember(root, "_metadata");
    if (!meta) return true;
    const auto enabled = FindMember(*meta, "enabled");
    if (!enabled) return true;
    return ParseBool(*enabled).value_or(true);
}

struct LocalShadowsState {
    bool enabled = false;
    bool disabledAtBoot = false;
    std::string source;
};

inline void ApplyFeatureObject(std::string_view featureObj, std::string_view label, LocalShadowsState& state) {
    if (const auto v = FindMember(featureObj, "EnableLocalShadows")) {
        if (const auto b = ParseBool(*v)) {
            state.enabled = *b;
            state.source = std::string(label);
        }
    }
}

inline std::string PathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

inline std::filesystem::path Utf8ToPath(std::string_view s) {
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

inline void ApplyRootObject(std::string_view root, std::string_view label, LocalShadowsState& state) {
    if (const auto dab = FindMember(root, "Disable at Boot")) {
        for (const auto key : {std::string_view("Light Limit Fix"), std::string_view("LightLimitFix")}) {
            if (const auto v = FindMember(*dab, key)) {
                if (const auto b = ParseBool(*v)) state.disabledAtBoot = *b;
            }
        }
    }
    for (const auto key : {std::string_view("Light Limit Fix"), std::string_view("LightLimitFix")}) {
        if (const auto llf = FindMember(root, key)) ApplyFeatureObject(*llf, label, state);
    }
}

inline std::vector<std::filesystem::path> SortedJsonFiles(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const auto name = PathToUtf8(entry.path().filename());
        if (name.empty() || name[0] == '.' || name[0] == '~') continue;
        if (!EndsWithIgnoreCase(name, ".json")) continue;
        files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    return files;
}

inline std::vector<std::string> ReadBaselinePackIds(std::string_view presetsObj) {
    if (const auto order = FindMember(presetsObj, "baselinePackOrder")) {
        auto ids = ParseStringArray(*order);
        if (!ids.empty()) return ids;
    }
    if (const auto ids = FindMember(presetsObj, "baselinePackIds")) return ParseStringArray(*ids);
    return {};
}

}  // namespace detail

struct LocalShadowsResult {
    bool enabled = false;
    std::string source;
};

// Resolves Community Shaders / Bottled Shaders' LightLimitFix EnableLocalShadows across its actual config layers:
// SettingsDefault.json -> SettingsUser.json -> Overrides + Overrides/User (non-Bottled) -> enabled Presets/*/Baseline + edits.
inline LocalShadowsResult ResolveCsLocalShadows(const std::filesystem::path& csDir, bool bottled) {
    using namespace detail;
    LocalShadowsState state{};

    // 1. Default settings
    if (const auto text = ReadFileBounded(csDir / L"SettingsDefault.json")) ApplyRootObject(*text, "SettingsDefault.json", state);

    // 2. User settings
    const auto userText = ReadFileBounded(csDir / L"SettingsUser.json");
    if (userText) ApplyRootObject(*userText, "SettingsUser.json", state);

    // 3. Legacy/CS Overrides (Bottled 2.0.x ignores Overrides/ in favor of Baseline packs)
    if (!bottled) {
        const auto overridesDir = csDir / L"Overrides";
        const auto files = SortedJsonFiles(overridesDir);
        for (const auto& file : files) {
            const auto stem = PathToUtf8(file.stem());
            if (!EndsWithIgnoreCase(stem, "_Global") || stem.size() <= 7) continue;
            if (const auto text = ReadFileBounded(file); text && MetadataEnabled(*text))
                ApplyRootObject(*text, "Overrides/" + PathToUtf8(file.filename()), state);
        }
        if (const auto text = ReadFileBounded(overridesDir / L"User" / L"Global.user.json"))
            ApplyRootObject(*text, "Overrides/User/Global.user.json", state);

        for (const auto& file : files) {
            const auto stem = PathToUtf8(file.stem());
            const auto sep = stem.rfind('_');
            if (sep == std::string::npos || sep == 0) continue;
            const auto feature = std::string_view(stem).substr(sep + 1);
            if (!EqualsIgnoreCase(feature, "LightLimitFix") && !EqualsIgnoreCase(feature, "Light Limit Fix")) continue;
            if (const auto text = ReadFileBounded(file); text && MetadataEnabled(*text))
                ApplyFeatureObject(*text, "Overrides/" + PathToUtf8(file.filename()), state);
        }
        if (const auto text = ReadFileBounded(overridesDir / L"User" / L"LightLimitFix.user.json"))
            ApplyFeatureObject(*text, "Overrides/User/LightLimitFix.user.json", state);
    }

    // 4. Enabled Baseline preset packs (Bottled Shaders 2.0.x / Open Shaders) + user delta edits on top
    std::vector<std::string> baselinePacks;
    std::optional<std::string_view> presetsObj;
    if (userText) {
        presetsObj = FindMember(*userText, "Presets");
        if (presetsObj) baselinePacks = ReadBaselinePackIds(*presetsObj);
    }
    if (baselinePacks.empty()) {
        if (const auto activeText = ReadFileBounded(csDir / L"Presets" / L"_active.json"))
            baselinePacks = ReadBaselinePackIds(*activeText);
    }
    for (const auto& packId : baselinePacks) {
        if (!SafePackId(packId)) continue;
        const auto baselineDir = csDir / L"Presets" / Utf8ToPath(packId) / L"Baseline";
        for (const auto& file : SortedJsonFiles(baselineDir)) {
            const auto stem = PathToUtf8(file.stem());
            const bool match = EqualsIgnoreCase(stem, "LightLimitFix") || EndsWithIgnoreCase(stem, "_LightLimitFix");
            if (!match) continue;
            if (const auto text = ReadFileBounded(file); text && MetadataEnabled(*text))
                ApplyFeatureObject(*text, "Presets/" + packId + "/Baseline/" + PathToUtf8(file.filename()), state);
        }
    }
    if (presetsObj) {
        if (const auto custom = FindMember(*presetsObj, "baseSettingsCustomizations")) {
            if (const auto edits = FindMember(*custom, "edits")) {
                for (const auto key : {std::string_view("Light Limit Fix"), std::string_view("LightLimitFix")}) {
                    if (const auto llf = FindMember(*edits, key)) ApplyFeatureObject(*llf, "SettingsUser.json (Presets edits)", state);
                }
            }
        }
    }

    if (state.disabledAtBoot) return {false, "Disable at Boot"};
    return {state.enabled, std::move(state.source)};
}

}  // namespace fss::compat
