// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

#include "RE/Skyrim.h"
#include "SKSE/SKSE.h"

#include <spdlog/sinks/basic_file_sink.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>

namespace logger = SKSE::log;

using namespace std::literals;
