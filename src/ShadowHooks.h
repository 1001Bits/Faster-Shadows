// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "Settings.h"
namespace fps {
bool SupportedRuntime(const REL::Version& version);
bool InstallShadowHooks(const Settings& settings);
// Shadow-map registration entries exist only once the renderer has started.
void RetryRegisterHooks();
// Once the game's data is ready: menu events lamp reuse listens to (the workshop's build mode).
void WatchMenus();
// At kGameDataReady, first: lamp reuse lends the lamps' cull slots to the plugins that set up after it (True First Person).
void LendLampCulls();
// Once the game's data is ready: the watchdog that reports where the main thread and the worker are when one stops.
void StartWatchdog();
void ResetShadows();
// After a fault inside InstallShadowHooks: the rules stay off for the session (main.cpp's PostPostLoad guard).
void StopAfterFault() noexcept;
// Stop background watchdog/menu threads cleanly during process shutdown.
void ShutdownThreads() noexcept;
}
