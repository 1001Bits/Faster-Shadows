// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>

namespace fps {
// What InstallShadowHooks installs when another mod changed one of the engine functions it checks (2026-11-13; 1.0.8 installed
// nothing at all then). Only what needs a changed function stands down; what each feature needs, as the code reads them:
//  - the sun light's UpdateCamerasI (vtable site 0) publishes each frame's sun state (PublishSun): the staggered cascades plan there,
//    and the sun caster rules (the sun, actor and small-caster rules in the sun registration filter) read what it publishes. The
//    sun cull worker, the sun-glare poll and the rain occlusion rule only lose its per-frame poll of the menu (the lamps and the
//    menu watcher poll too);
//  - its Render (site 3) leaves the kept cascades out, and builds the command buffers of the worker's new shadow passes once the
//    cascades have drawn: the staggered cascades and the sun cull worker (with its caster query) need it;
//  - the omni lamp culler's two sites (1 and 2) carry the caster rules on omni lamps;
//  - the shadow-map registration handler is what the sun, spot and omni registration filters hand on to: the staggered cascades
//    (their filter keeps a kept cascade's accumulator empty), the sun caster rules, the spot lamp rules and lamp reuse's filter;
//  - the rain occlusion registration handler is the rain occlusion rule's;
//  - the world camera getter is read by the lamp caster rules and VR's cascade redraw.
// Cull skipping, the slice guard, the static shadow cache and slice copy-back follow the staggered cascades. Lamp shadow reuse (with
// what rests on it), rain occlusion slicing, the query jobs and the sun-glare poll check their own sites wherever they install.
struct InstallNeeds {
    bool cadence{}, sunRules{}, worker{}, glare{}, rainRule{}, omniRules{}, spotRules{}, lampFilter{}, vrRedraw{};
    bool vr{}, cbro{};  // on Fallout 4 VR, or next to CBRO, the sun update site stays the engine's
};
struct ForeignSites {
    std::array<bool, 4> hooks{};  // the profile's vtable sites: the sun's UpdateCamerasI, the omni lamp culler (two), the sun's Render
    bool shadowHandler{}, occlusionHandler{}, camera{};
};
// The vtable sites these needs take.
inline std::array<bool, 4> NeededSites(const InstallNeeds& n) noexcept {
    const bool update = (n.cadence || n.sunRules || n.worker || n.glare || n.rainRule) && !n.vr && !n.cbro;
    const bool render = (n.cadence || n.worker) && !n.vr;
    return {update, n.omniRules, n.omniRules, render};
}
// The needs that remain once everything that needs a changed function has stood down. A changed site that nothing needs changes
// nothing; the sites to hook are then NeededSites(result) without the changed ones (InstallSites).
inline InstallNeeds StandDown(InstallNeeds n, const ForeignSites& f) noexcept {
    if (f.camera) n.omniRules = n.spotRules = n.vrRedraw = false;
    if (f.shadowHandler) n.cadence = n.sunRules = n.spotRules = n.lampFilter = false;
    if (f.occlusionHandler) n.rainRule = false;
    const auto sites = NeededSites(n);
    if (f.hooks[0] && sites[0]) n.cadence = n.sunRules = false;
    if (f.hooks[3] && sites[3]) n.cadence = n.worker = false;
    if ((f.hooks[1] || f.hooks[2]) && sites[1]) n.omniRules = false;
    return n;
}
inline std::array<bool, 4> InstallSites(const InstallNeeds& remaining, const ForeignSites& f) noexcept {
    auto sites = NeededSites(remaining);
    for (std::size_t i = 0; i < sites.size(); ++i) sites[i] = sites[i] && !f.hooks[i];
    return sites;
}
struct HookOutcome {
    bool active{}, rollbackComplete{true}, protectionsRestored{true};
};
// Page restoration failure rolls back our pointer writes as well. Callbacks
// remain inert unless this entire transaction succeeds.
template<class Backend>
HookOutcome InstallTransaction(std::size_t count, Backend& backend) {
    if (!backend.Prepare()) return {false, true, backend.Restore()};
    std::size_t written = 0;
    while (written < count && backend.Replace(written)) ++written;
    if (written == count && backend.Restore()) return {true, true, true};
    while (written) backend.Rollback(--written);
    const bool finalRestore = backend.Restore();
    bool clean = true;
    for (std::size_t i = 0; i < count; ++i) clean = !backend.Owned(i) && clean;
    return {false, clean, finalRestore};
}
} // namespace fps
