# BootstrapForge roadmap

- **BF-001 — Native CLI and shared execution infrastructure:** complete.
  `validate`, `preview`, and interactively approved `apply` use the shared
  Architecture parser, Application planner, and guarded filesystem executor.
- **BF-002 — Machine-readable execution protocol:** complete. The CLI exposes
  versioned JSON schema 1 through `--json`, preserves BF-001 exit codes and
  approval policy, and reports diagnostics and actual operation outcomes.
- **BF-003 — Formal dry-run, deterministic plan identity, and validation:**
  complete. Read-only `dry-run --json` returns a canonical BLAKE3 plan
  fingerprint, structured destination states, separate overall/per-operation
  approval metadata, and an optional compact content summary. Verification on
  the VS 2022 x64 Debug preset passed the full build and all 6 CTest entries;
  the CLI test executable also passed directly. A 96 KiB fixture produced
  99,314 bytes of full JSON versus 1,024 bytes compact (98.97% smaller) with
  identical fingerprints.

- **BF-004 — Deterministic targeted source editing:** complete. The shared
  parser/AST, planner, guarded executor, JSON diagnostics and approval flow now
  support exact sequential edits with UTF-8/BOM and line-ending preservation.
  On a 512,000-byte C++ fixture, the targeted command was 84 bytes versus
  512,037 bytes for full replacement (99.9836% smaller); compact JSON was
  1,583 bytes versus 1,043,078 bytes for full replacement preview (99.8482%
  smaller). Parser/planner averages were 37.3241 ms full versus 0.0878667 ms
  targeted, and applied bytes were equivalent. Final build and CTest results
  passed: full VS 2022 x64 Debug build and all 6 CTest entries.

- **BF-005 — Bounded workspace inspection and source discovery:** implemented.
  Read-only `tree`, `list`, `stat`, `read`, and `search` operations report
  workspace-relative data, exact UTF-8 line bytes and offsets, raw-byte BLAKE3
  fingerprints, deterministic literal matches, explicit resource limits, and
  measured work counters. Symlink/reparse entries are reported without
  traversal; `.git` is excluded by default. Tests cover limits, traversal,
  encodings, LF/CRLF exact-edit handoff, and real CLI subprocess JSON. On the
  512,000-byte fixture, `stat --hash` read all bytes; a 60-line source read
  returned 4,800 bytes after scanning 259,204; search scanned the full
  512,000 bytes. Search + targeted read + BF-004 edit command + compact dry-run
  output totaled 8,888 bytes. Final build and full CTest status are recorded in
  the completion report for this milestone.

- **BF-005H — Workspace inspection hardening:** implemented, verified, and
  accepted on Windows VS 2022 x64 Debug. Verified native
  handles now supply source bytes, hashes, and Windows stat metadata; inspection
  failures and truncated source ranges report accurate completion and retained
  byte/line boundaries. Resource and concurrency safeguards remain in place.
  Full build, all six CTest suites, and all 15 reported direct CLI test groups
  passed. The 512,000-byte fixture retained the 8,888-byte combined agent
  payload. Non-Windows handle-relative containment and platform verification
  remain deferred; the documented limitations still apply.

- **BF-006A — Expected source fingerprint precondition:** complete and
  independently verified. Targeted edits can require the exact raw-byte
  fingerprint of their source file before anchor matching or approval.
- **BF-006B — Reviewed plan identity bound to apply:** complete and independently
  verified. The full VS 2022 Debug build passed; all 6 CTest entries and all 17
  direct CLI test groups passed, and `git diff --check` passed. Apply accepts the
  optional `--expect-plan-blake3` guard, recomputes the canonical format-3
  identity from a fresh preview, and rejects unavailable or mismatched identity
  before approval. Matching plans still require all existing approvals and
  execution-time stale checks. Focused tests cover matching uppercase input,
  source and operation changes with the same edit anchor, malformed and
  duplicate values, non-apply rejection, blocked previews, no prompt or
  mutation on mismatch, and preserved approval requirements.

- **BF-007A — Read-only edit-batch preparation:** implemented, independently
  verified, and accepted. Rogue's verification passed the full VS 2022 Debug
  build, 6/6 CTest entries (3.15 seconds), direct generation tests, all 17 CLI
  groups, and diff/targeted-whitespace checks. The shared generation
  executor can prepare a deterministic, bounded owned snapshot batch for
  existing targeted file edits from an already obtained plan and preview. It
  checks preview validity and correspondence, supported operation kinds,
  source-precondition consistency, normalized destination uniqueness, snapshot
  availability, and the aggregate retained-byte cap before copying. It replays
  edit declarations with a bounded intermediate candidate and rejects
  proposed bytes inconsistent with the supplied plan. It performs
  no filesystem writes or approvals and provides no transaction/freshness
  guarantee.
- **BF-007B — Guarded coordinated edit-batch execution:** implemented and
  independently verified; the full VS 2022 Debug build, all six CTest suites
  (3.29 seconds), direct generation and CLI tests, and diff checks passed.
  Owner accepted the milestone. The shared
  Infrastructure API re-prepares plan/preview data, requires explicit batch
  authorization and per-file replacement approval before writes, preflights
  every source before and after approval, and reuses the guarded atomic
  single-file replacement path with per-file revalidation. It stops on first
  failure and reports completed, failed, and not-executed files plus actual
  mutations. The batch-specific path never creates missing ancestors; failed
  steps retain mutation flags and staging cleanup errors conservatively flag
  potential residual changes. It does not promise atomic multi-file execution,
  rollback, or crash recovery; a TOCTOU interval remains around each replacement.
  There is no CLI or GUI mode.
- **BF-008A — Bounded immutable recovery journal foundation:** implemented,
  independently verified following path hardening, and owner accepted. Infrastructure can
  re-prepare an edit plan/preview and create an immutable in-memory record with
  exact ordered original/proposed bytes, raw content fingerprints, explicit
  caller-supplied workspace context, and a deterministic record-integrity
  fingerprint. The version-1 length-prefixed codec enforces encoded-byte,
  snapshot-byte, and entry limits; validates exact input consumption, hashes,
  safe normalized paths, reserved device names, duplicate and overlapping
  destinations, and bounded printable ASCII relative paths; and preserves raw
  BOM and line-ending bytes. Rogue independently passed the full VS 2022 Debug
  build, all seven CTest suites (4.21 seconds), direct recovery journal tests,
  and `git diff --check`. The codec remains in-memory and provides no approval,
  authentication, durable publication, recovery, rollback, or crash guarantee.
- **BF-008B — Persistent recovery journal publication:** implemented and
  independently verified and owner accepted after correcting the native rename and test issues.
  The full VS 2022 Debug build, all eight CTest suites (3.44 seconds), and direct
  journal store tests passed. Short-name alias coverage skipped on this
  filesystem. The Windows-only Infrastructure
  store derives a versioned workspace identity from volume/file identity and
  normalized final path; it requires an existing trusted journal directory
  beneath that workspace, rejects reparse traversal, verifies target
  containment and physical alias uniqueness, and binds the record to the
  derived identity. UNC, mapped-network, removable, and non-Windows paths fail
  closed. It requires explicit journal-publication authorization, uses
  exclusive staging and no-replace handle-relative rename, flushes staged
  bytes, rechecks target bytes and identities before rename, and verifies exact
  published bytes and identity. A source can still race after that final check.
  The preview itself
  has no workspace provenance; the store
  checks current source bytes/identities but cannot prove where an identical
  preview was generated. Directory ACL trust remains the caller's
  responsibility, and directory-entry durability across power loss is not
  claimed.
- **BF-008C — Bounded read-only recovery state detection:** implemented,
  independently verified, and accepted after compilation and test-fixture corrections.
  Full VS 2022 Debug build, nine CTest suites (3.32 seconds), and direct
  inspection tests passed. Owner acceptance is recorded. The store loads its
  own journal via `Read`,
  validates the derived workspace identity, and classifies each bounded target
  observation as original, proposed, unchanged, missing, diverged, or
  unverifiable. It uses no-follow handle-relative traversal, treats missing
  ancestors separately from unreadable/unsafe paths, checks physical identities
  and aliases, enforces per-file/aggregate/entry limits before target-byte
  allocation, and rechecks workspace and journal provenance before return.
  Inspection is non-atomic and does not attribute mutations or prove
  transaction completion; v1 stores no target identities and its digest is not
  authentication. No source writes occur. At the BF-008C milestone, guarded
  rollback and live execution integration remained outstanding; the later BF-008D
  and BF-008E entries record their current status.
- **BF-008D — Guarded existing-file rollback:** implemented and independently
  verified after Rogue corrected post-rename sharing and hardened revalidation
  and restoration-limit preflight. Full VS 2022 Debug build, ten CTest suites
  (4.53 seconds), nine direct rollback test groups, and diff checks passed.
  Owner accepted. A Windows-only Infrastructure API
  loads and pins a persisted v1 journal through verified handles, derives and
  checks workspace identity, rejects unsafe/aliased/stale targets, and requires
  explicit batch authorization plus a separate identity-bound approval for
  each proposed-to-original restoration. It never recreates missing files;
  already-original and identical-snapshot files are no-write entries. Each
  replacement stages and flushes exact original bytes, uses a handle-relative
  native replacement, and verifies the resulting path identity and bytes.
  The operation stops on the first failure and reports no-op, restored, failed,
  and unexecuted entries, confirmed changes, possible partial completion, and
  residual staging uncertainty. Journal v1 is unkeyed and has no historical
  target IDs, so it is not proof of authorship or authority. Windows does not
  provide a file-ID conditional compare-and-replace in the primitive used
  here: after the locked target handle is closed for replacement, a narrow
  namespace race remains. This is not atomic multi-file rollback, rollback
  durability, ACL/timestamp restoration, live transaction recovery, or CLI/GUI
  integration. Non-Windows platforms fail closed. BF-008D is accepted and
  verified.
- **BF-008E — Journal-backed coordinated edit execution:** implemented and
  independently verified after sharing, revalidation, no-op freshness, and
  preparation-limit corrections. Full VS 2022 Debug build, eleven CTest suites
  (4.33 seconds), six direct execution groups, and diff checks passed.
  Owner acceptance is recorded. This is an opt-in Windows-only
  Infrastructure API; legacy `ExecuteEditBatch`, CLI, GUI, and default
  execution behavior are unchanged. It re-prepares the plan/preview, derives a
  physical workspace identity, bounds and locks existing targets, and gathers
  batch and every changed-file approval before invoking the separately
  authorized journal publisher. It then pins and verifies the exact journal
  physical identity, fingerprint, bytes, workspace, order, and snapshots before
  any target stage is created. A journal-ready observer provides a deterministic
  read-only checkpoint while all source files still match their original
  snapshots. Only then does execution stage, flush, and verify proposed bytes,
  revalidate the pinned journal and target immediately before each
  handle-relative replacement, and verify resulting identity and bytes.
  Identical entries are reported as no-ops and are never written; an all-no-op
  batch publishes no journal after live target verification. Publication denial/collision/failure cannot
  trigger target writes. Published journals remain on every later outcome.
  Results separate journal publication/verification/residual metadata from
  per-file completed/no-op/failed/not-executed states, confirmed changes,
  possible mutations, and partial completion. Partial runs can be inspected and
  explicitly rolled back with BF-008D. The journal is unkeyed, has no historical
  target IDs, and is not authorship evidence. Windows cannot atomically
  compare-and-replace a destination by file ID, so a narrow race remains after
  the original target handle closes. This is not an atomic multi-file
  transaction; directory-entry power-loss durability is not guaranteed.
  Snapshot/encoded/entry/target-read/journal-reread budgets fail closed. No
  automatic rollback, journal deletion, CLI/GUI, non-Windows execution, or
  automatic crash recovery is included. BF-008 overall is independently
  verified and accepted in its documented Windows scope.
- **BF-009A — Read-only CLI recovery inspection:** implemented and independently
  verified after JSON compatibility, truncation status, and least-privilege
  journal directory access corrections. Full VS 2022 Debug build, eleven CTest
  suites (4.31 seconds), subprocess integration tests, and diff checks passed.
  Owner acceptance is recorded. Adds the explicit `journal-inspect`
  command, routed through `RecoveryJournalStore::Inspect`, with schema-v1 JSON,
  bounded output and inspection limits, stable recovery states/reasons, and no
  snapshot contents or absolute workspace paths in output. Missing and diverged
  states may be complete observations; incomplete, blocked, and unsupported
  outcomes are distinct and non-success exits. No journal creation, mutation,
  or rollback is exposed by this read-only operation. BF-009B journal-backed
  apply and BF-009C guarded CLI rollback are independently verified and accepted.

- **BF-009B - Opt-in journal-backed CLI apply:** implemented and independently
  verified after approval-time writer-lock test and diagnostic omission
  corrections. Owner acceptance is recorded. Both `--journal-dir` and `--journal-file` enable
  this mode; without them the existing apply route is preserved. It is limited
  to existing targeted edits, retains the fresh `--expect-plan-blake3` guard,
  requires interactive batch, per-file, and journal-publication approvals, and
  routes through `ExecuteEditBatchWithJournal`. Schema-v1 output separates
  journal publication/verification/uncertainty from ordered target results,
  confirmed mutations, possible mutations, and residual artifacts, with a 1 MiB
  serialized-output bound and explicit omission counts. Tests were added for
  success and raw-byte fidelity, approval denials, collisions, noninteractive
  refusal, no-op, unsupported operations, fingerprint matching/mismatch, and
  argument guards, partial execution and retained journal inspection.
  The full VS 2022 Debug build, all eleven CTest suites (5.30 seconds),
  direct CLI tests, subprocess tests, and git diff --check passed.
- **BF-009C - Guarded CLI rollback:** implemented and independently verified
  after CLI/test result and JSON output-size corrections. Adds `journal-rollback` using the pinned shared store API,
  interactive batch and separate per-file approvals, optional in-callback
  expected journal fingerprint guard, bounded schema-v1 status/accounting,
  and retained-journal semantics. Tests cover successful and partial-apply
  recovery, exact raw-byte restoration, repeated no-op, denials, fingerprint
  mismatch, blocked targets/journals, wrong workspace, partial replacement
  failure, noninteractive subprocess refusal, and argument guards. The
  journal-inspect fingerprint is available only for a complete observation
  that revalidated journal and directory provenance. Full VS 2022 Debug build
  and eleven CTest suites (4.90 seconds) passed. Actual 1 MiB truncation
  boundary not separately exercised. Owner acceptance is recorded. The existing Windows conditional
  replacement race, unauthenticated v1 record, lack of historical target IDs,
  lack of atomic multi-file rollback, and lack of guaranteed power-loss
  directory-entry durability remain explicit limitations. No automatic
  rollback or journal deletion is provided. BF-009 overall is accepted.

- **BF-010A - Bounded recovery protocol verification:** implemented and
  independently verified after synthetic fixture corrections. Owner acceptance
  is recorded. A shared production serializer helper now
  counts UTF-8 JSON bytes, escapes, separators, and the final LF, emits only
  ordered array prefixes, and reports returned, upstream-omitted, output-omitted,
  and diagnostic counts. It sizes an empty-array document plus each encoded
  item once instead of reserializing a growing document per entry; oversized
  individual values are rejected by a bounded lower-bound preflight. The three
  schema-v1 paths preserve inspection failure states and apply/rollback outcome,
  summaries, fingerprints, and journal metadata during detail truncation. A
  metadata-only fallback and final serialized-size check protect the write.
  Synthetic production-helper fixtures were added for cap-1/cap/cap+1, UTF-8
  and escaping, ten-to-nine count-width changes, diagnostics-only pressure,
  upstream omissions, inspection complete/incomplete/blocked/unsupported,
  apply success/partial/uncertain, rollback completed/partial/uncertain, and
  empty no-op results. CLI subprocess assertions cover bounded, single-document
  newline output for all three commands. Full VS 2022 Debug build, eleven CTest
  suites (6.17 seconds), direct CLI boundary tests and subprocess tests passed.
  Exact-cap fixtures exercise the production helper with synthetic metadata
  callbacks, not full-size real CLI subprocess responses. On Windows the
  limiter reserves one byte for CRT text-mode LF-to-CRLF translation so the
  physical stdout remains at or below 1 MiB.
- **BF-010B - Approval interface hardening:** implemented, independently
  verified after compilation and fixture corrections, and owner-accepted. A reusable bounded terminal
  renderer preserves safe Unicode while visibly escaping C0/C1 controls,
  malformed UTF-8, bidi and selected invisible format scalars, and literal
  backslashes. Multiline source uses trusted begin/end markers and a prefix on
  every data line; content displays exact total/shown/omitted source-byte counts
  and raw fingerprints where approval output already included them. Legacy and
  journal-backed preview, collision/removal, apply, rollback, parser/OS
  diagnostics, and execution summaries now safely render untrusted fields.
  Existing approval choices, raw bytes, fingerprints, plan identity, journal
  formats, and JSON content semantics are unchanged. Tests were added through
  the production renderer and interactive CLI seam for ANSI CSI/OSC including
  clipboard-style payloads, spoofed prompt text, controls/invisible Unicode,
  malformed bytes, UTF-8 and token truncation, safe readable Unicode, JSON
  fidelity, refusal behavior, and exact journal/apply/rollback bytes. Full VS
  2022 Debug build, eleven CTest suites (7.42 seconds), CLI subprocess tests
  and diff checks passed. Existing binary-edit rejection and Windows Unicode
  destination-name conversion limits remain unchanged. Rendering cannot fully
  prevent visual confusables or social
  engineering. BF-010C confidentiality remains a distinct accidental-exposure
  policy, not an ACL or adversarial security boundary.
- **BF-010C - Recovery journal confidentiality:** implemented and independently
  verified and accepted on the owner's direction to resume development.
  Generic workspace inspection excludes the
  conventional `.bootstrapforge/journals/` tree, `*.bfjournal` path components,
  and exact owned `.bf-journal-stage-<pid>-<counter>.tmp` artifacts. Explicit
  safe-relative list/stat/read/search requests fail with
  `RECOVERY_ARTIFACT_PROTECTED`; include/exclude patterns cannot override the
  rule, while other `.bootstrapforge` data remains visible. Matching uses
  ASCII case folding everywhere and verified canonical opened paths on
  Windows. `.gitignore` prevents new accidental tracking for conventional
  artifacts. Existing recovery commands retain custom locations and names.
  This does not protect OS reads or Git operations and does not guarantee
  detection of hard-link aliases, renamed/custom-extension journals, or
  custom locations; use trusted ACLs and explicit excludes for those. Focused
  CLI tests cover default and direct-path behavior without exposing contents.
  Full VS 2022 Debug build, eleven CTest suites (7.08 seconds), CLI subprocess
  tests, and git diff --check passed. A subsequent final-symlink alias
  regression was independently verified: full Debug build, eleven CTest
  suites (6.47 seconds), direct CLI tests, and git diff --check passed.
  BF-010 overall is accepted.

- **BF-011A — Architecture reconciliation integration assessment:** assessment
  independently reviewed and accepted on owner continuation. It documents the existing
  manifest/scan/diff/plan/schedule/execute pipeline, resource and relationship
  identity semantics, generation/recovery incompatibilities, incomplete-scan,
  path-containment, deletion, and approval risks, current test coverage, and
  staged BF-011B–F recommendations. This is documentation only: no production
  code, tests, build output, configuration, or mutating command was changed or
  run. Source inspection confirmed the principal safety findings; incomplete scan consequences clarified. BF-011B begins with the physical snapshot only.
- **BF-011B — Bounded physical architecture snapshot:** implemented in
  `PhysicalFilesystemScanner::ScanDetailed(root, limits)` as a separate
  read-only API; legacy `Scan()` remains unchanged. The API returns typed
  complete/incomplete/blocked/unsupported outcomes, verified Windows local
  fixed-volume root and entry identities, deterministic path evidence with
  raw BLAKE3 hashes separate from logical resource IDs, retained model content
  only once, bounded metrics/diagnostics, and hard-limited entry/depth/path/
  file/aggregate-byte budgets. `.git`, `.bootstrapforge`, reparse points, and
  conventional BF-010C recovery artifacts are excluded; journal bytes are
  metadata-inspected only for physical alias detection. Read-only source handles
  are retained through final validation; file identity, size, link count,
  last-write/change times, and final path are checked again. Excluded roots have
  bounded path/kind/reason evidence, and any included file with multiple links
  is blocked. Partial reads count consumed bytes separately from returned
  content. Relationships and desired-manifest validation remain out of scope.
  No preview, execution plan, Runtime, CLI/GUI, or mutation path was added.
  Focused tests cover isolated roots, exact bytes/hashes, complete and partial
  ordering, protected aliases including excluded-directory descendants,
  post-read write denial, partial-read accounting, limits, reparse policy, and
  zero-diagnostic bounds. Documentation is in
  `BootstrapForgeReconciliationAssessment.md`. **BF-011B-H corrections independently verified and owner accepted.**
  Rogue independently checked retained handles, final identity checks, link
  refusal, exclusions and partial read accounting. All 12 CTest suites passed
  (7.25s), direct snapshot tests 10/10, and diff check passed. Parallel build
  had intermittent Qt deployment copy failure; serial Debug build passed
  with a nonfatal VCINSTALLDIR warning. No deployment setting changed.
  BF-011C begins with a separate bounded desired-manifest validation gate.
- **BF-011C1 — Bounded desired-manifest validation and immutable evidence:**
  implemented, independently verified and owner accepted. The new Infrastructure
  `DesiredManifestValidator` parses caller bytes with bounded SAX validation
  and offers a Windows-only bounded regular-file adapter with no reparse
  traversal. Its immutable Application evidence holds normalized ASCII
  resource paths, exact decoded UTF-8 file bytes and raw BLAKE3 hashes, plus
  the exact raw manifest hash. Version-1 required fields, duplicate keys and
  IDs, endpoint references, Windows path aliases, reserved namespaces,
  ancestor conflicts, resource kinds, and explicit limits are validated.
  The logical root is implicit unless explicitly declared as `/`; explicit
  root is never a resource entry. Empty arrays represent explicit empty intent
  but establish no destructive authority. Symlinks and valid non-empty
  relationships remain explicitly unsupported. Legacy loader/validator/mapper
  behavior is unchanged. Tests cover schema, hash/order, root, IDs/endpoints,
  path collisions, bounds, compatibility, safe file input, and no mutation.
  BF-011C1-H corrective follow-up rejects root files, counts empty arrays in
  nesting checks, caps all diagnostic paths (including early failures and
  zero-capacity results), rejects raw NUL/trailing data, inconsistent shared
  prefix case, and tilde-based 8.3 spellings. The bounded trie rejects shared
  prefix conflicts; Windows file input refuses device/offline/recall/virtual
  attributes, reparse components, multiply-linked files, and superscript COM/
  LPT aliases before reading. Escaped NUL remains valid exact file content.
  Concrete BLAKE3 is owned by the validator; moving a ready result invalidates
  its moved-from evidence. The adapter still has a non-atomic pathname race;
  arbitrary configured 8.3 aliases cannot be excluded syntactically and future
  physical matching must fail closed. Corrective tests cover these cases and
  bounded failure diagnostics. Final serial VS 2022 x64 Debug build exited 0;
  CTest passed 13/13 in 6.90 seconds, and the direct desired-manifest suite
  passed all eight groups. Symlink, ancestor-symlink, hard-link, and offline
  attribute cases ran on this filesystem; DOS short-name alias coverage was
  skipped because 8.3 names are unavailable on this volume. Diff and targeted
  whitespace checks passed. Vendored nlohmann C4702 and Qt's unset-
  VCINSTALLDIR deployment warnings were nonfatal. BF-011C1-H independently verified and accepted; no Runtime executable was run.
  BF-011C2 read-only deterministic preview is now implemented pending
  independent Rogue review. The Infrastructure preview consumes ready
  validated desired evidence plus a structurally revalidated complete physical
  snapshot; reports unchanged, not-observed create candidates, update
  candidates, unmanaged extras, and blocking conflicts; preserves excluded
  scope as unknown; and produces a versioned semantic BLAKE3 identity separate
  from exact raw manifest provenance. It is explicitly unauthenticated,
  non-fresh, non-executable, and establishes no create/update/delete authority.
  Tests cover synthetic cases and a real temporary scanner workspace, including
  protected journal exclusion and no mutation. No Runtime, CLI, GUI, executor,
  plan-to-mutator, or recovery integration is present.
  Rogue independent verification: serial Debug build exit 0, 13/13 CTest
  (8.07s), direct manifest suite 8/8, diff check 0. DOS short-name physical
  fixture skipped (8.3 unavailable); nonfatal Qt and vendored JSON warnings.
  BF-011C1/H accepted for read-only scope; C2 remains a read-only preview,
  not execution or mutation authorization. Arbitrary physical aliases remain
  unresolved unless verified; excluded/reparse descendants are unknown.

- **BF-011C2 — Deterministic read-only reconciliation preview:** implementation
  and BF-011C2-H corrective follow-up are independently verified and accepted. Build and test it as an Infrastructure
  boundary to avoid adding an Engine-to-Infrastructure dependency. Ready means
  structurally consistent caller evidence only; it is not authenticated or
  fresh physical state. The semantic preview fingerprint is order/format
  invariant and distinct from `RawManifestHash`. Excluded/reparse scope blocks
  overlapping desired claims; unmatched paths remain non-authoritative
  not-observed candidates; extras never become deletes. Live destination
  validation, authorization, execution, and freshness remain future work.
  Full serial Debug build exited 0; CTest passed 14/14 (7.17s), and the direct
  preview suite passed all five groups. Qt deployment emitted only the
  nonfatal `VCINSTALLDIR`-unset warning. Diff/whitespace checks passed. BF-011C2
  was independently reviewed; the corrective
  follow-up recognizes nested case-insensitive `.bootstrapforge/journals`
  exclusions, enforces complete-snapshot counters and excluded ancestry,
  checks physical IDs share the root volume, bounds diagnostic text, propagates
  ancestor conflicts, and documents the root-ID semantic identity decision.
  It also fixes the scanner to preserve the observed case of a nested
  `journals` directory when recording descendants, rather than weakening exact
  parent spelling validation. New tests include nested real scanner metadata,
  malformed evidence, root profiles, and diagnostic limits. The full serial
  Debug build exited 0; CTest passed 14/14 in 6.52 seconds, direct preview tests
  passed all five groups, and `git diff --check` exited 0. Qt deployment had
  only the existing non-fatal unset-`VCINSTALLDIR` warning. BF-011C2-H independently verified and accepted.
- **BF-011C3 — Read-only live preview validation:** implementation and the
  corrective verification follow-up are independently verified and accepted.
  `LiveReconciliationPreviewBuilder` accepts validated desired state, a
  reviewed C2 preview, and a workspace root; it performs its own bounded
  `ScanDetailed` and rebuilds C2. The result separates root identity, semantic
  scope, raw-manifest provenance, and scan/preview policies. Bounded path and
  typed exclusion deltas share an evidence cap; diagnostics share the retained
  text budget, while identities are separately bounded. Successful-append
  counters are exact, moved-from results lose all match-like state, and blocked
  rebuilt previews expose only bounded C2 diagnostic codes/paths. C2 rejects
  complete evidence exceeding its recorded lower scan limits. Create
  candidates remain native-destination-unverified; no result grants authority
  or remains fresh after the scan interval. Windows scanner fixtures are
  skipped on unsupported platforms, which exercise the explicit Unsupported
  result only. No manifest reread, alias probe, execution plan, or mutation is
  performed. BF-011D is split into separately reviewed gates below.
- **BF-011D1 — Pure typed exact-byte replacement preparation:** implemented
  and independently verified/accepted, including D1-H corrections. It accepts bounded caller-supplied
  raw before/after byte views and claims, validates exact sizes and concrete
  BLAKE3 hashes, and returns a move-only immutable batch. It performs no file
  I/O, approval, journal publication, or mutation. The journal workspace
  identity remains an explicitly unverified candidate; the C2 root identity
  is separate and also caller supplied at this boundary. Changed records are
  bounded by journal v1's 48 MiB combined snapshot payload and 64 MiB encoded
  record limits, with framing charged to the latter. No-op requests are
  fingerprinted but retain no payload and require no journal bytes; all-no-op
  input is valid evidence with no changes. D1 has no CLI, GUI, Runtime, or
  executor integration.
- **BF-011D2A — Pure checked journal v1 codec bridge:** implemented and
  independently verified/accepted. It converts ready typed D1 evidence through
  the existing checked v1 codec, omits no-op entries, returns an explicit
  `NotRequired` result for all-no-op batches, and carries manifest/C2/root/
  target provenance separately because v1 does not encode it. The v1 trailer
  hashes the payload. Store's current `JournalFingerprint` exposes that
  payload digest; D2A separately computes a full encoded-byte BLAKE3. No file
  I/O, approval, publication, or mutation is performed.
- **BF-011D2B — Read-only live native binding:** implemented, pending
  independent Rogue review. `LiveExistingFileReplacementPreparer` accepts a
  ready validated manifest and reviewed C2 preview, performs its own full
  `ScanDetailed` under the reviewed scan policy, rebuilds C2 under the reviewed
  preview policy, and requires exact raw manifest, semantic, root and policy
  agreement. It derives the v1 workspace identity from the Store's verified
  root handle, then opens only changed existing regular-file update candidates
  through the Store's handle-relative path checks. Target handles deny ordinary
  writes/deletes and remain held with verified parent handles through final
  identity/path/size/time validation. Exact target bytes must match the scanner
  model and raw hash before D1 and D2A are constructed internally. Create
  candidates are explicitly deferred, unmanaged extras remain informational,
  and unchanged/create-only scope returns `NotRequired` without a record.
  There are no writes, approvals, journal publication, or execution. The
  manifest source file is not reread; handle release means freshness ends at
  return. A D2B result is evidence, not an execution token.
- **BF-011D3A — Private pinned live binding session extraction:** accepted
  after independent Rogue review. D2B now builds a private move-only RAII
  session owning the checked record, bounded provenance/metrics, verified root,
  target and parent handles, and the exact expected identity chains. Its private
  final revalidation uses only owned evidence, not scanner/C2/D1 views. The
  public read-only D2B API converts that session to the existing result and
  releases every handle before returning. Session types, handles and callbacks
  are absent from public callable API; there is still no publication,
  approval, or mutation path.
- **BF-011D3A-H — Private session verification correction:** accepted after
  independent Rogue review. The internal candidate disposition is set
  to `Ready` or `NotRequired` immediately before final verification; the
  verifier rejects every other state, checks the complete ordered record and
  pinned target correspondence for `Ready`, and checks the no-record/no-target
  shape for `NotRequired`. Native target handles are aligned to D1's canonical
  order by exact normalized path before transfer. Public result conversion
  fails closed if the private session success predicate is false. The move
  constructor and success predicate are also guarded for non-Windows builds.
  This remains read-only D3A work; D3B is not implemented.
- **BF-011D3B-A — Private prepared-record publication seam:** accepted after
  independent Rogue verification. The existing checked native journal
  staging/publication block is now a private helper used by legacy `Publish`
  after its existing record preparation. It retains safe-name and explicit
  publication approval checks, source/target revalidation, no-replace staging,
  flush, and post-publication identity and exact-byte verification. It is not
  a public raw-record publisher and does not add exact-byte execution.
- **BF-011D3B-B — Private guarded existing-file replacement primitive:**
  accepted after independent Rogue verification. The legacy
  journal-backed executor now routes its existing per-target stage/replace
  path through a private primitive whose guards bind the pinned root, journal,
  ordered target probes, physical identities, and read budgets. No public
  mutator or reconciliation execution API was added; legacy text planning,
  approvals, journal publication, no-op behavior, and result semantics remain
  the caller's responsibility and were regression-tested.
- **BF-011D3B-C1 — Private post-approval scope revalidation gate:** accepted
  after independent Rogue verification. It repeats the full bounded scan/C2
  comparison and exact native preimage read while the D3A session remains
  pinned; it exposes no standalone mutation authority.
- **BF-011D3B-C2 — Private session-bound publication gate:** accepted after
  independent Rogue verification. It binds the checked v1 journal to the
  verified workspace, ordered target and parent identities, and the approvals
  already collected. It publishes and pins the journal but performs no target
  staging or writes.
- **BF-011D3B-C3 — Opt-in guarded reconciliation execution:** implemented,
  pending independent Rogue verification. The single Infrastructure Store
  call reconstructs the D3A session, gets batch/per-file/publication approval,
  runs C1, publishes and pins one v1 journal, then replaces only existing
  regular-file update candidates through the shared guarded writer. No-op and
  create-only intents do not publish or write. Creates, deletes, and renames
  remain out of scope; no CLI/GUI/Runtime integration was added. See the C3
  implementation record below for budgets, tests and limitations.

BF-011D1 implementation verification (2026-11-28): serial VS 2022 x64 Debug
build exited 0; CTest passed 16/16 targets in 7.01 seconds; direct
`BootstrapForge.ExactByteReplacementPreparationTests` passed all seven groups;
`git diff --check` and targeted whitespace/final-newline checks exited 0.
Qt deployment emitted the existing non-fatal warning that `VCINSTALLDIR` is
unset. D1 subsequently independently verified and accepted with D1-H.

BF-011D1-H corrective pass (2026-11-28): fixed the interleaved ancestor-path
case using a bounded component trie; made result success depend on a still-ready
batch after moves; aligned superscript COM/LPT root rejection with C2; and
added necessary before-observation consistency checks against claimed scan and
preview limits. Serial VS 2022 x64 Debug build exited 0, CTest passed 16/16 in
7.60 seconds, direct D1 tests passed 7/7 groups, and whitespace checks exited
0. Qt deployment emitted the existing non-fatal `VCINSTALLDIR` warning. This corrective pass is independently verified and accepted; the checks do not authenticate caller-supplied evidence.

Rogue independent verification: serial full Debug build exit 0; 14/14 CTest
(6.61s), direct preview 5/5, direct physical snapshot 10/10, diff check 0.
Mixed-case nested journal scanner fix, volume IDs, exact complete counters,
excluded ancestry and conflict propagation reviewed. Nonfatal Qt VCINSTALLDIR
warning. BF-011C2/H accepted on owner continuation for informational scope.
Owner encourages Rogue/Codex constructive technical disagreement and strategic
recommendations; Rogue independently verifies each implementation before
acceptance. C3 begins with bounded live rescan comparison only; neither a
match nor a fingerprint authorizes writes or verifies native destination
absence. D starts with existing-file updates, not creates, after separate
authorization and execution design review.

Rogue independent verification: BF-011C3/H corrections reviewed; serial full
Debug build exit 0, CTest 15/15 (6.91s), direct C3 7/7, C2 5/5 and physical
snapshot 10/10, diff check 0. Nonfatal Qt VCINSTALLDIR warning. Non-Windows
execution and forced allocation failure not independently exercised. Accepted
on owner continuation for read-only scope. D1 is pure typed ReplaceBytes
preparation only; no publication or mutation. Journal v1 has distinct 48 MiB
combined snapshot payload and 64 MiB encoded-record default limits, with
record overhead charged to the latter. D2/D3 remain separate review gates.

Rogue independent verification: D1/H source and component trie reviewed;
serial full Debug build exit 0, CTest 16/16 (7.04s), direct D1 7/7, diff
check 0. Existing nonfatal Qt VCINSTALLDIR warning. D1/H accepted on owner
continuation for pure preparation only. Adopt Codex recommendation to split
D2: D2A pure checked v1 codec bridge from ready typed D1 evidence, D2B live
root/target binding. D3 remains separate guarded publication/execution gate.
No D1 or D2A result proves native identity, freshness or approval.

BF-011D2A implementation verification (2026-11-28): serial VS 2022 x64 Debug
build exited 0; CTest passed 16/16 in 7.96 seconds; direct
`BootstrapForge.RecoveryJournalTests` passed all eight groups and direct D1
passed 7/7 groups. The bridge was independently verified and accepted. The build reported existing nonfatal C++20 `u8path`
deprecation and Qt `VCINSTALLDIR` warnings. No D2B or D3 behavior was added.

Rogue independent verification: D2A source/codec and Store fingerprint
semantics reviewed; serial full Debug build exit 0, CTest 16/16 (7.71s),
direct recovery codec 8/8 and D1 7/7, diff check 0. Existing nonfatal Qt
VCINSTALLDIR and C++20 u8path warnings. D2A accepted on owner continuation
for pure preparation only. Distinguish v1 payload integrity digest (Store
JournalFingerprint) from complete encoded BLAKE3. D2B is a separate read-only
live binding gate; D3 remains guarded publication/execution review.

BF-011D2B implementation verification (2026-11-28): serial VS 2022 x64 Debug
build exited 0; CTest passed 17/17 in 8.08 seconds; the direct D2B suite passed
all five groups, as did direct D1 (7/7), recovery codec/bridge (8/8), Store,
physical snapshot, manifest validation, C2, and C3 suites. A different root is
rejected before scanning its contents. The existing Qt deployment emitted the
nonfatal `VCINSTALLDIR`-unset warning. Symlink coverage ran successfully; the
hard-link case passed on this filesystem. The existing Store short-name alias
fixture skipped because this filesystem does not provide an alternate short
name. D2B subsequently independently verified and accepted with D2B-H. It does not reread the manifest
file and does not keep handles after return.

BF-011D2B-H corrective implementation verification (2026-11-28): added
native directory-parent chain matching against complete scanner evidence,
including exact prefixes, spelling, kind, volume and physical IDs, and checked
the final temporary path reopen against both the scanned chain and pinned
parents. The private post-scan test seam successfully exercised replacement of
`src` and `src/nested` while retaining the same leaf file ID/bytes; a second
fixture changed leaf bytes to different same-size content before native open.
Both were rejected. Root path profile checks now precede native root opening;
the encoded v1 size and temporary recheck-directory handles are preflighted
before extra native target reads. Serial Debug build exited 0, CTest passed
17/17 in 7.53 seconds, direct D2B six groups and affected suites passed. The
Store alternate short-name fixture skipped because the volume has no alternate
8.3 name. Qt reported nonfatal `VCINSTALLDIR` unset. This corrective pass
was independently verified and accepted; no journal publication or production
target mutation was performed.

Rogue independent verification: D2B/H parent chain, final reopened identity,
root preflight and encoded/handle bounds reviewed. Serial Debug build exit 0,
CTest 17/17 (8.98s), direct D2B 6/6, snapshot 10/10, codec 8/8, D1 7/7,
Store passed with alternate 8.3 fixture skipped, diff check 0. Actual post-scan
parent-replacement and same-size byte-change fixtures passed without skips.
Nonfatal Qt VCINSTALLDIR warning; non-Windows not independently exercised.
D2B/H accepted on owner continuation for read-only binding only. Adopt
Codex D3A private pinned binding session extraction, preserving public D2B
read-only behavior; D3B is a separately reviewed end-to-end approval,
publication and existing-file replacement operation. No reusable approval
token, no new mutation authority in D3A.

BF-011D3A implementation verification (2026-11-28): private session owns the
checked record/provenance, bounded metrics, workspace root, target handles and
their exact parent chains. The public D2B preparer still performs the same full
scan, native target read/hash comparison, D1/D2A preparation and final
identity/path/metadata revalidation; it now returns through a session-to-result
conversion that releases native handles before public return. Session
revalidation compares its retained root and target/parent identities, paths,
volume and metadata without rereading target bytes. Deterministic isolated
fixtures verified target write-open and parent rename denial while the session
was pinned, release after public result conversion, and release after a
same-size post-scan target change caused a failed result; exception unwinding
also released the pinned session. Target-read metrics confirm final
revalidation adds no byte reads. Direct D2B now has seven groups. Full serial
VS 2022 x64 Debug build exited 0 and CTest passed 17/17 in 8.80 seconds. Direct
D2B passed 7/7; direct Store, codec/D2A, D1, physical snapshot, and existing
journal execution/rollback suites passed. Store's alternate short-name test
skipped because this volume has no alternate 8.3 name. Qt emitted the existing
nonfatal `VCINSTALLDIR`-unset deployment warning. Diff/whitespace checks passed.
This entry records implementation only; Rogue verification and acceptance
remain outstanding. The current read-only result has no freshness after return,
and the scan is not an atomic workspace snapshot. Peak memory was not
instrumented: temporary scanner/model/C2/D1 data is released before the session
phase is exposed to the private test boundary, but their earlier preparation
peak is not reduced or measured. No journal was published and no workspace
target was modified by the session code.

BF-011D3A-H corrective implementation verification (2026-11-28): final
verification now enters the explicit Ready or NotRequired branch rather than
running while the session still has its default Blocked state. It rejects
  other dispositions, verifies every ordered D1 record/provenance entry against
its pinned native target, and validates the empty NotRequired shape. A private
test audit counter plus a two-file mixed-case fixture whose input order differs
from canonical D1 order demonstrates both checks ran. Public conversion of an
invalid Ready session returns Unverifiable with no prepared record. The
non-Windows initializer and success-predicate compile defects were guarded;
only Windows/MSVC compilation was available, so non-Windows compilation was
not run. Full serial Debug build exited 0; CTest passed 17/17 in 8.01 seconds;
direct D2B passed 8/8, Store, codec/D2A, D1, snapshot, execution, and rollback
suites exited 0. Store's alternate short-name test skipped because the volume
has no alternate 8.3 name. Qt emitted the existing nonfatal `VCINSTALLDIR
warning. Diff/whitespace checks passed. This corrective pass is pending
independent Rogue verification and acceptance; no journal publication or
workspace target mutation occurred.

For D3B-C, keep one opt-in Store orchestration that reconstructs the live
binding internally and binds the ordered batch and each file approval to the
workspace identity, raw manifest hash, C2 semantic identity/policy, physical
IDs and paths, and exact before/after sizes and hashes. Collect all approvals
first, then reread each exact preimage and revalidate pinned root/parent/target
chains before publishing. Publish one bounded v1 journal into an already
existing verified trusted `.bootstrapforge/journals` directory using
no-overwrite semantics; do not create the directory. Verify and pin the
published journal before staging any target. Recheck the batch and each target
immediately before replacement, use the shared private handle-relative
writer with exact-byte guards, and stop on first failure while retaining the
journal and reporting partial/uncertain effects. Keep the v1 payload integrity
digest distinct from the full encoded-journal BLAKE3. A public D2B result is
evidence, never mutation authority. D3B-A's private publisher must be bound to
the session's derived workspace and target/parent identities before reuse.
Preserve the narrow Windows conditional-replace interval, unauthenticated v1
snapshots, and lack of multi-file atomicity or guaranteed directory-entry
power-loss durability.

BF-011D3B-A implementation checkpoint (2026-11-28): extracted the existing
checked record publication path to private `PublishPreparedRecord` and routed
legacy `Publish` through it after the same validation and codec preparation.
The helper revalidates the pinned root/journal directory and source targets,
requires explicit publication approval, checks destination collision, writes
and flushes an exclusive stage, revalidates targets before no-replace rename,
and verifies the published journal's identity and exact encoded bytes. This is
only a reusable internal publication boundary: there is no new Store API,
approval request type, or D3B session orchestration. Serial Debug build exited
0; CTest passed 17/17 in 8.16 seconds. Direct Store,
legacy execution/rollback, D2B, codec/D2A, D1, and snapshot suites exited 0.
Store's alternate 8.3-name fixture skipped because the volume has no alternate
short name. Qt emitted the existing nonfatal `VCINSTALLDIR` warning. Diff
check passed. D3B-A was accepted after independent Rogue verification for this
legacy-equivalent publication refactor only; it is not execution authority.
The complete D3B operation remains unimplemented. Existing tests used
isolated fixtures; no real project files were passed to an execution API.

Rogue independent verification: D3A/H candidate-state verification, canonical
native target ordering, fail-closed conversion and platform guards reviewed.
Serial Debug build exit 0, CTest 17/17 (8.15s), direct D2B 8/8, snapshot 10/10,
codec 8/8, D1 7/7, Store/execution/rollback passed, diff check 0. Alternate
8.3 fixture skipped; non-Windows compiler unavailable; nonfatal Qt warning.
D3A/H accepted on owner continuation for read-only binding. D3B is gated
opt-in existing-file replacement only, internally reconstructing pinned
session, approvals, verified no-overwrite journal and exact preimage
checks; no legacy Runtime/CLI/GUI integration or new creation/deletion.

Rogue independent verification: D3B-A `PublishPreparedRecord` and its legacy
call path reviewed. Serial Debug build exit 0, CTest 17/17 (8.34s), direct
Store, legacy execution/rollback, live binding 8/8 and codec 8/8 passed, diff
check 0. Alternate 8.3 fixture skipped; nonfatal Qt VCINSTALLDIR warning;
non-Windows not tested. Accepted for the legacy-equivalent private publication
refactor only. Full D3B remains unimplemented. D3B-B extracts a private
exact-byte guarded stage/replace primitive with legacy execution regression
verification; D3B-C integrates the opt-in reconciliation operation after
independent review. Future integration must bind the record workspace
identity, approved target identities, parent chains and exact encoded journal
bytes, explicitly account for repeated reads, and retain the pinned verified
session. The legacy publication helper alone is not execution authority.

BF-011D3B-B implementation verification (2026-11-28): the private guarded
stage/replace primitive is routed only through the legacy journal-backed
executor. Full serial VS 2022 x64 Debug build exited 0; CTest passed 17/17 in
8.23 seconds; direct Store, execution, rollback, live binding, codec/D2A, D1,
and physical snapshot suites exited 0. The alternate 8.3-name fixture skipped
because the volume provides no alternate short name. Qt emitted the existing
nonfatal `VCINSTALLDIR` warning; `git diff --check` and targeted whitespace
checks passed. No public reconciliation mutator or raw-byte test seam was
added. D3B-B was accepted after independent Rogue verification; D3B-C remains
unimplemented.

Rogue independent verification: D3B-B private guard and replacement source, legacy call path, stage/install verification and failure reporting reviewed. Serial full Debug build exit 0, CTest 17/17 (8.97s), direct legacy execution 6/6, rollback 9/9, live binding 8/8, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped; diff check 0. Nonfatal Qt VCINSTALLDIR warning and non-Windows untested. Accepted on owner continuation for legacy-equivalent private writer refactor only. Raw binary execution through this writer remains unverified. Proceed to D3B-C single opt-in existing-file reconciliation orchestration, with session-bound publication and full bounded post-approval rescan, explicit budgets, exact preimages, mandatory approvals and journal retention. No legacy integration or implicit creates/deletes.

BF-011D3B-C1 implementation verification (2026-11-28): an internal-only
post-approval check now rescans the complete workspace with the reviewed scan
limits, rebuilds C2 with the reviewed preview limits, compares raw manifest
hash, semantic fingerprint, root/policy/limits, and rereads exact original
target bytes and metadata through the still-pinned D3A handles. A private test
access seam simulates an approval-time unrelated file addition; the second
comparison rejects the changed scope. No production Store API, approval
callback, journal publication, or target mutation was added. Serial Debug
build exited 0; CTest passed 17/17 in 7.97 seconds; direct Store, legacy
execution/rollback, live binding, codec/D2A, D1, and snapshot suites exited 0.
The Store alternate 8.3-name fixture skipped because the volume has no
alternate short name. Qt emitted the existing nonfatal `VCINSTALLDIR` warning.
At this implementation checkpoint, C1 awaited independent Rogue verification;
D3B-C remained unimplemented.

Rogue independent verification: D3B-C1 post-approval scan, pinned native checks and exact preimage rereads reviewed. Serial full Debug build exit 0, CTest 17/17 (7.74s), direct live binding 9/9, legacy execution 6/6, rollback 9/9, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped; diff check 0. Existing nonfatal Qt warning; non-Windows untested. Accepted on owner continuation for private read-only subgate only. Full D3B-C remains incomplete. C2 session-bound publication gate next, C3 guarded execution/exception accounting and public opt-in integration only after independent review. Distinguish native failures from manifest mismatch; account cumulative scans and target reads in the eventual execution contract. No public mutation authority from C1.

BF-011D3B-C2 implementation checkpoint (2026-11-28): added a private
session-bound approval and recovery-journal publication coordinator, reachable
only through the source-private test access seam. It reconstructs the pinned
D3A session, obtains the batch, every changed-file, and publication approval
once, performs the mandatory C1 second full scan and exact preimage rechecks,
then publishes the pre-encoded v1 journal through the guarded existing Store
publisher. The publisher binds record workspace identity and every target,
parent, journal-directory, and ancestor identity to that session at each
validation pass. The journal is pinned with a reduced-access read handle; no
target stage or target write occurs in C2. No-op/create-only intent produces
no callbacks and no journal. The legacy publisher keeps its original target
vectors and approval flow.

C2 tests cover exact binary/NUL snapshots and digests in approval views, full
v1 readback, explicit approval order, missing/denied/throwing callbacks,
post-approval workspace drift, pinned target write/parent-rename refusal,
missing/reparse journal directories, unsafe names, collision, no-op and
create-only intent, exact and one-under budget boundaries for target bytes,
scan bytes, journal bytes, approval metadata, and native handles, plus a
post-publication observer exception with confirmed journal/no-target-write
accounting. Corrective tests mutate the same-length caller filename, workspace
path, and operation limits during approval and confirm the publication still
uses the exact values shown in the approval request. Other tests prove low
scan/target/handle caps fail before filesystem reads (including the one-scan
no-op path), and preserve scan counters when initial native binding fails.
Private publisher checkpoints now deterministically throw after rename and
after exact installed-byte verification, confirming truthful rename,
publication, pin, and uncertainty fields while the journal remains and source
files stay untouched.
The v1 journal captures default-stream bytes only, not ADS, ACLs, timestamps,
  or other file metadata. Publisher byte metrics update as read/write chunks
  transfer, preserving observed partial I/O when later error reporting throws.
  D3B-C2 is pending independent Rogue verification;
D3B-C3 guarded target execution remains unimplemented. This checkpoint is not
BF-011D3B-C completion and adds no public API or mutation authority.

Verification after BF-011D3B-C2-H: the final serial VS 2022 x64 Debug build
exited 0; CTest passed 17/17 in 8.08 seconds. Direct live replacement /
publication tests passed 17 groups; Store, legacy execution (6), rollback (9),
codec/bridge (8), D1 (7), and physical snapshot (10) executables exited 0.
Store skipped only the alternate 8.3-name fixture because this volume has no
short name. The existing nonfatal Qt warning reports `VCINSTALLDIR` unset.
`git diff --check` and targeted whitespace checks passed. Non-Windows was not
tested. No target writes occurred. BF-011D3B-C2 remains pending independent
Rogue review.

Rogue independent verification: C2/H owned inputs and filename binding, early operation budgets, conservative scanner/session/publisher handle reservation, publisher no-throw progress and legacy path behavior reviewed. Serial full Debug build exit 0, CTest 17/17 (7.98s), direct live binding/publication 17/17, legacy execution 6/6, rollback 9/9, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped, diff check 0. Nonfatal Qt VCINSTALLDIR warning; non-Windows untested. Handle reservation is source-derived, not a runtime meter. C2/H accepted on owner continuation for private publication only. Proceed to C3 single opt-in existing-file execution with same pinned session, preflight all execution budgets, per-target progress, ADS refusal and journal retention. No public partial workflow or legacy Runtime/CLI/GUI integration.


### BF-011D3B-C3 implementation (pending independent Rogue verification)

Added RecoveryJournalStore::ExecuteExistingFileReconciliationWithJournal as
one opt-in Infrastructure operation. It rebuilds a private D3A session from
validated desired bytes and the reviewed Ready C2 preview; caller-supplied D1
batches, records, live summaries, and handles are not accepted as authority.
The operation snapshots the workspace path, journal filename, and limits
before callbacks. Callback views are const synchronous borrows, valid only
during the callback. They expose the ordered exact before/proposed bytes and
hashes, root/target/parent identities, raw-manifest/C2/D1 identities, policies,
limits, journal location, deferred work, and separate v1 payload-integrity and
full encoded-record BLAKE3 digests. No native handle or reusable authorization
token escapes.

The operation supports existing regular-file update candidates only. It
requires the existing canonical .bootstrapforge/journals directory and a safe
.bfjournal name; it never creates directories or replaces an occupied journal.
Batch, each changed-file, and publication approvals run once in that order
before journal staging. The pinned session then performs the mandatory C1
second full scan and exact preimage checks. Only a published, flushed,
byte-verified and pinned v1 journal can proceed to target staging. The same
private session is retained through the shared guarded stage/replace writer
and final journal-bracketed target checks. No-op and create-only intent returns
NotRequired without callbacks or journal writes. Creates stay deferred and
unmanaged extras remain informational.

Reservations are checked before the first scan or native target read. Let T be
the sum of original bytes, A the sum of proposed bytes, N the changed-file
count, and E the exact encoded v1 record size:
- Full-scan I/O reserves two applied scan caps for updates and one for no-op.
- Target reads reserve 10*T + 3*A: the initial D3A/C1/publisher preimages plus
  post-publication, pre-stage, pre-rename, staged, installed, bounded
  failure-diagnostic where needed, and final target checks. Stage writes
  reserve A separately. The aggregate target cap is checked against
  10*T + 4*A; results expose read and write actuals/reservations separately.
- Journal I/O reserves E*(3*N + 4) for the exclusive write and the current
  publisher/execution readback and verification passes. E must also fit the
  v1 64 MiB encoded cap; combined before/after payload remains 48 MiB.
- Stream metadata reserves 9*N*8192 bytes for bounded FILE_STREAM_INFO
  queries. Each query is limited to 8 KiB.
- Approval metadata has a deterministic 16 MiB limit and is an estimate of
  retained metadata, not allocator capacity.
- Native handles use a conservative source-derived peak bound for scanner
  entries, root/parent/target/journal handles and overlapping publisher
  vectors. The default and hard cap is 131,072; this is not a runtime handle
  meter.

Target, scan, and journal byte caps default to 512 MiB; stream metadata
defaults to 384 MiB. Callers can set lower limits. The result separately
reports reservations and observed target, scan, journal, and stream-metadata
bytes. Exact-cap and one-under tests cover target, scan, journal, stream,
approval-metadata, and handle limits.

Before approval and again at each replacement boundary, bounded handle-based
checks enforce a default-stream-only target profile. Named alternate streams
and encrypted, compressed, sparse, system, integrity, pinned, and unpinned
files are refused. Native target checks also refuse reparse points,
directories, devices, offline files, and recall-on-access/open targets. Journal
v1 still captures only raw default-stream bytes; it does not preserve ACLs,
owner, timestamps, ordinary file attributes, or other filesystem metadata.
The journal is unkeyed and unauthenticated; directory-entry power-loss
durability is not guaranteed.

The operation stops on the first failure, retains every published journal,
and removes only a verified stage it owns. Preallocated no-throw progress
tracks stage creation, rename, exact installed-byte verification, confirmed
mutations, possible mutations, and residual artifacts. A throw after rename
but before installed verification remains uncertain even when the fixture
later observes the proposed bytes. A throw after exact installed verification
preserves confirmed progress. The Windows close-before-rename interval remains
a narrow race because native replacement has no file-ID compare-and-swap;
multi-file execution is not atomic.

A dedicated isolated-workspace executable now covers binary/NUL and UTF-8
updates, approval order and exact digests, journal-before-stage, Inspect and
explicit Rollback, no-op/deferred creates, declined/missing/throwing callbacks,
callback mutation of root/name/limits, initial same-size leaf and parent
replacement, post-approval scope drift, conflicting callback writes,
collision/unsafe names, exact and one-under budgets, ADS refusal, later-file
partial failure with retained journal/stage residue, and exceptions after
publication, rename, and installed-byte verification. Malformed UTF-8 desired
content cannot be expressed through the validated JSON manifest input; the
internal D1/journal codec tests cover arbitrary raw byte payloads. No
CLI/GUI/Runtime integration was added. The C3 implementation is pending
independent Rogue verification; BF-011D3B is not accepted until that review.

Local verification for this implementation: the serial VS 2022 x64 Debug
build passed, all 18 CTest targets passed, and the new C3 executable plus the
live-binding, journal-store, legacy journal execution/rollback, codec, D1, and
physical-snapshot executables each exited 0. `git diff --check` exited 0.
The build emitted the existing `std::filesystem::u8path` deprecation and Qt
`VCINSTALLDIR` deployment warnings. Windows was the tested platform; other
platforms and power-loss behavior were not verified.

### BF-011D3B-C3-H corrective review update (pending Rogue verification)

The public result now separates publication-time history from final checks:
`JournalPinnedAndVerified` means the journal was verified and pinned before
target execution. `JournalFinalVerificationAttempted/Succeeded` and
`TargetsFinalVerificationAttempted/Succeeded` report the final journal bracket
and ordered target observation independently. A final journal failure reports
`JournalFinalVerificationFailed`; a target-only final failure leaves
`JournalError` as `None`. Earlier pin success cannot overwrite either result.
The per-entry exception path also propagates stage residue to the aggregate
`TargetResidualArtifactPossible` flag.

Preflight now bounds the caller journal name and absolute root before copying
them, snapshots limits before callbacks, checks update-entry count and result
metadata before allocating step paths, and leaves `JournalPath` empty for
invalid input and NotRequired results. Physical identity fields are copied
exactly up to the explicit 100 KiB cap; they are never truncated to the
diagnostic limit. `MaxResultMetadataBytes` and
`ResultMetadataBytesReserved` cover bounded identities, result/step diagnostics,
relative paths, and root/name/journal-path copies. This remains a logical
preallocation estimate, not allocator telemetry.

Corrective tests cover final journal failure vs target-only failure, a stage
exception with confirmed global residue and no target mutation, invalid and
low-entry-cap refusal before scan/approvals, result metadata cap boundaries,
and exact long-identity copying. The native >1,024-character workspace case
was skipped because this filesystem rejected creation of that path; the pure
production-helper test still exercises exact identity output. The corrected
serial VS 2022 x64 Debug build passed; CTest passed 18/18 in 8.54 seconds; the
C3 executable passed 17 groups, with only its native long-path fixture skipped;
and the direct live-binding, Store, legacy execution/rollback, codec, D1 and
snapshot executables all exited 0. `git diff --check` passed. Existing
`u8path` deprecation and Qt `VCINSTALLDIR` warnings remain. C3 remains pending
independent Rogue verification.

Rogue independent verification: BF-011D3B-C3/H corrected publication-history versus final journal/target verification, exact bounded identity output, early input/result metadata caps and aggregate residual-stage accounting reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 18/18 (8.49s), direct C3 17 reported groups passed with native long-path subfixture skipped, pure exact long-identity helper passed; live publication 17/17, legacy execution 6/6, rollback 9/9, codec 8/8, D1 7/7, snapshot 10/10, Store passed with alternate 8.3 fixture skipped; diff check 0. Nonfatal u8path/VCINSTALLDIR warnings, non-Windows and power-loss behavior untested. BF-011D accepted on owner continuation for opt-in existing regular-file updates only, with documented default-stream, metadata, native race and non-atomic limitations. No legacy Runtime integration. The original BF-011A assessment proposed create-first D and update E; subsequent accepted architecture deliberately reversed that order because v1 journal supports existing-file exact snapshots but not prior absence. BF-011E now denotes guarded creation/recovery, starting with E1 read-only design assessment; BF-011F remains separate destructive/rename/symlink/relationship contracts. No real project target execution.

### BF-011E1 — guarded creation/recovery architecture assessment

**Assessment only; pending independent Rogue review.** No production code,
tests, journal format, CLI, GUI, Runtime behavior or mutation API changed.
This read-only review recommends a distinct creation-recovery record because
v1 stores path plus original/proposed bytes and raw hashes, but has no explicit
absent preimage, operation tag or created-object identity. Encoding absence as
empty original bytes would confuse a missing destination with an existing
zero-byte file; v1 Inspect/Rollback also restores bytes and cannot safely
remove a created object.

The recommended first creation contract is one existing parent chain and one
absent regular-file leaf per operation. Do not create parents, mix create and
update authority, process extras destructively, or infer deletes, moves,
renames, links or relationships. Reuse validated manifest bytes, reviewed C2
scope, bounded full scans and the private verified-directory/no-follow/
exclusive-stage/no-replace primitives. C2 create candidates remain
“not observed,” not verified absent. The legacy PhysicalExecutionBackend
CreateFile path recursively creates parents and opens with truncation, so it
is not the guarded E writer.

For one immutable record to carry the filesystem-assigned stage identity
before installation, approve first, revalidate the full reviewed scope and
exact native absence, exclusively create/verify a stage in the final parent,
then publish a separate creation record containing explicit Absent state,
desired bytes/hash, root and parent identities, stage identity, raw-manifest
and C2/policy provenance, and distinct payload-integrity/full-encoded
fingerprints. Only after journal verification may a handle-relative
no-replace rename install that exact stage object. This ordering leaves a
possible unowned stage if the process stops before journal publication:
never delete such an artifact by name or matching bytes. An intent-plus-
stage-bound pair of immutable records can reduce uncertainty but adds a
multi-record protocol and still has an unbound-stage crash window.

Recovery must classify identity and location, not claim authorship: only
explicitly approved, freshly verified exact stage IDs at the recorded stage
path or destination are candidates for handle-based removal. Same-content,
different-ID targets, missing/ambiguous objects, changed parents, aliases,
and unsafe paths block. The integrity hash is unkeyed; trusted directory ACLs
and human approval remain necessary, and no directory-entry power-loss
durability or multi-file atomicity is promised. The detailed evidence,
state transitions, tradeoffs, limits, test matrix and E2–E6 sequence are in
docs/BootstrapForgeReconciliationAssessment.md under BF-011E1.

Next review gates: E2 pure typed Absent-vs-empty intent; E3 read-only native
absence binding; E4A separate bounded codec and E4B read-only inspection; E5
single-file guarded install; E6 ownership/recovery assessment, with
post-release creation deletion unsupported unless a separate trusted
continuity contract is approved. Batch
creation and parent-directory creation remain later independent contracts.
No build was run because this was a docs-only assessment. BF-011E1 remains
pending Rogue review and owner acceptance.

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

Implemented a move-only, bounded pure intent API for one exact regular-file
`CreateCandidate`, based on validated desired state and a Ready C2 preview.
It encodes semantic `Absent` separately from `NotObservedInSnapshot`, binds a
domain-separated deterministic BLAKE3 identity to raw manifest/C2/root/policy
provenance, selected path/logical ID/content hash, observed parent chain,
deferred-scope counts and applied limits. It owns only the selected desired
bytes and bounded metadata; it does no I/O, native absence check, journal
encoding/publication, approval or mutation. Other creates and updates are
deferred; extras are informational. Unsupported, incomplete, moved, unsafe,
conflicting, raw-provenance-mismatched, or missing-parent evidence fails
closed. The public intent states that it is neither native absence proof nor
execution authority.

Limits are caller-lowerable: 32,768 preview entries; 4,096-byte paths; 255-
byte components; 256-byte logical IDs; 256 observed parent directories; 48
MiB desired file; 24 MiB copied metadata; 32 MiB streamed canonical identity.
Proposed content uses its own cap and is not limited by the scan's disk-read
cap. Existing C2 scan/preview limits remain identity-bound. Validated
manifest evidence retains the exact caller-applied validation limits and a
versioned policy tag, and E2 binds those values along with raw provenance.

The focused pure suite covers binary NUL and zero-byte files, root and nested
observed parents, deferred work, hashes/identity sensitivity, path casing and
reserved names, mismatched/moved/status failures, raw-vs-semantic provenance,
and exact/cap-minus-one bounds. C1 manifest validation also now computes the
explicit-empty flag before moving resource vectors, fixing a defect exposed
by E2: a non-empty validated manifest could otherwise be tagged empty.
Implementation is pending independent Rogue verification and owner
acceptance. No real workspace was scanned or modified by E2 tests. The final
serial VS 2022 x64 Debug build exited 0; CTest passed 19/19 in 8.65 seconds;
the directly run E2 and affected C1/C2/C3/D1/codec/live-binding/execution/
store/rollback executables exited 0. The existing 8.3 short-name Store case
skipped because the volume does not provide alternate names. The build had a
non-fatal vendored nlohmann unreachable-code and Qt `VCINSTALLDIR` warnings.

Next: BF-011E3 read-only native absence/parent binding, distinguishing exact
leaf `FILE_OPEN` not-found from missing parents/errors and checking long-name,
case-fold and short-name aliases under pinned parent handles. E3 must not
create or stage. Then E4A separate bounded creation journal codec and E4B
read-only inspection, preserving v1 strictly; E5 is the first guarded
stage-record/install operation. E6 destructive recovery is not preapproved:
if exact object continuity after restart cannot be established, retain
inspection/manual handling only. E2's semantic intent identity deliberately
does not include a future journal name, nonce, stage name or OS-assigned
stage ID; any later approval envelope must bind its selected operation
locator and protocol separately.

#### E2-H — exception-safety correction

The narrow follow-up places the full pure preparation path, including desired
byte hashing and intent ownership construction, inside one exception boundary.
Allocation and unexpected exceptions return `AllocationFailure`; the local
partial intent is destroyed and no Ready result is returned. Parent-path
scratch views use fixed arrays at the existing 256-directory hard cap. The
metadata byte limit and metric count retained text-field bytes only; they do
not measure allocator/container overhead or actual peak allocation. Exact
existing paths whose preview entry is `Unchanged` or `UpdateCandidate` report
`SelectedPreviewEntryNotCreateCandidate`; case-only spelling differences
remain `SelectedPathCaseMismatch`.

The focused tests cover existing empty and non-empty destinations and the
complete E2 suite. Allocation-failure injection was not added; exception
coverage was checked by source review. Serial Debug build exited 0, CTest
passed 19/19, and direct E2/C1/C2/C3/D1 plus affected journal suites exited 0.
The build emitted the existing non-fatal Qt `VCINSTALLDIR` warning. E2-H is
pending independent Rogue review and owner acceptance; E3 remains untouched.

Rogue independent verification: E2/H pure intent, canonical identity, C1 explicit-empty fix and applied policy, function-wide exception boundary, fixed parent scratch arrays and exact existing-leaf diagnostics reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 19/19 (8.51s), direct E2 8/8, C1/C2/live C3/D1/codec/live binding/integrated execution/Store/legacy execution/rollback all exit 0, diff check and targeted E2 whitespace 0. Native long-path and DOS 8.3 fixtures skipped; nonfatal Qt VCINSTALLDIR warning. Forced allocation failure not injected; source-reviewed only. Non-Windows untested. E2/H accepted on owner continuation for pure intent only. E3 next: reconstruct intent from validated desired and actual fresh scoped scan/C2, pin root and exact observed parent chain, bounded native read-only leaf absence and alias/collision checks, report interval observation only; no creation, publication or reusable execution authority. Retain two-record protocol and separately gated destructive recovery.

#### BF-011E3 — read-only native creation absence and parent binding

`LiveExactFileCreationIntentPreparer::PrepareSelectedFileCreation` now
reconstructs the E2 intent from the validated desired manifest and reviewed
C2 preview, performs a fresh complete `ScanDetailed` with the reviewed scan
and preview policies, rebuilds C2, and compares raw manifest provenance,
root version/path/physical ID, policy/limits, C2 semantic fingerprint and E2
intent identity. It accepts one selected regular-file create candidate only;
other creates and updates remain deferred and unmanaged extras remain
informational.

On Windows, a private move-only session pins the verified workspace and every
existing observed parent directory using no-follow, same-volume,
handle-relative opens. Each parent is matched by exact spelling and physical
ID to fresh E2 evidence, then the chain is reopened and checked. A bounded
native directory enumeration compares long and short names case-insensitively
with the selected leaf; two listing digests and two no-follow `FILE_OPEN`
probes are required. Only exact `STATUS_OBJECT_NAME_NOT_FOUND` under the
verified parent counts as the leaf being absent. Missing parents, collisions,
existing objects, access errors, incomplete enumeration, reparse or identity
ambiguity fail closed. The public result owns only the prepared E2 intent and
bounded metrics; it separately returns bounded reviewed and freshly observed
root, raw-manifest, C2 semantic and E2 intent identities. Native handles are
released before return. `Ready` is a bounded observation, not execution
authority or a continuing absence lock.

Caller limits can be lower than hard caps. The default directory-enumeration
reservation covers two passes of 16,384 entries, 64 MiB of validated record
spans and 1,024 native query calls each. The 64 KiB output buffer is cleared
before every query. Query-call and buffer-capacity/clear reservations are
reported separately and bound the buffer work to 64 MiB per pass and 128 MiB
across both passes. `GetFileInformationByHandleEx` does not report bytes
returned: `DirectoryEnumerationBytes` counts parsed record spans (including
inter-record padding and the final record through its filename), while
`DirectoryQueryBufferBytesProvided` records the capacity passed, not bytes
written by the OS. If the query cap is reached before the terminal
no-more-files response, the listing is incomplete. The reviewed full-scan
aggregate read cap is separately reserved.
The result exposes reviewed and observed identity summaries separately:
root identity, exact raw-manifest hash, semantic C2 fingerprint and E2 intent
identity. Root identity text is capped at 128 KiB per summary; the default
256 KiB identity-text cap reserves both summaries with overflow-safe
accounting. The opened canonical root identity must fit its input-derived
reservation before it is retained; normalization or alias expansion beyond
that bound returns `Incomplete`. The metric counts retained root identity
text bytes, not fixed-size hashes or allocator overhead.
Native handle reservation is a source-derived conservative formula based on
reviewed `MaxEntries`, `MaxDepth`, root path components, retained parent count
and verification opens; it is not a runtime OS handle meter. The enumeration
uses a fixed 64 KiB stack buffer, and no file content is read by E3 beyond the
fresh physical scan. Diagnostic count and path text are separately bounded.

Parent pins narrow rename/substitution windows but do not lock the directory
namespace against all creators. The regression attempts a competing leaf
creation at the pinned-parent boundary and requires either denial or a
non-ready result that detects the entry before return. On this volume the
competing creation succeeded, and the final listing rejected the observation.
The final directory
listing and absence probe still cannot prevent a leaf from appearing after
the last check. The conservative ASCII destination profile and native
long/short-name enumeration address observed case and 8.3 aliases; they do not
prove arbitrary alias absence on every filesystem or after handles are
released. E5 must repeat native checks after approvals and install only with a
verified atomic no-replace primitive. No stage, journal, file creation or
other mutation is performed here.

The focused E3 suite passes 17/17 and covers root/nested paths, interior-space
destination names and their case-fold collision, embedded NUL desired bytes,
malformed/truncated/misaligned synthetic native records, zero-length names,
invalid short-name lengths and comparison failures, parent replacement after
scan, a leaf appearing after scan, case-fold and directory collisions, final
leaf and replaced-parent symlinks rejected without following their targets,
missing parents, competing leaf creation, pin release, caller-input mutation
at a hook boundary, changed roots and workspace scope, exact and one-below
directory/query budgets, preflight budget rejection and existing
empty/non-empty destinations. The
private test seam runs only at real scan/binding boundaries and cannot inject
scan evidence or identity. Native long-path and DOS short-name alias fixtures
remain filesystem-dependent and were not demonstrated on this volume.
Implementation is pending independent Rogue verification and owner
acceptance. Non-Windows behavior is explicitly `Unsupported`; no portable
native absence claim is made. E4 codec/inspection and E5 installation remain
separate future gates.

Status mapping is explicit: `Ready` means every bounded scan, identity,
parent-chain, listing and final absence check completed. `Changed` reports a
different root/scope/intent, parent identity, present leaf, name collision or
changed listing. `Blocked` covers invalid limits/evidence and parents not
observed by C2/E2; `Incomplete` covers scan/listing budget and allocation
limits; `Unsupported` reports a platform or scan capability boundary; and
`Unverifiable` reports native open/enumeration/identity failures. A non-ready
result has no usable E2 intent.

Local verification before the E3-H corrective review was serial VS 2022 x64
Debug build exit 0, CTest 20/20 in 8.48 seconds, and direct E3 15/15. The
latest corrective verification is recorded below.

#### BF-011E3-H — native absence enumeration hardening

E3 now accepts the same interior ASCII spaces allowed by E2's validated
single-component path profile; leading/trailing spaces, reserved names,
tilde-prone components and the existing conservative restrictions remain
rejected. The directory record parser copies fixed fields and UTF-16 names to
aligned local storage, validates nonempty bounded names and short-name lengths,
checks `NextEntryOffset` against the native structure alignment, and fails
closed on malformed spans or `CompareStringOrdinal` errors. The query scratch
buffer is cleared before every call to prevent stale tail bytes from being
interpreted as records. The Win32 API supplies buffer capacity but no returned
byte count; metrics distinguish parser-accounted record spans and buffer
capacity/clear counts, without claiming OS transfer bytes. Each listing pass
is capped at 1,024 calls; reaching the cap before end-of-directory is
Incomplete. Opened root identity text must fit its reserved input-derived
budget before it is retained. E2 allocation-failure results map to E3
`Incomplete` with `AllocationFailure`.

The focused isolated suite passes 17/17, adding root/nested space-name success,
case-fold collision with a spaced name, synthetic malformed/truncated/
misaligned parser records, empty names, invalid short-name lengths, comparison
failure, query-buffer accounting, and a multi-page exact/one-under query-cap
fixture. No public API can turn parser fixtures into Ready evidence. Direct
verification: serial VS 2022 x64 Debug build exit 0; CTest 20/20 in 9.40
seconds; direct E3 17/17 and direct E2, C1/C2/C3,
physical snapshot, D1, codec, Store, live binding, integrated execution,
inspection and rollback suites all exited 0. The pinned-parent competing
create was detected. The 8.3 alias and >1024-character path fixtures remain
skipped on this filesystem; deterministic native access-denied and forced
allocation-failure injection remain untested. Non-Windows runtime is
untested. The build emits the existing nonfatal Qt `VCINSTALLDIR` warning.
E3-H remains pending independent Rogue review and owner acceptance; E4 is
not started.

Rogue independent verification: E3/H root/parent binding, FILE_OPEN absence, bounded native listing/parser, space-name compatibility, comparison failures, record versus buffer accounting, root identity reservation and E2 allocation status mapping reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 20/20 (10.65s), direct E3 17/17, E2 8/8 and C1/C2/live C3/snapshot/D1/codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0. Diff and targeted E3 whitespace checks passed. Native long-path and DOS 8.3 fixtures skipped; deterministic access denial/allocation failure and non-Windows untested. Nonfatal Qt VCINSTALLDIR warning. E3/H accepted on owner continuation for read-only interval observation only. E4A next: distinct bounded pure two-record creation codec with strict v1 separation, intent before stage and stage-bound evidence before no-replace install. E4B inspection remains read-only; E5 must rebuild and retain a private live session and repeat full scan/native checks after approvals. E6 destructive recovery not authorized by matching content or historical file ID alone.

#### BF-011E4A — pure two-record creation recovery codec

Added `CreationRecoveryCodec`, a pure, separate format for the two immutable
creation phases. Phase 1 binds E2's one-file intent, explicit `Absent` and
`NotObservedInSnapshot` states, exact desired raw bytes/hash, raw manifest and
C2 identities, applied policies/limits, reviewed root and ordered parent ID
claims, fixed conventional journal location, caller-selected operation ID,
both `.bfjournal` names and the reserved same-parent stage leaf. Phase 2 binds
the exact full phase-1 encoded BLAKE3, repeats the operation/location/destination
binding, and carries the claimed stage physical ID, size and raw hash. A typed
pair validator recomputes each encoding and checks their cross-links. A
standalone phase-2 record remains unpaired evidence.

The 24-byte header is `BFCREA\r\n`, little-endian `u32` version 1, `u8` phase
(1 intent, 2 stage), zero `u8` flags, zero `u16` reserved, and `u64` payload
length. Payload integers are little-endian; strings and desired bytes use
`u64` length prefixes; fixed hashes are raw 32-byte BLAKE3 values. The
32-byte trailer is BLAKE3 of payload only. The separately returned full
encoded BLAKE3 covers header, payload and trailer. Decoding checks strict
lengths, exact consumption, phase/enum/reserved values, content hashes,
canonical E2 identity, canonical re-encoding, safe paths/IDs and pair linkage.
The v1 replacement journal reader remains unchanged and rejects this distinct
magic.

Default limits are 64 MiB per encoded record, 48 MiB desired bytes, 128 MiB
combined encoded pair, 1 MiB retained metadata text, 4,096 path bytes, 255
bytes per component, and 256 parent directories. Callers may lower them.
Metadata accounting counts retained text bytes, not allocator overhead. The
codec emits deterministic caller-provided 64-bit operation IDs into names;
it does not generate randomness or guarantee uniqueness. A later publisher
must use exclusive no-replace publication and treat collisions as failure.
The root, journal-directory and stage IDs in these pure records are unverified
claims. Integrity hashes are unkeyed and prove neither authorship nor approval.

Engineering note: the two-record sequence is the smallest bounded immutable
bridge because v1's `originalBytes` field cannot represent an absent target
without confusing absence with an existing zero-byte file. A single mutable
record would add rewrite/torn-update semantics; an append-only framed journal
could reduce artifact count but needs its own durable framing and recovery
contract. The two-record protocol still has an intentional crash gap: after
an exclusive stage is created but before its stage-bound record is published,
the stage has no persisted ID link. Later inspection must classify this as
unpaired/uncertain; hashes or names alone must not authorize deletion.

Focused codec tests cover deterministic golden intent/stage encodings,
zero-byte and NUL content, exact raw provenance versus semantic identity,
round trips, cross-phase and v1 separation, corruption/truncation/trailing
bytes, refreshed-integrity semantic tampering, wrong operation/stage links,
volume and parent identity mismatch, moved-from readiness, and exact/one-under
desired, record, pair, path, metadata and parent caps. No filesystem calls or
mutations are part of this API. Allocation-failure injection, large hard-cap
fixtures, E4B inspection, E5 publication/install and E6 destructive recovery
remain outstanding. BF-011E4A is implementation-pending independent Rogue
verification; this entry is not a milestone acceptance.

#### BF-011E4A-H — pure codec consistency corrections

The follow-up preserves the E4A v1 wire format and established E2 semantic
identity. Standalone records must fit both the per-record and individual
pair-byte caps before hashing/copying; pair validation still checks the
combined total. Intent preview counters now account for every entry except
the selected create, parent counts and desired-policy path length are checked,
and stage path depth plus root/journal identity separation are validated.
E2 metadata and codec-retained metadata use their separate, matching caps.
Drive-root journal paths avoid a duplicate separator. Focused tests rebind
both integrity and E2 identity around malformed fields so they verify
structural rejection, not merely stale-hash detection.

For future E4B inspection, reuse a codec-owned validated visitor or bounded
summary projection instead of duplicating parsing or exposing unbounded
lifetime-sensitive spans. E4A-H implementation is pending independent Rogue
verification and owner acceptance. E4B remains separate and read-only.

Rogue independent verification: E4A/H pure creation codec, individual and combined pair budgets, exact deferred counters, independent E2 and codec metadata caps, stage identity/path constraints and drive-root path joining reviewed. Serial VS2022 x64 Debug build exit 0, CTest 21/21 (9.48s), direct creation codec 6/6, E3 17/17, E2 8/8 and C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0; diff and targeted whitespace passed. Native long path and DOS 8.3 fixtures skipped; forced allocation, maximum payload, non-Windows untested; nonfatal Qt VCINSTALLDIR warning. E4A/H accepted on owner continuation as pure codec evidence only. E4B next: explicit operation-ID read-only native inspection of both conventional records and stage/destination, checked pair and exact live root/parent/journal bindings, independently bounded observations, no ownership or deletion authority. Reuse codec checked internal projection, no duplicate parser. E5 remains separate publication/install; E6 historical ownership review not destructive authorization.

#### BF-011E4B — read-only creation recovery inspection (split implementation)

E4B1 adds only a private codec-checked metadata projection, encoded-pair
validation without duplicate record copies, exact desired-byte comparison, and
shared pure derivation of the operation's conventional artifact names. It has
no Store inspection result or native filesystem access. Rogue independently
verified and accepted the E4B1 `noexcept` exception-boundary correction.

E4B2 remains outstanding: an opt-in Store inspector keyed only by workspace
root and operation ID, with native verified root/journal/parent handles,
exact derived record names, strict phase/pair validation, bounded target and
stage observations, alias/stream checks, final revalidation, and explicit
non-authoritative state classifications. No E4B completion is claimed. E5
publication/install and E6 recovery/removal remain separately gated.

E4B1 verification: serial VS 2022 x64 Debug build exited 0; CTest passed
21/21 in 9.69 seconds; direct creation codec and all requested affected
manifest, snapshot, preview, replacement, Store, v1 codec, execution,
inspection and rollback executables exited 0. Diff and targeted whitespace /
final-newline checks passed. The build emitted the existing nonfatal Qt
`VCINSTALLDIR` warning. This verifies only the private pure projection
foundation; it does not verify or implement native E4B inspection.

##### BF-011E4B2 — native read-only creation recovery inspection

Implemented a single opt-in Store inspection call keyed by workspace root and
operation ID. It derives only the two exact conventional creation record names
and reserved stage leaf, verifies Windows root/journal/parent identities with
no-follow handles, validates record phases and pairs through the private E4B1
projection, and inspects destination/stage objects only from a valid bound
intent. The typed summary contains bounded states, relative locators, observed
IDs/hashes/sizes and separate final-verification status; it never returns
snapshot bytes or grants authorship, ownership, completion, cleanup or rollback
authority. No filesystem writes or discovery sweep were added. Non-Windows is
unsupported. Read/metadata/directory/handle/query/codec budgets and known
non-atomic/unauthenticated limitations are documented in the assessment.

Isolated coverage includes empty/intent-only/stage-only/paired states, install
and staging observations, conflicts and mismatches, replaced parent IDs,
binary bytes, v1 format separation, wrong workspace, tampering, hardlink,
reparse and ADS refusals, missing directory and read/codec/query budget
boundaries. Deterministic access denial, DOS 8.3, long path, forced allocation,
maximum payload and non-Windows execution were not verified. E4B2-H is pending
independent Rogue verification and owner acceptance. E5 publication/install
and E6 destructive recovery remain separate, unimplemented gates. No CLI,
GUI, Runtime, cleanup or mutation integration is included.

BF-011E4B2-H corrective hardening removes final-enumeration mutation of the
retained directory-evidence vector, fixes intent-only divergent-stage
classification, accepts operation ID zero consistently, bounds each record
and object read to its observed/pre-reserved size, and separates retained-text
budgets from stream-query reservation budgets. Private isolated fixtures cover
the vector-capacity boundary, appearing leaf/record drift, pinned writer
refusal/release, and exact/cap-minus-one limits. E4B2-H remains pending Rogue
review. E5/E6 remain deferred.

E4B2-H verification: serial VS 2022 x64 Debug build exited 0; CTest passed
22/22 in 10.14 seconds. Direct E4B2 inspection passed 14/14 groups, and the
creation codec plus affected E2/E3/C1/C2/live C3/snapshot/D1/v1 codec, Store,
live binding, integrated and legacy execution, inspection and rollback
executables all exited 0. Diff and targeted whitespace/newline checks passed.
The build emitted nonfatal Qt `VCINSTALLDIR` and existing `u8path`
deprecation warnings. Access-denied, long-path, DOS 8.3, forced-allocation,
maximum-payload and non-Windows cases remain untested. This implementation is
pending independent Rogue review; it does not authorize E5 or E6.

Rogue independent verification: E4B2/H stable final directory evidence, divergent-stage classification, zero operation ID, pre-reserved read bounds, separate stream query budgets and private final-drift fixtures reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.32s), direct inspector 14/14, codec 7/7, E3 17/17, E2 8/8 and affected C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0; diff and targeted whitespace passed. Native long paths/DOS 8.3, deterministic access denial, forced allocation, maximum payload, read-size growth injection and non-Windows untested; nonfatal Qt warning. E4B1 and E4B2/H accepted on owner continuation as read-only non-authoritative observation only. E5 split into A retained native creation session and approval/revalidation (no writes), B two-record publication/staging checkpoints, C no-replace installation and final verification; refine gates after source review. E6 historical ownership assessment separately gated, no destructive authority implied. No real project target execution.

##### BF-011E5A — retained native creation session and approval-bound revalidation

E5A extracts the real E3 Windows root/parent pins, fresh E2 intent and
provenance into a private move-only continuation session. The public E3
preparer still returns only its value observation and releases all handles.
The private E5A coordinator derives and pins the existing conventional
`.bootstrapforge/journals` chain, rejects aliases or occupied intent-record,
stage-record, and stage-leaf names, prepares the exact phase-one E4A record,
and presents separate batch, selected-file, and publication-protocol review
callbacks. Callback views are borrowed for the call and include exact desired
bytes, root/parent IDs, reviewed and observed identities, policy versions and
limits, artifact names, deferred scope, phase-one payload/full digests, and a
configured phase-two encoded-record size cap. The phase-two digest remains
unknown. The approved future-cap defaults are 512 MiB each for journal
transfers, target transfers, and codec work; 262,144 directory entries, 1 GiB
for directory records and query buffers, 16,384 directory and native-metadata
queries, 32,768 additional concurrent handles, 8,192 additional retained
handles, and 4 MiB metadata text. Callers can lower these ceilings; they are
not an E5B operation reservation.

After approval, E5A repeats the full scan/C2/E2 preparation under the same
reviewed limits, compares exact root/provenance/intent/parent evidence, checks
the retained phase-one bytes and both digests, reopens the pinned journal
directory chain, and repeats alias-aware absence checks for all derived names
and the destination. The private successful outcome retains native handles
and exact evidence for a later internal continuation. The test seam converts
it to a summary and releases the handles; no public session, approval token,
publisher, stage writer, or target mutator is added. E5A performs no writes.

The operation preflights two full scan caps and reserves four E3 directory
listings plus eleven artifact/destination listings from the configured
per-pass caps. The source-derived native-handle reservation includes both
scan peaks, concurrently retained sessions, and final transient probes.
The phase-two record maximum is an encoded-size cap only: E5A does not reserve
future journal/target transfers, codec work, stage I/O, or installation
readbacks. E5B must construct and validate a complete operation resource plan
against approved future caps before any effect. These reservations/caps are
not runtime OS-transfer or handle telemetry. An absent name remains a
point-in-time observation; the session does not lock future directory entries
or make the whole workspace atomic.

Before any E5B effect, existing E5A approvals bind semantic scope, content,
and protocol only. E5B must obtain separate approval for the exact phase-one
record before publishing it, then obtain approval for the exact stage-bound
phase-two record after the stage identity exists and before publishing that
record. Denial at phase two must report and retain the journal and stage
artifacts already created; installation must not proceed. E5C must define its
installation approval contract and use native no-replace installation. No
historical ownership or recovery authority follows from matching hashes or
IDs.

E5A-H snapshots the callback and private-hook structs before I/O, while the
callback context pointer remains borrowed for the call. After callbacks,
pure checks verify that the caller's desired manifest and reviewed C2 evidence
still match retained raw/semantic identities, root, policy, scan/preview
limits, and reconstructed E2 intent before the second scan can start. That
scan uses the originally retained limits. A different but otherwise valid
higher-cap review, changed desired evidence, or moved-from review is rejected
without starting the scan. The private continuation retains the full
operation limits and explicit future caps. All three approval views receive
those caps; they are ceilings, not a detailed future resource reservation.
Its readiness check verifies final observed absence, record/digest
correspondence, the full ordered native parent chain, and distinct same-volume
root, metadata, journal, and parent identities.

E5A-owned supplementary text (workspace, locator, and parent copies) is
counted in UTF-8 bytes under a separate cap. Borrowed E3/intent views and
desired/record byte buffers use their existing evidence or codec limits.
Codec projection metadata has its own cap. These bounds cover retained text,
not allocator overhead or measured peak memory.

E5A/H was independently verified and accepted as strictly read-only private
preparation. Isolated tests cover successful three-callback ordering, exact
binary approval views, callback denial/exception/missing approval, callback
and hook struct mutation, caller evidence mutation before the second scan,
workspace and destination drift, late leaf appearance, missing/colliding
conventional artifacts, operation limits, pin retention through the private
continuation boundary, release on return, and absence of all target/journal/
stage writes. It did not implement E5B publication or E5C installation; E6
remains separately gated.

Verification for this implementation run: the serial VS2022 Debug build of
all targets exited 0; CTest passed 22/22 (10.32 seconds).
The direct E3/E5A suite passed 22/22. Direct E4B2, creation codec, E2,
snapshot, C2, C3, D1, v1 codec, Store, legacy execution, rollback, integrated
execution, live replacement, and journal inspection all exited 0.
The successful E5A fixture observed all 11 reserved native absence checks. The Store's
alternate-short-name case and the long-identity filesystem case were skipped
because this filesystem did not provide the required aliases/path. The build
emitted a nonfatal Qt deployment warning because `VCINSTALLDIR` was unset.
E5A/H was subsequently independently reviewed and accepted. No E5B or E5C
write path was exercised in that earlier run.

Rogue independent verification: E5A/H callback and hook snapshots, pure pre-rescan caller evidence and policy/limit checks, retained full approved operation limits and future ceilings, parent/record/session readiness correspondence and approval metadata reviewed. Serial VS2022 x64 Debug build exit 0, CTest 22/22 (9.49s), direct E3/E5A 22/22, inspector 14/14, creation codec 7/7, E2 8/8 and affected C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback all exit 0; diff and targeted whitespace passed. Native long paths and DOS 8.3 skipped, forced allocation, maximum payload and non-Windows untested; nonfatal Qt VCINSTALLDIR warning. E5A/H accepted as strictly read-only private preparation, not publication or installation authority. E5B split B1 detailed protocol resource planning and exact phase-one publication/pin only, B2 exclusive target staging and exact stage-bound publication/pin. E5C no-replace installation separately reviewed; E6 destructive recovery remains unapproved. No real project target execution.

##### BF-011E5B1 — detailed plan and phase-one intent publication (pending Rogue verification)

E5B1 adds a private phase-one coordinator/test seam only. The three E5A
scope/content/protocol approvals remain, followed by a distinct approval bound
to the exact encoded intent, separate payload/full-record digests, operation
and locator identities, ordered parents, desired bytes, and detailed future
resource plan. Callback and hook tables are snapshotted. All approvals precede
the second full ScanDetailed/C2/E2 pass and native absence/identity
revalidation; no callback intervenes before the first write.

The plan derives exact P1 and measures prospective P2 from the fixed future
stage-ID encoding length without manufacturing a stage identity. For desired
length D it reserves journal transfers `4*P1 + (3*P2 + P1) + 2*(P1+P2)`,
target transfers `4*D`, codec input spans `(8*P1+4*D) + 3*(P1+P2) +
(P1+P2+D)`, plus phase-specific directory query/entry/record/buffer,
metadata-query, concurrent/retained-handle, and retained-text ceilings.
Phase-one journal transfer is one P1 write and three exact P1 readbacks
(temporary, published name, and retained pin). These are bounded work
reservations, not runtime OS-transfer or handle telemetry; future caps do not
guarantee B2/C will fit them.

The E5B1-H correction keeps cumulative byte/query/text/entry/record/buffer
ceilings separate from concurrent handle peaks. The final-installation
remainder subtracts phase one and phase two from every cumulative cap; handle
peak capacity subtracts retained handles, while phase peaks are combined with
`max()` rather than summed. The phase-one plan now reports an eight-handle
additional peak and one retained handle. Its three bounded
`FILE_STREAM_INFORMATION` calls each reserve an 8 KiB buffer; the API exposes
no returned-byte count, so the reported runtime byte figure is only the parsed
record prefix, not OS transfer telemetry. Other identity, attribute, and
final-path queries are outside this specifically named stream-query cap.

The operation reserves 30 configured directory-query passes: 11 existing
artifact passes, four post-scan checks, and 15 phase-one alias-aware listings
(five names before temporary creation, before rename, and after pinning).
Its operation-level limit reserves 26 exact native name probes; the successful
fixture observes 26. When a listing already finds a colliding name, the code
fails closed without a redundant native open, so failed-path observed counts
can be lower. Before temporary creation and again before rename, every
derived record, stage, destination, and temporary name is checked by bounded
listing and open-only native probing. After the final pin hook, fresh checks
require the intent record to remain the same object and all target, stage,
phase-two, and temporary names to remain absent; root, metadata, journal, and
ordered parent identities are reopened/revalidated. The pinned intent's
stream profile is checked before and after its final exact-byte read.

The writable journal-directory reopen no longer shares delete access. Rename
attempts are denied while that handle and the final pin are held, and allowed
after the private summary releases them. This narrows namespace races but does
not lock absent names or make the multi-step observation atomic.

After approval and revalidation, E5B1 releases the pinned read-only journal
directory handle and opens the same identity-relative directory with
FILE_ADD_FILE. It checks the original volume, physical ID, canonical path and
containment, then repeats alias-aware absence checks. An exclusive temporary
intent file is written, flushed, checked byte-for-byte, and renamed using the
native no-replace primitive. The published record is checked against both
digests and strict phase-one codec projection and held by a private read-only
pin. Failure after a temporary write reports possible residue; failure after
publication retains the intent. No automatic temporary cleanup is claimed.
This produces only a privately pinned phase-one continuation: it does not
create the destination stage, publish phase two, install the target, or expose
a public mutator.

The isolated suite exercises NUL-containing bytes, all four approvals,
exact/cap-minus-one boundaries for each future cap, denial and missing
approval, drift and collisions, publication progress/residue, and confirms
destination, target-stage, and phase-two names stay absent. Post-rename,
post-verification, and post-pin hooks also inject competing destination,
target-stage, phase-two-record, and temporary-name objects; final verification
fails while retaining historical publication facts. The pure codec
measurement test checks prospective stage-record size from fixed ID length.
Full serial VS2022 x64 Debug build and CTest passed 22/22; direct E3/E5A/E5B1
passed 24/24, creation codec passed, and affected C1/C2/C3, snapshot, E2/D1,
v1 codec, Store, execution, inspection, and rollback suites passed. The Qt
deploy step emitted a nonfatal VCINSTALLDIR warning. Long-path, DOS 8.3,
maximum-payload, allocation-failure, and non-Windows cases remain untested.
E5B1-H corrective hardening is implemented and awaits independent Rogue
verification. E5B2 stage/phase-two and E5C
installation remain outstanding. No real project target was executed.

Rogue independent verification: E5B1/H cumulative resource ceilings, restrictive writable journal directory, alias-aware three publication boundaries, final continuation verification, pinned record readback and stream checks, drift and pin-release fixtures reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.90s), direct E3/E5A/E5B1 25/25, inspector 14/14, creation codec 7/7, E2 8/8 and all affected C1/C2/live C3/snapshot/D1/v1 codec/Store/live binding/integrated execution/legacy execution/inspection/rollback exit 0; diff and targeted whitespace passed. Native long paths and DOS 8.3 skipped; case-sensitive directories, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. E5B1/H accepted for private phase-one publication only. B2 exclusive same-parent staging and exact stage-bound record publication next, with source-derived revised plans before any effects and explicit phase-two authorization. E5C installation remains separate; E6 historical ownership assessment not destructive authorization. No real project targets executed.

##### BF-011E5B2a — exclusive target staging after phase one (verified and accepted)

This private test seam continues only the actual in-call E5A/B1 coordinator.
After the exact phase-one intent is published, read back, pinned, and checked,
it revalidates the existing parent chain, opens only the selected existing
parent with the narrow `FILE_ADD_FILE` right, and creates the reserved target
stage leaf with exclusive `FILE_CREATE`. It writes the approved raw desired
bytes, flushes, verifies exact readback, stream profile, physical identity,
same-parent final path, and retains the stage pin through final checks. After
the last private fixture boundary it performs a second exact stage readback,
checking size, stable `FILE_BASIC_INFO` (excluding access time), identity,
path, link count and stream profile. Root-level files and nested parents are
covered. The destination stays absent; no phase-two record is published, no
cleanup/removal is attempted, and the stage is intentionally left for
read-only inspection as an unpaired stage.

The request view binds this stage-only intent before any effects. Existing
phase-one approvals remain required. The exact B2a plan row reserves one
desired-payload write and two exact reads (3× payload bytes), two phase-one
record rereads (2× encoded record bytes), five six-name alias-aware checks
(30 per-pass query slots), four stage and four phase-one stream-profile
queries, and their bounded query buffers. B2a adds three phase-one name probes
for its two reserved journal-temp names and final phase-two-temp absence check;
the combined successful operation reserves and observes 59 native name probes
(26 phase-one base, three conditional phase-one probes, and 30 B2a probes).
Phase-one's earlier journal-read counter remains historical; B2a rereads have separate counters. Tests cover
exact and one-under cumulative journal, target and stream-query caps. These
are reservations and parsed-record bounds, not measurements of OS transfers.
The reviewed full-scan policy is unchanged.

The selected parent is reopened with `FILE_ADD_FILE` for exclusive creation.
For a root-level destination, both root pins are released before reopening
the root. For a nested destination, both immediate-parent pins are released
while earlier ancestors remain pinned. The reopened handle must match the
prior physical ID and exact final path. This is a disclosed release/reopen
interval, not a continuous pin. The test seam returns only a summary and
releases all handles; it does not expose a public creation mutator or
execution authority. Failure after `FILE_CREATE` reports the retained stage
as possible residue. Ordinary writer and rename attempts are checked while
the stage, parent and journal pins are held.

B2a does not complete E5B2. The stage-bound record and its separate approval
must be prepared only after native stage identity exists. That later gate
needs a newly approved resource plan and an explicitly sized revalidation plan
for the expected protected-stage scope delta before phase-two publication.
The displayed B2b and E5C ceilings remain provisional; they do not claim that
later work fits. B2a reaches its private Ready continuation only after final
stage and pinned phase-one reads, chain checks and absent-name checks. The
phase-one historical final-continuation flag is not B2a final success. E5C
no-replace destination installation and E6 recovery/ownership decisions remain
separately gated.
There is no claim of power-loss directory durability, historical authorship,
or atomic multi-file behavior. No real project targets were used. B2a/H was
independently verified and accepted as recorded below.

Rogue independent verification: E5B2a/H exact final stage readback after last fixture boundary, stable size/basic metadata, same-object/path/link/stream checks, separate B1/B2a transfer counters, 3D stage and 2P1 additional journal transfers, final combined success only after journal/chain/name verification, and cap/exception/competing-name fixtures reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.78s), direct E3/E5A/B1/B2a protocol suite and all 15 other affected direct executables exit 0; inspector 14/14, codec 7/7, E2 8/8; diff and targeted whitespace passed. Long paths/DOS 8.3 skipped; case-sensitive dirs, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. B2a/H accepted for private exclusive same-parent staging only. Release/reopen gap remains explicit. B2b next: actual stage-bound record, separate approval, protected-artifact-aware postapproval scope revalidation and verified no-replace publication/pin. E5C destination installation and E6 ownership assessment separate; no historical deletion authority or real project target execution.

##### BF-011E5B2b — phase-two stage-bound record publication and pin (pending Rogue verification)

The private B2b continuation consumes only the same in-call, pinned B2a
session. It presents a separate phase-two approval over the exact stage-bound
record bytes, pair digests, stage identity and the previously approved scope
and limits. After approval it revalidates caller evidence, performs a bounded
full scan using the same reviewed policy, and compares the rebuilt scope with
the reviewed preview. The scanner's raw evidence must contain exactly the
expected phase-one journal and target-stage protected artifacts; only those
two verified in-call artifact exclusions are projected out for comparison.
Any other entry, exclusion, diagnostic, root, policy, or metric drift blocks
publication. The projection adjusts visited/excluded/protected-metadata
counters only for those exact two artifacts. The private scanner mode
recognizes only the pinned stage handle and permits compatible opens of the
already pinned target parent and journal directory; it validates those
directory pins against exact normalized path and physical identity evidence.
Sharing is read/write without delete sharing only for those pins, and for the
pinned root only when the target is root-level. Ordinary scans retain their
prior sharing behavior. Protected metadata directory nodes retain normalized
relative paths so pin checks can match them.

On a matching scope, B2b publishes the exact linked phase-two record using
exclusive staging and no-replace rename, verifies the encoded bytes and
pairing, pins the published record, then reads back both records and the
target stage before its final alias-aware names and root/metadata/journal/
parent-chain checks. The final pass verifies the intent and phase-two records
and target stage are present, while the destination and both temporary names
are absent. `DestinationAbsentAtFinalProbe` is set only by that final pass.
The plan reserves 24 directory-listing passes / 83 name probes; each pinned
byte read and phase-two journal write is checked against remaining transfer
budget before I/O. Phase-two stream metadata reports query count and parsed
buffer bytes separately from unobservable OS transfer bytes, with 19 queries
and 155,648 parsed-buffer bytes reserved. Temporary-record creation is
reported immediately after exclusive creation, before its write.
The destination remains absent: B2b has no install, cleanup, rollback, or
delete path. The private test seam releases all pins before returning and
confers no reusable authority. The successful fixture is inspectable as a
paired stage with destination absent; phase-two denial retains phase one and
the stage without publishing phase two. Failures never delete artifacts and
report rename/verification history separately from final continuation success
and possible temporary residue.

The third full scope scan has an explicit 256 MiB reservation in addition to
the earlier two scans; it does not raise the reviewed per-scan limits. Tests
cover acceptance of exactly the two expected protected-artifact deltas,
rejection of unrelated protected artifacts and scope drift, phase-two
approval refusal/exception, exact linked records, publication collision,
post-readback destination/temporary-name appearance, B1 rename interruption
with B2b requested, P2 temp-create/rename/pin interruptions, budgets, and the
absence of target installation. Full serial VS2022 x64 Debug build exited 0 with the existing
nonfatal Qt `VCINSTALLDIR` warning; CTest passed 22/22 in 11.63s, and all 21
direct test executables exited 0. `git diff --check` and targeted
trailing-whitespace checks passed. This B2b slice remains pending independent
Rogue verification. Long-path, DOS 8.3, case-sensitive-directory,
deterministic access-denied, allocation-failure, maximum-payload and
non-Windows coverage remain outside the verified set. E5C installation and
E6 recovery ownership decisions remain separate gates. No real project
targets were executed.

Rogue independent verification: E5B2b/H pre-I/O transfer limits, separate parsed stream metadata counters, true temporary-create boundary, independent phase-one/phase-two exception progress, verified restrictive scanner directory-pin sharing, exact expected-artifact scope projection and final name/chain checks after byte/pair verification reviewed. Serial VS2022 x64 Debug build exit 0, CTest 22/22 (11.38s), all 17 focused direct executables exit 0, inspector 14/14, codec 7/7, E2 8/8; diff and targeted whitespace passed. Native long paths and DOS 8.3 skipped; case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. E5B2b/H accepted for private stage-bound publication only; scope match is interval evidence and not installation authority. Next E5C explicit installation approval, bounded fourth scope scan permitting exactly P1/P2/stage protected exclusions, live paired record/stage verification and same-parent no-replace installation with final exact verification. E6 ownership assessment separately gated, no historical destructive authority. No real project targets executed.

##### BF-011E5C — guarded destination installation (pending independent Rogue verification)

The private, same-invocation creation protocol now has an E5C continuation
that requires a separate installation approval, revalidates caller evidence,
and performs a fourth bounded scan using the original reviewed scan policy.
Only the exact in-call P1, P2, and target-stage recovery exclusions are
projected out of the scope comparison. The stage is installed by handle-
relative no-replace rename into the exact absent destination leaf. Exact
destination bytes, both linked journal records, final names, and parent/root
chains are checked before a private Ready continuation is returned. Denial,
scope drift, collision, or uncertain post-rename verification never triggers
cleanup or rollback; both recovery records are retained. The private test
seam returns only a summary and releases native pins. No public mutator or
CLI/GUI/Runtime integration is included.

E5C remains pending independent Rogue verification. Its operation plan
includes the fourth scan under a separately approved byte ceiling, three
destination-payload reads (one pre-install and two post-install), two reads
per journal record, two pair-validation spans, 12 bounded directory passes,
15 stream-profile queries, and the bounded native handle/name checks. Final
destination bytes are rechecked through a same-ID reopened handle after the
last readback hook; the former stage-name observation is distinct from
residual ownership of the installed object. This is not a freshness lock or atomic
workspace snapshot. The narrow Windows final-check-to-rename race, unkeyed
record integrity, metadata limitations, lack of multi-file atomicity, and
absence of a directory-entry power-loss guarantee remain explicit. E6
ownership/recovery assessment is still separately gated; no real project
targets were used.

Implementation verification: serial VS2022 x64 Debug build exited 0, CTest
passed 22/22 in 13.25s, and 17 focused direct executables passed. Git diff
and targeted whitespace checks passed. The nonfatal Qt `VCINSTALLDIR` warning
remains. Long-path and DOS 8.3 fixtures were skipped; case-sensitive-directory,
deterministic access-denied, forced-allocation, maximum-payload, and non-Windows
coverage remain untested. E5C is implemented but pending independent Rogue
verification.

Rogue independent verification: E5C/H final exact destination read through separately reopened same-ID handle, historical install versus final verification, former stage-name observation versus owned residue, post-rename exception handling, and revised 3D/15-stream-query C reservations reviewed. Full serial VS2022 x64 Debug build exit 0, CTest 22/22 (12.22s), all 17 focused direct executables exit 0, inspector 14/14, codec 7/7, E2 8/8; diff and targeted whitespace passed. Long paths and DOS 8.3 skipped; case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning. E5C/H accepted as private same-invocation guarded no-replace installation, not public mutation or historical recovery authority. E6 begins as ownership and recovery architecture assessment only: no deletion, rollback or historical authority derived from record hashes, file ID or byte matches alone. Public integration separately gated. No real project target execution.

##### BF-011E6A — ownership decision (documentation only; pending Rogue review)

E4B records, object IDs, byte matches, and paired phase records are bounded
current observations, not authenticated historical ownership. Handles and
parent/name checks establish limited continuity only inside a live E5 call;
after release, file-ID reuse and namespace changes remain possible. Unkeyed
BLAKE3 and trusted ACLs do not authenticate authorship, and file flushes do
not guarantee directory-entry power-loss durability. Therefore E6 historical
creation deletion/rollback is unsupported and manual-only under the current
protocol. This supersedes E1's provisional exact-ID removal idea. The
assessment contains a decision matrix for every E4B status, record/object
state, and conclusion, plus the v1 rollback distinction and a bounded public
adapter/read-only UX sequence. A same-call E5 continuation remains the only
existing authority to finish its already approved operation; E4B does not
grant resume or cleanup authority.

No source/tests changed and no build was run. E6A is pending independent Rogue
review; no destructive API, CLI/GUI/Runtime integration, or historical
recovery behavior was added.

Rogue independent verification: E6A reviewed against actual E4B public enums and source classification, E5 private continuation and v1 rollback contract. All 4 statuses, 5 record states, 8 object states and 11 conclusions covered; intent-only divergent stage classified mismatch, both present conflict; no post-release ownership authority. Git diff --check exit 0, targeted documentation whitespace zero. Documentation-only; no rebuild required. E6A accepted, E1 provisional historical removal superseded: historical automatic creation rollback/deletion/resume/cleanup unsupported, read-only inspection and external manual resolution only. E7A next: single synchronous public Infrastructure creation contract and bounded result design, no public effect until independent review of contract and adapter. E7B guarded adapter, later read-only UX and application integration separately gated. No actual project target execution.

#### BF-011E7A — public guarded-creation contract (pending independent Rogue review)

Added public pure types and validation in
`Infrastructure/.../Generation/GuardedFileCreationContract.hpp`; no Store
mutator declaration or executable effect was added. The proposed next API is
one synchronous `CreateRegularFileWithRecovery(request)` call, with validated
desired state, Ready C2 review, absolute workspace root, selected relative
path, uint64 operation ID (including zero), bounded limits, and six required
callbacks: batch, selected file, protocol, P1 publication, P2 publication
after stage identity exists, and installation after pair verification.
Approval views are const borrowed data, exact only for callback duration,
contain no handles/token, and expose record bytes/digests only when available.
They include the applied desired-manifest policy/version, explicit-root flag,
reviewed scan/preview/E2 intent/codec limits, and operation limits. The caller
must keep borrowed inputs and context stable for the synchronous call; E7B
snapshots callback pointers and scalar/path inputs before native work and
revalidates evidence after callback boundaries. P1 bytes/digests are available
once P1 is prepared; P2 remains unavailable until the actual stage identity
exists. The result separates historical phase progress from the post-stage
and pre-install scans, final destination readback, and final names/chain
checks. Metric groups are independently available or absent, so unavailable
is not a measured zero. The report checks internal consistency only and is
not authority. Expected retained P1/P2 records are not residual artifacts;
the residual flag concerns temporary journal names. E6 historical creation
delete/rollback/resume remains unsupported/manual-only.

The full E5C plan has four 256 MiB scans (1 GiB aggregate) and 96 alias-aware
listing passes. It also reserves 95 native-name probes and 45 stream-profile
queries (368,640 bytes of 8 KiB query buffers): P1 3, stage 8, P2 19, and
installation 15. The private 512 MiB scan default and standalone E3 listing
defaults cannot fit that full plan. Public defaults reserve 1 GiB scan total;
4,096 entries, 16 MiB, and 128 calls per listing, yielding 393,216 entries,
1.5 GiB parsed-record capacity, 12,288 calls, and 768 MiB query-buffer
capacity. The four E3 binding scans reserve 64 diagnostics and 256 KiB path
text under the default binding caps. The later post-stage and pre-install
scans retain their exact reviewed scanner diagnostic limits separately (128
diagnostics and 512 KiB path text per default scan); these are not folded into
the binding aggregate. Pure validation uses the shared scanner, preview, E2,
and codec limit validators; it reports these fixed reservations and rejects
one-under caps. Public future-protocol additional concurrent-handle,
retained-handle, and metadata-text limits map one-to-one to their private
ceilings, while result-text storage has a separate cap. E7B must enforce that
mapping and still plan request-dependent records, transfers, handles and
metadata before any I/O. Insufficient but well-formed request caps map to
LimitExceeded; malformed caps map to InvalidLimits. The reviewed scan policy
is never lowered to satisfy operation totals.

The focused public contract suite and docs remain pending independent Rogue
verification. The full serial VS2022 x64 Debug build exited 0, CTest passed
23/23 (11.99s), the direct contract suite passed 7/7, and all 17 affected
creation/recovery/reconciliation executables passed directly. The direct
manifest test skipped DOS 8.3 alias coverage, Store tests skipped alternate
short-name coverage, and the filesystem rejected the over-1,024-character
workspace-path fixture. The build emitted the existing nonfatal Qt
VCINSTALLDIR warning. E7B is the only next gate allowed to add the single-call
native adapter; E6 deletion authority remains closed. BF-011E7A-H is not yet
Rogue-verified or owner-accepted.

Rogue independent verification: E7A/H public contract provenance, shared scanner/preview/E2/codec validation, 96 listings/95 native probes/45 stream queries, and progress/result semantics reviewed. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (12.80s), contract 7/7, 17 of 18 focused direct executables initially exit 0; manifest file adapter raw NUL/trailing-data fixture failed once, then three immediate reruns passed. Intermittent failure unresolved; do not count as clean initial direct run. Diff and targeted whitespace passed. E7A/H accepted as types only; E7B must reconcile IsSuccessfulReport requiring all actual groups per phase with actual private counters, never fabricate measured zero, and preserve exact effect history. Investigate intermittent manifest fixture before adapter acceptance. Native long path/DOS 8.3 skipped; case-sensitive directories, forced allocation, maximum payload, non-Windows untested; nonfatal Qt warning. E7B synchronous single-call public Store adapter only, no CLI/GUI/Runtime or historical deletion/resume. No real project target execution.

##### BF-011E7B — public guarded creation adapter (pending Rogue verification)

Implemented the single synchronous
`RecoveryJournalStore::CreateRegularFileWithRecovery(const GuardedFileCreationRequest&)`
entry point and its mapping to the private, same-invocation E5 coordinator.
The adapter snapshots the callback table/context, limits, root path, selected
path, and operation ID before native work; requires all six callbacks; rejects
same-thread recursive creation; and invokes the complete protocol only. The
approval bridge reports the exact public phase by callback slot (the private
coordinator groups the first three reviews under one purpose), passes
const borrowed phase views, and exposes P1/P2 bytes and digests only once
actually prepared. No native session, handle, resumable token, partial phase
API, CLI/GUI/Runtime command, or historical cleanup authority was added.

The public cap mapping covers the existing four reviewed-policy scans, 96
directory listing passes, 95 native-name probes, and 45 stream-profile queries
with 8 KiB query buffers, plus the existing transfer, codec, directory,
diagnostic, identity, handle, future-protocol, and result-text bounds. The
default scan total is 1 GiB for four 256 MiB scans. Request-dependent checks
remain checked and fail before the applicable observation/effect. The adapter
does not raise scanner or codec hard limits. Result metrics report operation
scan, byte-transfer, directory, and stream groups where the private source
collects them; codec-span and retained-metadata actuals, and unsplit per-phase
actual groups, remain unavailable rather than fabricated as zero. Directory
buffer capacities and parsed bytes are not reported as OS transfer counts;
native handle values remain reservations, not runtime measurements.

Public-call tests cover nested binary NUL creation, zero-byte root creation,
operation ID zero, all six distinct approval phases and their exact views,
callback-table mutation, recursion refusal, each callback denial and throw,
missing callbacks, one-under fixed caps before observation, changed desired
evidence, installation-time unrelated drift and destination competition,
and repeated operation ID collision without callback or overwrite. A
successful call releases native handles before returning; retained P1/P2
records are expected recovery evidence. It does not change E6's manual-only
historical recovery rule or E5's race/durability limits.

The final serial VS2022 x64 Debug build exited 0; CTest passed 23/23 (13.03s)
and all 22 built `BootstrapForge.*Tests.exe` targets passed directly. The
desired-manifest file-adapter test passed in CTest, in the direct sweep, and
in 20 consecutive focused reruns. Its assertion now prints status, bytes read,
fixture size, and diagnostic presence on failure. The earlier reported raw-NUL
failure could not be reproduced; no speculative production validator change
was made. The initial public adapter test exposed an approval-phase-label
mapping error, corrected to use the callback slot; the final suite passes.
The build retains the nonfatal Qt `VCINSTALLDIR` warning. Long-path and DOS
8.3 coverage remains filesystem-limited; case-sensitive directories,
deterministic access-denied, forced allocation, maximum-payload, and
non-Windows coverage remain untested. E7B is implemented and pending Rogue
independent verification; no owner acceptance is claimed here.

###### BF-011E7B-H — corrective public adapter boundary hardening (pending Rogue review)

The adapter owns original raw-manifest/C2 provenance before callbacks and no
longer reads caller-owned evidence after the coordinator returns. Failure
phases follow explicit private boundary markers; public reasons distinguish
destination collision, recovery-artifact collision, and scope drift. Callback
counts include only user callbacks actually entered. Approval stage identity,
size, and hash remain unavailable until the native stage is verified, and
result locator length caps are enforced before copies. Resource projections
preserve incremental versus cumulative handle semantics and leave unmeasured
phase metrics unavailable.

Tests cover moved/replaced desired and preview inputs from callbacks, original
provenance retention, failure phase/reason and mutation progress, unavailable
pre-stage identity fields, and exact/one-under result locator budgets. A
focused regression found and fixed a dangling prefix `string_view` in the new
locator comparison. A one-under budget fixture was corrected to account for
its pre-existing metadata directory while still checking no journal or target
artifact was created. The raw-NUL validator behavior was unchanged.

Serial VS2022 x64 Debug build exit 0; CTest 23/23 (13.33s); all 22 direct test
executables exit 0; the desired-manifest validation executable passed 20
additional consecutive runs. The previously reported intermittent raw-NUL
file-adapter failure remains unreproduced; the fixture reports bytes read,
file size, and diagnostic presence if it recurs. The file adapter compares
file ID, length, link count, canonical path, last-write/change times,
attributes, and pinned ancestor state before and after reading. `git diff --check`
and targeted whitespace checks passed. The only build
warning was the nonfatal Qt
`VCINSTALLDIR` warning. Long-path/DOS 8.3 fixtures remain filesystem-limited;
case-sensitive directories, deterministic access denial, forced allocation,
maximum payload, and non-Windows remain untested. BF-011E7B-H awaits Rogue
independent review; no owner acceptance is claimed. No real project target
execution occurred.

#### BF-011E7B-H2 — final result-mapping correction (pending Rogue review)

The public result now maps generic final-boundary artifact/native/record or
journal verification failures to `FinalVerificationFailed`, while retaining
specific limit/allocation reasons and earlier P1/P2 publication mappings.
One `noexcept` result-construction fallback preserves native progress and
uncertainty independently: a confirmed install with complete native
verification but failed report construction is `Partial` at
`ResultConstruction`, not falsely native-`Uncertain`; native uncertainty
still produces `Uncertain` with installation uncertainty scoped to the
destination operation.

Pure mapping regressions cover these cases. Serial Debug build passed, CTest
23/23, guarded contract suite 9 groups, and all 22 direct executables passed;
`git diff --check` and targeted whitespace checks are clean. DOS 8.3 and
alternate short-name cases skipped because the volume does not provide those
aliases; the >1,024-character identity fixture was rejected by the filesystem.
The nonfatal Qt `VCINSTALLDIR` warning remains. BF-011E7B-H2 awaits Rogue
independent review; no owner acceptance is claimed.

Rogue independent verification: E7B/H/H2 reviewed actual public adapter and final reason mapping, noexcept fallback preserving native effects and independent uncertainty, original input provenance, actual phase and callback boundaries, locator budgets and verified stage evidence. Full serial VS2022 x64 Debug build exit 0, CTest 23/23 (13.39s), all 22 direct executables exit 0, public contract 9/9, diff and targeted whitespace passed. Prior raw-NUL manifest fixture failure remains unexplained but did not recur; diagnostics retained. Long paths/DOS 8.3 skipped; case-sensitive directories, deterministic access denial, forced allocation, maximum payload, non-Windows untested; nonfatal Qt warning. E7B/H/H2 accepted as synchronous guarded Infrastructure creation API. E7C next: bounded read-only CLI creation recovery inspection using E4B, no mutation or historical authority; creation execution CLI and GUI/Runtime remain separate gates. No real project target execution.

#### BF-011E7C — read-only creation recovery CLI inspection (pending Rogue review)

Implemented a JSON-only `creation-recovery-inspect` command using the E4B
Infrastructure inspector. Its only locator inputs are absolute workspace and
canonical uint64 decimal operation ID; it derives conventional artifact names
and exposes only lowerable aggregate record/object read caps. JSON maps all
inspection statuses, conclusions, reasons, record/object states, four evidence
roles, separate record digests, workspace identity digest, applied limits, and
actual versus reserved counters. It does not emit absolute paths, raw payloads,
or native diagnostic detail and expressly grants no historical ownership or
recovery authority. It performs no mutation and does not change v1 recovery.
Isolated process fixtures cover empty through paired/conflicting/mismatched/
corrupt/wrong-workspace evidence, separate pair/final verification, record and
workspace digests, parser boundaries, cross-format rejection, output bounds,
disclosure, lower-only record/object caps, and no-mutation checks. BF-011E7C
awaits independent Rogue review; no owner acceptance is claimed. Verification:
serial VS2022 x64 Debug build exit 0,
CTest 23/23 (13.61s), and all 22 direct test executables exit 0. The nonfatal
Qt `VCINSTALLDIR` warning remains; non-Windows CLI behavior was not run. No
actual project workspace was inspected.

E7C-H correction (pending Rogue review): generic search-option insertion no
longer runs for creation inspection after its dedicated allowlist is selected.
The process suite checks generic, journal, apply/preview, summary, and
fingerprint options against a nonexistent root, plus creation-only ID/read-cap
flags against every existing action. Repeated JSON/workspace/ID/cap options
also fail. Invalid combinations return exit 2 with
bounded JSON, no creation-inspection result, no path disclosure, and no root
creation.
H verification: serial VS2022 x64 Debug build exit 0, CTest 23/23 (14.22s),
all 22 direct test executables exit 0, and the targeted process suite passed.
Nonfatal Qt `VCINSTALLDIR` warning. Long-path/DOS 8.3 cases remain filesystem-
limited; case-sensitive directories, deterministic access denial, forced
allocation, maximum payload, and non-Windows remain untested. No real project
workspace target was executed. BF-011E7C remains pending Rogue review.

Rogue independent verification: E7C/H actual CLI parser dedicated allowlist and cross-command guard reviewed; 19 independent invalid-argument invocations exit 2 with no inspection field and nonexistent temporary root remained absent. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (14.17s), all 22 direct executables exit 0, diff and targeted whitespace passed. E7C/H accepted as read-only CLI creation recovery interface. No historical ownership or recovery mutation, no real workspace inspection. E8A next: read-only desired-manifest reconciliation CLI preview and reviewed identity handoff; execution separately gated. BF-011F destructive/rename/symlink/relationship contracts remain separate. Prior intermittent manifest fixture failure not reproduced; long paths/DOS 8.3 limited, case-sensitive directories, deterministic access denial, forced allocation, max payload and non-Windows untested; nonfatal Qt warning.

#### BF-011E8A — read-only desired-manifest reconciliation CLI preview (pending Rogue review)

Added JSON-only `reconcile-preview --workspace <absolute-directory> --manifest-file <absolute-file> --json`. It uses the C1 bounded file validator, a physical scan and C2 preview, then C3 fresh read-only revalidation. C1 performs one bounded file observation; C2 and C3 reuse its owned result and do not reread the external manifest path. The handoff describes that single manifest observation plus two workspace scan intervals. The manifest is not silently excluded if it resides inside the scanned workspace. The exact option allowlist rejects generic inspection, generation, recovery, and output controls before filesystem access. Output has separate validation, initial scan, preview, and live-revalidation statuses; raw-manifest and semantic identities; a digest of workspace-root identity; policy/limit and metric evidence; bounded ordered entries, exclusions, action counts, and diagnostics. `serializedBytes` reports exact physical stdout bytes including the platform newline; array counts reconcile engine and output omissions, and not-run source counts are null. It contains no payload bytes, absolute paths, or native diagnostic text. No E2 selected-create intent, Runtime, executor, approval, or mutation is exposed.

The 1 MiB JSON cap and per-array row/text bounds report source/returned/omitted counts. Any omissions make the output nonreviewable and return an incomplete exit. A complete C3 match is only a bounded observation interval, not authentication, approval, native absence, or freshness after return. Fixed C1/B/C2 policies are used without limit overrides. Isolated process tests cover stable identities, formatting-only raw provenance changes, workspace content changes/unmanaged extras, updates, manifest placement, invalid input/missing root, truncation, disclosure, parser allowlisting, duplicate/cross-command options, and no mutation. Verification and platform limitations are recorded in `BootstrapForgeReconciliationAssessment.md`. BF-011E8A awaits independent Rogue verification; no acceptance is claimed.

E8A-H2 corrective reporting (pending Rogue review): source counts now exclude pre-mapping CLI omissions, while omitted totals combine engine, mapping, and final-output omissions once. A 4,300-entry isolated process fixture verifies exact C2/C3 source counts through all caps. Final output bounding cannot promote an initially ineligible handoff, separate upstream diagnostic omissions make the output truncated, and blocked/unsupported/unverifiable native outcomes retain exit 7. Pure policy tests cover match, changed, incomplete, blocked, unsupported, unverifiable, upstream-only omission, and handoff cases. Full serial VS2022 x64 Debug build exit 0, CTest 23/23 (19.63s), all 22 direct test executables exit 0 individually, `git diff --check` exit 0, and targeted whitespace check clean. The nonfatal Qt `VCINSTALLDIR` warning and existing `u8path` deprecation warning remain. Long-path/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows behavior remain untested; the earlier raw-NUL intermittent failure remains unreproduced. No real project workspace was previewed or mutated.

Rogue independent verification: E8A/H/H2 actual source arithmetic, engine versus CLI omission counts, monotonic handoff eligibility, upstream diagnostic omissions, and blocked status priority reviewed. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (19.00s), all 22 direct executables exit 0, diff and targeted whitespace passed including private CLI policy header. The H independent raw process stdout exact 8688/8688 bytes and H2 real 4300-entry fixture/pure policy tests verify corrected accounting. E8A/H/H2 accepted as read-only C1/C2/C3 CLI preview with one validated manifest observation and two workspace scans, not execution authority. E8B1 next: opt-in selected E2 read-only handoff and strict expected-identity comparison foundation; actual CLI creation execution E8B2 separately reviewed. Long paths/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt warning, earlier intermittent manifest failure unreproduced. No real project workspace previewed or mutated.

#### BF-011E8B1 — selected E2 handoff and typed identity comparison (pending Rogue review)

Added opt-in `reconcile-preview --select-create <exact-canonical-relative-file-path>`. It reuses the actual C1 validated result, Ready C2 preview, C3 matching rescan, and pure E2 preparer with the same default limits as the Store contract. C1 still performs exactly one external manifest observation; C2/C3 reuse its owned bytes. The optional JSON reports the selected logical ID/path, regular-file kind, exact desired size/hash, E2 identity, raw/C2 identities, applied policies/limits, deferred work, and bounded observed parent identities. `Absent` is required preimage semantics; `NotObservedInSnapshot` is the C2 observation, and native absence remains false. No bytes, approval, operation ID, or execution authority is exposed. Omitted evidence keeps selection and overall handoff nonreviewable; generic preview output remains unchanged when the option is absent.

Added a private typed expected-identity helper for the future E8B2 command. It requires nonempty expected raw-manifest, C2 semantic, and E2 fingerprints, exact relative selection, a successful typed E2 result, and the default applied policy set; it does not consume JSON report fields. E8B2 remains a separate gate: reread the external manifest, rebuild and verify complete eligible C1/C2/C3/E2 evidence, compare identities before approvals, then invoke the public guarded Store operation with all six explicit interactive approvals. No E8B2 execution command or mutation was introduced.

Isolated process and pure tests cover deterministic intent, path/content/raw-format changes, empty and escaped-NUL bytes, safe exact path parsing, update/directory/extra/missing-parent/unsupported-evidence refusal, bounded parent evidence and omission safety, disclosure, cross-command flags, moved/unready/nondefault-policy typed comparison, and no workspace mutation. A 665-byte relative parent chain passed in the bounded native fixture; longer maximum-path/UNC variants and DOS 8.3 aliases remain untested. The selected preimage observation is now null unless typed E2 preparation succeeds; `absent` remains the requested preimage semantics, and native absence remains false. Present-but-empty expected raw/C2/E2 hashes are rejected. Serial VS2022 x64 Debug build exit 0, CTest 23/23, all 22 direct test executables exit 0 individually, `git diff --check` and targeted whitespace passed. Case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows behavior remain untested; Qt and existing `u8path` warnings are nonfatal. The earlier raw-NUL manifest intermittent failure remains unexplained and unreproduced. BF-011E8B1 and this narrow H correction are pending Rogue independent review; no real project workspace was previewed or target executed.

E8B1-H verification: full serial VS2022 x64 Debug build exit 0, CTest 23/23 (26.05s), and all 22 direct test executables exit 0 individually. The process suite now checks root-level, nested, empty, and NUL-bearing successful selections, plus null observation for failed or unrun E2 cases; pure policy tests reject each present-but-empty expected hash. `git diff --check` exited 0 and targeted trailing-whitespace checks were clean across all seven edited/new files. The existing Qt `VCINSTALLDIR` and `u8path` warnings are nonfatal. BF-011E8B1-H remains pending independent Rogue review.

Rogue independent verification: E8B1/H actual typed E2 selection, canonical path check, expected fingerprint matcher and complete report bounding reviewed. Failed/unrun E2 observation now null and only successful typed preparation exposes not_observed_in_snapshot; required absent is semantics not proof. Independently retested existing directory, valid new file, and undeclared file (exits 7/0/7, observation null/not_observed_in_snapshot/null, only valid selection reviewable, target absent). Serial VS2022 x64 Debug build exit 0, CTest 23/23 (25.72s), all 22 direct executables exit 0, diff and targeted whitespace passed. E8B1/H accepted as read-only selected review handoff. E8B2 next: separate strictly interactive one-file creation CLI using exact fresh typed evidence and all six guarded Store approvals, no automatic recovery or legacy Runtime. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings and prior intermittent manifest failure unreproduced. No real project target executed.

#### BF-011E8B2 — interactive reviewed single-file creation CLI (pending Rogue review)

Added strict JSON-only `reconcile-create`. It requires an absolute workspace and external manifest, one exact selected canonical relative path, canonical uint64 operation ID (including zero), three nonzero expected raw-manifest/C2/E2 BLAKE3 identities, and `--json`. No defaults, automatic selection, generic flags, noninteractive approval option, stdin manifest, journal override, limit escalation, resume, rollback, or cleanup are accepted. Piped affirmative stdin is refused before manifest/workspace IO.

The command rebuilds C1/C2/C3/E2 evidence from one fresh manifest observation and two workspace scan intervals, checks the three typed expected identities and selection, and requires the complete eligible bounded preview projection. It then calls the public E7B Store method once, with six separate synchronous phase-bound prompts and no legacy Runtime. The preexisting conventional journal directory is required. Prompts display bounded review data, not absolute paths or content bytes. A denial or failure after effects retains the records/stage; no automatic cleanup is offered. Bounded JSON distinguishes confirmed changes, uncertainty, historical effects, final verification, and actual versus reserved metrics. Exit 0 requires Store success plus all six verified callback phases; exits 2/5/6/7/8 distinguish invalid arguments, noninteractive use, pre-effect denial, pre-effect failure, and partial/uncertain effects.

Isolated CLI tests cover binary/NUL success and recovery inspection, all six denial and EOF points, changed expected hashes/raw manifest/C2 scope, a destination appearing during approval, truncated review evidence, absent journal directory, operation artifact collision, parser/cross-command isolation, maximum uint64 parsing, and refusal of piped `yes` without path access. No real project target was executed. Full serial VS2022 x64 Debug build passed; CTest passed 23/23 (38.10s), all 22 direct test executables exited 0 individually, and the CLI process suite passed. E8B2 awaits independent Rogue review. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows behavior remain untested; prior intermittent raw-NUL manifest failure remains unexplained and unreproduced. Nonfatal Qt `VCINSTALLDIR` and `u8path` warnings remain. No historical creation rollback, cleanup, or resume is supported.

BF-011E8B2-H correction adds one fixed-buffer projection fallback for output-size and report-construction failures, with native result facts preserved or explicitly unknown if no Store result exists. It keeps confirmed change separate from possible mutation, marks report completeness incomplete, and never appends a second JSON document after a failed stream write. Operation counts now distinguish verified completion from an attempted partial operation; the returned Store identity must match the request before exit 0. Approval prompts must be fully written and flushed before input is read. The six callback views are checked for stable P1 identity, later P2/stage identity, deferred scope, and codec limits. Failing-prompt and partial-stdout tests verify input is not consumed and no second JSON record is appended. Private fallback and evidence-snapshot tests cover report loss and cross-phase drift. Full serial VS2022 x64 Debug build exited 0; CTest passed 23/23 (37.86s); all 22 direct test executables exited 0 individually; the CLI process suite passed. BF-011E8B2-H awaits independent Rogue review.

BF-011E8B2-H2 (pending independent Rogue review) adds one explicit final flush after the single normal or fallback JSON write. A write/flush failure returns exit 8 and never retries output; stream success means write/flush succeeded, not durable delivery. Tests cover sync returning failure and throwing, including a complete accepted report followed by failed sync; the native file and journal pair remain, and native verified completion counters are preserved. Pre-effect partial failures no longer claim confirmed/uncertain effects, unknown Store results keep planned=1/failed=1 and unknown identity, and native versus aggregate uncertainty are separate. Full serial VS2022 x64 Debug build exit 0, CTest 23/23 (31.20s), all 22 direct executables exit 0; diff and targeted whitespace passed. Qt and `u8path` warnings remain nonfatal. Platform and fixture limitations are recorded in `BootstrapForgeReconciliationAssessment.md`.

Rogue independent verification: E8B2/H/H2 actual shared single-write/explicit-flush helper, preserved native completion and separate transport failure, no retry after partial write, no-result unknown identity/uncertainty and counters, truthful no-effect messages, typed preflight and six phase-bound approvals reviewed. Serial VS2022 x64 Debug build exit 0, CTest 23/23 (31.84s), all 22 direct executables exit 0, diff and targeted whitespace passed. Failing and throwing sync fixtures preserve exact target and recovery pair; no durable delivery promise. E8B2/H/H2 accepted as strictly interactive reviewed one-file creation CLI on supported Windows policy. BF-011E guarded creation and read-only inspection complete within their documented scope; no historical deletion/rollback/resume/cleanup, no legacy Runtime/GUI integration. BF-011F1 next is source-based read-only design assessment for additional resource operation contracts, no mutator or new execution authority. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings and prior intermittent raw-NUL manifest failure unreproduced. No real project target executed.

#### BF-011F1 — resource-operation boundary assessment (documentation only; accepted)

Inspected the legacy `ResourceKind`/`OperationKind`, planner/executor/backend and `Runtime/src/main.cpp`, then compared them with accepted C1/B/C2/C3, D1/D3, E2/E3/E4B/E5/E7 and E8 CLI boundaries and focused tests. Current C2 distinguishes create/update candidates, conflicts, and informational unmanaged extras; an extra or absent manifest declaration is never delete authority. Guarded Store APIs cover existing-file updates and one regular-file create only. Directories can appear as C2 create candidates, but there is no guarded directory-create operation; E2/E3 require existing parents. V1 cannot encode an absent preimage, E4 file records are not directory records, and E4B/E6 provides no historical ownership or cleanup authority. Legacy backend path traversal, truncating writes, recursive directory removal, path-based symbolic links, and plain-text relationship storage remain out of scope and are not called by a new integration.

The assessment proposes F1a pure canonical directory/implicit-parent planning and F1b read-only native absence/parent binding reused from E3. After those non-mutating gates, a D3-based update-only CLI adapter is the smallest likely execution slice because its Infrastructure operation and journal already exist; it must keep creates deferred and extras informational. F1c, a separately reviewed exclusive create of one directory under an existing parent, remains a new mutation gate. `GenerationExecutor` already creates generation-plan directories, but its plan/provenance and cleanup contract are separate from C1/C2/C3 and E5/D3, so it is precedent rather than reconciliation authority. Multi-parent mutation, deletion, rename/move, kind change, symlink/reparse, and relationship operations remain separate gates. No current API is claimed to provide historical delete authority. Source paths, symbol names, existing tests, operation classifications, stop conditions, race and recovery constraints are documented in `BootstrapForgeReconciliationAssessment.md` under BF-011F1.

This is source review and design only: no source/tests changed, no build or tests run, no legacy Runtime or real project target executed. Native maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows remain untested; the known nonfatal Qt/u8path warnings and prior intermittent raw-NUL fixture failure remain recorded. BF-011F1 awaits independent Rogue review; it approves no mutator, CLI/GUI/Runtime integration, or historical recovery.

#### BF-011F1a — pure selected-directory closure plan (accepted)

Added `ExactDirectoryCreationPlanPreparer::Prepare` as a move-only, pure Infrastructure contract separate from E2 file intent. It derives one explicitly selected desired directory and its exact parent-first C1/C2 closure, classifying explicit and required implicit directories, C2-observed existing directories, unobserved candidates, and descendants dependent on the first missing parent. The selected closure depth, including the selected directory, must fit the reviewed scanner depth. Lowered path/component caps apply to the selected closure; deferred C2 rows are checked under C2's own path profile and applied preview/scan bounds. A verified C2 unchanged closure returns `NotRequired` with a distinct no-op value, never a Ready create plan. C2 observations do not establish native absence; there is no IO or execution authority. Other creates, updates, unchanged rows and extras are deferred with exact counts. Domain-separated canonical identity binds raw/C2/root/policy/limit provenance and ordered plan facts. Caller-lowerable bounds: 4,096 path bytes, 255 component bytes, 32,768 preview entries, 256 parents and rows, and 1 MiB each for retained metadata text and canonical encoding. Examined-row metrics count actual visits in the full validation/partition pass; no-op metadata counts only retained no-op text, and no-op plan-row counters remain zero.

The pure tests use C1 validation and C2 building over synthetic snapshot DTOs, with no filesystem IO. They include exact/over-depth cases, selected-only path caps alongside longer deferred rows, actual row-visit accounting, and exact/one-under nested no-op metadata limits. Full serial VS2022 x64 Debug build exited 0, CTest passed 24/24, and all 23 direct test executables exited 0. No real project target was executed. F1a is accepted; F1b native read-only binding, F1c exclusive single-directory creation, update CLI integration, and all destructive/relationship operations remain separately gated. Existing platform and fixture limitations remain documented in `BootstrapForgeReconciliationAssessment.md`.

Rogue independent review: F1 assessment checked against actual legacy planner/executor/backend/Runtime, C2 implicit-directory and candidate/conflict state, E2 existing-parent constraints, GenerationExecutor separate path-based directory handling, and absence of guarded Store integration in Client. Both documentation files pass targeted whitespace and git diff --check exit 0. F1 accepted as documentation-only design, no new mutation authority. F1a next: pure canonical selected-directory plan including explicit required missing ancestors, no native absence or execution. F1b may probe only the first absent component reachable from a verified existing parent; descendants behind an absent parent remain not observable, not verified absent. Separate D3 update-only CLI after F1a/b; new directory mutation separately gated. No build/tests required for this docs-only review; no real project operations.

Rogue independent verification: F1a/H actual selected closure depth including selected component, selected-only path caps, deferred C2 path/scan policy, actual full-partition row visits, exact no-op metadata and nonempty canonical identity/metrics reviewed. Serial VS2022 x64 Debug build exit 0, CTest 24/24 (30.41s), all 23 direct executables exit 0, diff and targeted whitespace passed. F1a/H accepted as pure selected-directory closure planning (including a distinct snapshot no-op), no native observation or execution authority. F1b is a separate read-only gate: fresh C1/C2/plan provenance and native root/existing-parent binding; only the first reachable missing component may receive native absence evidence, dependent descendants are not probed, and all handles are released before return. D3 update-only CLI and F1c single-directory mutation remain separate. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload and non-Windows remain untested; nonfatal Qt/u8path warnings and prior intermittent raw-NUL fixture failure unreproduced. No real project target executed.

#### BF-011F1b — read-only selected-directory native binding (Rogue review complete; Kyle accepted 2026-12-01)

Added `LiveExactDirectoryCreationBindingPreparer::PrepareSelectedDirectory` in `Infrastructure/include/BootstrapForge/Infrastructure/Generation/LiveExactDirectoryCreationBinding.hpp`, implemented privately in `Infrastructure/src/Generation/RecoveryJournalStore.cpp`. It accepts validator-owned C1 evidence, a Ready C2 preview, workspace root, exact selected directory path, and bounded limits. It rebuilds F1a against the reviewed evidence and one fresh full `ScanDetailed`/C2 result under exactly the reviewed scan and preview policies. Raw-manifest hash, root physical/canonical identity, C2 semantic fingerprint/version, policies/limits, F1a identity, selected closure, and deferred scope must match. Caller evidence is revalidated after the scan and private fixture boundaries. A matching `NotRequired` plan returns as a separate no-op after the fresh scan, without native root binding or a native existence/absence claim.

For a Ready plan the implementation reuses E3's private no-follow root and relative-directory opens, native physical IDs/final paths, bounded alias-aware listing, and open-only leaf probe. It binds every existing directory prefix in order to the fresh snapshot's exact spelling, physical ID and same-volume root/parent chain. It enumerates and probes only the first reachable `CreateCandidate`. Two bounded listing passes bracket two exact-name native probes; only native `STATUS_OBJECT_NAME_NOT_FOUND` establishes that name's absence. Any file, directory, reparse point, case/short-name alias, changed listing/parent, or ambiguous native error fails closed. Descendants behind the first missing component are marked `DependentOnUnobservedParent` and are never opened or enumerated. Handles are released before return. The public result is interval evidence, has no execution authority, does not lock the absent name, and makes no freshness claim after return.

Preflight preserves the reviewed scan policy and reserves one fresh scan up to the reviewed per-scan cap, with a caller-operation ceiling of 256 MiB; the earlier reviewed C2 scan is evidence, not IO by this call. Ready plans reserve two listing passes and two name probes. Per-pass limits are 16,384 entries, 64 MiB parsed record spans, and 1,024 query calls; aggregate limits are 32,768 entries, 128 MiB parsed spans, 2,048 calls, and 128 MiB of 64 KiB query-buffer capacity. Scanner/native peak and retained handle bounds, identity text, and diagnostics are also bounded. Parsed spans and buffer capacity are not OS transfer measurements because `GetFileInformationByHandleEx` exposes no returned-byte count; handle figures are source-derived reservations, not runtime telemetry. `IdentityTextBytesRetained` counts exact strings in available public reviewed/observed identity bindings, not allocator capacity or plan text. Observed identity is absent until fresh C2/F1a correspondence succeeds. Fresh-scan root identity match, native root-open attempt, and verified native root binding are separate facts. Diagnostic paths are retained only when they exactly match a safe path in the validated plan; unsafe/unvalidated path text is omitted and counted. The no-op reserves no listing or name probes. Insufficient or one-under request limits fail before the fresh scan or absence probe.

`Tests/src/LiveExactDirectoryCreationBindingTests.cpp` uses unique isolated roots with actual C1/C2 evidence. It covers root/nested parents, multiple missing components with only the first probed, no-op semantics, post-scan file/directory/reparse competitors, a competitor between absence probes, a case-fold alias with an interior-space path, parent replacement, moved C1/C2 evidence, root replacement after scan, unsafe diagnostic path suppression, scope drift before fresh match, typed `bad_alloc`/unexpected exception handling at the final-probe boundary with pin release, exact retained identity accounting, exact and one-under scan/list/probe/query-buffer limits, and no mutation/outside-target traversal. The directory-symlink fixture succeeded on this host. The serial VS2022 x64 Debug build exited 0, CTest passed 25/25, all 24 direct test executables exited 0, and the F1b suite reported 19/19. `git diff --check` and targeted whitespace checks passed. The injected `bad_alloc` exercises the catch boundary, not allocator failure injection. No real project workspace was inspected or mutated at this implementation checkpoint. Independent review was pending then; the later Rogue verification record immediately below supersedes that status. F1c directory mutation, D3 update CLI, destructive/rename/link/relationship scopes, and CLI/GUI/Runtime integration remained separate at that checkpoint. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, actual allocator failure, maximum payload, and non-Windows remain untested; nonfatal Qt/u8path warnings and the earlier intermittent raw-NUL fixture failure remain recorded.

Rogue independent verification: F1b/H actual prepared wide leaf/open-only probe exception boundary, safe validated relative diagnostics, observed identity from fresh typed F1a and exact identity retention, policy reasons and native root observation separation reviewed. Serial VS2022 x64 Debug build exit 0, CTest 25/25 (28.72s), all 24 direct executables exit 0, diff and targeted whitespace passed. F1b/H accepted as read-only directory binding; only first reachable absent name is probed, no dependent probes, no retained handles or execution authority. Actual forced allocation failure remains untested (private hook exceptions exercised). Next separate D3 existing-file update CLI integration, beginning with F2a read-only complete batch review handoff, then F2b explicit interactive execution. F1c directory mutation remains separately gated. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings and prior intermittent raw-NUL fixture failure unreproduced. No real project target executed.

### BF-011F2a — read-only D3 update-batch CLI review (Rogue review complete; Kyle accepted 2026-12-01)

The optional `reconcile-preview --review-updates --json` mode reviews every D2A `UpdateCandidate` existing regular file as one canonical D1 batch. It is mutually exclusive with selected creation review and performs no mutation, journal publication, approval, or metadata-directory initialization. It reuses one owned C1 manifest observation and the ordinary initial C2 plus C3 revalidation, then performs the additional D2A fresh scan. Reports must call these three workspace scan intervals separately; D2A is not folded into C3. The typed handoff includes D1/v1 identities and bounded exact target metadata but no bytes, absolute paths, operation ID, or authority. Creates are deferred; unmanaged extras remain informational. `NotRequired` produces no D1 identity or executable batch. Any incomplete or omitted evidence prevents reviewability.

At this initial F2a checkpoint, the new process and unit coverage awaited independent review. The next possible step was the separately gated F2b interactive, update-only CLI adapter over the accepted public D3 Store operation, with explicit batch/per-file/publication approvals, no implicit journal setup, and no historical rollback or cleanup. Existing E8 creation CLI and legacy Runtime paths remained separate.

Earlier F2a verification: serial VS2022 x64 Debug build exit 0, CTest 25/25 (38.32s), and all 24 direct test executables exited 0 individually. The raw-NUL fixture failed once in that earlier run and passed on focused/full reruns; the cause remained unknown.

F2a-H corrects metric availability and keeps reviewed C2 scope counts distinct from fresh D2A row counts. Fresh counters report only actually visited actions; completion distinguishes a complete partition from an early stop. Exact requested D2A limits and truthful metric availability survive failures. The typed Ready bridge checks D1/v1 target order, row bytes/hashes, workspace/root binding, policies, limits, and verified target counts. The raw-NUL test now emits bounded diagnostic details on failure; 20 consecutive direct runs passed, so the intermittent failure remains unresolved. Final verification after the report/identity corrections: serial Debug build 0, CTest 25/25 (38.14s), all 24 direct test executables 0. No validator behavior changed. At the F2a-H checkpoint, independent Rogue review was pending; the later F2a verification note below supersedes that status. F2b remained a separate execution gate.

F2a-H2 aligns the typed target-order check with D1 and v1 codec ASCII-folded order plus exact-spelling tie-break, while preserving exact record correspondence and folded-duplicate rejection. The D1 identity format is unchanged. Root and nested mixed-case typed and compiled CLI process fixtures pass; the CLI reports a reviewable batch in canonical order and leaves the workspace unchanged. Verification: serial Debug build 0, targeted process test 1/1, CTest 25/25 (38.79s), all 24 direct test executables 0. At this F2a-H2 checkpoint, independent Rogue review was pending and F2b had not yet been implemented; the later verification and F2b sections below supersede those statuses.

Verification note: the first final CTest rerun had one intermittent failure in the existing `DesiredManifestValidationTests` raw-NUL file-adapter case (`Incomplete`, full expected byte count read, expected `InvalidJson` diagnostic absent). The focused executable then passed, and a complete CTest rerun passed 25/25 (38.32s); all 24 direct test executables also passed individually. The intermittent cause remains unresolved; no validator changes were made for this CLI task.

Rogue independent verification: F2a/H/H2 shared canonical ASCII-folded ordering across D1/v1/CLI, exact record/target correspondence, reviewed/fresh scope and actual metrics reviewed. The previously failing independent mixed-case a.txt/B.txt process now exits 0, Ready and reviewable, canonical order a.txt,B.txt, two verified targets, exact stdout 17784/reported17784 bytes, original files unchanged and metadata absent. Serial VS2022 x64 Debug build exit 0, CTest 25/25 (37.54s), all 24 direct executables exit 0, diff and targeted whitespace passed. F2a/H/H2 accepted as read-only all-update batch review handoff. F2b strictly interactive D3 adapter next; no reusable authority, no historical cleanup/rollback/resume or other resource mutation. Raw-NUL intermittent remains unresolved after 20 Codex focused passes and independent passing suites; no validator behavior change. Maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, actual allocator failure, maximum payload and non-Windows untested; nonfatal Qt/u8path warnings. No real project target executed.

#### BF-011F2b — strictly interactive D3 update-only CLI (Rogue review complete; Kyle accepted 2026-12-01)

Added `reconcile-update` as one JSON-only public CLI operation over `RecoveryJournalStore::ExecuteExistingFileReconciliationWithJournal`. Its strict allowlist requires absolute workspace and manifest paths, an exact safe `.bfjournal` leaf, and nonempty expected raw-manifest, C2 semantic, and D1 batch BLAKE3 values. It applies all reviewed existing regular-file update candidates in canonical D1 order. Creation candidates remain deferred, unmanaged extras remain informational, and no metadata/journal directory is initialized. Generic generation, preview, creation, operation-ID, automation, alternate-journal-directory, and output-limit switches are rejected.

Before Store invocation, the CLI obtains one owned C1 manifest observation, rebuilds the complete C2/C3 preview and D2A batch review, compares typed identities, and requires the full bounded update-review projection. That preflight has three workspace scan intervals; the D3 Store performs its own live binding and post-approval rescan under unchanged reviewed limits. Separate scan telemetry is preserved. The CLI does not use Runtime or the legacy execution backend. It snapshots the selected typed review for synchronous batch, each ordered target, and publication approvals; approval views are checked against C2 root/parent identities, D1/v1 records, journal and policy metadata. Batch prompts disclose applied policy and resource caps plus all target byte lengths and hashes, without absolute paths or raw snapshots. Prompt write/flush must succeed before consuming one answer. Reentry, default approval, retry, historical resume and cleanup are not introduced.

The result projection keeps historical journal/step effects distinct from final verification, includes bounded actual versus reserved operation accounting, and maps confirmed versus possible workspace changes separately. Exit 0 requires native D3 completion, every callback, and exact returned journal and target identity correspondence. Report transport is one write plus one flush; transport failure returns exit 8 and never appends another document. The accepted v1 journal remains retained, records default-stream bytes only, and does not promise ACL/owner/timestamp/attribute/ADS preservation, multi-file atomicity, or directory-entry power-loss durability.

Isolated tests cover successful mixed-case two-file update with embedded NUL, exact v1 inspection, deferred create and extra preservation, batch/per-file/publication denials, prompt-output failure without input consumption, final stdout flush failure without retry, each stale typed identity, raw-manifest/workspace drift, journal collision, missing journal directory, approval-interval scope drift, noninteractive piped-yes refusal before IO, and strict option isolation. No real project targets were executed. Rogue independently reviewed this implementation on 2026-12-01, and Kyle accepted it under his standing acceptance instruction. Platform/test gaps remain maximum path/UNC/DOS 8.3, case-sensitive directories, deterministic access denial, forced allocation, maximum payload, and non-Windows. The existing raw-NUL manifest intermittent remains unexplained; no validator behavior was changed.

Verification for this implementation: full serial VS2022 x64 Debug build exit 0; CTest 25/25; all 24 direct test executables exited 0; the CLI JSON process suite passed; `git diff --check` exited 0 and targeted trailing-whitespace checks found none. Rogue independently reviewed this implementation on 2026-12-01; Kyle accepted it under his standing acceptance instruction.

F2b-H corrects the approval/report boundary without changing the public D3 operation: native callback invocations, CLI bridge invocations, and affirmative grants are separate; phase ordering is explicit; and immutable target/parent/hash evidence is prepared once before Store invocation. The no-update case is a non-executable `not_required` result. The successful report retains actual preflight observations, journal error, and step counts. The fixed-buffer fallback emits valid bounded JSON with exact byte accounting, preserves known native history and uncertainty, uses null for unknown native counts, and conservatively reports possible mutation when the Store result is unavailable. A failed write/flush is never retried with a second document. Rogue independently reviewed F2b-H on 2026-12-01; Kyle accepted it under his standing acceptance instruction.

F2b-H verification: serial VS2022 x64 Debug build exit 0, CTest 25/25 (39.61s), all 24 direct test executables exit 0, and focused CLI tests cover fallback JSON parse/length and count consistency plus a single failed-flush attempt. EOF, malformed, and overlong approval input deny before update effects. Nonfatal Qt/u8path warnings and the unresolved prior raw-NUL intermittent remain unchanged; no real project target was executed.

Rogue follow-up (2026-12-01): The approval session gate in CLI/src/main.cpp now requires both stdin and stderr to be a console/TTY, preserving redirected JSON stdout while refusing approvals when prompts are redirected. The prompt path was checked to write and flush stderr before reading input, and reconcile-update rejects a noninteractive session before manifest/workspace IO. BootstrapForgeCLI Debug build exited 0; focused CTest entries BootstrapForge.CLITests and BootstrapForge.CLIJsonProcessTests passed 2/2 (34.42s). The initial process coverage verifies piped stdin refusal; a Windows interactive process test below now covers both successful console approval and console stdin with redirected stderr. Kyle authorized this direct correction; Kyle accepted BF-011F2b-H on 2026-12-01 under his standing acceptance instruction; the later Windows process coverage closes the console-handle gap. No real project target was executed.

#### BF-011F1c — one selected directory leaf creation (Rogue-implemented; Kyle accepted 2026-12-01)

Added `ExactDirectoryCreationExecutor::CreateSelectedDirectory` and its public contract in `Infrastructure/include/BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationExecution.hpp`. F1c accepts exactly one selected directory leaf only when its complete parent chain is already observed and natively pinned as existing directories. It collects one synchronous approval bound to the exact F1a plan, fresh F1b observed identity, selected path, parent identity, final absent-name observation, scope, and limits. After approval it revalidates caller-owned evidence, performs a new bounded full physical scan and C2 preview under the reviewed policies, compares plan and deferred scope, then rechecks the pinned parent chain, an alias-aware bounded listing, and one no-follow exact-name probe.

Creation is relative to the pinned parent through native `FILE_CREATE` with directory/no-reparse semantics. It cannot replace a file or directory and never creates implicit parents. The returned handle is checked for directory kind, same-volume identity, and the exact expected final path below the workspace root. A verified pre-existing directory returns a fresh-binding `NotRequired` result without requiring approval. F1c writes no operation or recovery record and performs no cleanup; a created-but-unverified directory is reported as a residual requiring explicit manual handling. All post-approval scan, listing, probe, and combined handle budgets are bounded and checked before the relevant work.

Full serial VS2022 x64 Debug build exited 0; CTest passed 25/25 (39.22s), and the focused executable passed 30/30 cases with its focused CTest entry passing 1/1. Qt deployment emitted the nonfatal warning that VCINSTALLDIR was not set. Coverage includes creation with no journal, decline, file/directory competitors during approval, workspace-scope drift, moved caller evidence, scan and combined handle-budget preflight, implicit-parent refusal, and both approved and approval-free no-op behavior. The overall suite passed, but verification was limited to Windows Debug; non-Windows, maximum path/UNC/DOS 8.3, deterministic access-denial and true allocator-failure cases remain untested. No real project workspace was inspected or modified. Rogue implemented and reviewed this gate; Kyle accepted it on 2026-12-01 under his standing acceptance instruction. The later F1d implementation and verification checkpoint below supersedes this proposal status.


#### BF-011F1d — explicit parent-first directory batch (Rogue-implemented; Kyle accepted 2026-12-01)

Added ExactDirectoryCreationBatchExecutor::CreateSelectedDirectories in Infrastructure/include/BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationBatchExecution.hpp, backed by the existing F1a/F1b/F1c gates. The caller supplies every selected directory explicitly; any missing ancestor must also be selected. Targets are presented together in parent-first order for one synchronous approval before the first create. Existing-directory selections are freshly checked as no-ops and need no approval. The default batch cap is 16 selected paths, with a hard cap of 32 and a checked aggregate scan-byte budget.

After approval, each leaf is created through F1c's exact native create and parent binding. Before each later operation, F1d rebuilds C2 and requires the reviewed workspace evidence and exclusions to match everywhere except the previously created selected directories, whose physical IDs must still match. F1c then rebinds the next target to that current evidence. If a later step fails, the result reports Partial, records verified effects, and identifies unattempted paths; created directories are retained. No recovery record, rollback, recursive parent creation, or automatic cleanup is added.

The focused executable passed 36/36 cases, its focused CTest entry passed 1/1, and full CTest passed 25/25 (36.82s) after a full serial VS2022 x64 Debug build exited 0. Batch coverage checks whole-set approval before effects, parent-first ordering, explicit-parent enforcement, decline, no-op handling, aggregate scan-budget preflight, and rejection of unapproved workspace drift. Qt deployment emitted the nonfatal VCINSTALLDIR is not set warning. Verification was Windows Debug; non-Windows and deterministic mid-batch external-race injection remain untested. No real project workspace was inspected or modified. F1d's implementation and verification are recorded; Kyle accepted F1d on 2026-12-01 under his standing acceptance instruction.

BF-011F2b Rogue independent review (2026-12-01): reviewed the strict parser and identity preflight, C1/C2/D1 typed handoff, immutable target and parent evidence cache, ordered batch/file/publication callbacks, exact returned identity checks, and bounded single-write result/fallback paths. `main.cpp` requires both stdin and stderr to be terminals, so redirected approvals are refused before manifest/workspace IO; each prompt is flushed before reading input. Focused CTest reruns passed `BootstrapForge.CLITests`, `BootstrapForge.CLIJsonProcessTests`, and `BootstrapForge.JournaledReconciliationExecutionTests` (3/3 total; CLI pair 31.07s, D3 Store suite 0.68s). The process suite verifies piped affirmative input is rejected before either path is opened and cross-command/duplicate options are rejected without path disclosure or mutation. No implementation change was needed and no real project workspace was touched. Windows-only `BootstrapForge.CLIInteractiveUpdateProcessTests` now runs the actual CLI with real console handles. It approves a two-file update through batch, per-file, and journal-publication prompts while JSON stdout is redirected, then confirms console stdin with redirected stderr is refused before manifest/workspace IO (exit 5, zero manifest observations/scans, and no paths created). The focused Release test passed three consecutive runs. Kyle accepted BF-011F2b on 2026-12-01 under his standing acceptance instruction; the original process-coverage gap is closed by this follow-up test.

## Desktop Client integration — read-only reconciliation update preview (2026-12-01)

Added a Project menu action, `Review Reconciliation Updates...`. It lets the user select a JSON manifest, then asynchronously starts the colocated `BootstrapForgeCLI` with `reconcile-preview --review-updates --json`, using the currently open workspace. The bounded JSON report and CLI diagnostics are displayed in the existing Output dock. The action is available only with a project open, and stays disabled while its preview process runs. The Client build now depends on `BootstrapForgeCLI`, so the read-only CLI is built and deployed alongside the desktop executable.

This slice exposes only the accepted F2a read-only review. It does not invoke `reconcile-update`, collect mutation approvals, or alter workspace files. The `BootstrapForge.Client` Debug target built successfully (16.84s); the existing `BootstrapForge.CLIJsonProcessTests` passed 1/1 (11.56s). The built CLI was present beside the Client in both build output and the deployed `bin\\Debug` directory. Qt deployment reported the existing nonfatal `VCINSTALLDIR` warning; CMake also reported its existing BLAKE3 deprecation warning and absent optional `WrapVulkanHeaders`. No real project workspace was opened or modified. Manual GUI verification on 2026-12-01: launched the deployed Client, opened `Workspace\\Current`, confirmed `Project > Review Reconciliation Updates...` was enabled, selected the existing empty `Workspace\\Desired\\bootstrapforge.json`, and confirmed the Output dock showed `operation=reconcile-preview`, `status=success`, `exitCode=0`, `workspaceChanged=false`, `approvalRequired=false`, `preview status=ready`, `output.truncated=false`, `updateBatchReview.status=not_required`, and zero planned operations. This no-op preview used the existing fixture, not a real project target; no workspace files were changed.

Kyle accepted this read-only Client integration on 2026-12-01 under his standing acceptance instruction.
  
## BF-011 real-project baseline preview (2026-12-01)

Read-only `reconcile-preview --review-updates --json` ran against `C:\EndlessProjects\EndlessEngine` using the existing empty `Workspace\\Desired\\bootstrapforge.json`. The CLI returned success (exit 0), with `workspaceChanged=false` and `approvalRequired=false`. The initial scan visited 474 entries and read 387 files (12,222,066 bytes); the preview observed 472 resources and two scope exclusions. D2A revalidation matched, output was complete and not truncated (278,691 serialized bytes), and no operations were planned. The update batch reported `not_required` because the manifest declares no desired resources. This validates a read-only scan of a real project baseline; it does not validate update candidates. The same preview was also run from the Client's Project menu with EndlessEngine open; the Output dock showed the successful, complete report with 472 observed resources and no truncation. No project files changed.

## BF-011 real-project update-candidate preview (2026-12-01)

A temporary version-1 manifest outside the repository declared one file resource, `/README.md`, with the current EndlessEngine README plus one extra trailing newline. `BootstrapForgeCLI reconcile-preview --review-updates --json` ran against the real EndlessEngine workspace and exited 0. The complete preview was ready and not truncated, with 472 observed resources. Update review was ready and reviewable: one changed target (`README.md`), zero no-op targets, and zero diagnostics. `workspaceChanged=false` and `approvalRequired=false`; the README SHA-256 matched before and after. The temporary manifest and its CLI output were removed. This validates a real-project update candidate and review result; it does not execute `reconcile-update` or modify project files.



## Desktop Client integration — approval-backed reconciliation updates (GUI click-through verified 2026-12-01)

Added Apply Reviewed Reconciliation Updates to the Project menu. It becomes available only after a complete, non-truncated F2a review returns every ordered target with valid raw-manifest, C2, and D1 identities for the currently open workspace. Any project switch or editor save clears that review. An unsaved editor document blocks application.

The Client now links BootstrapForge.CLI.Core and runs the strict reconcile-update command in a worker thread with the reviewed identities and a unique safe .bfjournal leaf. Each bounded CLI batch, per-file, and journal-publication prompt is presented in a default-deny dialog. The existing CLI preflight, identity checks, approval ordering, journaled Store, and result projection remain authoritative. The UI blocks project/editor/build/Git/test actions and close while the update is running. It requires an existing .bootstrapforge/journals directory and does not create it. Completion refreshes the project tree and reloads open unmodified editor files.

An isolated BootstrapForge.CLITests runner bridge test verifies batch denial produces no file or journal changes, and a complete approval sequence updates two fixture files and retains the journal. The full Release target set builds, the focused callback-move suite passes, and full Release CTest passes 25/25. The earlier callback-move failure came from the test helper returning a request that borrowed a temporary limits object; five affected cases now keep named limits alive for the synchronous call. No production behavior changed for that fixture correction. git diff --check passes; Git reports only existing LF-to-CRLF conversion warnings.

No real project target was updated; the prior temporary README trailing-newline candidate was not applied. The Release GUI click-through ran against a disposable two-file fixture and exposed one readiness-field mismatch: the client read the nonexistent `reconciliationPreview.status`; it now reads `reconciliationPreview.reviewedPreview.status`, matching the CLI report. A complete fresh review enabled Apply. Denying the batch returned `approval_denied` (exit 6), left both files unchanged, and created no journal. Approving the batch, both per-file stages, and journal publication returned success (exit 0, `workspaceChanged=true`), updated both fixture files to the desired bytes, retained one `.bfjournal`, refreshed both open editor tabs to the new contents, and displayed the journal-retained completion status. After the follow-up Windows console process test was added, full Release CTest passed 26/26; the focused console test passed three consecutive runs. The temporary fixture was removed. The Debug Client on EndlessEngine was left untouched.


## BF-011 desktop integration — real-project read-only candidate review (2026-12-01)

A separate Release Client opened `C:\EndlessProjects\EndlessEngine` and reviewed a temporary version-1 manifest proposing one extra trailing newline in `README.md`. `Project > Review Reconciliation Updates...` returned success; the Output dock showed a live match, complete untruncated output, and one ready, reviewable update target. The Apply action was available, but was not invoked. The existing `.bootstrapforge/journals` directory was absent; no metadata directory or journal was created. README SHA-256 matched before and after. The temporary manifest was removed and the separate Client was closed. This verifies read-only desktop review against a real project; no real project target was updated.


## BF-011 real-project guarded update pilot — complete (2026-12-01)

Status: accepted. A fresh Release Client review of a temporary one-target manifest against `C:\EndlessProjects\EndlessEngine` was ready, live-matched, complete, and untruncated. The guarded GUI flow approved the batch, exact `README.md` update, and journal publication; `reconcile-update` returned success (exit 0), planned/completed 1/1, and confirmed target verification. The README grew from 1,276 to 1,277 bytes and exactly matched the manifest's desired bytes (original bytes plus one LF). A 2,818-byte, content-verified `.bfjournal` was published and retained at `.bootstrapforge\journals`. That required directory was created before the fresh review because it did not exist; automatic directory creation remains disabled. The temporary manifest and the separate Release Client were removed/closed. No editor tab was open in this pilot; the disposable fixture already verified editor refresh. Full Release CTest passed 26/26 before the pilot; no source or test files changed during it.

This was a guarded integration probe, not a purposeful EndlessEngine change. Next checkpoint: select a meaningful real-project target and proposed change, then review it through the same guarded flow.

## BF-011 real-project README capability correction — complete (2026-12-01)

The purposeful target-selection checkpoint chose one factual documentation correction. EndlessEngine's README said that physical solvers had not been implemented, while its architecture and implementation roadmap describe selected tested gravity, orbital, rotational, irradiation/eclipse, and thermal models. The README now summarizes those implemented areas, states their model-specific limits, and links to the current architecture and implementation roadmap. No Engine source or test file changed.

A fresh Release CLI `reconcile-preview --review-updates --json` against `C:\\EndlessProjects\\EndlessEngine` was successful and complete: the initial scan visited 476 entries, excluded 4, read 387 files / 12,222,067 bytes, and C2 observed 472 resources. D2A found one update candidate (`README.md`); 471 extras remained informational and no creates were proposed. The interactive D3 `reconcile-update` then received one affirmative batch grant, one exact-file grant, and one journal-publication grant. It exited 0 with 1/1 planned/completed, confirmed workspace change, exact returned identity matches, all callbacks once, and successful final target verification. No uncertainty or residual artifact was reported.

The README changed from 1,277 to 1,712 bytes and matches the reviewed manifest byte for byte. SHA-256 changed from `ED109B3B137B805E666D5016D97A2629FF49535987F53C3C4A39BB802722148A` to `260AACE8CE64477997763F09C713BB6A6A8A0A28018F925C430D24A8B94A81F7`. The v1 journal `bf-readme-capabilities-1125014436924d2b94ac11e1bd6d109b.bfjournal` is retained at `.bootstrapforge\\journals` (3,254 bytes); the CLI reported content verification and final verification success, and read-only journal inspection returned complete for its single 1,712-byte entry. The temporary manifest and reports were removed. EndlessEngine has no Git metadata, so exact byte comparison and hashes were used for target verification.

Raw-NUL follow-up: the focused desired-manifest validation executable passed 25 consecutive Debug runs and 25 consecutive Release runs (50/50). The intermittent report did not recur; no validator behavior was changed, and the original cause remains unproven.

The previously pending meaningful-target checkpoint is complete. No additional real-project change is queued; future integration should start from a concrete project need.

## BootstrapForge root README and self-hosting scope gap (2026-12-01)

The root `README.md` was only two bytes (`HI`). It now gives a project overview, describes CLI and desktop capabilities, lists the Windows build requirements and Debug/Release preset commands, shows a minimal v1 manifest and read-only preview, and explains update approvals, retained journals, and recovery limits.

A self-workspace `reconcile-preview --review-updates` could not complete its initial scan: it returned partial completion with `file_limit_exceeded` at `.vs/BootstrapForge/v17/Browse.VC.db`. This file is under a `.gitignore`-excluded `.vs/` tree, but the physical scanner does not use `.gitignore`. No workspace file changed during that attempt.

To make this single-file documentation change without treating the incomplete scan as a usable review, the legacy journal-backed `apply` path was used. Its read-only preview resolved exactly one replacement against the existing `README.md` bytes (`HI`), and the interactive apply received the separate batch, file, and journal-publication approvals. It exited 0 with 1/1 targets complete, a published and verified journal, no uncertainty, and no residual artifact.

The resulting `README.md` is 3,286 bytes and its BLAKE3 (`cb8b470ecbf11ea8432eb90d2e2d698c75bc6643aca0c5a1a0a84cafd0eba1b1`) matches the reviewed proposal. The retained journal is `.bootstrapforge/journals/bootstrapforge-root-readme-20261201.bfjournal`; read-only inspection completed with one entry and 3,286 observed target bytes. No build or test suite was run.

## BF-011 self-hosted exact scan scopes — complete (2026-12-01)

Added repeatable `--exclude-scope <exact-relative-path>` to ordinary read-only `reconcile-preview`. The bounded scope list is validated as canonical, distinct, and non-overlapping; reserved BootstrapForge metadata paths are rejected. The scanner records each configured root as exclusion evidence, leaves descendants beneath it unknown, and marks the scan incomplete when a configured path is not found. C3 carries the same scope into live revalidation and rejects scope drift. Selected creation review, update review, and guarded mutation retain the default full-scan policy.

Verification: targeted VS2022 x64 Debug build exited 0; focused CTest passed 4/4 (physical snapshot, reconciliation preview, live preview, and CLI). A real read-only self-scan of `C:\EndlessProjects\BootstrapForge` with `.vs`, `out`, and `bin` excluded completed with C2 ready and C3 match; output was not truncated and `workspaceChanged=false`. The root README and implementation assessment now describe the option and its unknown-state limits. No reconciliation target was mutated by the self-scan.

## Desktop Client integration — scoped read-only reconciliation preview (GUI verified 2026-12-01)

Added `Project > Preview Reconciliation (Read-only)...` as an ordinary C2/C3 preview separate from `Review Reconciliation Updates...`. After the user selects a manifest, the preview offers an optional multiline list of exact workspace-relative paths, one per line. Leaving the list blank uses the full workspace scan. Each selected path is passed as its own `--exclude-scope` argument; the output report names the scan scope and includes the CLI JSON with configured paths, exclusion evidence, and live-revalidation status. The existing update-review action still uses `--review-updates` and remains full-scan only; the ordinary preview cannot enable the guarded Apply action.

Verification: `BootstrapForge.Client`, `BootstrapForgeCLI`, and `BootstrapForge.CLITests` built in VS2022 x64 Debug. `BootstrapForge.CLITests` passed; `BootstrapForge.CLIJsonProcessTests` passed after its oversized-parent assertion was corrected to permit a partially returned bounded array while requiring exact source/returned/omitted accounting, at least one omission, and a non-reviewable result. The focused explicit-scope CTest set passed 4/4 at the CLI implementation checkpoint. Qt deployment emitted the existing nonfatal `VCINSTALLDIR` warning. GUI click-through on a disposable workspace is complete. Blank scope returned exit 0 with a complete full-workspace scan, C2 ready, C3 match, no configured exclusions, untruncated reviewable output, and `workspaceChanged=false`. Exact scope `Generated` returned exit 0 with the explicit-scope policy, matching scope evidence, C2 ready, C3 match, and `workspaceChanged=false`. Missing scope `Generatedo` returned exit 8 with `scope_exclusion_not_found`, an incomplete initial scan and C2, C3 not run, and no workspace change. The temporary workspace, test Client, and its recent-project entry were removed. Full VS2022 x64 Debug CTest passed 26/26 after the test-only `BootstrapForge.CLIInteractiveProcessTests` target omitted from the earlier focused build was built. No real project target changed.

Real-project GUI verification (2026-12-02): the Debug Client opened `C:\EndlessProjects\BootstrapForge` and previewed a temporary manifest derived from its current root README, with exact scopes `.vs`, `out`, and `bin`. The Output dock returned success, a complete explicit-scope scan, C2 ready, C3 match, 484 preview entries, untruncated reviewable output, and `workspaceChanged=false`. The temporary manifest was outside the repository; the Client was closed and its recent-project order restored. No target file changed.

Next: begin Task 108 implementation in EndlessEngine by decomposing the first unexecuted 38-unit receiver-strip sample.

## EndlessEngine Task 108 plan handoff (2026-12-02)

**Current task:** Task 108 — bounded Newtonian receiver-strip completion. The plan is recorded in EndlessEngine’s `docs/architecture/ImplementationRoadmap.md`; implementation is still pending.

The upstream evidence is `docs/architecture/AlgebraicContourEventScheduling.md`: the 8,000-second receiver still stops during strip/cap integration on patch `(2,7)`. After 23 patches it charged 4,191,189 receiver work units; the next longitude sample required 38 with 32 remaining and was rejected before execution. That sample has no quadrature estimate, and no partial receiver report is accepted. Qualification of all 32 patches and 18 canonical owner totals is incomplete; temporal optical exposure and atomic eclipse scheduling remain withheld.

The task plan requires decomposing that reservation and reducing work within the existing ceilings, preserving production tolerances, complete contact/horizon roots, foreground order, no-partial-result behavior, and World immutability. Acceptance requires the independent emitting-surface comparison for unoccluded, received, and blocked power, followed by independent qualification of all patch results and owner totals. Temporal work and atomic scheduling remain separately gated.

For the single-file roadmap edit, BootstrapForge’s read-only update review completed the full scan and returned C2 and D2A `ready`: 477 physical entries visited, 472 preview entries fully classified, one update candidate (`docs/architecture/ImplementationRoadmap.md`), two unchanged, 469 informational unmanaged extras, zero conflicts, and zero omitted entries. The reviewed identities were raw manifest `aefc451c974bfd210276d7938e3d1b387e60434b26b8948bf229cb96f066741c`, C2 `b36206a04a8e1f42558792201e332635b0d4eb0551efc47c9a0c2599caf427a6`, and D1 `6a6116ef2ec41e6b57d39eff3afc797cb9f4f9aca53d24d923a066558b41a6e9`. The reviewed target content BLAKE3 is `d9ce1faf4af957d0758df9bbd7246434dd8676b065521e4178310d08ba5fca2c`.

`reconcile-update` could not proceed because the remote terminal session did not expose a real interactive console. It refused before manifest or workspace reads and made no change. Under the standing authorization for direct project updates, the exact reviewed UTF-8 bytes were applied with an atomic replacement. CLI `stat --hash` confirmed 77,221 bytes, UTF-8 with no BOM, and the reviewed target BLAKE3. The original target is retained as a rollback copy in the device temp directory. The guarded CLI journal path was unavailable, so no `.bfjournal` was published. No EndlessEngine source changed, and no tests were run for this documentation-only handoff.


## AI workflow integration — agent review contract smoke test (2026-12-02)

The Windows Debug CLI now has a registered CTest `BootstrapForge.AgentWorkflowSmoke` (`Tests/scripts/AgentWorkflowSmoke.cmake`). The test uses a disposable workspace and real CLI processes to discover an exact text anchor, read and stat its original bytes with matching BLAKE3 identities, create an external targeted command file with a source fingerprint precondition, and obtain two identical compact format-3 plan fingerprints. It checks zero completed operations during review, required approval, unchanged source SHA-256 and no journal artifacts. A redirected affirmative input cannot authorize journal-backed `apply` (exit 5), and a simulated external source change blocks the old proposal with `SOURCE_FINGERPRINT_MISMATCH` without further changes. The test adapts the exact read assertion to actual LF/CRLF fixture bytes. Debug reconfiguration succeeded; registered focused CTest passed 1/1 in 0.12 seconds. Production code and approval policy were not changed; this checkpoint does not qualify an approved agent mutation or the full build/test/Git workflow.

Next: define an explicit owner-facing handoff for a reviewed agent proposal (exact workspace, source and plan fingerprints, proposal bytes, requested journal path, and per-file changes). Use the existing interactive approval boundary, not piped input or automatic affirmative responses. Demonstrate one complete owner-approved targeted edit in a disposable project, verify resulting bytes and journal, then qualify the full build/test workflow before using BootstrapForge for routine EndlessEngine work.


## AI workflow integration - owner approval handoff pilot (2026-12-02)

Added docs/AgentWorkflow.md, specifying the review artifact contract, owner-local interactive apply, independent journal and byte verification, and separate build/test results. This is a documented handoff, not an approval broker. Staged a disposable C++ project at C:\Users\asuna\AppData\Local\Temp\BootstrapForge-AgentHandoff-29cf0df75b6b, with an intentionally failing Add implementation and a compile-time assertion. Initial VS2022 x64 Debug configure succeeded and build failed as expected with C2607 (static assertion). A source-fingerprint-bound targeted replacement of return a - b; with return a + b; was reviewed through actual CLI full and compact dry-run. Both returned success and matching format-3 plan fingerprint 7191749d23b7f510eccf632fce05381398e911e702c1042f35c6df11943e980d. The external proposal and both JSON reviews plus handoff.json are retained. The reviewed source BLAKE3 is 1ff7b9526dcd6c0676c11c24fa9a416306459f5c0607aa8b0915962bcba57e6e; proposed is 68205afb2b62f7c7acaeda7f0d9c7dd38699959410296fe7197ccbf09ab98cc8. No real project source changed. Awaiting genuine owner terminal approval before apply, journal inspection, post-edit build and test. No automated approval or guard changes were introduced.


Owner approval launcher checkpoint (2026-12-02): the disposable handoff now contains ReviewAndApply.cmd, which displays the reviewed proposal, requires an explicit owner choice before invoking the CLI in a local console, preserves independent CLI prompts and captures JSON stdout. The launcher is pilot-specific, rejects existing results/journals and unsupported arguments; read-only mode independently returned the reviewed plan fingerprint, with no source or journal changes. Full existing Windows Debug CTest passed 27/27 in 42.25 seconds (no fresh compilation). No production code changed. Interactive apply and post-edit verification remain pending owner action.


## Agent workflow integration - production delegation phase A (2026-12-02)

The previous delegated disposable pilot completed through the existing native-console test harness with synthetic test approvals authorized by the owner: exact reviewed edit applied, journal published and independently inspected, target BLAKE3 matched, previously failing build succeeded and CTest passed 1/1. The successful apply diagnostic severity was corrected from error to note; targeted build and 3/3 focused CTests passed. No production delegation authority was introduced in that pilot.

Phase A implemented the pure CLI::ParseDelegatedEditReview and CompareDelegatedEditReviews APIs in CLI/include/BootstrapForge/CLI/DelegatedEditReview.hpp and CLI/src/DelegatedEditReview.cpp, with CLI Core build registration and actual compact dry-run regression coverage in Tests/src/CLITests.cpp. The bounded parser accepts only successful schema-1/format-3 compact review evidence for 1-32 changed existing targeted edits, verifies internally consistent before/after BLAKE3 and ordered identities, rejects duplicate keys, excessive nesting, unsupported operations, malformed or duplicate paths, malformed hashes and oversized input. No files are read or written by the API; matching evidence does not grant authority. Debug CLI and CLI test targets built; focused CLITests and AgentWorkflowSmoke passed 2/2 in 19.81 seconds. Existing u8path/CMake warnings remain; no fresh full regression or Release build was run. No real project source was mutated through the API.

Next: typed authority provider with exact workspace, proposal/plan, ordered target and journal binding; explicit expiry/replay denial and owner-controlled authorization. The review parser is not an approval provider, does not authenticate the source or verify filesystem containment, and cannot prove source-precondition presence from compact JSON. Existing interactive CLI approval behavior is unchanged.


## Agent workflow integration - production delegation phase B (2026-12-02)

Implemented CLI/include/BootstrapForge/CLI/DelegatedEditAuthority.hpp and CLI/src/DelegatedEditAuthority.cpp, registered in CLI Core, and a dedicated Tests/src/DelegatedEditAuthorityTests.cpp CTest target. A trusted in-process owner callback grants a single bounded scope matching exact workspace, proposal, reviewed plan, ordered targets and journal destination identities. Positive monotonic lifetime capped at five minutes; missing, expired, revoked, denied, mismatched and replayed grants fail closed. Invalid or mismatched consumption burns the live grant; concurrent consumption produces one authorization only. Direct authority test passed; Debug CLI, CLI tests and authority tests built; focused CTest 3/3 passed in 19.74 seconds. Targeted tracked CMake diff check passed; known configure warnings remain. No actual source mutation was authorized by this new component. Full regression and Release verification not performed. Next phase C: obtain the trusted native physical identity evidence from pinned workspace/journal handles, connect the typed scope and trusted host approval to native guarded execution without changing ordinary CLI behavior, and test stale bindings, failures and exact postconditions. This object alone is not production remote authorization or authentication, and consumption is not durable across process restart.


## Agent workflow integration - production delegation phase C1 (2026-12-02)

Implemented optional native pinned evidence gate in Infrastructure/include/BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp and Infrastructure/src/Generation/RecoveryJournalStore.cpp. It derives workspace and journal directory digests from live handles, passes exact ordered before/after snapshots after source validation, requires changed targets only, denies refusal/exception before ordinary approvals, and revalidates sources. The gated publication path compares retained directory chains before and after journal publication and preserves all three independent approval callbacks. Added a read-pass reservation for the extra validation. Tests/src/RecoveryJournalExecutionTests.cpp exercises stable identity evidence, refusal, exception, no-op rejection, ordinary batch denial, exact successful edits and retained journal inspection. Initial success fixture failed because unrestricted initial handles did not retain ancestor chains; restrictive initial pinning corrected this. Native suite passed seven scenarios; final focused Debug CTest 4/4 passed in 20.15 seconds (RecoveryJournalExecutionTests, CLITests, AgentWorkflowSmoke, DelegatedEditAuthorityTests). No fresh full regression or Release build. Existing CLI ordinary approval path remains unchanged. No real project mutation was performed through the new gate. C2 remains: trusted proposal/plan derivation and authority consumption integration, followed by production qualification. No remote approval transport or authenticated broker exists yet.


## Agent workflow integration - production delegation phase C2 (2026-12-02)

Added CLI/include/BootstrapForge/CLI/DelegatedEditExecution.hpp and ExecuteDelegatedEdit in CLI/src/CliApplication.cpp, with integrated fixture in Tests/src/CLITests.cpp. The trusted in-process API copies proposal bytes, checks raw digest, reparses and replans using existing CLI semantics, requires explicit source preconditions, derives the actual format-3 plan and target fingerprints, matches expected review, then issues and consumes the typed grant only within the live native evidence gate after a trusted host callback. Ordered batch, file and publication checks are bound to that consumed scope; native store performs all journal and target writes. The fixture proves missing approver, changed proposal/plan/target, refusal, revocation, stale source, exact BOM/CRLF and LF two-file success with independent retained journal inspection, and consumed-authority replay refusal. Initial fixture assumed declaration ordering; corrected assertions to use the actual reviewed ordering. Final focused CTest passed 4/4 in 20.11 seconds (RecoveryJournalExecutionTests, CLITests, AgentWorkflowSmoke, DelegatedEditAuthorityTests); Debug CLI and relevant tests rebuilt. No full suite or Release build in this session. No production workspace was mutated via the new API. Existing interactive CLI remains unchanged. Phase D remains: adversarial review, full regression and authenticated owner-controlled host/transport qualification; the API is not itself remote authentication or persistent replay protection.


## Agent workflow integration - production qualification D1 (2026-12-02)

Expanded the integrated delegated edit regression in Tests/src/CLITests.cpp: mandatory source precondition, oversized proposal, external journal directory, invalid journal leaf, throwing trusted approval callback, and occupied journal preservation. All refusal cases verify no unintended target/journal changes. Full Windows x64 Debug build (including Client/Launcher) and all 28 CTest suites passed in 41.27 seconds. Release reconfigured and full build including Client/Launcher passed; all 28 Release CTest suites passed in 21.99 seconds. Both CTest exit codes were 0. Existing compiler u8path deprecation and CMake/Qt deployment warnings remain. Build deployment copied the Release client beside the root launcher. AgentWorkflow.md records host admission/authentication, workspace allowlist, write authorization, durable request/outcome and replay requirements. Native library regression is qualified for these configurations, not a production remote host. D2 next: design and implement an authenticated owner-controlled host admission boundary before any source reads, with constrained workspace selection and durable request/outcome handling, then independently qualify transport and real-project deployment. No production remote endpoint was opened, no real project was mutated through delegated execution, and no Git commit was made.


## Agent workflow integration - production qualification D2a (2026-12-02)

Implemented native WithPinnedEditDirectories and CLI AgentHostAdmission.hpp/.cpp with owner-enrolled principal/alias bindings, fixed paths, pre-source physical identity validation and retained directory handles, mandatory request reservation before native execution, exact second identity check at write approval, deterministic journal leaves and outcome recording. Added real disposable-workspace regression in CLITests.cpp, using an explicitly in-memory ledger double. Debug configuration and affected CLI/native targets rebuilt; focused CTest 4/4 passed in 20.32 seconds. Rejected unlisted principals, invalid aliases and IDs, ambiguous configuration, physical identity mismatches, external journal paths and unavailable ledger; verified exact admitted edit, retained journal, replay refusal and failed outcome persistence without retry. No authenticated transport or durable storage backend yet, no production workspace changes through this API, no full Debug or Release rerun. Next D2b persistent owner-controlled ledger implementation and restart/concurrency qualification; D2c authentication/transport and target-read containment qualification before production deployment. Existing ordinary CLI unchanged.


## Agent workflow integration - production qualification D2b (2026-12-02)

Implemented CLI/include/BootstrapForge/CLI/AgentPersistentLedger.hpp and CLI/src/AgentPersistentLedger.cpp with owner-enrolled pinned Windows directory identities, atomic CREATE_NEW reservations, write-through/flush and exact record readback, immutable separate outcomes, exact claim match at finish, refusal of existing/torn claims and orphan outcomes, no deletion or retry. Added Tests/src/AgentPersistentLedgerTests.cpp and Tests/scripts/AgentPersistentLedgerTests.cmake with four separate process invocations, restart/replay, changed principal, malformed record, outcome collision, identity mismatch and concurrent reservation coverage. CLITests also exercises real admitted journal-backed execution, persisted proposal/journal evidence and replay rejection with a reconstructed backend. Debug configure and affected targets built; focused CTest 5/5 passed in 20.26 seconds, 29 registered suites. Owner-protected ACLs and physical separation from editable workspaces remain provisioning prerequisites, not automatically verified by the backend. Power-loss durability was not tested; process restart and simulated incomplete records were. No production endpoint or real workspace mutation via this API; no full Debug/Release rerun. Next D2c: authenticated transport, owner provisioning, bounded codec, target-read containment and retained outcome inspection before real deployment.


## Agent workflow integration - production qualification D2c1 (2026-12-02)

Implemented CLI/include/BootstrapForge/CLI/AgentRequestCodec.hpp and CLI/src/AgentRequestCodec.cpp: strict bounded schema-1 JSON request decoding, exact proposal BLAKE3 validation, ordered review identity validation, rejection of unknown/duplicate fields and authority/path injection, malformed UTF-8 and raw/decoded NUL, size/depth/event bounds, and fixed redacted execution outcome projection. Added Tests/src/AgentRequestCodecTests.cpp and CTest registration. Initial test-only JSON/string comparison compile error corrected using explicit extraction. Debug configure and affected targets built; focused CTest 6/6 passed in 20.42 seconds, 30 registered suites. No network listener, authenticated session or real-project mutation introduced. Next D2c2: authenticated local transport with bounded framing and independent principal mapping, owner-controlled write approval and integrated codec/ledger/host fixture. Protected provisioning and read containment remain qualification requirements. Full Debug and Release regression remains outstanding.


## Agent workflow integration - production qualification D2c2 (2026-12-02)

Implemented CLI/include/BootstrapForge/CLI/AgentLocalPipe.hpp and CLI/src/AgentLocalPipe.cpp: one-shot local Windows named-pipe transport with SID-specific ACL, first-instance and remote-client rejection, bounded message and overlapped I/O, OS peer token verification before codec/host dispatch, and impersonation reversion before trusted execution. Added Advapi32 linkage and real IPC regression in CLITests.cpp; same-account fixture rejects forged principal fields, anonymous tokens and unenrolled mapped principal, verifies an exact journal-backed edit and persisted outcome, independently checks journal fingerprint, and rejects replay across fresh connections. Debug configure and CLI/CLITests build passed; focused CTest 6/6 in 20.63 seconds. No production listener, remote endpoint, credentials, real-project enrollment or source mutation through this API outside fixtures. Windows SID identifies an account rather than individual AI clients; separate application identity and server authenticity, protected provisioning, target-read containment and outcome inspection remain deployment gates. Full Debug/Release regression outstanding. Next D2c3 deployment boundary qualification before real-project D3.

## Agent workflow integration - production qualification D2c3a (2026-12-02)

Hardened delegated source previews in GenerationExecutor.hpp/.cpp, RecoveryJournalStore.hpp/.cpp and CliApplication.cpp. The delegated path compares ordered target paths/source preconditions against reviewed identities before reads, uses a bounded native handle-relative existing-edit source reader with retained parent handles and no pathname content-read fallback, and limits file/candidate size to 4 MiB, aggregate source reads to 16 MiB, and edit declarations to 64. Regular CLI preview semantics retain their default reader. Added CLITests coverage for external hard link with identical bytes, active writer, insufficient budget, reserved recovery metadata, parent traversal and exact source bytes. Affected Debug targets rebuilt; focused CTest 6/6 passed in 20.54 seconds. Existing native reparse checks are reused; no new reparse-specific fixture or exhaustive adversarial containment proof. Full Debug/Release regression not rerun. No production listener or real-project delegated edits. Next D2c3b protected provisioning and retained outcome inspection, followed by client/server identity qualification and D3 deployment. Owner provisioning and application identity separation remain necessary.

## Agent workflow integration - production qualification D2c3b1 (2026-12-02)

Implemented owner-side read-only InspectPersistentAgentRequest in CLI/include/BootstrapForge/CLI/AgentPersistentLedger.hpp and CLI/src/AgentPersistentLedger.cpp with bounded canonical claim/outcome validation, pinned directory identity, regular single-link file checks, exact claim association and conservative state classification. Extended persistent ledger process-restart tests and real admitted edit fixture to verify retained completed outcome and matching recovery journal fingerprint. Debug affected targets rebuilt; focused CTest 6/6 passed in 20.48 seconds. Inspection provides retained evidence only, not authentication, current target-byte verification, replay permission or automatic repair. No pipe inspection endpoint, owner ACL changes, production listener or real-project delegated execution. D2c3b2 remains protected provisioning and physical isolation qualification; then D2c3c client/server identity and D3 real-project qualification. Full Debug/Release regression not rerun.

## Agent workflow integration - production qualification D2c3b2 (2026-12-02)

Implemented native WithDisjointPinnedDirectoryTrees in RecoveryJournalStore.hpp/.cpp and CLI AgentStorageQualification.hpp/.cpp, providing read-only owner-side directory identity, physical ancestry separation, unambiguous enrollment and strict protected DACL/ownership preflight. Dedicated Windows AgentStorageQualificationTests and CMake runner verify protected directories, broad/inherited ACL rejection, overlap in either direction, identical root, stale identities, duplicate registration and no record mutation. Debug configure and affected targets built; focused CTest 7/7 passed in 20.80 seconds; 31 registered suites. The preflight does not automatically provision production storage, inspect existing file ACLs or parent delete rights, guarantee subsequent ACL stability or enforce per-operation qualification; no production ACL/account/endpoint changes. Full Debug/Release regression not rerun. D2c3c remains authenticated client/server identity and protected deployment integration, including remaining storage prerequisites, before D3 real-project qualification.

## Agent workflow integration - production qualification D2c3c1 (2026-12-02)

Implemented client-side ExchangeAgentLocalPipe, requiring trusted retained live process handle and native pipe-server PID match before request transmission. Bounded message transport uses identification-level SQOS and reports unknown outcomes rather than retrying after a write attempt. CLITests verifies wrong live process identity and missing handle refusal, then exact authenticated fixture execution with independent journal inspection. Debug CLI and CLITests compiled; focused CTest 7/7 passed in 20.56 seconds. Trusted launch, distinct account/principal mapping, protected storage integration and cross-account qualification remain pending; no production enrollment, ACL change or listener. Full Debug/Release regression remains outstanding. Next D2c3c2 owner-controlled deployment boundary and remaining storage safeguards, then D3.

## Agent workflow integration - production qualification D2c3c2 (2026-12-02)

Implemented AgentProtectedHost.hpp/.cpp and registered the component in CLI.Core. Owner-controlled one-shot wrapper enforces distinct canonical peer SIDs, unique principal/pipe mappings, complete enrollment and storage qualification before activation, rechecks qualification at reservation, explicit approval and outcome publication. Dedicated storage qualification fixture exercises synthetic identity mappings and fail-closed activation cases. Affected Debug targets compiled; focused CTest 7/7 passed in 20.93 seconds. No production account, ACL, listener or enrollment changes. SID syntax is not real account attestation; cross-account execution not tested. Remaining gates: trusted launcher/configuration, actual least-privilege isolated accounts, record ACL and parent-directory protection, and full Debug/Release regression. Next D2c3c3 remaining deployment safeguards and full regression, then D3 real-project qualification. Do not expose lower-level trusted APIs to untrusted clients.

## Agent workflow integration - production qualification D2c3c3 (2026-12-02)

Implemented strict protected ledger record ACL creation and same-handle validation in AgentPersistentLedger.hpp/.cpp; protected host forces strict mode and retains private-root/record/workspace ancestor pins for its service lifetime. AgentStorageQualificationTests exercises protected record creation, strict inspection, legacy inherited ACL refusal, broadened disposable outcome ACL detection, replay refusal and live root DELETE-access refusal. Full x64 Debug and Release application builds passed; CTest 31/31 in Debug (41.48 s) and 31/31 in Release (22.25 s), exit 0 each. Existing compiler/Qt deployment warnings remain. No production permissions/account/endpoint changes. Trusted launch/configuration provenance, offline parent protections and actual cross-account provisioning/qualification are still outstanding; production host remains disabled. Next D3 bounded real-project qualification via existing owner-approved guarded CLI, with protected host deployment gated separately. No Git commit made.

## D3a - Nested guarded edits and real-project proposal (2026-12-02)

Fixed real-project blocker: quoted, canonical root-relative nested file names allowed only on fingerprint-guarded edit declarations at generate root, without implicit directory operations. Direct planner patch and expanded generation/delegated tests, Debug focused 4/4 passed (20.65 s). Creation/removal restrictions preserved. Staged exact two-file response codec improvement and regression, plan 35a517556ec3710a8fb0e6f2db343dc52d508012c0cbecef83aa270bdfd1cc1c. Independent full review matched both target replacements, compact dry-runs identical. Ordinary apply rejected noninteractive input (exit 5); no actual proposal mutation or journal. Local ReviewAndApply.cmd retained in temporary D3 evidence directory for genuine interactive approval. Next verify application and journal, then regression; prioritize efficient supported owner-approved agent workflow. Production host provisioning remains gated. No commit.

## D3b - Efficient agent handoff and focused tree (2026-12-02)

Added dry-run --agent-handoff to CLI: bounded binary proposal file, exact raw bytes/digest (BOM preserved), guarded edit-only validation, pinned bounded source reads, deterministic request template validated against codec, null requestId/workspaceAlias until selected. No write authorization or endpoint. CLITests validates real nested edit fixture roundtrip, deterministic output and creation refusal. Debug focused 3/3 passed (20.44 s). Added tree --path RELATIVE with selected-directory depth zero, workspace-relative entry paths, ancestor exclusion enforcement and resolved recovery protection, native no-reparse resolution and existing traversal/output limits. CLITests verifies scope, reduced enumeration, zero depth, filters, missing/file/traversal/protected roots. Initial test compilation failed on a duplicate local variable name, corrected; rebuilt Debug and focused regression 3/3 passed (20.29 s). Live CLI subtree inspection returned 33 entries, 32 inspected, 5 directories visited, zero file reads, complete=true. Real D3 proposal handoff produced 2 targets, same plan 35a517556ec3710a8fb0e6f2db343dc52d508012c0cbecef83aa270bdfd1cc1c, raw proposal BLAKE3 2967a84754e460d28ae9ec61cfdd8bea1f101d871c4fae41ea4065e777860012, saved handoff.json in existing temporary D3 evidence directory. Actual guarded edit remains unapplied pending genuine approval; full Debug/Release regression remains outstanding after these changes. No production host deployment. Next: compact inspection output and efficient trusted owner-side execution interface without weakening approval; then qualify actual guarded change.

## D3c - Compact directory inspection (2026-12-02)

Added opt-in --compact on tree/list, compact-v1 entry format omitting false flags and null sizes while retaining paths, types, depths, known byte sizes, positive safety flags, existing metrics and diagnostics. Projection before existing output budgeting; ordinary output unchanged. Live CLI scoped tree: 6,073 -> 3,672 UTF-8 JSON bytes (39.54% reduction), all 33 entries preserved, complete=true, zero file reads. Debug CLI/CLITests rebuilt. First focused run failed in an earlier reconciliation bounded-review test before compact coverage; unchanged rerun passed 3/3 (20.28 s), so that failure remains unexplained/non-reproduced, not a proven fix. New tests cover metadata round-trip, metrics, size reduction, truncation, safety refusal, duplicate/unsupported flags, and compact list. Tracked diff check passed. Full Debug/Release regression and genuine approval of the pending two-file D3 proposal remain outstanding. Next: efficient owner-side execution/handoff without bypassing approval, with targeted investigation of the intermittent reconciliation test before declaring full qualification.

## Agent efficiency roadmap (owner approved 2026-12-02)

Goal: reduce agent round trips, context bytes, and measured wall time without weakening approval, fresh identity checks, recovery, or workspace containment. Implement and verify in bounded increments; no speculative speed claims.

- OPT-01 batch inspection: bounded multiple exact file metadata/hash and range-read requests in one invocation; per-item status, shared aggregate byte/output limits, no implicit recursive discovery.
- OPT-02 compact search: optional path de-duplication, concise matches, explicit truncation and error evidence.
- OPT-03 source symbol navigation: language-aware bounded symbol extraction and lookup; report parser/coverage limitations.
- OPT-04 automatic source fingerprints: same-handle verified range/hash results and convenient guarded proposal construction; never silently refresh an approved fingerprint.
- OPT-05 project/subsystem summaries: compact structure, build metadata, symbols and relevant files; distinguish observation from inference.
- OPT-06 incremental index: bounded cache for discovery only; explicit invalidation, provenance, age and incomplete state; fresh verified reads for authority.
- OPT-07 workspace delta inspection: compare explicitly identified baselines and observations, added/modified/removed/unknown; never infer deletion from truncated scope.
- OPT-08 parallel read-only inspection: benchmark bounded concurrency and resource accounting; preserve deterministic output and native safety checks.
- OPT-09 incremental build/test selection: dependency-aware selection and explicit full-regression gates, no arbitrary shell commands from agent requests.
- OPT-10 persistent local sessions: bounded owner-controlled lifecycle, no new remote listener by default; preserve identity, approval, replay and recovery boundaries.
- OPT-11 performance profiling: benchmark bytes, request count, traversal work, elapsed time and memory across representative fixtures; investigate intermittent regression and document baseline/environment.

Execution order: OPT-01, OPT-02, OPT-03/04, OPT-05, OPT-06/07, OPT-08, OPT-09, OPT-10; profiling throughout. Keep pending real-project D3 approval, protected host provisioning, and full Debug/Release qualification as separate gates. No automatic approval or external exposure. Owner authorized proactive scoped efficiency improvements.

## OPT-01 - Batch inspection initial implementation (2026-12-02)

Implemented batch-stat and batch-read with repeated --path (1-16 distinct exact arguments), optional same-file verified hash, common read range, existing per-file safe inspector, ordered per-item outcomes and aggregate read/output budgets. Internal byte accounting survives serialized truncation. Incomplete/mixed batches exit 8, explicit omitted/attempted counters and stop reason; no mutation or authority. CLITests covers exact fingerprints, BOM/CRLF range preservation, partial failures, traversal refusal, shared read/output caps and duplicate path rejection. Debug affected targets built; focused regression 3/3 passed in 20.28 s, exit 0; tracked diff check passed. Real six-file agent source batch verified six hashes, 64,578 source bytes read; 4,592 vs 5,291 JSON bytes (13.21% smaller), 1 vs 6 invocations. Seven repeated paired measurements on local Debug executable: median batch 12.6883 ms vs separate invocations 45.4491 ms (72.1% lower elapsed time); not a guarantee for all projects or cold-cache performance. Sequential independent observations, not atomic cross-file snapshot; common range only. No production host deployed or pending guarded change applied. Full Debug/Release regression and prior intermittent reconciliation investigation remain open. Next OPT-02 compact source search, then remaining owner-approved optimization roadmap.

## OPT-02 - Compact source search (2026-12-02)

Extended --compact to search with matchFormat compact-v1, first-use searchFiles metadata dictionary and zero-based fileIndex per match. Shared path/encoding/line endings/scope/fileTruncated fields are deduplicated; context, match bytes, positions and flags remain intact. Projection before existing output budget; truncating match suffix also prunes unused dictionary records. CLITests verifies exact round-trip across CRLF/LF files, deterministic output, complete empty results, result limit, traversal refusal, aggregate output cap, no dangling or unused file references. Debug affected CLI/test targets built and focused regression 3/3 passed in 20.41 s, exit 0. Live scoped CLI/src search for 'return' with 100-result bound: 41,132 -> 29,849 UTF-8 JSON bytes (27.43% reduction), 100/100 returned matches, 3 shared metadata records, identical inspection metrics, complete=false with max_results preserved. Tracked diff check passed. No measured search-time improvement claimed; sparse matches may cost extra bytes. Full Debug/Release regression, earlier intermittent reconciliation failure investigation, protected deployment and pending real-project guarded edit remain open. Next OPT-03 bounded source symbol navigation, then OPT-04 fingerprint convenience.

## OPT-03 - C++ lexical symbol navigation (2026-12-02)

Added native C++23 CppSymbolCandidates.hpp/.cpp and `symbols` CLI operation integrated with existing bounded verified source inspection. Outputs exact raw byte offsets and line/column, kind/name/path, explicitly nonsemantic lexical candidates; excludes non-C++ extensions, skips incomplete or unstable source observations and discloses result/line/output limits. CLITests verifies BOM/CRLF offsets, comments/raw strings/preprocessor masking, declarations, exact-name lookup, determinism, limits and traversal denial. Debug configured and affected targets compiled; focused regression 3/3 passed in 20.96 s, exit 0. Live CLI/src exact lookup of ExecuteDelegatedEdit returned one function candidate at CliApplication.cpp:6078 vs two literal search matches, 1120 vs 1785 JSON bytes (37.25% less for this example), 17 files read/848795 bytes, complete observation. Not a compiler-resolved index; no coverage or speed guarantees. Existing compiler/CMake warnings remain, tracked diff check passed (new untracked files not covered). Full regression, intermittent reconciliation investigation and actual guarded edit remain pending. Next OPT-04 fingerprint convenience; remaining optimization roadmap unchanged.

## OPT-04 - Guarded edit header preparation (2026-12-02)

Implemented native C++23 edit-prepare with 1-16 exact paths, narrow canonical ASCII syntax, case-insensitive duplicate and protected/reserved path rejection, bounded pinned UTF-8 source observations (4 MiB per source/16 MiB aggregate), exact raw BLAKE3 including BOM/line endings, all-or-nothing incomplete declaration headers and bounded JSON. Failed source reads charge reserved maximum and stop; no mutation, approval or proposal rewrite. CLITests integrated two-file generated header roundtrip with identical ordinary review evidence, deterministic preparation, stale source refusal, invalid/duplicate/protected/missing/binary/budget refusal. Initial test compilation hit two duplicate local variable names, corrected. Debug CLI/test targets built, focused CTest 3/3 passed in 20.43 s, exit 0; tracked diff check passed. Live pending D3 pair prepared 2/2, 14,340 raw bytes observed, deterministic output and both fingerprints match retained handoff; proposal remains unapplied. No speed benchmark claimed. Windows-only native reader; narrow path subset, non-atomic multi-file observation; actual proposal bodies and fresh review still required. Full Debug/Release regression and earlier intermittent reconciliation investigation remain pending. Next OPT-05 project/subsystem summaries.

## OPT-05 - Project and subsystem overview (2026-12-02)

Implemented native C++23 overview with shared tree traversal and bounded verified lexical source observations, compact observed totals, immediate subdirectories, recognized build/orientation filenames and symbol candidates. Source limits stop source scanning independently of metadata traversal. Existing path containment, ancestor exclusion and output limits retained. Tests cover scoped counts, exact candidates, deterministic output, source/result/output limits and traversal/exclusion refusal. Initial test compilation used an undefined Json alias; corrected. Initial runtime exposed ordered_json reference invalidation during summary projection; corrected by copying selected root before inserting fields. Debug rebuilt; focused CTest 3/3 passed in 20.33 s, exit 0. Live CLI overview: 30 files, 29 C++ files, 4 directories, 1 recognized build file; 100 candidates from 15 source reads (81,565 bytes), explicit symbol_scan_limit. One invocation instead of separate compact tree and symbols commands, 16,167 vs 19,782 JSON bytes (18.27% smaller), intentionally omits full entry detail; no time reduction measured. Tracked diff check passed. Full regression, prior intermittent reconciliation investigation, protected host deployment and real-project guarded application remain pending. Next OPT-06 incremental workspace indexing with discovery-only cache and explicit invalidation/provenance.

## OPT-06 - Incremental content-keyed discovery index (2026-12-02)

Implemented native C++23 index and optional --index-baseline, caller-retained bounded JSON with workspace/scope binding, 24h capture and per-record scan-age checks, duplicate/depth validation, fresh verified full-content reads and BLAKE3, exact cached candidate positions checked, incomplete records rescanned, explicit untrusted cache provenance. Read-only; baseline read cap 4 MiB separately accounted; no metadata-only cache hit, no automatic persistence, no authority. CLITests covers cold/warm reuse, preserved original scan age, same-size/same-timestamp change invalidation, invalid cached location, expired/malformed baseline fallback, traversal refusal and incomplete index. Debug CLI/test targets built; focused CTest 3/3 passed (20.54 s), exit 0. Live CLI/src 17/17 source analyses reused, 457 candidates, 876271 fresh source bytes, 49398 baseline bytes; seven paired Debug runs median 188.3426 ms fresh vs 75.5077 ms warm (59.9% reduction). Smaller CLI/include benchmark 12/12 reuse, 75 candidates, 23.892 vs 24.5751 ms (2.9% slower); cache overhead may outweigh benefit for small scopes. Temporary benchmark baselines removed. Tracked diff check passed. Cache is caller-supplied discovery-only and cannot attest semantic completeness; fresh source I/O remains mandatory and cross-file observation is non-atomic. Full Debug/Release regression and earlier intermittent reconciliation investigation, protected host and actual guarded change remain outstanding. Next OPT-07 workspace delta inspection using explicit comparable observations, unknown state for incomplete coverage, no deletion inference from truncated snapshots.

## OPT-07 - C++ workspace delta inspection (2026-12-02)

Implemented native C++23 delta with explicit retained OPT-06 index baseline, exact baseline raw digest, age/workspace/scope/exclusion/depth binding, canonical in-scope path and duplicate validation, fresh verified source hashes with no lexical scanning, ordered added/modified/removed/unknown states and unchanged counts. No removal inference from either incomplete observation or opaque/replaced target; incomplete baseline cannot establish added state. Baseline explicitly untrusted, non-atomic observations, C++ regular UTF-8 source subset only; prior index files without indexMaxDepth need regeneration. Tests cover unchanged and changed observations, same-path incompatible type, partial current and baseline, mismatched depth, out-of-scope and out-of-depth record refusal, and output cap accounting. First focused regression 3/3 passed (21.08 s); after additional per-record depth/completeness validation, rebuilt and final focused CTest 3/3 passed (20.89 s), exit 0. Tracked diff check passed. Live unchanged CLI/src delta: 17/17 current source hashes, 887024 source bytes, zero changes/unknown, both observations complete, 49510-byte full index vs 1233-byte delta (97.51% output reduction). Temporary benchmark baseline removed. No universal speed claim; hashes still require fresh source reads. Full Debug/Release regression, prior intermittent reconciliation investigation, protected host deployment and pending real-project guarded execution remain open. Next OPT-08 bounded parallel read-only inspection with deterministic results, shared budgets and measured performance.

## OPT-08 - Bounded parallel read-only batches (2026-12-02)

Implemented native C++23 optional --jobs 1-4 on batch-stat/batch-read using independent inspectors and bounded async waves, deterministic input order, fixed equal-per-wave read/output reservations, joined accounting for all attempted workers, conservative charge on worker failure and inline fallback on thread launch failure. Sequential default/schema retained. Added Threads::Threads dependency to CLI core. CLITests verifies exact ordered hashes/ranges and mixed failure diagnostics against sequential results, deterministic output, shared read/output caps, one-job compatibility and invalid/duplicate/unsupported jobs rejection. Debug configured and affected targets built; focused CTest 3/3 passed (20.87 s), exit 0. Live CLI/src 12 .cpp files, 822051 bytes verified, all 12 complete and per-item observations identical; nine paired Debug measurements median 22.0565 ms sequential vs 18.9599 ms four jobs (14.04% reduction), no launch fallback. Tracked diff check passed. Opt-in only; equal shares may truncate skewed files sooner, and thread overhead may dominate small tasks. No parallel mutations, no atomic snapshot. Full Debug/Release regression, prior intermittent reconciliation investigation, protected host deployment and pending real-project guarded execution remain open. Next OPT-09 dependency-aware build/test selection, with explicit full-regression fallback and no arbitrary agent-supplied shell commands.

## OPT-09 - Dependency-aware incremental build/test selection (2026-12-02)

Added native C++23 BuildSelection.hpp/.cpp and read-only build-plan operation. Bounded pinned CMake File API codemodel-v2 plus CTest JSON-v1 evidence; workspace/configuration binding, exact translation-unit ownership, reverse dependency closure, executable and CMake-script test artifact mapping, separate testBuildTargets and affected product buildTargets. Unsupported or incomplete evidence, headers/config changes/unmapped source/test properties fall back to full qualification. No automatic command execution or trusted-freshness claim; owner must refresh and review evidence, full qualification remains required. Synthetic CLI fixtures verify target closure, script helper inclusion, separate test targets, header/unmapped/fixture/budget fallback. Debug configured and compiled; initial focused 3/3 passed (20.61 s); final actual selected eight test executables/helpers built and all eight selected CTest entries passed (34.86 s), exit 0. Live CLI/src/AgentRequestCodec.cpp plan selects 8 of 31 tests (74.19% fewer test entries), 8 test build targets, 11 combined affected/product/helper targets, 62 evidence files / 390827 bytes on initial live graph. Test-only AgentRequestCodecTests.cpp selects 1/31. Header fallback verified. Mean live plan generation across 5 runs 296.98 ms. No total build/test speedup measured; no deliberate GUI/launcher deployment. Temporary CTest inventories removed. Tracked diff check passed; new untracked files not covered by git diff --check. Full Debug/Release regression, prior intermittent reconciliation investigation, protected host deployment, pending guarded D3 application remain open. Next OPT-10 persistent local agent sessions: owner-controlled bounded lifecycle, no unauthenticated or externally exposed endpoint; benchmark repeated read-only workloads, preserve replay/approval/recovery boundaries.

## OPT-10 - Bounded persistent local inspection session (2026-12-02)

Added native C++23 InspectionSession.hpp/.cpp, inspection-session CLI entry, binary stdio and explicit flushing. Owner-launched parent-owned streams, fixed canonical local Windows workspace plus restrictive native directory/ancestor pins via WithPinnedInspectionWorkspace, strict JSON-line schema/duplicate/depth/sequence validation, explicit inspection operation/option allowlist, 64 frames/16 KiB frame/4 MiB source-read/128 KiB native output per request. No mutation/approval/command execution/recovery or new listener. CLITests covers read/hash and batch equivalence, denied apply/workspace/option/nested-session dispatch, replay/duplicate key rejection, traversal, oversized/unterminated frames, EOF, close, frame limit and native DELETE-sharing refusal. Initial 3/3 passed (20.57s); final after pin addition Debug CLI/test and journal target compilation succeeded, focused CTest 4/4 passed (20.95s), exit 0. Actual child-process benchmark on CLI/src/InspectionSession.cpp verified 24/24 hashes per run, 7 paired Debug trials median separate 182.3988 ms vs session 66.0021 ms (63.81% lower elapsed time, 24 process starts vs 1). Initial benchmark client emitted BOM under .NET console encoding; corrected by setting BOM-free UTF-8 before starting the child; strict protocol remained unchanged. Tracked diff check passed; new untracked files not covered. Read-only session has no internal idle timeout, parent owns I/O deadlines and termination; no remote endpoint or protected write host activation. All ten optimization implementation milestones now have initial verified implementations. OPT-11 ongoing measurements recorded throughout, final integration qualification still pending. Next: full Debug/Release build + CTest, investigate earlier intermittent reconciliation failure if reproduced, summarize performance evidence, then return to remaining real-project guarded execution/host and Rogue-Codex integration gates. No commit or D3 guarded application.

## OPT-11 - Repeatable native agent workflow benchmarks (2026-12-02)

Added Tests/src/AgentWorkflowBenchmarks.cpp, native C++23 Windows/MSVC opt-in BootstrapForge.AgentWorkflowBenchmarks executable and BootstrapForge.RunBenchmarks target, excluded from ALL and normal CTest. Real CLI child processes with bounded waits, isolated deterministic disposable workspace (12 C++ files, 422288 bytes, 768 lexical candidates), correctness and fixture byte checks on every workload, alternating paired trials with one warmup and 7 samples per arm by default. Records all timings, medians/min/max, raw output bytes, process starts, maximum child peak working set per workload, compiler/configuration/environment, and synthetic build-plan selection overhead. No timing gates or universal claims. Initial Debug 3-sample smoke passed 10 pairs; final Debug and Release CLI/benchmark builds and full seven-sample benchmark runs passed all 10 pairs plus build planning, fixture unchanged, exit 0. Reports retained under out/benchmarks/agent-workflow-debug-20261203-003742.json and agent-workflow-release-20261203-003852.json (UTC capture names). Debug/Release elapsed reductions: compact tree 1.80/3.37%, batch 82.84/87.01%, parallel 4.45/5.81%, compact search 0.61/6.74%, symbol lookup -48.51/-3.60%, guarded preparation 16.17/-1.26%, overview 17.53/31.79%, reused index -36.71/-9.29%, unchanged delta 16.09/45.70%, session 83.06/91.20%. Output reductions identical across configurations for fixture: tree 37.44%, batch 20.38%, parallel -1.18%, search 27.48%, symbol 11.71%, preparation 56.87%, overview 1.69%, index 0.08%, delta 98.35%, session -5.12%. Synthetic planner 1/2 tests selected, median 24.2039 ms Debug/19.0364 ms Release, no build or test runtime claim. Negative results retained; use session/batch for small repeated requests, compact/delta for context, cache/parallel selectively based on workload. Benchmark uses redirected temporary files and harness validation, not the earlier interactive pipe benchmark or a cold-cache measurement. Tracked diff check exit 0 (line-ending normalization warning); new untracked benchmark source not covered by git diff --check. Both CLI builds succeeded, no full project build/CTest qualification claimed. All OPT-01 through OPT-11 initial implementations complete; ongoing benchmark maintenance remains continuous. Next full Debug/Release project build/31 CTest qualification, then guarded execution/host/integration gates. No commit or D3 application.

## Owner-approved refinement initiative (2026-12-02)

All REF-01–REF-13 approved. Native C++23, existing guarded review/approval/recovery boundaries preserved. Baseline gate: full Debug and Release project builds and all registered CTest entries before refactoring. Preserve current dirty working tree; no implicit commits. Record measured improvements and regressions in the benchmark reports and roadmap; no timing-only release gates.

| ID | Scope | Acceptance criteria |
|---|---|---|
| REF-01 | Internal performance profiling | Opt-in stage timing, byte/call counts, no ordinary output changes; account for nested/concurrent work; measure instrumentation overhead. |
| REF-02 | Intelligent operation selection | Advisory, deterministic workload recommendations based on measured evidence; disclose uncertain estimates; no autonomous mutation or authority. |
| REF-03 | Mixed-operation batching | Strict read-only allowlist, fixed workspace, shared budgets, ordered results and explicit per-item failure/omission. |
| REF-04 | Function-level extraction | Bounded lexical candidates, exact verified source range/hash; ambiguous or incomplete syntax refuses extraction; no semantic coverage claim. |
| REF-05 | Compact agent protocol | Versioned shared metadata/path tables; round-trip checks, deterministic output and complete safety/limit diagnostics. |
| REF-06 | Persistent session refinements | Parent-owned bounded lifecycle, idle/deadline/cancellation semantics, resource counters and safe read-only reconnect; no new listener or implicit execution privilege. |
| REF-07 | Incremental index refinement | Provisional discovery separated from fresh verified source; cache invalidation, memory cap, provenance, age and measured crossover. |
| REF-08 | Adaptive parallel scheduling | Bounded size-aware reservations and worker reuse; deterministic assembly, no oversubscription, safe fallback. |
| REF-09 | Development context packages | Bounded task-scoped observed source, conventions, verified fingerprints and advisory test plan; explicit gaps; no invented architecture or secrets. |
| REF-10 | Dependency/test selection refinement | Better dependency evidence and test mapping; fresh configuration and conservative full-qualification fallback retained. |
| REF-11 | Memory/allocation optimization | Profile first; demonstrate equivalent results and measured memory or latency benefit; no weakened limits. |
| REF-12 | Component hardening/cleanup | Investigate intermittent reconciliation regression, audit budget and diagnostic edge cases, remove deprecated APIs where safe; targeted regression tests. |
| REF-13 | Comparative benchmark qualification | Repeat identical Debug/Release workloads; retain raw reports and negative results; full project regression and workflow qualification. |

Execution order: baseline qualification, REF-01, REF-02, REF-03, REF-04, REF-05, REF-06, REF-07, REF-08, REF-09, REF-10, REF-11, REF-12, REF-13. Hardening findings may be addressed earlier when they block work. Scope is bounded to these thirteen milestones; new architectural work requires separate prioritization. After comparative qualification, finish outstanding real-project guarded execution and protected host/agent integration gates, then resume EndlessEngine. The existing live D3 proposal is not automatically applied. No protected-host activation, account changes or new remote listener as part of this initiative.

### Refinement baseline qualification and early hardening (2026-12-02)

Owner approved REF-01–REF-13. Initial full Debug build failed MSB3073 copying shared bin/Debug into root bin/Debug while independent targets were building. Release full build and CTest 31/31 passed (23.25 s). Identified shared-directory publication hazard and excessive payload (1,682,798,504 Debug bytes, including tests/PDBs); no running BootstrapForge process observed and disk capacity sufficient. Client/CMakeLists.txt isolates Windows GUI in client-bin/<config> and symbols in client-symbols, uses copy_directory_if_different, adds explicit DeployTools ALL target dependent on completed CLI/Runtime to preserve root bin paths. Existing root launcher unchanged; no deletion of older artifacts. Both full builds succeeded after change; isolated GUI payload Debug 21 files/141,612,912 bytes, Release 21 files/76,175,728 bytes; no tests/benchmark executables/PDBs, destination size match; CLI/runtime SHA256 copies matched. Debug publication set including two tools 152,460,144 bytes (90.94% lower source byte set than prior shared directory, not measured copy time or disk reclaimed). Existing Qt VCINSTALLDIR warning and optional OpenSSL plugin skip remain; clean-machine runtime launch not qualified. First post-change Debug CTest 30/31 (32.18 s) failed older selected creation truncation assertion (typed E2 ready expected), different from prior bounded-update intermittent; Release 31/31 (23.13 s). Standalone equivalent disposable 4300-deferred creation preview 3/3 retained ready intent, explicit truncation/nonreviewability, exit8. Tests/src/CLITests.cpp now atomically acquires fixture directories with Windows PID namespace and bounded retries; adds bounded diagnostic evidence for both intermittent assertions, no assertion relaxation. Potential fixture race fixed but intermittent reconciliation root cause unconfirmed; retain failures. Final full Debug and Release builds exit0; CTest Debug 31/31 (41.13 s), Release 31/31 (22.02 s), overall process exit0. Logs retained out/benchmarks/ref-baseline-*-{build,ctest,fixed-build,fixed-ctest,isolation-build,isolation-ctest}.log as applicable. Baseline qualified on final runs, continue REF-01 internal performance profiling; track intermittent reconciliation under REF-12 and stop on reproduction. No commits, no D3 guarded application or protected host activation.

## REF-01 - Opt-in internal inspection performance profiling (2026-12-02)

Implemented native C++23 header-only CLI/src/InspectionProfile.hpp and --profile option for ordinary read-only inspection operations. Request-local accumulator with sixteen exclusive same-thread elapsed stages, atomic counters, explicit worker binding for parallel batch inspectors, nested timing subtraction, charged read bytes and stage-specific input byte counts. Emits inspection-profile-v1 JSON line to stderr after normal output; stdout schema/byte budgets unchanged, no timing reads in disabled stage scopes. Profiles normal refused/partial inspection dispatches; duplicate/mutation flags rejected. CLITests verifies byte-for-byte stdout preservation, exact BLAKE3 call/byte accounting, two parallel worker contributions, failure exit preservation, no cross-request state leakage, invalid/duplicate flag rejection. Debug CLI/CLITests build and focused CTest 3/3 passed (20.75s), Release CLI/CLITests build and focused CTest 3/3 passed (9.62s); exit0. Final explicit include/static_assert header cleanup compiled in Release. Live symbols CLI/src --max-results 1000: 22 source files, 931863 bytes; Debug internal 202.3631 ms, lexical 157.6423 ms (77.9%), source pipeline 20.5536, traversal 10.6737, bounded read 1.4553, result assembly 5.2804, output 5.8035. Release internal 20.5152 ms, lexical 13.363 ms (~65.1%). Nine alternating paired real process runs with identical stdout: Debug median 222.9858 ms plain vs 224.187 profiled (+0.54%); Release 33.3825 vs 34.5328 (+3.45%). Actual parallel 2-file hash calls 2, hash/read bytes 739273. Reports retained out/benchmarks/ref01-profile-debug-20261203-005452.json and ref01-profile-release-20261203-005620.json (UTC names). Tracked diff check passed; new untracked header not covered. Timing is elapsed not CPU, parallel stages/waits overlap, uninstrumented gaps remain, output stage combines serialization/synchronous writing, report generation and process startup excluded from internal wall. Stage byte counters are not additive physical I/O. No profile flag inside session protocol yet. Full project regression after refinements still required; earlier intermittent reconciliation root cause unresolved. No commit or protected host activation. Next REF-02 advisory intelligent operation selection based on measured workload evidence, prioritizing batch/session/delta and avoiding universal cache or parallel speed claims.

## REF-02 - Deterministic intelligent operation advisor (2026-12-02)

Added native C++23 OperationAdvice.hpp/.cpp and `advise` CLI operation, explicit ten-goal allowlist, bounded optional estimates, declared (unverified) baseline state, structured advisory recommendations/alternatives/cautions and static versioned OPT-11 Release fixture evidence including negative results. Default sequential exact/batch inspection; conditional four-worker alternative for >=4 files and >=256 KiB estimates, local session considered for >=3 estimated compatible requests; thresholds heuristic, not measured crossovers. Fresh index default, cache reuse conditional, delta only with declared comparable baseline and independent validation, no latency prediction, shell execution, write authority or dynamic tuning. CLITests covers all ten goals, deterministic output, unknown estimates, baseline decisions, negative cache evidence, conditional parallel/session choice, invalid/duplicate/unsupported and mutation argument refusal, output bounds. Debug configured, CLI/CLITests compiled, focused CTest 3/3 passed (20.72s), exit0. Live 12-file/500000-byte/24-request advice returned 1594 bytes, sequential batch-stat with four-job alternative and local-session consideration. Nine repeated one-shot Debug invocations median 6.769 ms, identical stdout; sample internal profile 1.3269 ms, 0 source bytes charged; no workspace mutation/approval. Live delta/index/symbol recommendations independently inspected. Tracked diff check passed; new untracked source/header not covered. Release and full integration regression remain pending for this milestone; existing known compiler/configure warnings remain. No commit, D3 guarded application or protected host activation. Next REF-03 mixed-operation batching with strict read-only allowlist, shared budgets, ordered per-item outcomes and explicit omissions.

## REF-03 - Mixed-operation read-only batching (2026-12-02)

Implemented native C++23 mixed-inspect in CLI/src/CliApplication.cpp and binary stdin handling in main.cpp. Strict bounded EOF-terminated JSON schema1, 1–16 ordered argument arrays, explicit ten-operation and option allowlists, existing native parser/inspection validation, retained Windows workspace/ancestor pins, per-item diagnostics and results. Fixed disjoint read reservations min(4 MiB, aggregate cap / requested items), charged in full regardless of actual bytes or exceptions, no reclamation; separately reports child byte accounting. Shared serialized-output budget, omitted suffix explicitly reported, no mutation/approval/recursive session/baseline/command execution or cross-item substitution. CLITests covers exact stat/read/header equivalence, deterministic ordering, denied mutation/workspace/option injection/recursive/evidence operations, traversal/invalid arguments, later valid item, read/output caps, malformed/duplicate/oversize request refusal. Debug CLI and CLITests build succeeded; focused CTest 3/3 passed (20.64 s), exit0. Live five-operation batch (stat, read, compact tree, symbols, edit-prepare): all 5 complete, native result fields equivalent to separate operations, 44264 reported child read bytes, 20 MiB reserved within 32 MiB aggregate, one process instead of five, 6172 vs 6581 output bytes (~6.21% reduction, separate newline excluded), seven alternating paired Debug process measurements median 43.5408 ms separate vs 26.5219 ms mixed (39.09% lower elapsed time). Report retained out/benchmarks/ref03-mixed-debug-20261203-010424.json. Tracked diff check passed. Windows-only, parent supplies EOF and controls deadlines, conservative fixed reservations may underutilize budget, no atomic multi-file snapshot, no mixed session-frame support yet. Release/full regression pending. No commit or D3 guarded application. Next REF-04 function-level extraction, bounded lexical source ranges and exact verified fingerprints with explicit ambiguity refusal.

## REF-04 - Verified lexical definition extraction (2026-12-02)

Added native C++23 FindCppDefinition in CppSymbolCandidates.hpp/.cpp and extract operation through native pinned existing-source reads in WorkspaceInspection.cpp, CLI validation, mixed-inspect and inspection-session allowlists. One exact ASCII name in one explicit C++ file, narrow ordinary function/simple class/struct grammar, balanced lexical body and explicit refusals for recognized ambiguity, unsupported signatures/prefixes, preprocessor directives/splices, alternative delimiter tokens, malformed lexical state, trailing tokens, incomplete/budget-limited ranges. Raw BOM-aware half-open byte offsets, inclusive line boundaries, exact source text, whole-file and range BLAKE3, discoveryOnly/nonsemantic, no partial extraction or authority. Shared masker corrected numeric-separator versus prefixed character literal detection and tracks malformed raw/quoted state for extraction. CLITests covers BOM/CRLF, nested delimiters, raw/ordinary/prefixed literals and numeric separators, type semicolon, duplicate candidates, declarations, templates, directives, malformed/incomplete/unbalanced source, trailing tokens, source/range/output caps, traversal and extension refusal, deterministic output, mixed/session extraction identity. Initial Debug focused 3/3 passed (20.65s); final after masking/test refinements Debug rebuilt, focused 3/3 passed (20.53s), exit0. New test local shadow warning corrected; existing u8path deprecation warning remains. Live successful extraction of AdviseInspection, EncodeAgentEditResponse, FindCppDefinition, IsPreparationPath and ExecuteDelegatedEdit (536722-byte source). Final representative IsPreparationPath in WorkspaceInspection.cpp: lines 4509–4535, 1514 raw range bytes of 220841 source bytes; raw slice independently compared and whole-source hash matched separate read. Output 2381 bytes vs 3761 for symbols plus exact line read (36.69% smaller), vs 12185 for bounded lines 4400–4600 (80.46% smaller). Full-file baseline read hit existing 131072-byte returned-text cap; not used for comparison. Seven alternating paired Debug trials median 60.6504 ms symbols+read vs 75.1486 ms extract (23.90% slower); retain negative timing result, double lexical scan/masking optimization candidate REF-11. One process instead of two, context saving verified. Benchmark report out/benchmarks/ref04-extract-debug-20261203-011129.json. Tracked diff check passed; existing untracked source files not necessarily included. Windows-only, lexical candidate uniqueness not semantic overload resolution, no macro expansion/conditional evaluation, unsupported cases fall back to ordinary reads. Release/full qualification pending. No commit or D3 application. Next REF-05 versioned compact agent protocol, lossless shared metadata/path tables with safety diagnostics intact.

## REF-05 - Lossless compact mixed agent response (2026-12-02)

Added native C++23 CompactInspectionResponse.hpp/.cpp public representation codec, linked into CLI.Core; outer mixed-inspect --compact opt-in. mixed-inspection-compact-v1 uses ordered item tuples, first-use shared repeated path strings and repeated ordered file/inspection metadata schemas; preserves exact source/fingerprint/diagnostic values, all item statuses, counters and ordinary outer envelope. Encoder requires smaller serialized representation and exact bounded native round-trip or falls back to ordinary mixed-inspection-v1. Decoder rejects out-of-range references, duplicate/unused schema/table entries, wrong tuple shape/order and excessive depth, nodes or expanded size (8 MiB document cap); parsed data only, not authentication/authority. Compaction follows ordinary dispatch/read/output limits and does not reclaim omitted items. Debug configured and CLI/CLITests built; initial test run 2/3 passed, CLITests compact aggregate assertion compared ordered vs sorted JSON despite exact full round-trip passing. Corrected same-type comparison, renamed shadowing test locals; final Debug focused CTest 3/3 passed (20.92 s), exit0. Tests cover exact round-trip and determinism, rejected items, omissions, corrupted references/schema/order and small-request fallback. Live 12-item batch across four source files (stat/read/edit-prepare), 12 complete, independent PowerShell decoder exact row equivalence, four path and four metadata schemas. Output 9597 -> 6263 bytes (34.74% reduction); seven alternating paired Debug trials median 30.8825 ms ordinary vs 37.2341 ms compact (+20.57% elapsed cost). Report retained out/benchmarks/ref05-compact-debug-20261203-011641.json. Retain negative timing result, use compact for context/transport reduction, normal response for latency-sensitive small workloads. Tracked diff check passed before final test-only cleanup; new files not covered. Initial compact protocol limited to mixed inspection, no session framing or write/recovery changes. Release/full qualification pending. Next REF-06 persistent session lifecycle/refinements with explicit bounded deadlines, cancellation/resource tracking and mixed read-only requests; preserve existing authority separation.

## REF-06 - Managed persistent inspection session v2 (2026-12-02)

Added native C++23 InspectionSessionV2.cpp and SessionDeadline.hpp, explicit inspection-session --workspace <absolute> --protocol 2; v1 unchanged. Strict bounded single/mixed frame schema, compact mixed result support, read-only edit-prepare, native parser/inspector/mixed validation, pinned workspace, per-frame lowerable quotas, 64 frames/64 KiB frame/4 MiB per-request read/128 KiB per-request native output, 64 MiB cumulative read reservation and 4 MiB cumulative serialized wire output. Full reservations charged before dispatch, including failed children; no unused quota reclamation. Resource counters in every v2 frame; reject over-budget requests before dispatch; close when output allowance too small. Explicit cancel between requests, fresh child reconnect with IDs/counters reset and fresh workspace verification. Only dedicated v2 CLI process installs watchdog (5 s next-complete-frame deadline, 30 s startup/request/response, 120 s lifetime), self-terminates read-only child with exit124 on deadline; no watchdog in embedded stream use, no guaranteed terminal frame on timeout. Parent can terminate its own child for in-flight cancellation; no automatic replay, cache, listener or mutation authority. Debug CLI/CLITests compile succeeded; initial focused 3/3 (21.03s). Aggregate-output test initially failed to exercise cap because native range path itself caps returned text to 16 KiB; changed fixture to six reads per mixed frame rather than changing limits. Removed test shadow warning and avoided clock reads on ordinary CLI launch by constructing watchdog state only in v2. Final focused CTest 3/3 passed (22.62s), exit0. Tests cover v1 compatibility, mixed compact exact fingerprints, individual denial and schema, reservations/read exhaustion, cumulative output cap, cancellation, clean reconnect, existing native pins. Live actual child idle and partial-frame exits124 at ~4949.89/5000.99 ms; hard request/lifetime limits implemented but not separately forced. Four mixed frames/12 operations independently matched four one-shot compact mixed responses, seven paired Debug trials median 87.4022 ms separate vs 61.2679 ms session (29.90% lower elapsed time, 4 starts -> 1); report out/benchmarks/ref06-session-debug-20261203-012423.json, measured before final optional watchdog-state construction cleanup. Embedded output stress test passed after fixture correction. Dedicated parent library and asynchronous protocol cancel not implemented; parent owns process termination/stream deadlines. Repeatable actual child watchdog regression should be added during REF-12/13. Windows only, Release/full regression pending, no protected host activation or D3 apply. Next REF-07 incremental index refinement with measured cache crossover and explicit provisional discovery separation; no weakening fresh verification.

## REF-07 - Session-local content-verified incremental indexing (2026-12-02)

Added native C++23 SessionSymbolCache.hpp, process-generated typed lexical candidate storage scoped to v2 session lifetime and thread binding. Single v2 index frames allowed; no caller baseline/mixed child cache injection. Workspace identity+relative path+fresh full-file BLAKE3+size+candidate allowance+steady age required for reuse. Retain only complete individual lexical scans, no raw source bytes, no timestamp-based bypass. Bounds 128 records/1000 candidates/2 MiB conservative retained-data charge, age120s, deterministic whole-cache eviction on capacity. Cache provenance session_cache, session-local/bypassed index status, explicit metrics and session resource counters. --fresh-index opt-out bypasses lookup/population, conflicts with disk baseline; ordinary standalone index/delta unchanged. Advisor conditional session alternative. Debug CLI/CLITests build and focused CTest 3/3 passed (22.53 s), exit0. Tests cover fresh/warm equality and read accounting, preserved scan age, opt-out, incomplete scope, denied baseline, clean reconnect and conflicting flags. Actual child benchmark seven alternating paired Debug trials per scope: CLI/include 13 files/41300 bytes/76 candidates, fresh24.1869 vs reused16.9932ms (29.74% reduction), retained charge30262 bytes; CLI/src 28 files/1007932 bytes/597 candidates, fresh252.4943 vs reused72.3412ms (71.35% reduction), retained charge184282 bytes. All current hashes/size/candidates and fresh read counts matched; no repeated lexical scans on hits. Live disposable same-size same-timestamp mutation invalidated cache, new name and digest emitted, next hit reused; 130-file fixture triggered eviction (3 records/2767 bytes retained), source scope complete. Report out/benchmarks/ref07-index-debug-20261203-013159.json. Tracked diff check exit0; untracked sources not covered. No universal crossover proven, no filesystem metadata-only discovery, incremental within-file parsing, RSS measurement, external cache ingestion or cross-process cache. Release/full regression pending; existing u8path warnings remain. No commit, D3 apply or protected host activation. Next REF-08 adaptive parallel scheduling: preserve default sequential behavior and bounded deterministic accounting; benchmark balanced and skewed requests before changing scheduling policy.

## REF-08 - Adaptive bounded parallel scheduling (2026-12-02)

Added native C++23 BatchWorkerPool.hpp, --adaptive opt-in for batch-stat/read with --jobs 2-4; v2 and mixed allowlists updated. Native metadata-only size hints (Windows), independently verified child observations, input-order feasible wave prefix and size-aware read reservations plus equal spare/output shares; unknown hint equal fallback; <64 KiB estimated known wave inline. Reusable request-owned pool joins on all exit paths; bounded parallelism, submission fallback, unchanged default policy and ordered output. Fixed aggregate accounting for nonhash stat encoding-prefix reads. Tests cover skewed allocation, tiny inline wave, worker reuse, unknown/unsafe paths, range equivalence, output cap, metadata-only read cap and invalid options. Initial test build failed Windows small macro collision, renamed fixture variable; final Debug CLI/CLITests build and focused CTest 3/3 passed (22.79s), exit0. Actual disposable skewed fixture 192 KiB +4 KiB, shared200 KiB cap: equal-share1/2 complete, adaptive2/2, exact sequential item equivalence, 200704 bytes read. Balanced 12x65536 bytes, 4 jobs, 3 waves, 12 pooled tasks/4 started threads, 9 alternating paired Debug trials equal17.3203 vs adaptive19.8019ms (+14.33% time); size preflight cost outweighed reuse, retain negative measurement and keep adaptive optional. Report out/benchmarks/ref08-adaptive-debug-20261203-013704.json. Tracked diff check passed before test-only macro correction; new header untracked not covered. Threshold heuristic, hints nonauthoritative, no cross-request worker persistence, Windows metadata optimization only, Release/full regression pending. No commits, D3 apply or protected host activation. Next REF-09 bounded automated development context packages, explicit scope and omissions, source fingerprints, conventions and advisory test context.

## REF-09 - Bounded development context packages (2026-12-02)

Implemented native C++23 context-package in CliApplication.cpp, binary stdin handling in main.cpp. Strict bounded schema1, explicit caller task, up to8 source range/symbol selections,4 convention ranges, optional bounded overview and explicit CMake/CTest advisory plan. Existing parser/native inspectors and Windows workspace pins; exact line ranges require available full-file hash and requested boundaries, lexical definitions retain raw fingerprints, ordered roles/diagnostics and explicit incomplete/omitted counters. Fixed disjoint read reservations min(4 MiB, aggregate/selection count), child output cap128 KiB with task/envelope reserve; no implicit collection, executable request, write authority or data transfer. Tests in existing planner fixture cover exact source and definition evidence, conventions/overview, focused test equality, deterministic packaging, missing planner and full fallback, traversal, read/output caps, strict schema and executable selector refusal. Debug CLI/CLITests build succeeded, focused CTest3/3 passed (22.66s), exit0. Actual live REF-10 handoff: BuildSelection.cpp lines1–60, AdviseInspection definition, README lines1–12, CLI/include overview, actual Debug File API/CTest inventory. 5/5 complete, 483513 reported child read bytes,20 MiB reserved within32 MiB cap, focused8/31 registered tests, every native field matched separately executed observations. Seven alternating paired Debug trials median341.7035 ms separate vs324.8635 ms package (4.93% lower),5 process starts ->1, package32333 bytes vs31633 separate (+2.21%, task/roles/framing). Retained out/benchmarks/ref09-context-debug-20261203-014304.{request,package,benchmark}.json plus corresponding inventory. Tracked diff check exit0. Explicit selection only; no automatic semantic relevance ranking or secret detection, no atomic snapshot, persistent-session support or delivery to Codex; no actual test run as part of planner. Release/full qualification pending. Existing u8path deprecation warnings remain. No commits, D3 apply or protected host activation. Next REF-10 dependency/test selection refinement using the retained package as starting evidence, refreshing identities before changes and keeping conservative full-qualification fallback.

## REF-10 - Explainable dependency and test selection (2026-12-02)

Refined native C++23 BuildSelection.cpp; bounded reverse adjacency traversal, direct source owners, affected-target dependency explanations, selected-test mapping/ordering explanations, supported target type validation, duplicate evidence path/property refusal, raw BLAKE3 evidence manifest identity. CTest DEPENDS array support (confirmed actual CTest JSON shape on disposable fixture), conservative connected prerequisite/dependent closure, missing/self/duplicate/cyclic dependencies refuse focused plan, other unsupported properties/headers/configuration retain full fallback. Outside-build executable artifacts excluded from test mapping while retaining target dependency edges; initial live plan rejected legitimate root launcher, corrected and verified live. Existing cmake-advisory-v1 additive fields, explicit fresh configuration/full qualification, no execution authority. CLITests covers deterministic evidence identity, raw-byte change/restoration, direct ownership, prerequisite/dependent closure, cycle/missing/self/duplicate properties, fallback. Initial focused 3/3 passed 22.69s; final after launcher mapping correction Debug CLI/CLITests compiled, focused3/3 passed22.90s. Live actual Debug File API and regenerated CTest inventory: BuildSelection.cpp owned by BootstrapForge.CLI.Core, unchanged 8/31 focused tests (74.19% fewer initial tests),65 evidence files/401321 bytes,1 external executable excluded, seven deterministic invocations median299.6321ms,4802 output bytes, evidence digest 2caa5fc23322183cb393703d06409a016f5329631eae51c406284fce6bd3bd33. Synthetic copy of inventory adding prerequisite BootstrapForge.ReconciliationIntegrationTests expanded8->9; actual registrations unchanged, header fallback verified. Retained out/benchmarks/ref10-plan-debug-20261203-014941.{plan,dependency-plan,benchmark}.json and corresponding real/synthetic inventories. Independently rebuilt exact eight reviewed test build targets, actual eight focused CTest tests passed8/8 in34.93s, build and CTest exit0, logs ref10-focused-{build,ctest}.log. Tracked diff check passed. No measured end-to-end speedup against full regression; evidence digest does not establish freshness/completeness or include source bytes; header/include graph and runtime/fixture semantics remain conservative fallback. Release/full project regression pending, existing u8path warning remains. No commits, D3 apply, or protected host activation. Next REF-11 profile-driven memory/allocation and lexical scanner refinement; benchmark equivalence, retain negative results.

## REF-11 - Lexical scan and allocation optimization (2026-12-02)

Native C++23 CppSymbolCandidates.cpp now reuses line and token storage per scan, uses bounded direct character access in hot loops, skips tokenization for masked lines lacking an exact-name query while preserving all masking/length checks, and shares discovery and extraction mask construction in one pass. Original candidate grammar, raw byte boundaries, directive/splice markers, malformed/incomplete-state refusals and native read/hash semantics retained. Saved pre-change Debug executable and baseline data under out/benchmarks/ref11-before-*; paired benchmark runs old and new binaries against identical current source (not comparing different revisions of scanned input). Nine alternating pairs per case: full CLI/src symbols 241.896->118.4723 ms (51.02% elapsed reduction), exact ExecuteDelegatedEdit lookup 200.8334->45.3574 ms (77.42%), IsPreparationPath extraction 76.3782->16.4934 ms (78.41%), ExecuteDelegatedEdit large-file extraction 173.0384->27.3159 ms (84.21%). Exact stdout equality and success on every pair, respective output bytes 83647/1122/2381/12276; report out/benchmarks/ref11-lexical-debug-20261203-015552.json. Initial focused CTest3/3 passed22.82s; added permanent exact-query/full-discovery candidate equivalence (10 names incl masked and absent), unrelated overlong-line limit and extraction refusal regressions. Final Debug CLI/CLITests build and focused CTest3/3 passed22.99s, exit0. Retains full masked extraction copy bounded4MiB, no measured allocation counts or peak RSS; structural allocation savings only, no semantic parsing expansion. Compact serializer overhead and Release performance remain pending for later qualification. Existing u8path deprecation warning remains. No commits, D3 apply or protected host activation. Next REF-12 component hardening/cleanup: investigate intermittent reconciliation assertions with existing diagnostic evidence; automated watchdog regression, review new protocol/resource boundary cases, full build readiness.

## REF-12 - Protocol hardening and reliability regression (2026-12-02)

Reviewed reconciliation fixture/assertion, managed session watchdog and mixed response decoder. Debug CLITests repeat until-fail:3 passed all three consecutive executions (22.49/22.59/22.49s, total67.58s); retained out/benchmarks/ref12-reconciliation-repeat.log. Earlier intermittent reconciliation failure not reproduced; cause remains unconfirmed, no assertion relaxation or claimed fix. CompactInspectionResponse.cpp adds bounded whole-document preflight before serialization/copy (depth32,250000 nodes,8 MiB lower-bound bytes, followed by exact serialized cap), and validates ordinary fallback row structure/order/types as well as compact rows. New regressions for malformed ordinary order, overdepth and oversize. This is parsed representation validation, not raw parser bounds, evidence trust or exact heap accounting. Added native C++23 Windows InspectionSessionProcessTests.cpp and CMake fixture script, registered CTest #32, actual dedicated CLI child with parent-owned pipes, kept-open stdin idle/partial timeout exit124, normal read-only frame, clean close, denied mutation/EOF. Debug configure and CLI/CLITests/new process test build passed; final focused CTest4/4 passed33.42s, including process test10.20s, exit0. Longer request/lifetime deadlines not separately forced. Tracked diff check0; directly checked changed/new codec/test/script files for trailing whitespace, zero findings. Existing u8path and configure warnings remain; no commits, D3 apply or protected host activation. Next REF-13: full Debug and Release build/32-entry CTest, comparative native benchmark target, report actual measured timings/bytes/peak child working set where available, preserve limitations and negative measurements. Full regression and Release qualification pending.

## REF-13 - Final comparative qualification (2026-12-02)

All REF-01–12 changes qualified together. Full CMake configure and full Debug/Release builds including GUI, runtime and launcher succeeded. Debug CTest 32/32 in 53.84 s; Release 32/32 in 32.56 s; all exit0. Earlier intermittent reconciliation issue was not reproduced; root cause not established. Native AgentWorkflowBenchmarks compiled and executed in both configurations with seven alternating paired samples per arm, same synthetic 12-file/422288-byte/768-candidate fixture as OPT-11, fixture unchanged, ten paired workloads plus one synthetic planner correctness check per configuration. Reports and build/configure/ctest/benchmark logs retained in out/benchmarks/ref13-{debug,release}-*. Standardized elapsed reductions Debug/Release: compact tree 0.73/1.03%, batch stat 83.43/87.60%, parallel batch 4.97/7.32%, compact search -1.20/8.22%, symbol lookup -17.74/1.93%, guarded preparation 13.41/-1.89%, overview 18.59/32.73%, caller-baseline incremental index -45.65/-7.48%, unchanged delta 12.99/39.50%, v1 persistent session 83.78/92.25%. Corresponding output reductions both configs: 37.44,20.38,-1.18,27.48,11.71,56.87,1.69,0.08,98.35,-5.12 percent. Negative results retained. Synthetic planner 1/2 tests recommended, Debug25.767 ms/Release21.6743 ms, 1338 output bytes each; no build-time savings inferred. Current Release optimized-arm median peak child working sets MiB: tree5.82,batch5.92,parallel6.29,search8.66,symbol5.82,prepare5.81,overview6.65,index7.05,delta6.38,session6.07; historical OPT-11 corresponding 5.31,5.42,5.79,8.62,5.30,5.29,6.50,6.62,5.70,5.57. Working sets are maximum per child, not aggregate process memory or allocation counts. Most increased modestly; no global memory reduction claim. Historical comparisons across runs are descriptive, not controlled old/new binary pairs. REF-03–11 feature-specific live measurements remain separately retained; final native standardized harness exercises legacy workflow baselines and does not independently rebenchmark every new v2 feature. Git diff --check exit0 (tracked only; CRLF normalization warnings). Known compiler/configure/Qt deployment warnings and clean-machine GUI launch qualification remain outstanding. Idle/partial-frame watchdog qualified; 30s request/120s lifetime not separately forced. REF initiative 13/13 complete for scoped implementation and qualification; not production agent-host activation, not actual D3 guarded edit delivery, not Codex integration completion. No commit made. Next: revalidate staged D3 proposal and exact review against current source, then separately qualify real protected host/agent transport and ownership/account boundaries before activation and resume Engine work.

## AGX kickoff / AGX-01a - Exact retained-review revalidation (2026-12-02)

User approved AGX-01–10 alongside D3/host integration. Roadmap and acceptance gates in docs/AgentExperience.md; concise continuity checkpoint docs/AgentResume.md. Added native C++23 dry-run --agent-handoff --compare-review <prior-report>: bounded 1 MiB prior binary report, no BOM/NUL, existing strict review parser, exact ordered review and full handoff value comparison including raw proposal and null identities. Advisory only; mismatch withholds handoff, nonzero plan-validation result; approval still required. Source guard failures may precede comparison. Tests cover matching, changed proposal/hash/ID, duplicate keys, oversize/missing evidence, invalid command use. Initial compilation/argument validation issues (ambiguous JSON/string_view equality in test, generic inspection-option classification) corrected. Debug and Release CLI/CLITests compiled; focused CTest3/3 each,22.78s/10.06s, exit0. Logs out/benchmarks/agx01a-{debug,release}-{build,ctest}.log. D3 original proposal and compact/full/handoff reports copied byte-for-byte from temp to out/agent-handoffs/d3-response-20261202; verified SHA256 copies. Actual fresh comparison Debug and Release matched retained exact template, plan 35a517556ec3710a8fb0e6f2db343dc52d508012c0cbecef83aa270bdfd1cc1c, no workspace source changes by dry run, approvalRequired true, journal absent. Retained agx01-revalidated-{debug,release}.json. Tracked diff check0; new docs not covered. New full regression pending; no commit, actual D3 apply, protected host activation or Codex delivery. Next AGX-01b: real reviewed D3 journal-backed application using existing trusted approval boundary, then journal and exact proposed fingerprint verification and tests. If trusted approval channel unavailable, preserve staged evidence and proceed with bounded read-only native client qualification; do not fake terminal approval. AGX-01 overall remains in progress. Markdown continuity record is initial orientation only, not native persistent knowledge implementation or authority.

## AGX-01b approval gate / AGX-02a native inspection client (2026-12-02)

Remote PowerShell confirmed stdin/stdout redirected, D3 journal absent. Existing interactive gate cannot be satisfied by this connection; no apply attempt, no simulated consent. Durable out/agent-handoffs/d3-response-20261202/ReviewAndApply.cmd prepared for owner local use: fresh exact retained-review comparison before normal interactive apply with existing reviewed plan fingerprint and exact journal leaf. Not launched. D3 remains pending. Proceeded with AGX-02a: native C++23 public InspectionClient.hpp/.cpp in CLI.Core, typed inspection operation enum, validated bounded finite batch, read-only option allowlist, fixed scope, 63 requests plus close, <=4 KiB frame, 64 MiB aggregate read reservation, <=256 KiB response/4 MiB aggregate. Windows direct CreateProcessW explicit executable, restricted inherited handles, retained child process, bounded one-at-a-time transport, strict duplicate/depth/event checks, ordered ID and operation/authority flags validation, clean close and exit, retained prior results on failure, no automatic replay. Trusted child watchdog and 32s response deadline; synchronous small writes and process launch do not independently guarantee hard parent deadlines against a hostile executable. No executable provenance proof, authentication, host activation, connector or standalone adapter yet. Extended existing InspectionSessionProcessTests (no extra CTest entry) with actual native mixed/stat/read equivalence, cache/reconnect, invalid operation/option/budget and missing executable refusal, transport vs inspection failure. Initial Debug focused run 2/3 passed; fixture incorrectly requested a single-file index where native index requires directory. Corrected fixture, no production policy weakened. Final Debug and Release configured/compiled, focused3/3 each (33.06s and20.72s), exit0; logs out/benchmarks/agx02a-{debug,release}-ctest.log. D3 source and journal not modified. New full regression pending. Next AGX-02b bounded standalone read-only agent adapter using typed API, with practical live benchmark/connector interface design; D3 can be resumed after trusted local approval, and verify journal and exact targets before considering complete.

## AGX-02b - Standalone bounded inspection adapter (2026-12-02)

Added native C++23 Windows CLI/src/InspectionAdapterMain.cpp, BootstrapForgeInspectionAdapter target beside CLI. Strict bounded stdin schema1, typed single/mixed selections, optional quotas, duplicate/unknown/oversize rejection, sibling CLI from actual module path, native finite client, one response envelope retaining native result values and transport vs native-exit outcome, no mutation/connector/host authority. Extended existing InspectionSessionProcessTests.cmake via CMake target dependency and adapter executable argument (32 tests remain); real success, missing-file partial, invalid schema/options/mutation/budget/id/compact/oversize and whole-batch refusal checks, fixture source preserved. Initial Debug CTest2/3 passed because multiline CMake edit did not match and adapter argument absent; corrected registration and dependency, rebuilt. Final Debug and Release configure/build exit0, focused3/3 each (33.61s/20.65s); logs out/benchmarks/agx02b-{debug,release}-{configure,build,ctest}.log. Live benchmark initial Debug comparison used serialized range objects with differing key order and failed; optional benchmark script blocked by PowerShell execution policy, left policy unchanged. Inline Release seven paired trials, eight stat/read operations across four actual project files: direct113.3289ms vs adapter173.7436ms (+53.31% time),8->2 process starts,8677->10895 response bytes (+25.56%), verified source hashes/size/range fields/status/completeness. Retain negative timing and output results; adapter convenience not demonstrated speedup. Report out/benchmarks/agx02b-adapter-release-20261203-025353.{request,response,benchmark}.json; optional unexecuted script out/benchmarks/agx02b-live-benchmark.ps1. Tracked diff check0, new file not covered. D3 journal absent, no apply or host activation, no commits. Adapter requires caller EOF/deadline and trusted siblings; installation deployment, actual connector and protected host qualification remain open. Next AGX-03a versioned bounded persistent project knowledge records/validation and AGX-08 continuity support; retain AGX-02 connector/host gates as pending, optimize client response polling using measured evidence later. Full regression pending.

## AGX-03a - Bounded persistent project knowledge (2026-12-02)

Added native C++23 Windows BootstrapForgeKnowledge executable (CLI/src/ProjectKnowledgeMain.cpp), fixed docs/AgentKnowledge.json schema1 reader using existing pinned workspace and no-follow source reads. Exact bounded schema, six record kinds, explicit origin/date/revision, duplicate/unknown/unsafe reference and self-reference rejection, 64 records/64 unique paths/4 references each, 256 KiB manifest, 2 MiB per evidence file/8 MiB aggregate read charge, dedup repeated evidence. Report contains manifest BLAKE3, per-reference current raw BLAKE3 and matched/changed/unavailable state, aggregate unreferenced state, explicit false claimTruthVerified/originAuthenticated/approvalAuthority/atomicSnapshot and requiresFreshVerification. Exit8 for valid but unmatched/unreferenced, not transport failure. Added CTest #33 ProjectKnowledgeTests, actual CLI fixture fingerprint, dedup exact charge, same-size change, missing evidence, unreferenced, traversal/protected/absolute/self references, duplicate JSON/record IDs, invalid date, unknown approval field, oversize, manifest unchanged. Debug and Release configure/build exit0, focused2/2 each (0.44s/0.32s), logs out/benchmarks/agx03a-{debug,release}-{configure,build,ctest}.log. Seeded actual docs/AgentKnowledge.json revision1 without overwrite: eight records across architecture, conventions, historical qualification/adapter benchmarks, D3/host blockers, knowledge policy and Engine continuation. Native Debug live report: 7 matched, 1 deliberately unreferenced, 11 distinct attempted files, 66359 evidence bytes charged, 8363 manifest bytes, raw manifest digest 1f13eb5f6aaeef3940e11fd96d668b0180f72c95a710e921113f7a868c6512e7; report out/benchmarks/agx03a-knowledge-20261203-030227.json. Caller-maintained JSON, no native write/history, claim validation or credential detection; no authority. Next AGX-03b revision-safe knowledge update workflow and AGX-08 compact resume view; full regression/installation/connector/host and actual D3 apply remain pending. No commits.

## AGX-03b - Revision-safe knowledge transition preparation (2026-12-02)

Native C++23 ProjectKnowledgeMain.cpp now supports bounded --prepare-update request with exact expected manifest BLAKE3 and 1–8 additions. Preserve prior record values/order, increment revision, validate full candidate, fresh match all new evidence with dedup and existing budgets. Optional explicit same-kind supersedes backward link, nondecreasing date, no forks; reader reports active/superseded separately from evidence state. Generate raw whole-manifest exact guarded edit proposal with original/proposed/proposal hashes; no file mutation or authority. Regression checks matching native guarded dry run including exact proposal digest, stale identity/proposal rejection, wrong kind/missing predecessor/date/duplicate ID/unreferenced/changed/missing evidence/fork rejection and historical state. Initial compile ambiguous JSON/string comparison fixed. Initial fixture CMake text-mode line-ending conversion and legacy variable policy caused test failures; explicit LF fixture output and CMake3.28 policy corrected without weakening checks. Final Debug/Release focused CTest2/2 each (0.65s/0.53s), build exit0; logs out/benchmarks/agx03b-{debug,release}-{build,ctest}.log. Live actual revision1->2 transition prepared with two additions, eight preserved records (independent field/evidence comparison), four new evidence files/28946 bytes, original BLAKE3 1f13eb5f6aaeef3940e11fd96d668b0180f72c95a710e921113f7a868c6512e7, proposed 3b29e9bf1754eb3249d872c85a98d37d2f8b09106d45095a20b810e015f75d34, proposal 06e51cd64e32142ac4e7b680ffaa1b9b4b111688824afe8d8e0ca9c75dbd7f67; guarded dry run exact match plan b03ecf09a405a0844f2e6903dfcb5f08ca67ad4960acb75b7bd00852fb16b12b, approvalRequired true, workspaceChanged false. Two earlier live stdin attempts refused at encoding/size boundary, exact cause unconfirmed; BOM-free file redirection succeeded. Retained request/transition/proposal/handoff at out/agent-handoffs/agx03b-knowledge-revision2. Actual manifest unchanged at revision1. No native publication, no journal, no commit or D3 application. Tracked diff check0 (new files not covered). This is cooperative history, not tamper-proof storage, and evidence is not pinned across review/application. Full regression pending. Next AGX-04a bounded source relationship mapping, with AGX-08 compact recovery view later; retain staged knowledge and D3 approval gates separately.
