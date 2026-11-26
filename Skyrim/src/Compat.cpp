// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "Compat.h"
#include "Settings.h"

#include <Windows.h>

namespace fss::compat {
namespace {
bool Loaded(const wchar_t* name) { return GetModuleHandleW(name) != nullptr; }

bool spsLoaded = false;
bool bottled = false;
bool openShaders = false;
std::atomic<std::uint32_t> foreign{0};
std::chrono::steady_clock::time_point nextRead{};
std::filesystem::file_time_type stamps[2]{};
bool stampsSeen[2]{};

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
        if (!std::filesystem::exists(file)) continue;
        if (const auto v = IniBool(file, L"FarShadowCache", L"bEnabled")) farCache = *v;
        if (const auto v = IniBool(file, L"FarShadowCache", L"bAllowWithBottledShaders")) allowWithBottled = *v;
    }
    const bool owns = farCache && (!bottled || allowWithBottled);
    const auto mask = owns ? 1u << 1 : 0u;
    if (foreign.exchange(mask) != mask || changed)
        logger::info("SPS far shadow cache {}: cascade 1 {}", owns ? "on" : "off",
                     owns ? "is left to SPS and draws every frame" : "follows the staggered schedule");
}
}  // namespace

bool BottledShaders() { return bottled; }
bool OpenShadersAE() { return openShaders && REL::Module::IsAE() && GetSettings().labOpenShadersLate; }

void Detect() {
    spsLoaded = Loaded(L"SPS.dll");
    const bool cs = Loaded(L"CommunityShaders.dll");
    bottled = cs && std::filesystem::exists("Data/Shaders/Features/HiZOcclusion.ini");
    openShaders = cs && !bottled && (std::filesystem::exists("Data/Shaders/Features/ReverseZ.ini") ||
                                     std::filesystem::exists("Data/Shaders/Features/LODShadows.ini"));
    logger::info("Loaded alongside: SPS {}, Community Shaders {}{}, ENB {}, Faster Objects {}, Lamplighter {}", spsLoaded ? "yes" : "no", cs ? "yes" : "no",
                 bottled ? " (Bottled Shaders)" : openShaders ? " (Open Shaders)" : "", Loaded(L"d3d11.dll") && GetProcAddress(GetModuleHandleW(L"d3d11.dll"), "ENBGetSDKVersion") ? "yes" : "no",
                 Loaded(L"SkyrimPrecombines.dll") ? "yes" : "no", Lamplighter() ? "yes" : "no");
    if (spsLoaded && REL::Module::IsAE()) ReadSps();
}

bool Lamplighter() { return Loaded(L"Lamplighter.dll"); }

bool SpsLampCache() {
    if (!spsLoaded || !REL::Module::IsAE()) return false;
    bool cache = true, allowWithBottled = false;  // SPS 1.0.74 defaults
    const auto dir = std::filesystem::current_path() / L"Data" / L"SKSE" / L"Plugins";
    for (const auto& file : {dir / L"SPS.ini", dir / L"SPS_User.ini"}) {
        if (!std::filesystem::exists(file)) continue;
        if (const auto v = IniBool(file, L"LightShadowCache", L"bEnabled")) cache = *v;
        if (const auto v = IniBool(file, L"LightShadowCache", L"bAllowWithBottledShaders")) allowWithBottled = *v;
    }
    const bool owns = cache && (!bottled || allowWithBottled);
    logger::info("SPS shadow cache for static lights {}", owns ? "on: lamp shadows are left to SPS" : "off");
    return owns;
}

std::uint32_t ForeignCascades() {
    if (!spsLoaded || !REL::Module::IsAE()) return 0;
    const auto now = std::chrono::steady_clock::now();
    if (now >= nextRead) {
        nextRead = now + 2s;
        try {
            ReadSps();
        } catch (...) {
            foreign.store(1u << 1);  // unreadable: assume SPS keeps its cascade
        }
    }
    return foreign.load(std::memory_order_relaxed);
}
}  // namespace fss::compat
