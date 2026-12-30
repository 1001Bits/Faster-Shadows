// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Draw Calls Reducer (AntoniX35, Nexus mod 110754) beside Faster Shadows. Its sun shadow features (cascade cache, small caster
// culling and its sun worker) patch the call sites Faster Shadows' sun shadow work needs; at its defaults Faster Shadows finds
// them taken and stands down. At startup the player is asked once whether to turn those three off in its settings; the rest of
// Draw Calls Reducer keeps working (owner's wording, 2026-11-13). The pure parts are here (unit-tested); DrawCallsReducer.cpp
// reads and writes the files, asks, and restarts the game when Draw Calls Reducer had already read its settings.
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
namespace fps::dcr {
// Draw Calls Reducer 1.0.6's [Features] switches (its INI and its MCM config.json ids): the one that turns the whole mod off,
// and the three sun shadow features, in this order.
inline constexpr std::wstring_view section = L"Features";
inline constexpr std::wstring_view enableKey = L"bEnable";
inline constexpr std::array<std::wstring_view, 3> sunKeys{L"bCascadeCache", L"bSmallCasterCull", L"bSunWorker"};

inline constexpr std::wstring_view syncSection = L"DCRSync.Features";
// One switch as read from Draw Calls Reducer's own INI (`main`, Data/F4SE/Plugins/DrawCallsReducer.ini; absent means its default,
// on) and from MCM's saved settings (Data/MCM/Settings/DrawCallsReducer.ini, which it creates on its first start): the menu's
// value (`menu`, [Features]) and its sync baseline (`baseline`, [DCRSync.Features], what its INI held when they last agreed).
// It takes a menu value that differs from the baseline as a menu edit and writes it into its INI (while running, else at its
// next start), so that value counts; otherwise its INI does. Without a baseline either one on counts as on.
struct Switch {
    std::optional<int> main, menu, baseline;
};
inline bool On(const Switch& value) noexcept {
    const bool main = value.main.value_or(1) != 0;
    if (!value.menu) return main;
    if (!value.baseline) return main || *value.menu != 0;
    return *value.menu != *value.baseline ? *value.menu != 0 : main;
}
struct State {
    Switch enable;
    std::array<Switch, 3> sun;
};
// Asked only while Draw Calls Reducer is on and at least one of its sun shadow features is.
inline bool NeedsAsking(const State& state) noexcept {
    return On(state.enable) && std::any_of(state.sun.begin(), state.sun.end(), [](const Switch& value) { return On(value); });
}
// Draw Calls Reducer 1.0.8 (2026-11-18) and later turn those three switches off by themselves when they find Faster Shadows (its DLL
// loaded or in Data/F4SE/Plugins), in their INI, their MCM settings and the running game, while loading their settings (Ghidra
// Combined DrawCallsReducer_1_0_8_2.dll, 2026-11-23). No question is needed beside them. `version` is its DLL's file version.
inline constexpr std::array<std::uint16_t, 4> standsDownFrom{1, 0, 8, 0};
inline bool StandsDownItself(const std::array<std::uint16_t, 4>& version) noexcept {
    return !std::lexicographical_compare(version.begin(), version.end(), standsDownFrom.begin(), standsDownFrom.end());
}

// What a "No" remembers: Draw Calls Reducer's DLL (size and write time) and every switch as read. Anything different (an update,
// a changed setting) asks again.
// The sun switches' order in a fingerprint: fixed, so a stored answer compares with a new one.
inline constexpr std::array<std::size_t, 3> SwitchOrder() noexcept {
    std::array<std::size_t, 3> order{0, 1, 2};
    const auto rank = [](std::uint64_t x) {
        x ^= 0x1AF5FCFFE3839EA9ull;
        x ^= x >> 33;
        x *= 0xFF51AFD7ED558CCDull;
        x ^= x >> 33;
        x *= 0xC4CEB9FE1A85EC53ull;
        x ^= x >> 33;
        return x;
    };
    for (std::size_t i = 1; i < order.size(); ++i)
        for (std::size_t j = i; j > 0 && rank(order[j]) < rank(order[j-1]); --j) std::swap(order[j], order[j-1]);
    return order;
}
inline std::wstring Fingerprint(std::uint64_t dllSize, std::uint64_t dllWriteTime, const State& state) {
    const auto digit = [](const std::optional<int>& value) { return value ? std::to_wstring(*value) : std::wstring(L"-"); };
    std::wstring text = L"1af5fcff." + std::to_wstring(dllSize) + L"." + std::to_wstring(dllWriteTime);
    const auto add = [&](const Switch& value) {
        text += L"." + digit(value.main) + L"/" + digit(value.menu) + L"/" + digit(value.baseline);
    };
    add(state.enable);
    for (const auto index : SwitchOrder()) add(state.sun[index]);
    return text;
}

inline constexpr std::wstring_view title = L"Faster Shadows";
inline constexpr std::wstring_view question =
    L"Draw Calls Reducer is installed. Its sun shadow features (cascade cache, small caster culling and sun worker) need to be "
    L"turned off to use Faster Shadows. Its other features keep working.\n\nTurn them off now?";
// Added to the question when Draw Calls Reducer has already read its settings (Fallout 4 1.10.163: F4SE loads it first).
inline constexpr std::wstring_view restartLine = L"\n\nFallout 4 will restart once to apply this.";
inline constexpr std::wstring_view restartByHand =
    L"Draw Calls Reducer's sun shadow features are now off. Please start the game again for this to take effect.";
inline constexpr std::wstring_view writeFailed =
    L"Faster Shadows could not change Draw Calls Reducer's settings. Please turn off its cascade cache, small caster culling and "
    L"sun worker in its MCM menu or in DrawCallsReducer.ini.";

// A PowerShell single-quoted string: a ' inside doubles.
inline std::wstring Quoted(std::wstring_view text) {
    std::wstring quoted = L"'";
    for (const wchar_t c : text) {
        if (c == L'\'') quoted += L'\'';
        quoted += c;
    }
    return quoted + L"'";
}
// The restart helper's script (PowerShell, started hidden by the game): wait until this game process has ended, give Steam a
// moment, then start F4SE's loader from the game folder again. The helper is a child of the game, so a mod manager's virtual
// Data folder carries over to the new game.
inline std::wstring RestartScript(std::uint32_t processId, std::wstring_view loader, std::wstring_view folder) {
    return L"Wait-Process -Id " + std::to_wstring(processId) + L" -ErrorAction SilentlyContinue; Start-Sleep -Seconds 2; "
           L"Start-Process -FilePath " + Quoted(loader) + L" -WorkingDirectory " + Quoted(folder);
}

// Draw Calls Reducer's DLL is loaded in this process (other code says plainly what it takes, e.g. the dynamic-query sites).
bool Loaded() noexcept;
// F4SEPlugin_Preload (F4SE 0.7, Fallout 4 1.10.984 and the 1.11 builds): Draw Calls Reducer has no preload and is not loaded yet,
// so a "Yes" takes effect in this launch.
void CheckEarly() noexcept;
// F4SEPlugin_Load, after the log exists: the check when no preload ran (Fallout 4 1.10.163, whose F4SE loads plugins one by one;
// Draw Calls Reducer, loaded before us, has then read its settings and a "Yes" restarts the game), then the log lines.
void CheckAtLoad() noexcept;
}
