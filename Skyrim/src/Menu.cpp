// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "Menu.h"

#include "FrameClock.h"
#include "LampShadows.h"
#include "RainOcclusion.h"
#include "Settings.h"
#include "SunCascades.h"

#include "SKSEMenuFramework.h"

namespace fss::menu {
namespace {
RE::Setting* GameSetting(const char* name) {
    auto* prefs = RE::INIPrefSettingCollection::GetSingleton();
    if (auto* found = prefs ? prefs->GetSetting(name) : nullptr) return found;
    auto* ini = RE::INISettingCollection::GetSingleton();
    return ini ? ini->GetSetting(name) : nullptr;
}

const char* PrefsPath() {
    auto* prefs = RE::INIPrefSettingCollection::GetSingleton();
    return prefs && prefs->subKey[0] ? prefs->subKey : nullptr;
}

std::string saveError;  // why the last change did not reach SkyrimPrefs.ini (empty when it did)

// Into SkyrimPrefs.ini where the game read it (Mod Organizer sends the write to the profile's copy). The game's own
// writer only works while it holds the file open, so the line is written directly, then read back.
void SavePref(const char* key, const std::string& value) {
    const char* path = PrefsPath();
    if (!path) {
        saveError = "the game did not say where SkyrimPrefs.ini is";
    } else if (!WritePrivateProfileStringA("Display", key, value.c_str(), path)) {
        const auto error = GetLastError();
        const auto attributes = GetFileAttributesA(path);
        saveError = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) ? "the file is read-only"
                    : error == ERROR_ACCESS_DENIED                                                   ? "Windows denied access to the file"
                                                                                                     : std::format("Windows error {}", error);
    } else {
        char back[64]{};
        GetPrivateProfileStringA("Display", key, "", back, sizeof(back), path);
        saveError = value == back ? std::string() : std::format("it reads back as '{}'", back);
    }
    if (saveError.empty()) logger::info("Settings page: {}={} saved in {}", key, value, path);
    else logger::warn("Settings page: {}={} not saved in {}: {}", key, value, path ? path : "SkyrimPrefs.ini", saveError);
}

// The engine copies the shadow distance into its own variable when a cell loads (SE 98978 / AE 105631: the exterior or
// interior distance, by the flag, and its square); called again on the main thread, a new distance applies at once.
void ApplyShadowDistance(float distance) {
    auto* tasks = SKSE::GetTaskInterface();
    const auto apply = [distance] {
        if (auto* setting = GameSetting("fShadowDistance:Display")) setting->SetFloat(distance);
        if (REL::Module::IsVR()) return;  // the update function is not mapped for Skyrim VR here: the new distance applies at the next start
        const auto* player = RE::PlayerCharacter::GetSingleton();
        const auto* cell = player ? player->GetParentCell() : nullptr;
        using UpdateFn = void (*)(bool interior);
        static REL::Relocation<UpdateFn> update{RELOCATION_ID(98978, 105631)};
        update(cell && cell->IsInteriorCell());
    };
    if (tasks) tasks->AddTask(apply);
    else apply();
}

struct Values {
    int distance{8000};
    int resolution{4096};
    int lampResolution{2048};  // [LampShadows] MaxResolution, 0: the sun's
};
Values now, atStart;
bool read = false;
int fileResolution = 0;  // SkyrimPrefs.ini's at the start

void Read() {
    if (const auto* s = GameSetting("fShadowDistance:Display")) now.distance = std::clamp(static_cast<int>(s->GetFloat()), 1000, 15000);
    if (const auto* s = GameSetting("iShadowMapResolution:Display")) now.resolution = s->GetInteger();
    if (const char* path = PrefsPath()) fileResolution = static_cast<int>(GetPrivateProfileIntA("Display", "iShadowMapResolution", 0, path));
    now.lampResolution = static_cast<int>(GetSettings().lampMaxResolution);
    atStart = now;
    read = true;
}

// A dropdown of sizes. A size an .ini file set that the list does not offer shows as it is until another is picked.
bool SizeCombo(const char* label, int& size, std::initializer_list<int> sizes, const char* zeroName = nullptr) {
    const auto name = [zeroName](int value) { return value == 0 && zeroName ? std::string(zeroName) : std::to_string(value); };
    bool changed = false;
    if (ImGui::BeginCombo(label, name(size).c_str())) {
        for (const int value : sizes) {
            const bool selected = value == size;
            if (ImGui::Selectable(name(value).c_str(), selected) && !selected) {
                size = value;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

// One part's switch: live while the part is installed, otherwise only saved for the next start.
void PartSwitch(const char* label, bool installed, bool live, bool configured, void (*apply)(bool), const wchar_t* section, const wchar_t* key,
                const wchar_t* onValue, const wchar_t* offValue, const char* help) {
    static std::map<std::string, bool> saved;  // a part that is not installed shows what was saved for the next start
    bool on = installed ? live : (saved.contains(label) ? saved[label] : configured);
    if (ImGui::Checkbox(label, &on)) {
        if (installed) apply(on);
        else saved[label] = on;
        SaveSetting(section, key, on ? onValue : offValue);
    }
    ImGui::TextDisabled("%s", installed ? help : "Takes effect after a restart.");
}

const wchar_t* RainOnValue() {
    static std::wstring value;
    const auto n = GetSettings().rainMapFrames;
    value = std::to_wstring(n > 1 ? n : 3u);
    return value.c_str();
}

struct Part {
    const char* name;
    bool (*installed)();
    bool (*live)();
    void (*apply)(bool);
    const wchar_t *section, *key, *offValue;
    const wchar_t* OnValue() const {
        const auto& s = GetSettings();
        if (std::wstring_view(key) == L"Reuse") return s.lampAuto ? L"2" : s.lampAlways ? L"3" : L"1";
        return std::wstring_view(key) == L"MapFrames" ? RainOnValue() : L"1";
    }
};
const Part parts[]{
    {"cascades", [] { return sun::Installed(); }, &sun::CascadesLive, &sun::SetCascadesLive, L"SunShadows", L"CascadeCadence", L"0"},
    {"mask", [] { return sun::MaskAvailable(); }, &sun::MaskLive, &sun::SetMaskLive, L"SunShadows", L"ReceiverMask", L"0"},
    {"lamps", [] { return lamps::Installed(); }, [] { return lamps::Live(); }, [](bool on) { lamps::SetLive(on); }, L"LampShadows", L"Reuse", L"0"},
    {"rain", [] { return rain::Installed(); }, [] { return rain::Live(); }, [](bool on) { rain::SetLive(on); }, L"RainOcclusion", L"MapFrames", L"1"},
};

void __stdcall Render() {
    if (!read) Read();

    ImGui::SeparatorText("Faster Shadows");
    if (sun::Installed()) {
        bool on = sun::LiveEnabled();
        if (ImGui::Checkbox("Enabled", &on) && on != sun::LiveEnabled()) {
            sun::SetLiveEnabled(on);
            SaveSetting(L"General", L"Enabled", on ? L"1" : L"0");
        }
        ImGui::TextDisabled("Switches every part of Faster Shadows at once, right away.");

        const auto& s = GetSettings();
        ImGui::SeparatorText("Parts");
        PartSwitch("Staggered sun cascades", true, sun::CascadesLive(), s.cascadeCadence, &sun::SetCascadesLive, L"SunShadows", L"CascadeCadence",
                   L"1", L"0", "The far sun shadows update every few frames instead of every frame.");
        if (sun::MaskAvailable())
            PartSwitch("Hidden-caster culling", true, sun::MaskLive(), true, &sun::SetMaskLive, L"SunShadows", L"ReceiverMask", L"1", L"0",
                       "While you stand still, things whose shadow cannot land on anything you see stay out of the sun's shadows.");
        if (REL::Module::IsVR() && !lamps::Installed())  // VR: opt-in through [VR] LampReuse
            PartSwitch("Lamp shadow reuse", false, false, false, nullptr, L"VR", L"LampReuse", L"1", L"0", "");
        else if (lamps::Installed() || !s.lampReuse)
            PartSwitch("Lamp shadow reuse", lamps::Installed(), lamps::Live(), s.lampReuse, &lamps::SetLive, L"LampShadows", L"Reuse",
                       s.lampAuto ? L"2" : s.lampAlways ? L"3" : L"1", L"0", "Still torches, fires and lanterns keep a copy of the shadows of things that do not move.");
        else
            ImGui::TextDisabled("Lamp shadow reuse is left to another mod (see FasterShadows.log).");
        if (rain::Installed() || s.rainMapFrames <= 1)
            PartSwitch("Rain cover map slicing", rain::Installed(), rain::Live(), s.rainMapFrames > 1, &rain::SetLive, L"RainOcclusion", L"MapFrames",
                       RainOnValue(), L"1", "While it rains or snows, the map that keeps rain off under roofs is redrawn every few frames.");
    } else if (!GetSettings().enabled) {
        ImGui::TextWrapped("Faster Shadows is off ([General] Enabled=0 in FasterShadows.ini). Set it to 1 and restart the game to use it.");
    } else {
        ImGui::TextWrapped("Faster Shadows hooks did not install (another mod or unsupported code at a hook site; see FasterShadows.log).");
    }

    ImGui::SeparatorText("Game shadow settings");
    ImGui::SliderInt("Shadow distance", &now.distance, 1000, 15000);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ApplyShadowDistance(static_cast<float>(now.distance));
        SavePref("fShadowDistance", std::format("{:.4f}", static_cast<float>(now.distance)));
    }
    ImGui::TextDisabled(REL::Module::IsVR() ? "How far out the sun casts shadows. Applies after a restart on Skyrim VR."
                                            : "How far out the sun casts shadows. Applies right away.");

    if (SizeCombo("Shadow map resolution", now.resolution, {512, 1024, 2048, 4096})) {
        if (auto* setting = GameSetting("iShadowMapResolution:Display")) setting->SetInteger(now.resolution);
        SavePref("iShadowMapResolution", std::to_string(now.resolution));
    }
    ImGui::TextDisabled("Sharper sun shadows at higher values, at a cost on the graphics card. Saved in SkyrimPrefs.ini.");
    if (!saveError.empty())
        ImGui::TextWrapped("Could not save this in SkyrimPrefs.ini (%s): %s. It will not last after a restart.", PrefsPath() ? PrefsPath() : "path unknown",
                           saveError.c_str());
    else if (fileResolution && atStart.resolution && fileResolution != atStart.resolution)
        ImGui::TextWrapped("SkyrimPrefs.ini has %d, but the game started with %d: a file the game reads after it sets the resolution, such as a "
                           "mod's .ini in the Data folder.",
                           fileResolution, atStart.resolution);

    if (!REL::Module::IsVR()) {  // [LampShadows] MaxResolution applies on SE and AE
        if (SizeCombo("Lamp shadow resolution", now.lampResolution, {512, 1024, 2048, 0}, "Same as the sun"))
            SaveSetting(L"LampShadows", L"MaxResolution", std::to_wstring(now.lampResolution).c_str());
        ImGui::TextDisabled("The largest shadow map a torch, fire or lantern gets, never larger than the sun's. 2048 costs about half of 4096.");
        if (lamps::MapSize()) ImGui::TextDisabled("Now: lamps %u, sun %u.", lamps::MapSize(), lamps::GameMapSize());
    }

    if (now.resolution != atStart.resolution || now.lampResolution != atStart.lampResolution)
        ImGui::TextWrapped("Restart the game for the new shadow map resolution to take effect.");
}
}  // namespace

void Register() {
    // Refresh the handle after all SKSE plugins have loaded (FasterShadows.dll may load alphabetically before SKSEMenuFramework.dll).
    if (!menuFramework) menuFramework = GetModuleHandleW(L"SKSEMenuFramework");
    if (!menuFramework) return;
    SKSEMenuFramework::SetSection("Faster Shadows");
    SKSEMenuFramework::AddSectionItem("Settings", Render);
    logger::info("Settings page added to SKSE Menu Framework");
}
// The CPU time of the window that just ended over all cores: the game's own and the rest of the machine's, so a window
// that another program slowed down can be told apart.
std::string CpuWindow() {
    static std::uint64_t idleFrom = 0, kernelFrom = 0, userFrom = 0, gameFrom = 0;
    FILETIME idle, kernel, user, created, exited, gameKernel, gameUser;
    if (!GetSystemTimes(&idle, &kernel, &user) || !GetProcessTimes(GetCurrentProcess(), &created, &exited, &gameKernel, &gameUser)) return {};
    const auto value = [](const FILETIME& f) { return (static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    const std::uint64_t i = value(idle), k = value(kernel), u = value(user), g = value(gameKernel) + value(gameUser);
    std::string text;
    if (kernelFrom) {
        const double total = static_cast<double>((k - kernelFrom) + (u - userFrom));  // kernel time includes idle time
        const double busy = total - static_cast<double>(i - idleFrom), game = static_cast<double>(g - gameFrom);
        if (total > 0.0)
            text = std::format("; CPU game {:.1f}%, rest of the machine {:.1f}%", 100.0 * game / total, 100.0 * std::max(busy - game, 0.0) / total);
    }
    idleFrom = i;
    kernelFrom = k;
    userFrom = u;
    gameFrom = g;
    return text;
}
// The window that just ended, timed by the game's presented frames (indoors there are no sun frames to count).
void LogWindow(std::string_view name, bool on) {
    static std::uint64_t windowFrom = 0;
    static std::chrono::steady_clock::time_point windowStart{};
    const auto frame = frames::Count();
    const auto at = std::chrono::steady_clock::now();
    const auto cpu = CpuWindow() + sun::GpuWindow();
    const double seconds = windowStart.time_since_epoch().count() ? std::chrono::duration<double>(at - windowStart).count() : 0.0;
    if (const auto count = frame - windowFrom; seconds > 0.0 && windowFrom && count > 1)
        logger::info("Development toggle: {} {} after a window with it {}: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS){}", name, on ? "on" : "off",
                     on ? "off" : "on", count, seconds, 1000.0 * seconds / count, count / seconds, cpu);
    windowFrom = frame;
    windowStart = at;
}
void TogglePart(std::string_view name) {
    if (name == "accfirst") {  // Skyrim VR timing only, never saved
        bool on = false;
        if (!sun::RequestAccumulateFirst(on)) {
            logger::info("Lab part switch: accfirst needs Skyrim VR's bAccumulateShadowMapsFirst:VR, not found here");
            return;
        }
        LogWindow(name, on);
        logger::info("Lab part switch: accfirst {} (bAccumulateShadowMapsFirst:VR from the next frame)", on ? "on" : "off");
        return;
    }
    if (name == "lampcull") {  // timing experiment only, never saved
        if (!lamps::SkipCullInstalled()) {
            logger::info("Lab part switch: lampcull is not installed here");
            return;
        }
        const bool on = !lamps::SkipCull();
        lamps::SetSkipCull(on);
        LogWindow(name, on);
        logger::info("Lab part switch: lampcull {} (cached lamps {} the game's caster gather)", on ? "on" : "off", on ? "skip" : "run");
        return;
    }
    for (const auto& part : parts) {
        if (name != part.name) continue;
        if (!part.installed()) {
            logger::info("Lab part switch: {} is not installed here", part.name);
            return;
        }
        const bool on = !part.live();
        part.apply(on);
        LogWindow(part.name, on);
        SaveSetting(part.section, part.key, on ? part.OnValue() : part.offValue);
        logger::info("Lab part switch: {} {} (saved {}={})", part.name, on ? "on" : "off", std::filesystem::path(part.key).string(),
                     std::filesystem::path(on ? part.OnValue() : part.offValue).string());
        return;
    }
    logger::warn("Lab part switch: unknown part '{}' (cascades, mask, lamps, rain, lampcull, accfirst)", name);
}
}  // namespace fss::menu
