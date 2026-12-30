// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <optional>
namespace fps::menu {
// The Mod Configuration Menu saves the player's choices to Data/MCM/Settings/FasterShadows.ini
// (its defaults stay in Data/MCM/Config/FasterShadows/settings.ini, never read here). A saved
// choice wins over the same option in FasterShadows.ini. Keys are MCM's: bName in the section
// the option has in FasterShadows.ini.
std::optional<bool> Saved(const wchar_t* section, const wchar_t* key) noexcept;
// Watches the settings file from a thread of its own: a file check under MO2's virtual file
// system costs milliseconds the frame must not pay. Changed() reports each new save once.
// `everySecond`, when given, runs on the watcher's thread once a second (the lamp copies' idle release).
bool Watch(void (*everySecond)() = nullptr) noexcept;
void Stop() noexcept;
bool Changed() noexcept;
}
