// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"

#include "Compat.h"
#include "Menu.h"
#include "LampShadows.h"
#include "RainOcclusion.h"
#include "Settings.h"
#include "SunCascades.h"

namespace {
bool SupportedRuntime() {
    const auto version = REL::Module::get().version();
    if (REL::Module::IsVR()) return version == REL::Version(1, 4, 15, 0);
    return version == REL::Version(1, 5, 97, 0) || version == REL::Version(1, 6, 640, 0) || version == REL::Version(1, 6, 1170, 0) ||
           version == REL::Version(1, 6, 1179, 0) || version == REL::Version(1, 7, 104, 0);
}

// [Lab]: console commands from the game's task queue (main thread), as typed into the console.
void RunConsole(const std::string& commands) {
    SKSE::GetTaskInterface()->AddTask([commands] {
        auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
        std::size_t start = 0;
        while (start <= commands.size()) {
            const auto end = std::min(commands.find(';', start), commands.size());
            auto command = commands.substr(start, end - start);
            start = end + 1;
            std::erase_if(command, [](char c) { return c == '\r' || c == '\n'; });
            while (!command.empty() && command.front() == ' ') command.erase(command.begin());
            if (command.empty()) continue;
            auto* script = factory ? factory->Create() : nullptr;
            if (!script) return;
            script->SetCommand(command);
            script->CompileAndRun(nullptr);
            delete script;
            logger::info("Lab launch: ran \"{}\"", command);
        }
    });
}
// [Lab]: a main-thread task that logs where the game is (the timer thread notes when such tasks stop running).
std::atomic<std::uint32_t> heartbeatsSent{0}, heartbeatsRun{0};
void Heartbeat() {
    const auto sent = ++heartbeatsSent;
    if (sent > heartbeatsRun.load() + 1)
        logger::info("Lab heartbeat: the main thread has run none of the last {} tasks", sent - 1 - heartbeatsRun.load());
    SKSE::GetTaskInterface()->AddTask([] {
        ++heartbeatsRun;
        auto* ui = RE::UI::GetSingleton();
        std::string open;
        if (ui)
            for (auto& [name, entry] : ui->menuMap)
                if (entry.menu && ui->IsMenuOpen(name.c_str())) open += std::format(" {}", name.c_str());
        auto* player = RE::PlayerCharacter::GetSingleton();
        auto* cell = player ? player->GetParentCell() : nullptr;
        logger::info("Lab heartbeat: cell {}, game paused {}, menus open:{}", cell ? cell->GetFormEditorID() : "none", ui && ui->GameIsPaused(),
                     open.empty() ? " none" : open);
    });
}

// [Lab]: once the world loaded, switch on and off on a timer and quit at the end (a launch without console or input).
void StartLabTimer() {
    static std::atomic<bool> started{false};
    const auto& s = fss::GetSettings();
    if ((!s.labToggleSeconds && !s.labQuitSeconds) || started.exchange(true)) return;
    if (!s.labWorldConsole.empty()) RunConsole(s.labWorldConsole);
    std::thread([toggle = s.labToggleSeconds, quit = s.labQuitSeconds] {
        const auto begin = std::chrono::steady_clock::now();
        auto next = begin + std::chrono::seconds(toggle ? toggle : 1);
        for (;;) {
            std::this_thread::sleep_for(200ms);
            const auto now = std::chrono::steady_clock::now();
            if (quit && now - begin >= std::chrono::seconds(quit)) {
                RunConsole("qqq");
                return;
            }
            if (toggle && now >= next) {
                Heartbeat();
                if (fss::GetSettings().labToggleRain) fss::sun::ToggleRain();
                else if (fss::GetSettings().labToggleInnerAge) fss::sun::ToggleInnerAge();
                else if (fss::GetSettings().labToggleMarks) fss::sun::ToggleMarks();
                else if (fss::GetSettings().labToggleMask) fss::sun::ToggleMask();
                else if (fss::GetSettings().labToggleNearAge) fss::sun::ToggleNearAge();
                else if (fss::GetSettings().labToggleAggressive) fss::sun::ToggleAggressive();
                else if (fss::GetSettings().labToggleSunCache) fss::lamps::ToggleSunCache();
                else fss::sun::Toggle();
                next += std::chrono::seconds(toggle);
            }
        }
    }).detach();
}

class MenuWatch : public RE::BSTEventSink<RE::MenuOpenCloseEvent> {
public:
    static MenuWatch* Get() {
        static MenuWatch watch;
        return &watch;
    }
    RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override {
        if (a_event && a_event->opening && (a_event->menuName == RE::LoadingMenu::MENU_NAME || a_event->menuName == RE::MainMenu::MENU_NAME))
        {
            fss::sun::Reset(a_event->menuName == RE::LoadingMenu::MENU_NAME ? "loading screen" : "main menu");
            fss::lamps::Reset();
            fss::rain::Reset();
        }
        // [Lab]: the commands run once the main menu has stayed open, with no loading screen, for 5 s (Skyrim VR opens the
        // menu before this sink exists, loads its menu scene after, and ignores a coc sent meanwhile). The timer starts when
        // the loading screen those commands cause has closed and the main menu has not come back; if it comes back, the
        // commands go again (three tries).
        static std::atomic<bool> consoleQueued{false}, consoleSent{false}, worldLoading{false}, timerStarted{false};
        static std::atomic<int> tries{0};
        const bool lab = !fss::GetSettings().labConsole.empty();
        if (!a_event) return RE::BSEventNotifyControl::kContinue;
        const bool mainMenu = a_event->menuName == RE::MainMenu::MENU_NAME, loading = a_event->menuName == RE::LoadingMenu::MENU_NAME;
        if (lab && consoleSent.load() && !timerStarted.load() && mainMenu && a_event->opening && tries.load() < 3) {
            logger::info("Lab launch: the main menu came back; sending the commands again");
            consoleQueued = false;
            consoleSent = false;
            worldLoading = false;
        }
        if (lab && !consoleQueued.load() && ((a_event->opening && mainMenu) || (!a_event->opening && loading))) {
            consoleQueued = true;
            ++tries;
            std::thread([] {
                int settled = 0;
                for (int i = 0; i < 1200 && settled < 50; ++i) {
                    auto* ui = RE::UI::GetSingleton();
                    const bool ready = ui && ui->IsMenuOpen(RE::MainMenu::MENU_NAME) && !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
                    settled = ready ? settled + 1 : 0;
                    std::this_thread::sleep_for(100ms);
                }
                consoleSent = true;
                RunConsole(fss::GetSettings().labConsole);
            }).detach();
        } else if (loading && (consoleSent.load() || !lab) && (fss::GetSettings().labToggleSeconds || fss::GetSettings().labQuitSeconds)) {
            if (a_event->opening) {
                worldLoading = true;
            } else if (worldLoading.load() && RE::PlayerCharacter::GetSingleton() && RE::PlayerCharacter::GetSingleton()->GetParentCell()) {
                std::thread([] {
                    std::this_thread::sleep_for(3s);
                    auto* ui = RE::UI::GetSingleton();
                    if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) return;
                    if (timerStarted.exchange(true)) return;
                    logger::info("Lab launch: in the world; timer started");
                    StartLabTimer();
                }).detach();
            }
        }
        return RE::BSEventNotifyControl::kContinue;
    }
};

class KeyWatch : public RE::BSTEventSink<RE::InputEvent*> {
public:
    static KeyWatch* Get() {
        static KeyWatch watch;
        return &watch;
    }
    RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* a_event, RE::BSTEventSource<RE::InputEvent*>*) override {
        const auto key = fss::GetSettings().toggleKey;
        for (auto* event = a_event ? *a_event : nullptr; event; event = event->next) {
            if (event->GetEventType() != RE::INPUT_EVENT_TYPE::kButton || event->GetDevice() != RE::INPUT_DEVICE::kKeyboard) continue;
            const auto* button = static_cast<const RE::ButtonEvent*>(event);
            if (button->GetIDCode() == key && button->IsDown()) {
                if (fss::GetSettings().labToggleRain) fss::sun::ToggleRain();
                else if (fss::GetSettings().labToggleInnerAge) fss::sun::ToggleInnerAge();
                else if (fss::GetSettings().labToggleMarks) fss::sun::ToggleMarks();
                else if (fss::GetSettings().labToggleMask) fss::sun::ToggleMask();
                else if (fss::GetSettings().labToggleNearAge) fss::sun::ToggleNearAge();
                else if (fss::GetSettings().labToggleAggressive) fss::sun::ToggleAggressive();
                else if (fss::GetSettings().labToggleSunCache) fss::lamps::ToggleSunCache();
                else fss::sun::Toggle();
            }
        }
        return RE::BSEventNotifyControl::kContinue;
    }
};

bool installed = false;

void LogShadowSettings() {
    auto* settings = RE::INISettingCollection::GetSingleton();
    auto* prefs = RE::INIPrefSettingCollection::GetSingleton();
    const auto read = [&](const char* name) -> RE::Setting* {
        RE::Setting* found = prefs ? prefs->GetSetting(name) : nullptr;
        return found ? found : settings ? settings->GetSetting(name) : nullptr;
    };
    const auto* splits = read("iNumSplits:Display");
    const auto* distance = read("fShadowDistance:Display");
    const auto* resolution = read("iShadowMapResolution:Display");
    logger::info("Game shadow settings: iNumSplits {}, fShadowDistance {}, iShadowMapResolution {}", splits ? std::to_string(splits->GetInteger()) : "?",
                 distance ? std::format("{:.0f}", distance->GetFloat()) : "?", resolution ? std::to_string(resolution->GetInteger()) : "?");
}

void OnMessage(SKSE::MessagingInterface::Message* a_message) {
    try {
        switch (a_message->type) {
        case SKSE::MessagingInterface::kPostLoad:
            fss::compat::Detect();
            if (fss::GetSettings().enabled) {
                SKSE::AllocTrampoline(2048);  // entry stubs, call hooks, jumps and the rain stubs
                installed = fss::sun::Install();
                fss::rain::Install();
                // Lamps come through the sun module's detours; beside Open Shaders on AE they follow its late pass-draw hooks.
                if (installed && !fss::compat::OpenShadersAE()) fss::lamps::Install();
            } else {
                logger::info("Enabled=0: nothing installed");
            }
            break;
        case SKSE::MessagingInterface::kDataLoaded:
            LogShadowSettings();
            fss::sun::CheckGameSettings();
            fss::sun::InstallLate();
            if (installed && fss::compat::OpenShadersAE()) fss::lamps::Install();
            if (auto* ui = RE::UI::GetSingleton()) ui->AddEventSink<RE::MenuOpenCloseEvent>(MenuWatch::Get());
            if (installed && fss::GetSettings().developmentControls && fss::GetSettings().toggleKey)
                if (auto* input = RE::BSInputDeviceManager::GetSingleton()) input->AddEventSink<RE::InputEvent*>(KeyWatch::Get());
            break;
        case SKSE::MessagingInterface::kPreLoadGame:
            fss::sun::Reset("loading a save");
            fss::rain::Reset();
            fss::lamps::Reset();
            break;
        case SKSE::MessagingInterface::kPostLoadGame:
            fss::sun::Reset("save loaded");
            break;
        case SKSE::MessagingInterface::kNewGame:
            fss::sun::Reset("new game");
            break;
        default:
            break;
        }
    } catch (const std::exception& e) {
        logger::error("SKSE message {}: {}", a_message->type, e.what());
    } catch (...) {
        logger::error("SKSE message {}: unknown error", a_message->type);
    }
}
}  // namespace

SKSEPluginLoad(const SKSE::LoadInterface* a_skse) {
    if (!SupportedRuntime()) return false;
    SKSE::Init(a_skse);
    if (auto log = spdlog::default_logger()) log->flush_on(spdlog::level::info);  // a few lines a minute at most
    const auto* plugin = SKSE::PluginDeclaration::GetSingleton();
    logger::info("{} {} on Skyrim{} {}", plugin->GetName(), plugin->GetVersion().string(), REL::Module::IsVR() ? " VR" : "",
                 REL::Module::get().version().string());
    if (REL::Module::IsVR()) {
        logger::info("Skyrim VR is not supported yet: nothing installed");
        return true;
    }
    fss::LoadSettings();
    fss::menu::Register();
    const auto messaging = SKSE::GetMessagingInterface();
    if (!messaging || !messaging->RegisterListener(OnMessage)) {
        logger::critical("Could not register for SKSE messages");
        return false;
    }
    return true;
}
