# Faster Shadows

An F4SE plugin that makes Fallout 4's sun, lamp, and rain shadows cheaper to draw, so the game runs faster with shadows that look the same. Current version is **1.1.3**.

Native profiles cover the verified **Fallout 4 1.10.163.0, Next-Gen 1.10.984.0, 1.11.191.0, 1.11.221.0, 1.11.240.0 and Fallout 4 VR 1.2.72.0** executables. 1.10.163 and 1.11.240 are tested in game; 1.10.984, 1.11.191, 1.11.221 and VR are verified statically against the executables' code. Next-Gen 1.10.980, other Anniversary builds and GOG are not supported.

## What it does

Fallout 4 draws the sun's shadows as three cascades, near to far, and redraws and re-culls every cascade every frame. Faster Shadows keeps that work where the eye can see it:

- **Staggered sun cascades with slice copy-back and far-cascade full-map fit.** The nearest cascade still renders every frame. The middle cascade renders every second frame (or up to 25 ms at high FPS) and the far cascade every fourth (or up to 50 ms), at most two waiting in one frame. `SliceCopyBack` saves kept sun slices before outdoor lamps overwrite them and copies them back on kept frames, so town street lanterns (such as in Diamond City) no longer force middle-cascade redraws every frame. `FullMapFit` expands the far cascade to the full shadow-map texture at the same texel size so kept far cascades survive camera turns up to `FullMapMaxTurn` (15 degrees) while still covering the turned view.
- **No cull for a kept cascade.** A cascade that keeps its map also skips gathering its casters.
- **Sun casters and caster query on a worker thread.** The sun cascades' casters and previs caster visibility query run beside the G-buffer and main view instead of blocking the main thread, with isolated worker previs (`IsolateWorkerPrevis`) and serialized queued lighting (`SerializeQueuedLighting`).
- **Rain occlusion slicing and query skipping.** While it rains, the rain occlusion map renders every 3rd frame (`MapFrames=3`), its `DoQuery` visibility block is skipped on kept frames (`SkipQuery=1`, replaying tracked roots), and rebuilds are phase-aligned away from heavy sun cascade redraws.
- **Dynamic-object query parallelism.** Extra engine jobs (`ExtraQueryJobs=4`) and 32-record chunking accelerate moving-object visibility queries.
- **Lamp shadow reuse, offscreen skip, and zero-lag Umbra wall occlusion culling.** Lamp shadow mods add dozens of shadowed lamps, and the game culls and draws every one of them every frame. Where two or more shadowed lamps are in view (`AutoLamps`; or always, with `Reuse=1`), a lamp whose shadow would come out the same keeps a copy of its shadow map and its light pass samples that copy directly (`LightFromCopy`) instead of redrawing it:
  - lamps wholly outside the view frustum (`SkipOffscreen`, with `eShape == 6` spot-cone and `farPlane` reach guards so lanterns and long spotlights never lose shadows) skip their shadow maps completely; optional exterior CPU `Umbra::OcclusionBuffer::testAABB` wall occlusion (`OcclusionCull=1`, off by default) can also skip wall-occluded lamps;
  - characters near a still lamp are drawn on top of the copy every frame, so their shadows stay smooth;
  - doors, furniture and other objects that can move are followed every frame, and the lamp draws again when one moves;
  - a lamp with nothing moving in its light draws in full only every 16th frame (`StillRefreshFrames`), one with something moving every 4th (`RefreshFrames`), and every 4th while the workshop is open;
  - above 60 FPS those waits are counted in time instead (`RefreshByTime`), so a higher frame rate does not redraw lamps more often;
  - the list of objects the game prepares every frame for spot lamps to cull is only filled on the frames where one culls (`LazyCullList`);
  - the Pip-Boy light and other lights carried by the player are never reused.
- **Optional, off by default: fewer tiny shadows** (caster rules ported from dnai92's [Skyrim Performance Solution](https://github.com/dnai92/skyrimPerformanceSolution) 1.0.52). On top of the staggered cascades they saved about 0.1 ms of shadow drawing per frame, too little to show in the frame rate, so 1.0 ships them off:
  - small, far sun casters, judged by shadow length (radius / sin(sun elevation)); never in the nearest cascade or below 10 degrees of sun elevation;
  - small, far casters of point and spot lamps outdoors; casters close to a lamp, and casters whose shadow can grow large within its reach, keep their shadows;
  - characters beyond about 50 m (3500 units) cast no sun or lamp shadows;
  - small objects left out of the top-down rain occlusion map (`[RainOcclusion]`; rain or snow can then fall
    through small roofs).

Main-view geometry, precombines and previs stay intact.

**Fallout 4 VR** already staggers its own sun cascades, so the desktop cascade features and the worker thread stay off there. VR gets a cascade redraw (`[VR]` in the INI): VR refits a far cascade only every few frames, so a cascade the head moved or turned away from joins the game's next refit. The redraw only adds to the game's schedule, and to that of Fallout 4 VR Shadow Boost, which works alongside it. The optional caster rules work on VR too. The plugin hooks each pass where Fallout 4 actually registers its casters, verified in Ghidra (see [port decisions](docs/PORTING_ANALYSIS.md)).

## Measured gains

Fallout 4 1.10.163, High preset, vsync off, real-time clock running, balanced multi-round windows within each launch (`fs134` / `fs133`, 2026-12-10 to 11):

| Scenario | Vanilla | Faster Shadows 1.1.0 | Gain vs Vanilla |
|---|---|---|---|
| Diamond City noon (1080p, walk + turn) | 14.35 ms (69.7 FPS) | 9.41 ms median (106.2 FPS) | **+53.2% FPS** |
| Diamond City noon (1080p, 60 deg/s turn) | 13.20 ms (75.8 FPS) | 8.87 ms (112.8 FPS) | **+48.8% FPS** |
| Diamond City noon (1080p, 120 deg/s fast turn) | 12.63 ms (79.2 FPS) | 9.08 ms (110.1 FPS) | **+39.0% FPS** |
| Diamond City rain (1080p, walk + turn) | 15.67 ms (63.8 FPS) | 9.90 ms (101.0 FPS) | **+58.3% FPS** |
| Fort Hagen night, Wasteland Illumination (1080p, walk + turn) | 24.41 ms (41.0 FPS) | 7.91 ms (126.4 FPS) | **+208.6% FPS** |
| Fort Hagen night, Wasteland Illumination (1080p, 60 / 120 deg/s turn) | — | 7.53 ms (132.8 FPS) / 7.89 ms (126.8 FPS) | **+11% to +15% over 1.0.9** |
| Fort Hagen night, Wasteland Illumination (4K UHD, GPU-bound) | 38.65 ms (26.0 FPS) | 24.75 ms (40.6 FPS) | **+57.6% FPS** |

**Shadows look the same.** Consecutive-frame pixel comparisons (still, walking, 96-degree panning, and 180-degree instant snap turns) in Diamond City, Lexington, Sanctuary, Cooke's house (`DmndStandsCooke01`), and Fort Hagen (`FortHagenExt`) matched vanilla/OFF control variance with zero shadow pop-in. See [performance results](docs/PERFORMANCE_RESULTS.md) and [benchmark method](docs/BENCHMARK_METHOD.md).

## Installation and settings

Install the archive with MO2 or Vortex. Requires matching [F4SE](https://f4se.silverlock.org/) and [Address Library](https://www.nexusmods.com/fallout4/mods/47327); on VR, F4SEVR and the VR Address Library for F4SEVR. Remove the old FalloutPerformanceSolution plugin first, to avoid duplicate hooks.

Settings are in `Data/F4SE/Plugins/FasterShadows.ini`, read at startup. Sections: `[SunShadows]` (the cascades, the worker and the optional sun caster rule), `[LampShadows]` (lamp shadow reuse), `[PointShadows]` (point and spot lamps), `[ActorShadows]`, `[RainOcclusion]` and `[Optimizations]`.
- **Development controls** (off by default; `DevelopmentControls=1` in the INI or the MCM switch): **F10** then turns the plugin off and on while the game is in the foreground, to compare with vanilla; the log records each switch. `ToggleKey` uses Windows virtual-key values (121 = F10). The key is read where sun shadows are drawn, so it does nothing in interiors without sun shadows.
- With the [Mod Configuration Menu](https://www.nexusmods.com/fallout4/mods/21497) installed, its Faster Shadows page switches each part off and on: the whole plugin, the staggered cascades, the cull skip, the worker thread, lamp shadow reuse and the VR cascade redraw apply at once; the optional caster rules apply at the next start. MCM saves to `Data/MCM/Settings/FasterShadows.ini`, and a saved choice wins over the same option in `FasterShadows.ini`.
- `DryRun=1` keeps every caster's shadow (the rules only count with `Diagnostics=1`); the staggered cascades and the worker stay on.
- `Enabled=0` installs no hooks. Each caster rule has its own `Enabled`; all are off by default.
- `Diagnostics=1` writes per-pass counters and periodic reports to `FasterShadows.log`; this adds measurement overhead.
- A wait on the sun cull worker that lasts 2 seconds is logged; one that lasts 30 seconds (`HangDumpSeconds`, 0 off) also writes `FasterShadows-hang.dmp` to the F4SE log folder, once per session.
- Stronger thresholds than the defaults can make missing shadows visible: the rules trade small, far shadows for speed.

A foreign hook at a required vtable site makes the plugin install nothing and log the reason; a foreign shadow-map registration entry switches only that rule off.

**CBRO** (Confidence-Based Runtime Occlusion, 1.10.163 only) and Faster Shadows work together: CBRO leaves out the sun's shadow casters it can prove unseen and trims the far cascade, and Faster Shadows staggers the cascades and gathers on its worker thread what CBRO left. With CBRO loaded, Faster Shadows plans its cascades from the cascade cull itself instead of the sun light's update slot, which CBRO checks before it trims, and its worker runs the cull through CBRO's own wrapper; its optional caster rules stay off, since CBRO culls the same lamp passes. Tested with CBRO 1.89.1 and with Addictol 1.7.

**Draw Calls Reducer** works beside Faster Shadows once its sun shadow features (cascade cache, small caster culling and sun worker) are off: they hook the same places, and while they are on Faster Shadows stands down. When it finds them on, Faster Shadows asks once at startup whether to turn them off. Yes sets those three to 0 in `DrawCallsReducer.ini` (and in its MCM settings), keeping the old file as `.FasterShadows.bak`, and the rest of Draw Calls Reducer keeps working; on 1.10.163, where Draw Calls Reducer has already read its settings by then, the game restarts once. No is remembered in `FasterShadows-DrawCallsReducer.ini` until Draw Calls Reducer or those settings change.

SPS's texture streaming is not ported: Fallout 4 streams textures natively.

## Building and checking

Visual Studio 2022 C++ tools, CMake 3.25+, and Python 3.12 are used here. The source archive includes CommonLibF4 and the exact dependency source trees. CommonLibF4 is pinned to `ba22620e455dffaf1d7021c16b0728dc28f1ddae`. If obtaining this project's files without the included library, restore it with:

```powershell
git clone https://github.com/alandtse/CommonLibF4.git external/CommonLibF4
git -C external/CommonLibF4 checkout ba22620e455dffaf1d7021c16b0728dc28f1ddae
```

Provide an existing `x64-windows-static-md` vcpkg installation of mmio, rapidcsv, spdlog and fmt. For example:

```powershell
python -B tools/build.py --dependencies C:/path/to/vcpkg/installed/x64-windows-static-md
python -B -m unittest discover -s tests -p 'test_*.py' -v
python -B tools/verify_port.py
python -B tools/package.py
```

`tools/build.py` cleans environment-key casing, builds Release, and runs CTest. It never deploys to installed games. `tools/package.py` refuses stale evidence: it needs a fresh successful build/test record and a statically verified DLL. Static verification uses `pefile`, `capstone` and the local executable paths in `tools/inspect_engine.py`; `tools/verify_port.py --engine-only` checks the executables without a built DLL. Tests can also be built with `FPS_BUILD_PLUGIN=OFF` on other platforms; the Windows coordination tests require pywin32.

License: GPL-3.0-or-later with the [modding exceptions](EXCEPTIONS.md). Credit: dnai92 for the shadow rules; Bryant-21 (Fallout 4 Community Shaders) for the sun-cull worker-thread design; Asciimov for the Fallout integration. See [third-party provenance](THIRD_PARTY.md).
