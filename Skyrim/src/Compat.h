// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: MIT
#pragma once

namespace fss::compat {
// Logs the shadow-related mods that are loaded. After every plugin is loaded (kPostLoad).
void Detect();
// Cascades another mod owns and Faster Shadows must always let draw: SPS's far shadow cache (Anniversary Edition, opt-in)
// keeps cascade 1 itself and needs it drawn every frame. Re-read from SPS's settings every few seconds, since SPS applies
// changes to SPS.ini and its menu while the game runs.
std::uint32_t ForeignCascades();
// SPS's shadow cache for static lights (Anniversary Edition, on by default): it owns the lamps, so lamp reuse stays off.
bool SpsLampCache();
// Bottled Shaders' experimental local light shadows (LightLimitFix EnableLocalShadows) are on.
bool BottledLampCache();
// Lamplighter renders up to eight shadowed lamps and caches their maps itself, through the same lamp render: lamp reuse
// stays off beside it (idea from a review of Lamplighter; no code of it is used).
bool Lamplighter();
// Bottled Shaders (a Community Shaders fork) with its HiZ occlusion, which hooks the cull's first object registration.
bool BottledShaders();
// Bottled Shaders (or another CS fork with TreeInstancing) detours RenderMap and RenderPassImmediately in kPostPostLoad:
// our entry and pass-draw hooks go in after data load and chain onto its detours so Microsoft Detours never copies our E9.
bool DeferRenderHooks();
// Community Shaders Expanded (CommunityShaders.dll with CSX.BuildManifest.json).
bool Csx();
// Open Shaders (a Community Shaders fork) on Anniversary Edition: its persistent-pass draw hook installs only while the
// batch renderer's pass-draw calls still reach the game (kPostPostLoad), so ours go in after it and chain onto its hooks.
bool OpenShadersAE();
}  // namespace fss::compat
