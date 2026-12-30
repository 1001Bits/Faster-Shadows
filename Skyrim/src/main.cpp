// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#include "PCH.h"

#include "Compat.h"
#include "FrameClock.h"
#include "Menu.h"
#include "LampShadows.h"
#include "RainOcclusion.h"
#include "Settings.h"
#include "SunCascades.h"

namespace {
bool SupportedRuntime() {
    const auto version = REL::Module::get().version();
    if (REL::Module::IsVR()) return false;  // Skyrim VR keeps its sun shadows on its own schedule: nothing to gain there
    return version == REL::Version(1, 5, 97, 0) || version == REL::Version(1, 6, 640, 0) || version == REL::Version(1, 6, 1170, 0) ||
           version == REL::Version(1, 6, 1179, 0) || version == REL::Version(1, 7, 104, 0);
}

// [Lab]: console commands from SKSE's task queue (main thread), as typed into the console. SKSE holds that queue's lock while
// its tasks run, so a coc there loads the cell under the lock: beside Engine Fixes, whose loader threads queue tasks
// (DoublePerkApply), that deadlocked (Dump Diver, 2026-11-29), so there the UI task queue runs them. The UI queue left the
// null-headset VR lab's coc late or its fade-in black (block 143), so it is not used otherwise.
void RunConsole(const std::string& commands) {
    const auto queue = [](auto&& task) {
        if (GetModuleHandleW(L"EngineFixes.dll")) SKSE::GetTaskInterface()->AddUITask(std::forward<decltype(task)>(task));
        else SKSE::GetTaskInterface()->AddTask(std::forward<decltype(task)>(task));
    };
    queue([commands] {
        auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
        std::size_t start = 0;
        while (start <= commands.size()) {
            const auto end = std::min(commands.find(';', start), commands.size());
            auto command = commands.substr(start, end - start);
            start = end + 1;
            std::erase_if(command, [](char c) { return c == '\r' || c == '\n'; });
            while (!command.empty() && command.front() == ' ') command.erase(command.begin());
            if (command.empty()) continue;
            // save/load go through the game's save manager (a console "save" run as a script writes nothing on Skyrim VR).
            if (command.starts_with("save ") || command.starts_with("load ")) {
                if (auto* manager = RE::BGSSaveLoadManager::GetSingleton()) {
                    const auto name = command.substr(5);
                    if (command[0] == 's') manager->Save(name.c_str());
                    else manager->Load(name.c_str());
                    logger::info("Lab launch: ran \"{}\" (save manager)", command);
                }
                continue;
            }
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

// The development toggle (timer or key): the whole mod, or one part as the [Lab] keys choose.
void DevelopmentToggle() {
    const auto& s = fss::GetSettings();
    if (!s.labTogglePart.empty()) fss::menu::TogglePart(s.labTogglePart);
    else if (s.labToggleRain) fss::sun::ToggleRain();
    else if (s.labToggleInnerAge) fss::sun::ToggleInnerAge();
    else if (s.labToggleMarks) fss::sun::ToggleMarks();
    else if (s.labToggleNearAge) fss::sun::ToggleNearAge();
    else if (s.labToggleAggressive) fss::sun::ToggleAggressive();
    else if (s.labToggleSunCache) fss::lamps::ToggleSunCache();
    else fss::sun::Toggle();
}

// [Lab] WalkSeconds: holds the movement key the way the lab probe does on SE/AE (a button event sent to the game's input
// sinks), so a Skyrim VR run can walk. The player's position is logged at each turn, as proof that it moved.
void WalkKey(bool forward, bool down, float heldSecs) {
    SKSE::GetTaskInterface()->AddTask([forward, down, heldSecs] {
        auto* devices = RE::BSInputDeviceManager::GetSingleton();
        auto* events = RE::UserEvents::GetSingleton();
        if (!devices || !events) return;
        const std::uint32_t key = forward ? 17 : 31;  // W, S
        auto* event = RE::ButtonEvent::Create(RE::INPUT_DEVICE::kKeyboard, forward ? events->forward : events->back, key, down ? 1.0f : 0.0f, heldSecs);
        if (!event) return;
        RE::InputEvent* head = event;
        devices->SendEvent(&head);
        delete event;
        if (down)
            if (auto* player = RE::PlayerCharacter::GetSingleton()) {
                const auto at = player->GetPosition();
                logger::info("Lab walk: {} from ({:.0f}, {:.0f}, {:.0f})", forward ? "forward" : "back", at.x, at.y, at.z);
            }
    });
}

// [Lab] Shots: presses the game's screenshot key (Print Screen) the way WalkKey presses W, for runs without the lab probe.
void ScreenshotKey() {
    SKSE::GetTaskInterface()->AddTask([] {
        auto* devices = RE::BSInputDeviceManager::GetSingleton();
        auto* events = RE::UserEvents::GetSingleton();
        if (!devices || !events) return;
        for (const float value : {1.0f, 0.0f}) {
            auto* event = RE::ButtonEvent::Create(RE::INPUT_DEVICE::kKeyboard, events->screenshot, 0xB7, value, value ? 0.0f : 0.1f);
            if (!event) return;
            RE::InputEvent* head = event;
            devices->SendEvent(&head);
            delete event;
        }
        logger::info("Lab screenshot taken");
    });
}

// [Lab] SwayDegrees: the player's heading swings around where it started (a stand-in for head movement on VR), its phase
// restarting with every window so the screenshot at each window's end is taken from the same heading.
std::atomic<std::int64_t> swayEpoch{0};
float SwayRadians(float degrees, float seconds) {
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() -
                     static_cast<double>(swayEpoch.load()) / 1e9;
    return static_cast<float>(degrees * 3.14159265358979 / 180.0 * std::sin(6.28318530717959 * t / seconds));
}
// Skyrim VR: the game turns the player to the headset every frame, so a heading set from here does not turn the view. The
// lab sways the headset itself instead: the poses OpenVR hands the game (IVRCompositor_022::WaitGetPoses and GetLastPoses,
// slots 2 and 3; TrackedDevicePose_t is 80 bytes, its first member the 3x4 device-to-tracking matrix) are turned about the
// vertical axis (OpenVR's +Y), as a head turning would.
using PosesFn = int(__fastcall*)(void* self, void* render, std::uint32_t renderCount, void* game, std::uint32_t gameCount);
PosesFn originalWaitPoses = nullptr, originalLastPoses = nullptr;
float swayDegrees = 0.0f, swaySeconds = 3.0f, headHeight = 0.0f;  // headHeight: metres added to the headset's height (the null headset sits on the floor)
void TurnPoses(void* poses, std::uint32_t count) {
    if (!poses || !count) return;
    const float a = SwayRadians(swayDegrees, swaySeconds), c = std::cos(a), s = std::sin(a);
    auto* m = static_cast<float*>(poses);  // device 0 is the headset
    for (int col = 0; col < 4; ++col) {
        const float x = m[0 * 4 + col], z = m[2 * 4 + col];
        m[0 * 4 + col] = c * x + s * z;
        m[2 * 4 + col] = -s * x + c * z;
    }
    m[1 * 4 + 3] += headHeight;
}
int __fastcall WaitPosesThunk(void* self, void* render, std::uint32_t renderCount, void* game, std::uint32_t gameCount) {
    const int result = originalWaitPoses(self, render, renderCount, game, gameCount);
    TurnPoses(render, renderCount);
    TurnPoses(game, gameCount);
    return result;
}
int __fastcall LastPosesThunk(void* self, void* render, std::uint32_t renderCount, void* game, std::uint32_t gameCount) {
    const int result = originalLastPoses(self, render, renderCount, game, gameCount);
    TurnPoses(render, renderCount);
    TurnPoses(game, gameCount);
    return result;
}
bool SwayHeadset(float degrees, float seconds) {
    swayDegrees = degrees;
    headHeight = fss::GetSettings().labHeadHeight;
    swaySeconds = seconds;
    using GetInterfaceFn = void*(__cdecl*)(const char* version, int* error);
    auto* openvr = GetModuleHandleW(L"openvr_api.dll");
    auto get = openvr ? reinterpret_cast<GetInterfaceFn>(GetProcAddress(openvr, "VR_GetGenericInterface")) : nullptr;
    int error = 0;
    void* compositor = get ? get("IVRCompositor_022", &error) : nullptr;
    if (!compositor) {
        logger::warn("Lab sway: no IVRCompositor_022 (error {}); the headset is not swayed", error);
        return false;
    }
    auto** table = *static_cast<void***>(compositor);
    originalWaitPoses = reinterpret_cast<PosesFn>(table[2]);
    originalLastPoses = reinterpret_cast<PosesFn>(table[3]);
    void* wait = reinterpret_cast<void*>(&WaitPosesThunk);
    void* last = reinterpret_cast<void*>(&LastPosesThunk);
    REL::safe_write(reinterpret_cast<std::uintptr_t>(&table[2]), &wait, sizeof(wait));
    REL::safe_write(reinterpret_cast<std::uintptr_t>(&table[3]), &last, sizeof(last));
    logger::info("Lab sway: the headset pose turns {:.1f} degrees either way every {:.1f} s, raised {:.2f} m (OpenVR poses)", degrees, seconds, headHeight);
    return true;
}
void StartSway(float degrees, float seconds) {
    if (REL::Module::IsVR()) {
        SwayHeadset(degrees, seconds);
        return;
    }
    std::thread([degrees, seconds] {
        auto base = std::make_shared<std::atomic<float>>(0.0f);
        auto haveBase = std::make_shared<std::atomic<bool>>(false);
        for (;;) {
            std::this_thread::sleep_for(16ms);
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() -
                             static_cast<double>(swayEpoch.load()) / 1e9;
            const float delta = static_cast<float>(degrees * 3.14159265358979 / 180.0 * std::sin(6.28318530717959 * t / seconds));
            SKSE::GetTaskInterface()->AddTask([base, haveBase, delta, degrees, seconds] {
                auto* p = RE::PlayerCharacter::GetSingleton();
                if (!p) return;
                if (!haveBase->load(std::memory_order_relaxed)) {
                    base->store(p->data.angle.z, std::memory_order_relaxed);
                    haveBase->store(true, std::memory_order_relaxed);
                    logger::info("Lab sway: heading swings {:.1f} degrees either way every {:.1f} s", degrees, seconds);
                }
                p->SetHeading(base->load(std::memory_order_relaxed) + delta);
            });
        }
    }).detach();
}

// [Lab]: once the world loaded, switch on and off on a timer and quit at the end (a launch without console or input).
void StartLabTimer() {
    static std::atomic<bool> started{false};
    const auto& s = fss::GetSettings();
    if ((!s.labToggleSeconds && !s.labQuitSeconds) || started.exchange(true)) return;
    fss::frames::Install();  // the toggle windows count presented frames (on VR nothing else may have installed the clock)
    if (!s.labWorldConsole.empty()) RunConsole(s.labWorldConsole);
    swayEpoch = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (s.labSwayDegrees > 0.0f) StartSway(s.labSwayDegrees, s.labSwaySeconds);
    std::thread([toggle = s.labToggleSeconds, quit = s.labQuitSeconds, walk = s.labWalkSeconds] {
        const auto begin = std::chrono::steady_clock::now();
        auto next = begin + std::chrono::seconds(toggle ? toggle : 1);
        auto turn = begin;
        bool forward = false;
        for (;;) {
            std::this_thread::sleep_for(200ms);
            const auto now = std::chrono::steady_clock::now();
            if (quit && now - begin >= std::chrono::seconds(quit)) {
                if (walk) WalkKey(forward, false, static_cast<float>(walk));
                RunConsole("qqq");
                return;
            }
            if (walk && now >= turn) {
                if (now != begin && turn != begin) WalkKey(forward, false, static_cast<float>(walk));
                forward = !forward;
                WalkKey(forward, true, 0.0f);
                turn = now + std::chrono::seconds(walk);
            }
            if (toggle && now >= next) {
                // Every window's frame rate, whatever is switched (a baseline run with the plugin off switches nothing).
                static std::uint64_t windowFrom = 0;
                static auto windowAt = begin;
                if (const auto frame = fss::frames::Count(); frame) {
                    const double seconds = std::chrono::duration<double>(now - windowAt).count();
                    if (windowFrom && frame > windowFrom && seconds > 0.0)
                        logger::info("Lab window: {} frames in {:.2f} s, {:.2f} ms/frame ({:.1f} FPS)", frame - windowFrom, seconds,
                                     1000.0 * seconds / static_cast<double>(frame - windowFrom), static_cast<double>(frame - windowFrom) / seconds);
                    windowFrom = frame;
                    windowAt = now;
                }
                if (fss::GetSettings().labShots) {
                    ScreenshotKey();
                    std::this_thread::sleep_for(500ms);  // the shot shows the window that is ending
                }
                Heartbeat();
                DevelopmentToggle();
                swayEpoch = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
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
                    SKSE::GetTaskInterface()->AddTask([] {
                        auto* ui = RE::UI::GetSingleton();
                        if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) return;
                        if (REL::Module::IsVR() && ui->IsMenuOpen("Fader Menu")) {
                            if (auto* queue = RE::UIMessageQueue::GetSingleton())
                                queue->AddMessage(RE::FaderMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
                            logger::info("Lab launch: the VR fade-in stayed black; hid the fader menu");
                        }
                        const auto* player = RE::PlayerCharacter::GetSingleton();
                        const auto* cell = player ? player->GetParentCell() : nullptr;
                        const char* cellId = cell ? cell->GetFormEditorID() : nullptr;
                        if (cellId && std::string_view(cellId).starts_with("VRPlayroom")) {
                            if (tries.fetch_add(1) < 3) {
                                logger::info("Lab launch: still in the VR menu room; sending the commands again");
                                RunConsole(fss::GetSettings().labConsole);
                            }
                            return;
                        }
                        if (timerStarted.exchange(true)) return;
                        logger::info("Lab launch: in the world; timer started");
                        StartLabTimer();
                    });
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
                DevelopmentToggle();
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
    const auto lampSize = fss::lamps::MapSize();
    const auto created = fss::lamps::GameMapSize();
    logger::info("Game shadow settings: iNumSplits {}, fShadowDistance {}, iShadowMapResolution {}{}{}", splits ? std::to_string(splits->GetInteger()) : "?",
                 distance ? std::format("{:.0f}", distance->GetFloat()) : "?", resolution ? std::to_string(resolution->GetInteger()) : "?",
                 created ? std::format(" (shadow maps created at {})", created) : std::string(), lampSize ? std::format(", lamp shadow maps {}", lampSize) : std::string());
    // A value a later file set (a mod's .ini in Data, say) wins over SkyrimPrefs.ini's, and the settings page saves there.
    const char* path = prefs && prefs->subKey[0] ? prefs->subKey : nullptr;
    const int inFile = path ? static_cast<int>(GetPrivateProfileIntA("Display", "iShadowMapResolution", 0, path)) : 0;
    logger::info("SkyrimPrefs.ini: {} (iShadowMapResolution {})", path ? path : "not known", inFile ? std::to_string(inFile) : "not set");
    if (resolution && inFile && inFile != resolution->GetInteger())
        logger::warn("SkyrimPrefs.ini has iShadowMapResolution={}, but the game uses {}: a file read after it sets the resolution", inFile, resolution->GetInteger());
}

void OnMessage(SKSE::MessagingInterface::Message* a_message) {
    try {
        switch (a_message->type) {
        case SKSE::MessagingInterface::kPostLoad:
            fss::menu::Register();
            fss::compat::Detect();
            if (fss::GetSettings().enabled) {
                SKSE::AllocTrampoline(1024);  // entry stubs, call hooks, jumps and the rain stubs (about 250 to 400 bytes used)
                installed = fss::sun::Install();
                fss::rain::Install();
                fss::lamps::InstallMapSize(installed);  // before the renderer creates its targets
                // Lamps come through the sun module's detours; beside Open Shaders on AE or Bottled Shaders they install after data load.
                if (installed && !fss::compat::OpenShadersAE() && (REL::Module::IsVR() || !fss::compat::DeferRenderHooks())) fss::lamps::Install();
            } else {
                logger::info("Enabled=0: nothing installed");
            }
            break;
        case SKSE::MessagingInterface::kDataLoaded:
            LogShadowSettings();
            if (fss::GetSettings().enabled && fss::GetSettings().vrAccumulateFirstOff) fss::sun::SwitchOffAccumulateFirst();
            fss::sun::CheckGameSettings();
            fss::sun::InstallLate();
            installed = fss::sun::Installed();
            if (installed && (fss::compat::OpenShadersAE() || (!REL::Module::IsVR() && fss::compat::DeferRenderHooks()))) fss::lamps::Install();
            if (const auto& trampoline = SKSE::GetTrampoline(); !trampoline.empty())
                logger::info("Hook space: {} of {} bytes used", trampoline.allocated_size(), trampoline.capacity());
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
            fss::rain::Reset();
            fss::lamps::Reset();
            break;
        case SKSE::MessagingInterface::kNewGame:
            fss::sun::Reset("new game");
            fss::rain::Reset();
            fss::lamps::Reset();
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
    fss::LoadSettings();
    const auto messaging = SKSE::GetMessagingInterface();
    if (!messaging || !messaging->RegisterListener(OnMessage)) {
        logger::critical("Could not register for SKSE messages");
        return false;
    }
    return true;
}
