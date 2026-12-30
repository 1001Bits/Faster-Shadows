// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#include "Settings.h"
#include "MenuSettings.h"
#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <cwctype>
#include <fstream>
#include <limits>
#include <unordered_map>
namespace fps {
namespace {
std::wstring GameRoot() {
    std::wstring exe(32768, L'\0');
    const auto len = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    if (!len || len >= exe.size()) return L".";
    exe.resize(len);
    return std::filesystem::path(exe).parent_path().wstring();
}
std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c));
    return out;
}
std::string_view TrimAscii(std::string_view text) {
    while (!text.empty() && static_cast<unsigned char>(text.front()) <= ' ') text.remove_prefix(1);
    while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ') text.remove_suffix(1);
    return text;
}
std::string NarrowAscii(const wchar_t* text) {
    std::string out;
    for (const auto* c = text; c && *c; ++c) out.push_back(static_cast<char>(*c < 0x80 ? *c : '?'));
    return out;
}
// BOM-safe in-memory INI snapshot (read once per LoadSettings call, matching GetPrivateProfileStringW's first-section/first-key rule).
class IniFile {
public:
    explicit IniFile(const std::wstring& path) : path_(path) {
        std::ifstream in(std::filesystem::path(path), std::ios::binary);
        if (!in) return;
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // Fall back to Win32 API for UTF-16 files.
        if (bytes.size() >= 2 && ((static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) ||
                                  (static_cast<unsigned char>(bytes[0]) == 0xFE && static_cast<unsigned char>(bytes[1]) == 0xFF))) {
            fallbackWin32_ = true;
            return;
        }
        std::string_view body(bytes);
        if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
            static_cast<unsigned char>(body[1]) == 0xBB && static_cast<unsigned char>(body[2]) == 0xBF)
            body.remove_prefix(3);
        std::string currentSection;
        while (!body.empty()) {
            const auto nl = body.find('\n');
            auto line = TrimAscii(nl == std::string_view::npos ? body : body.substr(0, nl));
            body = nl == std::string_view::npos ? std::string_view{} : body.substr(nl + 1);
            if (line.empty() || line.front() == ';' || line.front() == '#') continue;
            if (line.front() == '[') {
                if (const auto close = line.find(']'); close != std::string_view::npos)
                    currentSection = LowerAscii(TrimAscii(line.substr(1, close - 1)));
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string_view::npos || currentSection.empty()) continue;
            const auto k = LowerAscii(TrimAscii(line.substr(0, eq)));
            auto v = TrimAscii(line.substr(eq + 1));
            if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\'')))
                v = v.substr(1, v.size() - 2);
            if (!k.empty()) values_.try_emplace(currentSection + '\0' + k, std::string(v));
        }
    }
    float Number(const wchar_t* section, const wchar_t* key, float fallback, float low, float high) const {
        std::wstring value;
        if (fallbackWin32_) {
            wchar_t buf[96]{};
            if (!GetPrivateProfileStringW(section, key, L"", buf, 96, path_.c_str())) return fallback;
            value = buf;
        } else {
            const auto it = values_.find(LowerAscii(NarrowAscii(section)) + '\0' + LowerAscii(NarrowAscii(key)));
            if (it == values_.end() || it->second.empty()) return fallback;
            value.reserve(it->second.size());
            for (const unsigned char c : it->second) value.push_back(static_cast<wchar_t>(c));
        }
        wchar_t* end = nullptr;
        errno = 0;
        const float parsed = std::wcstof(value.c_str(), &end);
        while (end && std::iswspace(*end)) ++end;
        // The INI reader keeps a comment written after the value ("Key=2 ; note"); it is not part of the number.
        if (end == value.c_str() || !end || (*end && *end != L';') || errno == ERANGE || !std::isfinite(parsed)) {
            logger::warn("Invalid number for {}; using default {}", NarrowAscii(key), fallback);
            return fallback;
        }
        return std::clamp(parsed, low, high);
    }
    bool Flag(const wchar_t* section, const wchar_t* key, bool fallback) const {
        return Number(section, key, fallback ? 1.0f : 0.0f, 0.0f, 1.0f) >= 1.0f;
    }
    Rule ReadRule(const wchar_t* section, Rule r) const {
        r.enabled = Flag(section, L"Enabled", r.enabled);
        r.minDistance = Number(section, L"MinDistance", r.minDistance, 0, 100000);
        r.maxRadius = Number(section, L"MaxRadius", r.maxRadius, 1, 1000);
        r.minAngularSize = Number(section, L"MinAngularSize", r.minAngularSize, 0.00001f, 0.1f);
        return r;
    }
private:
    std::wstring path_;
    bool fallbackWin32_{false};
    std::unordered_map<std::string, std::string> values_;
};
}
Settings LoadSettings() {
    const IniFile file((std::filesystem::path(GameRoot()) / L"Data" / L"F4SE" / L"Plugins" / L"FasterShadows.ini").wstring());
    const auto Number = [&](const wchar_t* section, const wchar_t* key, float fallback, float low, float high) {
        return file.Number(section, key, fallback, low, high);
    };
    const auto Flag = [&](const wchar_t* section, const wchar_t* key, bool fallback) {
        return file.Flag(section, key, fallback);
    };
    const auto ReadRule = [&](const wchar_t* section, Rule r) { return file.ReadRule(section, r); };
    Settings s;
    s.enabled = Flag(L"General", L"Enabled", s.enabled);
    s.dryRun = Flag(L"General", L"DryRun", s.dryRun);
    s.diagnostics = Flag(L"General", L"Diagnostics", s.diagnostics);
    s.toggleKey = static_cast<std::uint32_t>(Number(L"General", L"ToggleKey", 0x79, 0, 255));
    s.reportSeconds = static_cast<std::uint32_t>(Number(L"General", L"ReportSeconds", 60, 5, 600));
    s.devControls = Flag(L"General", L"DevelopmentControls", s.devControls);
    s.sun = ReadRule(L"SunShadows", s.sun);
    s.sun.minCascade = static_cast<std::uint32_t>(Number(L"SunShadows", L"MinCascade", 1, 0, 3));
    s.sunMinElevation = Number(L"SunShadows", L"MinSunElevation", s.sunMinElevation, 0, 90);
    s.cascadeCadence = Flag(L"SunShadows", L"CascadeCadence", s.cascadeCadence);
    s.cadenceSkipCull = Flag(L"SunShadows", L"CadenceSkipCull", s.cadenceSkipCull);
    s.restoreCascadeRect = Flag(L"SunShadows", L"RestoreCascadeRect", s.restoreCascadeRect);
    s.smoothPacing = Flag(L"SunShadows", L"SmoothPacing", s.smoothPacing);
    s.crunchyBiscuit = Flag(L"SunShadows", L"CrunchyBiscuit007", s.crunchyBiscuit);
    s.sunCullWorker = Flag(L"SunShadows", L"CullOnWorkerThread", s.sunCullWorker);
    s.casterQueryOnWorker = Flag(L"SunShadows", L"CasterQueryOnWorkerThread", s.casterQueryOnWorker);
    s.isolateWorkerPrevis = Flag(L"SunShadows", L"IsolateWorkerPrevis", s.isolateWorkerPrevis);
    s.serializeQueuedLighting = Flag(L"SunShadows", L"SerializeQueuedLighting", s.serializeQueuedLighting);
    s.workerDirectRegistration = Flag(L"SunShadows", L"WorkerDirectRegistration", s.workerDirectRegistration);
    s.hangDumpSeconds = static_cast<std::uint32_t>(Number(L"General", L"HangDumpSeconds", 30, 0, 600));
    s.watchdogSeconds = static_cast<std::uint32_t>(Number(L"General", L"WatchdogSeconds", 10, 0, 600));
    s.sunGlareNoFlush = Flag(L"Optimizations", L"SunGlareNoFlush", s.sunGlareNoFlush);
    s.cadence.nearInterval = static_cast<std::uint32_t>(Number(L"SunShadows", L"NearCascadeInterval", 1, 1, 4));
    s.cadence.midInterval = static_cast<std::uint32_t>(Number(L"SunShadows", L"MidCascadeInterval", 2, 1, 4));
    s.cadence.farInterval = static_cast<std::uint32_t>(Number(L"SunShadows", L"FarCascadeInterval", 4, 1, 4));
    s.cadence.maxWaiting = static_cast<std::uint32_t>(Number(L"SunShadows", L"CadenceMaxWaiting", 2, 1, 3));
    s.cadence.maxMove = Number(L"SunShadows", L"CadenceMaxMove", s.cadence.maxMove, 0, 10000);
    // On by default since 1.0.7 (four walking launches, 2026-11-07: +1.0 to +2.3%, never below 0; inert under about 80 fps).
    s.cadence.midMaxAgeMs = Number(L"SunShadows", L"MidCascadeMaxAgeMs", 25, 0, 1000);
    s.cadence.farMaxAgeMs = Number(L"SunShadows", L"FarCascadeMaxAgeMs", 50, 0, 1000);
    // A camera rotation compared with itself comes out a few float steps below a cosine of 1: a turn limit below about
    // 0.06 degrees would refuse every waiting cascade of a still camera, so the limit stops there.
    constexpr float stillTurnCosine = 1.0f - 5e-7f;
    s.cadence.minTurnCosine = std::min(stillTurnCosine, std::cos(Number(L"SunShadows", L"CadenceMaxTurn", 2, 0, 90) * 0.0174532925f));
    s.cadence.coveredMinTurnCosine = std::min(stillTurnCosine, std::cos(Number(L"SunShadows", L"FullMapMaxTurn", 15, 0, 90) * 0.0174532925f));
    s.cadence.policy = static_cast<std::uint32_t>(Number(L"SunShadows", L"CadencePolicy", 0, 0, 1));
    s.holdFitFrames = static_cast<std::uint32_t>(Number(L"SunShadows", L"HoldFitFrames", static_cast<float>(s.holdFitFrames), 0, 60));
    const float sunTurn = Number(L"SunShadows", L"CadenceMaxSunTurn", 0, -1, 5);
    s.cadence.minSunCosine = sunTurn > 0 ? std::min(1.0f - std::numeric_limits<float>::epsilon(), std::cos(sunTurn * 0.0174532925f)) : 1.0f;
    s.slowSunAuto = sunTurn == 0;  // 0: exact, but tolerant during slow sun slides; -1: always exact
    // With 0, the game's own one-second sun slides wait up to 0.05 degrees too (2026-11-18; a positive limit or -1 replaces it).
    s.sunSlideTolerance = Flag(L"SunShadows", L"SunSlideTolerance", s.sunSlideTolerance);
    s.vr.enabled = Flag(L"VR", L"CascadeRedraw", s.vr.enabled);
    s.vr.maxMove = Number(L"VR", L"CascadeMaxMove", s.vr.maxMove, 0, 10000);
    s.vr.minTurnCosine = std::min(stillTurnCosine, std::cos(Number(L"VR", L"CascadeMaxTurn", 10, 0, 90) * 0.0174532925f));
    s.vr.minSunCosine = std::cos(Number(L"VR", L"CascadeMaxSunTurn", 0.5f, 0, 5) * 0.0174532925f);
    s.point = ReadRule(L"PointShadows", s.point);
    s.pointInteriors = Flag(L"PointShadows", L"Interiors", false);
    s.spotLights = Flag(L"PointShadows", L"SpotLights", s.spotLights);
    s.actorShadows = Flag(L"ActorShadows", L"Enabled", s.actorShadows);
    // As in SPS, values below ~30 m are raised to the minimum.
    s.actorMinDistance = Number(L"ActorShadows", L"MinDistance", s.actorMinDistance, kMinActorShadowDistance, 100000);
    s.actorPointLights = Flag(L"ActorShadows", L"PointLights", s.actorPointLights);
    s.rainOcclusion = Flag(L"RainOcclusion", L"Enabled", s.rainOcclusion);
    s.rainMinRadius = Number(L"RainOcclusion", L"MinRadius", s.rainMinRadius, 0, 1000);
    s.optimizations = 0;
    if (Flag(L"Optimizations", L"ShadowVolume", false)) s.optimizations |= ShadowVolume;
    if (Flag(L"Optimizations", L"SquaredDistance", true)) s.optimizations |= SquaredDistance;
    if (Flag(L"Optimizations", L"LightSnapshot", true)) s.optimizations |= LightSnapshot;
    if (Flag(L"Optimizations", L"BatchCounters", true)) s.optimizations |= BatchCounters;
    if (Flag(L"Optimizations", L"DecisionMemo", false)) s.optimizations |= DecisionMemo;
    // The tolerance bit also carries the automatic slow-sun rule, so the lab's per-window mask switches both.
    if (s.cadence.minSunCosine < 1.0f || s.slowSunAuto) s.optimizations |= SunTurnTolerance;
    if (Flag(L"SunShadows", L"SkipEmptyCascades", true)) s.optimizations |= SkipEmptyCascades;
    if (s.holdFitFrames) s.optimizations |= HoldFit;
    if (Flag(L"SunShadows", L"StaticShadowCache", false)) s.optimizations |= ShadowCache;
    if (Flag(L"SunShadows", L"SliceCopyBack", true)) s.optimizations |= SlotCopy;
    if (Flag(L"LampShadows", L"SplitMovingCasters", true)) s.optimizations |= LampSplit;  // on since 1.0.5
    if (Flag(L"SunShadows", L"SmallCasterCull", false)) s.optimizations |= SmallCasters;
    if (Flag(L"SunShadows", L"FullMapFit", true)) s.optimizations |= FullFit;
    s.fullFitFarSlack = Number(L"SunShadows", L"FullMapFarSlack", s.fullFitFarSlack, 0, 2);
    s.sunTexels.minTexels = Number(L"SunShadows", L"SmallCasterTexels", s.sunTexels.minTexels, 0.25f, 16);
    s.sunTexels.maxRadius = Number(L"SunShadows", L"SmallCasterMaxRadius", s.sunTexels.maxRadius, 0, 100000);
    s.sunTexels.minCascade = static_cast<std::uint32_t>(Number(L"SunShadows", L"SmallCasterFirstCascade", 1, 1, 3));
    bool lampReuse = Flag(L"LampShadows", L"Reuse", false);
    bool lampAuto = Flag(L"LampShadows", L"AutoReuse", true);
    // From 2 lamps since 1.0.8 (6 before): the game's own scenes with two or three shadowed lamps pay for them every frame.
    s.lampAutoLamps = static_cast<std::uint32_t>(Number(L"LampShadows", L"AutoLamps", 2, 1, 64));
    s.lampRefreshFrames = static_cast<std::uint32_t>(Number(L"LampShadows", L"RefreshFrames", 4, 2, 16));
    s.lampStillRefreshFrames = static_cast<std::uint32_t>(Number(L"LampShadows", L"StillRefreshFrames", 16, 2, 64));
    if (s.lampStillRefreshFrames > s.lampRefreshFrames) s.optimizations |= LampStillRefresh;
    // Refresh by time (1.0.8): above 60 FPS the waits last what the frame counts last at 60 FPS, whatever those are set
    // to, so nothing changes at 60 FPS or below.
    s.lampRefreshByTime = Flag(L"LampShadows", L"RefreshByTime", true);
    if (s.lampRefreshByTime) s.optimizations |= LampAge;
    // A reused lamp skips the game's own shadow draw, which had nothing to draw (1.0.8).
    if (Flag(L"LampShadows", L"ReuseWithoutRender", true)) s.optimizations |= LampLightReuse;
    // The lamps' culling list is filled only on frames where a lamp walks it (1.0.8).
    if (Flag(L"LampShadows", L"LazyCullList", true)) s.optimizations |= LazyLampList;
    // A reused lamp's light reads its copy instead of the copy going back first (1.0.8).
    s.lampLightFromCopy = Flag(L"LampShadows", L"LightFromCopy", s.lampLightFromCopy);
    // A shadowed lamp whose light lies outside the view or occluded behind walls skips its shadow maps that frame.
    s.lampSkipOffscreen = Flag(L"LampShadows", L"SkipOffscreen", s.lampSkipOffscreen);
    s.lampOcclusionCull = static_cast<std::uint32_t>(Number(L"LampShadows", L"OcclusionCull", static_cast<float>(s.lampOcclusionCull), 0, 2));
    // The rain occlusion map every third frame while it rains (1.0.8), skipping its DoQuery block on kept frames, and the
    // dynamic-object queries in more jobs (1.0.8) plus MainAccum camera batch culling.
    s.rainMapFrames = static_cast<std::uint32_t>(Number(L"RainOcclusion", L"MapFrames", 3, 1, 16));
    s.rainSkipQuery = Flag(L"RainOcclusion", L"SkipQuery", s.rainSkipQuery);
    s.queryJobs = static_cast<std::uint32_t>(Number(L"Optimizations", L"ExtraQueryJobs", 4, 0, 28));
    s.cameraBatchCull = Flag(L"Optimizations", L"CameraBatchCull", s.cameraBatchCull);
    if (s.cadence.midMaxAgeMs > 0 || s.cadence.farMaxAgeMs > 0) s.optimizations |= CascadeAge;
    // 0 (the default since 2026-11-18): automatic, sized by the shadow maps and the free video memory (LampCopyBudget).
    s.lampCacheMegabytes = static_cast<std::uint32_t>(Number(L"LampShadows", L"CacheMegabytes", 0, 0, 4096));
    if (s.lampCacheMegabytes && s.lampCacheMegabytes < 16) s.lampCacheMegabytes = 16;
    // The Mod Configuration Menu's saved choices win over the lines above. The shadow rules apply at
    // startup only; the other switches also change while the game runs, so their hooks install when
    // either the INI or the menu wants them.
    s.sun.enabled = menu::Saved(L"SunShadows", L"bEnabled").value_or(s.sun.enabled);
    s.actorShadows = menu::Saved(L"ActorShadows", L"bEnabled").value_or(s.actorShadows);
    s.point.enabled = menu::Saved(L"PointShadows", L"bEnabled").value_or(s.point.enabled);
    s.rainOcclusion = menu::Saved(L"RainOcclusion", L"bEnabled").value_or(s.rainOcclusion);
    s.iniDefaults = {
        s.enabled, s.cascadeCadence, s.cadenceSkipCull, s.smoothPacing, s.crunchyBiscuit,
        s.sunCullWorker, s.casterQueryOnWorker, lampReuse, lampAuto, s.vr.enabled, s.devControls};
    const auto live = [](const wchar_t* section, const wchar_t* key, bool& installed) {
        const bool on = menu::Saved(section, key).value_or(installed);
        installed = installed || on;
        return on;
    };
    s.live.enabled = live(L"General", L"bEnabled", s.enabled);
    s.live.devControls = menu::Saved(L"General", L"bDevControls").value_or(s.devControls);
    s.live.cadence = live(L"SunShadows", L"bCascadeCadence", s.cascadeCadence);
    s.live.skipCull = live(L"SunShadows", L"bCadenceSkipCull", s.cadenceSkipCull);
    s.live.smoothPacing = menu::Saved(L"SunShadows", L"bSmoothPacing").value_or(s.smoothPacing);  // a rule, no hooks of its own
    s.live.crunchyBiscuit = menu::Saved(L"SunShadows", L"bCrunchyBiscuit007").value_or(s.crunchyBiscuit);  // likewise
    s.live.worker = live(L"SunShadows", L"bCullOnWorkerThread", s.sunCullWorker);
    s.live.casterQuery = live(L"SunShadows", L"bCasterQueryOnWorkerThread", s.casterQueryOnWorker);
    // Lamp shadow reuse installs when the INI or the menu wants it; the menu then switches it while the game runs.
    s.live.lampReuse = live(L"LampShadows", L"bReuse", lampReuse);
    s.live.lampAuto = live(L"LampShadows", L"bAutoReuse", lampAuto);
    if (lampReuse || lampAuto) s.optimizations |= LampReuse;
    s.live.vrRedraw = live(L"VR", L"bCascadeRedraw", s.vr.enabled);
    return s;
}
}
