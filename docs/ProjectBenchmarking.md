# Project benchmarking — PB-01 and roadmap

BootstrapForgeProjectBenchmark is a Windows C++23 trusted-local execution utility, separate from BootstrapForgePerformance (inspection workflow advice). The first implementation is a paired executable comparison runner; it does not run automatically, change a managed project, invoke a shell, grant edit/launch authority, or integrate with the protected host.

## Build and invoke

Build target BootstrapForgeProjectBenchmark in the desired Debug or Release configuration. Example (PowerShell; replace executable paths with explicitly selected, trusted retained builds):

    & 'C:\EndlessProjects\BootstrapForge\out\build\vs2022-release\bin\Release\BootstrapForgeProjectBenchmark.exe' --workspace 'C:\EndlessProjects\EndlessEngine' --baseline 'C:\Benchmarks\baseline.exe' --candidate 'C:\Benchmarks\candidate.exe' --label 'Adaptive scheduler' --configuration Release --samples 7 --timeout-ms 30000 --regression-percent 10 -- workload-argument

The workspace is the child working directory. Both arms receive the same argument vector and inherited environment; -- ends runner options. No shell interpretation or automatic discovery. Use only locally trusted executables and dependencies; the process runs with the caller's permissions. Do not pass credentials in arguments; arguments and absolute paths appear in the report. The configuration label is declared, not inferred from the executable.

Sample count is odd 3–21 (default 7); per-sample deadline 100–120000 ms (default 30000); total declared deadline budget including warm-ups at most 600000 ms. This budget is the sum of declared per-sample deadlines, not a hard end-to-end time guarantee; hashing, cleanup and other setup may add time. Two warm-ups are excluded from statistics, then alternate arm order. An explicit sample capture limit of 1 MiB combined stdout/stderr is enforced through separate drained pipes. Binaries are limited to 128 MiB each, hashed with BLAKE3, and their canonical leaf file handles held open without write/delete sharing. Explicit canonical drive paths reported by Windows as fixed or removable only; canonicalization may resolve links. This is not a storage-backend attestation. Namespace ancestors, DLLs, inputs, machine configuration and environment are not pinned or attested. Trusted caller must keep those comparable. Image identity observation is not a protected launch identity guarantee.

Windows restricted handle inheritance (NUL stdin, stdout and stderr only) and suspended launch followed by assignment to a kill-on-close job with active process limit one. No descendant process workload in PB-01; no sandbox or privilege reduction. A trusted benchmark can still modify files or access network and other resources under the current account. Timeout, nonzero child exit, capture overflow, missing measurement, launch refusal and output mismatch fail closed. Assignment failure requests termination of the suspended process; other exceptional paths close the job. Both paths check the root process is signaled within five seconds, reporting a distinct unconfirmed-cleanup refusal if not. This does not establish universal cleanup or adversarial containment.

## Report

One JSON line, format project-benchmark-v1, stdout. Exit 0 qualified equivalence (no detected threshold regression); 8 qualified equivalence with wall-time regression; 2 refused; 7 unexpected failure. Successful reports include executable identities, label, arguments, workspace, configuration, all raw pairs and medians. Refused reports intentionally contain no successful comparison. Every warm-up and sample must exit zero and produce the same nonempty stdout length and BLAKE3 digest. Stderr is separately hashed and counted, not a correctness gate. The workload must emit meaningful deterministic correctness output, rather than timings or random data; equality is not an independent correctness oracle.

Wall time is launch attempt to observed root-process exit, including launch/polling overhead up to exit observation but excluding final pipe drain and hashing; OS process user/kernel CPU accounting can be zero for very short runs. Peak working set is root-process resident working set, peak commit is Windows peak pagefile charge, neither is allocation traffic. GPU, true allocations, function-level sampling and process-tree aggregation are not yet implemented. Wall change is (candidate median / baseline median - 1)*100. Regression requires median change at least the specified percent (1–100, default 10) and at least 80% of pairs slower; absence of detection is not proof of no regression. No autonomous selection or approval. Run isolated on comparable hardware; archive output JSON and retained artifacts independently. Small timing differences, especially at timer granularity, are not meaningful.

## Development queue

- PB-01 — Native local runner, deterministic equivalence, paired measurements, CPU time and peak root memory, wall regression flag, process limits. First implementation.
- PB-02 — Versioned project benchmark manifest/catalog with explicit owner-approved workload definitions, typed parameter sweeps, exact workload/input/toolchain identities, expected oracle output and result normalization. Separate correctness values from declared in-process metrics (allocation calls/bytes, phase timings, simulation steps, GPU timestamps); validate metrics and units, bound reports, record provenance.
- PB-03 — Durable baseline store and comparisons with compatibility gates, retention and export; statistical uncertainty and configurable per-metric budgets/regression thresholds; no silent baseline promotion.
- PB-04 — Explicit trusted build/workload process-tree support with job accounting, CMake/CTest integration, build/compilation diagnostics, bounded execution and reviewed transport; no expansion of protected-host privileges.
- PB-05 — Optional platform profiling backends (ETW/WPR and sampled CPU call stacks, allocation tracing, GPU adapters such as supported DXGI/ETW or vendor tooling). Detect capabilities and refuse unsupported metrics instead of fabricating. Separate instrumentation overhead from performance comparisons.
- PB-06 — Managed project integration for Endless Engine, Observatory, Decypher, Forge; scalable workload matrices, AI-readable qualification, reports/dashboard and explicit regression gates. UI and distribution packaging after CLI contracts qualify.

Keep previous Endless Engine EE-146G.3a queued; project profiling should support, not replace, independent physics qualification and distance-primary fidelity.

## PB-02a: reusable structured workload catalog

Catalog mode is explicitly selected with exactly five options (no command-line overrides or trailing argument vector):

    BootstrapForgeProjectBenchmark.exe --workspace ABS --baseline ABS.exe --candidate ABS.exe --manifest relative/catalog.json --case CASE_ID

Both images are still selected explicitly by the caller. The workspace is the child working directory. All catalog paths are bounded, safe ASCII workspace-relative paths; the existing pinned source reader refuses unsupported, reserved, reparse or aliased paths. Read-only observations of the manifest and references are repeated after all measurements, not held pinned across execution. Changes that are restored before the final observation are not detectable. No launch approval is supplied by a catalog.

Example catalog (replace the two example digest strings with actual BLAKE3 values from BootstrapForgeCLI stat --hash --json):

```json
{
  "format": "project-benchmark-catalog-v1",
  "configuration": "Release",
  "toolchain": "MSVC x64 C++23 /O2",
  "references": [
    {"path": "benchmarks/frame.cpp", "role": "workload", "blake3": "REPLACE_WITH_ACTUAL_DIGEST"},
    {"path": "benchmarks/toolchain.txt", "role": "toolchain", "blake3": "REPLACE_WITH_ACTUAL_DIGEST"}
  ],
  "argumentTemplate": [{"parameter": "bodies"}],
  "metrics": {
    "allocationBytes": {"kind": "uint64", "unit": "bytes"},
    "transactionMilliseconds": {"kind": "number", "unit": "ms"}
  },
  "cases": [
    {"id": "small", "label": "100 bodies", "parameters": {"bodies": 100},
     "expectedCorrectness": "verified 100 bodies", "samples": 7,
     "timeoutMilliseconds": 30000, "regressionPercent": 10}
  ]
}
```

Each child writes one JSON object to stdout (surrounding JSON whitespace is accepted):

```json
{"format":"project-benchmark-result-v1","correctness":"verified 100 bodies","metrics":{"allocationBytes":12345,"transactionMilliseconds":0.125}}
```

The expected correctness string must match exactly on both warm-ups and every sample. Metric values may vary between samples and arms. All declared metric names must occur exactly once, without extras. Duplicate JSON keys, unknown fields, invalid UTF-8, oversized or deeply nested documents, missing references, stale digests and invalid schema/values refuse the experiment. The source and result documents are each limited to 64 KiB, 8 levels and 12000 parse events. At most 32 cases, 16 metrics, 16 parameters and 8 reference files (16 MiB combined); at least one workload and one toolchain reference. Optional input references identify workload inputs. Toolchain text and reference contents are caller declarations, not an attestation of the compiler or dependency closure. References are matched before and after the experiment. Executable bytes are separately identified and leaf handles retained as in PB-01.

Each argument-template entry is a literal nonempty string or an exact parameter placeholder. Parameters may be unsigned integers through 1 billion, booleans, or bounded nonempty strings. They are converted to one argument each, never interpreted as shell syntax. All parameters must be used. A selected case runs alone; caller-controlled iteration over cases permits a sweep without automatic execution of every manifest entry. Catalog options reuse PB-01's sample and deadline bounds. Cases are all structurally validated before any launch.

Metric kinds: uint64 (0 through 18446744073709551615, exact integer storage/medians; consumers must use a lossless uint64-aware JSON parser) and number (finite nonnegative numeric values up to 1e15, approximate binary64 (not exact decimal)). Units: bytes, count, ns, us, ms, s; bytes/count require uint64. Samples retain raw stdout and stderr digests and sizes, OS measurements, and typed declaredMetrics. The declaredMetricSummary records typed medians and units. The correctness result is an exact declared string, not a scientific oracle beyond the workload's independent assertions. Declared metrics are workload-supplied, not independently measured by the runner. The wall-time regression flag remains PB-01's rule; declared metrics do not yet gate regressions. No automatic instrumentation, GPU backend, or durable baseline promotion is implied.

The report identifies the exact raw manifest digest and selected case contract digest (BLAKE3 of compact sorted-key JSON produced by the C++ JSON library; array order is retained; case includes configuration, toolchain declaration, references, selected case, expanded arguments and metric schema). Formatting/object-key reorder or edits to an unselected case do not change selected-case identity. Changes to references or selected parameters do. Raw legacy mode remains unchanged. Structured success and regression reports use project-benchmark-structured-v1, with workload and declaredMetricSummary fields and correctness method exact_declared_correctness_string_and_zero_exit. Legacy success and regression reports and common refusal/error envelopes retain project-benchmark-v1. Readers must dispatch by format rather than assume the same correctness shape.

PB-02a supplies the reusable catalog/result foundation and explicit per-case execution. PB-02b: batch/sweep orchestration with total experiment bounds, stronger baseline/candidate build and environment provenance, reusable C++ metric emission adapter, optional richer correctness/oracle result formats (without weakening exact checks), and canonical report/compatibility validation prior to PB-03.

## PB-02b: explicitly selected sweeps and standalone result emitter

Run two to eight distinct catalog case IDs in caller-selected order (comma-separated, no spaces, no implicit run-all):

    BootstrapForgeProjectBenchmark.exe --workspace ABS --baseline ABS.exe --candidate ABS.exe --manifest relative/catalog.json --cases small,large

Every case is validated before launch; the catalog bytes must match across the initial selections. The runner preflights both command lines, all reference observations, the total declared deadlines (maximum 600000 ms including warm-ups), total child starts (maximum 128 including warm-ups), and a conservative output reservation (maximum 2 MiB). The sum of the per-child 1 MiB combined capture limits is also reported. Neither deadline sum nor capture reservation is a hard machine-level resource quota. Final serialized case and aggregate sizes must fit their reservations. Both executable leaf handles remain open across the entire sweep. Evidence is re-observed before and after each selected case and before aggregate publication, not pinned continuously. Each case retains its independent warm-ups and alternating pair order. Cases execute sequentially. Refusal aborts without any successful partial reports; a per-case refusal includes its ID and count of previously completed cases. Earlier trusted child side effects are not rolled back. The report is project-benchmark-sweep-v1, with complete project-benchmark-structured-v1 case reports, common executable identities and budgets. Exit 8 means at least one case detected a wall-time regression, exit 0 means all cases qualified with no detected regression, exit 2 means refusal. The legacy common refusal and failure envelope is unchanged. Per-case and legacy modes remain compatible.

### C++23 emitter

Copy or include CLI/include/BootstrapForge/CLI/ProjectBenchmarkResult.hpp. This self-contained standard-library header requires no linking to BootstrapForge or external JSON library. It emits the existing project-benchmark-result-v1 child protocol; it does not instrument processes or measure values itself.

```cpp
#include <BootstrapForge/CLI/ProjectBenchmarkResult.hpp>
#include <iostream>

// After performing and independently checking the workload:
BootstrapForge::Benchmark::Result result("verified 100 bodies");
result.Counter("allocationBytes", std::uint64_t{12345});
result.Number("transactionMilliseconds", 0.125);
std::cout << result.Serialize() << '\n';
```

Supply exact expected correctness text from independent assertions; do not emit a success string on failure. The emitter validates nonempty UTF-8 correctness (maximum 4096 bytes, rejects ASCII controls/DEL, invalid code points and encodings), metric identifiers (1-64 ASCII identifier characters), duplicate names, maximum 16 metrics, signed negative counters, and finite nonnegative binary64 numbers through 1e15. Counter accepts integral values at most 64 bits, excluding bool; floating counters are not accepted. Quotes/backslashes are escaped, metric keys sorted deterministically, numbers rendered with locale-independent round-trip precision; uint64 counters are exact in the wire document. At least one metric is required; Serialize builds and bounds the complete string before the caller writes it. Invalid inputs throw standard exceptions; allocation/stream failure must be handled by the workload. Child metric units/types and completeness are checked by the runner against the catalog, not inferred by the emitter. The emitter does not override allocators, intercept timings, or claim the provenance of a submitted value. Serialize outside timed regions where possible.

Next: PB-02c canonical report validation and compatibility/provenance gates before PB-03 durable baseline promotion; PB-04 process-tree/build benchmarking; PB-05 optional profiling; PB-06 project integration.

## PB-02c: offline report validation and historical comparison

No workload is launched in these modes. Select an absolute local workspace and explicitly named safe ASCII relative report paths:

    BootstrapForgeProjectBenchmark.exe --inspect-report reports/run.json --workspace ABS
    BootstrapForgeProjectBenchmark.exe --compare-report reports/prior.json --workspace ABS --against reports/later.json --case small --metric allocationBytes --direction lower --threshold-percent 10 --accept-unverified-environment yes

Append --metric-source process to compare OS-observed wallMilliseconds, cpuMilliseconds, peakWorkingSetBytes or peakCommitBytes rather than a declared catalog metric. The default source is declared. Both reports are bounded pinned-read observations (2 MiB each), identified by BLAKE3 of exact bytes. No report is modified or promoted. The audit accepts complete structured-v1 or sweep-v1 qualified/regression reports, not legacy raw-output success, refusal or failure reports. It checks exact field shapes, duplicate keys, JSON bounds, image/digest shapes, selected contract fingerprint, parameters/arguments, expected correctness declaration, sample counts/order/exit, output size and digest shapes, numeric ranges, metric schema, exact uint64 medians, CPU sums, binary64 summary consistency (8 machine-epsilon relative tolerance), wall regression rule and aggregate case identities/budgets/status. It cannot independently establish that a child actually ran, that the reported measurements or stdout hashes correspond to observed events, or that the referenced files remained unchanged. Historical references are recorded claims, not re-opened paths in audit mode. Argument-template expansion cannot be reconstructed from the historical selected contract alone. Warm-up measurements are not retained in these report versions.

Historical comparison validates both full documents, then compares the candidate arm of the selected case. Requires equal selected case fingerprint, configuration, recorded workspace, logical processor count and measurement scope. Structured and sweep envelopes may be compared when their selected inner case matches. The original report schemas do not record historical runner binary identity or complete machine/environment provenance; the explicit acknowledgement is mandatory. Matching fields do not establish identical hardware, compiler, runtime, environment or dependency closure. Different candidate image hashes are permitted and displayed. Explicit direction and 1-100 percent threshold required; a median change is not a statistical significance test. Recompute medians from raw samples; use exact uint64 subtraction and an overflow-free integer threshold ceiling for byte/count metrics, no rounded percentage for counters. For binary64 metrics percentage is approximate, null when old median is zero or the ratio is not finite. An adverse change from zero triggers the threshold; unchanged values never trigger. Return 8 for an adverse change meeting the selected threshold, 0 for validated/compared otherwise, 2 for refusal. No baseline approval or historical storage is implied.

Next: PB-03a explicit durable baseline admission/promotion with independent report validation and explicit retained provenance; preserve current offline formats and require stronger environmental/runner evidence before automatic policy gates.

## PB-03a: explicit append-only baseline storage

Use a dedicated, already existing ordinary directory directly inside an absolute local workspace. The store name is a safe ASCII leaf (maximum 64 characters); no reserved, nested, aliased or reparse path is accepted. Create a new empty store for each selected workload contract. Do not point this command at a general-purpose directory. The runner does not create stores automatically.

    BootstrapForgeProjectBenchmark.exe --baseline-list benchmark-history --workspace ABS
    BootstrapForgeProjectBenchmark.exe --baseline-promote benchmark-history --workspace ABS --report reports/run.json --case small --expect-head none --expect-report REPORT_BLAKE3 --accept-unverified-environment yes
    BootstrapForgeProjectBenchmark.exe --baseline-compare benchmark-history --workspace ABS --against reports/next.json --expect-head RECORD_BLAKE3 --metric allocationBytes --direction lower --threshold-percent 10 --accept-unverified-environment yes

Obtain REPORT_BLAKE3 with --inspect-report. For subsequent promotion use the exact head digest returned by --baseline-list rather than none. --baseline-compare defaults to workload-declared metrics; append --metric-source process for OS metrics. Comparison never promotes. The selected case is the stored head's case. Both candidate images may differ but the case fingerprint, recorded workspace and logical processor count must match; configuration and metric scope are included in the selected contract/report validation. Only selected qualified (not regression_detected) cases are admitted. Duplicate immediate report promotion is refused. Every record is revalidated on list/compare/promote. The original report may be removed independently after admission because the exact raw JSON bytes are retained in the record, not a reserialized report. Admission verifies the explicitly expected report digest before publication.

The store is an append-only contiguous sequence revision-1.json through revision-16.json. Each record contains exact source report text and its BLAKE3, selected candidate/workload and declared metric schema, predecessor record BLAKE3 (none for first), the observed admitting runner executable identity and explicit unverified-environment admission policy. This is not the historical runner identity and does not attest to the report's actual execution. No automatic promotion, deletion or retention pruning. Up to 16 records, each capped at 2 * 2 MiB + 64 KiB encoded bytes, 32 MiB aggregate encoded history. Listing rejects gaps, extra files, unknown names, unsafe paths, corrupt records and broken predecessor chains instead of silently reverting. History is cooperative local storage, not a protected ACL or tamper-resistant ledger. A writer who can replace the whole history can rewrite the chain; preserve external receipts and known head digests.

Publication uses existing native pinned workspace/ancestor inspection and pinned source reads. The new record is prepared and validated before publication; a deterministic .pending leaf is reserved exclusively using CREATE_NEW; bytes are flushed and read back, then the same open handle is renamed to the next revision without replacement. The installed bytes are re-read and compared. A competing cooperative writer cannot replace an existing revision; it may be refused on observing an in-progress stage. The full-history read is not an atomic snapshot against arbitrary concurrent edits. No hostile-writer or universal power-loss durability guarantee. A failed or uncertain publication may leave a pending or installed artifact; the runner never deletes or recovers it automatically. Inspect the dedicated store and retained evidence before deciding any manual repair. A refusal is not proof that no filesystem mutation occurred. No execution, sandbox or protected edit authority is granted by these commands.

PB-03a storage qualification includes exact retained bytes, stale expected digests, explicit admission, preserved predecessors, corrupt/gapped/pending store refusal and real concurrent promotion contention. Fresh-run provenance sidecars and historical runner identity binding remain the next PB-03a.2 milestone; old reports retain the mandatory unverified environment acknowledgement. PB-03b then adds multi-metric regression policies and uncertainty summaries.

## PB-03a.2: opt-in fresh-run provenance envelope

Prefix the existing catalog or sweep invocation with --with-provenance. Raw executable mode is not supported by this prefix. The default legacy, structured and sweep output formats remain unchanged.

    BootstrapForgeProjectBenchmark.exe --with-provenance --workspace ABS --baseline ABS.exe --candidate ABS.exe --manifest REL --cases small,large
    BootstrapForgeProjectBenchmark.exe --inspect-provenance reports/run.json --workspace ABS

Successful and regression-detected fresh runs return project-benchmark-provenance-v1. Refusals retain the existing common error envelope. The wrapper stores exact compact inner report bytes and their BLAKE3, the observed runner image (module path opened and hashed, leaf held against write/delete sharing for the run), host observations sampled before and after, and redundant selected case, executable, manifest and declared toolchain/reference identities. Host observations include native architecture/processor level/revision, CPUID vendor and brand when available, active logical processors and groups, page size, total visible physical memory and Windows major/minor/build from RtlGetVersion. No hostname, user identity or environment-variable contents are collected. These are limited observations, not proof of physical hardware, continuous stability, complete OS patch state, compiler/dependency closure, CPU frequency, thermal state, machine load, power plan or environment equivalence. The executing module path observation is not a cryptographic attestation of mapped memory; parent namespace/dependencies remain outside the pinned leaf contract.

Offline provenance audit validates exact nested report digest, full report consistency, redundant case identities and host logical processor count, scope/authority flags and bounded schema. Report and envelope bytes are separately identified. Metadata other than cross-checked fields is a recorded claim; a writer can fabricate internally consistent evidence. The envelope digest must be pinned externally to detect subsequent changes. The output does not claim execution authentication or verified environment.

For admission use --baseline-promote-provenance instead of --baseline-promote, with the envelope digest (from --inspect-provenance) as --expect-report. For comparison use --baseline-compare-provenance and a later envelope. All other arguments, including --accept-unverified-environment yes, remain required as before. Version 2 baseline records retain the exact *envelope* bytes in reportBytes and its digest in reportBlake3, plus independently validated provenance metadata; inner report digest appears under provenance.reportBlake3. Version 1 records remain supported, and may be followed by a v2 record when the selected workload matches. Once a v2 head exists, downgrade to plain reports is refused for comparison or promotion. Two v2 records must have matching recorded host fields; matching runner-image identity is reported, not required, so deliberate runner upgrades are possible. The historical runner is distinct from the admitting runner. No automatic baseline promotion, deletion, authority or statistically significant regression claim. All original history count, per-record and aggregate storage caps remain in force; large provenance envelopes can exceed the record cap and will be refused before publication.

Next PB-03b: explicit multi-metric policy, retained raw sample uncertainty summaries, meaningful metric direction/threshold semantics and combined gate results; then PB-04 process-tree/build benchmarks, PB-05 profiling, PB-06 project integration.

## PB-03b: multi-metric historical regression policies

Use the opt-in provenance envelope and a version 2 baseline head. This command is read-only, launches no workloads and never promotes a baseline:

    BootstrapForgeProjectBenchmark.exe --baseline-policy STORE --workspace ABS --against REL --expect-report HASH --policy REL --expect-policy HASH --expect-head HASH --accept-unverified-environment yes

The expected report hash is the outer envelope BLAKE3 from --inspect-provenance, policy hash is the exact file BLAKE3 (BootstrapForgeCLI stat --hash --json), and head is the current record digest from --baseline-list. The policy itself binds that head and selected case identity. Example policy (replace example digest placeholders with the exact observed values):

```json
{"format":"project-benchmark-policy-v1","caseId":"bodies-1000","caseBlake3":"CASE_HASH","baselineHead":"HEAD_HASH",
 "runnerRule":"require_same","combination":"any_required_metric",
 "metrics":[
  {"name":"allocationBytes","source":"declared","kind":"uint64","unit":"bytes","direction":"lower","thresholdPercent":10},
  {"name":"wallMilliseconds","source":"process","kind":"number","unit":"ms","direction":"lower","thresholdPercent":10}
 ]}
```

The policy is bounded to 32 KiB, 1-20 unique (source,name) rules, strict fields, explicit lower/higher direction and 1-100 integer percent threshold. Every metric is required; unsupported names, schema/unit mismatch, duplicate rules or stale digests refuse the entire evaluation with no partial success. The four process metrics are wallMilliseconds, cpuMilliseconds, peakWorkingSetBytes and peakCommitBytes. Declared metrics must match the selected catalog schema. Both reports are validated, compatible case/host fields required. require_same demands matching recorded runner images; allow_different explicitly permits a recorded difference and reports it. Neither rule verifies environmental equivalence or execution authentication. Both input envelope digests and selected head must be explicitly supplied. No legacy baseline is silently upgraded. A policy comparison observes retained history, not a transactionally locked snapshot against a hostile writer.

For each rule, the candidate-arm median is compared between historical runs. Exact unsigned integer arithmetic computes the ceiling of prior median times threshold/100 and absolute delta, avoiding overflow. Binary64 timing/number metrics use approximate arithmetic. A nonzero adverse change from zero triggers; unchanged does not trigger. Improvements do not trigger regardless of size. Output includes min, max, median, sample count and median absolute deviation for each run, plus raw candidate samples, direction, threshold, delta and gate result. MAD is the median of absolute distances from the median; exact for uint64, approximate for binary64. These are descriptive statistics, not confidence intervals or statistical significance tests. Historical paired wall-regression flags are reported separately; the policy's aggregate status is determined only by its explicitly selected rules. Exit 8 means one or more adverse required metrics met threshold; exit 0 means none did; exit 2 refusal. No automatic acceptance, promotion, rollback or authority.

Next PB-04: explicitly trusted build and process-tree benchmarking, separately versioned measurement scopes, child job accounting and resource/termination qualification. PB-05 advanced profiling; PB-06 project integration.

## PB-04a: explicit trusted process-tree benchmarking

Use the raw exact-stdout mode with an explicit process-tree prefix:

    BootstrapForgeProjectBenchmark.exe --process-tree --max-active 8 --max-total 32 --workspace ABS --baseline ABS.exe --candidate ABS.exe --label tree-work --configuration Release --samples 7 --timeout-ms 30000 -- ARGS...

The active cap (2..16) is a Windows Job Object hard simultaneous-process limit. The observed total cap (active cap..64) is polled against job accounting, not a hard creation quota; transient bursts can exceed it before detection. Both include the root and any OS helper processes admitted to the job, not just application workers. Root starts suspended, assigned before resume, and only the three standard handles are inherited from the runner. No job breakaway permission is granted. Job kill-on-close is retained. No sandbox, protected privilege, arbitrary shell execution or complete containment of external side effects is claimed. The child runs as the caller. Nested jobs may refuse on assignment; there is no fallback to uncontained execution.

Tree mode drains bounded combined stdout/stderr (1 MiB) while polling job accounting and completion notifications. Root exit alone is not completion: observe zero active members and root exit, then finish draining both pipes within the sample deadline. For each admitted process, retain a query/synchronize handle using job notifications and active PID-list observations, verify membership, and check its actual zero exit code. Job notifications are best-effort, not a complete audit trail. An extremely short-lived or inaccessible process may disappear before a handle can be retained; refuse if the retained handle count does not equal the accounted total. Nonzero descendant exit, observed active-limit notice, accounted limit termination, total cap, capture overflow, timeout or incomplete observation refuses without a successful partial report. A creation attempt denied by Windows may not be visible to the monitor if its notification is lost; trusted workloads must propagate their own launch failures. On exceptional paths terminate the job, retain its handle and confirm zero active members plus root exit within five seconds or report cleanup unconfirmed. Kill-on-close remains a fallback. This does not guarantee removal of files or other external side effects.

The separate project-benchmark-tree-v1 report preserves raw exact stdout hash/length matching, alternating measured pairs and wall regression threshold. Each sample records wall time from launch attempt to observed zero active job processes and root exit (excluding final drain/hash), rootObservedWallMilliseconds, job aggregate user/kernel CPU time, rootPeakWorkingSetBytes, rootPeakCommitBytes and jobPeakCommitBytes from Windows PeakJobMemoryUsed. Job peak committed memory is not a summed peak working set and cannot be compared with root-only peak memory. observedProcessCount is the total admitted process count, including any helpers; process count and byte medians are exact uint64. Tree report scope and explicit limits are recorded. Legacy single-root and structured/sweep output remain unchanged. Tree mode is deliberately raw-only for this milestone: no structured catalog, provenance, historical admission or policy comparison. Existing offline validator rejects tree reports rather than treating different scopes as compatible. Tree build orchestration and qualified audit/provenance support follow PB-04b. Fast-process observation limitations must be considered for real compiler workloads.

## PB04b.1: separate tree/build audit and fixed-artifact incremental builds

Raw tree and build tree reports have an independent offline audit and comparison. They are still refused by the structured catalog validator and baseline store.

    BootstrapForgeProjectBenchmark.exe --inspect-tree REL --workspace ABS
    BootstrapForgeProjectBenchmark.exe --compare-tree PRIOR --workspace ABS --against LATER --metric jobPeakCommitBytes --direction lower --threshold-percent 10 --accept-unverified-environment yes

Both inputs must be complete internally consistent tree reports of the same format. The audit checks exact schema, command-line bounds, scope, capture and sample budgets, root <= tree timing, job CPU sums, exact process/byte medians, sample order, stdout oracle for raw tree reports, and regression threshold/status. Build reports additionally validate their embedded contract and canonical fingerprint. The historical raw contract digest is a recorded claim; its exact original file bytes are not embedded. No execution attestation. Comparison requires equal label, workspace, configuration, arguments, scope, host logical processor count, sample count, timeout, limits and correctness rule; build reports must additionally match canonical contract. Candidate arm medians use the existing exact integer/binary64 threshold semantics. Available tree metrics: wallMilliseconds, rootObservedWallMilliseconds, cpuMilliseconds, rootPeakWorkingSetBytes, rootPeakCommitBytes, jobPeakCommitBytes and observedProcessCount. Root and job memory are distinct. No implicit equivalence with single-root reports or authenticated host identity.

    BootstrapForgeProjectBenchmark.exe --build-tree --contract REL --expect-contract HASH --max-active 16 --max-total 32 --workspace ABS --baseline ABS.exe --candidate ABS.exe --label incremental --configuration Release --samples 3 --timeout-ms 5000 --regression-percent 10

Example contract (replace digest placeholders with actual BLAKE3):

```json
{"format":"project-benchmark-build-contract-v1","mode":"incremental_fixed_artifacts","toolchain":"CMake Ninja MSVC Release",
 "arguments":["--build","build","--parallel","1"],
 "inputs":[{"path":"CMakeLists.txt","blake3":"INPUT_HASH"},{"path":"main.cpp","blake3":"SOURCE_HASH"}],
 "artifacts":[{"path":"build/tiny.exe","blake3":"ARTIFACT_HASH"}]}
```

This is an explicitly trusted executable invocation, not a sandbox or arbitrary shell hook. Contract arguments are literal bounded UTF-8 strings passed as individual Windows arguments, with no manual trailing arguments allowed. Both arms use the same existing workspace and args. The exact contract digest is required; up to eight inputs and eight artifacts, safe relative paths with case-insensitive duplicates refused; combined observed bytes capped at 16 MiB per verification. All declared files must exist and match exact expected bytes before AND after every launch (including warmups), using native pinned source reads. Contract bytes rechecked each time. Observations are outside measured child duration. No continuous reference pinning or complete input/dependency closure. No reset, file deletion or cleanup is performed automatically. Existing artifacts are deliberately required; this can measure up-to-date checks or fixed-output incremental actions, not clean builds, and cannot establish that compilation actually occurred. Both arms share the workspace, so undeclared state/cache effects remain possible. Build-tool output is bounded and hashed, not required to match or be nonempty; correctness is the observed zero exits plus declared fixed input/artifact fingerprints. A failed postcondition can leave changes caused by the trusted tool; refusal does not roll those back.

Output format project-benchmark-build-tree-v1, with embedded canonical contract fingerprint, separate build correctness method and root/tree scope; raw tree format unchanged. Do not mix with structured baselines until a separately qualified build provenance/admission path exists. Clean/rebuild workloads require explicit isolated per-launch setup and artifact preconditions, not implicit deletion; next PB04b.2.

## PB04b.2a: isolated fresh compilation trials

    BootstrapForgeProjectBenchmark.exe --clean-tree --plan PLAN_LEAF --expect-plan HASH --max-active 16 --max-total 32 --workspace ABS --baseline ABS.exe --candidate ABS.exe --label NAME --configuration Release --samples 3 --timeout-ms 10000

The caller prepares distinct flat child directories of the local workspace (one warm-up plus N measured directories per arm), with exactly the declared regular input files and no output, subdirectory or extra entry. The plan itself must be a safe leaf of that workspace. Directory names and input/output paths are safe ASCII leaves; case-insensitive duplicates are refused. Each directory is independently pinned by the existing native inspection primitive while enumerating, checking exact bytes and launching its trusted tool. All preconditions are checked before the first launch, rechecked immediately before each trial, and all postconditions rechecked at experiment end. The plan's exact raw bytes/digest are retained in the separate clean-tree-v1 report. No implicit directory creation, reset, deletion, repair or rollback. A refused experiment may leave outputs created by the trusted tool. Preflight and post-run verification occur outside measured child duration. Directory enumeration and file observations are not a transaction against arbitrary concurrent modifications; no containment of trusted-tool external writes or complete input/SDK/cache closure is claimed.

Plan format project-benchmark-clean-plan-v1 contains mode, toolchain declaration, arguments (literal array), inputs and artifacts (1-8 rows each), baselineTrials and candidateTrials (each exactly N+1 distinct directory leaves). Mode fresh_flat_exact_artifacts requires each input and artifact row to be {path,blake3}; mode fresh_flat_declared_artifacts also supports artifact row {path,blake3,kind:"coff_x64_code_section",section:".text$mn"}. That oracle checks bounded ordinary x64 COFF header/section table and one executable code section, named .text or .text$... (at most 8 bytes), without relocations in that section; the selected code bytes must match the declared digest. It is deliberately NOT full object equivalence, a complete COFF verifier, semantic equivalence or a general executable validator. Full artifact byte counts and BLAKE3 plus selected digest are retained in observations for every trial, including warmups; final re-observation must match the immediate postcondition. MSVC object metadata/path bytes may vary even with /Brepro. A separately executed linked behavior test is recommended when qualifying such an oracle; it is not part of the benchmark duration.

Use --inspect-tree and --compare-tree for the separate clean report. The validator checks the original raw plan digest, canonical workload digest (excluding trial directory allocations), ordered implicit arm/trial mapping (index 0 warmup), all retained observation identities and exact checked hashes. Comparison permits distinct trial directory names but requires matching canonical workload, scope, other existing tree compatibility fields, and explicit acknowledgement of incomplete environment. Do not compare clean and incremental or raw tree formats as interchangeable. Tree/clean provenance, baseline admission and policy support remain separate unqualified milestones.

## PB04b.2b — separate tree execution provenance

Prefix any existing --process-tree, --build-tree or --clean-tree invocation with --with-tree-provenance. The unprefixed commands and their report formats remain unchanged. The new successful/regression envelope is project-benchmark-tree-provenance-v1. It retains the exact serialized inner report bytes and digest, runner image observed through the module path and held against write/delete sharing during execution, and host fields sampled before and after. Its binding includes the tree measurement scope, inner report format, baseline/candidate executable identities, canonical workload fingerprint and contract identity. Incremental contract original bytes are retained in incrementalContractBytes and independently parsed, hashed and checked against the inner contract. For clean trials the exact original plan bytes already reside in the inner cleanPlan. Raw tree mode carries no contract. Existing unbound reports cannot retroactively acquire these observations.

    BootstrapForgeProjectBenchmark.exe --inspect-tree-provenance REL --workspace ABS
    BootstrapForgeProjectBenchmark.exe --compare-tree-provenance PRIOR --workspace ABS --expect-prior HASH --against LATER --expect-report HASH --metric jobPeakCommitBytes --direction lower --threshold-percent 10 --runner-rule require_same --accept-unverified-environment yes

The comparison requires exact selected outer envelope BLAKE3 digests (from inspect-tree-provenance), internally valid nested reports and matching canonical workload, including format, label, workspace, configuration, arguments, tree limits, measurement scope, host logical processor count, correctness rule, sample count and timeout. Incremental workload hash binds canonical contract; clean workload hash excludes only per-trial directory allocations. Host fields must match; require_same also requires matching recorded runner images, while allow_different explicitly permits a reported difference. Both arms' executable identities remain evidence rather than workload equality requirements so intentional tool upgrades can be evaluated. Prior/later candidate medians, raw samples, metric kind/unit, direction and threshold use the existing exact integer/binary64 comparator. Original paired wall-regression flags are separate from the selected historical threshold.

This validates internal consistency and recorded observations, not cryptographic execution attestation, physical machine identity, complete SDK/dependency closure, compiler authentication, thermal/load/cache equivalence or statistical significance. No automatic promotion. Structured provenance/history/policy continue to refuse tree envelopes. Tree-specific persistent history and combined policy admission follow as a separate step.

## PB04b.3 — persistent tree baseline history and multi-metric policy

The caller creates a dedicated empty store directory as a safe workspace leaf. No implicit creation or deletion. Tree and structured stores have distinct record formats and cannot be mixed.

    BootstrapForgeProjectBenchmark.exe --tree-baseline-list STORE --workspace ABS
    BootstrapForgeProjectBenchmark.exe --tree-baseline-promote STORE --workspace ABS --report REL --expect-head none|HASH --expect-report HASH --runner-rule require_same --accept-unverified-environment yes
    BootstrapForgeProjectBenchmark.exe --tree-baseline-policy STORE --workspace ABS --against REL --expect-report HASH --policy REL --expect-policy HASH --expect-head HASH --accept-unverified-environment yes

Promotion requires a qualified tree provenance envelope (raw tree, fixed-artifact incremental, or isolated clean scope), exact expected envelope digest and exact expected predecessor. A regression-detected report may be evaluated by a policy but not promoted. All records are validated and retain exact envelope bytes, inner digest, original contract/plan, historical runner and host, and distinct admission runner observation. Once populated the store requires the same canonical workload and recorded host. require_same demands matching runner with predecessor; allow_different explicitly permits a different historical runner (the initial admission has no predecessor). Duplicate envelope and duplicate exact inner report digests anywhere in history are refused, including rewrapping the same inner bytes. This does not authenticate measurements or detect every semantically fabricated/rewritten report.

Shared storage code checks dedicated directory contents and contiguous revisions; max 16 revisions, per-record cap 4 MiB + 64 KiB, aggregate 32 MiB. It uses CREATE_NEW staging, flush/read verification and no-replace rename, with retained uncertain/pending artifacts refusing later reads. Store ancestors are pinned by native inspection. Publication is cooperative no-replace, not a protected authority or a transactional snapshot against hostile writers; no universal crash-durability claim. Exact source/head digests must be pinned by the caller. No automatic promotion or retention pruning.

Example policy (replace hash placeholders with actual observed digests):

```json
{"format":"project-benchmark-tree-policy-v1","baselineHead":"HEAD_HASH","workloadBlake3":"WORKLOAD_HASH",
 "runnerRule":"require_same","combination":"any_required_metric",
 "metrics":[
  {"name":"jobPeakCommitBytes","source":"job_tree","kind":"uint64","unit":"bytes","direction":"lower","thresholdPercent":10},
  {"name":"wallMilliseconds","source":"job_tree","kind":"number","unit":"ms","direction":"lower","thresholdPercent":10}
 ]}
```

The 32 KiB policy accepts 1-7 unique required metrics. Supported timings (number, ms): wallMilliseconds, cpuMilliseconds, rootObservedWallMilliseconds. Supported counters (uint64, bytes): rootPeakWorkingSetBytes, rootPeakCommitBytes, jobPeakCommitBytes; observedProcessCount uses count. All have source job_tree; root measurements remain explicitly named and cannot be substituted for job-wide memory. Direction lower/higher and threshold integer 1-100 required. Policy binds exact head and canonical workload; command pins policy and later envelope digests and explicitly acknowledges incomplete environment. Recorded host fields must match; runner mismatch requires explicit allow_different. Candidate medians, exact integer or approximate binary64 differences, min/max/MAD and raw samples retained in the result. Exit 8 when any required adverse threshold is reached, 0 when none is reached, 2 on refusal. No partial successful policy, no baseline mutation or automatic acceptance/promotion. Original within-run paired wall regression flags remain separately reported. Descriptive dispersion is not a significance test.

Existing structured v1/v2 histories and all prior report formats remain readable under their original commands. Tree histories use a separate schema, even when their storage primitive is shared.

Qualification fixtures: the two repeatable raw-tree provenance success fixtures may retry up to three times only on tree_exit_observation_incomplete, retaining the explicit test diagnostic. A successful fully verified observation is still required. No runtime retry, no retry of destructive or clean build trials, and no relaxation of retained exit-handle requirements.

## PB05a — opt-in native job I/O profiling

    BootstrapForgeProjectBenchmark.exe --with-native-profile --process-tree --max-active 8 --max-total 16 ...raw options...
    BootstrapForgeProjectBenchmark.exe --inspect-native-profile REL --workspace ABS

The prefix also supports --build-tree and --clean-tree. It implies the existing tree provenance observations and adds a separate project-benchmark-native-profile-v1 envelope. It cannot be combined with structured catalog or single-root mode. The original provenance envelope and inner report bytes/digests remain exact; the outer profile has a 4 MiB bound and an independent strict audit. Existing readers and history policies reject the outer profile; no automatic extraction, baseline admission, or mixing of instrumented and uninstrumented measurements.

After verified job quiescence and child exit, one QueryInformationJobObject(JobObjectBasicAndIoAccountingInformation) query observes the job's cumulative IO_COUNTERS. Each launch has its own newly created job; no cross-launch subtraction or reset. Includes associated terminated members and OS helper activity accounted to the job. Six exact uint64 counters: readOperations, writeOperations, otherOperations, readBytes, writeBytes, otherBytes. These are OS-accounted I/O operations and transfer bytes, not physical disk transfers, device utilization, cache misses, file-specific attribution or application allocator counts. See Microsoft Win32 IO_COUNTERS and JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION documentation. No administrator privileges, external tracing or unrelated process observation.

The observation includes queryMicroseconds (steady-clock duration of that query, including error retrieval on failure), outside measured child duration; not the entire instrumentation cost. The query, serialization and outer validation can still affect later samples, and total experiment time increases. Warmups and measured launches are retained in chronological order with arm/trial identities. If the API fails, explicit unavailable status, Win32 error and null counters are retained. Measured counter medians for an arm are null if any measured observation is unavailable; query-time median and observed/unavailable counts remain available. A failed profile query does not assert zero I/O or retroactively invalidate the underlying correctness test. Unexpected job membership disagreement refuses the experiment. The auditor validates exact schema and scope, original provenance and inner report digest, chronological sample mapping, unsigned counter ranges and exact recomputed summaries. It validates internal consistency, not authenticated execution.

This is a narrow low-overhead terminal accounting capability, not CPU stack sampling, GPU/VRAM monitoring, hard page-fault attribution or general-purpose ETW. Profile measurements do not enter existing baseline gates. The next profiling milestone should first qualify platform support and overhead for additional providers.

The nested tree provenance remains readable if explicitly extracted; such extraction discards profiling context and must not be treated as proof of an unprofiled execution. The outer profile is the complete evidence for a profiled run. No baseline policy automatically unwraps it.

## PB05b.1 — verified retained-process cycle accounting

    BootstrapForgeProjectBenchmark.exe --with-cycle-profile --process-tree --max-active 8 --max-total 16 ...raw options...
    BootstrapForgeProjectBenchmark.exe --inspect-cycle-profile REL --workspace ABS

The prefix also supports incremental and isolated clean tree modes. It implies the native I/O profiler and tree provenance; retains their exact nested bytes and digests inside project-benchmark-cycle-profile-v1. The original native-profile-v1 wire format and reader are unchanged (its validator is shared). New scope is retained_job_member_lifetime_cycles_after_verified_exit. QueryProcessCycleTime is called once on the root and each retained descendant handle after the existing zero-exit/quiescence checks, never by reopening unrelated PIDs. Root is member zero, remaining members ordered by the monitor's retained PID map, with no PID values stored. Per-member unsigned 64-bit cycles, explicit Win32 failure/null, exact checked sum for the complete observed tree. Sum status is unavailable if any member query fails, overflow if complete counts exceed uint64, otherwise observed. No partial sum is represented as job total. Measured membership count is checked against the original report; warmups have their own observed bounded counts. Root and job medians are separately null when any corresponding measured observation is unavailable or overflowing. All queries occur outside measured child duration; reported queryMicroseconds sums only API call timing, not JSON preparation or total overhead. The 8 MiB outer cap and strict protocol event bound apply before successful publication.

Per Microsoft QueryProcessCycleTime documentation (https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-queryprocesscycletime), these are CPU clock cycles used by process threads, not retired instructions, clock frequency, or elapsed-time conversion. No CPU stack or function attribution is implied. All prior benchmark and baseline formats remain separate; extraction of nested provenance loses profiling context. No authentication, complete environment equivalence or automatic history admission.

GPU capability check on this machine: NVIDIA GeForce RTX 4060 Ti detected, but PowerShell Get-Counter -ListSet metadata lookup for GPU Engine and GPU Process Memory both returned error 0x422 (metadata unavailable in this session). PerfHost was stopped/manual and RemoteRegistry stopped/disabled; these observations alone do not establish the precise cause. No services or policies changed; no GPU values collected, no zero utilization/VRAM assertion. GPU attribution remains an independent qualification task. Investigate a documented native provider or explicitly instrumented GPU workload, not system-wide totals passed off as per-process data. No global trace sessions or elevation.

Repeatable read-only tree success fixtures may retry up to three times only on tree_exit_observation_incomplete; no production retries or weakened exit checks. Refusal tests remain single-attempt.

Follow-up local native PDH metadata probe: PdhEnumObjectItemsW with actual null data-source and machine pointers returned PDH_MORE_DATA (0x800007D2) for GPU Engine and GPU Process Memory. Required counter/instance character buffers were 37/93761 and 74/3806 respectively at observation time. This establishes metadata discovery through the local API, despite Get-Counter failure; it is not proof of valid attributable samples. Initial managed null-string marshalling probe returned PDH_INVALID_ARGUMENT and was corrected. No instance names or values were retrieved. Bound allocation, process identity/lifetime matching, per-engine/adaptor attribution, two-sample utilization semantics and actual controlled GPU workload qualification remain PB05b.2.

## PB05b.2a — native live root GPU profile

    BootstrapForgeProjectBenchmark.exe --with-gpu-root-profile --process-tree --max-active 8 --max-total 16 ...raw options...
    BootstrapForgeProjectBenchmark.exe --inspect-gpu-root-profile REL --workspace ABS

This is deliberately a **root-process-only** first GPU attribution capability, even when the benchmark has a job tree. It also accepts the existing incremental/clean tree launches; GPU work performed exclusively by descendants is not included. The separate project-benchmark-gpu-root-profile-v1 envelope retains exact nested cycle, I/O and tree provenance/report bytes. No automatic baseline admission or comparison with unprofiled experiments.

Local PDH only, using PdhEnumObjectItemsW, PdhAddEnglishCounterW, PdhCollectQueryData and PdhGetFormattedCounterValue. After 400 ms from launch, discover GPU Engine and GPU Process Memory instance metadata in bounded buffers (16,384 counter and 262,144 instance characters per discovery); select only exact pid_<rootPID>_ instances whose adapter LUID, physical index and engine identity match the supported grammar. No wildcard value queries, no retention of unrelated instance names or values. The root's existing process handle stays open, with PID equality, active wait and job membership checked before/after collection; samples after process exit are discarded. No external process opening for profiling, elevation, service changes or global tracing. The provider's PID/name attribution and counter semantics are trusted observations, not authenticated process/device identity; adapter LUIDs are local observations, not durable hardware identifiers.

One prime collection and one final collection at least 400 ms later per launch; no ongoing sampler or whole-run coverage. Exact observed interval endpoints (runner steady-clock times from launch), sampler duration, discovery/add/provider status and per-instance formatted values retained. The synchronous provider calls occur DURING measured execution, may perturb duration and root-exit polling, and have no independent hard OS-call timeout. Sampler duration excludes final query destruction, all report serialization and indirect effects. Overall benchmark deadline remains checked by the runner between calls. Short/unsupported runs explicitly lack samples, not zero utilization. At most 64 added counters per launch, three discovery categories, 256 unique measured series per arm, 8 MiB outer cap and existing strict JSON event bound. Provider errors, missing/duplicate/malformed or excessive instances, invalid status and out-of-range values remain explicit missing observations. Partial adds do not imply a complete inventory. No mid-run rediscovery. On valid data, per-engine utilization is a two-collection formatted percentage (0..100), dedicated/shared usage separately observed as nonnegative signed-PDH-range integer bytes. Memory is a single endpoint gauge, not peak, allocation total or independently verified physical VRAM residency. No sum of utilization across engines or memory across adapters. Per-instance measured medians are published only when all measured launches have a valid value for that exact kind/instance; otherwise null, with coverage counts. The auditor recomputes medians and validates bounds, status, instance identity, chronological trial mapping, measured root duration and nested reports. It does not recompute provider rate calculation or prove execution authenticity.

Hardware qualification is explicit: build the excluded-from-all BootstrapForge.ProjectBenchmarkGpuFixture target; it uses D3D11 hardware device (no software fallback), a 4096x4096 RGBA8 render target (64 MiB logical texture), repeated GPU clear/event completion and one-pixel staging readback with exact expected color. It runs for about 2.4 seconds, and exits nonzero on device or correctness failure. Default automated regression uses a short controlled CPU fixture and validates missing samples and malformed audit paths without requiring GPU hardware. GPU observations remain scope-specific; descendant GPU capture, longer interval series and explicit GPU metric policies require separate qualification.

## PB05b.2b — bounded live GPU member attribution

    BootstrapForgeProjectBenchmark.exe --with-gpu-members-profile --process-tree --max-active 8 --max-total 16 ...raw options...
    BootstrapForgeProjectBenchmark.exe --inspect-gpu-members-profile REL --workspace ABS

The member profile is separate project-benchmark-gpu-members-profile-v1, retaining the exact cycle, native I/O and tree provenance/report evidence. The existing root-only profile and its audit are unchanged. Explicit tree launch only (raw, incremental or clean); 3, 5 or 7 sample pairs. At the first poll at least 400 ms after launch, choose at most four currently live retained job members (root first if live, then retained descendants in PID-map order). Selection is frozen; no repeated discovery for new arrivals. Each selected member uses the existing bounded local PDH sampler on its own retained handle, with independent prime/final intervals and live/job checks, not a reopen by PID. Polling continues for surviving descendants after root exit until verified job quiescence. Each member may need three metadata enumerations; maximum 12 enumerations per launch (each enumeration has the existing two-call sizing/fill bound). Maximum 64 counters per selected member, 256 per launch. Synchronous PDH work runs during benchmark execution; its cost and indirect effects can perturb timings, and there is no hard per-call OS timeout. No external tracing, elevation or service changes.

Final retained-member list includes every process with a verified exit handle, even if GPU sampling was never possible. Ordinal zero is root, remaining ordinals follow the same retained PID-map order as the cycle profile; ordinals are launch-local and deliberately not cross-run identities. The profiler stores no PIDs. Selection states: selected, not_live_at_selection (includes failed liveness/membership check), selection_cap, not_retained_at_selection (late discovery), selection_not_reached (job ended before selection). Unselected members carry null observation, not zero counters. A selected member uses the root sampler schema with member_not_live replacing root_not_live; no matching instances, provider failures, partial adds, or insufficient live interval are explicitly retained. Observed engine/memory values retain individual member, adapter and engine identity, without sums or assumed shared memory deduplication. No peak, lifetime utilization, or full job GPU coverage is asserted. No descendant per-instance medians across experiments because ordinal alone does not establish workload role identity.

Summary per arm reports retained, selected and sampled member-trials, number of valid values, explicit unselected coverage breakdown and median sum of per-member sampler duration across measured launches (not complete instrumentation overhead). Offline validation binds every member count to the nested cycle observations including warmups, and measured counts to the original process report. Enforces contiguous ordinals, selection bounds/state, interval within measured job duration (root samples also within root duration), existing counter schema/status/identity checks, and recomputed summary. Outer strict report parser has 2 MiB, depth 16 and 100,000 event limits, with nested original limits unchanged; large observations may conservatively refuse. Root-only audit does not accept member profiles and vice versa. No automatic baseline admission, authentication or complete environment equivalence.

Explicit hardware fixture modes: child (root waits for child GPU workload) and child-after-root (root exits after 100 ms while child retains inherited output and continues). Each child uses hardware-only D3D11 rendering and exact pixel readback. Both qualified eight launches with positive descendant 3D activity and dedicated/shared memory, 320 valid values total; root-after-exit sampling verified in measured trials. The GPU worker's ordinal varied across launches, confirming why cross-run ordinal-based medians are not appropriate. Default portable tests exercise audit/selection bounds and missing observations without requiring hardware.

Additional two-children-after-root hardware mode: two GPU workers are launched independently and the parent exits after 100 ms. Eight launches qualified with six retained members, four selected live members and two sampled GPU workers per launch. Each worker returned 20 valid counters and the independently checked intervals overlapped. Both pixel-readback outputs matched the exact expected two-line digest in every measured trial. Across all three hardware experiments: 24 launches, 112 retained member-trials, 80 selected, 32 sampled, 640 observed values; 18 measured worker intervals after root exit. Two-worker 3D observations 4.52..5.48 percent per worker, not summed. The optional excluded-from-all hardware fixture was extended after the default regression builds; production runner and default tests did not change. No claim of arbitrary multi-GPU, late-arrival or complete lifetime coverage.

## PB05c — explicit application-region instrumentation

Standalone C++23 header `BootstrapForge/CLI/ProjectBenchmarkRegions.hpp` adds Regions and RegionMemoryResource, building on the unchanged ProjectBenchmarkResult.hpp emitter. No runner wire change, global new/delete override, implicit instrumentation, external dependency or process-wide allocation claim.

```cpp
using namespace BootstrapForge::Benchmark;
Regions regions;
auto frame = regions.Register("frame");
auto scratch = regions.Register("scratch");
regions.Seal();
RegionMemoryResource memory(regions, *std::pmr::new_delete_resource());
{
    auto f = regions.Enter(frame);
    regions.Event(1);
    {
        auto s = regions.Enter(scratch);
        std::pmr::vector<int> values(&memory);
        values.resize(1024);
    }
}
Result result("verified workload");
regions.Emit(result, frame);
regions.Emit(result, scratch);
std::cout << result.Serialize() << '\n';
```

Register at most 16 unique ASCII region names (1..32 characters from the emitter's identifier alphabet), then seal. Numeric IDs are registry-local indices, not portable handles. Registry and noncopyable/nonmovable scope guards must remain on their creating thread; no concurrent sharing or transfer, and owners must outlive guards/resources/clients. Scope entry requires a sealed registry, valid ID and a nesting depth below 16; same-ID recursion is refused. RAII balances normal and exceptional exit. Destroy guards in strict reverse order; out-of-order close poisons accounting and outstanding guards at registry destruction or wrong-thread guard destruction terminate rather than silently producing partial data. Thread checks are misuse diagnostics, not synchronization or security boundaries. Registry, scope stack and successful direct hooks use fixed storage; registration, snapshot and emission are explicit, emission may allocate. No allocations in successful region entry/close/direct-event code are requested by the implementation (clock/library implementation not independently intercepted).

Each closed visit accumulates approximate steady-clock elapsed milliseconds (inclusive of nested scopes; exclusive subtracts immediate child elapsed durations, not CPU time). Exclusive counters belong to the innermost region: visits, explicit event count, successful requested allocation calls and bytes. Allocation bytes are cumulative requested size, not outstanding bytes, allocator overhead, physical memory, or all allocations in a region. Explicit hooks may be used without PMR; do not double-count the same request. The PMR adapter validates an active scope before forwarding to its upstream resource, accounts only successful requests and rolls back that allocation if accounting fails. Deallocation is forwarded, not counted and may occur outside an active scope on the owner thread. Upstream must honor normal memory_resource semantics; avoid resource cycles, reentrant scope mutation or mixing different resource ownership. Counter overflow or invalid close poisons the registry, refusing subsequent snapshots/emission; no wrapped totals. No reset/merge/thread-wide aggregation in v1.

Snapshot requires sealed, quiescent and valid state. Emit adds six scalar metrics per selected region atomically with respect to the caller's Result (copy and stage, then move on success); the existing 16-metric limit still applies. Unvisited regions have zero visits and totals, not evidence of measured execution. Time unit ms/number, count and byte fields exact uint64. Correctness remains the workload's explicit separate oracle. These are workload-declared metrics under the existing catalog/report/audit/policy, not authenticated measurements or automatic admission.

Explicit excluded-from-all BootstrapForge.ProjectBenchmarkRegionFixture exercises 4096 deterministic body updates and a scratch reduction for 256 frames; profile and control use the same counted upstream, independent analytic final-state/checksum oracle and exact successful allocation counts. Control does not emit fabricated region timings. Structured catalog qualification runs the same instrumented binary on both arms and validates all 15 declared metrics. No modification to Endless Engine itself in this milestone.

## PB06 - unified project integration
See Benchmarks/README.md for the standalone CMake fixture build and PrepareCatalogs.cmake for explicitly selected library/source declarations and separate reproducible catalogs. Qualified real Engine frame publication and Forge architecture parser cases; future project scaffolds have no executable workloads. No new execution interface, automatic baseline admission or production source changes.
