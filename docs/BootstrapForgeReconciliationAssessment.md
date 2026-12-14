# BootstrapForge reconciliation integration assessment

**BF-011A — read-only engineering assessment.** This document assesses the
existing architecture reconciliation path and its possible relationship to
the newer generation/approval infrastructure. It changes no executable
behavior. No unsafe reconciliation mutation was run against the repository or
another real workspace.

## Findings at a glance

The manifest loader, physical scanner, differ, planner, scheduler, executor,
and filesystem backend are implemented and connected in `Runtime/src/main.cpp`
and in an integration test. This is a working prototype pipeline, not merely
placeholder interfaces. Its current physical execution path is not safe to
expose as a project-wide apply feature: it has no approval boundary, lacks
complete-scan evidence, and the backend does not enforce workspace containment
or stale-state checks. Directory deletes call `remove_all`.

The CLI generation path has stronger path validation, preview, approval,
source/plan fingerprints, and guarded edit execution. Its plan model is
different: it describes generated directories/files, file removals, and exact
text edits. Recovery journal v1 records only existing-file targeted edits. It
cannot serve as a journal for architecture creates, deletes, moves, symbolic
links, or relationships. Do not bridge these systems by converting every
architecture operation into a generation edit or by invoking the existing
`PhysicalExecutionBackend` from a new user-facing apply flow.

## Implemented path and contracts

| Stage | Existing API | Observed behavior and limit |
| --- | --- | --- |
| Desired model | `JsonDesiredArchitectureLoader::Load(path)` | Reads JSON, deserializes a `Manifest`, then maps it to `ArchitectureModel`. The loader does not call `ManifestValidator`. `ManifestFileReader` reads the entire file into memory without a byte limit. |
| Current model | `PhysicalFilesystemScanner::Scan(root)` | Returns only an `ArchitectureModel`; there is no complete/incomplete status, diagnostics, root identity, or scan budget. Missing roots become an empty model. Permission and iteration errors are skipped; unreadable files are omitted. Regular file bytes are read completely into memory. `.bootstrapforge` is excluded, with its relationship store loaded separately. |
| Difference and plan | `ArchitectureReconciler::Reconcile(desired,current)` | Wraps `ArchitectureDiffer` and `ArchitecturePlanner`. Missing desired resources become deletes. The result is an `ExecutionPlan`, not a preview bound to a scan snapshot or approval. |
| Schedule | `ExecutionScheduler::Schedule(plan)` | Orders relationship removals, child-before-parent deletes, updates, parent-before-child creates, then relationship additions. Ready operations are ordered by lexical path and kind, then original index. Move/rename-like “other” operations are appended. Relationship graph edges whose resource IDs are absent from the current operation set are ignored. |
| Execute | `ExecutionExecutor::Execute(plan,backend)` | Dispatches create/update/delete and relationship operations. It records one success/failure result per planned operation but continues after a failure; the result does not report actual mutation, partial writes, or rollback. `Move` and `Rename` reach the unsupported default and fail. |
| Physical backend | `PhysicalExecutionBackend(workspaceRoot)` | Uses ordinary path-based filesystem calls. Creates and updates truncate destination files; directory deletion uses recursive `remove_all`; it has no root-handle containment, reparse/alias checks, source fingerprint checks, approval callbacks, atomic multi-file behavior, or rollback. |

Primary references: `Infrastructure/src/Loading/JsonDesiredArchitectureLoader.cpp`,
`Infrastructure/src/Filesystem/ManifestFileReader.cpp`,
`Infrastructure/src/Filesystem/PhysicalFilesystemScanner.cpp`,
`Application/src/Validation/ManifestValidator.cpp`,
`Engine/src/Reconciliation/ArchitectureReconciler.cpp`,
`Engine/src/Differ/ArchitectureDiffer.cpp`,
`Engine/src/Planner/ArchitecturePlanner.cpp`,
`Engine/src/Scheduler/ExecutionScheduler.cpp`,
`Engine/src/Execution/ExecutionExecutor.cpp`, and
`Infrastructure/src/Execution/PhysicalExecutionBackend.cpp`.

`Runtime/src/main.cpp` is a direct caller: after `RuntimeWorkspace::EnsureExists`,
it loads `Workspace/desired/bootstrapforge.json`, scans
`Workspace/current`, reconciles, schedules, and calls the executor without a
review or approval step. It targets the repository's demo `Workspace/current`,
not the CLI-selected open project, but it still demonstrates an unguarded
mutation route. This assessment did not run it.

## Identity, state, and path semantics

- Desired `ResourceId` values are BLAKE3 hashes of manifest resource ID text.
  Physical scan IDs are BLAKE3 hashes of `Resource::IdentityCanonical()`:
  logical path, name, and resource kind. Neither ID is a content hash. The
  scanner does not persist or recover manifest resource IDs for resources, so
  stable manifest identity is not available when comparing a later physical
  scan. `Resource::SameState()` deliberately ignores IDs and compares name,
  path, kind, file content, and symbolic-link target. A separate raw-content
  hash is needed for source freshness and plan identity.
- The differ first matches by ID, then by exact `std::filesystem::path`
  equality. A normal physical/desired pair therefore usually matches by path.
  A path change is not a `Move`: absent identity persistence, it tends to
  become create plus delete. Case-only differences are not normalized by the
  model comparison. Duplicate IDs/normalized paths are not rejected at the
  `ArchitectureModel` boundary.
- Relationship IDs are hashes of manifest relationship ID text. The scanner
  reads `.bootstrapforge/relationships` as whitespace-separated ID/source/target
  hashes. The differ treats a relationship as present when its ID matches;
  it does not compare source/target when an existing ID is reused, so endpoint
  changes can be missed. The store parser skips malformed lines and has no
  explicit count/byte bound.
- The JSON deserializer checks required fields, unique manifest ID strings,
  resource-kind/content/target consistency, unique relationship ID strings,
  and relationship references. It accepts a version number into the DTO but
  does not reject unsupported values itself. `ManifestValidator` checks version
  1, leading `/`, raw duplicate paths, and a `/` root, but the loader does not
  invoke it. The existing reconciliation integration fixture omits `/` and is
  accepted by the loader. The version/root contract must be resolved rather
  than silently changing that behavior during integration.
- Manifest paths are represented as root-relative-looking absolute paths
  (`/src/file.cpp`); the scanner emits the same style. The validator does not
  reject `..`, normalize separators/components, check case-folded collisions,
  or establish containment. `PhysicalExecutionBackend::Resolve()` strips a
  root directory and appends the remainder to its workspace. A path such as
  `/../../outside.txt` can therefore escape that workspace. Parent symlinks,
  junctions, hard links, Windows aliases, and races are not checked there.
  Symbolic-link targets can also be relative paths that leave the workspace.

The planner maps file content changes to `Update`, and resource-kind changes
to `Delete(current)` then `Create(desired)`. Symbolic-link target changes are
also delete/create. A current resource absent from the desired model becomes a
delete; removing a directory can recursively remove unmodeled descendants in
the physical backend. This behavior is only safe if the desired manifest is
explicitly authoritative for a clearly defined scope and the scan is known to
be complete. Neither condition is encoded in the current result contract.

## Safety and test coverage

The clearest destructive failure mode is incomplete observation becoming
deletion intent: scanner permission and iteration failures are skipped without
an incomplete flag, after which the reconciler cannot distinguish “absent”
from “not observed.” This can create false create candidates, conceal descendants of an observed directory marked for deletion, and make any deletion inventory unreliable; missing observations do not by themselves create delete candidates. Separately, the physical
backend's path traversal/reparse exposure, `remove_all`, and truncating writes
are unguarded by the executor. The executor needs approvals, full preflight,
stale revalidation, mutation-aware reporting, and fail-closed behavior before
that backend can be used for a user project. A failed operation does not stop
later operations, and a `false` result does not prove that no bytes changed.

Coverage currently present:

- `ArchitectureDifferTests.cpp` covers identical, added, removed, modified,
  and implicit-parent cases. `ArchitecturePlannerTests.cpp` covers add/remove,
  update, and symbolic-link replacement planning.
- `ExecutionSchedulerTests.cpp` covers hierarchy order, relationship phases,
  deterministic ordering for its fixtures, and a cycle. `ExecutionExecutorTests.cpp`
  covers backend dispatch and returned backend failures using test doubles.
- `ReconciliationIntegrationTests.cpp` runs one isolated temporary-workspace
  scenario: three creates, resulting file contents, rescan, and a second
  zero-operation plan. It does not exercise updates, deletes, relationship
  changes, symlink execution, incomplete scans, traversal, aliasing, approval,
  stale-plan refusal, rollback, or backend failure after partial mutation.
- `TestWorkspace` in that integration test removes its fixed temporary fixture
  path in setup/teardown. No test evidence here establishes that unsafe physical
  backend mutations are contained to arbitrary caller-selected roots.

Generation has a separate safety surface. `GenerationPlan` entries are
workspace-relative `Directory`, `File`, `RemoveFile`, or `EditFile` entries;
preview classifies collisions and exact edit matches. BF-003/006 identities
cover canonical generation operations and raw source preconditions; BF-007
prepares/revalidates existing-file edit batches. These contracts are valuable
but do not supply an architecture snapshot or directory-delete transaction.
`RecoveryJournalCodec`/`RecoveryJournalStore` deliberately support only
existing-file targeted edit batches. Their exact original/proposed byte
snapshots do not cover architecture create/delete/rename/symlink/relationship
operations. Keep resource identity, raw content hashes, plan identity, and
journal record integrity as separate fields and concepts.

## Recommended BF-011 sequence

### BF-011B — bounded complete architecture snapshot

Add an explicit scan result instead of returning only a model, for example:

```cpp
struct ArchitectureScanResult {
    ScanStatus Status; // Complete, Incomplete, Blocked
    Domain::Models::ArchitectureModel Model;
    WorkspaceRootIdentity Root;
    std::vector<ScannedResourceEvidence> Evidence;
    std::vector<ScanDiagnostic> Diagnostics;
    ScanMetrics Metrics;
};
```

`PhysicalFilesystemScanner::ScanDetailed(root, limits)` should own this value.
`Model` remains the logical resource data; `Evidence` is a bounded sidecar
keyed by normalized workspace-relative path, with observed kind, size, raw
BLAKE3 for files, and verified physical identity where available. Do not store
the same file bytes a second time. It must distinguish complete scans from
permission, iterator, read, limit, root-identity, or path-verification failures;
no incomplete snapshot may produce executable delete candidates. Skip reparse
traversal, detect duplicate normalized/physical paths, and fail closed on
containment uncertainty. Apply validation to the actual loader and resolve the
manifest version/root compatibility explicitly.

Proposed initial hard limits: 64 MiB manifest bytes; 16,384 combined resources
and relationships; 4,096-byte normalized path; 48 MiB per file; 256 MiB
aggregate bytes read/retained; bounded diagnostics and output. Stream hashes
where possible. These are initial limits for measurement, not claims about
current behavior; tests must prove overflow-safe enforcement before allocation.

### BF-011C — deterministic read-only reconciliation preview

Add `ReconciliationPreviewBuilder::Build(desired, completeScanResult, limits)`
in the Engine/Application boundary. Return an immutable, read-only report with
status, root identity, normalized ordered entries, summary, diagnostics, and a
versioned BLAKE3 plan fingerprint. Each entry carries action kind, normalized
path, current state summary (kind/size/raw hash and physical identity), desired
state summary, destructive/unsupported flags, and the matching resource or
relationship identity. Keep `ExecutionPlan` internal to this computation or
copy its meaning into preview entries; do not hand a bare plan to a mutator.

Canonical ordering should use normalized path, explicit action rank, resource
kind, and stable logical IDs; reject duplicate/case-folded/ancestor conflicts
instead of relying on input vector order. The fingerprint should cover the
manifest identity, root identity, operation and exact desired bytes (or their
raw hashes), observed state hashes, and format version. It is a review
identifier, not authorization, and must use a separately versioned
reconciliation format rather than reusing Generation's format-3 plan identity.
A blocked/incomplete snapshot produces no ready preview. Deletion candidates
are displayed as destructive and remain non-executable until manifest
authority/scope is explicit. No GUI/CLI mutation command is part of BF-011B/C.

### BF-011D — create-only guarded application adapter

After B/C are accepted, define a separate approved plan object bound to the
preview fingerprint, root identity, and exact ordered create candidates.
Start with absent `CreateDirectory` and `CreateFile` only; refuse updates,
existing destinations, type changes, removes, symlinks, relationships,
move/rename, conflicts, stale identities, and unsupported platforms. A
GenerationPlan adapter may be used only if it preserves a one-to-one path and
content mapping, the generation preview agrees exactly, and the guarded
executor revalidates the same snapshot before mutation. Do not invoke
`PhysicalExecutionBackend` directly. Report each real mutation and partial
completion; no multi-file atomicity claim.

### BF-011E — explicitly reviewed updates; BF-011F — destructive/resource kinds

Treat full desired-file replacement separately from targeted text editing.
Updates need old raw hash/identity preconditions and per-file approval. BF-008
journaling cannot be claimed for whole-file replacement. Directory/resource
deletes require an explicit authoritative scope, exact descendant inventory,
and a guarded nonrecursive strategy; never use the current unbounded
`remove_all` on a new apply path. Handle rename/move, symbolic links and their
targets, and relationship endpoint changes as their own reviewed operation
contracts. Relationships need versioned, bounded, validated storage and safe
atomic updates before their add/remove operations are enabled.

## Acceptance gates

1. A failed, missing, capped, or unstable scan is explicitly incomplete/blocked
   and cannot yield a ready destructive preview.
2. Identical inputs produce identical ordered preview and fingerprint regardless
   of JSON/model iteration order; changing raw bytes, path, kind, relationship
   endpoints, or root identity changes the appropriate state/fingerprint.
3. Tests cover missing/unreadable/permission/limit cases with deterministic
   seams, duplicate and case-folded paths, symlinks/reparse points, `..`, root
   aliases, content hashes distinct from IDs, endpoint updates, kind changes,
   and delete scope. All planning tests assert no filesystem mutation.
4. No apply API is enabled until it binds approvals and execution to the exact
   complete snapshot, verifies paths/identities immediately before each write,
   rejects unsupported operations, and reports mutations honestly. Deletion,
   rename, symbolic-link, and relationship support each need explicit tests
   before being enabled.
5. All physical backend safety tests use isolated temporary directories and
   outside sentinels. Never run traversal, deletion, or alias probes against the
   repository or a user's project.

No build or tests were run for this assessment. No implementation is approved by this document.

Rogue review: principal scanner, loader, runtime and physical backend findings independently checked against source; clarified incomplete-scan consequence. BF-011A accepted on owner continuation. BF-011B is limited to physical snapshot evidence; desired manifest validation is a separate gated follow-up before preview. The legacy runtime remains unsafe for real project application; do not run it against real projects.

## BF-011B — physical snapshot implementation (independently verified and accepted)

The Infrastructure scanner now exposes
`PhysicalFilesystemScanner::ScanDetailed(root, limits)` and returns a
`PhysicalFilesystemSnapshot`. The existing `Scan(root)` API and its callers
are unchanged. This slice does not load or validate a desired manifest, build a
reconciliation preview, create an execution plan, or invoke Runtime.

The result has explicit `Complete`, `Incomplete`, `Blocked`, and
`UnsupportedPlatform` states. `Complete` means complete only for this declared
scope: ordinary directories and each file's unnamed/default data stream on a
verified local fixed Windows volume. It is an observation, not an atomic
filesystem snapshot, manifest authority, approval, or permission to reconcile
or delete. `RelationshipsOutOfScope` is always true; an empty model
relationship list does not mean that no relationships exist. Resource IDs
remain the logical path/name/kind identity, while `Evidence.RawBlake3` is the
separate raw file-byte digest. `PhysicalId` and the root identity are opaque,
versioned volume/file identities; evidence stores no second copy of file
contents. The `ArchitectureModel` retains the one content copy needed by its
existing value contract.

Default limits, also enforced as hard maxima, are 16,384 visited entries
(including protected-metadata entries; excluded entries count), depth 256,
4,096 UTF-8 bytes per relative path, 48 MiB per file, 256 MiB aggregate file
bytes read/retained, 128 diagnostics, and 32,768 UTF-8 bytes for the canonical
root path. Callers can lower these limits but cannot raise them. Size checks
precede file-buffer allocation; directory enumeration uses a fixed 64 KiB
buffer and bounded entry vectors. The shared entry budget includes encountered
excluded entries and bounded names returned by failed enumeration; an
over-budget listing stops at a bounded probe and cannot become `Complete`. Any cap hit,
unreadable or changing file, inaccessible directory, unsafe path, duplicate
normalized path/physical identity, or unverified protected scope prevents a
`Complete` result. Excluded path/kind evidence is also bounded by the entry cap.
It records excluded roots; a later preview must treat any requested path below
an excluded directory as unknown, never as an observed absence. A missing root
is `Blocked`, not an empty workspace.

On Windows, the implementation accepts absolute local fixed-drive roots only.
It opens each path component relative to verified directory handles with
reparse-point following disabled, checks canonical final paths and physical
identities, reads files through handles, checks raw size and BLAKE3, and
revalidates path identities and directory listings. Directory listings carry
the name, attributes, and file ID; mutable included-file metadata is checked
through each file's retained handle. It pins in-scope directories and protected
journal files with restrictive read sharing during the source-byte phase; if
an existing writer prevents a safe pin, the result is `Incomplete`. Each included file is opened with read-only sharing,
read through that handle, and its handle remains open until all final directory
and file checks finish. Final file validation checks physical ID, type, size,
link count, last-write time, change time, and final path. This prevents ordinary
new writers, deleters, and renames from changing a file after its read handle
is acquired. Directory handles alone do not prevent changes to child-file
contents. A deterministic test attempts a write after all reads and before
final validation; Windows denies it while the file handles remain pinned.

This is still not an atomic cross-file snapshot. A file can change before its
restrictive read handle is acquired; inventory and pre-read metadata checks
narrow that window, and the bytes actually read are the bytes represented by
that file's evidence. Mutations after handles are released, filesystem bugs,
storage-device failures, and adversarial kernel-level behavior remain outside
the guarantee. Failed read chunks count in `BytesRead`; only content retained
in the returned model counts in `BytesRetained`.

The explicit excluded scope is `.git`, every `.bootstrapforge` subtree,
reparse points (including symbolic links and junctions), and the BF-010C
`*.bfjournal` and exact `.bf-journal-stage-<pid>-<counter>.tmp` artifacts.
Conventional `.bootstrapforge/journals/` trees are inspected only for bounded
metadata and physical IDs so the scanner can reject an in-scope hard link to a
protected journal before reading file bytes. A reparse `.bootstrapforge`
directory or any unverifiable conventional journal subtree makes the result
incomplete. No protected journal bytes are read or hashed. Windows
case-insensitive path matching plus final-path and physical-ID checks catch
case and known hard-link aliases; all included regular files with a link count
other than one are blocked, including hard links to descendants of an excluded
`*.bfjournal` directory. All reparse targets are skipped, never traversed.
The bounded `ExcludedEvidence` records safe relative path, observed kind, and
exclusion reason for excluded roots and protected metadata entries. This lets
future planning distinguish known excluded scope from absence, but does not
enumerate descendants below a skipped directory. This does not discover
journals in custom directories with custom
names/extensions, arbitrary hard links outside the observed scope, external
aliases, or content hidden in unsupported filesystem features. Alternate data
streams, ACLs, timestamps as model state, and relationships are not modeled.
Special/offline entries that cannot be safely treated as ordinary files make
the result incomplete.

The focused `BootstrapForge.PhysicalFilesystemSnapshotTests` target uses
unique temporary roots and covers empty versus missing roots, exact binary
bytes and hashes, deterministic ordering for complete and partial results,
excluded internal/recovery path evidence, protected final-symlink and
hard-link aliases (including a link below an excluded artifact directory),
duplicate physical identities, a deterministic post-read writer attempt,
partial-read byte accounting, exact entry/path/file/aggregate cap boundaries,
zero-diagnostic capacity, protected-metadata depth limits, unsafe roots, and
unchanged fixture bytes. Its private test seam is under `Infrastructure/src`
and is not part of the public scanner header. Symlink and hard-link cases print
a skip reason only when the filesystem refuses to create that fixture.
Non-Windows explicitly returns `UnsupportedPlatform`. Iteration-failure
injection is not added; inaccessible directories and cap-boundary checks cover
the fail-closed enumeration path.

BF-011B implementation and documentation are independently verified and accepted. Desired manifest validation remains a separate
required gate before BF-011C preview work; nothing here makes legacy Runtime
safe to use against user workspaces.

Rogue verification: reviewed the corrected source and independently passed the 12 CTest targets (7.25s), all 10 direct snapshot groups and diff check. Parallel build encountered intermittent Qt copy_directory failure; serial full Debug build succeeded with a nonfatal VCINSTALLDIR warning. No deployment configuration changed. BF-011B accepted on owner continuation; manifest validation is the next separate gate. Treat excluded reparse paths and all descendants as unknown, not absent, regardless of the excluded kind's directory flag. Legacy runtime remains unsafe for real project apply.

## BF-011C1 — bounded desired-manifest validation boundary

`Infrastructure::Validation::DesiredManifestValidator` adds two read-only
entry points: `ValidateBytes(utf8Json, limits)` for caller-owned bytes and
`ValidateFile(path, limits)` for a guarded file adapter. The result is an
`Application::Manifest::DesiredManifestValidationResult` with `Ready`,
`Blocked`, `Incomplete`, or `Unsupported` status, bounded diagnostics and
metrics, and an optional `ValidatedDesiredManifest`. The validated evidence
has private construction and const-only accessors; callers cannot manufacture
an instance around arbitrary unchecked fields. The validator neither invokes
the legacy loader/mapper nor constructs an `ArchitectureModel`.

The validator accepts strict manifest version 1 only. `version`, `resources`,
and `relationships` are required; both collections must be explicit arrays,
so `{ resources: [], relationships: [] }` is an explicit empty desired
intent, while a missing collection is invalid. The existing reconciliation
fixture omits `/`, so the workspace root is implicit by default. An optional
explicit `/` entry must be a directory; it is reported by
`HasExplicitLogicalRoot()` and omitted from resource entries, so it cannot be
interpreted as a create/delete resource. Unlisted parent directories are
implicit, matching the legacy differ/planner's behavior. This is a root/path
representation rule, not authorization: even an explicit empty intent grants
no deletion authority.

Parsing uses nlohmann SAX events, not a DOM. Duplicate and unknown JSON keys,
invalid UTF-8/JSON, missing or wrong-typed fields, unsupported versions,
resource ID duplicates, relationship ID duplicates, unknown relationship
endpoints, and path conflicts fail explicitly. Files require a `content`
string (including an explicit empty string); directories cannot carry content
or a target. Content strings are interpreted using JSON string decoding and
retained once as UTF-8 target bytes; no binary/base64 representation is
defined. `RawContentHash` hashes those exact decoded target bytes, while
`RawManifestHash` hashes the exact input JSON bytes including formatting.
Neither hash replaces the logical ID.

The portable destination profile is intentionally conservative: leading `/`,
single normalized `/` separators, visible ASCII-only components up to 255
bytes, path up to 4,096 bytes, no empty/dot/traversal components, backslashes,
ADS/drive syntax, trailing dot/space, Windows reserved device names, or
ASCII-case-folded duplicate/ancestor-file conflicts. `.git`, `.bootstrapforge`,
`*.bfjournal`, and exact owned `.bf-journal-stage-<digits>-<digits>.tmp`
components are reserved. Unicode destination names are not accepted in this
milestone. There is no separate `name` field in the existing manifest DTO, so
path/name consistency is not applicable.

Regular directories and files are the only supported resource kinds. A
well-formed symbolic link returns `Unsupported`; malformed target/content
fields return `Blocked`. Relationships are fully checked for required fields,
ID uniqueness, and valid resource endpoints, then a valid non-empty collection
returns `Unsupported`. An empty explicit relationship array is ready. No
relationship state is silently dropped, and no unsupported manifest returns a
ready evidence object.

Default limits (also implementation hard maxima) are 64 MiB raw manifest,
16,384 combined resource and relationship declarations, 4,096-byte logical
paths, 48 MiB per file content, 256 MiB aggregate content, 16 nested JSON
containers, 262,144 SAX structural events, and 32 diagnostics. Callers can
lower limits only. The validator rejects an oversized caller-provided view
before parsing, hashes exact raw input without copying it, and bounds parser
structure without building a DOM. Metrics distinguish `InputBytesValidated`,
`InputBytesRead` (nonzero only for the file adapter), and content bytes retained
in ready evidence. Diagnostic messages are fixed bounded text; path fields are
capped at the logical path limit.

`ValidateFile` is Windows-only. It accepts absolute local fixed-drive paths,
rejects traversal, device/UNC/ADS paths, reserved recovery artifacts,
reparse components and multiply-linked input files, opens and pins each
directory component and the final regular file with restrictive read sharing,
checks canonical paths and physical identities, checks size before allocating
at most the configured raw-byte cap, and rechecks the file and ancestor
identities/metadata after reading. Failed or unstable reads are `Incomplete`;
unsafe input paths are `Blocked`; unsupported platforms return `Unsupported`.
The portable `ValidateBytes` entry point does not claim how its caller acquired
the bytes. Legacy `ManifestFileReader`, `JsonDesiredArchitectureLoader::Load`,
`ManifestValidator`, and `ManifestMapper` are unchanged and retain their prior
behavior. The new validation result is not connected to Runtime, planning,
preview, execution, CLI, or GUI.

### BF-011C1-H corrective verification follow-up

The corrective pass rejects any resource kind at `/` except `directory`, and
checks container depth before opening either collection array, including an
empty array. Strict parsing now rejects a raw NUL anywhere in the JSON byte
view before invoking the SAX parser; a JSON-escaped NUL inside file content
still decodes to and hashes the exact single NUL content byte. Non-whitespace
trailing bytes are rejected. Diagnostics from parser and early validation/file
adapter failures all use one bounded path: configured `MaxDiagnostics` (also
when zero), saturating omitted count, path capped to configured `MaxPathBytes`,
and fixed messages capped at 192 bytes. Failure and exception results preserve
the bytes-read metric when available.

The bounded path-prefix trie now rejects inconsistent ASCII case spelling for
shared explicit or implicit directory prefixes, such as `/Src/a` beside
`/src/b`. It indexes components once under a hard prefix-node budget instead
of allocating every path prefix independently; the budget is 65,536 trie nodes
including its root node. The supported destination
profile rejects `~` components to avoid ordinary DOS 8.3 short-name spellings;
syntax cannot rule out every explicitly configured or external short-name
alias, so future physical matching must verify actual identities and fail
closed instead of interpreting an alias as absence. Windows device checks
also reject superscript-digit COM/LPT names.

The Windows file adapter rejects device, offline/recall, virtual, and reparse
attributes, and multiply-linked files before reading file bytes. Tests assert
zero bytes read for final/ancestor reparse aliases, hard links, offline files
when the filesystem permits the attribute, and reserved device spellings.
This remains a non-atomic pathname traversal: it pins and rechecks directory
handles and canonical identities around the read, but does not provide
handle-relative atomic containment against every concurrent namespace change.
It does not prove that arbitrary external aliases or all custom 8.3 aliases
are absent. The validator owns the concrete BLAKE3 implementation; callers
cannot inject a different hasher for identity fields. Moving a ready result
invalidates its moved-from validated evidence, whose status reports blocked.

The corrective tests extend `BootstrapForge.DesiredManifestValidationTests`
for root files, empty-array depth boundaries, no-diagnostic capacity on
malformed/oversized/invalid-limit/file-adapter early returns, path-casing
conflicts, tilde paths, raw and escaped NUL, trailing data, moved-from result
invalidation, and pre-read alias/attribute refusal. Symlink/hard-link/offline
fixtures and DOS short-name aliases report a skip only when the filesystem or
volume does not support creating/providing the fixture. No allocation-failure
injection is added; exception paths share the same bounded failure helper.

Focused `BootstrapForge.DesiredManifestValidationTests` cover the root policy,
empty intent, stable ordering, raw manifest/content hashes, UTF-8 escapes,
strict/duplicate JSON fields, path aliases/reserved names/ancestor conflicts,
resource and relationship IDs/endpoints, unsupported kinds, exact input,
content, count, path, nesting, structural-event and diagnostic boundaries,
legacy deserializer compatibility, safe file reads, oversize-before-read,
symlink rejection where available, traversal rejection, and unchanged source
bytes. The existing reconciliation integration test remains in the full suite
to check legacy loader/mapper behavior.

**BF-011C1 implementation is pending independent Rogue review. BF-011C2
preview work has not started.** A ready validated manifest is still only
validated desired-state evidence; it is not proof of authority, approval,
physical freshness, or permission to create, update, or delete anything.

Verification for this implementation: serial VS 2022 x64 Debug build passed;
all 13 CTest targets passed (7.46 seconds); the new manifest-validation suite
passed directly, as did the direct CLI and physical-snapshot suites. Qt runtime
deployment completed; the build emitted a non-fatal `VCINSTALLDIR is not set`
warning and vendored nlohmann JSON emitted MSVC unreachable-code warnings.
No Runtime executable was run.

BF-011C1-H corrective verification: the final serial VS 2022 x64 Debug build
exited 0. CTest passed all 13/13 targets in 6.90 seconds, and the direct
`BootstrapForge.DesiredManifestValidationTests` executable passed all eight
groups. Symlink, parent-symlink, hard-link, and offline-attribute fixture cases
were supported and exercised; DOS short-name coverage was skipped because
8.3 names are unavailable on this volume. The build reported vendored
nlohmann MSVC C4702 unreachable-code warnings and a non-fatal Qt deployment
warning that `VCINSTALLDIR` is unset; deployment and all targets still
succeeded. Diff and targeted whitespace checks passed. No Runtime executable
was run. BF-011C1-H is pending independent Rogue verification; BF-011C2 has
not started.

Rogue independent verification: BF-011C1/H principal corrections reviewed, serial full Debug build passed, 13/13 CTest (8.07s), all 8 direct manifest groups passed, diff check 0. DOS 8.3 fixture skipped because volume does not supply short names. BF-011C1/H accepted on owner continuation for read-only evidence; pathname checks are non-atomic. BF-011C2 implements the next read-only boundary below. No legacy Runtime execution or mutation is authorized.

## BF-011C2 — deterministic read-only reconciliation preview

**Implementation status: implemented, pending independent Rogue review.** The
new `Infrastructure::Reconciliation::ReconciliationPreviewBuilder::Build`
accepts only a ready `DesiredManifestValidationResult` and a `Complete`
`PhysicalFilesystemSnapshot`. Infrastructure is the narrow integration point:
it already depends on Application and owns the physical snapshot DTO, while
placing this in Engine would require an Engine-to-Infrastructure dependency
and risk coupling the legacy differ/planner/runtime path. No legacy caller,
Runtime, CLI, GUI, executor, or mutator was changed or invoked.

The move-only `ReconciliationPreview` is immutable through its public API. A
`Ready` result means the supplied desired and physical evidence passed bounded
structural consistency checks and an informational comparison was produced.
The snapshot is a publicly mutable DTO with no scanner seal, so the preview
explicitly reports `IsAuthenticatedPhysicalObservation() == false` and
`VerifiesPhysicalFreshness() == false`; a caller-crafted but internally
consistent snapshot is still only caller-supplied evidence. Readiness is not
authorization, a current filesystem observation, or permission to execute.
Blocked, incomplete, unsupported, malformed, moved-from, or inconsistent
inputs do not receive a semantic fingerprint.

The preview revalidates desired version and unsupported relationship state,
normalized desired paths, IDs and duplicate IDs, file content hashes/sizes and
retained-byte accounting. For the public physical DTO it checks the Windows
root identity shape, unique physical IDs including the root, safe normalized
paths, unique case-folded destinations, directory-parent presence and spelling,
file/directory ancestry, exactly one matching model resource per evidence
entry, names/path/kind/logical-ID consistency, file bytes against raw BLAKE3
and size, snapshot counters/limits, and bounded excluded-scope evidence. It
does not copy file contents into the preview. Physical logical IDs and opaque
physical IDs remain separate from desired logical IDs and raw content hashes.

Desired paths use leading `/` in the validated manifest; physical paths are
workspace-relative without that prefix. Matching uses conservative ASCII
case-folded path keys, then requires exact spelling for a match. Exact file
matches compare raw size and BLAKE3, not logical IDs. The ordered report uses
`Unchanged`, `CreateCandidate`, `UpdateCandidate`, `UnmanagedExtra`, or
`Conflict`; absent desired paths are described only as **not observed in this
snapshot**. No native destination-absence or alias check is performed here.
Current-only files and directories are informational unmanaged extras. There
is no rename inference or delete action, including for explicit empty desired
intent. A later live adapter must verify destination absence and native alias
safety against the live workspace before any operation.

Every excluded path is unknown at that path and below it, regardless of the
excluded object's recorded kind. Desired paths that overlap excluded evidence,
including a desired directory whose observed subtree contains an exclusion,
produce a blocking conflict. Included evidence under excluded scope is itself
structurally inconsistent and is rejected. The preview retains normalized
excluded path/kind/reason evidence, including the conventional recovery
metadata exclusions. Physical path components are restricted to the
conservative ASCII Windows-safe profile; non-ASCII and tilde/8.3-prone
spellings are blocked. This does not prove that arbitrary configured DOS
short-name aliases are absent, nor does the preview independently detect
hard-link or other physical aliases in a caller-crafted snapshot.

The semantic identity is `bf-reconciliation-preview-v2`: BLAKE3 over a
deterministic little-endian, length-prefixed encoding of the preview version,
scope-policy version, root version/canonical path/physical ID, configured
limits, normalized desired entries and logical IDs, desired file size/hash,
normalized physical entries and kind/size/raw hash/physical and logical IDs,
relationship scope, exclusions and their kind/reason, and ordered result
semantics. Desired and physical maps are sorted by ASCII-folded normalized path,
so JSON formatting/resource order and snapshot vector order do not affect the
semantic fingerprint. The exact `RawManifestHash` is returned separately as
source provenance and is intentionally not folded into semantic identity.
Neither fingerprint proves source authenticity, approval, or freshness.

Default bounds are 32,768 produced entries, 16,384 excluded entries, 4,096
bytes per relative path, 16 MiB aggregate input path/root identity text, 32 MiB
retained output text, 32 MiB canonical fingerprint encoding, and 32
diagnostics. Source entry limits are additionally bounded at 16,384; desired
and physical content are independently bounded at 48 MiB per file and 256 MiB
aggregate. Entry caps bound report and working-map counts; text, content, and
fingerprint budgets are checked with overflow-safe arithmetic before retained
copies or encoding. Diagnostic count and path size remain bounded even when
the caller sets diagnostic capacity to zero. These are bounded comparisons,
not an atomic filesystem snapshot.

The new `BootstrapForge.ReconciliationPreviewTests` exercise synthetic
validated inputs and one real temporary scanner workspace: matching and raw
content changes, implicit parents, not-observed candidates, unmanaged extras,
empty intent, kind/case/prefix conflicts, excluded/reparse ancestry and
protected journal evidence, forged/mismatched snapshot data, duplicate
physical IDs including root, non-ASCII/tilde aliases, statuses and moved-from
evidence, exact configured budget boundaries, semantic fingerprint order and
format invariance/sensitivity, and unchanged source bytes. The scanner fixture
confirms protected journal bytes are excluded rather than retained or exposed.

Serial VS 2022 x64 Debug build, complete CTest, direct focused suite, and
whitespace checks are required before marking this implementation verified.
At this checkpoint BF-011C2 was pending review; it was subsequently accepted
after independent Rogue verification recorded below. BF-011C3 live validation
must remain read-only and separate from authorization or mutation.

BF-011C2 verification: the full serial VS 2022 x64 Debug build exited 0.
CTest passed all 14/14 targets in 7.17 seconds, and the direct
`BootstrapForge.ReconciliationPreviewTests` executable passed all five groups.
The real temporary workspace case ran on Windows, including a protected
recovery artifact; the preview left source bytes unchanged. The Qt deployment
step emitted a non-fatal warning that `VCINSTALLDIR` is unset; deployment and
build succeeded. No Runtime executable was run. Diff and targeted whitespace
checks passed. BF-011C2 is still pending
independent Rogue review, not accepted.

### BF-011C2-H corrective review

**Implementation status: corrective changes implemented; pending independent
Rogue verification.** The nested-metadata finding was valid: the scanner
recognizes `.bootstrapforge` and its `journals` child at any depth and without
case sensitivity. Preview validation now recognizes that adjacent component
pair anywhere in a relative path. A Windows temporary-workspace fixture uses
`src/.BootStrapForge/JoUrNaLs/arbitrary-name.dat`, confirms that the scanner
emits it only as `RecoveryArtifact` exclusion evidence, and builds a ready
preview for desired paths outside `src`. Protected payload bytes are not
retained in the physical model or preview. This exposed a second issue beyond
the review's original nested-prefix check: the scanner recognized `JoUrNaLs`
case-insensitively but constructed descendant paths using a lowercase literal.
The preview correctly rejected that parent-spelling contradiction. The scanner
now retains the exact observed journal-directory component for opening and
reporting descendants, and blocks duplicate case-folded `journals` entries;
the preview's exact ancestor-spelling rule remains intact.

For `Complete` snapshots, validation requires exact scanner accounting:
visited entries equal included plus excluded evidence, excluded count equals
the exclusion vector size, and protected metadata counts match excluded
descendants of `.bootstrapforge` plus the nested journal subtree. Directory
revalidation count must equal the scanner's two listing-validation passes over
the root, included directories, `.bootstrapforge` metadata roots, and listed
journal-subtree directories. Each complete reparse exclusion must have exactly
one matching path diagnostic, counting both retained and omitted diagnostics.
These equalities follow `RunWindowsScan`: failed enumerations and unaccounted
observations downgrade the scan from `Complete`, so the stricter rules do not
apply to incomplete results. Exclusion evidence is capped before building its
retained lookup map.

Included physical IDs must use the root's volume serial segment, matching the
scanner's fixed-volume scope. This is only structural consistency; it cannot
authenticate a caller-constructed DTO or prove a drive-letter string and a
volume ID were observed together. Root syntax rejects invalid Windows filename
characters and reserved device components, including superscript COM/LPT
forms. A canonical root may contain Unicode or `~`: it identifies the
resolved scanner root and is not a proposed child destination. Entry paths
remain the conservative ASCII profile and continue to reject `~` spellings.
A future live boundary must bind the root by opening it and checking its
physical identity rather than trusting DTO checks.

Each excluded path requires coherent ancestor evidence: every parent must be
present with exact observed spelling and directory kind, or be a permitted
excluded traversal boundary. This allows scanner-produced direct children of
an excluded `.bootstrapforge` directory and descendants inside its journal
tree, while rejecting orphan evidence, descendants below files/reparse points,
and unwalked `.git` or unrelated metadata descendants. Diagnostics now consume
the retained-text budget like other preview output; a record that cannot fit
is counted as omitted. Thus the configured text cap remains true during error
reporting and with zero diagnostic capacity. A desired directory conflict is
propagated to its desired descendants with an explicit `AncestorPathConflict`
reason and related ancestor path, so an impossible child is not presented as
a create candidate in a blocked report.

The explicit logical root declaration's **ID is intentionally not part of the
semantic preview identity**. The validated DTO retains whether `/` was
explicit, but not its ID; the root is a container and never a resource
operation. The semantic encoding includes the explicit-root flag. Different
root declaration IDs therefore produce the same semantic preview identity
when operational desired state is identical, while `RawManifestHash` still
changes and preserves exact source provenance. A test locks in that
distinction. If root IDs become operational, the validated DTO and preview
identity version must be revised together.

Focused tests now cover synthetic contradictions in entry/protected/directory
counts, physical volume mismatch, orphan or contradictory excluded parents,
reparse diagnostic accounting, zero diagnostic capacity, retained-text
exhaustion, ancestor conflicts, root path profile, and root-ID semantics. The
real nested scanner case checks mixed-case names and an arbitrary journal
filename. These checks reject malformed public evidence; they do not
authenticate it.

### Recommended BF-011C3 and BF-011D sequence

Keep **BF-011C3 read-only and separate from approval and mutation**. The
smallest useful first boundary is an orchestration API that takes the ready
validated desired manifest, the reviewed C2 preview, and an explicit workspace
root; it performs a fresh bounded `ScanDetailed`, rebuilds the C2 preview, and
reports whether root identity and semantic preview still match. A mismatch,
incomplete scan, excluded-scope ambiguity, or unsupported physical alias must
produce a structured stale/blocked/unverifiable result. Carry the reviewed C2
fingerprint and per-path live observations, but do not expose an execution
plan, authorization token, or promise that state stays current after handles
close. A full rescan costs another bounded walk/hash but covers the complete
comparison scope; target-only probing is cheaper but cannot claim that the rest
of the preview is current. Start with the full rescan and defer any destination
whose native case/short-name/physical-alias safety is unresolved.

The journal-store handle-relative traversal and alias helpers are private
implementation details in `RecoveryJournalStore.cpp`, not a public read-only
inspection API. C3 can reuse `ScanDetailed` directly and should not copy those
helpers into reconciliation. If per-candidate native alias resolution is
required, make the smallest shared Infrastructure helper extraction that
serves both callers, preserving no-follow handles, verified parent identities,
physical-ID checks, and fail-closed ambiguity. Do not turn an inspection result
into a freshness lock: D must repeat checks immediately before each guarded
operation.

Implement **BF-011D as a distinct opt-in, journal-backed execution gate** only
after C3 review. The first useful operation scope should be existing-file
updates only. Recovery journal v1 stores exact before/after bytes for existing
files; it does not express directory/file creation, deletion, or rename. Do
not map C2 create candidates, unmanaged extras, or directory entries to those
records. D should bind human approval to the exact desired raw-manifest hash,
C2 semantic fingerprint, verified workspace identity, and ordered existing
file candidates, publish the journal before target mutation, and revalidate
source identities/bytes and journal identity at the write boundary. If
creation is needed, define and review a create-specific journal and recovery
contract first rather than extending the existing-file API implicitly.

Neither a semantic fingerprint nor successful read-only inspection provides
atomicity, authorization, or power-loss durability. The Windows conditional
replacement interval and multi-file partial-completion behavior must remain
explicit in any future report.

At this checkpoint BF-011C2-H was pending independent review and C3 had not
started; C2-H was subsequently accepted. BF-011D remains separate and no
mutation behavior is implemented here.

BF-011C2-H verification: the full serial VS 2022 x64 Debug build exited 0;
CTest passed 14/14 targets in 6.52 seconds, and the direct
`BootstrapForge.ReconciliationPreviewTests` executable passed all five groups.
The Windows scanner fixture exercised nested mixed-case journal metadata with
an arbitrary filename and verified no workspace mutation. `git diff --check`
exited 0. Qt deployment succeeded with the existing non-fatal warning that
`VCINSTALLDIR` is unset. Git reported line-ending normalization notices for
pre-existing modified files; no whitespace errors were reported. BF-011C2-H
was subsequently independently verified and accepted as recorded below.

Rogue independent verification: BF-011C2/H source and mixed-case scanner correction reviewed, serial full Debug build passed, 14/14 CTest (6.61s), direct preview 5/5 and snapshot 10/10, diff check 0. Nonfatal Qt VCINSTALLDIR warning. Accepted on owner continuation for informational scope. Adopt Codex recommendation: C3 read-only bounded full rescan comparison, D existing-file updates first with separately reviewed authorization/recovery contract. Owner explicitly encourages collaborative architectural critique and recommendations within task prompts, with mandatory independent Rogue review. C3 must not call a fingerprint match an authorization or a freshness lock; arbitrary native aliases remain unresolved until separately verified.

## BF-011C3 — read-only live preview revalidation (pending independent review)

The Infrastructure API `LiveReconciliationPreviewBuilder::Revalidate` takes the ready validated desired-manifest result, the reviewed ready C2 preview, and an explicit workspace root. It does not accept a caller-provided physical snapshot. It calls `PhysicalFilesystemScanner::ScanDetailed` and rebuilds C2 from that fresh, bounded result. The default overload reuses the exact scan and preview limits recorded in the reviewed C2 result. The explicit-limits overload can request different valid limits, but reports those policy changes as `Changed` rather than treating the comparison as equivalent.

C2 now retains the scanner policy version and applied physical limits. Its semantic fingerprint version is v2 and includes the policy and both physical and preview bounds. C2 also refuses `.git`, `.bootstrapforge`, and reserved recovery-artifact components in a claimed scan root. A structurally ready C2 preview remains caller evidence, not a scanner seal; C3's comparison is based on a newly obtained scan.

The result reports separate reviewed and observed root identities, semantic preview hashes, exact raw-manifest hashes, and scan/preview policies. It distinguishes semantic scope match from exact raw provenance match. A raw-only formatting difference can therefore show equal semantic scope and still return `Changed`. Different roots cannot match merely because their files have equal contents. The supplied validated manifest is not reread from its original source path, so this API compares the exact raw bytes held by that validated object; it cannot claim that an external manifest file has not changed.

Returned path evidence contains bounded relative paths, action/reason, sizes, hashes, and logical IDs, never file content. Typed exclusion deltas report added/removed protected or reparse scope paths without reading their contents. Path and exclusion summaries share a 2,048-entry budget and 4 MiB retained-text cap; diagnostic locators share that text budget, with a separate 32-diagnostic cap. Identity metadata is separately bounded by scanner/root and C2 policy limits, not included in the 4 MiB report-text counter. Returned and omitted summary counters reflect successful appends and cap omissions. Scanner and C2 keep their own independent caps. `Match` means that one complete scan interval matched root identity, semantic scope, policy/limits, and the supplied raw-manifest provenance. It is not approval, a freshness lock after handles are released, or proof that the reviewed C2 observation was authentic.

Create candidates remain explicitly `NotObservedInSnapshot` and native destination availability is always unverified. No short-name or arbitrary alias probe is performed. Existing update candidates remain informational; the later mutation boundary must repeat native path, identity, and byte checks. Relationships, creates, removals, renames, execution plans, CLI/GUI, Runtime, approval callbacks, and journal writes are outside C3.

Tests use unique temporary workspaces and cover exact matches, same-size raw content changes, additions/removals, case-only spelling changes, another root with equal contents, format-only raw-manifest changes, policy overrides, output caps including zero diagnostics, blocked/incomplete scans, reserved root rejection, typed protected metadata and reparse deltas, moved-from result invalidation, no side effects, and destination-unresolved create candidates. Non-Windows C3 tests exercise only the explicit unsupported path and skip real scanner fixtures. Even on Windows, scanner handles are released before C3 returns; the result describes one scan interval, does not make the workspace atomic, and cannot prevent later changes.

### D recommendation: text edit path versus exact-byte replacement

The current journal-backed `ExecuteEditBatchWithJournal` is a safe fit only for the existing targeted UTF-8 text-edit contract: `PrepareEditBatch` requires planned textual edit declarations, validates the original as UTF-8 text, and rejects NUL and other binary control bytes before the journaled write. It preserves raw source bytes in its snapshots (including BOM and line endings), but it is not a general binary replacement API and must reject those inputs.

Recovery journal v1 stores length-prefixed exact before/after byte strings and its inspection/rollback path restores those raw bytes, so the record format can represent arbitrary file bytes. The current end-to-end executor cannot safely produce such a record for binary or NUL-containing desired content because its preparation step is text-edit-specific. The smallest future extension, if binary replacement is required, is a distinct existing-file `ReplaceBytes` operation with a bounded raw desired byte payload and required original raw BLAKE3 precondition. Keep it internal to shared Infrastructure initially, with no parser/CLI syntax: a pure preparation API should consume exact desired bytes plus a fresh verified existing-file observation, validate the expected-before hash before retaining/copying bytes, retain exact old/new bytes under a caller cap and the journal v1 combined-snapshot/encoded-record limits, and produce a distinct typed immutable prepared batch. Its canonical identity should length-prefix a format version, operation kind, verified workspace identity, exact raw-manifest hash, reviewed C2 semantic identity, ordered normalized destinations, and before/after sizes and raw hashes. Equal old/new bytes are an explicit no-op and must not be journaled or written; all-no-op batches publish no journal. No create/delete/rename operations are implied.

The exact-byte prepared type should feed the same guarded journal publication and verified existing-file replacement primitives used by text edits, without pretending to be an `EditFile` declaration. A narrow internal tagged replacement record or overload can share final physical revalidation, journal pinning, staging, and replacement code; keep text validation in the text-edit preparation path. Before execution, re-scan and verify the reviewed manifest/preview identity, physical IDs, and original bytes; approvals bind workspace identity, exact desired raw-manifest hash, C2 semantic fingerprint, ordered before/after hashes and sizes, operation kind, and final published journal fingerprint. Collect batch and per-file approvals before publication where possible, publish and verify the journal before any target write, then repeat physical identity and raw-byte checks at each replacement boundary. This still permits partial multi-file completion and cannot promise an atomic conditional replace or directory-entry power-loss durability.

The scanner allows up to 256 MiB aggregate and 48 MiB per file, but journal v1's combined original/proposed snapshot cap is 48 MiB before record overhead. D1 preparation must use the tighter journal/encoded-record limit before copying, so a single old/new pair may be rejected even when each file individually fits the scanner's per-file cap. This is a deliberate format constraint, not a reason to raise the journal cap implicitly.

BF-011C3 implementation was pending independent Rogue verification at that historical checkpoint; the acceptance and D1 status are recorded below. No D2/D3 live binding, journal publication, or mutation behavior is implemented.

### BF-011C3-H — corrective verification follow-up

C3 invalidates match flags, identities, and returned evidence in moved-from
results; self-move assignment is safe. Exception paths clear observed identity
and comparison evidence before returning a non-match status. Path/exclusion
returned metrics advance only after successful append. Cap omissions are
counted separately; an incomplete result does not imply that unvisited rows
were compared. The text metric covers summary and diagnostic locator strings,
not separately bounded identity metadata. Blocked C2 rebuilds preserve only
bounded diagnostic codes and relative paths, with no observed identity or
comparison flag.

C2 rejects a Complete snapshot whose visited-entry count, relative path length,
depth, per-file or aggregate bytes, or retained diagnostics exceed the lower
limits recorded by the snapshot. These checks include excluded and diagnostic
paths. Complete evidence also requires both root-directory verification
passes. The C3 tests run live scanner fixtures only on Windows; elsewhere they
exercise the structurally valid review followed by explicit Unsupported
status.

BF-011C3-H implementation is pending independent Rogue verification. Its
serial build/test results will be appended after this follow-up run.

BF-011C3 verification on Windows: the full serial VS 2022 x64 Debug build exited 0; CTest passed all 15/15 targets in 6.82 seconds; the direct `BootstrapForge.LiveReconciliationPreviewTests` executable passed all seven groups; `git diff --check` and new-file trailing-whitespace/final-newline checks exited 0. Qt deployment emitted the existing non-fatal warning that `VCINSTALLDIR` is unset. C3 remains pending independent Rogue verification and owner acceptance.

Rogue independent verification: BF-011C3/H principal source corrections reviewed, serial full Debug build exit 0, CTest 15/15 (6.91s), direct C3 7/7, C2 5/5, snapshot 10/10, diff check 0. Nonfatal Qt VCINSTALLDIR warning; non-Windows execution and allocation fault injection not independently tested. C3/H accepted on owner continuation for read-only scope. Adopt the distinct pure ReplaceBytes preparation boundary as D1; no journal publication or target mutation. Clarification: journal v1 default combined snapshot payload cap is 48 MiB and encoded-record cap is 64 MiB, with framing overhead charged to the encoded cap, not the snapshot payload cap. Preserve both and enforce caller reductions before copies. No new Runtime, CLI, GUI or executor entry point until independently reviewed.

## BF-011D1 — pure typed exact-byte replacement preparation

The Infrastructure boundary is `ExactByteReplacementPreparer::Prepare`,
`ExactByteReplacementRequest`, and the move-only
`PreparedExactByteReplacementBatch`. Requests are non-owning views over exact
before/after byte spans plus required sizes, raw BLAKE3 values, normalized
relative destination, desired logical resource ID, observed physical file ID,
and regular-file kind. This is a pure preparation input contract: those bytes
and identities are caller-supplied claims. The batch explicitly reports that
it is neither execution authority nor a verified journal workspace identity.
The separate candidate journal identity and C2 root physical identity are
both bound, never conflated.

The preparer recomputes concrete BLAKE3 for each exact input view before it
retains any payload and rejects any size/hash mismatch. Binary content,
embedded NUL, and empty files are valid at this internal byte API. Changed
entries own exact before/after `std::string` snapshots; no-op entries retain
metadata and hashes only. A no-op requires exact byte equality after both
provided hashes validate. An all-no-op batch is ready review evidence with no
change and zero required journal bytes; an empty batch is rejected. No
text-edit parsing or normalization is applied.

The batch identity uses a BLAKE3 streaming hasher over a domain-separated,
versioned, little-endian length-prefixed canonical encoding. It includes the
operation kind, separate candidate workspace and C2 root identity, exact raw
manifest hash, C2 semantic preview fingerprint/version, scanner/preview
policy versions and limits, caller preparation limits, and the deterministically
ordered entries with logical/physical IDs, exact paths, before/after sizes and
raw hashes, and no-op classification. Sorting is ASCII case-insensitive by
slash-normalized path with deterministic spelling tie-breaking. Duplicate
case-folded paths, ancestor collisions, inconsistent shared-prefix spelling,
duplicate logical IDs, duplicate physical IDs, physical IDs on another
root volume, and using the root directory ID as a file ID are rejected.

An ancestor lookup uses a bounded component trie, so sibling names that sort
between a file and its descendant cannot hide the conflict. Trie keys are
views into caller strings rather than copied prefixes. At most 65,536 unique
component nodes, including terminal file nodes, are indexed; the limit is
included in the batch identity. Request count is also checked against both
the claimed scanner and preview entry limits. Each before path is checked
against scanner and preview path-byte limits and scanner depth; before-file
size and aggregate before bytes are checked against the claimed scan bounds.
These are necessary consistency checks on caller claims, not evidence that a
scan occurred. Desired after bytes remain governed by D1's own file/input and
journal limits, not by physical before-scan bounds.

The destination profile is the conservative intersection of C2 and recovery
journal v1: printable ASCII relative components only; slash separators;
bounded path/component lengths; no traversal, drive/UNC, ADS, trailing dot or
space, Windows device names, `~` short-name-prone syntax, `.git`,
`.bootstrapforge`, `*.bfjournal`, or the store's owned staging-name pattern.
This syntax profile does not prove native short-name, hard-link, case, or other
alias absence. D2 must repeat physical alias and containment checks against
verified handles; it must never infer that an unresolved alias is absent.
D1 also validates the C2 root path profile, including COM/LPT superscript
device spellings. Its existing 255-byte UTF-8 component cap is intentionally
stricter than Windows' 255 UTF-16-code-unit component capacity; some valid
Unicode root paths can therefore be refused. This is a syntax bound, not
native root verification.

Hard defaults are 4,096 entries; 4,096 bytes per path; 255 bytes per
component; 48 MiB per before or after view; 512 MiB aggregate input bytes
processed, including no-op views; 24 MiB of retained textual metadata; and 32
MiB of measured canonical identity input. The path trie is limited to 65,536
unique component nodes. Journal v1 imposes two additional
independent constraints: 48 MiB combined before-plus-after payload for
changed entries, and 64 MiB total encoded record including header, workspace
identity, entry metadata and integrity digest. Both are measured with
overflow-safe arithmetic before changed snapshots are copied. The journal
entry framing is measured from the current v1 codec; no codec or record
format was changed. Caller limits may reduce the hard bounds. A request may
therefore fit the scanner's 48 MiB per-file limit yet fail the tighter
combined journal snapshot or encoded-record limit. No temporary canonical
buffer or second copy of the large payload is constructed for hashing.

Move operations invalidate the source batch, including its identity,
root/workspace binding and entries; self-move assignment preserves the
destination. The type exposes const views only and has no public unchecked
record constructor. D1 has no filesystem calls, callbacks, approvals,
journal writes, execution APIs, or CLI/GUI/Runtime integration. Its
fingerprint identifies the supplied preparation inputs and policies; it does
not prove that a scan happened, that the manifest source file still matches,
that a path still names the same file, or that the caller-provided journal
workspace identity is genuine.

Tests cover binary and empty/NUL payloads, raw hash and size rejection,
deterministic order and identity binding, mixed/all no-op batches, input and
journal caps at exact and one-byte-under boundaries, scanner/preview necessary
limit consistency, bounded prefix-index limits, path/profile and alias
refusals, duplicates, interleaved ancestor collisions in both input orders,
case-spelling conflicts and consistent prefixes, invalid/superscript root
names, moved-from result and batch behavior, and a temporary sentinel proving
preparation leaves filesystem contents unchanged. This tests the pure helper
only; it is not a native freshness, alias, or publication test.

### BF-011D2B implementation and D3 design recommendation

`Generation::LiveExistingFileReplacementPreparer::PrepareExistingFileUpdates`
is the read-only D2B boundary. Its explicit operation name defines update-only
scope: fresh `CreateCandidate` rows are counted as deferred and unmanaged
extras remain informational. A C2 conflict or non-ready preview blocks the
operation; unchanged and create-only work returns `NotRequired` with no v1
record. D2B never infers creates, deletes, renames, or destructive authority.

D2B validates the ready desired evidence and reviewed C2, opens and pins the
workspace root, runs its own complete `ScanDetailed` with the reviewed scan
limits, and rebuilds C2 using the reviewed preview limits. It requires exact
raw manifest hash, semantic fingerprint, root identity, policy version and
limit agreement. The manifest is the already validated in-memory input; D2B
does not reread its source path. It does not consume C3 summary rows because
those summaries do not carry the exact source bytes needed to construct a
replacement.

The existing native Store helpers are private to
`RecoveryJournalStore.cpp`. D2B deliberately lives in that translation unit
and narrowly parameterizes the existing handle-relative target opener instead
of extracting a second public traversal abstraction or duplicating pathname
logic. Existing Store callers retain the old share modes by default. D2B opts
into read-only target handles that deny ordinary write/delete sharing and
retains verified parent handles without delete sharing. It verifies unique
physical names, same-volume IDs, exact canonical target spelling, regular-file
metadata, exact bytes and raw BLAKE3 against the full scanner model; it checks
size and timestamps around reads and repeats path/identity/metadata checks
before return. This avoids a broad native-helper refactor and keeps the two
path policies together. The tradeoff is more code in the Store translation
unit; later extraction should be a separate review and preserve both default
Store behavior and the no-follow handle-relative semantics.

The D1 context receives the v1 workspace identity derived from the verified
native root handle. That identity, C2 root identity, raw manifest provenance,
C2 semantic fingerprint and exact target IDs/hashes remain distinct evidence;
D2A carries the non-v1 provenance beside the record. D2B returns a move-only
result with separate `Ready`, `NotRequired`, `Changed`, `Blocked`,
`Incomplete`, `Unsupported` and `Unverifiable` outcomes. It exposes no
approval token or mutation authority. Native handles close on return, so the
result describes bounded observation intervals rather than freshness at a
later approval or write.

The complete scanner can read and retain up to 256 MiB and the already
validated desired manifest can independently retain up to 256 MiB. Changed
snapshots are limited to 48 MiB combined by journal v1. D1 retains changed
snapshots, D2A copies them into the record and constructs a bounded encoded
record (up to 64 MiB); the approximate peak is up to 736 MiB plus bounded
preview/map/container and allocator overhead. D2B also performs one extra
bounded native read per changed target after the full scan; the separate
target-read budget is capped at 256 MiB, while the v1 combined-snapshot cap
normally makes the changed-target total tighter. These costs buy exact
handle-to-scan byte binding and remain an optimization target for later work.

Tests use isolated temporary workspaces for binary/NUL exact v1 round-trip,
mixed update/create/extra scope, unchanged/create-only `NotRequired`, same-size
content and root changes, raw-manifest formatting mismatch, journal payload
caps before target reads, moved-from results, hard links, symlinks and
protected manifest paths. The deterministic race hook was intentionally not
added: an injected post-scan callback could become an authority-like
production seam. A test changes reviewed inputs before the live call; a
deterministic mutation specifically between `ScanDetailed` and native open is
not covered. The native locks and checks narrow target races but do not make a
whole-workspace atomic snapshot or remain active after return.

For D3, do not expose a mutator that accepts a caller-created D1 batch or D2B
result as sufficient authority. Prefer one opt-in Store orchestration method
that receives validated desired evidence, reviewed C2, workspace root,
trusted journal directory/name and explicit batch/per-file/publication
callbacks. It must redo the complete D2B binding internally and retain fresh
target handles through authorization and publication checks. Collect all
approvals before journal publication when feasible; bind each approval to the
verified root identity, exact manifest/C2 identities, operation kind, ordered
target IDs and exact before/after sizes/hashes, and the v1 payload plus full
encoded-byte fingerprints. Publish and verify the v1 journal before target
staging or replacement, then repeat target path, physical ID and exact old-byte
checks immediately before every replacement. Reuse the Store's existing
handle-relative staging/rename primitives through a narrow exact-byte
operation path; preserve the legacy text `EditFile` validation. Journal v1
cannot represent creates, deletes or renames. Partial completion, the Windows
conditional-replacement interval, unauthenticated journal content, and lack of
guaranteed directory-entry power-loss durability remain explicit. D3 needs
its own task and review; none was implemented here.

For D3, do not expose a mutator that accepts a caller-created D1 batch as
sufficient evidence. The safest small integration is an opt-in orchestration
entry point that receives validated desired state, reviewed C2 preview,
workspace root, and explicit batch/per-file/journal authorization callbacks;
inside the operation it performs D2B's fresh full rescan, obtains the current
verified workspace identity, reconstructs D1 inputs itself, and then binds
the exact batch to approval and the published journal. If composition makes a
single entry point too large, D2B can return an opaque move-only observation
whose constructor is private to the verified adapter; D3 must nevertheless
reopen and verify every target/journal handle and replay desired bytes before
publication and each replacement. Do not accept a public physical snapshot
DTO or a raw D1 batch as a trust token.

Collect all required approvals before publishing metadata where feasible;
publish and verify the journal before any target staging/replacement; recheck
every file ID and exact old bytes after approval/publication and immediately
before each write. The prepared batch can be a bounded helper product inside
that flow, but execution should re-derive or validate it against the verified
native observations and desired manifest rather than execute caller-provided
snapshots. Preserve the current edit-only executor unchanged. Journal v1 can
store exact binary before/after bytes, but still cannot represent creates,
deletes, or renames. No-op entries need no record; an all-no-op operation
should finish without publishing a journal. Multi-file partial completion,
conditional-replace races on Windows, unauthenticated v1 journals, and
directory-entry power-loss limits remain explicit. D2B and D3 are not
implemented by D2A.

BF-011D1 implementation-side verification: serial VS 2022 x64 Debug build
exit 0; CTest 16/16; direct preparation 7/7; whitespace checks exit 0. D1/H
was independently reviewed and accepted on owner continuation: serial Debug
build exit 0; CTest 16/16 (7.04s); direct D1 7/7; diff check 0. The existing
non-fatal Qt `VCINSTALLDIR` warning remains. Acceptance is for pure
preparation only, not verification of caller-supplied native evidence.

BF-011D1-H corrective pass: the ancestor check now uses a bounded component
trie instead of adjacent sorted pairs, result success requires a still-ready
batch after moves, C2 superscript device root names are rejected, and cheap
necessary scanner/preview bounds are checked against before-observation
claims. The trie bound counts unique component nodes; root component UTF-8
byte caps remain stricter than Windows UTF-16 limits. These are consistency
checks only and do not authenticate caller-provided scan evidence. The
corrective pass was independently verified and accepted. Its serial VS 2022
x64 Debug build exited 0; CTest passed 16/16
targets in 7.60 seconds; the direct D1 suite passed all seven groups; and
`git diff --check` plus targeted whitespace/final-newline checks exited 0.
Qt deployment emitted the existing non-fatal `VCINSTALLDIR`-unset warning.

Rogue independent verification: D1/H source, component trie, move
invalidation, root profile and claimed limit consistency reviewed. Serial full
Debug build passed; 16/16 CTest (7.04s), direct D1 7/7, diff check 0. D1/H
accepted on owner continuation for pure preparation only. D2A is the checked
codec bridge; D2B is separate live binding; D3 remains guarded mutation review.
None of D1/D2A evidence alone proves native freshness or approval.

## BF-011D2A — pure checked recovery-journal v1 codec bridge

`RecoveryJournalCodec::PrepareReplacementBatchRecord` consumes only a ready
`PreparedExactByteReplacementBatch`. It rechecks canonical order/path safety,
no-op and changed snapshot representation, sizes, raw BLAKE3, counts, recorded
metrics and the effective minimum of D1, caller and v1 hard limits. It copies
only changed raw snapshots into the private v1 record path. No-op target
metadata remains in separate immutable provenance and is omitted from the
record. All-no-op returns successful `NotRequired`, with no record, encoded
size or full-encoding hash, even under zero journal caps. Moved-from D1 and
bridge evidence are rejected/invalidated. For a no-op, D1 has intentionally
discarded the raw views after proving exact byte equality; D2A checks the
immutable no-op shape (no snapshots, equal sizes and hashes) and relies on
D1's private preparer for that exact-equality fact rather than retaining a
second copy solely to recheck it.

The returned immutable evidence carries the exact D1 workspace identity
candidate, operation kind, batch identity, raw manifest hash, C2 semantic
fingerprint/version/root identity, and ordered target path/logical ID/physical
ID/size/hash/no-op summaries separately from journal v1. The candidate is
still caller supplied and unverified; no field grants authority.

The v1 trailer is BLAKE3 of the payload before the trailer. Store's current
`JournalFingerprint` is that payload digest, not BLAKE3 of the entire encoded
record. D2A exposes a distinct full-encoded `EncodedBytesBlake3`; Store
semantics were not changed. The bridge shares the codec's checked payload
builder and common trailer/limit finalizer, retaining no encoded byte vector.
It copies changed snapshots so D1 remains reusable; with hard caps the
managed data is bounded to roughly 256 MiB at peak plus bounded container and
allocator overhead (48 MiB D1 snapshots, 48 MiB record snapshots, one encoded
buffer up to 64 MiB, and bounded metadata/provenance/path-index storage).

Tests cover mixed and all-no-op batches, zero and exact/one-under caller
limits, binary invalid-UTF-8/NUL/empty content, canonical order, provenance
distinction, v1 encode/decode round trip, exact predicted/actual encoding
size, independent payload-trailer and full-record hashes, moved-from
readiness, and legacy codec regressions. Bridge-specific cases use no
filesystem calls. The serial VS 2022 x64 Debug build exited 0, CTest passed
16/16 in 7.96 seconds, direct recovery codec/bridge tests passed all eight
groups, and direct D1 tests passed 7/7. The build emitted nonfatal existing
`u8path` deprecation and Qt `VCINSTALLDIR` warnings. D2A was subsequently
independently verified and accepted for pure codec preparation only. D2B is a
separate read-only live binding gate; D3 remains unimplemented.

Rogue independent verification: D2A bridge source and Store fingerprint semantics reviewed; serial full Debug build passed; 16/16 CTest (7.71s), direct recovery codec 8/8 and D1 7/7, diff check 0. Existing nonfatal Qt VCINSTALLDIR and C++20 u8path warnings. D2A accepted on owner continuation for pure preparation. V1 payload integrity and complete encoded BLAKE3 remain distinct; neither is native verification or approval. D2B read-only live binding and D3 guarded execution remain separate gates.

## BF-011D2B — read-only live native replacement binding

**Implementation status: implemented, pending independent Rogue verification.**
`Generation::LiveExistingFileReplacementPreparer::PrepareExistingFileUpdates`
is explicitly limited to existing regular-file `UpdateCandidate` rows. It
accepts a ready validated manifest and reviewed C2 result, uses the exact
reviewed scan/preview limits, and performs a fresh full `ScanDetailed` plus a
new C2 build. It requires raw-manifest provenance, semantic fingerprint, root
canonical path/physical ID, policy version and limits to match. It does not
read the manifest source path again and never uses C3's bounded summary rows as
replacement content.

The preparer is implemented in `RecoveryJournalStore.cpp` so it shares the
Store's private verified root identity and handle-relative target traversal.
The target opener gained an opt-in read-only sharing mode; its existing Store
callers preserve their prior share modes. D2B target and parent handles remain
open through final validation, and targets must match fresh scanner bytes,
size, BLAKE3, physical ID, exact path spelling and before/after timestamps.
Hard links, reparse paths, protected paths, unsupported roots, stale or
unverifiable targets and cap violations fail closed. Only after every target
passes does D2B prepare D1 evidence and the checked D2A v1 record. Create
candidates are counted as deferred; unmanaged extras are counted as
informational. No updates yields successful `NotRequired` and no record.
Windows share modes deny ordinary conflicting opens but cannot revoke a
pre-existing writable handle or mapped view; exact-byte and metadata rechecks
narrow that interval without making it atomic.

The result is move-only and invalidates on move. Its `Ready` and `NotRequired`
states do not grant approval, publication permission, mutation authority or
freshness after handles close. The full scan is non-atomic for the entire
workspace; pinned updated targets narrow races only for the observed interval.
No production race-injection hook was added, so mutation exactly between scan
and native open is not deterministically exercised. Tests cover same-size
staleness before invocation, changed root and manifest bytes, mixed scope,
binary/NUL exact snapshots and codec round-trip, target cap refusal before
reads, hard links, symlinks, protected paths, no mutation and moved-from
invalidity.

The scanner can retain 256 MiB and validated desired content can independently
retain 256 MiB. D1's changed snapshots and the D2A record each retain at most
48 MiB; the v1 encoded buffer is at most 64 MiB; reviewed and rebuilt C2 output
text are each bounded at 32 MiB. Estimated peak is about 736 MiB plus bounded
maps/containers/allocator overhead. D2B adds one bounded native read per
changed target after the full scan; its configured aggregate cap is 256 MiB,
while the v1 combined snapshot cap usually limits candidate target bytes
tighter. This is a real memory and I/O cost of full evidence binding and a
candidate for later move-based codec optimization.

D3 should be a single opt-in Store orchestration path that redoes the D2B
binding internally; it must not accept caller-held D1/D2B evidence as mutation
authority. Collect batch, per-target and journal-publication approvals before
journal publication when feasible, all bound to the exact verified root,
manifest/C2 identities, ordered physical targets and raw byte snapshots.
Publish and verify v1 before any target write, then revalidate every target
identity/path and exact preimage immediately before replacement. Reuse the
Store's handle-relative staging/rename primitives for exact bytes while
leaving legacy text `EditFile` checks unchanged. Partial outcomes, Windows
conditional-replace races, unkeyed v1 journal contents and directory-entry
power-loss limits must remain explicit. D3 is not implemented here.

D2B implementation verification (2026-11-28): serial VS 2022 x64 Debug build
exited 0; CTest passed 17/17 in 8.08 seconds. The direct D2B executable passed
five groups; direct D1 (7/7), recovery codec/bridge (8/8), Store, physical
snapshot, manifest validation, C2 and C3 suites also passed. A different root
is rejected before scanning its contents. Qt deployment reported the existing
nonfatal `VCINSTALLDIR` warning. Symlink and hard-link fixtures were exercised
successfully. The existing Store short-name alias fixture skipped because this
filesystem does not provide an alternate short name. D2B is pending independent
Rogue review; no journal was published and no workspace file was modified.

### BF-011D2B-H corrective verification follow-up

The target's retained parent chain now has to match the complete scan at every
component: exact normalized prefix and spelling, directory kind, same volume,
physical directory ID, and the pinned handle's identity/final path. The root
is checked separately. The final temporary path reopen is compared with both
the scanned directory evidence and the initially pinned parent chain. This
closes the case where a parent is replaced while the original leaf file is
moved into the new directory.

The live adapter now applies a bounded lexical root profile before opening the
native root, accounts for the final temporary parent chain in the retained
directory-handle budget, and precomputes exact v1 framing size before the
additional native target-byte reads/copies. The post-scan mutation seam is
private under `Infrastructure/src`; tests can mutate only their isolated
filesystem after the real scan and cannot replace snapshot, C2, or identity
evidence. Parent replacement with leaf ID and bytes preserved and a same-size
leaf rewrite were both exercised and rejected. Nested multiple-target
success, no-write behavior, limits, aliases, D1/D2A bridge and the existing
Store/scanner/C2/C3 behavior remain covered.

The root/target handles narrow namespace races during the observation interval.
The restrictive target share generally prevents opening while a conflicting
write/delete handle exists and blocks new conflicting opens while held; it
cannot revoke a writable mapped view or remove races between checks. The scan
is not atomic, and the result is not fresh after return. No journal was
published and no production target was mutated. The
serial VS 2022 x64 Debug build exited 0; CTest passed 17/17 in 7.53 seconds;
direct D2B passed six groups, with direct D1, codec, Store, snapshot, manifest,
C2 and C3 suites passing. The Store short-name fixture skipped because this
volume lacks an alternate 8.3 name; Qt emitted the existing nonfatal
`VCINSTALLDIR` warning. D2B-H remains pending independent Rogue review.

For D3, once the exact checked record exists, release the full scanner model,
evidence indexes and rebuilt C2 output before interactive approval while
retaining only the privately owned root/parent/target handles and bounded
ordered target identity/metadata needed for revalidation. The D1 and v1 record
copies still overlap during preparation; a later consuming codec bridge could
reduce that peak, but is a separate optimization and must preserve checked
provenance.

Rogue independent verification: D2B/H source and post-scan test seam reviewed; serial full Debug build exit 0, CTest 17/17 (8.98s), direct D2B 6/6, snapshot 10/10, codec 8/8, D1 7/7, Store passed with alternate 8.3 fixture skipped, diff check 0. Parent replacement preserving leaf ID/bytes and same-size rewrite both exercised and rejected. Nonfatal Qt VCINSTALLDIR warning; non-Windows unverified. Accepted on owner continuation for read-only scope. D3A extracts a private pinned binding session, releases temporary scanner/model/preview data before later approvals, and preserves public D2B behavior. D3B remains a separate review for a single end-to-end approval/publication/guarded existing-file replacement flow; no reusable approval token or new mutator in D3A.

### BF-011D3A — Private pinned live binding session extraction

D2B now builds a private move-only RAII session inside
`RecoveryJournalStore.cpp`. It owns the verified workspace root, target and
parent handles, checked v1 replacement record with separate D1 provenance,
reviewed/observed root, manifest, C2 and policy identities, and bounded metrics
and deferred-scope counts. No native handle, session constructor, approval
token, or new mutation method appears in the public API. The session owns all
data it needs; it retains no pointers or views into the scanner snapshot, C2
preview, desired manifest, or moved D1 batch. Those temporary models and
indexes are destroyed when the private builder returns.

Before marking the private session ready, final revalidation uses its retained
root and exact ordered target/parent identities to check root identity, path
spelling and relative chain, volume, pinned target ID, final path, size,
attributes, and last-write/change times. It checks that ordered record and
provenance entries still correspond to the pinned targets. D2B already read
and compared exact preimage bytes to the scanner during initial binding; this
final session check deliberately does not reread them, preserving existing
read budgets. D3B must reserve and perform a new exact preimage check at its
mutation boundary.

The public D2B operation converts the session to the existing result and then
invalidates it, releasing all native handles before returning. Isolated tests
observed target write-open and parent rename denied while pinned, then allowed
after result conversion. A same-size post-scan target edit produced a failed
binding, after which target and parent access was available. The direct D2B
suite now contains seven groups. Exception unwinding at the pinned phase also
released all handles, and the target byte-read counter confirms final session
revalidation adds no second read. No production target changed and no journal
was published. Peak memory was not instrumented: temporary scan/model/C2/D1
data is released before the session phase, but the earlier preparation peak
was not measured or reduced by this milestone. Serial VS 2022 x64 Debug build
exited 0; CTest passed 17/17 in 8.80 seconds. Direct D2B passed 7/7, and the
direct Store, codec/D2A, D1, physical snapshot, journal execution, and rollback
suites passed. The Store short-name fixture skipped because the volume has no
alternate 8.3 name. Qt emitted its existing nonfatal `VCINSTALLDIR`-unset
warning. Diff and whitespace checks passed.

Restrictive sharing narrows ordinary open/rename races while handles remain
live; it cannot revoke a writable mapped view or provide conditional replace.
An already conflicting writer generally prevents the restrictive open, and a
new conflicting open is denied while pinned. The scan is not an atomic
workspace snapshot, and public freshness ends at return. D3B should
reconstruct this session inside one Store operation, collect explicit batch,
per-file, and journal-publication approvals exactly once against its ordered
evidence, publish and verify the journal before any target stage or write, and
recheck target identity and exact preimage before each replacement. Preserve
legacy text-edit behavior. Extract guarded write primitives only if existing
Store composition otherwise duplicates publication or diverges in safety
checks; do not add another public mutator. Journal v1 still has unauthenticated
snapshots, no historical target IDs, no atomic multi-file rollback, and no
promised directory-entry power-loss durability.

The current `Publish` path takes a generation plan/preview, prepares a record,
authorizes publication, writes and verifies the journal; it does not accept a
typed D1/D2A replacement record. `ExecuteEditBatchWithJournal` demonstrates
the existing sequence: publish once, open and pin the journal, compare exact
encoded bytes and physical identity, retain that handle through execution, and
check it again around replacement. D3B should reuse those native publication,
pinning, and stage/rename primitives, but cannot simply call the legacy
text-edit executor or translate binary replacement into text edits. If a
small private prepared-record publisher/pin helper is needed, extract it
inside D3B and route legacy publication through the shared core without
changing its approval or result behavior. Do not introduce a separate public
publish-then-execute API or reusable approval token. A single opt-in Store
orchestrator should rebuild D2B, collect batch/per-file/publication approvals
before journal creation, revalidate all sources, publish and verify one
journal, and only then begin target staging. Retain the journal if the second
full source check or any later replacement fails.

D2B retains one complete parent chain per target. This is simple to audit and
its aggregate is explicitly capped, but many targets sharing deep parents can
reach the handle limit sooner than a unique-prefix handle table. A shared
prefix table could lower handle use but adds alias, ownership, and
identity-consistency logic; defer that optimization until measured workloads
show the current cap is restrictive. Memory peak was not measured. A
consuming D1-to-v1 bridge could reduce the overlap between snapshots and
record bytes, but must preserve the checked record/provenance boundary.

Keeping the D3B session pinned across interactive approvals most directly
preserves the verified path chain, but it can prevent editors or other tools
from opening changed targets for write/delete while a person reviews a large
batch. An alternative is to gather approvals against immutable D1/D2A
candidate bytes first, then build a fresh D2B session and require exact
root/manifest/C2/target binding before publication; any drift cancels the
approved attempt and requires a new review. That reduces lock duration but
adds another full bounded scan/native read and makes approval-time change
more likely to invalidate work. For the first D3B version, prefer the simpler
single session held through approval, with clear UI disclosure and existing
entry/read caps; consider the rebind-after-approval option only if measured
lock duration becomes a usability issue.

D3A and D3A-H were accepted after independent Rogue review for read-only live binding. See the roadmap
for build and focused test results. No D3B behavior is implemented.

### BF-011D3A-H — Corrective private-session verification

The review finding was valid: final verification previously ran while the
private session still had its default `Blocked` status, which bypassed the
verifier's `Ready` record/provenance branch. Preparation now sets an internal
candidate disposition to `Ready` or `NotRequired` immediately before calling
the verifier. The verifier rejects all other dispositions. For `Ready`, it
checks the checked record, full ordered D1 provenance, every pinned target's
path, ID, size and hash correspondence, and the expected target metrics. For
`NotRequired`, it requires a verified root/identity and no record, targets,
reviewed updates, or target reads. Failure drops the prepared record and
releases native handles before producing the public result. Public conversion
also checks the session success predicate and cannot expose an invalid session
as `Ready`.

D1 sorts operations canonically by normalized path, while the scanner/preview
sequence is not that contract. Before transferring native handles, the
implementation maps target handles to D1 provenance by exact path and
reorders the handles in place into record order. This preserves bounded
ownership without duplicating file contents. The two-file fixture deliberately
uses mixed-case names and manifest order opposite to D1 order; a private audit
counter confirms both ordered targets passed the final verifier. A separate
platform-independent test confirms invalid Ready-session conversion fails
closed. The private seam observes verifier work; it cannot supply scan,
identity, or target evidence.

The session move initializer's conditional comma and `Succeeded()` references
to Windows-only members are now guarded. The serial MSVC Debug build passed,
but no non-Windows compiler was available, so non-Windows compilation remains
unverified. No additional target-byte read was introduced. Full CTest passed
17/17; direct D2B passed 8/8 and affected Store, codec/D2A, D1, physical
snapshot, execution and rollback suites exited 0. The Store alternate-name
fixture skipped because the volume lacks an 8.3 alternate name. The existing
Qt deploy step emitted a nonfatal `VCINSTALLDIR` warning. This corrective
implementation was accepted after independent Rogue verification; it adds no
publication or mutation behavior.

For D3B-C, keep one private Store operation that reconstructs the pinned D3A
session from the ready desired manifest and reviewed C2 preview. Do not accept
a public D2B result or a caller-supplied prepared batch as mutation authority.
Bind the batch and each file approval to the verified root identity, exact raw
manifest hash, C2 semantic fingerprint and policy, ordered paths and physical
IDs, and exact before/after snapshots. After all approvals, reread every exact
preimage and revalidate root, parent, and target identities before journal
publication. Publish and verify exactly one no-overwrite v1 journal in an
existing trusted `.bootstrapforge/journals` directory; do not create it. Pin
the journal and verify exact encoded bytes before any target staging. Recheck
the batch and each target immediately before replacement, using the shared
private stage-and-replace primitive with mandatory operation-specific guards.
Stop at the first failure, retain the journal, and report confirmed and
possible mutations separately. Keep the v1 payload integrity digest distinct
from the BLAKE3 of the complete encoded journal. D3B-A's legacy publication
helper must not be treated as execution authority until D3B-C binds its
workspace identity and all target/parent identities to the D3A session.
Restrictive handles across approval and repeated exact preimage reads improve
target stability but do not create an atomic workspace snapshot. The operation
cannot provide atomic multi-file replacement or eliminate the narrow Windows
close-before-rename race; v1 is unauthenticated and stores no historical target
IDs.

Rogue independent verification: D3A/H source verification state, ordered native target mapping, public conversion and platform guards reviewed. Serial Debug build exit 0, CTest 17/17 (8.15s), direct live binding 8/8, snapshot 10/10, codec 8/8, D1 7/7, Store/execution/rollback passed, diff check 0. Alternate 8.3 fixture skipped; non-Windows compilation untested; nonfatal Qt VCINSTALLDIR warning. Accepted on owner continuation for read-only scope. Proceed to D3B opt-in existing-file replacement with one private pinned session and mandatory exact preimage verification before publication and each replacement. Do not introduce reusable authority or legacy integration.

### BF-011D3B design review and bounded implementation sequence

The proposed invariants are sound. In particular, the new operation must build
its own D3A session, must not turn a public D2B result into execution authority,
and must not stage a target before exact journal publication has been verified.
I do not recommend routing raw replacements through
`ExecuteEditBatchWithJournal`: that method is coupled to
`GenerationExecutor::PrepareEditBatch`, text-edit declarations, and its own
plan/preview record reconstruction. Translating D1 bytes into text edits would
reject valid binary snapshots and weaken the operation-specific checks. Copying
its large native stage/replace loop into a second implementation would instead
create two subtly different mutation paths.

This checkpoint extracts the existing checked publication block into private
`PublishPreparedRecord`; legacy `Publish` still performs its existing root,
directory, codec and target checks before calling it. The helper owns collision
checking, explicit publication approval, bounded encoding, exclusive stage
creation, flush, source revalidation, no-replace publication, and exact-byte
and physical-identity verification. It has no public entry point. Store and
legacy execution tests pass through the refactored path. No D3B API or target
writer was added.

The remaining safe order is:

1. **Completed by BF-011D3B-B:** extract one private exact-byte stage-and-
   replace primitive from the legacy writer. Keep text parsing and legacy
   authorization outside it, and route the legacy executor through that same
   primitive. The helper takes concrete guards referencing the pinned root,
   journal, ordered target probes and identities, limits, and read budgets; it
   has no public entry point and accepts no caller-supplied boolean authority.
2. For D3B-C, add one opt-in Store orchestration that rebuilds the D3A session, derives
   and verifies the existing `.bootstrapforge/journals` directory, constructs
   immutable batch/per-file/publication review views from the same ordered
   checked record, and invokes each required approval once. The public views
   should expose exact snapshots only as bounded const-lifetime data and never
   expose native handles.
3. After approvals, perform a fresh full scan under the reviewed policies and
   compare its C2 semantic identity before publication if the existing pinned
   read handles permit it; otherwise fail closed and explicitly limit the
   result to pinned-target freshness rather than whole-scope stability. In
   either case, reread every exact preimage after approval before publication,
   publish once through the private helper, reopen and pin the journal, verify
   exact encoded bytes plus physical identity, then recheck the full batch and
   each target immediately before its replacement. Reserve aggregate budget
   for these rereads, stage verification, post-install verification, journal
   verification, and transient parent handles before any write.

The full rescan is useful because pinned update targets do not detect unrelated
workspace additions/removals during a long human approval interval. It adds
another bounded scan and C2 rebuild and may fail under restrictive Windows
sharing; it is a fail-closed usability cost, not a reason to treat the first
scan as current. The pinned target checks remain necessary after the rescan.
The first version should keep no-op and create-only batches journal-free,
defer creates, leave extras informational, and refuse every non-file/update
conflict. Once a journal is published, preserve it on all failures; account
confirmed versus possible replacement separately and stop at the first
failure. The existing Windows close-before-rename interval is not conditional
compare-and-swap. Keep journal payload integrity and full encoded BLAKE3 as
separate values, and do not claim v1 authentication, multi-file atomicity, or
directory-entry power-loss durability.

BF-011D3B-A implementation checkpoint (2026-11-28): private publication
helper extracted and legacy `Publish` routed through it. Full serial VS 2022
x64 Debug build exited 0; CTest passed 17/17 in 8.16 seconds; direct Store,
legacy execution/rollback, D2B, codec/D2A, D1 and physical snapshot suites
exited 0. Store's alternate short-name fixture skipped because no alternate
8.3 name exists on this volume. Qt emitted the existing nonfatal
`VCINSTALLDIR` warning. Rogue independently reviewed this private,
legacy-equivalent publication refactor and it was accepted. It is not a
session-bound execution authority; the end-to-end D3B operation remained
incomplete at this checkpoint.

Rogue independent verification: D3B-A `PublishPreparedRecord` and its legacy call path reviewed. Serial Debug build exit 0, CTest 17/17 (8.34s), direct Store, legacy execution/rollback, live binding 8/8 and codec 8/8 passed, diff check 0. Alternate 8.3 fixture skipped; nonfatal Qt VCINSTALLDIR warning; non-Windows not tested. Accepted for the legacy-equivalent private publication refactor only. Full D3B remained unimplemented. D3B-B extracts a private exact-byte guarded stage/replace primitive; D3B-C integrates the opt-in reconciliation operation. The future operation must bind workspace identity, approved target/parent identities, and exact encoded journal bytes, account for repeated reads, and retain the pinned verified session. The legacy publication helper alone is not execution authority.

BF-011D3B-B implementation checkpoint (2026-11-28): extracted the per-target
stage-and-replace path in `ExecuteEditBatchWithJournal` to private
`ReplaceExistingFileFromJournal`, with `JournaledEditExecutionGuards` bound to
the caller's pinned root and journal handles, ordered target probes and
physical identities, record correspondence, configured limits, and shared
read budgets. Legacy execution still owns planning, text-edit validation,
approval ordering, journal publication/pinning, no-op handling, and result
accounting. The helper performs the same guarded exact-byte staging, flush,
stage verification, journal and preimage rechecks before closing the target
handle, handle-relative same-directory rename, installed-file verification,
verified owned-stage cleanup, and failure/partial/uncertain reporting. It is
not publicly callable and accepts no caller-provided boolean guard. The
existing tests exercise it only through the legacy guarded execution API; a
separate private-helper test would require a seam capable of constructing the
same pinned authority and would add little beyond those end-to-end regressions.
Binary replacement remains untested here because legacy text preparation must
not be weakened; raw binary integration tests belong to D3B-C.

Verification for this implementation: full serial VS 2022 x64 Debug build
exit 0; CTest 17/17 in 8.15 seconds; direct Store, legacy execution, rollback,
live binding, codec/D2A, D1, and physical snapshot suites exited 0. The Store
alternate 8.3-name fixture skipped because this volume has no alternate short
name. Qt emitted the existing nonfatal `VCINSTALLDIR` warning. Diff and
targeted whitespace checks passed. No new test target was needed, no real
project files were executed, and no workspace target was changed by this
refactor. D3B-B was accepted after independent Rogue review; D3B-C is not
implemented.

### D3B-C design critique and bounded accounting

The narrow private extraction is the right prerequisite: it centralizes the
most failure-sensitive replacement sequence without making raw bytes a public
mutation capability or changing legacy text semantics. A second copied writer
would be riskier. D3B-C should still avoid calling the legacy publisher as an
authority shortcut: its current target verification reopens targets in
separate passes and does not itself prove that record workspace identity and
all target/parent IDs match the D3A pinned session. Add one private
session-bound publication coordinator (or an internal guard context around
`PublishPreparedRecord`) that checks those exact identities, then reuses the
existing checked publication mechanics. Do not add a general raw-record
publisher.

Prefer a fresh full bounded rescan after approvals to detect unrelated scope
drift during a human approval interval. It must use the reviewed scan policy,
produce a matching C2 identity, and fail closed if restrictive sharing prevents
the scan. It is an additional observation, not an atomic snapshot; exact
preimage reads and pinned target/parent checks remain mandatory. If the scan
cannot coexist with pinned read handles, report that and stop rather than
quietly downgrade to target-only freshness while describing the whole scope
as current.

Budget the eventual operation before approvals or writes. For `N` entries,
`T = sum(original byte sizes)`, `P = sum(proposed byte sizes)`, and encoded
journal size `J`, the current legacy path reserves three publisher passes of
original target reads (`3T`), then charges its initial target reads, batch
revalidation, per-target pre-stage/pre-rename checks, stage verification,
post-install verification, and failure diagnostics against the remaining
aggregate budget. Its journal preflight reserves at most `3N + 6` full-record
verification reads (`(3N + 6)J`). A D3B-C composition adds the D3A live-binding
reads and likely a second full scan; add a post-approval whole-batch preimage
pass before publication plus per-target immediate checks. The current shared
primitive also charges staged and installed proposed-byte checks (`2P`) and
may consume original-byte budget on a failed-rename diagnostic. Derive the
exact total from the concrete call sequence, use overflow-safe sums, and refuse
before the first write if the configured budget cannot cover it; do not reuse
the legacy reservation as though it already covers D3B-C.

The 48 MiB combined original/proposed journal payload and 64 MiB encoded
journal limits remain separate from scan limits. Encoding another full journal
copy solely to display a fingerprint can double peak record memory; compute
and retain one bounded encoding or account for both. D3A also retains up to
16,384 target/ancestor handles, while publisher verification creates transient
target chains and the replacement stage adds handles. Count concurrent retained
and transient handles, including journal/root directories and verification
opens, before approval. Scanner/C2 temporary models can be released before
approval if provenance and pinned evidence own everything needed, but peak
memory was not instrumented here; do not report an observed peak. Limit the
first operation to changed existing regular files, no-op without a journal,
and informational creates/extras. Keep journals on all post-publication
failures and report each target as changed, no-op, failed, or not executed,
with possible mutation/residual artifacts separate.

Only the default unnamed data stream is currently replaced; a same-directory
stage does not promise preservation of alternate data streams, ACLs, timestamps,
or other file metadata. D3B-C should explicitly document that boundary and
consider refusing targets with unsupported streams/metadata. The close-before-
rename window remains a narrow Windows race, not compare-and-swap. No
multi-file atomicity, journal authentication, historical target identity, or
directory-entry power-loss guarantee should be claimed.

Rogue independent verification: D3B-B private guard and replacement source, legacy call path, stage/install verification and failure reporting reviewed. Serial full Debug build exit 0, CTest 17/17 (8.97s), direct legacy execution 6/6, rollback 9/9, live binding 8/8, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped; diff check 0. Nonfatal Qt VCINSTALLDIR warning and non-Windows untested. Accepted on owner continuation for legacy-equivalent private writer refactor only. Raw binary execution through this writer remains unverified. Proceed to D3B-C single opt-in existing-file reconciliation orchestration, with session-bound publication and full bounded post-approval rescan, explicit budgets, exact preimages, mandatory approvals and journal retention. No legacy integration or implicit creates/deletes.

### BF-011D3B-C1 — Private post-approval revalidation subgate

The full D3B-C operation was too broad to add safely as one unreviewed change.
This bounded subgate proves one prerequisite without exposing a half-authorized
mutation API: while the actual D3A session is still pinned, perform the second
bounded `ScanDetailed` with the exact reviewed limits, rebuild C2, and compare
the exact raw manifest hash, semantic fingerprint, root identity, scan policy,
and scan/preview limits. Then reread each exact original snapshot through its
pinned native target handle, check raw BLAKE3 and size, compare before/after
timestamps/attributes, and revalidate the full native root/parent/leaf chain.
The rescan failure statuses stay fail-closed (`Unsupported`, `Incomplete`,
`Blocked`, or `Changed`); no incomplete scan is interpreted as absent scope.

The implementation is an internal static operation on
`LiveExistingFileReplacementImplementation`; only the existing private test
access class can invoke it in this checkpoint. It has no `RecoveryJournalStore`
public entry point, approval callback, reusable token, journal writer, staging
path, or target mutation. The test hook runs after a simulated approval
boundary and before the second scan, but cannot inject snapshot or identity
evidence. Tests show that the full scan succeeds on this Windows filesystem
while target handles remain pinned, the exact original target bytes are
reread, a write open remains denied, and an unrelated file added during the
simulated approval interval changes the C2 comparison. All fixtures are unique
temporary workspaces and target bytes remain unchanged.

Verification: full serial VS 2022 x64 Debug build exited 0; CTest passed 17/17
in 7.97 seconds; the direct live-binding, Store, legacy execution, rollback,
codec/D2A, D1, and physical snapshot executables exited 0. Store's alternate
8.3-name fixture skipped because this volume provides no short-name alias.
Qt emitted the existing nonfatal `VCINSTALLDIR` warning. Non-Windows was not
tested. At this recorded C1 checkpoint independent review was pending; the
subsequent Rogue review and owner acceptance appear below. C1 is not D3B-C
completion.

At the C1 checkpoint, the next gate still needed the session-bound journal-directory and publisher
checks: enforce `record.WorkspaceIdentity()` against the native root, bind
every publisher target/parent identity to the pinned session at each pass,
collect immutable batch/per-file/publication approvals once, publish one
no-overwrite v1 journal, pin and verify exact bytes, and only then transfer the
current target's restrictive handle to the shared writer. It also needs
complete overflow-safe accounting for the second workspace scan, D3A binding,
publisher target passes, journal readbacks, batch/per-target preimages,
staged/installed verification, and transient handles. The existing writer's
post-rename allocation/exception behavior still needs a bounded progress-state
design before it can safely report every uncertain outcome for this new flow.
No binary/NUL execution, ADS enumeration, publication-denial test, journal
retention test, or post-publication target mutation test was done in C1.

The full second scan is a bounded observation, not a workspace lock. Even with
this check, unrelated workspace changes after scan completion can occur, and
exact target bytes must still be rechecked immediately before publication and
each replacement. C1 does not close that later freshness interval or the
existing Windows close-before-rename race.

The C1 continuation plan was two separately reviewed private gates. **C2**
should bind the derived journal workspace identity, exact conventional journal
directory identity/path, and every target/parent chain to the pinned session at
each existing publisher validation pass; reuse one pre-encoded v1 record and
keep publication approval one-shot. Test collision/denial/approval exceptions,
second-scan scope drift, parent replacement, journal exact-byte pinning, and
no source writes before publication. **C3** should add the single public Store
operation only after C2 passes: move only the current target's restrictive
handle into the shared guarded writer at its replacement boundary, retain
other targets and all parents, and give the orchestrator a no-throw per-entry
progress record before the first possible mutation. Pre-reserve output paths
and step storage, catch every post-publication exception into conservative
partial/uncertain accounting, keep the journal, and add binary/NUL, rollback,
publication-before-stage, later-failure, ADS refusal, and legacy regressions.
This split costs an extra review/build cycle but avoids a public mutator while
session binding and post-rename exception reporting remain unproven.

Rogue independent verification: D3B-C1 post-approval scan, pinned native checks and exact preimage rereads reviewed. Serial full Debug build exit 0, CTest 17/17 (7.74s), direct live binding 9/9, legacy execution 6/6, rollback 9/9, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped; diff check 0. Existing nonfatal Qt warning; non-Windows untested. Accepted on owner continuation for private read-only subgate only. Full D3B-C remains incomplete. C2 session-bound publication gate next, C3 guarded execution/exception accounting and public opt-in integration only after independent review. Distinguish native failures from manifest mismatch; account cumulative scans and target reads in the eventual execution contract. No public mutation authority from C1.

### BF-011D3B-C2 — Private session-bound approval and journal publication gate

C2 is a private coordinator implemented inside the existing recovery-store
translation unit. It has no public Store entry point, no public prepared-record
publisher, no reusable approval token, and no target mutation path. The only
direct invocation seam is the source-private test access header. It always
reconstructs the D3A session from validated desired evidence and the reviewed
C2 preview; it does not accept D1/D2A/D2B objects as authority.

The coordinator rejects non-Windows execution, unsafe names, missing or
untrusted canonical `.bootstrapforge/journals` directories, occupied journal
names, invalid records, and incomplete live evidence before approval. It
constructs one bounded immutable request containing the native workspace and
journal-directory identities, canonical root, exact raw-manifest and C2
identities/policies, D1 batch identity, ordered changed-file paths and parent
identity chains, exact original/proposed byte views and hashes, deferred
create/unmanaged-extra counts, and separate v1 payload-integrity and full
encoded-record BLAKE3 digests. The request includes the exact applied scan,
preview, and operation limits. Callback views are non-owning and remain valid
only through the synchronous approval call; the callback receives const data.
The caller's workspace path, journal filename, and operation-limit structure are
copied into private owned values before scanning or invoking callbacks. The
filename copy is used for the approval request, collision checks, publication,
and returned path, so changing the caller's same-length string from a callback
cannot redirect the approved operation. Desired and reviewed evidence remain
caller-owned and are revalidated after approval; concurrent mutation is outside
the API contract.

Batch, each changed-file, and journal-publication approvals are mandatory,
ordered, and requested once. Missing, refused, or throwing approval stops
before journal staging. After all approvals, C1 performs the second full scan
and exact preimage checks. The coordinator then upgrades its pinned read-only
journal-directory chain to publication access and compares the exact native
identity/path chain before calling the existing no-replace publisher. This
two-handle step is deliberate: opening the directory for mutation before C1
made the scanner's read-only traversal fail on the tested Windows volume. The
publisher receives only a private session expectation and the already checked
encoded v1 bytes; it checks workspace identity, physical target IDs, every
target parent chain, and journal context on each publisher pass. It invokes a
one-shot internal bridge callback only to satisfy the legacy publisher's
required callback parameter; the three user-facing approvals have already
completed and are never repeated.

The publisher streams exact journal bytes to an exclusive same-directory
stage, flushes, renames without replacement, verifies the installed journal's
identity/path and exact bytes, then duplicates the open file handle with
read-only data/attribute rights while retaining the original restrictive
share state. The writable/deletable staging handle closes before the
coordinator reports its pin callback. The private RAII handle never leaves the
coordinator or appears in a result. The pin blocks ordinary external write and
delete opens while held; it is released as the private coordinator returns.
The test confirms that the published journal is writable again after return.

The journal coordinator does not alter any source target. Its v1 recovery
record stores the default stream's raw before/after bytes; it does not capture
alternate data streams, ACLs, timestamps, compression/sparse metadata, or other
file attributes. A future replacement gate must either preserve and verify
required metadata or conservatively refuse unsupported targets; it must not
describe this byte-only record as a complete filesystem-object backup.
Likewise, the approval and scan bind a bounded observation interval, not a
workspace lock or freshness guarantee after return. The journal remains an
unkeyed record, and directory-entry power-loss durability is not promised.

The operation reserves two full scan budgets for an update batch, and one full
scan budget for a no-op/create-only request. It checks those reservations
before the first scanner or native target read. Target reads reserve five times
the sum of changed targets' original raw sizes: D3A initial binding, C1's
post-approval exact preimage pass, and three guarded publisher preimage passes.
No-op requests reserve zero target bytes and skip approvals, C1, and journal
publication. If the initial scan/bind fails, its completed scan and target
counters remain in the summary instead of being reported as zero.

Native handle count is a conservative reservation rather than an instrumented
measurement. The scanner bound accounts for up to three retained per-entry
handle sets (directory locks, included file reads, and protected metadata file
pins), two depth-sized traversal chains, root path components, and fixed
overhead. The operation then adds pinned D3A root/target/journal chains and up
to two overlapping publisher target vectors. This is checked before the first
scan. The default and hard operation cap is 131,072 handles; callers can set a
lower cap. It bounds the current source implementation's simultaneous handles
conservatively, but it is not a runtime handle meter.

The journal budget reserves the encoded write plus exact readback. Successful
tests report actual written and read byte counts separately. Target and journal
I/O metrics advance per OS-reported transfer before failure-detail formatting,
so later exceptions cannot erase already observed partial work.
`ApprovalMetadataBytesAccounted` deterministically accounts request, target,
parent-path, and identity fields; it estimates retained metadata rather than
allocator capacity. Exact-cap and one-under tests cover target bytes, scan
bytes, journal bytes, approval metadata, and native handles. Private test-only
checkpoints now throw immediately after no-replace rename and after exact
post-rename byte verification. The first case reports a successful rename but
unconfirmed content; the second preserves confirmed journal publication while
reporting that no verified pin was returned. Both retain the journal and leave
all source targets unchanged. Legacy publisher post-read path comparison keeps
its prior case-insensitive behavior; the session-bound C2 path check is exact.

For D3B-C3, keep the next step as a single internal end-to-end Store operation:
rebuild the D3A session, run approvals and C1, publish and pin through this
gate, then perform per-target guarded replacement before releasing the same
session. Do not accept a C2 summary or prepared-record object as execution
authority. The writer must add a no-throw preallocated progress record before
any target stage, preserve the journal after publication, and account every
target stage/read/install check. Before allowing replacement, decide and
enforce the metadata contract; a bounded handle-based ADS check plus refusal
is the smaller safe option than silently promising v1 rollback of metadata it
does not store. Keep the documented Windows close-before-rename interval,
non-atomic multi-file behavior, and non-durable directory entry semantics
explicit.

Corrective verification: the final serial VS 2022 x64 Debug build exited 0;
CTest passed 17/17 in 8.08 seconds. The direct live replacement/publication
suite passed all 17 groups, including callback input mutation, preflight cap
rejection, a 96-file / 48-protected-journal handle-pressure fixture, initial
failure metrics, and exceptions immediately after rename and after byte
verification. Direct Store, legacy journal execution (6 groups), rollback (9),
codec/bridge (8), D1 preparation (7), and physical snapshot (10) executables
exited 0. The Store suite skipped only the alternate 8.3-name fixture because
this volume does not provide a short name. The Qt deploy step emitted its
existing nonfatal `VCINSTALLDIR`-unset warning. `git diff --check` and targeted
whitespace checks passed. Non-Windows was not tested. No target writes occurred;
C2 remains pending independent Rogue review. D3B-C3 is not implemented; no target stage or target
write occurs in C2.

Rogue independent verification: C2/H owned inputs and filename binding, early operation budgets, conservative scanner/session/publisher handle reservation, publisher no-throw progress and legacy path behavior reviewed. Serial full Debug build exit 0, CTest 17/17 (7.98s), direct live binding/publication 17/17, legacy execution 6/6, rollback 9/9, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped, diff check 0. Nonfatal Qt VCINSTALLDIR warning; non-Windows untested. Handle reservation is source-derived, not a runtime meter. C2/H accepted on owner continuation for private publication only. Proceed to C3 single opt-in existing-file execution with same pinned session, preflight all execution budgets, per-target progress, ADS refusal and journal retention. No public partial workflow or legacy Runtime/CLI/GUI integration.


## BF-011D3B-C3 — integrated exact existing-file execution (pending independent review)

The current implementation adds one Infrastructure entry point on
RecoveryJournalStore. It is an opt-in, synchronous operation that consumes a
validated desired manifest and reviewed Ready C2 preview, then reconstructs
the private D3A native session internally. It never accepts caller-provided
prepared batches, journals, native handles, or C3 summaries as mutation
authority. The existing C2 approval/publication coordinator and B exact-byte
guarded writer are reused, avoiding a second pathname traversal, publisher, or
replacement implementation.

The operation is update-only. It selects only existing regular-file
UpdateCandidate entries. Create candidates are counted as deferred, unmanaged
extras are informational, and no create/delete/rename or relationship
execution is inferred. A no-change or create-only manifest returns NotRequired
without approvals, publication, or target writes. It requires the already
existing canonical .bootstrapforge/journals directory and a safe .bfjournal
filename, refuses collisions, and does not create directories.

Approval is synchronous and ordered: batch, each changed file in canonical
order, then journal publication. Each callback receives a const borrowed view
for that invocation only, containing exact snapshots and hashes, operation,
workspace/root/parent/leaf identities, manifest/C2/D1 identity, policy and
limits, journal name, deferred work, and two distinct journal digests. There
are no handles or reusable approval tokens in the public API. The path,
filename, and limits are copied before invoking callbacks. The desired and
reviewed evidence remains caller-owned and must remain stable for the duration
of the call; the implementation revalidates their identities after approval.
Tests mutate external path/name/limits variables from callbacks to verify that
the approved request and later execution continue to use the values copied at
entry.

After all approvals, the operation runs C1's second complete bounded scan and
exact source-byte checks while the D3A session remains pinned. It then
publishes the exact already-checked v1 record through the private session-bound
C2 publisher, verifies and pins that journal, and continues with the same
owned session. All sources are checked again before the first target stage and
the current target is checked immediately before its rename. The implementation
transfers only the current target handle to the shared B writer, retains the
root, all ancestor chains, remaining target handles, and journal pin, then
revalidates the final target set and journal. The complete workspace is still
not locked; unrelated changes after the C1 interval are not an atomicity
guarantee.

The read/write reservation formula is derived from the current call graph.
With T original bytes, A proposed bytes, N changed entries, and E the exact
encoded journal size, target reads reserve 10*T + 3*A: the C2 initial,
post-approval and publisher preimage checks, followed by post-publication,
pre-stage, pre-rename, staged verification, installed verification and final
checks. Exact stage writes reserve A separately, so the aggregate target cap
is checked against 10*T + 4*A. Results expose read and write actuals and
reservations separately. Full scan traffic reserves two reviewed aggregate scan limits for
updates and one for a no-change result. Journal traffic reserves
E*(3*N + 4), including publication and repeated exact pinned-record checks.
The encoded record must fit 64 MiB and the combined snapshots must fit 48 MiB.
Stream metadata reserves 9*N*8192 bytes; each native stream-info query has an
8 KiB buffer. Approval metadata is accounted under 16 MiB, but this is a
deterministic estimate, not allocator telemetry. Native handles are a
conservative formula based on source-held scanner/session/publisher vectors,
not a live OS handle counter. Defaults cap target, scan, and journal traffic
at 512 MiB each, stream metadata at 384 MiB, and peak handle reservation at
131,072; callers may lower caps. One-under and exact-cap tests exercise each
reported operation reservation.

The file contract is default-stream bytes only. The operation refuses named
alternate data streams and selected unsupported attributes/types, including
encrypted, compressed, sparse, system, integrity, pinned/unpinned, reparse,
directory, device, offline, and recall-on-access/open cases. It does not
preserve or restore ACLs, owner, timestamps, ordinary attributes, or other
object metadata; this policy is visible to the approval callback. This should
remain explicit in any future user-facing approval interface. A metadata-copy
alternative would require recording and restoring exact security descriptors,
attributes, timestamps, and stream inventory in a journal format revision;
it is broader and riskier than the current byte-only contract.

Partial outcomes retain the journal and stop at the first failure. Per-target
results distinguish confirmed mutation from possible mutation and residual
stage artifacts. The Windows replacement API has a narrow close-before-rename
race and no conditional file-ID compare-and-swap. The operation is not atomic
across files, the unkeyed journal does not authenticate historical authorship,
and directory-entry power-loss durability is not guaranteed. Explicit
journal-inspect and journal-rollback remain the recovery path; no automatic
rollback occurs.

The C3 tests are isolated temporary-workspace tests. They cover multi-file
binary/NUL and valid UTF-8 replacement, approval request contents and ordering,
journal visibility before staging, inspect/explicit rollback, no-op and
deferred creation, approval denial/missing/throw, callback-time input
mutation, same-size leaf and parent changes after initial scan, post-approval
scope drift, conflicting callback writes, journal-name collision/validation,
exact and one-under caps, ADS refusal, post-publication failure, partial
later-target failure, and exceptions after rename and after installed-byte
verification. The validated JSON manifest cannot represent malformed UTF-8
desired strings; raw binary preservation is separately tested in D1 and codec
suites. This implementation is pending independent Rogue review. No
CLI/GUI/Runtime integration or creation capability is present.

Local verification: the serial VS 2022 x64 Debug build passed, all 18 CTest
targets passed, and the new C3 executable plus the live-binding, journal-store,
legacy journal execution/rollback, codec, D1, and physical-snapshot executables
each exited 0. `git diff --check` exited 0. The build emitted the existing
`std::filesystem::u8path` deprecation and Qt `VCINSTALLDIR` deployment warnings.
Verification was on Windows only; other platforms and power-loss behavior were
not tested. Independent Rogue review remains pending.

Recommended next step after review: accept or correct C3 before considering
creation. Any future create operation should be a separately typed and
approved primitive, with native absence/alias verification at the final
mutation boundary, explicit parent-directory rules, a versioned recovery
contract that can restore absence (remove only the created identity), and
its own rollback/accounting tests. Do not broaden this update-only operation
to infer creation or deletion.

### BF-011D3B-C3-H corrective review update (pending Rogue verification)

Final result facts are now independent: `JournalPinnedAndVerified` preserves
the historical publication-time pin check, while separate attempted/succeeded
fields report the final journal bracket and target observations. A final
journal check failure has a distinct `JournalFinalVerificationFailed` error;
a final target-only failure does not misreport a journal error. Stage residue
from an exception is included in both the step and aggregate result.

Input/name/path and update-count checks happen before caller-owned values are
copied or result steps allocated. A separate bounded result-metadata limit
accounts for identity buffers, step data, diagnostics, and bounded path copies.
Workspace and journal physical identities are copied exactly up to 100 KiB;
the result fails closed rather than exposing a truncated identity. Invalid and
NotRequired calls return no journal path.

Corrective verification added final journal/target failure injection at the
private test boundary, stage-residue accounting, no-I/O preflight checks,
exact-cap result metadata coverage, and a pure test of the production exact
identity-copy helper. The native long-workspace fixture could not be created
by this filesystem and was skipped; its pure identity-copy regression passed.
The corrected serial VS 2022 x64 Debug build passed; CTest passed 18/18 in
8.54 seconds; the C3 executable passed 17 groups with only the native long-path
fixture skipped; and direct live-binding, Store, legacy execution/rollback,
codec, D1 and snapshot executables all exited 0. `git diff --check` passed.
The existing `u8path` deprecation and Qt `VCINSTALLDIR` warnings remain. C3
remains pending independent Rogue verification.

Rogue independent verification: BF-011D3B-C3/H corrected publication-history versus final journal/target verification, exact bounded identity output, early input/result metadata caps and aggregate residual-stage accounting reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 18/18 (8.49s), direct C3 17 reported groups passed with native long-path subfixture skipped, pure exact long-identity helper passed; live publication 17/17, legacy execution 6/6, rollback 9/9, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped; diff check 0. Nonfatal u8path/VCINSTALLDIR warnings, non-Windows and power-loss behavior untested. BF-011D accepted on owner continuation for opt-in existing regular-file updates only, with documented default-stream, metadata, native race and non-atomic limitations. No legacy Runtime integration. The original BF-011A assessment proposed create-first D and update E; subsequent accepted architecture deliberately reversed that order because v1 journal supports existing-file exact snapshots but not prior absence. BF-011E now denotes guarded creation/recovery, starting with E1 read-only design assessment; BF-011F remains separate destructive/rename/symlink/relationship contracts. No real project target execution.

## BF-011E1 — guarded creation and recovery architecture assessment

**Status: assessment only; pending independent Rogue review.** This review
inspected the current manifest, C2/C3, snapshot, D1/D2A, D3 and legacy
execution paths. It changed documentation only. It adds no create operation,
codec, journal, recovery command, or authorization. Existing behavior remains
as implemented.

### Evidence and reuse boundary

| Existing piece | What the code establishes | E-series boundary |
| --- | --- | --- |
| Application/include/BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp:20-35,70-77 | Desired resources carry a logical ID, path, kind, optional content and raw-content hash; the validated object also owns the raw manifest hash, explicit-root/empty-intent facts, and relationships. | Reuse validation and exact desired bytes. A logical ID is not a native file identity. Keep relationships out of scope. |
| Infrastructure/include/BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp:18-54,109-129 and Infrastructure/src/Reconciliation/ReconciliationPreview.cpp:1429-1475 | C2 emits CreateCandidate when the path was not observed and explicitly labels native destination availability unverified. It can also report updates, conflicts, unchanged entries and extras. | Reuse C2 as reviewed scope, but a create candidate is not evidence of current absence or safe destination availability. Only an explicit create-only request may select create candidates; report all deferred updates/extras. |
| Infrastructure/include/BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp:52-82,119-153 | The Windows snapshot has explicit entry/path/read limits, root and per-entry physical IDs, raw file hashes, excluded-scope evidence and a physical-files-only scope. | Reuse bounded full scans and identity conventions. A scan is not atomic; creation still needs handle-relative absence checks against the pinned parent immediately before installation. |
| Infrastructure/include/BootstrapForge/Infrastructure/Generation/ExactByteReplacementPreparation.hpp and RecoveryJournalCodec.hpp:131-265 | D1 is typed for replacing an existing regular file. D2A bridges it to v1 while keeping operation and physical provenance outside the serialized record. | Reuse bounded canonicalization and raw-byte hashing patterns, not D1’s existing-file precondition as a substitute for explicit absence. |
| Infrastructure/include/BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp:19-24,54-105 and Infrastructure/src/Generation/RecoveryJournalCodec.cpp:366-455,464-500 | v1 is strict version 1 and encodes nonempty records of relative path, original bytes, proposed bytes, and their raw BLAKE3 hashes. It has 4,096-entry, 48 MiB combined-snapshot and 64 MiB encoded defaults. | Do not reinterpret this schema as creation. It has no operation discriminator, explicit absent preimage, or created-object identity. |
| Infrastructure/src/Generation/RecoveryJournalStore.cpp:1022-1192,1354-1411,2158-2305,2781-2968 | Store helpers traverse existing paths relative to verified Windows directory handles, check physical identity, create exclusive stages with FILE_CREATE, and provide no-replace rename primitives. The existing target probe expects an existing leaf. | Reuse narrowly after adding a distinct absence-aware probe and create-specific guards. Do not route creates through replacement probes or an open-or-create fallback. |
| Infrastructure/src/Generation/RecoveryJournalStore.cpp:9232-9365 | D3’s public opt-in executor rebuilds a private live session, approves and journals exact updates, and explicitly defers C2 create candidates. | Keep its update-only contract unchanged. A future create executor must be a separate operation, not a new interpretation of D3’s steps. |
| Infrastructure/src/Generation/GenerationExecutor.cpp:435-460,744-805,1276-1330 | The shared generation preview distinguishes missing directories and files; file creation is previewed only when the destination is missing. The executor has an exclusive CREATE_NEW/O_EXCL writer, but directory preparation and cleanup use path-based filesystem operations. | Reuse bounded generation inputs and no-overwrite intent as design precedent only. Its path-based parent handling and cleanup are not the pinned, journal-bound E writer. |
| Infrastructure/src/Execution/PhysicalExecutionBackend.cpp:44-108 and Engine/src/Execution/ExecutionExecutor.cpp:24-61,109-154 | The legacy execution model includes Create/Update/Delete/Move/Rename and relationship operation kinds. Its physical CreateFile recursively creates parent directories and opens an ofstream with truncation. | This path demonstrates existing functionality, not a safe E-series primitive. Do not call the legacy Runtime/backend from guarded creation: it lacks the pinned absence, no-follow, ownership journal, and no-replace install contract. |

### Why recovery journal v1 cannot represent creation

Encoding an absent original as an empty string would conflate “no directory
entry existed” with “an existing zero-byte regular file.” V1 stores bytes,
not the preimage object state. Its inspector classifies a present target by
exact equality with original/proposed bytes; its rollback treats Original and
Unchanged as no-ops and restores a Proposed file by replacing its bytes
(RecoveryJournalStore.cpp:4348-4402,4433-4438,4595-4762). It has no safe
operation to remove a created target, and a matching content hash cannot show
which process created that object. Keep v1 decoding, inspection, rollback and
update execution unchanged.

The smallest clean format boundary is a separate, strictly versioned
creation-recovery record/artifact handled by a distinct codec and explicit
inspect/recovery dispatch. A version-2 record in the same container is also
possible, but only with strict version dispatch and separate operation
semantics throughout Store; a v1 reader must continue rejecting unsupported
versions rather than treating them as edits. I recommend the separate artifact
because a creation record must encode absence and object ownership, which are
different semantics from v1 replacement snapshots. A suffix is only routing
metadata: the reader must validate a format magic/version and operation kind.
Use the existing trusted .bootstrapforge/journals directory and extend
protected-artifact inspection policy for the new exact artifact/stage names;
do not treat the name or an unkeyed BLAKE3 trailer as authentication.

### Narrow creation contract and recovery evidence

Start with **one regular file, one existing parent chain, one journaled
operation**. Require a Windows local-volume root and already-existing,
verified parent directories. Reject missing parents, directory creation,
updates mixed into the request, deletes, moves, renames, symlinks, relationships,
hard-link/reparse/short-name ambiguity, unsupported file metadata, and any
path outside the existing conservative journal profile. Extras remain
informational. The record should bind:

- An explicit operation tag such as CreateRegularFile, format version, unique
  operation ID, canonical relative path, desired logical resource ID, exact
  desired byte length/hash and bytes, exact raw manifest hash, reviewed C2
  semantic fingerprint/version, scan/preview policy, and deferred-scope counts.
- A distinct **preimage state Absent**, target kind RegularFile, and the
  verified workspace/root and complete parent-chain volume/file identities
  and canonical spelling. Absence is a precondition, not an empty byte
  snapshot.
- The creation-stage relative name and physical identity captured from the
  exclusively created stage object. The record’s payload-integrity digest and
  complete encoded-record digest remain separate fields/claims, as in the
  current v1 APIs.

The identity recorded after stage creation is the best available continuity
evidence that the installed file is the object this operation staged. It is
not a cryptographic authorship proof; physical IDs may be reused over long
periods, and v1/v2 integrity hashes are unkeyed. Retain the trusted-directory
ACL assumption, require explicit per-recovery authorization, and block on
identity or path ambiguity. Use the operation’s physical stage ID plus volume,
single-link/profile checks and expected path—not file bytes alone—to recognize
the stage or installed object. If the recorded ID cannot be verified, no
deletion is eligible.

### Ordering, authorization, and crash-window tradeoff

There is a real ordering constraint: the OS assigns a physical file identity
only after exclusive stage creation, while the creation journal needs that
identity before installation so recovery can distinguish the created object
from a later same-content replacement. Therefore a human approval made before
all filesystem effects cannot review the final encoded record digest that
contains the future stage ID. The approval contract must make this explicit.
The safest bounded interpretation is to approve the exact semantic intent
(operation, destination, verified parent chain, explicit absent precondition,
desired bytes/hash, journal location/name, policy and recovery protocol);
the executor then records its generated stage identity as progress evidence.
That field is not a user-selected operation or a claim of authorship. If
approval must cover the final encoded digest, a second approval after stage
creation is required, which means a filesystem stage exists before all
approvals. Do not claim both properties simultaneously.

For the stricter “all approvals before any effects” and “journal exists before
target staging” policy, I recommend a two-record immutable protocol:

1. Validate the desired/C2 evidence and limits; collect explicit batch,
   per-file, and journal-publication approvals bound to the semantic intent.
   Re-scan the reviewed scope; revalidate the pinned root/parent chain and
   prove the exact leaf absent with handle-relative no-follow checks, including
   case/short-name/physical alias checks.
2. Publish and verify an immutable intent record with operation ID, explicit
   Absent preimage, destination/desired bytes/hash, workspace and parent
   identities, journal location, policies and a preselected reserved stage
   name. The operation ID and intent fingerprint become the chain key.
3. Exclusively create a reserved stage in the final parent (same volume, no
   parent creation), write/flush/read back the exact desired bytes, and capture
   its physical ID. Same-parent staging supports no-replace rename and inherits
   the intended parent security context; staging in the journal directory
   could carry the wrong ACL when moved.
4. Publish a second immutable stage-bound record linked to the intent by
   operation ID and exact prior-record fingerprint. It records the stage
   physical identity and exact content evidence. Verify both records and the
   pinned native paths before a handle-relative, no-replace same-volume rename
   to the destination. Verify final path, parent chain, unchanged stage/file
   ID, and exact bytes. Retain the journal records.

The second record is generated by the already approved protocol, not a new
user-selected operation. A crash after stage creation but before the
stage-bound record leaves an intent and a reserved but unowned stage. Never
delete it by name or matching bytes; inspection reports it unverifiable for
manual handling. E1 considered in-process cleanup only through a still-pinned
stage handle after confirming its exact in-memory ID and path; that would
still require a separately authorized cleanup contract and is not required for
safe creation. E5 currently retains artifacts instead. This protocol keeps
the intent journal ahead of stage creation and the stage-identity record ahead
of destination install, at the cost of two
immutable artifacts and explicit sequence/link validation.

Alternative: stage first, then publish one record containing its ID. This is
smaller but leaves a stage with no journal if interrupted before publication,
and the publication approval can only cover the semantic intent unless an
additional post-stage prompt is allowed. A post-install-only record is not
adequate for automatic removal: interruption can leave a destination object
with no ownership evidence. An append-only phase log could avoid multiple
files, but partial-tail parsing and durable ordering add format complexity.
The two-record protocol is the better starting point if journal-before-stage
and all approvals before effects are requirements. If approval of the final
encoded digest is also mandatory, defer destructive recovery and resolve the
approval/effect ordering with the owner before coding.

After interruption, inspection may report only observed states such as
RecordedStageIdentityAtStagePath, RecordedStageIdentityAtDestination,
DestinationOccupiedByDifferentIdentity, StageAndDestinationMissing, Diverged,
or Unverifiable. These labels describe current observations, not transaction
authorship or completion. E1 treated the exact recorded stage identity as a
possible explicitly approved removal candidate, with fresh parent/path/ID
checks and a no-follow delete. E6A below supersedes that provisional design:
the current records cannot prove continuity after handle release, so no
post-release deletion is supported. A different file is blocked even if it
has identical bytes; a matching historical ID is also insufficient. Missing
both locations remains ambiguous. There is no automatic cleanup, recovery,
or inference from filename/content alone.

### Limits, tests, and staged follow-up

Use the current bounded defaults as ceilings for an initial one-file contract,
with caller limits only able to lower them:

| Work area | Existing ceiling to carry forward | E-specific reservation/report |
| --- | --- | --- |
| Validated manifest | 64 MiB raw JSON; 16,384 resources plus relationships; 4,096-byte paths; 48 MiB per file and 256 MiB aggregate desired content; depth 16; 262,144 structural events; 32 diagnostics. | Select exactly one create candidate; expose the rest of the desired scope as deferred. Do not duplicate the manifest’s retained desired bytes. |
| Full physical scan | 16,384 visited entries; depth 256; 4,096-byte paths; 48 MiB per file; 256 MiB aggregate file reads; 128 diagnostics. | Require the reviewed initial scan and post-approval scan. Reserve at most 2 × 256 MiB = 512 MiB scan reads; keep the scanner’s own entry/handle caps. |
| C2 preview | 32,768 entries; 16,384 exclusions; 4,096-byte path; 16 MiB total path text; 32 MiB retained text; 32 MiB fingerprint work; 32 diagnostics. | Rebuild from each complete scan under the identical reviewed policy. Reserve and report bounded deferred-scope/result metadata. |
| Single create target | One selected regular-file create; path ≤4,096 bytes and component ≤255 bytes under the D1 path profile. | Desired bytes ≤48 MiB. No parent creation. One operation cannot silently expand to extra entries. |
| Creation record | Each immutable phase record ≤64 MiB encoded; the intent plus stage-bound record aggregate must also have a caller cap. | Count exact record bytes written, read back, and rechecked/pinned. Use checked arithmetic for the sum of each record size × its actual verification/read count; do not borrow v1’s “original + proposed” interpretation for Absent. |
| Target data | Reuse C3’s 512 MiB aggregate target-operation byte ceiling. | For desired payload S, reserve S written to stage, S stage readback, and S installed-content readback (3S). Add any additional exact-content verification pass explicitly; do not count metadata checks as content bytes. |
| Journal / metadata / handles | Reuse C3’s 512 MiB journal-operation ceiling, 384 MiB stream-metadata ceiling, 16 MiB approval metadata, 16 MiB result metadata and 131,072 source-derived peak-handle cap. | Count actual and reserved journal bytes separately. Bound each native stream-info query to 8 KiB and account for every call. The handle cap is a source-derived upper bound, not OS telemetry. |

These are ceilings, not a claim every phase uses its full amount. Validate all
per-file, aggregate, record, metadata and handle reservations before approvals
and effects; use overflow-safe arithmetic. In particular the actual number of
journal readback and pinned verification passes must be fixed from the
implementation call graph before E5, then included in the journal budget.
Report reservations separately from actual scan, stage-write/readback,
journal-write/readback, and installed-file verification bytes. The
create-specific metadata contract should remain default-stream regular-file
bytes only unless a later record format explicitly captures/restores more;
reject unsupported streams/attributes and document inherited ACL/default
metadata behavior. Flush and verify file contents, but do not promise
directory-entry power-loss durability.

Required isolated-temp test gates include: v1 golden/round-trip compatibility;
explicit Absent versus existing empty-file encoding; deterministic canonical
identity; byte/hash/cap/corruption checks; exact absence and parent-ID checks;
case and short-name collisions; destination appears during approval; reparse,
hard-link and volume failures; stage continuity at each crash checkpoint; no
replace on a concurrently occupied target; post-install same-content/different
ID refusal; inspect-only classifications for every stage/destination state;
refusal/throw before effects; publication/install interruption, residual-stage
and partial accounting; and no changes outside isolated fixtures. Any future
destructive test requires a separately accepted continuity contract;
filesystem-specific alias tests must report skips where the volume cannot
create alternate names.

Recommended gates: E1 this assessment; E2 pure typed create-intent and
canonical identity model distinguishing Absent from empty bytes; E3
read-only native parent/absence binding; E4A separate bounded creation
record codec with v1 compatibility tests; E4B read-only stage/destination
inspection; E5 one-file guarded stage, journal publication and no-replace
install; E6 ownership/recovery decision with post-release deletion unsupported
under the current protocol. Only after those pass independent review consider
a multi-create batch. Parent-directory
creation is a later contract: topological order, recorded directory IDs, and
removal only of an exact operation-created directory that is still empty.
Never recursively remove directories. BF-011F remains the separate gate for
destructive reconciliation, rename/move, symlink, and relationship operations.

E1 performed no build because it changed documentation only. Independent
verification and owner acceptance remain pending. The recommendation is
design guidance, not execution authority or a promise of crash durability.

Rogue independent review: E1 assessment checked against v1 record fields,
C2 NotObservedInSnapshot, legacy truncating backend and Store no-replace
primitives. Documentation diff check and targeted whitespace passed; no build
needed for docs-only work. E1 accepted on owner continuation. Adopt a distinct
creation format and two immutable records (intent before target stage,
stage identity before install), with all approvals bound to exact semantic
intent and protocol, not an unknowable future stage-ID digest. Prefer
reserved .bfjournal-suffix names with distinct magic/version and strict
format dispatch so existing artifact protection is reused, subject to
E4 review. E2 pure explicit single selected regular-file CreateCandidate
with existing observed parent chain; other candidates deferred, no mixed
mutation authority. NotObserved is not native absence. E3 supplies native
absence binding. E4A codec, E4B inspection, E5 guarded single-file install.
E6 destructive recovery is separately gated: file-ID reuse and historical
ownership uncertainty require explicit analysis; no deletion based solely
on matching bytes/ID or name, no automatic rollback. If safe continuity
cannot be established, recovery remains inspection/manual handling only.

### BF-011E2 — pure single-file creation intent

**Implementation complete; pending independent Rogue review and owner
acceptance.** `ExactFileCreationIntentPreparer::Prepare` consumes the
validator-owned desired result and immutable Ready C2 preview, then selects
one exact-path regular-file `CreateCandidate`. The returned move-only
`PreparedExactFileCreationIntent` binds `Absent` as the semantic preimage and
`NotObservedInSnapshot` as the C2 observation. It explicitly reports that
native absence is unverified and that the object is not execution authority.
It owns only the selected desired bytes and bounded path/root/parent metadata;
it does no filesystem I/O, publication, encoding, approval, or mutation.

The canonical BLAKE3 identity uses a domain and protocol version plus desired
raw-manifest hash, C2 semantic fingerprint/version, root identity, scan and
preview policies/limits, intent limits, exact selected path/logical ID/kind,
absence and observation enums, desired byte size/hash, the ordered observed
parent path/physical-ID chain, and counts for deferred creates, updates,
unchanged entries, and unmanaged extras. C2's semantic fingerprint binds the
rest of the reviewed scope; the intent does not duplicate every preview row.
The identity intentionally excludes a future journal name, operation nonce,
stage name, and filesystem-assigned stage ID. A later E5 approval envelope
must bind the chosen journal/stage protocol and operation locator separately;
the stable intent identity is not that approval envelope.

The bounded profile is at most 32,768 C2 entries, path 4,096 bytes, component
255 bytes, logical ID 256 bytes, 256 parent directories, selected file bytes
48 MiB, copied metadata 24 MiB, and streamed canonical identity work 32 MiB.
Callers may lower these caps. Proposed output bytes use the intent's file cap;
they are not constrained by the physical scanner's `MaxFileBytes`, which
limits files that were actually read from disk. The scanner and preview
policies and all their applied limits remain bound into the identity. The
validated-manifest evidence retains the exact caller-applied validation
limits and versioned policy tag, and E2 binds them too, including manifest
bytes, resource/path/content, nesting, structural-event and diagnostic caps.

Path validation reuses the private D1 path profile: conservative printable
ASCII names, no traversal, reserved metadata/recovery components, device
names, trailing dot/space, or tilde/8.3-prone syntax. The selected desired
resource and C2 create candidate must agree exactly, including case and raw
content hash. Every parent prefix must be an unchanged C2 directory with a
valid same-volume physical ID, exact spelling, and no repeated physical ID;
an implicit desired parent is acceptable only when C2 observed it as a
directory. Other create/update candidates are counted as deferred and extras
remain informational. Empty desired intent, missing parents, relationships,
symbolic links, conflicts, raw-provenance mismatch, moved-from evidence, and
unsupported C2 states cannot produce a Ready intent. A syntactically safe
path does not prove native case, hard-link, short-name, or other alias
absence.

The implementation also corrected an upstream validated-manifest defect
found by the first test run: the validator evaluated `resources.empty()` in
the same constructor call that moved the resource vectors, so a non-empty
manifest could be marked explicit-empty on the active compiler. It now
computes that flag before moving the vectors, and the manifest tests assert
the invariant. This is a narrow C1 evidence-correctness fix needed for any
non-empty E2 input.

#### E2 design critique and E3–E6 boundary

The one-path pure intent is the smallest useful E2 gate. A more ambitious
input taking caller-supplied physical snapshots or D1 batches would blur
observed C2 evidence with operation preparation; E2 instead accepts only the
immutable desired/preview values and remains incapable of claiming native
freshness. A single selected create also avoids combining different absence
and recovery semantics in one intent. The cost is that repeated single-file
approvals do not yet define an atomic batch, and no native alias check exists.

Do not adapt journal v1 by encoding an empty original byte string. V1 means
“replace these existing-file bytes”; empty bytes are also a valid existing
file, and its rollback restores bytes rather than removing a created object.
E4 should use distinct magic/operation/version dispatch and strict bounded
decoding, retaining v1 decode/inspect/rollback unchanged. An immutable
intent record before stage creation and a second stage-ID record before
no-replace installation can bind the filesystem-assigned identity, but a
crash between stage creation and second-record publication can leave an
orphan stage. That state must remain inspectable/manual; never clean it by
matching its name or content.

E3 should be a read-only native binding boundary over the C2-reviewed parent
chain. Reopen and verify the workspace and each exact parent identity from
verified directory handles, then perform handle-relative `FILE_OPEN` for the
leaf without create/open-if semantics. Treat only a confirmed leaf
`STATUS_OBJECT_NAME_NOT_FOUND` under already verified parents as a missing
long-name observation; `STATUS_OBJECT_PATH_NOT_FOUND`, access errors,
reparse/alias evidence, or identity changes are blocked/unverifiable. Because
ordinary path absence does not rule out Windows case-fold or 8.3 aliases,
inspect the pinned parent directory's bounded long/short-name entries and
fail closed when alias metadata cannot be verified. The exact native check
is still an observation, not a lock; E5 must repeat it after approvals and
install only by a same-parent no-replace rename of a verified stage.

E4A should serialize Absent explicitly with desired bytes/hash and bind the
reviewed root, parent chain, manifest/C2/policy provenance, operation kind,
and preceding intent identity. E4B should classify recorded intent/stage and
destination observations without assigning authorship or removal authority.
E5 alone should join approvals, native absence, staged identity, immutable
records and no-replace installation. E6 remains unapproved: file-ID reuse,
process interruption between records, and the unkeyed journal mean that a
matching name/content is not historical ownership. If the platform cannot
prove continuity to the exact recorded object after restart, E6 should stay
inspection/manual-only rather than deleting a possibly unrelated file.

E2 uses synthetic snapshots only to exercise the pure C2-to-intent contract;
they are not native observation tests. The final serial VS 2022 x64 Debug
build exited 0, the complete CTest suite passed 19/19 in 8.65 seconds, and
the directly run E2 plus affected C1/C2/C3/D1/codec/live-binding/execution/
store/rollback executables exited 0. The filesystem lacked 8.3 short names,
so that existing Store alias fixture skipped; E2 did not attempt native alias
verification. The build emitted non-fatal vendored nlohmann unreachable-code
and Qt `VCINSTALLDIR` warnings. E2 remains pending independent Rogue review.

#### BF-011E2-H corrective follow-up

The narrow exception-safety correction encloses all pure preparation work,
including desired-byte hashing and final owned-intent construction, in one
exception boundary. Allocation and unexpected exceptions return
`AllocationFailure`; no partial Ready intent escapes. Bounded parent-path
scratch data uses fixed arrays. `MaxMetadataBytes` and `MetadataBytes` count
retained metadata text bytes only, not allocator/container overhead or actual
peak allocation. Exact existing preview paths that are not create candidates
now report `SelectedPreviewEntryNotCreateCandidate`; case-only spelling
mismatches retain their distinct error. Tests cover existing empty and
non-empty destinations. Allocation fault injection was not introduced; the
exception boundary was source-reviewed. The serial Debug build exited 0,
CTest passed 19/19, direct E2/C1/C2/C3/D1 and affected journal suites exited
0, and `git diff --check` exited 0. The build emitted a non-fatal Qt
`VCINSTALLDIR` warning. E2-H is pending independent Rogue review; E3 was not
implemented.

Rogue independent verification: E2/H pure intent, canonical identity, C1 explicit-empty fix and applied policy, function-wide exception boundary, fixed parent scratch arrays and exact existing-leaf diagnostics reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 19/19 (8.51s), direct E2 8/8, C1/C2/live C3/D1/codec/live binding/integrated execution/Store/legacy execution/rollback all exit 0, diff check and targeted E2 whitespace 0. Native long-path and DOS 8.3 fixtures skipped; nonfatal Qt VCINSTALLDIR warning. Forced allocation failure not injected; source-reviewed only. Non-Windows untested. E2/H accepted on owner continuation for pure intent only. E3 next: reconstruct intent from validated desired and actual fresh scoped scan/C2, pin root and exact observed parent chain, bounded native read-only leaf absence and alias/collision checks, report interval observation only; no creation, publication or reusable execution authority. Retain two-record protocol and separately gated destructive recovery.

#### BF-011E3 — live, read-only native absence observation

The public `LiveExactFileCreationIntentPreparer` accepts only validated
desired evidence and a reviewed ready C2 preview. It reconstructs the pure E2
intent, performs a full `ScanDetailed` with the reviewed limits, rebuilds C2,
and requires the raw manifest hash, root version/canonical path/physical ID,
scan and preview policies/limits, semantic C2 fingerprint and selected E2
intent identity to match. It does not accept a caller-supplied physical scan
or E2 object as live authority. The selected operation remains exactly one
regular-file create candidate under already observed parent directories;
there is no implicit parent creation and other creates/updates remain
deferred.

On Windows, the implementation reopens the root and each parent from the
verified root handle, without following reparse points, and checks exact path
spelling, same-volume physical identity and correspondence to the fresh C2/E2
parent chain. It enumerates the immediate parent using a fixed 64 KiB native
buffer and bounded `FILE_ID_BOTH_DIR_INFO` records. It compares the selected
ASCII leaf against both long and short names with Windows ordinal
case-insensitive comparison, hashes the ordered observation evidence, and
requires two complete matching listings. Between them it opens the leaf
relative to the pinned parent with `FILE_OPEN` and no-follow options. Only
exact `STATUS_OBJECT_NAME_NOT_FOUND` is absence; path-not-found, any existing
object, reparse/type conflict, access or sharing failure and unrecognized
native statuses are not absence. A final parent-chain check and absence probe
are required before returning `Ready`.

The result is move-only and invalidates its source on move. It owns the
reconstructed bounded E2 intent, metrics and separate reviewed/observed
identity summaries (root identity, raw manifest hash, C2 semantic fingerprint
and E2 intent identity), not native handles; every handle is released before
return. Root identity text is capped and the result accounts its retained and
reserved bytes. `Ready`, `RootMatched`,
`FreshPreviewMatched`, `ParentChainVerified` and `LeafAbsentAtFinalProbe`
describe completed observations during this call. They do not establish
authorization, object authorship, an atomic whole-workspace snapshot, or
freshness after return. This is the right narrow boundary before a future
creation protocol: it verifies current scope and one native destination
without smuggling an operation into the executor. A native pin is not a
directory namespace lock. In particular, holding a directory handle does
not guarantee that another process cannot create a child. The test therefore
accepts either a denied competing creation or, if the filesystem permits it,
requires the new entry to be detected and the result to be non-ready. This
volume permitted the competing create; the second directory listing detected
it and E3 returned non-ready. The final list/probe still cannot prevent an
entry from appearing after the final
check. E5 must perform its own approval-time scan and use a same-parent
atomic no-replace installation; it cannot rely on E3's returned absence.

The default E3 directory listing budget is two passes of at most 16,384
entries, 64 MiB of validated record spans, and 1,024 native query calls each.
The 64 KiB output buffer is cleared before every call. Query-call and buffer
capacity/clear reservations are reported separately; they cap buffer work at
64 MiB per pass and 128 MiB across both passes. `GetFileInformationByHandleEx`
does not report bytes returned, so `DirectoryEnumerationBytes` counts parsed
record spans (including inter-record padding, and the final record through
its filename), not OS transfer bytes. `DirectoryQueryBufferBytesProvided`
counts buffer capacity passed to the API, not bytes written by it. Reaching the
query-call cap before the terminal no-more-files response makes the listing
incomplete. The reviewed scan aggregate cap is also reported as a reservation,
while scanner metrics report actual reads. A source-derived handle reservation uses the reviewed
entry/depth caps, root path components, pinned parents and reopen operations;
it is conservative accounting, not a runtime handle meter. Diagnostics and
retained diagnostic path bytes have independent caps. The full scan's own
metadata/allocation bounds remain those of the scanner and C2 builder.
Identity summaries are separate for the reviewed and fresh views and include
root identity, raw manifest hash, semantic C2 fingerprint and E2 intent
identity. Root identity text has a 128 KiB per-summary hard cap; the default
256 KiB total cap reserves both summaries before scanning. The opened
canonical root identity must fit its input-derived reservation before it is
retained; if normalization or alias expansion exceeds that bound, E3 returns
Incomplete. Retained-byte metrics count identity text only, not fixed hash
storage or allocator overhead.

The selected destination uses the existing conservative ASCII path profile
and rejects tilde/8.3-prone spelling. Native parent enumeration checks
reported short names, but the current volume did not provide a DOS 8.3 alias
fixture; arbitrary aliases and post-return changes are not ruled out. Native
long-path behavior was also not demonstrated. The platform-specific path is
Windows-only; other platforms return `Unsupported`. No leaf bytes are read
outside the ordinary full scan, and E3 never stages, creates, publishes a
journal, approves, removes, or mutates anything.

The focused isolated suite passes 17/17 and covers root/nested parent chains,
root and nested leaf names with interior spaces, case-fold collision for a
spaced name, malformed/truncated/misaligned synthetic native records,
zero-length names, invalid short-name lengths, comparison failures,
multi-page exact/one-under query-cap behavior, and
replacement parent between scan and pinning, a leaf appearing after scan,
case-fold and directory collisions, final leaf and replaced-parent symlinks
rejected without following their targets, a missing parent, the
competing-creation boundary, handle release, caller-input mutation, changed
root/workspace scope, exact and one-below directory budgets, too-small scan
budget and existing empty/non-empty leaves. A private fixture seam can act
only at real scan/binding boundaries; it cannot supply forged scan or native
identity evidence. Caller root/selected-path/limit values are copied or
snapshotted before those hook boundaries, so later caller-owned mutations do
not retarget verification. E2 allocation failures now map to E3 `Incomplete`
with `AllocationFailure`; no forced allocator failure was injected. Non-
Windows runtime behavior remains untested. E3 is pending independent Rogue
review and owner acceptance; E4 codec/inspection and E5 guarded installation
are not implemented.

Local verification: serial VS 2022 x64 Debug build exited 0; CTest passed
20/20 in 9.40 seconds; direct E3 passed 17/17, with direct E2, C1, C2, C3,
snapshot, D1, codec, Store, live-binding, journal execution, inspection and
rollback executables all exiting 0. The E3 symlink fixture ran successfully.
The volume has no alternate short names, so the existing DOS 8.3 fixtures
skipped. The existing >1024-character execution fixture also skipped because
the filesystem rejected its workspace path; E3 long-path and non-Windows
runtime behavior remain untested. Deterministic ACL access-denied injection
was not added; native open/enumeration failures fail closed but that error
branch lacks a dedicated fixture. Build warning: Qt deployment reported
`VCINSTALLDIR` unset, but the build completed. `git diff --check` and targeted
whitespace checks passed. E3 remains pending independent Rogue review and
owner acceptance.

Rogue independent verification: E3/H root/parent binding, FILE_OPEN absence, bounded native listing/parser, space-name compatibility, comparison failures, record versus buffer accounting, root identity reservation and E2 allocation status mapping reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 20/20 (10.65s), direct E3 17/17, E2 8/8 and C1/C2/live C3/snapshot/D1/codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0. Diff and targeted E3 whitespace checks passed. Native long-path and DOS 8.3 fixtures skipped; deterministic access denial/allocation failure and non-Windows untested. Nonfatal Qt VCINSTALLDIR warning. E3/H accepted on owner continuation for read-only interval observation only. E4A next: distinct bounded pure two-record creation codec with strict v1 separation, intent before stage and stage-bound evidence before no-replace install. E4B inspection remains read-only; E5 must rebuild and retain a private live session and repeat full scan/native checks after approvals. E6 destructive recovery not authorized by matching content or historical file ID alone.

## BF-011E4A — pure creation recovery codec (implementation pending independent review)

### Scope and design critique

`Infrastructure::Generation::CreationRecoveryCodec` is a pure serialization
boundary. It accepts an already prepared E2 intent plus an explicit operation
ID and caller-claimed journal-directory physical ID for phase 1. Phase 2 takes
the immutable phase-1 record and a caller-claimed stage ID/size/hash. It does
not open paths, publish records, stage or install files, inspect live objects,
remove files, or authorize anything. `ValidatedCreationRecoveryPair` proves
only that two bounded immutable byte records are internally consistent and
linked; it deliberately reports no execution authority.

The separate magic/version is necessary. A v1 replacement entry always has
an original byte string and original hash; encoding an absent create target as
empty original bytes would make “missing” indistinguishable from an existing
empty file and could mislead later recovery. The v1 codec and readers are
unchanged. Two immutable records are the smaller reviewable design for the
required ordering: persist intent before creating the stage, then persist the
stage identity before no-replace installation. An append-only multi-frame
record could reduce artifact count, but would add write/flush/torn-tail
semantics and a new decoder recovery contract; a single rewritten record
would weaken immutability and add replacement failure states.

The design intentionally uses an explicit 64-bit caller-supplied operation
ID, not a codec-generated nonce. That keeps encoding deterministic and pure,
but it is not a uniqueness or unpredictability guarantee. The future writer
must reject collisions through exclusive no-replace publication and may let
the caller choose another ID. Using a random 128-bit nonce could lower
accidental collision probability, but its generation belongs in a future
orchestrator, and still would not authenticate a record. Names and content
hashes must never be treated as authorship evidence.

### Canonical format version 1

Both phases use a 24-byte header: eight magic bytes `BFCREA\r\n`, little-endian
`u32` version 1, `u8` phase (1 Intent, 2 Stage), zero `u8` flags, zero `u16`
reserved field, then little-endian `u64` payload byte length. Integer fields
are little-endian. Strings and variable byte arrays are length-prefixed by
`u64`. Hashes are fixed raw 32-byte BLAKE3 values, not hexadecimal strings.
The trailing 32 bytes are BLAKE3 over the payload only. The separately
computed full encoded BLAKE3 covers header, payload and payload-integrity
trailer. Exact consumption and canonical re-encoding are required.

Intent payload field order is: operation ID; explicit operation kind
`CreateRegularFile`; workspace identity candidate; root identity version,
canonical path and physical ID; conventional journal-directory canonical
path and claimed physical ID; intent-record name, stage-record name and
preselected stage leaf; desired manifest version and root/empty flags; raw
manifest hash; desired validation policy version and all applied desired
validation limits; C2 semantic fingerprint and E2 semantic intent identity;
C2 fingerprint and scan policy versions; applied physical-scan, C2-preview
and E2-intent limits; exact selected relative path and logical ID; file kind,
required `Absent` preimage and `NotObservedInSnapshot` observation tags;
desired size/hash/exact raw bytes; ordered parent path/physical-ID/kind list;
and five deferred-scope counts. E2's semantic identity is recomputed by a
shared private canonical writer from these decoded fields, preserving the
E2 domain and field order. A missing explicit logical root remains valid when
E2 allowed the implicit logical root; the native workspace root is separately
bound by its physical/canonical identity fields.

Stage payload field order is: operation ID and kind; full encoded phase-1
fingerprint; workspace/root/journal-directory identity fields; both journal
record names and reserved stage leaf; destination relative path; E2 intent
identity; desired size/hash; claimed stage physical ID; observed stage size
and hash. It does not duplicate desired content. Pair validation compares
all shared context, operation ID, exact phase-1 full digest, E2 identity,
path, size and hash, and requires the stage ID to be same-volume and distinct
from the root, journal directory and every retained parent ID.

Names are derived from the explicit decimal operation ID: `create-intent-
<id>.bfjournal`, `create-stage-<id>.bfjournal`, and
`.bf-journal-stage-<id>-0.tmp`. The journal directory is derived exactly as
`<reviewed root>\\.bootstrapforge\\journals`; the supplied directory ID is
only a bounded same-volume claim. Artifact names are not format dispatch;
magic/version/phase determine decoding. A future native API still must verify
physical identities, exact path spelling and no-reparse containment itself.

### Bounds, validation, and limits

Hard maxima are 64 MiB per encoded record, 48 MiB exact desired bytes, 128 MiB
for the two encoded records combined, 1 MiB for retained metadata text, 4,096
path bytes, 255 bytes per component, and 256 parent directories. All can be
lowered. The pair cap measures the sum of encoded phase records. Metadata
counts text field bytes, not allocator/container overhead. Writer sizing is
measured before the one owned encoded-vector allocation; decode first bounds
the caller's span and parses string/byte views without copying, then retains
one exact encoded record copy. Pair validation re-parses private immutable
records without duplicating their payload buffers. Allocation exceptions are
caught across public operations and return `AllocationFailure`.

Validation rejects unknown magic/version/phase/flags, invalid enums, malformed
or oversized lengths, truncation/trailing bytes, malformed root/relative
paths, reserved or alias-prone destination components, duplicate parent
physical IDs, wrong volume, inconsistent parent prefixes, unsafe derived
locators, mismatched content hashes, an E2 semantic identity mismatch, and
corrupt payload integrity. Refreshing the unkeyed payload digest does not
make altered E2-bound fields valid. A phase-2 record can decode standalone
but remains unpaired until the exact phase-1 encoding is supplied to the pair
validator.

### Trust boundary and future sequence

The workspace identity, C2 evidence, parent IDs, journal-directory ID and
stage ID are not natively verified by this pure API. Phase 1 represents the
desired absence as a typed precondition and carries E2's
`NotObservedInSnapshot` observation; neither is proof of native absence.
Phase 2's stage identity/content are caller claims. The unkeyed hashes detect
accidental corruption but do not authenticate the writer, prove approval,
prove authorship, or establish restart continuity. A recycled file ID or
matching content is not deletion authority.

The two-publication order has a real gap: after phase 1 is durable and an
exclusive stage is created, a crash before phase 2 leaves a stage whose ID is
not persisted. Inspection must report an unpaired/uncertain stage; it cannot
remove it based on the predictable name or matching hash. A later live writer
must derive identities from verified handles, bind approval to phase-1
semantic intent and exact selected artifact names, publish the stage-bound
record with no replacement, verify it, then use a no-replace install. The
stage ID is unknowable at initial approval and must be recorded as subsequent
observation, not retroactively represented as approval. Directory-entry
power-loss durability and multi-file atomicity are not claimed. E4B remains
read-only; E5 installation and any E6 cleanup/removal policy require separate
review.

### Local implementation checks

The new synthetic E2 fixture suite has six groups for deterministic golden
intent/stage byte lengths and full fingerprints, exact binary NUL and empty
content, round-trip and pair linkage, wrong operation/volume/parent/size/hash,
strict phase/version/flags/integrity/trailing handling, semantic tampering
with a refreshed payload digest, move invalidation, raw-manifest formatting
provenance, v1 cross-format rejection, and exact/one-under path/metadata/
parent/desired/record/pair limits. These fixtures are pure DTO evidence and
do not claim native filesystem validation or create temporary files. The
existing v1 codec suite is the compatibility regression gate. Allocation
failure injection, maximum-size payload fixtures, and non-Windows compilation
remain for review; these are not reported as tested here.

BF-011E4A implementation is pending independent Rogue verification. No
E4B, E5 or E6 implementation is included.

### BF-011E4A-H — pure codec consistency corrections

The narrow follow-up keeps the E4A v1 wire bytes and both established golden
fingerprints unchanged. Each standalone decoder now checks both its individual
`MaxRecordBytes` and `MaxPairBytes` before hashing or retaining a record. A
standalone intent or stage record is still only unpaired evidence; the 128 MiB
default pair cap is also applied to the sum by preparation and pair validation.
The stage path determines its required parent count, and validation rejects a
stage whose claimed journal-directory ID aliases the root ID. `ParentLimitExceeded`
is returned for the corresponding bounded path/parent rejection. Verification
limit failures now retain their specific record/pair-limit error through stage
preparation and pair validation.

Intent validation now checks the five deferred preview categories exactly
account for all preview entries except the selected create, requires at least
one selected preview entry, and requires enough unchanged directory entries
for the recorded parent chain. It also checks the leading-slash desired path
length against the recorded C1 desired-manifest policy. This is a structural
consistency check over the fields in the record, not reconstruction or
revalidation of the full manifest.

The E2 `MaxMetadataBytes` check now matches E2's `MeasureMetadata`: root
version/path/physical ID, selected relative path and logical ID, C2 and desired
policy versions, scan policy version, and parent path/ID text. The codec's own
`MaxMetadataBytes` independently caps all retained codec text, including the
workspace and journal locators, directory ID and artifact names. Both caps
count string bytes, not allocator overhead. The canonical E2 identity inputs
and serialization are unchanged. These retained-text lengths are checked
before constructing temporary owning root and derived-path strings. Journal
path derivation now follows the
store's join rule: it adds a separator only when the root does not already end
in one, including a pure drive-root fixture.

Regressions cover exact and one-under individual pair caps for both decoders,
exact combined pair boundaries for stage preparation and pair validation,
propagated record-limit errors, deferred-count corruption with both the
payload trailer and E2 semantic identity recomputed, desired-path-policy
corruption with both identities recomputed, stage root/journal ID aliasing,
path-derived stage parent caps, independent exact E2/codec metadata caps, and
drive-root separator derivation. Existing non-root golden bytes remain stable.

For a later E4B reader, do not add a second parser or expose an unconstrained
view whose spans can outlive or change with caller-owned encoded storage. The
smallest safe extension is a codec-owned validated visitor or bounded summary
projection built from the same internal `IntentView`/`StageView` after full
framing, integrity, semantic and pair checks. A synchronous visitor can avoid
copying desired content; a by-value summary can expose only bounded paths,
IDs, sizes and hashes while withholding snapshots. E4B remains read-only and
must not treat either form as authority.

BF-011E4A-H implementation is pending independent Rogue verification and
owner acceptance. The existing test suite still does not inject allocation
failure or exercise maximum-size payloads; non-Windows behavior remains
untested. E4B, E5 and E6 are not included.

Rogue independent verification: E4A/H pure creation codec, individual and combined pair budgets, exact deferred counters, independent E2 and codec metadata caps, stage identity/path constraints and drive-root path joining reviewed. Serial VS2022 x64 Debug build exit 0, CTest 21/21 (9.48s), direct creation codec 6/6, E3 17/17, E2 8/8 and C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0; diff and targeted whitespace passed. Native long path and DOS 8.3 fixtures skipped; forced allocation, maximum payload, non-Windows untested; nonfatal Qt VCINSTALLDIR warning. E4A/H accepted on owner continuation as pure codec evidence only. E4B next: explicit operation-ID read-only native inspection of both conventional records and stage/destination, checked pair and exact live root/parent/journal bindings, independently bounded observations, no ownership or deletion authority. Reuse codec checked internal projection, no duplicate parser. E5 remains separate publication/install; E6 historical ownership review not destructive authorization.

### BF-011E4B1 — private checked projection foundation (pending independent review)

The native creation-recovery inspector crosses two boundaries: it must decode
untrusted two-phase records without duplicating the E4A parser, then bind those
claims to pinned Windows records, directories, parent chains and destination /
stage observations. I split the work at the codec boundary rather than expose a
partial Store result that could be mistaken for a completed inspection.

`CreationRecoveryCodecInternal.hpp` is private to the Infrastructure source
tree. Its checked projection functions run the existing strict format,
integrity, semantic identity and path/limit validators, then return bounded
metadata claims while omitting the desired snapshot bytes. The same internal
module validates encoded intent/stage pairs without constructing duplicate
record objects and compares candidate bytes directly against the validated
intent payload. The projection is not a native observation or authority; its
strings are copied from unkeyed record bytes. The shared locator helper
derives the fixed journal directory, phase filenames and stage leaf from the
root string and operation ID only; it performs no filesystem access and a
derived name proves no ownership.

Design review: a full-workspace C2 rescan is not needed to classify one
historical operation and could make recovery inspection depend on unrelated
workspace drift. The Store inspector should instead load only the two exact
derived record names, validate their pair and live root/journal/parent
identities, then inspect only the intent's exact destination and reserved
stage leaf when a valid intent is bound to the supplied root. A stage-only,
corrupt, mismatched or wrong-workspace record must never supply a target path
to native traversal. Absence of the conventional journal directory is its
own unavailable observation, not proof that no operation occurred. Matching
bytes or a historical file ID still cannot establish authorship, continuity,
ownership or deletion authority.

The next gate, E4B2, remains required for the requested public opt-in Store
inspection API, native pinned observations, bounded read/entry/query/handle
budgets, pair/object classifications and final rechecks. It must keep
payload-integrity and full-record hashes separate, refuse aliases/reparse
points/unsupported streams, report observations as non-atomic and release all
handles before return. No public E4B inspection result, filesystem probing or
mutation was added in E4B1. E5 publication/install and E6 recovery/removal
remain separate.

The private projection suite has seven direct groups including exact binary
comparison, locator agreement, pair-link validation, tamper rejection and
bounded candidate hashing. Verification used the existing serial VS 2022 x64
Debug build command `cmake --build out/build/vs2022-debug --config Debug --parallel 1`,
which exited 0. CTest passed 21/21 in 9.69 seconds. Direct runs exited 0 for the
creation codec, E2, E3, C1/C2/C3, physical snapshot, D1, v1 codec, Store,
live binding, integrated update execution, legacy execution, v1 inspection
and rollback targets. `git diff --check` and targeted trailing-whitespace and
final-newline checks passed. The build emitted the existing nonfatal Qt warning that
`VCINSTALLDIR` is unset. The pre-existing short-name and long-path subfixtures
reported their supported skips; no E4B native behavior was tested. E4B1 is
pending independent Rogue review; E4B2 and overall E4B are incomplete.

### BF-011E4B2 — native read-only creation recovery inspection

E4B2 adds `RecoveryJournalStore::InspectCreationRecovery(workspaceRoot,
operationId, limits)`. The operation accepts no caller-selected journal or
target path. On Windows it opens the caller's local fixed-volume workspace as
a verified root, then derives only the conventional
`.bootstrapforge/journals/create-intent-<id>.bfjournal`,
`create-stage-<id>.bfjournal`, and `.bf-journal-stage-<id>-0.tmp` locators.
It neither creates directories nor writes, renames, removes, or discovers
other records. Every `uint64_t` operation ID, including zero, is valid and
has a deterministic locator. Non-Windows builds return `UnsupportedPlatform`.

The Store uses no-follow native opens and bounded directory enumeration to
verify the root, conventional metadata/journal directories, same-volume
identity, exact spelling, aliases, and each record's regular-file/single-link
and default-stream profile. It reads the two derived record names separately
and validates their creation-format phase and pair using the E4B1 codec
projection; it does not duplicate the large desired-byte payload into the
projection or public result. A stage-only record remains unpaired and never
causes traversal to its claimed destination. A corrupt, cross-format, wrong
workspace, wrong journal, or inconsistent pair blocks before either object
path is followed. Only a valid root-bound intent can cause the Store to
observe the exact destination and same-parent reserved stage leaf. Each
recorded parent prefix must match the live path spelling and physical ID.
Reparse points, aliases, hard links, unsupported attributes or named streams,
type conflicts, unreadable objects, and budget exhaustion fail closed. Where
object size matches the intent, comparison uses exact raw bytes and BLAKE3;
size mismatches are reported without reading the object contents.

The typed summary distinguishes record `NotObserved/Absent/Valid/Invalid/`
`Unverifiable` states and object `NotObserved/Absent/content-match/different-`
`identity/different-bytes/identity-but-different-bytes/Unverifiable` states.
Conclusions include no record evidence, unpaired stage, intent-only state,
paired stage or destination observations, both-absent ambiguity, both-present
conflict, and mismatch. `Complete` means the bounded observation finished;
`Incomplete`, `Blocked`, and `UnsupportedPlatform` do not imply absence. A
valid intent with neither object present means only that neither object was
observed in this interval. Matching bytes or the claimed historical file ID
does not prove authorship, continuity, ownership, commit, or rollback. The
result exposes no snapshot contents; record/object locators are workspace-
relative, and workspace identity is exposed as a digest rather than its
absolute-path-bearing text.

Default operation bounds are: 64 MiB per encoded record, 48 MiB desired or
per object, 128 MiB for the two encoded phases, 256 MiB aggregate record reads
(initial plus final), 192 MiB aggregate object reads (initial plus final),
16,384 parsed directory entries, 64 MiB parsed directory-record spans, 4,096
directory queries, 256 MiB supplied directory-buffer capacity, 1,024
reserved native handles, 2 MiB retained metadata text, 64 KiB aggregate
stream-information query capacity (eight 8 KiB calls), 4 KiB diagnostics, and
1 GiB of input spans to codec validation. The stream-query reservation is
independent of retained text bytes. Limits are caller-lowerable; caps are
checked before each corresponding read or query. Record and object reads use
the exact size captured before aggregate reservation, so a later size increase
cannot make a helper allocate or read to the broader per-file cap. Metrics
distinguish actual record/object bytes consumed (including partial reads),
conservative read reservations, retained-text reservations, stream-query
reservations/observations, codec input consumed/reserved, parsed directory
spans, query count and supplied capacity. Win32's directory-information query
does not report an exact returned byte count, so the API does not label buffer
capacity as returned bytes. Handle reservation is a conservative source-
derived bound, not a live handle counter. Retained metadata limits count
bounded text, not allocator overhead.

E4B1's `noexcept` pair and exact-byte comparison helpers catch allocation
exceptions across validation and output projection, clear partial claims and
hashes, and return `AllocationFailure`. Locator derivation now validates a
lexically canonical Windows root string inside its exception boundary; native
callers must still derive it from a verified root handle. Deterministic
allocator-failure injection was not added; this path was source-reviewed and
ordinary malformed/oversized cases are tested.

The observation retains verified handles only until this call returns. It is
not an atomic workspace snapshot, freshness lock, or permission to act later;
directory contents can change after the final check and after handles close.
Windows does not provide a single transaction across records and objects
here. The creation-format records are unkeyed, unauthenticated evidence; file-ID
reuse and crash windows remain ambiguous. There is no cleanup, installation,
rollback, or deletion authority in E4B2. E5 remains a separately reviewed
publication/install protocol; E6 destructive recovery remains unapproved.

Focused isolated tests cover no records, missing conventional directory,
intent-only and stage-only states, valid paired staging/install observations,
both-absent and both-present cases, unpaired matching content, arbitrary
binary target bytes, same-identity changed bytes, replaced parent identity,
hard-link/reparse/ADS refusal, cross-workspace and v1-format separation,
tampering, zero operation ID, divergent different-size and same-size unpaired
stage leaves, and exact/cap-minus-one record, object, codec, directory-query,
retained-text and stream-query budgets. A root-level fixture with the parent
limit set to zero exercises the small initial directory-evidence capacity;
final listings are charged without appending to or invalidating that evidence
vector. Private real-boundary hooks verify that a competing absent leaf or
record appearance blocks final verification and that pinned record handles
refuse writable opens and are released on return. Tests assert the inspector
itself does not mutate the fixture. Deterministic access-denied, DOS 8.3
alias, long-path, forced allocation, maximum-payload and non-Windows execution
were not available in this run. E4B1's exception boundaries were independently
verified and accepted; E4B2-H remains pending independent Rogue review and
owner acceptance.

### BF-011E4B2-H — native inspector corrective hardening

Final directory-listing verification uses the bounded enumerator in
non-retaining mode. It still charges queries, parsed entries and record spans,
and compares final listing digests and requested-name results to the stable
initial `DirectoryEvidence`; it neither appends duplicate evidence nor charges
component text a second time. This prevents iterator and reference invalidation
during range iteration.

Intent-only observations classify an absent destination plus a divergent
stage leaf as `ObjectOrRecordMismatch`; `BothObjectsPresentConflict` is used
only when both objects were observed present. Zero is accepted consistently
as a valid `uint64_t` operation ID by the inspector and deterministic codec
locators.

Record and object reads are capped at their previously observed size, not the
broader per-file cap, and verify the captured byte-vector length. Retained
text has its own metric and cap; native stream-info query reservations and
observed bytes have separate bounds and metrics.

Corrective verification: serial VS 2022 x64 Debug build exited 0; CTest
passed 22/22 in 10.14 seconds. Direct inspector tests passed 14/14 groups;
creation codec and all requested E2/E3/C1/C2/live C3/snapshot/D1/v1 codec,
Store, live-binding, integrated/legacy execution, inspection, and rollback
executables exited 0. `git diff --check` and targeted whitespace/newline
checks passed. The build emitted nonfatal `VCINSTALLDIR` and existing
`std::filesystem::u8path` deprecation warnings. Deterministic access-denied,
DOS 8.3 alias, long-path, forced-allocation, maximum-payload and non-Windows
execution remain untested. E4B2-H remains pending independent Rogue review;
no E5 behavior is implemented.

Rogue independent verification: E4B2/H stable final directory evidence, divergent-stage classification, zero operation ID, pre-reserved read bounds, separate stream query budgets and private final-drift fixtures reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.32s), direct inspector 14/14, codec 7/7, E3 17/17, E2 8/8 and affected C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0; diff and targeted whitespace passed. Native long paths/DOS 8.3, deterministic access denial, forced allocation, maximum payload, read-size growth injection and non-Windows untested; nonfatal Qt warning. E4B1 and E4B2/H accepted on owner continuation as read-only non-authoritative observation only. E5 split into A retained native creation session and approval/revalidation (no writes), B two-record publication/staging checkpoints, C no-replace installation and final verification; refine gates after source review. E6 historical ownership assessment separately gated, no destructive authority implied. No real project target execution.

### BF-011E5A implementation note

The E5A prototype now retains its verified native root, selected parent chain,
conventional journal-directory chain, fresh E2 intent, and checked phase-one
record only in a private move-only continuation. Its private approval view is
borrowed for each callback and includes exact requested bytes, ordered parent
IDs, the operation nonce, reviewed/observed raw and semantic identities,
policy/limit versions, reserved names, and distinct phase-one payload and full
record digests. The phase-two full digest is not available yet. E3's public
result remains handle-free.

The coordinator requires separate batch, file-content, and protocol-review
callbacks. This preserves distinct review decisions for scope, selected bytes,
and the planned recovery protocol; none authorizes later publication or
installation. E5B must obtain separate approval for the actual stage-bound
record after its native stage identity exists and before publishing it. A
second complete ScanDetailed and C2/E2 reconstruction occurs after approvals.
It rechecks scope and the selected parent chain, then checks conventional
artifact and destination absence again. These are interval observations, not
a lock on a nonexistent name or an atomic workspace snapshot. The bounded
operation reserves two reviewed scan maxima, four scan directory listings,
eleven artifact/destination listings, and source-derived handles for both
scan peaks, concurrently retained sessions, and final transient probes. The
phase-two record maximum is only an encoded-size cap; E5A does not reserve
future journal or target transfers, codec work, stage I/O, or installation
readbacks. The E5A-approved future-cap defaults are 512 MiB each for journal
transfers, target transfers, and codec work; 262,144 directory entries, 1 GiB
for directory records and query buffers, 16,384 directory and native-metadata
queries, 32,768 additional concurrent handles, 8,192 additional retained
handles, and 4 MiB metadata text. Callers may lower these caps. They are not
an E5B operation reservation. Before effects, prior approvals bind only
semantic scope/content/protocol. E5B must separately approve the exact
phase-one record before publishing it, then approve the exact stage-bound
phase-two record after stage identity exists and before that record's
publication. A phase-two denial must report and retain already-created
journal/stage artifacts and must not install the destination. E5C's
installation approval contract remains to be defined before effects. E5A/H
was independently accepted as read-only preparation. E5B publication, E5C
installation, and E6 recovery ownership policy remain separately gated.

E5A-H snapshots the callback and private-hook structs before I/O; the
callback context pointer remains borrowed for the call. After callbacks,
pure validation compares the caller's desired manifest and reviewed C2
evidence to retained raw/semantic provenance, root, policy, scan/preview
limits, and reconstructed E2 identity before a second scan starts. The second
scan uses the original retained limits. A changed valid higher-cap review,
changed desired evidence, or moved-from review is rejected without a second
scan. The private continuation retains the full operation limits and explicit
future caps, but these are caps rather than a detailed resource reservation.
Its readiness check covers final observed absence, record/digest agreement,
ordered parent handles and IDs, and distinct same-volume root, metadata,
journal, and parent identities.

E5A-owned supplementary text (workspace, locator, and parent copies) is
counted in UTF-8 bytes under its own cap. Borrowed E3/intent views and
desired/record byte buffers use their existing evidence or codec limits;
codec-projection metadata has a separate cap. These retained-text bounds
do not measure allocator overhead or peak memory.

Verification for this implementation run: the serial VS2022 Debug build of
all targets exited 0; CTest passed 22/22 (10.32 seconds). Direct E3/E5A
passed 22/22; direct E4B2 passed 14/14, creation codec 7/7, E2 8/8, physical
snapshot 10/10, C2 5/5, C3 7/7, D1 7/7, v1 codec 8/8, legacy execution 6/6,
rollback 9/9, integrated execution 17 reported groups, live replacement 17
reported groups, and journal inspection all exited 0. Store tests passed;
the alternate-short-name case and long-identity filesystem case were skipped
because this filesystem did not provide the required aliases/path. The
successful E5A fixture observed all 11 reserved native absence checks. The
build emitted a nonfatal Qt deployment warning because `VCINSTALLDIR` was
unset. E5A/H was subsequently independently reviewed and accepted. No E5B
publication or E5C installation is implied by that earlier run.

Rogue independent verification: E5A/H callback and hook snapshots, pure pre-rescan caller evidence and policy/limit checks, retained full approved operation limits and future ceilings, parent/record/session readiness correspondence and approval metadata reviewed. Serial VS2022 x64 Debug build exit 0, CTest 22/22 (9.49s), direct E3/E5A 22/22, inspector 14/14, creation codec 7/7, E2 8/8 and affected C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0; diff and targeted whitespace passed. Native long paths and DOS 8.3 skipped, forced allocation, maximum payload and non-Windows untested; nonfatal Qt VCINSTALLDIR warning. E5A/H accepted as strictly read-only private preparation, not publication or installation authority. E5B split B1 detailed protocol resource planning and exact phase-one publication/pin only, B2 exclusive target staging and exact stage-bound publication/pin. E5C no-replace installation separately reviewed; E6 destructive recovery remains unapproved. No real project target execution.

## BF-011E5B1 — bounded protocol plan and phase-one intent publication

E5B1 remains private to the Infrastructure coordinator and its isolated test
seam. It adds no public mutation entry point, no target-stage creation, no
phase-two record, and no installation. The existing three E5A callbacks
continue to review scope/content/protocol. A separately snapshotted
`IntentPublication` callback receives the exact phase-one record bytes, both
record digests, operation and locator identities, ordered parents, future
resource plan, and selected creation bytes. All four approvals finish before
the already-reserved second full scan; the coordinator then repeats C2/E2 and
native absence/identity checks before its first write.

The planner measures exact intent-record length P1 and measures a prospective
phase-two record length P2 using only the fixed encoded length of the future
native stage ID, never a fabricated stage identity. For desired payload length
D, the conservative plan requires journal transfer `4*P1 + (3*P2 + P1) +
2*(P1+P2)`, target transfer `2*D + 2*D`, and codec input spans
`(8*P1+4*D) + 3*(P1+P2) + (P1+P2+D)`. Directory evidence budgets cover
fifteen configured listing passes for phase one, two for phase two, and two
for final installation; stream-metadata queries, concurrent/retained handles,
and metadata text minima are included. The phase-one transfer reservation is
four P1 spans: one write and exact readbacks of the temporary, published name,
and retained pin. These are bounded planned spans/operations, not CPU-time or
OS handle telemetry. Future-plan caps are ceilings, not a promise that later
B2/C work will fit them.

The E5B1-H correction makes every cumulative remainder explicit. Journal,
target, codec, stream-query calls and buffer capacity, directory entries,
record bytes, query calls/buffers, and metadata text subtract both phase-one
and phase-two reservations before exposing the final-installation ceiling.
Concurrent handle capacity subtracts prior retained handles; concurrent phase
peaks use the maximum of the phase-one peak, retained phase-one plus phase-two
peak, and retained prior phases plus installation peak. The phase-one budget
reports an eight-handle peak and one retained handle. It has three
`FILE_STREAM_INFORMATION` calls with 8 KiB capacity each. Windows exposes no
returned-length value for this query, so runtime bytes report only the parsed
record prefix; this is not OS transfer telemetry. Identity, attribute, and
final-path queries are separate native operations and are not represented as
stream-query calls.

The complete operation reserves 30 configured directory-query passes (11
existing artifact checks, four post-scan checks, and 15 phase-one listings:
five names at each of the pre-temporary, pre-rename, and post-pin checkpoints).
The operation-level exact native name-probe limit is 26 and the successful
fixture observes 26. If a bounded listing has already found a colliding name,
the coordinator fails closed without a redundant native open, so actual probes
on failure can be fewer. Before temporary creation and before no-replace
rename, each derived
intent, stage-record, destination-stage, destination, and publication-temp
name is relisted with alias checks and probed open-only relative to its pinned
parent. After the last pin hook, fresh checks require the published intent to
remain the expected native object and the destination, both stage names,
phase-two record, and publication-temp name to remain absent. The root,
metadata, journal, and ordered target-parent chain are revalidated; the pinned
record's stream profile is checked both before and after the final exact-byte
read.

After approvals and the second scan, the coordinator releases its original
read-only journal-directory handle and reopens the same directory relative to
the still-pinned metadata directory with `FILE_ADD_FILE`. It verifies the
same volume, physical ID, canonical path, and containment before use. This
resolves a Windows sharing failure at handle-relative rename while keeping
publication access out of callbacks. The writable directory handle omits
`FILE_SHARE_DELETE`; rename attempts are denied while it and the final intent
pin are held, then succeed after the private summary releases the handles.
It does not lock the journal namespace:
exact alias-aware listings, open-only absence checks, and identity-chain
revalidation still run before exclusive `FILE_CREATE` and again before
no-replace publication.

The publisher writes and flushes one exclusive temporary intent artifact,
checks exact raw bytes, payload integrity and full encoded BLAKE3, performs
the native no-replace rename, verifies the exact published bytes and codec
projection, and retains a restrictive read-only pin in the private
continuation. The final intent record is retained on any post-publication
failure. An unverified temporary file is reported as possible residual
artifact and is not automatically deleted. The test seam releases all pins
when it returns its summary. Success means only that the phase-one intent is
published, verified, and privately pinned for a later internal gate; it does
not authorize stage creation or prove future absence, authorship, crash
durability, or atomicity.

The focused fixture covers exact binary/NUL intent bytes, all four approvals,
the plan and exact/cap-minus-one boundaries for each future resource-cap
category, denial/missing approval, post-approval scope and artifact drift,
temp/final-name collisions, exclusive write/flush/readback/rename/pin progress,
and fresh post-publication checks after hooks inject destination, target-stage,
phase-two, and publication-temp competitors. Historical publication facts are
retained while final continuation verification fails. Tests also check
journal-directory rename refusal while writable and pinned and release after
return, truthful uncertain/residual reporting, and absence of target,
target-stage, and phase-two artifacts on success. The codec size-measurement test checks
the fixed-ID length without constructing a fake native observation. E5B2
staging and phase-two publication, E5C installation, and E6 destructive
recovery remain unimplemented and independently gated.

Implementation verification: full serial VS2022 x64 Debug build and all CTest
targets passed; direct codec and E3/E5A/E5B1 suites passed. The build emitted
the existing nonfatal Qt warning that `VCINSTALLDIR` is unset. Native
long-path, DOS 8.3 alias, case-sensitive-directory, maximum-payload,
allocation-failure, and non-Windows cases remain unverified. BF-011E5B1-H
implements the narrow cumulative-budget, alias-aware pre-rename/final-name,
final parent-chain, and restrictive journal-directory-sharing corrections; it
remains pending independent Rogue verification. No project target was
executed.

Rogue independent verification: E5B1/H cumulative resource ceilings, restrictive writable journal directory, alias-aware three publication boundaries, final continuation verification, pinned record readback and stream checks, drift and pin-release fixtures reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.90s), direct E3/E5A/E5B1 25/25, inspector 14/14, creation codec 7/7, E2 8/8 and all affected C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback exit 0; diff and targeted whitespace passed. Native long paths and DOS 8.3 skipped; case-sensitive directories, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. E5B1/H accepted for private phase-one publication only. B2 exclusive same-parent staging and exact stage-bound record publication next, with source-derived revised plans before any effects and explicit phase-two authorization. E5C installation remains separate; E6 historical ownership assessment not destructive authorization. No real project targets executed.

## BF-011E5B2a — exclusive existing-parent target staging (verified and accepted)

`LiveExactFileCreationIntentImplementation::CoordinateSession` now has a
private B2a continuation used only through
`LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent`. It
continues the same coordinator-produced session; it accepts no public or
caller-constructed native session. Following verified/pinned phase-one
publication and final name checks, it revalidates the exact ordered parent
chain, reopens only the selected immediate parent with `FILE_ADD_FILE` and
restrictive sharing, and creates the preapproved target-side stage leaf by
`FILE_CREATE`. It writes exact raw desired bytes, flushes, reads them back for
byte equality, rechecks stream metadata, physical identity, single-name and
canonical same-parent path, then retains the stage pin through final journal,
parent, and absent-name checks. After the last private fixture boundary it
performs a second exact stage readback, checking size, stable `FILE_BASIC_INFO`
(excluding access time), physical ID, exact path, single-link state and
default-stream profile before marking final stage content verified. For
root-level targets it uses the workspace root as that immediate parent. No
directories or destination are created, and the phase-two creation record is
still absent.

The isolated tests cover nested, root-level, interior-space, zero-byte, and
NUL-containing payloads; stage and destination writer refusal; pinned rename
refusal and release; competing names after phase-one pinning, after flush, and
immediately before the final stage read; and exceptions after stage creation,
first content verification, and pinning. They check the final exact readback,
separate phase-one/B2a transfer counters, and exact/one-under journal-byte,
target-byte and stream-query caps. A successful B2a fixture remains readable
by E4B as `IntentOnlyStageUnpaired`. The stage is deliberately retained on
success and on post-create failure. A summary flag marks that residual; it
does not establish historical ownership or install authority. The existing
phase-one record remains the only published record.

The exact B2a `TargetStagePreparation` row is separate from the later
`PhaseTwoStagePublication` estimate. It reserves one target-stage write and
two exact reads (3× desired bytes), two exact pinned phase-one record rereads
(2× encoded intent bytes), five alias-aware six-name passes (30 per-pass
directory query slots), four stage and four phase-one record stream-profile
queries, and bounded buffers for those queries. The original phase-one
`IntentJournalReadBytesObserved` remains historical; the two B2a reads have a
separate counter. Exact and one-under cumulative journal-byte, target-byte,
stream-query-count and stream-query-buffer tests cover the revised sums. The
combined native name-probe reservation is 59: 26 phase-one base probes, three
conditional B2a phase-one probes (two reserved journal temporary names and
the final phase-two temporary absence check), and 30 target-stage probes.
per-pass test limits are narrowed explicitly without changing the reviewed
full-scan policy. These are reservations and parsed-record bounds, not measured
filesystem transfer counts.

The selected destination parent is reopened with `FILE_ADD_FILE` after
releasing pins that prevent that access. For a root-level destination, both
root pins are released before reopening the root. For a nested destination,
only both immediate-parent pins are released; earlier ancestors remain
pinned. The reopened directory must match the prior physical ID and exact
final path. This is a disclosed release/reopen interval, not a continuous
pin. The final result distinguishes the historical first-read fact, final
exact stage-content verification, final phase-one record verification, and
combined B2a continuation verification. The test seam releases all handles
before returning. No production public mutator, phase-two publisher, target
install, cleanup, rollback, or delete path was added.

The next safe gate is B2b: derive the stage record from the exact pinned native
stage identity; require a separate post-stage phase-two approval; re-plan
later work within the approved ceilings; and explicitly reserve and revalidate
the expected protected-stage scope delta without claiming the pre-stage C2
fingerprint remains unchanged. Current B2b and E5C figures are provisional
ceilings, not sufficiency claims. B2a final readiness is set only after exact
stage and phase-one record rereads, chain validation and absent-name checks;
the earlier phase-one final-continuation flag is historical, not B2a success.
Destination installation remains E5C. The
current B2a result is only an in-call observation interval and retains the
known Windows sharing/rename race limits; it does not promise absence after
return, directory-entry power-loss durability, or multi-file atomicity. B2a/H
was independently verified and accepted for exclusive same-parent staging.

Rogue independent verification: E5B2a/H exact final stage readback after last fixture boundary, stable size/basic metadata, same-object/path/link/stream checks, separate B1/B2a transfer counters, 3D stage and 2P1 additional journal transfers, final combined success only after journal/chain/name verification, and cap/exception/competing-name fixtures reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.78s), direct E3/E5A/B1/B2a protocol suite and all 15 other affected direct executables exit 0; inspector 14/14, codec 7/7, E2 8/8; diff and targeted whitespace passed. Long paths/DOS 8.3 skipped; case-sensitive dirs, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. B2a/H accepted for private exclusive same-parent staging only. Release/reopen gap remains explicit. B2b next: actual stage-bound record, separate approval, protected-artifact-aware postapproval scope revalidation and verified no-replace publication/pin. E5C destination installation and E6 ownership assessment separate; no historical deletion authority or real project target execution.

## BF-011E5B2b — stage-bound record publication (pending independent verification)

The private continuation reuses the live pinned B2a session and derives the
phase-two record from the actual stage file identity. A distinct approval
callback receives the exact encoded phase-two record and payload/full-record
digests, linked phase-one bytes, stage path and physical identity, operation
context, and the previously approved resource plan. Missing, false, or
throwing approval stops before phase-two publication; the already published
phase-one record and target stage remain and are not cleaned up.

After phase-two approval, the implementation revalidates the caller's
manifest and reviewed preview without I/O, then runs a third bounded full
physical scan under the unchanged reviewed limits. The scan is performed
through a private scanner entry point that is bound to the actual pinned stage
handle; it permits compatible read/list opens only for the already pinned
target parent and conventional journal directory. Each supplied pin is
checked against exact normalized path and physical identity evidence; sharing
is read/write without delete sharing only for those pins, and for the root
only when the target is root-level. Protected metadata directory nodes retain
normalized relative paths for those checks. No caller skip list or synthetic
snapshot is accepted. The raw scan must contain exactly one
`RecoveryArtifact` exclusion for the stage and one for the in-call phase-one
record. Those exact exclusions are removed from a comparison projection
because they did not exist in the reviewed scope. All other observed and
excluded paths, reasons, preview entries, diagnostics, root identity,
policies, limits and relevant metrics must match after adjusting
visited/excluded/protected-metadata counters only for those two exact
artifacts. A newly appearing unrelated protected artifact or any ordinary
scope change blocks phase two.

On a match, B2b writes only the exact checked stage-bound record to an
exclusive journal-directory temporary file, flushes and verifies it, then
publishes it with no-replace rename. It verifies the final bytes and strict
pair linkage, retains a private read-only pin, then reads back both records
and the target stage before its final alias-aware name and root/metadata/
journal/parent-chain checks. The final pass verifies both records and the
stage are present, and the destination and both temporary names are absent;
the destination-absence flag is set only after that pass. The approved plan
reserves 24 listing passes and 83 name probes. Pinned reads and phase-two
writes check remaining transfer budget before I/O. Phase-two stream reporting
distinguishes 19 reserved queries and 155,648 parsed-buffer bytes from OS
transfer bytes, which are not observable here. Temporary-record creation is
reported immediately after exclusive creation, before writing. The result
distinguishes earlier publication facts from the final continuation check.
The test seam releases native pins on return;
there is no public session, installation, destination write, cleanup, or
rollback API in this slice. Failures never delete artifacts and report rename
and verification history separately from final continuation success and
possible temporary residue.

The post-stage scan has a separate 256 MiB cap in the approved operation plan;
it does not silently enlarge the reviewed per-scan budget. Actual scan bytes
are reported separately from reservations. Focused fixtures cover exact
expected artifact deltas, refusal of unrelated protected scope changes,
approval denial/exception, callback evidence changes, no-replace collisions,
post-readback destination/temporary-name appearance, B1 rename interruption
with B2b requested, P2 temp-create/rename/pin interruptions, pair inspection,
and no destination installation. Full serial VS2022 x64 Debug build exited 0 with the existing
nonfatal Qt `VCINSTALLDIR` warning. CTest passed 22/22 in 11.63s, and all 21
direct test executables exited 0. `git diff --check` and targeted
trailing-whitespace checks passed. B2b remains pending independent Rogue
verification. Native long paths, DOS 8.3 aliases, case-sensitive directories,
deterministic access denial, allocation failure, maximum payload and
non-Windows execution remain unverified.

B2b is not a freshness lock or atomic whole-workspace observation. The
published records have unkeyed integrity hashes, not authentication; the
phase-two state does not establish historical authorship or installation.
There is no power-loss guarantee for directory entries. E5C must independently
revalidate and perform the no-replace destination installation; E6 remains a
separate review of recovery and ownership limits. No real project target was
executed.

Rogue independent verification: E5B2b/H pre-I/O transfer limits, separate parsed stream metadata counters, true temporary-create boundary, independent phase-one/phase-two exception progress, verified restrictive scanner directory-pin sharing, exact expected-artifact scope projection and final name/chain checks after byte/pair verification reviewed. Serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.38s), all 17 focused direct executables exit 0, inspector 14/14, codec 7/7, E2 8/8; diff and targeted whitespace passed. Native long paths and DOS 8.3 skipped; case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. E5B2b/H accepted for private stage-bound publication only; scope match is interval evidence and not installation authority. Next E5C explicit installation approval, bounded fourth scope scan permitting exactly P1/P2/stage protected exclusions, live paired record/stage verification and same-parent no-replace installation with final exact verification. E6 ownership assessment separately gated, no historical destructive authority. No real project targets executed.

##### BF-011E5C — guarded destination installation (pending independent Rogue verification)

This slice continues only the in-call private session that has already
passed the E5A/B1, B2a and B2b approvals and retained the verified workspace,
parent, journal, and target-stage handles. It adds one required destination
installation approval after the phase-two record and target stage exist. The
approval view binds the exact selected bytes/path, both checked records and
their payload/full-record digests, the native stage identity, reviewed scope,
and the approved resource plan. Denial, a missing callback, or a throwing
callback leaves both records and the target stage in place and does not
install the destination.

After approval, the coordinator revalidates caller-owned manifest/preview
evidence without I/O and runs a fourth bounded full scan under the original
reviewed per-scan policy. Its comparison permits exactly the in-call P1, P2,
and target-stage protected-file exclusions; it removes only those entries and
their exact accounting deltas before comparing all other observed and
excluded evidence, preview entries, diagnostics, root identity, and policies.
This is interval evidence, not a lock or atomic workspace snapshot. The
explicit `MaxPreInstallScopeScanBytes` reservation is additional to the prior
scan reservations and does not raise the reviewed per-scan cap.

Before installation the private continuation rechecks both exact journal
records and their pair, the target-stage bytes and native identity, stream
profiles, same-volume parent chain, and alias-aware name state. It uses the
existing handle-relative no-replace rename to move the verified stage into
the exact absent destination leaf; it never opens-or-creates, overwrites,
copies, or truncates the destination. After rename it verifies the same file
identity at the destination and reads the exact bytes twice after installation:
once on the retained stage handle and once through a separately reopened
same-ID destination handle after the last content-readback hook. It then
verifies the record pair, final names, and directory chains. The C resource row
reserves three desired-file reads (pre-install stage verification and two
post-install destination reads), two reads of each record, two pair-validation
spans, 12 bounded native directory passes, 15 stream-profile queries (8 KiB
buffer capacity each), eight additional concurrent handles, and bounded
metadata. The combined successful fixture accounts for 95 name probes.
Reservations and parsed stream-record bytes are distinct from unobservable OS
transfer counts. Final destination content verification is reported separately
from the earlier post-rename readback; a new object at the former stage name is
reported as a collision, not as residual ownership of the installed file.

The selected nested parent is reopened without delete sharing and with write
sharing so the pinned-stage scanner can enumerate it and the handle-relative
rename can proceed on the tested Windows filesystem. That sharing permits
compatible directory changes by other handles during the observation window;
the final exact-name probe and native no-replace rename prevent overwriting a
competing destination, but they do not make the wider directory snapshot
atomic.

The private result keeps historical publication and installation facts
separate from final verification. Once rename succeeds, the owned stage is
known to have moved and is no longer reported as a possible stage artifact;
the former stage-name observation is tracked independently as not attempted,
verified absent, occupied, or unverifiable. A collision preserves the competing file; an
ambiguous native rename or failed post-install verification is reported as
uncertain, with both journals retained and no automatic cleanup or rollback.
The test-only seam returns a summary and releases all pins. No
public mutator, CLI/GUI/Runtime integration, or historical recovery/delete
path is added. Windows still has a narrow interval between the final checks
and the native rename; this is not conditional compare-and-swap. The records
are unkeyed and do not prove historical authorship. ACLs/timestamps and other
metadata beyond the supported default-stream profile are not preserved by
this protocol. It makes no multi-file atomicity or directory-entry
power-loss durability claim. BF-011E6 ownership/recovery remains separately
gated. No real project target was used.

Implementation verification: serial VS2022 x64 Debug build exited 0, CTest
passed 22/22 in 13.25 seconds, and 17 focused direct executables passed,
including the E5C protocol suite and its E4B inspector, creation codec,
E2/E3 preparation, snapshot, live binding, journaled execution, rollback, and
reconciliation regressions. E5C fixtures verify the final exact destination
read through a reopened same-ID handle, distinguish a new object at the former
stage name from residual ownership, and preserve install progress across a
post-readback exception. Nested/root-level files with embedded NUL bytes and
a zero-byte file are covered. The build emitted the nonfatal Qt
`VCINSTALLDIR` warning.
Long-path and DOS 8.3 fixtures were skipped; case-sensitive-directory,
deterministic access-denied, forced-allocation, maximum-payload, and non-Windows
coverage remain untested. E5C remains pending independent Rogue review.

Rogue independent verification: E5C/H final exact destination read through separately reopened same-ID handle, historical install versus final verification, former stage-name observation versus owned residue, post-rename exception handling, and revised 3D/15-stream-query C reservations reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (12.22s), all 17 focused direct executables exit 0, inspector 14/14, codec 7/7, E2 8/8; diff and targeted whitespace passed. Long paths and DOS 8.3 skipped; case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. E5C/H accepted as private same-invocation guarded no-replace installation, not public mutation or historical recovery authority. E6 begins as ownership and recovery architecture assessment only: no deletion, rollback or historical authority derived from record hashes, file ID or byte matches alone. Public integration separately gated. No real project target execution.

## BF-011E6A — ownership and destructive-authority decision

**Status: read-only assessment; pending independent Rogue review. No delete,
rollback, cleanup, protocol, or production code is authorized by this section.**

### Decision

Close post-release E6 historical deletion/rollback as **unsupported and
manual-only** under the current E4/E5 evidence. The two creation records and
the E4B inspector cannot establish that a currently observed stage or
destination is historically the object created by BootstrapForge. Do not add
automatic resume, stage cleanup, or destination deletion based on E4B
`Complete`, a paired conclusion, file ID, path, content, timestamp, unkeyed
digest, or user approval alone. This supersedes E1's provisional proposal
that an exact recorded stage ID could become a post-release removal
candidate; that proposal was not implemented authority.

The existing records are strict, versioned integrity formats, not
authenticated provenance. E4A's separate magic/version and phase records bind
an explicit absent preimage, desired bytes, root/parent/journal claims, and a
stage ID claim, then link phase two to the full encoded phase-one digest
(`CreationRecoveryCodec.cpp:27-40, 341-390, 725-747;
CreationRecoveryCodecInternal.hpp:22-91`). BLAKE3 detects accidental
corruption but has no key. A principal able to replace a journal can construct
internally consistent claims. Trusted directory ACLs reduce that exposure;
ACLs do not prove which process created a file or prevent a same-principal or
administrator from changing it.

While one E5 call is alive, its private session can attribute the exclusively
created stage handle and the no-replace rename to that in-call operation to
the extent its retained handles, sharing, path/parent rechecks, and final
byte/identity checks establish. That is bounded in-process continuity, not
historical authentication. After session/process release, Windows file IDs
may be reused; paths and parents may be replaced; hard links or aliases can
change; same bytes can belong to a different object; and a former stage name
can be occupied by a new, unrelated object. E4B reopens and verifies the
current namespace during its observation interval, then releases its handles
(`RecoveryJournalStore.cpp:4657-6261`). It cannot bridge the interval from
E5's handles to a later inspection or lock the namespace after return.
Flushes cover file data, not guaranteed directory-entry power-loss
durability. An interrupted record/name combination can therefore reflect an
unknown crash boundary.

USN change-journal records or persistent signed receipts are possible subjects
for a future threat-model review, not a fix to apply speculatively. USN
history can be disabled, reset, wrapped, or have gaps while the process is
away; file-reference reuse and trusted-volume identity still need handling.
A protected signing key could authenticate who issued a receipt, but a
signature alone does not prove that the current file ID is the same object
across deletion, reuse, restore, or volume recovery. A trustworthy broker,
continuous event chain, key/ACL trust model, reboot and crash semantics, and
gap detection would be a separate system with substantial operational
assumptions. No such evidence exists in E4/E5. Do not treat timestamps,
creation times, a signed hash, ACLs, or matching IDs as a substitute.

### E4B evidence decision matrix

These states describe bounded read-only observations. E4B only traverses the
derived destination and stage paths after it has validated and bound a phase-one
intent to the current root and parents; a stage-only unpaired record does not
authorize traversal of its claimed target. `Complete` means the
requested scope was read and rechecked for that interval; it can contain an
ambiguous conclusion. It does not promote any observation to provenance or
authorization. `FinalVerificationPassed` is also interval-local.

| E4B status | What it permits | What it does not permit |
| --- | --- | --- |
| `Complete` | Display the record/object observations and their bounded metrics. | Resume, install, overwrite, delete, clean up, or claim commit/authorship. |
| `Incomplete` | Display partial counts and the limit/read failure. | Infer absence from an unobserved or unread object. |
| `Blocked` | Display the bounded unsafe, invalid, ambiguous, wrong-root, or final-check reason. | Traverse a claimed unsafe target or take a recovery action. |
| `UnsupportedPlatform` | State that no native observation was made. | Infer any record or object state. |

| Record state | Meaning | Automatic action |
| --- | --- | --- |
| `NotObserved` | This record was not safely observed. | None; do not treat as absent. |
| `Absent` | Its exact derived name was confirmed absent during the checked interval. | None; absence now does not prove the operation never ran. |
| `Valid` | Strict format, binding, and where available pair validation passed. | Observation only; validity is not authentication. |
| `Invalid` | Format, phase, workspace, locator, or linkage was rejected. | None; do not use record claims to open target paths. |
| `Unverifiable` | A read, limit, identity, stream, alias, or final check could not establish the record. | None; never downgrade to absent. |

| Object state | Meaning | Automatic action |
| --- | --- | --- |
| `NotObserved` | No safe object observation was performed. | None. |
| `Absent` | Exact leaf was absent during the bounded checked interval. | None; it is not a historical absence proof. |
| `ContentMatchesUnpaired` | Bytes match the intent, without a valid paired stage identity. | Never install or delete by content. |
| `MatchesPairedStageIdentityAndBytes` | Current ID and bytes match the stage claim in a valid pair. | Observation only; no post-release ownership or delete authority. |
| `ContentMatchesDifferentIdentity` | Bytes match, physical ID differs from the paired stage claim. | Never substitute or delete the object. |
| `IdentityMatchesButBytesDiffer` | ID matches the claim, bytes do not. | Treat as mismatch/possible reuse or modification; no action. |
| `DifferentBytes` | Current bytes differ from the intent. | No overwrite or deletion. |
| `Unverifiable` | Type, bytes, links, stream, identity, or limits could not be checked. | None; do not infer absence or ownership. |

| E4B conclusion | Allowed interpretation | Prohibited automatic response; evidence needed for any future action |
| --- | --- | --- |
| `NoRecordEvidence` | Neither derived record was observed. | No action or arbitrary-name search. No persistent evidence; manual resolution only. |
| `StageRecordUnpaired` | A phase-two record exists without a valid phase-one pair; its target claim is not used for traversal. | Do not trust or traverse its target claim. A valid pair would still not establish post-release ownership; manual resolution only. |
| `IntentOnlyNoObjectsObserved` | Valid intent; destination and reserved stage were not observed. | Do not retry or infer the operation never ran. Only the still-live E5 session could continue; otherwise manual resolution. |
| `IntentOnlyStageUnpaired` | Intent exists and stage-like bytes match, but no valid stage binding exists. | Do not adopt, install, or delete the stage. A pair plus a live E5 session is required to continue; after release, manual only. |
| `DestinationPresentWithoutStageBinding` | Destination exists without a valid stage record linking its ID. | Do not remove or overwrite it, even if bytes match. Current evidence is insufficient; manual only. |
| `PairedStagePresentDestinationAbsent` | Current stage ID/bytes match a valid pair and destination is absent. | Do not install or delete after release. Only the still-live approved E5 session can install; it cannot be reconstructed from E4B. |
| `PairedDestinationPresentStageAbsent` | Current destination ID/bytes match the pair and stage is absent; state is consistent with installation. | Do not infer authorship or delete. Post-release destructive action would require a new trusted continuity design; otherwise manual only. |
| `BothObjectsAbsentAmbiguous` | Valid pair, neither derived object currently observed. | Do not recreate, roll back, or declare success. No current evidence resolves crash loss, removal, or namespace change; manual only. |
| `BothObjectsPresentConflict` | Both expected locations are occupied. | Do not choose, overwrite, or delete either. No current evidence resolves the conflict; preserve both for manual resolution. |
| `ObjectOrRecordMismatch` | Pair/object identity, bytes, type, or relation disagree. | Do not prefer matching bytes or ID. A separate trusted continuity mechanism would be needed for automation; manual only. |
| `ObservationBlocked` | No complete safe conclusion was formed. | Resolve the observation failure, then inspect again. The result itself authorizes no action. |

The common additional-evidence rule is deliberate: no E4B conclusion plus a
fresh human approval establishes historical continuity. Approval is an
authorization decision, not evidence that the object is the old stage.
Post-release destructive automation would require a separately specified,
independently trusted continuity mechanism and threat model; absent that, the
allowed path is read-only inspection followed by an operator's external,
manual resolution. A same-invocation E5 session is the only existing
continuity boundary, and it is not returned as a public capability.

After partial or uncertain E5, retain the published records and any stage or
destination exactly as reported; do not auto-retry, resume, or clean up by
operation ID. Preserve confirmed phase facts separately from uncertainty and
possible residual artifacts. E4B may then show an intent-only, unpaired-stage,
paired-stage, paired-destination, mismatch, or blocked observation, but it
cannot promote that state into continuation authority. A new public adapter
must return the phase and final-verification facts needed for an operator to
understand this outcome without claiming restartability.

### Keep creation separate from v1 rollback

Creation's preimage is `Absent`; v1 stores original/proposed byte snapshots
for an existing target. Treating absent as empty bytes would conflate a
missing leaf with an existing zero-byte file. The creation codec has separate
magic, phases, and strict decoding; v1 inspection/rollback does not interpret
it (`CreationRecoveryCodec.cpp:27-40;
RecoveryJournalCodec.cpp:20-28`). V1 `Rollback` classifies an existing target
against its recorded proposed/original bytes, requires batch and per-file
approval, revalidates the live target and journal, and restores original
bytes through a staged replacement (`RecoveryJournalStore.cpp:6282-6726,
6790-7035`). It does not delete an object or establish who created it. This
explicit byte restoration is not evidence-based removal of a creation
candidate, and its behavior remains unchanged.

### Next gates

1. Keep E6 historical creation deletion/rollback closed as unsupported and
   manual-only unless the owner approves a concrete, independently reviewed
   continuity design. Do not build USN/keyed provenance speculatively.
2. If public creation is still wanted, add a single synchronous Infrastructure
   Store API that wraps the entire private E5 coordinator. Do not expose a
   staged session, record constructor, resume token, handle, or phase-level
   mutator. Preserve the single-file/existing-parent/no-replace scope and
   make the current support limits part of the API contract.
3. Keep explicit callbacks for semantic batch/selected-file/protocol review,
   intent publication, stage-bound publication after stage identity exists, and
   destination installation after paired-record verification. Snapshot
   callbacks and immutable limits before I/O. Callback views are synchronous
   borrowed data; denial or throw before a phase stops there, while later
   failure retains earlier records/stage and reports the exact phase.
4. Define a bounded public result before exposing the operation: status and
   reason per phase; confirmed publication/install facts distinct from final
   verification and uncertain effects; whether the former stage name is
   absent, occupied, or unobserved; retained-record/stage possibilities;
   exact derived journal locator and separate payload-integrity/full-encoded
   hashes; reserved versus actual resource metrics; deferred creates/extras.
   Return no raw snapshots, native handles, reusable approval authority, or
   implication that the operation can be resumed after process exit.
5. Keep recovery UX read-only and separate from v1 rollback. It may call the
   existing bounded `InspectCreationRecovery` and display its conclusion,
   status, observation interval, reason, and limits with clear “not proof of
   authorship/ownership” wording. Do not add resume, remove-stage, delete-
   destination, or cleanup controls. CLI/GUI/Runtime wiring is a later,
   separately reviewed milestone.

E6A is documentation-only: no build was run. The E1 deletion-candidate
recommendation above is superseded by this evidence review. This decision is
pending independent Rogue review and owner acceptance.

Rogue independent verification: E6A reviewed against actual E4B public enums and source classification, E5 private continuation and v1 rollback contract. All 4 statuses, 5 record states, 8 object states and 11 conclusions covered; intent-only divergent stage classified mismatch, both present conflict; no post-release ownership authority. Git diff --check exit 0, targeted documentation whitespace zero. Documentation-only; no rebuild required. E6A accepted, E1 provisional historical removal superseded: historical automatic creation rollback/deletion/resume/cleanup unsupported, read-only inspection and external manual resolution only. E7A next: single synchronous public Infrastructure creation contract and bounded result design, no public effect until independent review of contract and adapter. E7B guarded adapter, later read-only UX and application integration separately gated. No actual project target execution.

## BF-011E7A — public creation contract and result (pending Rogue review)

E6A is accepted. Historical creation deletion, rollback, resume, and cleanup
remain unsupported/manual-only. E7A adds only public contract types and a pure
limits feasibility check in
`Infrastructure/include/BootstrapForge/Infrastructure/Generation/GuardedFileCreationContract.hpp`.
There is deliberately no new `RecoveryJournalStore` method declaration and no
callable mutation path in this gate. The private E5 coordinator and its
partial-protocol fixture controls remain private.

### Proposed one-call boundary

E7B may add one synchronous
`RecoveryJournalStore::CreateRegularFileWithRecovery(const GuardedFileCreationRequest&)`
entry point. The request binds the actual `DesiredManifestValidationResult`,
reviewed Ready `ReconciliationPreview`, absolute workspace root, exact
selected relative path, uint64 operation ID (zero is valid), operation
limits, and all six callbacks. The operation derives its conventional
journal and stage locators; callers cannot choose arbitrary record paths.
Only one existing-parent regular-file create candidate is in scope. Missing
parents, updates, removals, renames, relationships, aliases, or unsupported
evidence fail closed; unrelated creates and unmanaged extras remain deferred
and are reported.

Required callbacks, in order, are batch, selected file, protocol, exact
phase-one intent publication, exact phase-two stage-bound record publication,
and destination installation. All six function pointers are required and
snapshotted with the caller context before I/O. The first three review the
semantic operation. Phase one is shown before its record is written. Phase
two is shown only after the exclusive target stage has a verified native ID.
Installation is shown only after the pair and stage have been verified.
Views are const, synchronous borrows valid only during the callback; they
contain no handles or reusable token. A callback may deny or throw. Callback
state and borrowed input objects must not be concurrently mutated (a C++ data
race is outside the contract); E7B must revalidate inputs and filesystem
state at the defined boundaries and reject same-workspace reentrancy.

The view reuses public E2/E3/codec/scan types and carries exact root and
ordered-parent identities, journal-directory identity, workspace-relative
artifact locators, selected logical ID/path and desired bytes/hash, raw
manifest and C2/E2 identities, policies, limits, deferred counts, and the
current resource plan. P1/P2 record bytes and their payload-integrity and
full-encoded BLAKE3 digests are optional and phase-specific: unavailable is
represented as unavailable, never as an empty digest. The stage's actual ID
appears only after native creation. A paired record, approval, hash, or file
ID does not establish historical authorship or post-release ownership.

The applied view includes the desired-manifest policy/version, explicit-root
flag, exact reviewed scan limits, preview limits, E2 intent limits, codec
limits, and complete operation limits. The synchronous callback view is
borrowed only until that callback returns; callback code must copy anything it
needs afterward. Callers must keep context and input evidence stable for the
call and must not mutate them concurrently. All six callback pointers and
scalar/path inputs are snapshotted before native work; callbacks can deny or
throw and there is no default approval. P1 bytes and digests are available
after its checked encoding is prepared; in the current private E5 sequence
that preparation precedes the first batch/selected-file/protocol review
callbacks. P2 bytes and digest remain unavailable until the actual stage
identity exists and P2 is prepared. Prospective record sizes in the plan are
capacity measurements, not encoded-record evidence.

### Result contract

`GuardedFileCreationResult` has closed status, reason, and failure-phase
enums. Default construction is Blocked and cannot report success. Success
requires the no-replace rename, exact installed bytes, final P1/P2/stage/
name/scope checks, and native handle release. It keeps historical phase facts
separate from final verification attempts/results. It separately reports
confirmed installation, possible mutation, uncertainty, retained journal or
stage artifacts, and the former stage-name observation (absent, occupied,
unverifiable, or not attempted); a new object at that old name is not
attributed to the operation. The result carries the uint64 operation ID,
exact workspace-relative locators when available, optional hashes only when
observed, deferred counts, bounded enum diagnostics, phase resource metrics,
and an explicit NativeHandlesReleased fact. It omits absolute sensitive
paths, physical IDs, raw source bytes, and authority. Locators are exact or
unavailable, never silently truncated. E7B must reserve result/diagnostic
storage before the first effect and preserve progress with no-throw updates.

Actual counters and reservations are distinct. Byte reads/writes and codec
input spans are actual counters; directory query buffer capacity provided,
parsed directory record bytes, and parsed stream metadata bytes do not claim
OS transfer lengths. Handle counts are source-derived reservations, not a
runtime handle meter. Metadata text counters exclude allocator/container
overhead. Each actual-metric group (scan, transfers, codec, directory, stream
metadata, and retained metadata text) is independently available or
unavailable; a missing group is not a measured zero. The exact requested cap
and an unavailable metric are distinct states; do not use zero to mean both.
`IsSuccessfulReport()` checks internal consistency only: the public result is
mutable/copyable, not authenticated evidence or execution authority. P1/P2
records are expected retained recovery artifacts after success; the residual
flag concerns temporary journal names. `MutationPossible` describes an
unconfirmed possible effect and is distinct from the confirmed native rename
fact. Post-stage scan, pre-install scan, final destination-byte readback, and
final names/chain checks have separate result fields.

### Full-operation cap feasibility

The source-derived E5C plan uses four full scans and 96 bounded directory
listing passes: 11 artifact passes, 4 other preflight passes, then 15 phase-one,
30 target-stage, 24 phase-two, and 12 installation passes
(`RecoveryJournalStore.cpp`, `ExecuteCreationApprovalSession` preflight around
12920–13145). The scanner hard maximum is 256 MiB per scan
(`PhysicalFilesystemSnapshot.cpp:49-50`). Therefore four default scan
reservations require 1 GiB. The private session's existing 512 MiB aggregate
default cannot execute that full default policy; E7B must explicitly map the
public 1 GiB operation cap within the existing 1 GiB hard ceiling and retain
the reviewed 256 MiB per-scan limit. It must not lower the reviewed scan to
make totals fit.

The private session's old full-operation defaults also cannot fit the 96-pass
reservation: 16,384 entries, 64 MiB record bytes, and 1,024 query calls per
pass would reserve 1,572,864 entries, 6 GiB of parsed-record capacity, 98,304
calls, and 6 GiB of 64 KiB query buffers, above current hard totals of 524,288,
2 GiB, 32,768, and 2 GiB. The public defaults instead use 4,096 entries,
16 MiB, and 128 calls per listing. Their full reservation is 393,216 entries,
1.5 GiB record capacity, 12,288 calls, and 768 MiB buffer capacity. Binding
diagnostics default to 16 per observation, giving 64 over the four E3 binding
scans and 256 KiB of path text; root identity text reserves 512 KiB. The two
later scans separately retain the exact reviewed scanner diagnostic limits
(128 diagnostics and up to 512 KiB of path text per default scan); these
per-scan budgets are reported separately and are not counted in the
binding-diagnostics aggregate. The full protocol requires at least 45
stream-profile queries (368,640 bytes of bounded query capacity): P1 3, target
stage 8, P2 19, and installation 15. It also requires 95 bounded native-name
probes; the 96 directory-listing passes are a separate resource. The public
default is 16,384 stream queries/128 MiB of query-buffer capacity. These lower native
listing limits do not change reviewed physical scan policy; a directory that
exceeds a listing cap blocks the operation.

The public `MaxFutureAdditionalConcurrentHandles`,
`MaxFutureAdditionalRetainedHandles`, and `MaxFutureMetadataTextBytes` fields
map directly to the identically scoped private `FutureProtocol` ceilings.
Journal/target/codec transfer, stream-query, directory, scan, identity,
diagnostic, and result-text caps likewise remain separate dimensions; E7B must
not substitute the total-operation handle or approval-text cap for a future
protocol cap. `MaxResultMetadataBytes` reserves result storage separately
from retained approval/identity text.

The public pure `ValidateGuardedFileCreationLimits` uses the scanner's shared
`AreLimitsValid` check for every reviewed scan field and the existing shared
preview, E2 intent, and codec validators. It returns exact minimum
reservations for four reviewed scans, 96 listing passes, 95 name probes, 45
stream queries, binding diagnostics, separately bounded later-scan
diagnostics, and identity text. Tests cover exact-fit and one-under limits,
including 45/44 queries and 95/94 name probes. Public future-protocol caps
map one-to-one to the private additional concurrent-handle, retained-handle,
and metadata-text ceilings; result-text storage has its own cap. E7B must
enforce this mapping and recompute request-specific transfer, path-specific
handle peak, codec-span, and metadata requirements with checked arithmetic
before any I/O/effect. Valid caps too small for the exact request map to
LimitExceeded; malformed values map to InvalidLimits. Denial before effects
is Denied; denial after retained protocol artifacts is Partial or Uncertain
according to native progress. No post-effect allocation may erase scalar
progress. This pure validation is not native preflight and does not prove
feasibility for every deep root or maximum-size payload. OS races, power-loss
durability, and historical ownership remain as documented under E5/E6. No
filesystem operation or maximum-payload guarantee is tested by E7A.

Implementation status: public pure contract types and their focused test
suite are implemented; no public mutator, native behavior, codec, CLI/GUI,
Runtime, or E6 behavior changed. The full serial VS2022 x64 Debug build
exited 0, CTest passed 23/23 (11.99s), the direct contract suite passed 7/7,
and all 17 affected creation/recovery/reconciliation executables passed
directly. The direct manifest test skipped its DOS 8.3 alias fixture; Store
tests skipped alternate short-name coverage; the long identity filesystem
fixture was skipped because the volume rejected a workspace path over 1,024
characters. The build emitted the existing nonfatal Qt VCINSTALLDIR warning.
BF-011E7A-H remains pending independent Rogue review and owner acceptance;
E7B remains the separately reviewed single-call adapter.

Rogue independent verification: E7A/H public contract provenance, shared scanner/preview/E2/codec validation, 96 listings/95 native probes/45 stream queries, and progress/result semantics reviewed. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (12.80s), contract 7/7, 17 of 18 focused direct executables initially exit 0; manifest file adapter raw NUL/trailing-data fixture failed once, then three immediate reruns passed. Intermittent failure unresolved; do not count as clean initial direct run. Diff and targeted whitespace passed. E7A/H accepted as types only; E7B must reconcile IsSuccessfulReport requiring all actual groups per phase with actual private counters, never fabricate measured zero, and preserve exact effect history. Investigate intermittent manifest fixture before adapter acceptance. Native long path/DOS 8.3 skipped; case-sensitive directories, forced allocation, maximum payload, non-Windows untested; nonfatal Qt warning. E7B synchronous single-call public Store adapter only, no CLI/GUI/Runtime or historical deletion/resume. No real project target execution.

#### BF-011E7B — public single-call creation adapter (pending Rogue review)

`RecoveryJournalStore::CreateRegularFileWithRecovery` now wraps the complete
private E5 same-invocation coordinator as one synchronous public Infrastructure
operation. The request contains Ready validated desired state, Ready reviewed
C2, absolute root, selected relative path, operation ID (including zero),
bounded limits, and six mandatory approvals. The adapter snapshots the callback
table/context and scalar/path inputs before I/O, rejects same-thread recursive
creation, and maps each callback slot to its public phase. It exposes exact
borrowed review fields and P1/P2 record bytes/digests only at the corresponding
prepared phases. No public phase mutator, native handle/session, resume token,
CLI/GUI/Runtime path, or historical deletion/cleanup capability is present.

The published full-operation plan is the current E5 plan: four full scans at
the reviewed per-scan policy, 96 listing passes, 95 native-name probes, and 45
8 KiB stream-profile queries, with separate aggregate scan, target/journal
transfer, codec, directory, identity, diagnostic, handle, protocol and result
text caps. The default aggregate scan cap is 1 GiB for four default 256 MiB
scans. The operation result returns actual operation-level scan, transfer,
directory and stream counters that the private implementation collects.
Unsplit per-phase actual counters and codec-span/retained-metadata actuals are
absent, not zero. Handle counts are bounded source reservations, not OS
measurements; query-buffer capacities and parsed stream bytes do not claim OS
transfer lengths. The public report distinguishes prior phase history from
final verification and uncertainty; successful reporting requires complete
private readiness and released native pins. P1/P2 artifacts are retained on
success, and E6 historical cleanup remains manual-only.

Isolated public API fixtures cover exact binary NUL and empty creation, six
phase views/callback counts, callback-set mutation, reentrancy, every
approval's denial and exception, missing callback and fixed-cap rejection
before observation, caller desired-evidence replacement, postapproval scope
drift, destination competition without overwrite, repeated operation-ID
collision without retry, and read-only E4B inspection after successful
handle release. Final verification: serial VS2022 x64 Debug build exit 0;
CTest 23/23 (13.03s); all 22 built test executables passed directly; direct
DesiredManifestValidationTests passed 20/20 additional repetitions. The earlier
raw-NUL file-adapter failure did not recur, so no validator production change
was made; the fixture assertion now reports status, exact bytes-read count,
file size, and diagnostic presence. An initial adapter test caught collapsed
public phase labels for the first three private-grouped callbacks; mapping by
callback slot corrected it. Existing nonfatal Qt VCINSTALLDIR warning remains.
Long-path/DOS 8.3 fixtures remain filesystem-limited; case-sensitive
directories, deterministic access denial, forced allocation, maximum payload,
and non-Windows are untested. BF-011E7B is implemented and pending Rogue
independent verification; no owner acceptance is claimed.

##### BF-011E7B-H — public adapter boundary hardening (pending Rogue review)

The public adapter now snapshots original raw-manifest and reviewed C2 hashes
before callbacks and never dereferences caller-owned desired or preview
evidence after the coordinator returns. Callback-slot and private failure
boundary mapping preserve the actual failed phase even after earlier journal
or stage effects. Destination collisions map to destination-present; journal,
stage, and unrelated scope changes retain distinct reasons. Callback counts
count only user callbacks actually entered. The borrowed approval view leaves
stage identity/size/hash unavailable until a native stage has been verified,
while the independently derived stage locator remains checked against the
coordinator locator. Result locator text is length-checked before copies.
Resource handle fields retain their documented incremental/cumulative
meaning; unmeasured phase counters remain unavailable rather than fabricated.

Regression coverage moves or replaces desired/reviewed inputs from approval
callbacks, checks original provenance and absence of installation after
invalidation, validates failure-phase/reason and mutation-progress projection,
checks pre-stage view availability, and tests exact/one-under retained-locator
limits. A focused run exposed a dangling `string_view` created from a temporary
path-prefix string in locator comparison; the view now references the owned
locator string. One cap test also incorrectly expected a fixture's already
created `.bootstrapforge` directory to be absent; it now checks that no
journal or destination artifact was added. No validator production behavior
changed.

Verification: serial VS2022 x64 Debug build exit 0; CTest 23/23 (13.33s); all
22 built test executables exit 0; `DesiredManifestValidationTests` passed 20
additional consecutive runs. The earlier raw-NUL file-adapter failure remains
unreproduced; its fixture reports status, bytes read, expected size, actual
file size, and diagnostic presence on failure. The adapter also compares file
ID, length, link count, canonical path, last-write/change times, attributes,
and pinned ancestor state before and after reading. `git diff --check` and
targeted whitespace checks passed. The build emitted the nonfatal Qt `VCINSTALLDIR`
warning. Long-path and DOS 8.3 fixtures remain filesystem-limited;
case-sensitive directories, deterministic access denial, forced allocation,
maximum payload, and non-Windows coverage are untested. No real project
workspace target was created. BF-011E7B-H remains pending independent Rogue
review; no owner acceptance is claimed.

###### BF-011E7B-H2 — final result-mapping correction (pending Rogue review)

Final-boundary artifact, native-binding, record-preparation, and publication
uncertainties now map to `FinalVerificationFailed`; explicit limit and
allocation failures keep their specific reasons. Earlier P1/P2 publication
failures retain their publication-specific reasons. Result-construction
fallbacks share one `noexcept` mapper: confirmed native history is preserved,
`Uncertain` is used only when native progress records uncertainty, and a
report-construction failure after confirmed effects is `Partial` at
`ResultConstruction`. This separates incomplete public reporting from native
installation certainty.

Pure regressions cover final-versus-publication reason mapping, preservation of
a confirmed and finally verified install when report assembly fails, and
independent journal/install uncertainty. Serial VS2022 x64 Debug build exit 0;
CTest 23/23 (13.36s); the direct guarded contract suite passed 9 groups and all
22 direct test executables exited 0. The manifest DOS 8.3 case and Store
alternate-short-name case skipped because the volume lacks those aliases; the
long-identity fixture skipped because the filesystem rejected a workspace
path over 1,024 characters. The build emitted the nonfatal Qt `VCINSTALLDIR`
warning. `git diff --check` and targeted whitespace checks passed. No real
project target execution occurred. BF-011E7B-H2 awaits independent Rogue
review; no owner acceptance is claimed.

Rogue independent verification: E7B/H/H2 reviewed actual public adapter and final reason mapping, noexcept fallback preserving native effects and independent uncertainty, original input provenance, actual phase and callback boundaries, locator budgets and verified stage evidence. Full serial VS2022 x64 Debug build exit 0, CTest 23/23 (13.39s), all 22 direct executables exit 0, public contract 9/9, diff and targeted whitespace passed. Prior raw-NUL manifest fixture failure remains unexplained but did not recur; diagnostics retained. Long paths/DOS 8.3 skipped; case-sensitive directories, deterministic access denial, forced allocation, maximum payload, non-Windows untested; nonfatal Qt warning. E7B/H/H2 accepted as synchronous guarded Infrastructure creation API. E7C next: bounded read-only CLI creation recovery inspection using E4B, no mutation or historical authority; creation execution CLI and GUI/Runtime remain separate gates. No real project target execution.

#### BF-011E7C — read-only creation recovery CLI inspection (pending Rogue review)

Added the JSON-only `creation-recovery-inspect` operation over the existing
`RecoveryJournalStore::InspectCreationRecovery` API. It accepts an absolute
workspace and canonical uint64 decimal operation ID, derives only the
conventional artifact locators, and exposes only two lowerable aggregate read
caps. The schema projects all four statuses, 11 conclusions, 22 reasons, record
and object states, four evidence roles, separate record payload/full hashes,
workspace-identity digest, limits, and actual-versus-reserved metrics. It
omits absolute paths, raw bytes, and native diagnostic text. Complete status
does not imply successful creation or favorable evidence; the output explicitly
states that no authority or historical ownership is established. No resume,
rollback, deletion, cleanup, creation, or v1 behavior was added.

Process fixtures use isolated temporary workspaces and codec-generated
creation records for empty, intent-only, unpaired-stage, paired-stage,
paired-destination, conflict, content-mismatch, corrupt, wrong-workspace, and
cross-format observations. Assertions keep pair validation/final verification
separate, check both record digests and the workspace identity digest, and
cover zero and maximum IDs, invalid/duplicate options, both lower read caps,
missing-root identity nullability, no path/content disclosure, bounded
single-document JSON, and before/after workspace identity/content.
Serial VS2022 x64 Debug build exit 0; CTest 23/23 (13.61s); all 22 built
direct test executables exit 0; the CLI JSON subprocess suite passed. The build
emitted the nonfatal Qt `VCINSTALLDIR` warning. Tests ran on Windows; the
non-Windows unsupported-platform CLI branch was not run here. No actual project
workspace was inspected. BF-011E7C awaits independent Rogue review; no owner
acceptance is claimed. H verification: serial VS2022 x64 Debug build exit 0,
CTest 23/23 (14.22s), all 22 direct test executables exit 0, and the targeted
CLI process suite passed. The build emitted the nonfatal Qt `VCINSTALLDIR`
warning. Long-path and DOS 8.3 fixtures remain filesystem-limited; case-sensitive
directories, deterministic access denial, forced allocation, maximum payload,
and non-Windows behavior remain untested. No real project workspace was
inspected or target executed; no E6 historical mutation was added.

E7C-H correction (pending Rogue review): the creation action is now excluded
from generic workspace-search option insertion after its dedicated allowlist
is selected. Subprocess tests reject generic, journal, command-file, summary,
and fingerprint flags for creation inspection, and reject operation-ID/read-cap
flags for every existing action. Repeated JSON, workspace, ID, and cap options
also fail. Each test uses a nonexistent root and checks exit 2, bounded JSON
without a creation-inspection field or absolute path, and no root creation.

Rogue independent verification: E7C/H actual CLI parser dedicated allowlist and cross-command guard reviewed; 19 independent invalid-argument invocations exit 2 with no inspection field and nonexistent temporary root remained absent. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (14.17s), all 22 direct executables exit 0, diff and targeted whitespace passed. E7C/H accepted as read-only CLI creation recovery interface. No historical ownership or recovery mutation, no real workspace inspection. E8A next: read-only desired-manifest reconciliation CLI preview and reviewed identity handoff; execution separately gated. BF-011F destructive/rename/symlink/relationship contracts remain separate. Prior intermittent manifest fixture failure not reproduced; long paths/DOS 8.3 limited, case-sensitive directories, deterministic access denial, forced allocation, max payload and non-Windows untested; nonfatal Qt warning.

#### BF-011E8A — read-only desired-manifest reconciliation CLI preview (pending Rogue review)

The new `reconcile-preview` JSON-only process path composes existing C1, physical scanner, C2, and C3 APIs. It validates the external manifest through the bounded file adapter, performs the normal detailed physical scan, builds the normal reconciliation preview, and asks C3 to perform its own fresh full read-only revalidation. It does not call the Runtime or physical executor and exposes no approval, selected-create intent, or mutation API. An in-workspace manifest remains part of the scanned physical scope and can be reported as an unmanaged extra.

The command accepts only absolute `--workspace`, absolute `--manifest-file`, and required `--json`. Duplicate, unknown, generic inspection, generation, recovery, and output-budget options are rejected before path IO. It uses the established default policies without lowering or changing them: C1 manifest cap 64 MiB, 16,384 declarations, 4,096 path bytes, 48 MiB per file, 256 MiB total desired content, depth 16 and 262,144 structural events; physical scan 16,384 entries, depth 256, 4,096 path bytes, 48 MiB per file, and 256 MiB aggregate content; C2 limits are emitted from the applied preview.

Schema v1 separates C1 validation, the initial scan, C2 reviewed preview, and C3 live revalidation. It includes exact raw-manifest BLAKE3, the C2 semantic fingerprint/version, a root identity digest over a domain tag and length-prefixed root version/path/physical ID, applied policy versions and limits, relative ordered evidence, categories/action counts, exclusions, diagnostics, and actual metrics. The workspace digest is a stable locator identity only, not authentication. File bytes are not emitted; only measured sizes and hashes are included. Absolute paths and native diagnostic text are omitted. If the manifest itself is inside the workspace, its physical observation is not hidden.

C1 performs one bounded manifest-file validation observation. `validatedFileObservationCount` is 1 only when a regular validated desired result was produced; `inputBytesRead` reports C1's actual read-byte metric, including any partial read on failure. C2 and C3 receive that same owned validated result; C3 rescans the workspace and rebuilds C2 but does not reopen the external manifest path. The raw provenance comparison therefore means the C2/C3 evidence carries the hash of those same validated bytes. The handoff binds one manifest observation and two workspace scan intervals, not the external manifest path after C1 returns. E8B must reopen the manifest and compare the newly validated raw identity and preview against the reviewed handoff before approvals.

Serialized output is capped at 1 MiB. `output.serializedBytes` is the exact physical stdout byte count including the platform newline; array sizing reserves the serialized count fields before selecting rows. Each mapped evidence array has a 4,096-row and 1 MiB retained-text cap; source, returned, and omitted counts reconcile, including C3 engine omissions. An upstream diagnostics omission is reported separately to avoid double-counting, and still prevents a reviewable handoff. When a stage did not run, its source count is `null` and returned/omitted are zero rather than invented evidence. Any omission marks the result `truncated` and `reviewableHandoff=false`. Exit 0 requires C3 `Match`, matching scope and exact raw provenance, and complete output. Exit 8 denotes changed/incomplete evidence or omissions; exit 7 remains blocked, unsupported, or unverifiable even if its JSON is also truncated; exit 2 denotes invalid arguments. C1 failure prevents the initial scan; an incomplete initial scan prevents C2/C3. These exit states communicate observation quality, never approval or authority.

Identity meaning is deliberately split: raw-manifest BLAKE3 changes with JSON formatting; the C2 fingerprint identifies semantic desired/observed evidence under its policy; root identity digest binds the workspace locator. C3 compares the reviewed C2 and exact raw provenance against a newly scanned bounded interval. A match does not establish native destination absence or freshness after return. Any later guarded operation must reread the exact manifest and independently rebuild evidence under its own native checks.

Isolated process coverage includes repeat determinism; formatting-only raw-hash change with semantic identity stable; physical additions and unmanaged-extra reporting; existing update candidates; an in-workspace manifest; malformed, relationship, and symbolic-link manifest states; a desired/current kind conflict; missing root; actual output truncation; exact stdout-byte accounting for small and near-cap output; C3 engine omissions and source-count consistency; blocked C2 plus truncated diagnostics preserving exit 7; valid/invalid JSON boundaries; payload/path nondisclosure; parser allowlist across generic inspection and recovery flags, duplicate and cross-command flags; and before/after fixture state to demonstrate no mutation. The first focused process run found an incorrect test expectation: a file created before a new CLI invocation is naturally included by both that invocation's initial and C3 scans. The assertion now expects a matching same-invocation scope and the C2 unmanaged-extra row. A second test-only issue assumed JSON output when the required `--json` flag was omitted; the process test now checks the existing fixed path-free exit-2 stderr convention instead. Focused process suite passes after both corrections.

The initial E8A implementation checkpoint awaited full verification and Rogue review. The corrective verification and exact coverage/limitations are recorded in BF-011E8A-H below. No real project workspace was previewed and no target was executed; no owner acceptance is claimed.

#### BF-011E8A-H — report accounting and serialization hardening (pending Rogue review)

`serializedBytes` now reaches a fixed point after all status/message/count fields are final and includes the platform newline. The array bounder reserves maximum decimal widths for returned/omitted counters and the serialized-byte field. A reconciliation-specific compact failure envelope is used if metadata still exceeds the bound; generic recovery compaction cannot replace the reconciliation report. Its blocked/unverifiable exit 7 remains 7 when output is also truncated; otherwise incomplete/changed/truncated output returns 8. Exit 0 requires the live `Match` status plus both exact scope and raw-provenance match flags.

Every evidence array has source, returned, and omitted counts. Source counts describe pre-CLI-mapping evidence: retained engine rows plus engine omissions for C1, initial-scan, C2, and C3 diagnostics or C3 path/exclusion sources, and the C2 preview vectors for entries/exclusions. Omitted counts combine engine omissions, earlier CLI row/text omissions, and final serialized-output omissions without double-counting. C3 upstream diagnostic omissions are a separate metric, not part of the live diagnostic array source count, but still suppress a reviewable handoff. Not-run source counts are `null`, with zero returned/omitted.

The C1 report records one completed file observation only when validation returns ready evidence; `inputBytesRead` remains the actual C1 byte metric. C2 and C3 reuse that same owned validated result. C3 performs the second workspace scan and preview rebuild, not a second read of `--manifest-file`; the raw-provenance comparison is over the same validated bytes. A later E8B must reopen the manifest and rebuild its own evidence before approvals.

Process regressions capture stdout to files and compare physical byte length with `serializedBytes` for the small report and a near-cap truncated report. Other fixtures verify C3 engine path-evidence omissions/count equality, every array's count equality, null counts when a stage did not run, blocked C2 with omitted diagnostics preserving exit 7, unsupported relationship/symlink validation, kind conflicts, the full generic/recovery option rejection matrix, and no workspace mutation. The earlier C1 raw-NUL intermittent failure did not recur in this run; its cause remains unknown.

Verification: serial VS2022 x64 Debug build exit 0; CTest 23/23 (17.48s); all 22 direct `*Tests.exe` programs exited 0 individually; the CLI process suite passed. Targeted whitespace scan found no trailing whitespace. The full build emitted the nonfatal Qt `VCINSTALLDIR` warning. DOS 8.3/alternate short-name cases skipped because aliases are unavailable on this volume; long-path, case-sensitive directory, deterministic access-denied, forced-allocation, maximum-payload, and non-Windows behavior remain untested. No real project workspace was previewed or mutated. BF-011E8A-H awaits Rogue independent review; no owner acceptance is claimed.

#### BF-011E8A-H2 — source-count and handoff correction (pending Rogue review)

Corrected source counts so pre-mapping CLI omissions are not added a second time. The isolated process fixture now has 4,300 source entries and asserts exact C2 and C3 source totals across the 4,096-row mapping cap, C3 engine omissions, and final JSON truncation. A private pure CLI-policy test covers upstream-only omission, native blocked/unsupported/unverifiable precedence, matching/changed/incomplete outcomes, and handoff refusal for omitted or initially ineligible evidence. Output bounding preserves initial handoff eligibility monotonically and treats C3 upstream diagnostic omission as truncation without folding it into the diagnostic array count. Native blocked, unsupported, and unverifiable outcomes keep exit 7 with omissions; changed/incomplete or otherwise matching-but-truncated reports use exit 8.

Verification: full serial VS2022 x64 Debug build exit 0; CTest 23/23 (19.63s); all 22 direct `*Tests.exe` programs exit 0 individually, including the CLI subprocess fixture; `git diff --check` exit 0; targeted trailing-whitespace scan clean across seven edited files. The build emitted the nonfatal Qt `VCINSTALLDIR` warning; the focused CLITests compile also emitted the existing `std::filesystem::u8path` deprecation warning. Long-path/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows behavior remain untested. The earlier raw-NUL manifest intermittent failure remains unreproduced and unexplained. No real project workspace was previewed or mutated. BF-011E8A-H2 awaits Rogue independent review; no owner acceptance is claimed.

Rogue independent verification: E8A/H/H2 actual source arithmetic, engine versus CLI omission counts, monotonic handoff eligibility, upstream diagnostic omissions, and blocked status priority reviewed. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (19.00s), all 22 direct executables exit 0, diff and targeted whitespace passed including private CLI policy header. The H independent raw process stdout exact 8688/8688 bytes and H2 real 4300-entry fixture/pure policy tests verify corrected accounting. E8A/H/H2 accepted as read-only C1/C2/C3 CLI preview with one validated manifest observation and two workspace scans, not execution authority. E8B1 next: opt-in selected E2 read-only handoff and strict expected-identity comparison foundation; actual CLI creation execution E8B2 separately reviewed. Long paths/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning, earlier intermittent manifest failure unreproduced. No real project workspace previewed or mutated.

#### BF-011E8B1 — selected E2 review handoff and typed expected-identity foundation (pending Rogue review)

`reconcile-preview` accepts one optional `--select-create <exact-relative-path>`. The parser uses the shared E2 safe-path predicate before filesystem access and rejects duplicate or cross-command uses. The generic invocation is unchanged. After the normal single C1 file observation, initial C2 scan/preview, and C3 fresh workspace scan/rebuild report an exact match, the command calls the pure `ExactFileCreationIntentPreparer` with its default limits. It does not reread the external manifest. Selection must identify one exact desired regular-file `CreateCandidate`; update candidates, directories, extras, case mismatches, unsafe paths, conflicts, and unready evidence do not produce a Ready selection.

The optional JSON object reports the exact selected relative path and logical ID, regular-file kind, desired byte size/hash (including empty and binary content), E2 identity, raw-manifest and C2 semantic hashes, applied desired/C2 policies and limits, deferred-scope counts, and bounded ordered parent path/physical-ID observations. `preimage.requiredState=absent` is requested preimage semantics. `snapshotObservation` is populated only from a successfully prepared typed E2 intent; it is `null` when E2 did not run or failed, and `not_observed_in_snapshot` for a Ready create intent. `nativeAbsenceVerified` remains false. No desired bytes, absolute paths, operation ID, approval token, or authority are returned. Parents participate in the same deterministic output-array budget and counts; any omission, other evidence truncation, upstream diagnostic omission, or initially ineligible preview prevents both general and selected handoff reviewability. If C3 matched but E2 preparation fails, the top-level message reports selected-intent failure without recasting C3 as failed. This is a review summary, not native evidence or a reusable capability.

The private pure E8B2 foundation compares a newly prepared typed E2 result with required expected raw-manifest, C2 semantic, and E2 hashes plus the exact relative selection. Missing hashes, moved/unready evidence, changed identity/path, or non-default applied policies fail. JSON fields are not accepted as expected authority. E8B2 must reopen the manifest, rebuild the full eligible C1/C2/C3 result and selected E2 intent, compare all three expected identities before requesting any approvals, then obtain the six explicit interactive approvals and call the public guarded Store operation. It must not auto-initialize protected metadata/journal directories or route through Runtime. No E8B2 command, approval, mutation, or execution path is added here.

Isolated process coverage includes stable repeated E2 identity, path/content/raw-format identity changes, empty and escaped-NUL desired content, root-level and nested selected files, exact-case and unsafe/duplicate selection, existing update/directory/unmanaged-extra/missing-parent/unsupported-evidence refusal, null observation for failed or unrun E2, no payload/absolute-path disclosure, parent identity output, truncation suppressing selected reviewability, cross-command option rejection, and unchanged workspace contents. A 665-byte relative parent chain exercised the long nested-path route; larger maximum-path/UNC variants and DOS 8.3 aliases remain untested. Pure typed comparison tests cover changed, missing, and present-but-empty expected hashes, exact path, default-policy mismatch, unready and moved-from evidence. Full serial VS2022 x64 Debug build exited 0; CTest passed 23/23; all 22 built `*Tests.exe` programs exited 0 individually, including the CLI process suite; `git diff --check` and targeted trailing-whitespace checks passed. The build emitted the nonfatal Qt `VCINSTALLDIR` warning; the existing `u8path` deprecation warning remains. Case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows behavior remain untested. The earlier raw-NUL manifest intermittent failure remains unreproduced and unexplained. No real project workspace was previewed or mutated. BF-011E8B1 and H remain pending independent Rogue review.

E8B1-H verification: full serial VS2022 x64 Debug build exit 0, CTest 23/23 (26.05s), and all 22 direct test executables exit 0 individually. Added process assertions cover successful root-level/nested/empty/NUL selections and null snapshot observation when E2 fails or does not run; pure matcher tests reject present-but-empty raw, C2, or E2 hashes. `git diff --check` exited 0 and targeted trailing-whitespace checks were clean across all seven edited/new files. The build's Qt `VCINSTALLDIR` and existing `u8path` warnings are nonfatal. BF-011E8B1-H remains pending independent Rogue review.

Rogue independent verification: E8B1/H actual typed E2 selection, canonical path check, expected fingerprint matcher and complete report bounding reviewed. Failed/unrun E2 observation now null and only successful typed preparation exposes not_observed_in_snapshot; required absent is semantics not proof. Independently retested existing directory, valid new file, and undeclared file (exits 7/0/7, observation null/not_observed_in_snapshot/null, only valid selection reviewable, target absent). Serial VS2022 x64 Debug build exit 0, CTest 23/23 (25.72s), all 22 direct executables exit 0, diff and targeted whitespace passed. E8B1/H accepted as read-only selected review handoff. E8B2 next: separate strictly interactive one-file creation CLI using exact fresh typed evidence and all six guarded Store approvals, no automatic recovery or legacy Runtime. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings and prior intermittent manifest failure unreproduced. No real project target executed.

#### BF-011E8B2 — public-Store interactive creation CLI (pending independent Rogue review)

Implemented a separate JSON-only `reconcile-create` process action. The parser requires the absolute workspace and manifest paths, exact canonical selected create path, canonical uint64 decimal operation ID (zero included), three present nonzero BLAKE3 expected identities, and `--json`. It rejects repeated, malformed, unknown, generic, journal-override, force/yes, output-control, and other-command options before path IO. Noninteractive invocations are rejected before manifest/workspace reads even when stdin contains affirmative text. The existing read-only `reconcile-preview` handoff is not parsed as authority.

The command creates one owned C1/C2/C3/E2 evidence bundle from one external manifest observation and two bounded workspace scan intervals, verifies the typed raw-manifest, C2 semantic, and selected E2 fingerprints and exact path, and requires the full bounded preview projection to remain eligible. It calls `RecoveryJournalStore::CreateRegularFileWithRecovery` once with six distinct synchronous callbacks: batch, selected file, protocol, phase-one publication, phase-two publication, and install. Callbacks validate the immutable phase view and prompt once for that phase. They display bounded identities, desired size/hash, deferred scope, locators, resource reservations, and phase-available record/stage facts; they never display absolute native paths or raw content. Invalid/denied/throwing input fails closed. The conventional protected journal directory is not initialized automatically.

The report preserves Store historical progress independently from final verification and distinguishes confirmed artifacts from possible effects, the owned target stage from its former name, and reserved caps from observed metrics. It exposes no raw bytes, absolute paths, handle/session, or reusable approval. It remains bounded to 1 MiB and is mapped from actual Store evidence; an exception after the Store call uses a conservative fixed-size uncertain report. Exit codes separate invalid arguments (2), interactive requirement (5), pre-effect denial (6), pre-effect block/failure (7), and partial/uncertain effects (8); only a complete Store report plus all six observed approval callbacks exits 0.

The isolated in-memory CLI fixture uses the actual public Store operation for binary NUL-bearing creation, verifies the installed bytes and two retained recovery records through the read-only inspector, and checks all six prompt views. Additional fixtures cover explicit denial and EOF at every approval boundary, expected raw/C2/E2 mismatch, raw formatting change, C2 drift, missing journals, occupied deterministic artifact name, noninteractive refusal before IO, operation ID zero and maximum-decimal parsing, malformed/duplicate/cross-command flags, no automatic overwrite or initialization, and output disclosure/bounds. No real project target was executed. E8B2 remains pending independent Rogue review; E6 historical ownership-based rollback, deletion, resume, and cleanup remain unsupported/manual-only.

BF-011E8B2-H narrows report and prompt failure handling. Output-size and projection exceptions now use the same fixed 8 KiB stack-buffer writer with no post-Store JSON allocation. It reports known native status, reason, phase, denial, approval counts, each P1/P2 temporary/publication/pin fact, stage/install progress, final names/chains, handle release, and confirmed versus possible mutation. If Store returns no result, workspace change is explicitly unknown and possible mutation remains true. A stream failure is not followed by a second JSON document; a partial physical write cannot be guaranteed to yield valid JSON. Summary counts are mutually exclusive: completed requires a successful native report, all six callback invocations, and exact returned operation/provenance/selection identity; an attempted noncompleted operation is failed, not unexecuted. A report-only failure may retain completed=1 when native completion is verified, while returning exit 8 for incomplete reporting. Prompt write/flush failure stops before reading approval input and is reported as a bridge failure. Each phase also checks stable intent-record size/digests and deferred scope; phases five and six must retain identical stage ID/content and P2 size/digests, with codec limits matched to the applied operation caps.

Focused tests directly exercise the private fixed-buffer fallback with P1 temporary-only progress, P2 uncertainty, confirmed install followed by failed final verification, unknown rename outcome, pre-effect block, later denial, verified native completion with report loss, and unavailable Store result. A failing approval-output stream proves affirmative input remains unread. A partial stdout write after successful Store execution verifies only one write attempt occurs and the created file plus recovery pair remain. Private evidence-snapshot tests reject cross-phase record/stage/deferred/codec drift. BF-011E8B2-H remains pending independent Rogue review.

Verification after BF-011E8B2-H corrections: full serial VS2022 x64 Debug build exited 0; CTest passed 23/23 (37.86s); all 22 direct test executables exited 0 individually; and the CLI JSON process suite passed. `git diff --check` and targeted whitespace checks passed. The build emitted the nonfatal Qt `VCINSTALLDIR` warning and existing `u8path` deprecation warning. Maximum path/UNC and DOS 8.3 behavior, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows behavior remain untested; prior raw-NUL validator intermittency remains unexplained and unreproduced. No GUI, Runtime, DSL, v1 recovery, or historical mutation behavior was changed for this CLI gate. E8B2-H awaits independent Rogue review; no owner acceptance is claimed.

##### BF-011E8B2-H2 — final report transport and message correction (pending Rogue review)

The normal bounded JSON writer and fixed emergency writer now explicitly flush once after their single write. Success requires both the write and flush to leave the stream good; a write or flush failure returns exit 8 without retrying or appending another document. This reports stream write/flush success only, not durable delivery. The returned CLI summary retains a native verified completion count if only reporting failed. If the Store returns no result, the fallback keeps the operation counts planned=1/failed=1 and reports unknown native identity and mutation outcome; it does not claim a returned-identity comparison failed. Known native fallback output now distinguishes the Store's own uncertainty bit from aggregate publication and installation uncertainty.

Failure messages distinguish internal approval/report bridge failures from user denial and report pre-effect partial failures as having no workspace effects observed or reported, rather than claiming confirmed or uncertain effects. Tests use full-accepting output buffers whose sync returns failure or throws; both the normal report and fixed fallback stop after one write and one sync attempt. The public CLI fixture confirms the file and two journal records remain after a final flush failure while exit 8 and the native completed count are preserved. Existing partial-write coverage remains. Full serial VS2022 x64 Debug build exit 0; CTest 23/23 (31.20s), including the CLI process suite; all 22 direct test executables exit 0 individually. `git diff --check` and targeted whitespace checks passed. The nonfatal Qt `VCINSTALLDIR` warning and existing `u8path` deprecation warning remain. Long path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows remain untested; the prior raw-NUL manifest intermittency remains unexplained and unreproduced. No real project target was executed. E8B2-H2 awaits independent Rogue review; no owner acceptance is claimed.

Rogue independent verification: E8B2/H/H2 actual shared single-write/explicit-flush helper, preserved native completion and separate transport failure, no retry after partial write, no-result unknown identity/uncertainty and counters, truthful no-effect messages, typed preflight and six phase-bound approvals reviewed. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (31.84s), all 22 direct executables exit 0, diff and targeted whitespace passed. Failing and throwing sync fixtures preserve exact target and recovery pair; no durable delivery promise. E8B2/H/H2 accepted as strictly interactive reviewed one-file creation CLI on supported Windows policy. BF-011E guarded creation and read-only inspection complete within their documented scope; no historical deletion/rollback/resume/cleanup, no legacy Runtime/GUI integration. BF-011F1 next is source-based read-only design assessment for additional resource operation contracts, no mutator or new execution authority. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings and prior intermittent raw-NUL manifest failure unreproduced. No real project target executed.

## BF-011F1 — additional resource operation contracts (assessment only; accepted)

This source-based assessment changes documentation only. It does not enable a mutation, invoke the legacy Runtime, or inspect or execute a real project. BF-011F is separate from accepted D3 existing-file replacement and E7 guarded single-file creation. E6 remains manual-only: historical automatic deletion, rollback, resume, and cleanup are unsupported.

### Observed implementation boundaries

The domain model declares `Directory`, `File`, and `SymbolicLink` in `Domain/include/BootstrapForge/Domain/Models/ResourceKind.hpp`; `OperationKind` also names `Create`, `Delete`, `Update`, `Move`, `Rename`, and relationship add/remove in `Domain/include/BootstrapForge/Domain/Operations/OperationKind.hpp`. These enum values do not establish safe implementations. The older `Engine/src/Planner/ArchitecturePlanner.cpp` turns kind changes into delete-plus-create, while the newer C2 preview deliberately reports file/directory kind mismatches as `Conflict`. `Engine/src/Execution/ExecutionExecutor.cpp` dispatches the legacy operations; its Move/Rename route is unsupported. `Infrastructure/src/Execution/PhysicalExecutionBackend.cpp` uses `create_directories`, truncating streams for create/update, recursive `remove_all` for directory deletion, path-based symbolic-link operations, and a plain-text relationship store. `Runtime/src/main.cpp` wires the legacy loader, scanner, reconciler, scheduler, executor, and `PhysicalExecutionBackend`; it has no review/approval gate. Separately, `Infrastructure/src/Generation/GenerationExecutor.cpp` already has generation-plan actions for directory creation/reuse, walks components while refusing links/reparse points, and creates missing components one at a time; its file/removal operations use generation-specific preview and callbacks. `Client/src/Generation/GenerateDialog.cpp` calls that executor after its own confirmation and per-file callbacks. This is useful precedent for visible parent planning, but not a reconciliation authority: its `GenerationPlan`/preview does not carry C1/C2/C3 evidence, E5 creation records, or D3's journal binding. No guarded reconciliation or creation Store call was found under `Client/`.

The newer read-only path has stronger typed limits and evidence. `DesiredManifestValidator` accepts file/directory declarations but reports relationships and symbolic-link intent unsupported (`Infrastructure/src/Validation/DesiredManifestValidator.cpp`, `Application/include/BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp`). `PhysicalFilesystemScanner::ScanDetailed` returns bounded complete/incomplete/blocked/unsupported evidence, binds physical identities, pins/revalidates its observed scope, and excludes reparse/protected scope (`Infrastructure/src/Filesystem/PhysicalFilesystemSnapshot.cpp`). `ReconciliationPreviewBuilder` exposes `Unchanged`, `CreateCandidate`, `UpdateCandidate`, `UnmanagedExtra`, and `Conflict`; missing desired nodes can include directories, file content differences become update candidates, kind/path/excluded-scope collisions block, and current-only entries are informational unmanaged extras (`Infrastructure/include/BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp`, `Infrastructure/src/Reconciliation/ReconciliationPreview.cpp`). C3 is a fresh read-only scope comparison, not a lock or post-return freshness guarantee.

The accepted execution surfaces remain intentionally narrow. D1 and `RecoveryJournalCodec::PrepareReplacementBatchRecord` describe changed existing regular-file bytes; D3 `RecoveryJournalStore::ExecuteExistingFileReconciliationWithJournal` verifies and replaces existing regular files only. E2/E3/E4/E5 describe one selected regular-file create under already existing observed parents, with a distinct two-record creation protocol; E7 exposes one synchronous, six-approval Store call, and E7C/E4B inspection is read-only. `RecoveryJournalStore::CreateRegularFileWithRecovery` is not a directory/tree mutator. V1 replacement records store original/proposed byte snapshots and do not encode an explicit absent preimage; using an empty original byte string would conflate absence with an existing zero-byte file. E4 creation records likewise bind one file stage, not a directory. Their hashes and physical IDs are unkeyed/current evidence, not durable authorship or future deletion authority. E4B `Complete` means the bounded inspection completed; none of its conclusions authorize installation, deletion, cleanup, or ownership.

Actual focused tests already establish useful read-only and guarded boundaries: `Tests/src/ReconciliationPreviewTests.cpp` (`TestMatchingCandidatesAndEmptyIntent`, `TestConflictsExclusionsAndForgedSnapshots`, `TestActualScannerAndNoMutation`); `Tests/src/PhysicalFilesystemSnapshotTests.cpp` (`TestReadHandlesRemainPinnedThroughFinalValidation`, `TestHardLinkDuplicateAndReadFailureAreNotComplete`, `TestSymlinkIsExcludedWithoutFollowingTarget`); `Tests/src/ExactFileCreationIntentPreparationTests.cpp` (`TestZeroByteRootLevelAndImplicitParents`, `TestNoMutationAuthorityAndMoveInvalidation`); `Tests/src/LiveExactFileCreationIntentTests.cpp` (`TestMissingParentIsNotLeafAbsence`, `TestParentReplacementAfterScanIsChanged`, `TestLeafCreatedAfterScanIsDetected`); and `Tests/src/JournaledReconciliationExecutionTests.cpp` (`TestNoOpAndCreateOnlyDoNotPublish`, `TestFailureAfterFirstReplacementReportsPartialProgress`, `TestAlternateDataStreamRefusal`). These tests do not cover the proposed directory, delete, rename, or relationship operations.

### Operation classifications and non-negotiable distinctions

| Situation | Correct present meaning | Required future contract |
| --- | --- | --- |
| No operation was requested | A request-layer `NotRequested`/`NotRequired` outcome; it says nothing about workspace state. | Do not label this as `Unchanged` or as a successful observation. |
| A valid preview requires no change | `Unchanged` or execution `NotRequired`, after the applicable evidence is valid. | No journal or writes; keep distinct from an unrequested operation and from failed observation. |
| Desired object absent from the scanned scope | `CreateCandidate` / `NotObservedInSnapshot`; not native proof of absence. | A live no-follow, alias-aware check under pinned root/parents is required immediately before any create. |
| Current object absent from desired declarations | `UnmanagedExtra`; informational, never a delete request. | A delete requires an explicit typed removal request and a declared authoritative scope; absence from a manifest or an empty manifest is not authority. |
| Valid operation kind not implemented (relationships, symlink, kind change, rename) | `Unsupported` or a blocking preview conflict, not success and not “no change.” | Keep out of the selected operation set until its own contract and tests are accepted. |
| Unsafe or unobservable target (incomplete scan, alias/reparse/hard-link ambiguity, changed parent, path collision) | `Blocked`, `Changed`, `Incomplete`, or `Unverifiable` as the evidence dictates. | Fail before the affected side effect; never downgrade to `NotRequested` or infer absence. |

Never infer ownership from matching content, a path/name, an unkeyed digest, a journal filename, or a historical file ID. Windows file IDs can be reused; hard links and short-name/case aliases complicate namespace identity; reparse points can redirect traversal; and an absent name cannot be pinned like an existing handle. E3/E5 observations describe bounded intervals, not a lock on the directory entry. A process interruption can occur between a durable record and a namespace operation, and the current store does not promise directory-entry power-loss durability. Existing ACLs are an environmental trust boundary, not authenticated provenance. After handles are released, E4B evidence is inspection only. Do not resume, delete, restore, or clean up from a historical match; retain manual resolution under E6.

### Recommended independently gated sequence

1. **F1a — pure directory and parent plan.** First represent exact selected desired directory candidates and all required implicit parent paths as a bounded immutable plan with canonical parent-before-child order. Bind C1 raw identity, C2/C3 scope identity and policies, exact paths, observed existing parent chain, selected operation, deferred creates/updates, and limits. An implicit parent must be visible as a planned operation, never a side effect hidden inside file creation. Mark present directories no-op; reject file ancestors, kind conflicts, protected/excluded paths, aliases, and unsupported evidence. This gate performs no native availability claim, approval, publication, or write. Add pure tests for ordering, shared parents, duplicates/ancestor/case conflicts, missing-vs-unobserved, stable identity, caps, and move invalidation.
2. **F1b — read-only native directory binding.** Reuse the private verified root/relative-parent open and bounded directory enumeration helpers from E3/E5; do not add a second pathname traversal. Verify each existing parent against scan physical identity and exact spelling, and probe each planned absent directory component without following links. Missing parent is a planned candidate, not proof that its descendants are safely creatable. Return interval evidence only and release pins before public return; no mutation or execution authority. Stop if exact case/alias enumeration, same-volume identity, or parent correspondence is unavailable. Tests should replace parents, introduce competing case/short-name aliases, and exercise missing/occupied components in isolated fixtures.
3. **Separate existing-file update CLI integration.** C2 already reports `UpdateCandidate`, and D3 already supplies the guarded Infrastructure call, but the current CLI has preview and create commands, not an update command. After the non-mutating F1a/F1b directory planning/binding gates, this is likely the smallest useful execution slice: it reuses the accepted D3 operation and journal format rather than adding a new operation or record format. Keep it update-only; creates remain deferred, extras informational, and deletes/renames unsupported. Review the CLI adapter separately and do not route through Runtime or `PhysicalExecutionBackend`.
4. **F1c — one exact directory create, only after F1a/F1b acceptance.** The first new directory write gate should create one explicitly selected directory leaf under a pre-existing pinned parent, using a relative exclusive create/no-replace native primitive. No recursive `create_directories`, no implicit parent creation, no follow/reparse, and no overwrite. Bind approval to the exact path, parent/root identities, absent observation interval, scope/policy, and deferred work. A directory has no file payload, so do not fabricate a zero-byte file record or reuse E4's stage-ID format. If persistent operation evidence is required, define a distinct versioned directory-create record and inspector; the pre-create intent and post-create identity have a crash gap and still cannot prove historical authorship. If no such record is approved, the contract must explicitly promise no historical recovery and no automatic cleanup. A later F1d may add a bounded parent-first set, with every parent operation explicit, all approvals before effects, and truthful partial progress; it must not silently expand F1c into recursive creation.
5. **Deletion, rename/move, kind changes, links, and relationships stay separate.** Do not enable them as a combined “reconcile all” mode. A future exact-file removal needs an explicit selected delete intent, complete native identity/content/parent checks, separate approval, and an explicit absent-after state in any recovery format; v1's empty bytes cannot mean absence. Start with one regular file only if a separately reviewed record/inspection contract exists. Directory deletion must never use `remove_all`; even an eventual empty-directory removal needs complete descendant/alias proof and a nonrecursive native empty check. Rename/move needs source identity plus a distinct absent destination, both parent chains, same-volume/no-replace semantics, and a separate case-only rename design; do not model it as delete-plus-create. Kind changes remain `Conflict`. Symlink/reparse operations need link-object-only no-follow semantics and separate target containment rules. Relationships need bounded versioned storage and endpoint-delta identity; the legacy plain-text store is not that contract.

Every later write gate must preflight combined scan/read/write/metadata/diagnostic/handle limits before effects, collect all operation-specific approvals before publication or target changes, use isolated temporary fixtures, and report confirmed versus possible effects, residuals, and retained evidence on the first failure. No gate can promise multi-operation atomicity, immunity to races after handles close, or power-loss durability without a separate platform proof. Stop at read-only planning if the required no-follow/no-replace primitive, complete alias check, bounded journal representation, or truthful failure accounting cannot be established.

**Status:** BF-011F1 was accepted after independent Rogue source review as a design assessment. F1a and F1b have passed Rogue verification as read-only planning/binding gates. F1c now has a single-leaf implementation and focused verification recorded below; it remains pending Kyle's acceptance. F1d and later sequence items remain proposed scopes until selected. No real project target was executed. Known untested native limits remain: maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows; nonfatal Qt/u8path warnings and the prior intermittent raw-NUL fixture failure remain as previously recorded.

## BF-011F1a — pure selected-directory closure plan (accepted)

`ExactDirectoryCreationPlanPreparer::Prepare` is now a separate pure Infrastructure contract from E2's regular-file intent (`Infrastructure/include/BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationPlanPreparation.hpp`, `Infrastructure/src/Generation/ExactDirectoryCreationPlanPreparation.cpp`). It accepts validator-owned C1 evidence, a Ready C2 preview, and one exact selected relative directory path. It never scans, opens, probes, publishes, or mutates the filesystem; the result reports `NativeIoPerformed == false`, and neither the move-only plan nor the separate no-op value has execution authority.

The preparer proves the selected path is either an explicit C1 directory declaration or an exact implicit directory ancestor required by a declared C1 resource. It checks exact C1/C2 spelling, directory kind and explicit/implicit provenance, raw-manifest correspondence, C2 fingerprint/version, root identity, applied C1/C2 policies and limits, and selected ancestor rows. It orders the selected directory and its required directory prefixes parent-first. Existing C2 directories carry their observed physical IDs; a missing directory has required semantic preimage `Absent` but only snapshot observation `NotObservedInSnapshot`. Once an ancestor is a create candidate, each descendant is marked `DependentCreateCandidate` and has no observed parent ID. These are C2 plan facts, not native absence evidence. An exact selected directory whose complete closure is `Unchanged` yields `NotRequired` with a distinct snapshot no-op object and no executable plan. Unsafe, conflicting, missing, incomplete, unsupported, moved-from, or inconsistent evidence fails closed.

Only the selected closure enters the plan. Other directory/file create candidates, updates, unchanged entries, and unmanaged extras have exact non-overlapping deferred counts; C2 exclusions are counted separately and remain bound through the C2 fingerprint. A versioned, length-delimited BLAKE3 identity has its own `ExactDirectoryCreationPlan/v1` domain and binds raw C1 identity, C1 policy, C2 identity/version, root physical/canonical identity, scan and preview policies/limits, plan limits, selected path, ordered row provenance and observed identities, and deferred counts. It is deterministic integrity/binding evidence, not authentication, live freshness, approval, or mutation authority.

Caller-lowerable hard limits are 4,096 path bytes, 255 component bytes, 32,768 preview entries, 256 parent directories, 256 plan rows, and 1 MiB each for retained metadata text and canonical identity bytes. The selected closure, including its leaf directory, must fit the reviewed scanner `MaxDepth`; the selected-only path/component limits do not reject unrelated valid C2 rows. Deferred rows are checked against C2's path profile and applied preview bound, with scanner path/depth bounds applied to rows that carry current native objects. `PreviewEntriesExamined` counts rows actually visited by the full validation/partition pass; the available row total is separately `DeferredScope.PreviewEntries`, and early preflight failures do not report unvisited rows as examined. Metadata metrics count retained text only, not allocator overhead or measured peak allocation. A no-op measures only the fields it retains, while its plan-row counters remain zero. The implementation uses bounded fixed-size transient views before allocating owned output; allocation failure returns an incomplete typed result without a partial plan. A Ready plan also requires a nonempty identity and internally consistent entry, disposition, provenance, deferred-count, and cap metrics. No new journal format or native handle API was introduced.

`Tests/src/ExactDirectoryCreationPlanTests.cpp` uses the actual C1 validator and C2 builder over synthetic snapshot DTOs and performs no filesystem IO. It covers root/nested closure, mixed explicit and implicit parents, dependent descendants, existing-directory no-op, deferred action partition, raw/scope/limit identity changes, deterministic identity for equivalent source ordering, moved/unsupported/conflicting/mismatched evidence, unsafe and case-mismatched paths, exact and over-depth selection, selected-only path caps with longer deferred C2 rows, actual row-visit metrics, and exact/one-under preview, plan, parent, path, metadata (including nested no-op), and canonical caps. The serial VS2022 x64 Debug build exited 0; CTest passed 24/24; all 23 built `BootstrapForge.*Tests.exe` programs exited 0 individually. Qt's `VCINSTALLDIR` deploy warning remains nonfatal. No real workspace was inspected or mutated. F1a is accepted after independent Rogue review; F1b read-only native absence/parent binding and F1c exclusive single-directory creation remain separate gates. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows remain untested; nonfatal `u8path` warning and prior intermittent raw-NUL fixture failure remain as previously recorded.

Rogue independent review: F1 assessment checked against actual legacy planner/executor/backend/Runtime, C2 implicit-directory and candidate/conflict state, E2 existing-parent constraints, GenerationExecutor separate path-based directory handling, and absence of guarded Store integration in Client. Both documentation files pass targeted whitespace and git diff --check exit 0. F1 accepted as documentation-only design, no new mutation authority. F1a next: pure canonical selected-directory plan including explicit required missing ancestors, no native absence or execution. F1b may probe only the first absent component reachable from a verified existing parent; descendants behind an absent parent remain not observable, not verified absent. Separate D3 update-only CLI after F1a/b; new directory mutation separately gated. No build/tests required for this docs-only review; no real project operations.

Rogue independent verification: F1a/H actual selected closure depth including selected component, selected-only path caps, deferred C2 path/scan policy, actual full-partition row visits, exact no-op metadata and nonempty canonical identity/metrics reviewed. Serial VS2022 x64 Debug build exit 0, CTest 24/24 (30.41s), all 23 direct executables exit 0, diff and targeted whitespace passed. F1a/H accepted as pure selected-directory closure planning (including a distinct snapshot no-op), no native observation or execution authority. F1b is a separate gate: fresh C1/C2/plan provenance and read-only native root/existing-parent binding; only the first reachable missing component may receive native absence evidence, dependent descendants are not probed, and all handles are released before return. D3 update-only CLI and F1c single-directory mutation remain separate. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows remain untested; nonfatal Qt/u8path warnings and prior intermittent raw-NUL fixture failure unreproduced. No real project target executed.

## BF-011F1b — read-only selected-directory native binding (Rogue-verified)

`LiveExactDirectoryCreationBindingPreparer::PrepareSelectedDirectory` is declared in `Infrastructure/include/BootstrapForge/Infrastructure/Generation/LiveExactDirectoryCreationBinding.hpp` and implemented in `Infrastructure/src/Generation/RecoveryJournalStore.cpp`. It accepts actual validator-owned C1 evidence, a Ready C2 preview, workspace root, exact selected relative directory path, and bounded limits. It rebuilds F1a against the reviewed evidence and one fresh full `ScanDetailed`/C2 preview under the same applied scan and preview policies. Raw-manifest hash, root physical/canonical identity, C2 semantic fingerprint/version, policies/limits, F1a identity, selected closure, and deferred scope must match. Caller evidence is checked again after the scan and private fixture boundaries. A matching `NotRequired` plan returns a separate no-op after the fresh scan without native root binding or an existence/absence claim.

For a Ready plan it reuses E3's private no-follow root/relative-directory opens, physical IDs/final paths, bounded alias-aware enumeration, and open-only native name probe. Each existing directory prefix is pinned in order and checked against fresh C2 spelling and ID, same-volume identity, and the complete parent chain. It enumerates/probes only the first reachable `CreateCandidate`. Two bounded listing passes bracket two exact-name native probes; only `STATUS_OBJECT_NAME_NOT_FOUND` establishes absence of that name. Any file, directory, reparse point, case/short-name alias, changed listing/parent, or ambiguous native error fails closed. Descendants behind the first missing component are `DependentOnUnobservedParent` and are never opened or enumerated. All native handles are released before return. The result is interval evidence only, has no execution authority, does not lock the absent name, and makes no freshness claim after return.

Preflight preserves the reviewed scan policy and reserves one fresh scan up to the reviewed per-scan cap, with a caller-operation ceiling of 256 MiB; the earlier C2 scan is caller evidence rather than IO by this call. A Ready plan reserves two listing passes and two native name probes. Per-pass limits are 16,384 entries, 64 MiB parsed record spans, and 1,024 query calls; aggregate limits are 32,768 entries, 128 MiB parsed spans, 2,048 calls, and 128 MiB of 64 KiB query-buffer capacity. Scanner/native peak and retained handle bounds, identity text, and diagnostics are also reserved. Parsed spans and buffer capacity are not OS-reported transfer bytes because `GetFileInformationByHandleEx` has no returned-byte count; handle figures are source-derived reservations, not runtime telemetry. `IdentityTextBytesRetained` counts exact strings in available public reviewed/observed identity bindings, not allocator capacity or plan text. Observed identity is absent until fresh C2/F1a correspondence succeeds. Fresh-scan root identity match, native root-open attempt, and verified native root binding are distinct facts. Diagnostic paths are retained only when they exactly match a safe validated plan path; unsafe/unvalidated input is omitted and counted. The no-op reserves no listings or probes. Insufficient and one-under limits fail before the fresh scan or absence probe.

`Tests/src/LiveExactDirectoryCreationBindingTests.cpp` uses unique isolated roots with actual C1/C2 evidence. It covers root/nested parents, multiple missing components with only the first probed, no-op semantics, post-scan file/directory/reparse competitors, a competitor between absence probes, a case-fold alias with an interior-space path, parent replacement, moved C1/C2 evidence, root replacement after scan, unsafe diagnostic path suppression, scope drift before fresh match, typed `bad_alloc`/unexpected exception handling at the final-probe boundary with pin release, exact retained identity accounting, exact and one-under scan/list/probe/query-buffer limits, and no mutation/outside-target traversal. The directory-symlink fixture succeeded on this host. The serial VS2022 x64 Debug build exited 0, CTest passed 25/25, all 24 direct test executables exited 0, and the F1b suite reported 19/19. `git diff --check` and targeted whitespace checks passed. The injected `bad_alloc` exercises the catch boundary, not allocator failure injection. No real project workspace was inspected or mutated. F1b is Rogue-verified; F1c directory mutation, D3 update CLI, destructive/rename/link/relationship scopes, and CLI/GUI/Runtime integration remain separate. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, actual allocator failure, maximum payload and non-Windows remain untested; Qt/u8path warnings and the earlier intermittent raw-NUL fixture failure remain recorded.

Rogue independent verification: F1b/H actual prepared wide leaf/open-only probe exception boundary, safe validated relative diagnostics, observed identity from fresh typed F1a and exact identity retention, policy reasons and native root observation separation reviewed. Serial VS2022 x64 Debug build exit 0, CTest 25/25 (28.72s), all 24 direct executables exit 0, diff and targeted whitespace passed. F1b/H accepted as read-only directory binding; only first reachable absent name is probed, no dependent probes, no retained handles or execution authority. Actual forced allocation failure remains untested (private hook exceptions exercised). Next separate D3 existing-file update CLI integration, beginning with F2a read-only complete batch review handoff, then F2b explicit interactive execution. F1c directory mutation remains separately gated. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings and prior intermittent raw-NUL fixture failure unreproduced. No real project target executed.

## BF-011F2a — read-only D3 existing-file update batch handoff (pending independent Rogue review)

Source review and implementation reuse `LiveExistingFileReplacementPreparer::PrepareExistingFileUpdates` and its typed `PreparedRecoveryJournalReplacement`/D1 provenance rather than deriving a batch from CLI JSON or implementing another scanner. `reconcile-preview --review-updates --json` is opt-in, mutually exclusive with `--select-create`, and covers all current regular-file update candidates in canonical D1 order. It reports the exact target relative paths, logical IDs, observed physical IDs, original/proposed default-stream sizes and raw BLAKE3 hashes, actual D1 batch identity, v1 payload and encoded digests when available, policy/limit provenance and deferred scope. It never emits contents, absolute native paths, the journal's path-bearing workspace identity, approval, an operation ID, or execution authority. Creates remain deferred and unmanaged extras informational. An actual D2A `NotRequired` result has no D1 identity and is not reviewable as an update operation.

The CLI reads the external manifest once into owned C1 evidence. It performs the initial C2 scan, C3 revalidation scan, and a separate D2A scan; the output states all three, without claiming D2A is C3 or that the workspace is atomic/fresh after return. Bounded row/text/output omission, any incomplete C1/C2/C3/D2A evidence, or a failed typed raw/C2/D1 identity comparison prevents reviewability. The preview does not initialize `.bootstrapforge`, publish a journal, request approval, or call the legacy Runtime/backend. V1 records cover exact default-stream replacement bytes and do not represent ACL/timestamp/attribute/ADS restoration.

Isolated tests cover single and multiple targets, binary/NUL data, stable D1/v1 identities, raw formatting changes, changed target scope, no-op/create-only, deferred work, expected identity mismatch and moved evidence, bounded output, strict flag isolation, exact process output length, and unchanged targets/no metadata directory. The serial VS2022 x64 Debug build and full CTest/direct executable results are recorded with this pending implementation for Rogue verification. F2a adds no mutation authority. F2b interactive execution remains separately gated: it must use the public guarded D3 Store API, reread and match expected provenance, require explicit per-operation approvals, preserve partial/uncertain reporting, and never route through Runtime. F1c directory creation and destructive/rename/link/relationship operations remain separate.

Earlier BF-011F2a verification: full serial VS2022 x64 Debug build exit 0; CTest 25/25 (38.32s); all 24 built direct test executables exited 0 individually; the CLI process suite passed. The raw-NUL file-adapter case failed once in that prior run and passed on focused/full reruns; its cause remained unresolved.

#### BF-011F2a-H — metric availability and typed-provenance correction (pending independent Rogue review)

D2A now records scan and rebuilt-preview attempt/availability separately, and candidate-classification completion and actual rows visited separately. The immutable result retains the exact requested D2A limits even for failures. CLI fields are null until the corresponding metric boundary has been reached; a returned scan or preview can still have metrics when later root/policy checks fail. The report keeps the original reviewed C2 identity and partition in `deferredScope`, and the D2A fresh identity and separately observed action counts in `observedIdentity`/`freshD2aScope`. Fresh unchanged and conflict values are counts of rows actually classified, so `classificationComplete` determines whether they cover the whole rebuilt preview. The reviewed unchanged/conflict counts are not overwritten. A Ready or `NotRequired` bridge now requires exact D1/v1 record and ordered target correspondence, root and workspace identity linkage, nonempty hashes, default applied scan/preview/D1/D2A limits and policy versions, action-count consistency, and complete target verification. Invalid internal Ready/no-op projections remain non-reviewable and map to `unverifiable`.

Manifest reporting now calls `manifestValidatedEvidenceObservations` the count of available validated C1 evidence. The CLI does not claim an underlying file-read attempt count because the validator API does not expose one: `manifestFileReadAttemptCount` is null; `manifestInputBytesRead` reports the validator's actual byte metric. No second manifest observation is claimed.

The existing raw-NUL file-adapter failure message now includes only bounded diagnostic codes and safe details. A 20-run serial direct campaign passed 20/20; the failure remains unexplained and unreproduced in that campaign, and no production validator retry or speculative change was made. Final serial verification after the report/identity corrections: build exit 0, CTest 25/25 (38.14s), and all 24 direct test executables exited 0 individually. A temporary conflict fixture was rejected by the real C2 review builder before D2A classification and was removed rather than weakening that precondition. The retained tests assert completed Ready/`NotRequired` category accounting and early metric availability. F2a remains read-only and pending independent Rogue review. No real project target was inspected or executed.

#### BF-011F2a-H2 — canonical mixed-case D1 target ordering (pending independent Rogue review)

The typed matcher had compared adjacent D1 targets with case-sensitive byte ordering even though D1 and the v1 codec use ASCII-folded ordering with exact spelling as the tie-break. A shared internal comparator now supplies that existing policy to D1 preparation, v1 codec order validation, and the read-only CLI typed matcher. The matcher remains strict: exact target-to-record path correspondence is required, the order must be canonical, and folded duplicate destinations are rejected. The D1 identity encoding and ordering semantics did not change.

`CLITests` constructs actual typed D2A/D1 evidence for root and nested `a.txt`/`B.txt` updates, confirms the typed expected-identity matcher accepts it, and checks the exact D1/v1 order. The compiled CLI process fixture checks `a.txt`, `B.txt`, `nested/a.txt`, `nested/B.txt`, reviewability, exact stdout size, and unchanged files/workspace metadata. Serial VS2022 x64 Debug build exit 0; targeted CLI process test 1/1; CTest 25/25 (38.79s); all 24 direct test executables exited 0. F2a remains read-only and pending independent Rogue review; no F2b execution or real project target operation occurred.

Earlier raw-NUL diagnostic: one run returned `Incomplete` after the full expected byte count was read, without the expected `InvalidJson` diagnostic. Focused and full reruns passed. The bounded diagnostic enhancement and 20-run campaign did not reproduce it; no validator changes were made for this CLI task.

Rogue independent verification: F2a/H/H2 shared canonical ASCII-folded ordering across D1/v1/CLI, exact record/target correspondence, reviewed/fresh scope and actual metrics reviewed. The previously failing independent mixed-case a.txt/B.txt process now exits 0, Ready and reviewable, canonical order a.txt,B.txt, two verified targets, exact stdout 17784/reported17784 bytes, original files unchanged and metadata absent. Serial VS2022 x64 Debug build exit 0, CTest 25/25 (37.54s), all 24 direct executables exit 0, diff and targeted whitespace passed. F2a/H/H2 accepted as read-only all-update batch review handoff. F2b strictly interactive D3 adapter next; no reusable authority, no historical cleanup/rollback/resume or other resource mutation. Raw-NUL intermittent remains unresolved after 20 Codex focused passes and independent passing suites; no validator behavior change. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, actual allocator failure, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings. No real project target executed.

#### BF-011F2b — public interactive D3 update-only CLI (Rogue review complete; Kyle accepted 2026-12-01)

The JSON-only `reconcile-update` command requires absolute workspace and manifest paths, one safe exact `.bfjournal` filename, and nonempty expected raw-manifest, C2 semantic, and D1 batch BLAKE3 values. The strict action allowlist rejects create selection, generic inspection/execution options, `--yes`, operation IDs, limit escalation, duplicate arguments, and journal-directory overrides. The operation applies every reviewed existing regular-file update candidate through public `RecoveryJournalStore::ExecuteExistingFileReconciliationWithJournal`; creates remain deferred and unmanaged extras remain informational. No Runtime or legacy execution backend is called.

The command rebuilds owned C1/C2/C3/D2A evidence and checks the typed expected identities plus the complete bounded F2a review before calling the Store. It performs one manifest observation and three preflight workspace scan intervals; D3 independently performs its own live binding and post-approval scan with the reviewed limits. All scan and resource metrics are labeled by source; no atomic workspace snapshot is claimed. One batch approval, one approval for each D1-ordered target, and one v1 journal-publication approval are required. Prompt fields bind the reviewed root and parent identities, policy/limits, exact target before/after hashes and sizes, and exact journal digests. Prompt output must flush before input is read. There is no default approval, retry, automatic journal-directory creation, historical rollback, or cleanup.

The bounded result distinguishes verified operation completion from historical rename facts, confirmed changes from possible mutation, and normal final verification from report transport failure. Only a native verified completion with every callback and exact returned journal/target correspondence exits 0. A report write/flush failure exits 8 without a second JSON document. The v1 journal records default-stream bytes; ACLs, owner, timestamps, attributes, and ADS are not preserved. Multi-file atomicity and directory-entry power-loss durability are not promised.

Isolated fixtures cover a mixed-case two-file batch with embedded-NUL bytes, exact v1 journal inspection, deferred-create/extra preservation, batch/per-file/publication denial, display failure before input consumption, final stdout-flush failure with one report write, each stale expected identity, raw-manifest/scope drift, journal collision, missing journal directory, approval-interval scope drift, piped-yes refusal before IO, duplicate/cross-command arguments, and no raw-byte or absolute-path disclosure. The process suite covers noninteractive and parser isolation; no real project target was run. Rogue independently reviewed F2b on 2026-12-01; Kyle accepted it under his standing acceptance instruction, with the documented interactive-coverage gaps remaining. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic native access denial, forced allocation, maximum payload, and non-Windows are untested. The raw-NUL validator intermittency remains unexplained; Qt/u8path warnings are nonfatal.

F2b-H narrows the public reporting boundary: callback invocation counts are separate from grants, callback phases are explicit and order-checked, and typed target hashes/parent bindings are cached once before the Store call. The `not_required` update no-op is reported as non-executable. Successful preflight observation counts, journal error, and native step totals are retained. The bounded fixed-buffer fallback now emits valid JSON with exact byte accounting and preserves known journal, target, callback, and step progress; an unavailable native result leaves native counts null and possible mutation true. Projection and transport failures do not trigger a second report write. No native D3 or journal behavior changed. Rogue independently reviewed F2b-H on 2026-12-01; Kyle accepted it under his standing acceptance instruction, with the documented console-coverage gap remaining.

F2b-H verification: full serial VS2022 x64 Debug build exit 0, CTest 25/25 (39.61s), and all 24 direct test executables exited 0 individually. Focused fallback checks cover known and unavailable native results, exact output bytes, step source/returned/omitted accounting, and single-attempt flush failure. EOF, malformed, and overlong approval answers deny with no mutation. Existing nonfatal Qt/u8path warnings and the unresolved raw-NUL intermittency remain as noted above.

Verification for this implementation: full serial VS2022 x64 Debug build exit 0; CTest 25/25; all 24 direct test executables exited 0; CLI JSON process suite passed; `git diff --check` exit 0 and targeted whitespace checks clean. Rogue independently reviewed F2b on 2026-12-01; Kyle accepted it under his standing acceptance instruction, with the known console-coverage gap documented.

## BF-011F1c — exclusive single-directory creation (Rogue-implemented; Kyle accepted 2026-12-01)

The public API is `ExactDirectoryCreationExecutor::CreateSelectedDirectory` in `Infrastructure/include/BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationExecution.hpp`; the implementation reuses the private F1b binding path in `Infrastructure/src/Generation/RecoveryJournalStore.cpp`. It accepts one selected leaf only when all parents already exist. The selected plan and observed root/parent identities, exact path, absent-name observation, deferred scope, and limits are presented to one synchronous approval callback.

After approval, the call rechecks caller-owned evidence, takes one bounded post-approval physical scan and C2 preview under the same reviewed policy, rebuilds the selected plan, and compares scope and identities. It then verifies pinned parents, performs one alias-aware bounded directory listing and one no-follow exact-name probe, and issues relative native `FILE_CREATE` with directory/reparse-point protections. Exclusive create prevents replacing a competitor; implicit parent creation is rejected. The returned handle must identify a directory on the expected volume at the exact path below the workspace root. A verified existing directory is a fresh-bound `NotRequired` no-op and needs no approval callback.

F1c creates no journal or recovery record and never removes the created directory. It reports a created-but-unverified result and possible residual when post-create verification cannot be established; manual handling is required. No historical recovery, automatic cleanup, multi-directory atomicity, or power-loss durability is claimed.

The full serial VS2022 x64 Debug build exited 0; CTest passed 25/25 (39.22s). Direct execution of the focused target passed 30/30 cases and focused CTest passed 1/1. Qt deployment emitted the nonfatal warning that VCINSTALLDIR was not set. The suite covers success without a journal, decline, competitor arrival, changed scope or caller evidence, byte and combined handle-budget preflight, missing-parent refusal, and approved/approval-free no-op behavior. The focused feature suite and full Debug CTest were run; no real project workspace was inspected or changed. Non-Windows, maximum path/UNC/DOS 8.3, deterministic access denial, and true allocator failure remain untested. Rogue implemented and reviewed F1c; Kyle accepted it on 2026-12-01 under his standing acceptance instruction. The later F1d implementation and verification checkpoint below supersedes this proposal status.



## BF-011F1d — bounded explicit directory batch (Rogue-implemented; Kyle accepted 2026-12-01)

ExactDirectoryCreationBatchExecutor::CreateSelectedDirectories executes a bounded set of explicit directory selections in parent-first order. Every missing directory ancestor must be selected as a distinct operation. The executor prepares the complete list before one synchronous batch approval; no selected directory is created before that callback grants the whole set. Existing directories are validated through F1c's fresh NotRequired path without approval. Defaults cap the selection at 16 and aggregate scanner reservation at 4 GiB; implementation hard bounds cap those at 32 paths and 8 GiB.

Each create delegates to F1c under the batch's exact internal grant. After an earlier operation creates a parent, F1d performs a bounded fresh scan/C2 rebuild and compares all entries and exclusions against the original reviewed preview, allowing only prior batch-created selected paths and requiring their exact verified physical IDs. F1c then binds the next operation against that current C2 evidence and rechecks its parent and destination. A failure after a confirmed or uncertain effect returns Partial; prior effects remain, and the result lists unattempted operations. F1d adds no journal, rollback, implicit recursion, or cleanup.

Verification: serial VS2022 x64 Debug build exit 0; full CTest 25/25 (36.82s); focused CTest 1/1; direct focused executable 36/36. Coverage includes parent-first success, complete approval before effects, batch decline, omitted-parent refusal, approval-free no-op, aggregate scan reservation preflight, and unrelated workspace drift during approval. The nonfatal Qt VCINSTALLDIR deployment warning remains. No real project workspace was inspected or modified. Non-Windows and deterministic mid-batch race injection remain untested; Kyle accepted F1d on 2026-12-01 under his standing acceptance instruction.

BF-011F2b Rogue independent review (2026-12-01): reviewed the strict parser and identity preflight, C1/C2/D1 typed handoff, immutable target and parent evidence cache, ordered batch/file/publication callbacks, exact returned identity checks, and bounded single-write result/fallback paths. `main.cpp` requires both stdin and stderr to be terminals, so redirected approvals are refused before manifest/workspace IO; each prompt is flushed before reading input. Focused CTest reruns passed `BootstrapForge.CLITests`, `BootstrapForge.CLIJsonProcessTests`, and `BootstrapForge.JournaledReconciliationExecutionTests` (3/3 total; CLI pair 31.07s, D3 Store suite 0.68s). The process suite verifies piped affirmative input is rejected before either path is opened and cross-command/duplicate options are rejected without path disclosure or mutation. No implementation change was needed and no real project workspace was touched. Windows-only `BootstrapForge.CLIInteractiveUpdateProcessTests` now runs the actual CLI with real console handles. It approves a two-file update through batch, per-file, and journal-publication prompts while JSON stdout is redirected, then confirms console stdin with redirected stderr is refused before manifest/workspace IO (exit 5, zero manifest observations/scans, and no paths created). The focused Release test passed three consecutive runs. Kyle accepted BF-011F2b on 2026-12-01 under his standing acceptance instruction; the process-coverage gap is closed by this follow-up test.

## Desktop Client integration — read-only reconciliation update preview (2026-12-01)

Added a Project menu action, `Review Reconciliation Updates...`. It lets the user select a JSON manifest, then asynchronously starts the colocated `BootstrapForgeCLI` with `reconcile-preview --review-updates --json`, using the currently open workspace. The bounded JSON report and CLI diagnostics are displayed in the existing Output dock. The action is available only with a project open, and stays disabled while its preview process runs. The Client build now depends on `BootstrapForgeCLI`, so the read-only CLI is built and deployed alongside the desktop executable.

This slice exposes only the accepted F2a read-only review. It does not invoke `reconcile-update`, collect mutation approvals, or alter workspace files. The `BootstrapForge.Client` Debug target built successfully (16.84s); the existing `BootstrapForge.CLIJsonProcessTests` passed 1/1 (11.56s). The built CLI was present beside the Client in both build output and the deployed `bin\\Debug` directory. Qt deployment reported the existing nonfatal `VCINSTALLDIR` warning; CMake also reported its existing BLAKE3 deprecation warning and absent optional `WrapVulkanHeaders`. No real project workspace was opened or modified. Manual GUI verification on 2026-12-01: launched the deployed Client, opened `Workspace\\Current`, confirmed `Project > Review Reconciliation Updates...` was enabled, selected the existing empty `Workspace\\Desired\\bootstrapforge.json`, and confirmed the Output dock showed `operation=reconcile-preview`, `status=success`, `exitCode=0`, `workspaceChanged=false`, `approvalRequired=false`, `preview status=ready`, `output.truncated=false`, `updateBatchReview.status=not_required`, and zero planned operations. This no-op preview used the existing fixture, not a real project target; no workspace files were changed.

Kyle accepted this read-only Client integration on 2026-12-01 under his standing acceptance instruction.
  
## BF-011 real-project baseline preview (2026-12-01)

Read-only `reconcile-preview --review-updates --json` ran against `C:\EndlessProjects\EndlessEngine` using the existing empty `Workspace\\Desired\\bootstrapforge.json`. The CLI returned success (exit 0), with `workspaceChanged=false` and `approvalRequired=false`. The initial scan visited 474 entries and read 387 files (12,222,066 bytes); the preview observed 472 resources and two scope exclusions. D2A revalidation matched, output was complete and not truncated (278,691 serialized bytes), and no operations were planned. The update batch reported `not_required` because the manifest declares no desired resources. This validates a read-only scan of a real project baseline; it does not validate update candidates. The same preview was also run from the Client's Project menu with EndlessEngine open; the Output dock showed the successful, complete report with 472 observed resources and no truncation. No project files changed.

## BF-011 real-project update-candidate preview (2026-12-01)

A temporary version-1 manifest outside the repository declared one file resource, `/README.md`, with the current EndlessEngine README plus one extra trailing newline. `BootstrapForgeCLI reconcile-preview --review-updates --json` ran against the real EndlessEngine workspace and exited 0. The complete preview was ready and not truncated, with 472 observed resources. Update review was ready and reviewable: one changed target (`README.md`), zero no-op targets, and zero diagnostics. `workspaceChanged=false` and `approvalRequired=false`; the README SHA-256 matched before and after. The temporary manifest and its CLI output were removed. This validates a real-project update candidate and review result; it does not execute `reconcile-update` or modify project files.



## Desktop Client integration — approval-backed reconciliation updates (GUI click-through verified 2026-12-01)

The Client consumes the accepted F2a review handoff and exposes Apply Reviewed Reconciliation Updates only when the JSON projection is successful, ready, live-revalidated, complete and untruncated, every ordered D1 target is returned, and the three expected BLAKE3 identities are valid. The cached review is bound to the workspace and manifest path; opening another project or saving an editor document invalidates it. Unsaved editor documents block the operation.

The Client links BootstrapForge.CLI.Core and invokes the strict reconcile-update CLI application in-process on a worker thread. The runner bridges bounded stderr approval prompts to a callback and feeds back only the user decision. The Qt frontend marshals each prompt to a modal default-deny dialog via a blocking queued call, preserving the CLI's batch, per-file, and publication approval order. Expected raw-manifest, C2, and D1 identities plus a unique safe .bfjournal filename are passed unchanged to the CLI. The CLI retains ownership of all live preflight checks, Store effects, journal verification, and JSON reporting. No generic generation path, alternate journal location, implicit rollback, or automatic journal-directory setup was added.

While execution is active, the Client disables project navigation, editor tabs/actions, generation, build/run/configure, tests, and Git actions; project switches and window close are blocked. It refuses to start with unsaved documents or without an existing .bootstrapforge/journals directory. After any CLI result it refreshes the tree and reloads previously open unmodified files, covering possible partial updates after a later decline or error.

Tests add ReconciliationUpdateRunnerApprovalBridge to BootstrapForge.CLITests. It uses temporary workspaces and real F2a-generated identities: a batch denial proves no target or journal changes; full approval exercises two per-file prompts and journal publication, verifies both updated fixture files, and confirms the journal remains. The Debug Client is still open from before this implementation; the Release Client and complete Release target set compile and link successfully. Full Release CTest passes 25/25, including the expanded CLI tests and LiveExactFileCreationIntentTests. The previous callback-move failure was a dangling test-fixture reference: five cases passed temporary limits to a request whose Limits field is borrowed. Those cases now keep named limits alive for the synchronous call; no production logic changed. git diff --check passes; Git reports only existing LF-to-CRLF conversion warnings. The changed Client code has no compiler warnings after consuming the nodiscard editor-close result. Existing unrelated u8path and Qt deployment warnings remain.

Release GUI click-through verification on a disposable two-file fixture found a readiness-field mismatch: the client checked the absent `reconciliationPreview.status`; it now checks `reconciliationPreview.reviewedPreview.status`, matching the CLI JSON. A complete read-only review enabled Apply. Denying the batch returned `approval_denied` (exit 6), left both targets unchanged, and created no journal. A fresh review followed by approval of the batch, both per-file updates, and journal publication returned success (exit 0, `workspaceChanged=true`), changed both fixture files to their exact desired bytes, retained one `.bfjournal`, refreshed both open editor tabs to the new bytes, and displayed the journal-retained completion status. After the follow-up Windows console process test was added, full Release CTest passed 26/26; the focused console test passed three consecutive runs. The disposable fixture was removed. No real project target was updated; the existing Debug Client on EndlessEngine was left untouched.


## BF-011 desktop integration — real-project read-only candidate review (2026-12-01)

A separate Release Client opened `C:\EndlessProjects\EndlessEngine` and reviewed a temporary version-1 manifest proposing one extra trailing newline in `README.md`. `Project > Review Reconciliation Updates...` returned success; the Output dock showed a live match, complete untruncated output, and one ready, reviewable update target. The Apply action was available, but was not invoked. The existing `.bootstrapforge/journals` directory was absent; no metadata directory or journal was created. README SHA-256 matched before and after. The temporary manifest was removed and the separate Client was closed. This verifies read-only desktop review against a real project; no real project target was updated.


## BF-011 guarded real-project update pilot — complete (2026-12-01)

A fresh Release Client review against `C:\EndlessProjects\EndlessEngine` returned `reconcile-preview` success (exit 0), `reviewedPreview.status=ready`, live revalidation `match`, and complete untruncated output with one reviewable target: `README.md`. The review identities were raw manifest BLAKE3 `29603eab466410df8a533570ea99af0f69be43ea904f77d1f00dcb80f9ddb0f6`, C2 `ba4cb721e8428deef650567bfaf646b0c8c7e16bd43cee7c8c8cd765a4b758ea`, and D1 `3bd0c4a2a57133b00e0b4b5a2c763de0810d91a1ce5ee872943cb3edb862b399`.

The project had no `.bootstrapforge\journals` directory. The exact required directory was created before the fresh GUI review; the Client and CLI still do not initialize it automatically. The Client then ran `reconcile-update` with batch, per-file, and publication approvals. Each prompt matched the reviewed identity and exact `README.md` before/after evidence. The report returned success (exit 0), one planned and completed target, one invocation and affirmative grant at each approval phase, verified target completion, and a published journal with `contentVerified=true`, `finalVerificationSucceeded=true`, and `publicationUncertain=false`.

`README.md` changed from 1,276 to 1,277 bytes. A byte-for-byte comparison confirmed the result equals the reviewed manifest content, which is the original file bytes plus one LF. SHA-256 changed from `98D49E5364E9F9E84B34FD3222E7469412E11AB92EA892E81A0188A6D09CBBCA` to `ED109B3B137B805E666D5016D97A2629FF49535987F53C3C4A39BB802722148A`. The 2,818-byte journal `reconciliation-update-b7117784-bc8c-45aa-b4a0-4144955525c5.bfjournal` remains under `.bootstrapforge\journals`; it was not removed. The temporary manifest was removed and the separate Release Client was closed. No editor tabs were open during this real-project run, so tab refresh is covered by the disposable GUI fixture rather than this pilot.

This verifies one guarded real-project update only. The extra newline was a narrow integration probe; a purposeful project change remains the next target-selection task. Full Release CTest had already passed 26/26 before this pilot; no source or test files changed during the pilot. Kyle accepted the pilot under his standing acceptance instruction.

## BF-011 meaningful real-project README correction — verified (2026-12-01)

The real-project target-selection checkpoint selected a single factual correction in `C:\\EndlessProjects\\EndlessEngine\\README.md`: its claim that physical solvers were not implemented contradicted the current architecture/implementation roadmap and selected tested Engine areas. The revised paragraph lists the implemented foundation, selected gravity/orbital/rotational, irradiation/eclipse, and thermal areas, and points readers to the architecture and implementation roadmap for model boundaries. This was documentation-only; no Engine source or test file changed.

The Release CLI preview was ready and complete. It visited 476 entries, excluded 4, read 387 files (12,222,067 bytes), observed 472 resources, and identified exactly one D2A update candidate with 471 informational extras and zero creates. The interactive D3 CLI separately received batch, per-file, and publication approval for the exact reviewed identities. It returned exit 0, one planned/completed target, all required callbacks/grants once, exact identity correspondence, confirmed target verification, and no uncertainty or residual artifact.

The installed README is exactly the reviewed 1,712-byte manifest content. SHA-256 changed from `ED109B3B137B805E666D5016D97A2629FF49535987F53C3C4A39BB802722148A` to `260AACE8CE64477997763F09C713BB6A6A8A0A28018F925C430D24A8B94A81F7`. The 3,254-byte v1 journal `bf-readme-capabilities-1125014436924d2b94ac11e1bd6d109b.bfjournal` remains retained; the CLI reported content verification, pinned publication, successful final verification, and no publication uncertainty. Read-only inspection completed with one entry and 1,712 observed target bytes. Temporary manifest/report files were removed. The EndlessEngine directory has no Git metadata; before/after byte comparison and hashes provide the verification record.

The focused raw-NUL manifest-validation executable passed 25 consecutive Debug and 25 consecutive Release runs. The intermittent failure remains unreproduced and unexplained; validator behavior was unchanged.



## BootstrapForge root README onboarding update (2026-12-01)

The two-byte root README contained only `HI`. A new 3,286-byte guide now covers project purpose, CLI and desktop features, prerequisites, preset build/test commands, a minimal desired manifest, read-only review, guarded update approvals, retained journal behavior, and the stated recovery limitations.

The broad self-workspace reconciliation preview stopped at the initial physical scan with `file_limit_exceeded` on `.vs/BootstrapForge/v17/Browse.VC.db`; the tree is excluded in `.gitignore`, which the physical scanner currently does not honor. No mutation was attempted through that incomplete scan. A targeted legacy CLI preview instead resolved exactly one replacement against `README.md`; the journal-backed apply completed after separate batch, per-file, and journal-publication approvals.

Verification: CLI apply exit 0; planned/completed 1/1; journal publication `verified=true`, `uncertain=false`; direct `stat --hash` returned the exact proposed BLAKE3 `cb8b470ecbf11ea8432eb90d2e2d698c75bc6643aca0c5a1a0a84cafd0eba1b1`; read-only journal inspection completed for one entry and 3,286 bytes. The journal remains at `.bootstrapforge/journals/bootstrapforge-root-readme-20261201.bfjournal`. No build or test suite was run.

### BF-011 — exact scan-scope exclusions (implemented and verified 2026-12-01)

The ordinary read-only `reconcile-preview` command now accepts up to 128 repeated `--exclude-scope <exact-relative-path>` options. Each value must be canonical ASCII relative syntax; duplicates, overlapping scopes, reserved metadata paths, and malformed values fail validation. This is an exact path list, not a glob or ignore-file interpretation. The scanner records each found configured root as `ConfiguredScope` evidence, skips its contents, and does not claim that descendants are absent. A configured root not found after an otherwise complete scan produces `ScopeExclusionNotFound`, increments the missing-scope metric, and makes the snapshot incomplete. Reparse roots retain the existing reparse handling.

The scan policy version changes when explicit scopes are present. C2 verifies policy consistency, exact configured-scope evidence, and missing-scope status; desired descendants below an excluded root remain conflict/unknown. C3 reuses the exact same physical snapshot limits and compares the scope list during live revalidation. `--exclude-scope` is accepted only for ordinary read-only preview and is rejected with `--select-create` or `--review-updates`; selected creation, update review, and guarded execution continue to use their full-scan defaults.

Verification: the targeted VS2022 x64 Debug build exited 0. Focused CTest passed 4/4 across physical snapshot, reconciliation preview, live preview, and CLI suites. A read-only CLI self-scan of `C:\EndlessProjects\BootstrapForge` using `.vs`, `out`, and `bin` exclusions returned exit 0, complete initial scan, C2 ready, C3 match, output not truncated, and `workspaceChanged=false`. The CLI reported policy `bf-win-physical-scan-v1-explicit-scope` and the exact three configured paths. The temporary empty manifest used by the scan was removed. No workspace target or project file was changed by the self-scan.

The root README now documents exact-path syntax, unknown descendants, missing-path incompleteness, and the restrictions to ordinary read-only preview.

### Desktop Client scoped read-only preview (implemented 2026-12-01)

Added a separate `Project > Preview Reconciliation (Read-only)...` action. It selects a desired manifest and presents a multiline optional exact-scope input. Blank input passes no exclusions and retains the full scan. Nonblank lines are forwarded individually as `--exclude-scope` arguments without shell interpolation. The Output dock wrapper identifies full-workspace versus configured-scope mode and embeds the full CLI JSON report. The existing `Project > Review Reconciliation Updates...` path remains `--review-updates` only; it cannot use scopes, and the new ordinary preview clears any previous update-application identity and does not enable Apply.

The Debug Client, CLI, and CLI test executable built successfully. `BootstrapForge.CLITests` passed; `BootstrapForge.CLIJsonProcessTests` passed after its exact-zero-parent expectation was made robust to valid partial bounded evidence (the test still requires source=returned+omitted, at least one omitted parent, exact serialized-byte accounting, and reviewability=false). Explicit-scope physical snapshot, C2, C3, and CLI suites passed 4/4 at the scanner/CLI checkpoint. The Qt deploy step reported the pre-existing nonfatal missing-VCINSTALLDIR warning.

The disposable GUI click-through is complete. Blank scope returned exit 0 with a complete full-workspace scan, C2 ready, C3 match, no configured exclusions, untruncated reviewable output, and `workspaceChanged=false`. Exact scope `Generated` returned exit 0 with the explicit-scope policy, matching scope evidence, C2 ready, C3 match, and `workspaceChanged=false`. Missing scope `Generatedo` returned exit 8 with `scope_exclusion_not_found`, an incomplete initial scan and C2, C3 not run, and no workspace change. The temporary workspace, test Client, and its recent-project entry were removed. Full VS2022 x64 Debug CTest passed 26/26 after the test-only `BootstrapForge.CLIInteractiveProcessTests` target omitted from the earlier focused build was built. No real project target changed.

Real-project GUI verification (2026-12-02): the Debug Client opened `C:\EndlessProjects\BootstrapForge` and previewed a temporary manifest derived from its current root README, with exact scopes `.vs`, `out`, and `bin`. The Output dock returned success, a complete explicit-scope scan, C2 ready, C3 match, 484 preview entries, untruncated reviewable output, and `workspaceChanged=false`. The temporary manifest was outside the repository; the Client was closed and its recent-project order restored. No target file changed.

Next: begin Task 108 implementation in EndlessEngine by decomposing the first unexecuted 38-unit receiver-strip sample.


### EndlessEngine Task 108 roadmap handoff (2026-12-02)

Task 107’s current stopping point is a bounded rejection, not a missing estimate: on patch `(2,7)`, the 8,000-second receiver has charged 4,191,189 work units across 23 completed patches. The next longitude-integrand sample needs 38 units while 32 remain in the patch allowance, so it is rejected before execution. Preserve the current finite-size work, contour-node, chart-slice, and per-strip ceilings. Keep production tolerances, complete contact/horizon roots, foreground ordering, no-partial-result semantics, and World immutability. The next implementation work is to decompose the 38-unit reservation and seek a validated reduction under those limits. Do not invent the sample’s contribution or uncertainty.

Task 108’s plan was added to `EndlessEngine/docs/architecture/ImplementationRoadmap.md`. Its acceptance gates still require comparison of unoccluded, received, and blocked power against the independent emitting-surface reference, complete independent qualification of 32 patch results and 18 canonical owner totals, and continued withholding of temporal optical exposure and atomic eclipse scheduling until their separate gates pass. The Engine source was not changed; implementation has not started.

BootstrapForge review for the roadmap replacement was read-only and complete: 477 physical entries visited; 472 preview entries classified and returned; one reviewed update target; two unchanged; 469 informational unmanaged extras; no conflicts or omitted entries. C2 and D2A were ready, with raw manifest `aefc451c974bfd210276d7938e3d1b387e60434b26b8948bf229cb96f066741c`, C2 `b36206a04a8e1f42558792201e332635b0d4eb0551efc47c9a0c2599caf427a6`, and D1 `6a6116ef2ec41e6b57d39eff3afc797cb9f4f9aca53d24d923a066558b41a6e9`. The target’s final UTF-8 bytes were independently checked with CLI `stat --hash`: 77,221 bytes, no BOM, BLAKE3 `d9ce1faf4af957d0758df9bbd7246434dd8676b065521e4178310d08ba5fca2c`.

The guarded `reconcile-update` command required a real interactive terminal, unavailable through the connected remote command session; it refused before reading either manifest or workspace. Following the user’s standing authorization for direct edits, the already-reviewed bytes were installed with an atomic replacement and the original file retained in the device temp directory for rollback. No guarded `.bfjournal` was published. This was documentation work only; no build or test suite was run.
