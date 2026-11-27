// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "Menu.h"

#include "Settings.h"
#include "SunCascades.h"

#include "SKSEMenuFramework.h"

namespace fss::menu {
namespace {
constexpr std::array<int, 4> resolutions{1024, 2048, 4096, 8192};
constexpr const char* resolutionNames[]{"1024", "2048", "4096", "8192"};

RE::Setting* GameSetting(const char* name) {
    auto* prefs = RE::INIPrefSettingCollection::GetSingleton();
    if (auto* found = prefs ? prefs->GetSetting(name) : nullptr) return found;
    auto* ini = RE::INISettingCollection::GetSingleton();
    return ini ? ini->GetSetting(name) : nullptr;
}

// Into SkyrimPrefs.ini where the game read it (Mod Organizer sends the write to the profile's copy). The game's own
// writer only works while it holds the file open, so the line is written directly.
void SavePref(const char* key, const std::string& value) {
    auto* prefs = RE::INIPrefSettingCollection::GetSingleton();
    if (!prefs || !prefs->subKey[0]) return;
    WritePrivateProfileStringA("Display", key, value.c_str(), prefs->subKey);
}

// The engine copies the shadow distance into its own variable when a cell loads (SE 98978 / AE 105631: the exterior or
// interior distance, by the flag, and its square); called again, a new distance applies at once.
void ApplyShadowDistance(float distance) {
    if (auto* setting = GameSetting("fShadowDistance:Display")) setting->SetFloat(distance);
    const auto* player = RE::PlayerCharacter::GetSingleton();
    const auto* cell = player ? player->GetParentCell() : nullptr;
    using UpdateFn = void (*)(bool interior);
    static REL::Relocation<UpdateFn> update{RELOCATION_ID(98978, 105631)};
    update(cell && cell->IsInteriorCell());
}

struct Values {
    int cascades{2};
    int distance{8000};
    int resolution{2};  // index into resolutions
};
Values now, atStart;
bool read = false;

void Read() {
    if (const auto* s = GameSetting("iNumSplits:Display")) now.cascades = std::clamp(s->GetInteger(), 1, 4);
    if (const auto* s = GameSetting("fShadowDistance:Display")) now.distance = std::clamp(static_cast<int>(s->GetFloat()), 1000, 15000);
    if (const auto* s = GameSetting("iShadowMapResolution:Display")) {
        const auto value = s->GetInteger();
        now.resolution = value <= 1024 ? 0 : value <= 2048 ? 1 : value <= 4096 ? 2 : 3;
    }
    atStart = now;
    read = true;
}

void __stdcall Render() {
    if (!read) Read();

    ImGui::SeparatorText("Faster Shadows");
    if (sun::Installed()) {
        bool on = sun::LiveEnabled();
        if (ImGui::Checkbox("Enabled", &on) && on != sun::LiveEnabled()) {
            sun::Toggle();
            SaveSetting(L"General", L"Enabled", on ? L"1" : L"0");
        }
        ImGui::TextDisabled("Switches every part of Faster Shadows at once, right away.");
    } else {
        ImGui::TextWrapped("Faster Shadows is off ([General] Enabled=0 in FasterShadows.ini). Set it to 1 and restart the game to use it.");
    }

    ImGui::SeparatorText("Game shadow settings");
    ImGui::SliderInt("Shadow cascades", &now.cascades, 1, 4);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        if (auto* setting = GameSetting("iNumSplits:Display")) setting->SetInteger(now.cascades);
        SavePref("iNumSplits", std::to_string(now.cascades));
    }
    ImGui::TextDisabled("Shadow maps from near to far; the game's own presets use 2. 4 cascades may be buggy.");

    ImGui::SliderInt("Shadow distance", &now.distance, 1000, 15000);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ApplyShadowDistance(static_cast<float>(now.distance));
        SavePref("fShadowDistance", std::format("{:.4f}", static_cast<float>(now.distance)));
    }
    ImGui::TextDisabled("How far out the sun casts shadows. Applies right away.");

    if (ImGui::Combo("Shadow map resolution", &now.resolution, resolutionNames, static_cast<int>(std::size(resolutionNames)))) {
        if (auto* setting = GameSetting("iShadowMapResolution:Display")) setting->SetInteger(resolutions[now.resolution]);
        SavePref("iShadowMapResolution", std::to_string(resolutions[now.resolution]));
    }
    ImGui::TextDisabled("Sharper shadows at higher values, at a cost on the graphics card; 8192 needs a lot of video memory.");

    if (now.cascades != atStart.cascades || now.resolution != atStart.resolution)
        ImGui::TextWrapped("Restart the game for the new number of cascades or shadow map resolution to take effect.");
    ImGui::TextDisabled("Saved in SkyrimPrefs.ini.");
}
}  // namespace

void Register() {
    if (!SKSEMenuFramework::IsInstalled()) return;
    SKSEMenuFramework::SetSection("Faster Shadows");
    SKSEMenuFramework::AddSectionItem("Settings", Render);
    logger::info("Settings page added to SKSE Menu Framework");
}
}  // namespace fss::menu
