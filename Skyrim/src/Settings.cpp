// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"
#include "Settings.h"

#include <Windows.h>

namespace fss {
namespace {
Settings settings;

std::wstring IniPath() {
    return (std::filesystem::current_path() / L"Data" / L"SKSE" / L"Plugins" / L"FasterShadows.ini").wstring();
}
long Int(const std::wstring& path, const wchar_t* section, const wchar_t* key, long fallback, long low, long high) {
    wchar_t buffer[64]{};
    GetPrivateProfileStringW(section, key, L"", buffer, static_cast<DWORD>(std::size(buffer)), path.c_str());
    if (!buffer[0]) return fallback;
    wchar_t* end = nullptr;
    const long value = std::wcstol(buffer, &end, 10);
    if (end == buffer) {
        logger::warn("{}: {} is not a number, using {}", std::filesystem::path(section).string(), std::filesystem::path(key).string(), fallback);
        return fallback;
    }
    return std::clamp(value, low, high);
}
float Float(const std::wstring& path, const wchar_t* section, const wchar_t* key, float fallback, float low, float high) {
    wchar_t buffer[64]{};
    GetPrivateProfileStringW(section, key, L"", buffer, static_cast<DWORD>(std::size(buffer)), path.c_str());
    if (!buffer[0]) return fallback;
    wchar_t* end = nullptr;
    const float value = std::wcstof(buffer, &end);
    if (end == buffer || !std::isfinite(value)) {
        logger::warn("{}: {} is not a number, using {}", std::filesystem::path(section).string(), std::filesystem::path(key).string(), fallback);
        return fallback;
    }
    return std::clamp(value, low, high);
}
bool Bool(const std::wstring& path, const wchar_t* section, const wchar_t* key, bool fallback) {
    return Int(path, section, key, fallback ? 1 : 0, 0, 1) != 0;
}
std::string Text(const std::wstring& path, const wchar_t* section, const wchar_t* key) {
    wchar_t buffer[512]{};
    GetPrivateProfileStringW(section, key, L"", buffer, static_cast<DWORD>(std::size(buffer)), path.c_str());
    return std::filesystem::path(buffer).string();
}
}  // namespace

const Settings& GetSettings() noexcept { return settings; }

void LoadSettings() {
    const auto path = IniPath();
    const bool found = std::filesystem::exists(path);
    Settings s{};
    s.enabled = Bool(path, L"General", L"Enabled", s.enabled);
    s.diagnostics = Bool(path, L"General", L"Diagnostics", s.diagnostics);
    s.developmentControls = Bool(path, L"General", L"DevelopmentControls", s.developmentControls);
    s.toggleKey = static_cast<std::uint32_t>(Int(path, L"General", L"ToggleKey", 68, 0, 255));
    s.reportSeconds = static_cast<std::uint32_t>(Int(path, L"General", L"ReportSeconds", 60, 5, 3600));

    auto& c = s.cadence;
    s.cascadeCadence = Bool(path, L"SunShadows", L"CascadeCadence", s.cascadeCadence);
    c.nearInterval = static_cast<std::uint32_t>(Int(path, L"SunShadows", L"NearCascadeInterval", 1, 1, 2));
    c.midInterval = static_cast<std::uint32_t>(Int(path, L"SunShadows", L"MidCascadeInterval", 4, 1, 8));
    c.farInterval = static_cast<std::uint32_t>(Int(path, L"SunShadows", L"FarCascadeInterval", 4, 1, 8));
    c.midMaxAgeMs = Float(path, L"SunShadows", L"MidCascadeMaxAgeMs", 25.0f, 0.0f, 200.0f);
    c.farMaxAgeMs = Float(path, L"SunShadows", L"FarCascadeMaxAgeMs", 50.0f, 0.0f, 400.0f);
    c.nearMaxAgeMs = Float(path, L"SunShadows", L"NearCascadeMaxAgeMs", 0.0f, 0.0f, 50.0f);
    c.innerMaxAgeMs = Float(path, L"SunShadows", L"InnerCascadeMaxAgeMs", 34.0f, 0.0f, 50.0f);
    c.maxWaiting = static_cast<std::uint32_t>(Int(path, L"SunShadows", L"CadenceMaxWaiting", 2, 1, 3));
    c.maxMove = Float(path, L"SunShadows", L"CadenceMaxMove", 64.0f, 0.0f, 4096.0f);
    const float maxTurn = Float(path, L"SunShadows", L"CadenceMaxTurn", 2.0f, 0.0f, 45.0f);
    c.minTurnCosine = std::cos(maxTurn * 0.017453292f);
    s.maxSunTurnDegrees = Float(path, L"SunShadows", L"CadenceMaxSunTurn", 0.0f, -1.0f, 5.0f);
    const float sunTurn = s.maxSunTurnDegrees < 0.0f ? 0.0f : s.maxSunTurnDegrees == 0.0f ? 0.05f : s.maxSunTurnDegrees;
    c.minSunCosine = sunTurn > 0.0f ? static_cast<float>(std::cos(static_cast<double>(sunTurn) * 0.017453292519943295)) : 1.0f;
    // Aggressive (opt-in): the middle cascade waits up to 4 frames and 50 ms, the far one up to 8 frames and 100 ms, all
    // three outer cascades may wait in the same frame, and the view may move 128 units before a waiting cascade redraws.
    auto& a = s.cadenceAggressive;
    a = c;
    a.midInterval = std::max(a.midInterval, 4u);
    a.farInterval = std::max(a.farInterval, 8u);
    a.midMaxAgeMs = std::max(a.midMaxAgeMs, 50.0f);
    a.farMaxAgeMs = std::max(a.farMaxAgeMs, 100.0f);
    a.maxWaiting = 3;
    a.maxMove = std::max(a.maxMove, 128.0f);
    if (s.aggressive) c = a;
    s.smoothPacing = Bool(path, L"SunShadows", L"SmoothPacing", s.smoothPacing);
    s.crunchyBiscuit007 = Bool(path, L"SunShadows", L"CrunchyBiscuit007", s.crunchyBiscuit007);
    s.skipEmptyCascades = Bool(path, L"SunShadows", L"SkipEmptyCascades", s.skipEmptyCascades);
    s.rainMapFrames = static_cast<std::uint32_t>(Int(path, L"RainOcclusion", L"MapFrames", 3, 1, 16));
    const auto reuse = Int(path, L"LampShadows", L"Reuse", 2, 0, 2);
    s.lampReuse = reuse != 0;
    s.lampAuto = reuse == 2;
    s.lampStillFrames = static_cast<std::uint32_t>(Int(path, L"LampShadows", L"StillRefreshFrames", 16, 2, 64));
    s.lampRefreshByTime = Bool(path, L"LampShadows", L"RefreshByTime", s.lampRefreshByTime);
    s.lampSkipOffscreen = Bool(path, L"LampShadows", L"SkipOffscreen", s.lampSkipOffscreen);
    s.labConsole = Text(path, L"Lab", L"ConsoleOnMainMenu");
    s.labWorldConsole = Text(path, L"Lab", L"ConsoleInWorld");
    s.labToggleSeconds = static_cast<std::uint32_t>(Int(path, L"Lab", L"ToggleSeconds", 0, 0, 600));
    s.labQuitSeconds = static_cast<std::uint32_t>(Int(path, L"Lab", L"QuitSeconds", 0, 0, 3600));
    s.labToggleSunCache = Bool(path, L"Lab", L"ToggleSunCache", false);
    s.labToggleAggressive = Bool(path, L"Lab", L"ToggleAggressive", false);
    s.labToggleNearAge = Bool(path, L"Lab", L"ToggleNearAge", false);
    s.labToggleInnerAge = Bool(path, L"Lab", L"ToggleInnerAge", false);
    s.labToggleRain = Bool(path, L"Lab", L"ToggleRain", false);
    s.labToggleMarks = Bool(path, L"Lab", L"ToggleMarks", false);
    s.labNoMarks = Bool(path, L"Lab", L"NoMarks", false);
    s.labReceiverMask = static_cast<std::uint32_t>(Int(path, L"Lab", L"ReceiverMask", 0, 0, 2));
    s.labToggleMask = Bool(path, L"Lab", L"ToggleMask", false);
    s.labProbeColumn = static_cast<int>(Int(path, L"Lab", L"ProbeColumn", -1, -1, 255));
    s.labProbeRow = static_cast<int>(Int(path, L"Lab", L"ProbeRow", -1, -1, 255));
    s.labGpuAir = Bool(path, L"Lab", L"GpuAir", true);
    s.labOpenShadersLate = Bool(path, L"Lab", L"OpenShadersLate", true);
    s.labGpuTimer = Bool(path, L"Lab", L"GpuTimer", false);
    s.labMaskNearest = Bool(path, L"Lab", L"MaskNearest", true);
    s.labCellsDirect = Bool(path, L"Lab", L"CellsDirect", false);
    s.receiverMask = s.labReceiverMask ? s.labReceiverMask
                                       : (Bool(path, L"SunShadows", L"ReceiverMask", true) && !REL::Module::IsVR() ? 2u : 0u);
    // [Lab] Alt*: the rules ToggleAggressive switches to, in place of the Aggressive preset's values.
    a.midInterval = static_cast<std::uint32_t>(Int(path, L"Lab", L"AltMidInterval", static_cast<long>(a.midInterval), 1, 8));
    a.farInterval = static_cast<std::uint32_t>(Int(path, L"Lab", L"AltFarInterval", static_cast<long>(a.farInterval), 1, 8));
    a.midMaxAgeMs = Float(path, L"Lab", L"AltMidMaxAgeMs", a.midMaxAgeMs, 0.0f, 200.0f);
    a.farMaxAgeMs = Float(path, L"Lab", L"AltFarMaxAgeMs", a.farMaxAgeMs, 0.0f, 400.0f);
    a.innerMaxAgeMs = Float(path, L"Lab", L"AltInnerMaxAgeMs", a.innerMaxAgeMs, 0.0f, 50.0f);
    a.maxWaiting = static_cast<std::uint32_t>(Int(path, L"Lab", L"AltMaxWaiting", static_cast<long>(a.maxWaiting), 1, 3));
    a.maxMove = Float(path, L"Lab", L"AltMaxMove", a.maxMove, 0.0f, 4096.0f);
    s.sunStaticCache = Bool(path, L"SunShadows", L"StaticShadowCache", s.sunStaticCache) && s.lampReuse && !REL::Module::IsVR();
    if (!s.labConsole.empty() || s.labToggleSeconds || s.labQuitSeconds)
        logger::info("Lab launch: console at the main menu \"{}\", toggle every {} s, quit after {} s", s.labConsole, s.labToggleSeconds,
                     s.labQuitSeconds);
    settings = s;

    logger::info("Settings{}: Enabled={} CascadeCadence={} intervals near {} mid {} far {}, max age near {} inner {} mid {} far {} ms, max waiting {}, move {} turn {} "
                 "sun turn {} Aggressive={} SmoothPacing={} CrunchyBiscuit007={} SkipEmptyCascades={} MapFrames={} LampReuse={} StillRefreshFrames={} "
                 "RefreshByTime={} SkipOffscreen={} Diagnostics={}",
                 found ? "" : " (FasterShadows.ini not found, defaults)", s.enabled, s.cascadeCadence, c.nearInterval, c.midInterval,
                 c.farInterval, c.nearMaxAgeMs, c.innerMaxAgeMs, c.midMaxAgeMs, c.farMaxAgeMs, c.maxWaiting, c.maxMove, maxTurn, sunTurn, s.aggressive, s.smoothPacing, s.crunchyBiscuit007,
                 s.skipEmptyCascades, s.rainMapFrames, s.lampReuse, s.lampStillFrames, s.lampRefreshByTime, s.lampSkipOffscreen, s.diagnostics);
}
void SaveSetting(const wchar_t* section, const wchar_t* key, const wchar_t* value) {
    WritePrivateProfileStringW(section, key, value, IniPath().c_str());
}
}  // namespace fss
