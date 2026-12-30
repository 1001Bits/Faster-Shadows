# Source and dependency provenance

| Component | Repository / pin | License / use |
|---|---|---|
| SPS shadow policy | https://github.com/dnai92/skyrimPerformanceSolution at `0e2a5c16e47ff401d0b6b70434eb4bbd091a2aa5` (1.0.52; the first port used `eac4ac3ef63de0d346f7e2c027c7a513fff586f9`, 1.0.11) | GPL-3.0-or-later with exceptions. Adapted in `src/ShadowPolicy.h`: the size/distance, sun-elevation and near-light rules, the 1.0.35 lamp shadow-size scale, distant-actor shadow culling and the skylighting/precipitation radius rule, plus the 1.0.52 default thresholds. Original author dnai92 credited. |
| Fallout 4 Community Shaders (Bryant-21) | Not public; read in October 2026 | GPL-3.0. Its `bSunShadowWorker` design is reimplemented in `src/ShadowHooks.cpp` (`sunworker`) and `src/SunWorkerSite.h`: the same three `CullingJob::QBatchEnabled` answers, the accumulate-site decoding, the worker thread set up like a job thread, and the `BeginAccumulation` guard. Its staggered-cascade rules are rebuilt for comparison only in `src/StaggeredCadence.h` (`CadencePolicy=1`). Bryant-21 credited. |
| Community Shaders for Skyrim | https://github.com/doodlum/skyrim-community-shaders | GPL-3.0. Idea only: its removal of the mid-frame flush from Skyrim's sun-glare occlusion poll, reimplemented for Fallout 4 in `src/ShadowHooks.cpp` (`sunglare`, `SunGlareNoFlush`, off by default). No source incorporated. |
| CommonLibF4 | https://github.com/alandtse/CommonLibF4 at `ba22620e455dffaf1d7021c16b0728dc28f1ddae` | MIT; statically linked F4SE interfaces, relocations and engine declarations. Its MIT notice is in `licenses/CommonLibF4.txt`. |
| spdlog | https://github.com/gabime/spdlog | MIT; linked logging dependency. Notice in `licenses/spdlog.txt`. |
| fmt | https://github.com/fmtlib/fmt | MIT; linked by spdlog/CommonLib. Notice in `licenses/fmt.txt`. |
| mmio / rapidcsv | CommonLib build dependencies | vcpkg-provided notices in `licenses/rsm-mmio.txt` and `licenses/rapidcsv.txt`. |
| F4SE | https://github.com/ianpatt/f4se | Required user-installed extender, not redistributed. Official current `GameReferences.cpp` independently confirms AE 1.11.240 player global RVA `0x32DD370`. |
| CBRO | https://github.com/akavkl/Confidence-Based-Runtime-Occlusion-System/tree/previs-feed at `3d077d0a0a71e48d7306128b5fef17210f9ae5a3` (1.84); original review used main 1.28 | Inspected to establish overlap and the exact shared point hook. No CBRO source incorporated. |

The upstream checkout and research tools under `upstream/` are not runtime dependencies and are excluded from the mod package. Game executables and game assets are not redistributed. `evidence/engine-profiles.json` records the local executable hashes and the exact vtable/prefix facts used for verification.

The source archive includes CommonLibF4 and the corresponding fmt, spdlog, mmio and rapidcsv source trees under `external/`. Their vcpkg SPDX/version records are preserved under `evidence/dependency-*.json`. The exact local selections are in `evidence/dependency-sources.json`.

Private benchmarking uses the existing local Dynamic Texture LOD neutral
desktop/GPU probes and [Microsoft Detours](https://github.com/microsoft/Detours),
MIT licensed, for process-local Documents/AppData redirection. These private
binaries are excluded from the mod archive. The benchmark build requires the
adjacent DTL workspace and a Detours checkout under `.runtime-tests/support/Detours`;
it is not a standalone distributable game harness. Game assets and executables
are never included in either archive.
