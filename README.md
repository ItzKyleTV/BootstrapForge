# BootstrapForge

BootstrapForge is a C++23 workspace generator and reconciliation tool. This repository builds BootstrapForgeCLI and a Qt desktop client for browsing projects, editing files, running CMake builds, and reviewing guarded updates.

## Capabilities

- Validate and preview existing generate { ... } command files before applying a project plan.
- Validate version-1 desired manifests and compare declared resources with a workspace.
- Review all existing-file update candidates with reconcile-preview --review-updates.
- Apply an explicitly reviewed update batch with reconcile-update, requiring separate approvals for the batch, each file, and journal publication.
- Create one explicitly selected file or directory through separate guarded creation flows.
- Inspect retained journals and creation records with read-only commands.
- Preview ordinary reconciliation from the desktop client with an optional exact-path scope list; leaving it blank scans the full workspace.
- Exclude a bounded set of exact relative paths from a CLI read-only reconciliation preview with repeated `--exclude-scope` options.

Run BootstrapForgeCLI --help for the full command and option list.

## Build on Windows

Requirements:

- CMake 3.28 or newer
- Visual Studio 2022 with the x64 C++ toolchain and C++23 support
- Qt 6.11 Core, Gui, and Widgets for the desktop client

CMake fetches BLAKE3 and nlohmann-json when they are not already available.

Configure, build, and test Debug:

    cmake --preset vs2022-debug
    cmake --build --preset debug --config Debug
    ctest --preset test-debug

Configure and build Release:

    cmake --preset vs2022-release
    cmake --build --preset release --config Release
    ctest --test-dir out/build/vs2022-release -C Release --output-on-failure

## Read-only review

A version-1 manifest declares the desired resource state. A minimal file entry looks like this:

    {
      "version": 1,
      "resources": [
        {
          "id": "readme",
          "path": "/README.md",
          "kind": "file",
          "content": "Hello from BootstrapForge\n"
        }
      ],
      "relationships": []
    }

Review update candidates without changing the workspace:

    BootstrapForgeCLI reconcile-preview --workspace "C:\work\project" --manifest-file "C:\work\desired.json" --review-updates --json

The report includes the raw-manifest, reconciliation, and update-batch identities needed to bind an update to that review. A preview is not approval or mutation authority.

For a large self-generated workspace, an ordinary read-only preview can omit exact relative paths from scanning:

    BootstrapForgeCLI reconcile-preview --workspace "C:\work\project" --manifest-file "C:\work\desired.json" --exclude-scope .vs --exclude-scope out --exclude-scope bin --json

Each `--exclude-scope` value is one exact relative path; wildcards are not used. BootstrapForge records the configured exclusions and binds the same set through live revalidation. Descendants beneath an excluded path remain unknown, and a configured path that is not found makes the scan incomplete. Scoped previews cannot be combined with `--select-create` or `--review-updates`; creation and update review keep the full-scan policy. In the desktop client, `Project > Preview Reconciliation (Read-only)...` opens the same ordinary preview. Enter one exact workspace-relative path per line to exclude it, or leave the list blank for a full scan. `Project > Review Reconciliation Updates...` remains a separate full-scan review.

## Guarded updates and recovery

reconcile-update applies reviewed existing regular-file updates only. It requires those exact identities, a safe .bfjournal filename, and a real interactive console. Batch approval, each per-file approval, and journal-publication approval are separate; piped affirmative input is refused. The existing .bootstrapforge\journals directory must be present before the command starts.

The v1 journal is retained for explicit inspection. It records default-stream bytes; ACLs, owner, timestamps, attributes, and alternate data streams are not preserved. Updates are not an atomic multi-file transaction. BootstrapForge does not automatically roll back or clean up historical recovery records.

File creation is a separate flow. A parent must already exist; the tool does not recursively create unselected parents. Read-only recovery inspection does not authorize restoration.

See BootstrapForgeRoadmap.md and BootstrapForgeReconciliationAssessment.md for implementation status, design limits, and verification records.

## Windows CI

The [Windows build and tests workflow](.github/workflows/windows-debug-tests.yml) runs for pull requests targeting `master` and can also be started with `workflow_dispatch`. A Windows Server 2022 x64 matrix installs Qt 6.11.2 for MSVC 2022 x64, then invokes `Build-And-Test.ps1` in both Debug and Release with CTest parallelism set to 8. Each configuration gets its own external build directory, logs, and diagnostic artifact. Configure, build, and test output is uploaded even when a step fails. After both configurations pass, the workflow uploads a tested source archive and a runnable Release preview as temporary workflow artifacts. It does not create a GitHub Release.

The standalone helper accepts `-Configuration Debug` or `-Configuration Release`; it defaults to Debug. See [BUILD-AND-RUN.txt](BUILD-AND-RUN.txt) for both commands and the manual configure/build/test sequence.

To run the same clean Debug build and test sequence locally, follow the `Build-And-Test.ps1` instructions in [BUILD-AND-RUN.txt](BUILD-AND-RUN.txt).

### Source archive from Windows CI

After a successful Debug and Release run, the workflow's package-source job uploads the clean source archive as the artifact `bootstrapforge-source-<12-character commit>`. The artifact contains `BootstrapForge-source-<commit>.zip` and its adjacent `.sha256` checksum file. Artifacts are retained for 14 days. The archive contains the tracked project tree and build guide, without generated build state, user-specific CMake presets, compiled executables, or Qt runtime files.

Download both files from the successful run's Actions page, then verify the archive in PowerShell before extracting:

    $zip = Get-ChildItem -LiteralPath . -Filter 'BootstrapForge-source-*.zip'
    $expected = ((Get-Content -LiteralPath ($zip.FullName + '.sha256') -Raw).Trim() -split '\s+')[0]
    $actual = (Get-FileHash -LiteralPath $zip.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) { throw 'Source ZIP checksum mismatch.' }
    Expand-Archive -LiteralPath $zip.FullName -DestinationPath .\BootstrapForge-source

Use the included BUILD-AND-RUN.txt for the clean Debug build and test instructions.

### Runnable Release preview from Windows CI

After a successful Debug and Release run, the package-source job also uploads the tested Release client as `bootstrapforge-preview-<12-character commit>`. The artifact contains a versioned preview ZIP, a SHA-256 file, the Qt runtime and plugins needed by the client, the launcher, and the CLI. It is retained for 14 days and is bound to the exact commit tested by the workflow. The package excludes developer runtime executables, test/build outputs, PDBs, and the VC++ redistributable installer. A Microsoft Visual C++ 2015–2022 x64 Redistributable installation may be required on the machine that runs it.

Download the artifact from the successful run's Actions page. After extracting the downloaded artifact, verify the included preview ZIP and extract it:

    $zip = Get-ChildItem -LiteralPath . -Filter 'BootstrapForge-preview-*.zip'
    $expected = ((Get-Content -LiteralPath ($zip.FullName + '.sha256') -Raw).Trim() -split '\s+')[0]
    $actual = (Get-FileHash -LiteralPath $zip.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) { throw 'Release preview ZIP checksum mismatch.' }
    Expand-Archive -LiteralPath $zip.FullName -DestinationPath .\BootstrapForge-preview

Open `BootstrapForge-preview\README.txt` and `RUN-ALL-TESTS.txt` for the local-use notes, install the Microsoft Visual C++ 2015–2022 x64 Redistributable if it is missing, then start `BootstrapForge-preview\BootstrapForge.exe`. The preview is not a signed installer or a redistribution-cleared release.

### Desktop deployment layout (Windows)

The current GUI build output is isolated in `out/build/<preset>/client-package/<configuration>` and its debug symbols in `client-symbols`. The root launcher uses `client-package/<configuration>/BootstrapForge.Client.exe`. CLI and developer runtime convenience copies remain in `bin/<configuration>`. Shared test binaries, benchmark executables and PDBs are not copied into the current GUI package. Older `client-bin` and `bin` contents are left intact and are not used when staging a current distribution. `BootstrapForge.DeployTools` refreshes the CLI/runtime copies independently.
