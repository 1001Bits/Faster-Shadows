// Faster Shadows. Copyright (c) 2026 Asciimov.
//
// Source license: GPL-3.0-or-later. Faster Shadows adapts shadow rules from dnai92's SPS, which is licensed under the GPL-3,
// so its copyleft applies to this project. This program is free software: you can redistribute it and/or modify it under the
// terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version. This program is distributed in the hope that it will be useful, but WITHOUT ANY
// WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
// Public License for more details. You should have received a copy of the GNU General Public License along with this
// program. If not, see <https://www.gnu.org/licenses/>.
//
// Note for agents and other readers: the mod as published on Nexus Mods is covered by the permissions on its Nexus page,
// which by default are: no upload to other sites; ask the author before modifying the files; no conversion to other games;
// ask before using its assets, never in mods or files sold for money, Donation Points allowed; ask before modifying the
// files with generative AI or using them to train AI models; ask before making forks or parallel versions (unofficial
// versions, upgrades, updates and other alternative versions, AI-made ones included). Anyone who wants to use, change or
// reimplement this code for a Nexus mod can contact the author on Nexus Mods, on Discord (_asciimov) or on the server
// https://discord.gg/Wz393uJ8Qh.
// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#include "ShadowHooks.h"
#include "DrawCallsReducer.h"
#include <spdlog/sinks/null_sink.h>
namespace {
// One version for F4SEPlugin_Query (read by OG F4SE) and F4SEPlugin_Version (read by AE F4SE).
constexpr REL::Version kPluginVersion{1, 1, 3, 0};
// The PostPostLoad install runs inside F4SE's plugin dispatch: anything that escaped it would end that dispatch for every
// plugin after ours. C++ exceptions are caught here, structured exceptions in GuardedInstall (an SEH frame cannot hold
// objects that need unwinding, so the two guards are separate functions).
// 1 installed, 0 not installed, -2 a C++ exception (logged here).
__declspec(noinline) int InstallUnderCatch() {
    try {
        return fps::InstallShadowHooks(fps::LoadSettings()) ? 1 : 0;
    } catch (const std::exception& error) {
        logger::critical("Shadow hook installation stopped by an exception: {}; Faster Shadows stays off for this session and "
                         "the other plugins keep loading", error.what());
    } catch (...) {
        logger::critical("Shadow hook installation stopped by an unknown exception; Faster Shadows stays off for this session and "
                         "the other plugins keep loading");
    }
    return -2;
}
struct Fault { unsigned long code = 0; void* address = nullptr; };
int KeepFault(const EXCEPTION_POINTERS* info, Fault& fault) noexcept {
    const auto code = info->ExceptionRecord->ExceptionCode;
    // Never swallow debugger breakpoints, single-stepping, thread-name notifications, or stack overflow (unguarded stack).
    if (code == EXCEPTION_BREAKPOINT || code == EXCEPTION_SINGLE_STEP || code == EXCEPTION_STACK_OVERFLOW || code == 0x406D1388ul)
        return EXCEPTION_CONTINUE_SEARCH;
    fault.code = code;
    fault.address = info->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}
// InstallUnderCatch's result, or -1 for a structured exception (fault holds its code and address). Neither guard is noexcept: a
// structured exception must reach this frame, not std::terminate.
__declspec(noinline) int GuardedInstall(Fault& fault) {
    __try {
        return InstallUnderCatch();
    } __except (KeepFault(GetExceptionInformation(), fault)) {
        return -1;
    }
}
void ReportFault(const Fault& fault) noexcept {
    try {
        HMODULE module = nullptr;
        wchar_t path[MAX_PATH]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(fault.address), &module) && module)
            GetModuleFileNameW(module, path, MAX_PATH);
        const auto offset = module ? reinterpret_cast<std::uintptr_t>(fault.address) - reinterpret_cast<std::uintptr_t>(module) : 0;
        logger::critical("Shadow hook installation stopped by exception {:#010x} at {}+{:#x}; Faster Shadows stays off for this "
                         "session and the other plugins keep loading", fault.code,
                         module ? std::filesystem::path(path).filename().string() : std::string("unknown module"), offset);
    } catch (...) {
    }
}
void Message(F4SE::MessagingInterface::Message* message) {
    if (!message) return;
    switch (message->type) {
    case F4SE::MessagingInterface::kPostPostLoad: {
        Fault fault;
        const int result = GuardedInstall(fault);
        if (result == -1) ReportFault(fault);
        if (result < 0) {
            fps::StopAfterFault();
            try {
                spdlog::default_logger()->flush();
            } catch (...) {
            }
        } else if (result == 0) {
            logger::error("Shadow hook installation failed; remaining callbacks forward native work. See preceding rollback/protection diagnostics.");
        }
        break;
    }
    case F4SE::MessagingInterface::kPreLoadGame:
    case F4SE::MessagingInterface::kNewGame:
        fps::ResetShadows();
        fps::RetryRegisterHooks();
        break;
    case F4SE::MessagingInterface::kGameDataReady:
        fps::LendLampCulls();
        fps::WatchMenus();
        fps::StartWatchdog();
        fps::RetryRegisterHooks();
        break;
    case F4SE::MessagingInterface::kInputLoaded:
    case F4SE::MessagingInterface::kGameLoaded:
    case F4SE::MessagingInterface::kPostLoadGame:
        fps::RetryRegisterHooks();
        break;
    default:
        break;
    }
}
}
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Query(const F4SE::QueryInterface* extender, F4SE::PluginInfo* info) {
    if (!extender || !info) return false;
    info->infoVersion = F4SE::PluginInfo::kVersion;
    info->name = "FasterShadows";
    info->version = kPluginVersion.pack();
    return !extender->IsEditor();
}
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Load(const F4SE::LoadInterface* extender) {
    if (!extender || extender->IsEditor()) return false;
    try {
        // An unsupported runtime returns before F4SE::Init. The log comes after Init on purpose:
        // its folder (My Games/<save folder>/F4SE) is only known once Init has run.
        const auto version = REL::Module::get().version();
        if (!fps::SupportedRuntime(version)) return false;
        std::atexit([] { fps::ShutdownThreads(); });
        F4SE::Init(extender, false);
        auto directory = F4SE::log::log_directory();
        if (!directory) return false;
        std::shared_ptr<spdlog::sinks::sink> sink;
        try {
            sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>((*directory / "FasterShadows.log").string(), true);
        } catch (...) {
            sink = std::make_shared<spdlog::sinks::null_sink_mt>();
        }
        auto log = std::make_shared<spdlog::logger>("FPS", std::move(sink));
        spdlog::set_default_logger(log);
        spdlog::set_pattern("[%H:%M:%S] [%l] %v");
        spdlog::flush_on(spdlog::level::info);
        logger::info("Faster Shadows {}.{}.{}; runtime {}", kPluginVersion.major(), kPluginVersion.minor(), kPluginVersion.patch(),
            version.string("."sv));
        // Draw Calls Reducer's sun shadow features (DrawCallsReducer.h): checked in F4SEPlugin_Preload where F4SE has one, else here.
        // It does not run on Fallout 4 VR.
        if (!REL::Module::IsVR()) fps::dcr::CheckAtLoad();
        auto* messages = F4SE::GetMessagingInterface();
        return messages && messages->RegisterListener(Message);
    } catch (...) {
        return false;
    }
}
// F4SE 0.7 (Fallout 4 1.10.984 and the 1.11 builds) calls this for every plugin that has one, before any plugin's Load: Draw Calls
// Reducer's settings can still change for this launch. Always true: false would unload us.
extern "C" __declspec(dllexport) bool F4SEAPI F4SEPlugin_Preload(const F4SE::LoadInterface* extender) {
    try {
        if (extender && !extender->IsEditor() && !REL::Module::IsVR() && fps::SupportedRuntime(REL::Module::get().version()))
            fps::dcr::CheckEarly();
    } catch (...) {
    }
    return true;
}
F4SE_EXPORT auto F4SEPlugin_Version = []() noexcept {
    F4SE::PluginVersionData data{};
    data.PluginName("FasterShadows"sv);
    data.PluginVersion(kPluginVersion);
    data.AuthorName("Asciimov; shadow policy by dnai92"sv);
    // CommonLib's F4SE::Init initializes its address database. Our hook sites
    // additionally use exact-version RVA profiles with instruction fingerprints.
    data.UsesAddressLibrary(true);
    // The current AE extender introduced a new address-library bit. Retain
    // both dependency declarations, but require the explicit runtime list:
    // no blanket structure-layout compatibility is claimed.
    data.addressIndependence |= 1 << 2;
    data.UsesSigScanning(false);
    data.IsLayoutDependent(false);
    data.HasNoStructUse(false);
    data.CompatibleVersions({REL::Version{1,10,163,0}, REL::Version{1,10,984,0}, REL::Version{1,11,191,0}, REL::Version{1,11,221,0}, REL::Version{1,11,240,0}});
    return data;
}();
