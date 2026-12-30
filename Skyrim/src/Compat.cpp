// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "Compat.h"
#include "CsLocalShadows.h"
#include "Settings.h"

#include <Windows.h>
#include <thread>

namespace fss::compat {
namespace {
bool Loaded(const wchar_t* name) { return GetModuleHandleW(name) != nullptr; }

bool spsLoaded = false;
bool bottled = false;
bool treeInstancing = false;
bool openShaders = false;
bool csx = false;  // Community Shaders Expanded (ParticleTroned's fork, SE/AE/VR): CommunityShaders.dll too
std::atomic<std::uint32_t> foreign{0};
std::filesystem::file_time_type stamps[2]{};
bool stampsSeen[2]{};

bool FileExists(const std::filesystem::path& path) noexcept {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

// SPS's own reader (SimpleIni GetBoolValue): true/yes/on/1 or false/no/off/0, case-insensitive; anything else keeps the default.
std::optional<bool> IniBool(const std::filesystem::path& path, const wchar_t* section, const wchar_t* key) {
    wchar_t buffer[32]{};
    GetPrivateProfileStringW(section, key, L"", buffer, static_cast<DWORD>(std::size(buffer)), path.wstring().c_str());
    std::wstring value(buffer);
    std::erase_if(value, [](wchar_t c) { return c == L' ' || c == L'\t'; });
    for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
    if (value == L"true" || value == L"yes" || value == L"on" || value == L"1") return true;
    if (value == L"false" || value == L"no" || value == L"off" || value == L"0") return false;
    return std::nullopt;
}

void ReadSps() {
    const auto dir = std::filesystem::current_path() / L"Data" / L"SKSE" / L"Plugins";
    const std::filesystem::path files[2]{dir / L"SPS.ini", dir / L"SPS_User.ini"};
    bool changed = false;
    for (int i = 0; i < 2; ++i) {
        std::error_code error;
        const auto stamp = std::filesystem::last_write_time(files[i], error);
        const bool seen = !error;
        if (seen != stampsSeen[i] || (seen && stamp != stamps[i])) changed = true;
        stampsSeen[i] = seen;
        stamps[i] = seen ? stamp : std::filesystem::file_time_type{};
    }
    static bool first = true;
    if (!changed && !first) return;
    first = false;
    bool farCache = false, allowWithBottled = false;  // SPS 1.0.74 defaults
    for (const auto& file : files) {
        if (!FileExists(file)) continue;
        if (const auto v = IniBool(file, L"FarShadowCache", L"bEnabled")) farCache = *v;
        if (const auto v = IniBool(file, L"FarShadowCache", L"bAllowWithBottledShaders")) allowWithBottled = *v;
    }
    const bool owns = farCache && (!bottled || allowWithBottled);
    const auto mask = owns ? 1u << 1 : 0u;
    if (foreign.exchange(mask) != mask || changed)
        logger::info("SPS far shadow cache {}: cascade 1 {}", owns ? "on" : "off",
                     owns ? "is left to SPS and draws every frame" : "follows the staggered schedule");
}

// Polls SPS's INI files off the render thread so filesystem checks (and MO2 USVFS hooks) never stall a frame.
void StartSpsWatcher() {
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(2s);
            try {
                ReadSps();
            } catch (...) {
                foreign.store(1u << 1, std::memory_order_relaxed);  // unreadable: assume SPS keeps its cascade
            }
        }
    }).detach();
}
}  // namespace

bool BottledShaders() { return bottled; }
bool DeferRenderHooks() { return bottled || treeInstancing; }
bool Csx() { return csx; }
bool OpenShadersAE() { return openShaders && REL::Module::IsAE() && GetSettings().labOpenShadersLate; }

void Detect() {
    spsLoaded = Loaded(L"SPS.dll");
    const bool cs = Loaded(L"CommunityShaders.dll");
    // CSX ships ReverseZ.ini like Open Shaders but has no shadow caster manager of its own; its build manifest tells it apart.
    csx = cs && FileExists("Data/SKSE/Plugins/CSX.BuildManifest.json");
    bottled = cs && !csx && FileExists("Data/Shaders/Features/HiZOcclusion.ini");
    treeInstancing = cs && FileExists("Data/Shaders/Features/TreeInstancing.ini");
    openShaders = cs && !bottled && !csx && (FileExists("Data/Shaders/Features/ReverseZ.ini") ||
                                     FileExists("Data/Shaders/Features/LODShadows.ini"));
    logger::info("Loaded alongside: SPS {}, Community Shaders {}{}{}, ENB {}, Faster Objects {}, Lamplighter {}", spsLoaded ? "yes" : "no", cs ? "yes" : "no",
                 bottled ? " (Bottled Shaders)" : openShaders ? " (Open Shaders)" : csx ? " (Community Shaders Expanded)" : "",
                 treeInstancing ? " + TreeInstancing" : "", Loaded(L"d3d11.dll") && GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "ENBGetSDKVersion") ? "yes" : "no",
                 Loaded(L"SkyrimPrecombines.dll") ? "yes" : "no", Lamplighter() ? "yes" : "no");
    if (spsLoaded && REL::Module::IsAE()) {
        try {
            ReadSps();
        } catch (...) {
            foreign.store(1u << 1, std::memory_order_relaxed);
        }
        StartSpsWatcher();
    }
}

bool Lamplighter() { return Loaded(L"Lamplighter.dll"); }

// Bottled Shaders and the Community Shaders 2.0 test builds (dev, 2026-11) share an experimental local light shadow cache
// (Light Limit Fix, EnableLocalShadows) that draws and caches the lamps' shadows itself.
bool BottledLampCache() {
    if (!bottled && !GetModuleHandleW(L"CommunityShaders.dll")) return false;
    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (ec) return false;
    const auto csDir = cwd / L"Data" / L"SKSE" / L"Plugins" / L"CommunityShaders";
    const auto result = ResolveCsLocalShadows(csDir, bottled);
    const char* name = bottled ? "Bottled Shaders" : "Community Shaders";
    if (result.enabled)
        logger::info("{}'s local light shadows on ({}): lamp shadows are left to it", name, result.source);
    else if (!result.source.empty())
        logger::info("{}'s local light shadows off ({})", name, result.source);
    else
        logger::info("{}'s local light shadows off", name);
    return result.enabled;
}

bool SpsLampCache() {
    if (!spsLoaded || !REL::Module::IsAE()) return false;
    bool cache = true, allowWithBottled = false;  // SPS 1.0.74 defaults
    const auto dir = std::filesystem::current_path() / L"Data" / L"SKSE" / L"Plugins";
    for (const auto& file : {dir / L"SPS.ini", dir / L"SPS_User.ini"}) {
        if (!FileExists(file)) continue;
        if (const auto v = IniBool(file, L"LightShadowCache", L"bEnabled")) cache = *v;
        if (const auto v = IniBool(file, L"LightShadowCache", L"bAllowWithBottledShaders")) allowWithBottled = *v;
    }
    const bool owns = cache && (!bottled || allowWithBottled);
    logger::info("SPS shadow cache for static lights {}", owns ? "on: lamp shadows are left to SPS" : "off");
    return owns;
}

std::uint32_t ForeignCascades() {
    if (!spsLoaded || !REL::Module::IsAE()) return 0;
    return foreign.load(std::memory_order_relaxed);
}
}  // namespace fss::compat
