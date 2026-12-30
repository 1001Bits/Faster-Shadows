// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::menu {
// The settings page in SKSE Menu Framework, when it is installed (at plugin load).
void Register();
// [Lab] TogglePart: what the page's checkbox for one part does (cascades, mask, lamps or rain), for timed A/Bs.
void TogglePart(std::string_view part);
}  // namespace fss::menu
