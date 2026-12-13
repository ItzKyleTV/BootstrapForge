# Endless project benchmark integration (PB06)

This standalone, opt-in CMake project connects real BootstrapForge and EndlessEngine code to the existing native project benchmark runner. No production source changes or automatic baseline promotion. Existing default build/test targets do not include these fixtures.

## Qualified workloads

- EngineFrame: 100 or 1000 bodies, 32 frame orientation transactions, verifies exact revision increments, current and historical orientations and body count. Reports body sharing as an observed exact count (current qualified build: 32). Region timing measures commit and verification, not all process time. Uses existing Engine test helper source; a future API migration may require adapting the fixture.
- ForgeParser: 100 or 1000 generated project declarations, 64 repeated parses; every AST node type/name/order and diagnostic state checked. Declares input bytes and verified node counts.
- Both omit allocation metrics because production allocations do not use the explicit PMR adapter; unobserved allocations are not represented as zero. Region times are workload-declared steady elapsed observations.

## Build and prepare

Use a trusted Windows MSVC x64 Release toolchain, existing explicitly chosen Release static libraries, and a new dedicated workspace. No automatic rebuild of those libraries; build them separately using their projects' own conventions if needed. Verify actual selected libraries and source inputs before and after the build and benchmark. Example local paths:

```powershell
$forge = 'C:\EndlessProjects\BootstrapForge'
$engine = 'C:\EndlessProjects\EndlessEngine'
$workspace = 'C:\EndlessProjects\BootstrapForge\out\benchmarks\my-new-run'
$engineLib = "$engine\.bootstrapforge\build\Engine\Release\EndlessEngine.lib"
$forgeLib = "$forge\out\build\vs2022-release\lib\Release"
$cli = "$forge\out\build\vs2022-release\bin\Release\BootstrapForgeCLI.exe"
$runner = "$forge\out\build\vs2022-release\bin\Release\BootstrapForgeProjectBenchmark.exe"
New-Item -ItemType Directory $workspace
cmake -S "$forge\Benchmarks" -B "$workspace\build" -G "Visual Studio 17 2022" -A x64 "-DENGINE_ROOT=$engine" "-DENGINE_LIBRARY=$engineLib" "-DFORGE_LIBRARY_DIR=$forgeLib"
cmake --build "$workspace\build" --config Release --parallel 4
cmake "-DWORKSPACE=$workspace" "-DCLI=$cli" "-DENGINE_ROOT=$engine" "-DENGINE_LIBRARY=$engineLib" "-DFORGE_LIBRARY_DIR=$forgeLib" -P "$forge\Benchmarks\PrepareCatalogs.cmake"
```

Stop on any nonzero command status. The preparation script copies and fingerprints selected sources and headers, observes selected static library identities, emits separate engine/forge catalogs, and refuses existing target names. It does not launch workloads, modify libraries, or promote baseline history. It assumes a trusted exclusive staging directory and cooperative access; no security boundary or atomic multi-file publication is claimed. Discard incomplete staging directories manually if desired; never automatically reset project builds. Selected source/library declarations do not attest compiler dependency closure or prove which inputs produced a binary. The CMake script is qualified on this machine; no PowerShell script execution policy change needed.

## Run and inspect

```powershell
$ee = "$workspace\build\Release\EngineFrame.exe"
$bf = "$workspace\build\Release\ForgeParser.exe"
& $runner --with-provenance --workspace $workspace --baseline $ee --candidate $ee --manifest engine-catalog.json --cases bodies-100,bodies-1000
& $runner --with-provenance --workspace $workspace --baseline $bf --candidate $bf --manifest forge-catalog.json --cases declarations-100,declarations-1000
```

Retain each stdout JSON report as UTF-8 without BOM, under distinct new filenames in the workspace; use `--inspect-provenance REPORT_REL --workspace ABS` to validate it. Exit 0 qualifies, 8 indicates a measured regression, 2 refuses. A same-image pairing checks repeatability and correctness, not an optimization. For genuine before/after testing, explicitly select matching trusted baseline/candidate images and a common case contract, review their identities and declared inputs. Catalog fingerprints include selected library declarations; a change to referenced declarations creates a distinct case identity and must not be silently compared against an old baseline. Keep prior reports/history intact. Existing PB03 history admission remains explicit and requires pinned report/head digests and the unverified-environment acknowledgment; no automatic admission. Separate native GPU/CPU/I/O profile wrappers are not interchangeable with structured catalog reports.

## Current inventory

Observed 2026-12-05: active roots C:\EndlessProjects\BootstrapForge and C:\EndlessProjects\EndlessEngine. C:\Endless\Products\EndLessDecipher contains six zero-byte model headers; EndlessForge, EndlessObservatory, EndlessSpire contain no files. No buildable workload observed for those scaffolds. C:\Endless\Products\EndlessEngine is empty; use the active Engine root instead. BootstrapForgeold/BoostrapForgeold are legacy directories, not active integration targets. Add future project fixtures/catalogs when real executable correctness contracts exist.

Evidence: out/agent-handoffs/bf-pb06a-integration-20261205. Both manual and reusable CMake preparation sweeps qualified (4 unique cases, 8 case runs, 112 measured launches, 16 warmups, 96 declared metric medians independently recomputed). No new production baseline or Engine modifications. Existing native runner is the unified execution interface; no additional shell launcher is needed.
