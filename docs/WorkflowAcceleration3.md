# Workflow acceleration — final optimization series (WA-18–WA-27)

Owner direction, 2026-12-05: add remaining improvements for maximum practical readiness in infrastructure, context continuity, build/test automation, performance measurement and agent collaboration. Extend qualified WA-08–17, baseline recovery revision 91 (Release/Debug 73/73 each, 16 repeated CLI runs, 14 integrated pairs). "100%" means applicable acceptance gates demonstrated, not perfect reliability or universal speedup. External restrictions remain explicit blockers.

## WA-18 — Reduce redundant evidence verification
Target WA16 work package (473711 repeated of 493650 logical bytes) and persistent index (1745766 of 2662663). Bounded operation-scoped verified byte reuse, pinned ordinary handles or equivalent native safety contract. Preserve independent freshness boundaries, exact fingerprints, reparse/single-link/alias restrictions, native approval, journal and publication checks. Never memoize across mutation or approval. Qualify drift, replacement, alias and concurrent changes; compare exact outputs, read/hash counts and paired local wall. Fall back to fresh observations.

## WA-19 — Unified persistent context and session cache
Integrate existing session cache and WA11 persistent lexical index, bounded multi-target/configuration selection, scanner/tool/context identities, known-content delta packages, eviction and restart recovery. Retain advisory lexical semantics and native capture freshness checks. Test generated/include changes, scanner/config drift, removed files, forged cache and restart. Measure real Forge/Engine workload cold/warm costs and response bytes.

## WA-20 — Automatic incremental build preparation
Extend existing include discovery and CMake preparation: exact changed-file inventory, generated headers, source additions/removals and target membership, advisory include candidates, missing/ambiguous dependency diagnosis. Produce minimal native reviewed changes only, no implicit source edits, generated-file overwrite or arbitrary execution. Test multiple configurations and incremental/full equivalence. Retain explicit default build and all-test qualification.

## WA-21 — Compilation caching and build isolation
Evaluate MSVC incremental builds, compiler-supported cache tooling where available, target-scoped build trees and reusable configuration artifacts. Bind cache validity to exact source/transitive inputs, compiler/linker/toolchain, flags, generated inputs, configuration and environment. Refuse stale/ambiguous entries; preserve PDB/debug/incremental linker behavior and artifact integrity. Compare cold, warm, changed-header and changed-source workloads with actual outputs/tests. No installation or production rollout without evidence and applicable user consent.

## WA-22 — Adaptive scheduling, resource telemetry and test execution
Extend WA15 using controlled cold/warm starts, actual process-tree peak memory/CPU observations where supported, explicit resource caps and bounded native deadlines. Evaluate parallel CTest only after preserving RUN_SERIAL, resource locks, fixtures, dependencies and isolation, complete inventory and per-test outcome equivalence. Measure throughput and contention on real projects. No inferred safe concurrency, no auto policy promotion, no skipped full qualification.

## WA-23 — Connector-efficient requests and resilient observations
Instrument actual local dispatch/response/connector round-trip timings separately from native processing; record measurement availability, request counts and bytes. Coalesce bounded read-only requests, compact known-context deltas, cursor-based observation, actionable timeout/disconnect recovery and terminal-state verification. No hidden background polling, unsafe retries or remote execution on uncertain prior effects. Test interrupted transfers and stale handles. External connector limitations explicitly measured or marked unavailable.

## WA-24 — Durable Rogue/Codex collaboration
Evaluate supported existing Codex and connector capabilities. Explicit local handoff inbox/outbox with immutable task IDs, exact payload hashes, acknowledgement, deduplication, status and independently verified result packages. Treat agent text as untrusted data, never as execution authority; no unrestricted shell, credential extraction, unattended service or synthesized approval. Actual Codex round-trip with human-visible authorization where supported. If no supported transport, retain manual exact handoffs and document blocker; do not invent access.

## WA-25 — Recovery, knowledge and reliability closure
Verify owner-local guarded knowledge rev3 application only when explicitly performed by owner; verify journal, exact candidate, active record matches, then retire old recovery evidence through revision-safe checkpoint. No ACL changes or bypass of staging protection. Investigate historical intermittent CLI failure using bounded stress, fault and diagnostic runs; retain unresolved cause if not reproduced. Test crash/restart, partial publication, observation truncation and stale receipts; preserve rollback and exact predecessor archives. Improve resume context with explicit selected state, no implicit head switch.

## WA-26 — Practical self-improvement and project onboarding
Provide bounded native diagnostics and opt-in project profiles for Forge and Engine first; extend only with explicit scope to Observatory/Decypher when present. Use measured bottlenecks to propose improvements, exact review and qualification receipts, and documented fallback. No autonomous self-modification, cross-account privilege change, production deployment or external delivery without appropriate authorization. Validate project boundaries and non-interference, build tools, dependency/benchmark fixtures and current source fingerprints. Keep Engine EE-146G.3a/3b queued unchanged.

## WA-27 — Integrated final readiness gates
Full Release/Debug build and every registered test, independent receipt audit, actual representative Forge/Engine workflows, restart and fault recovery, controlled paired benchmarks. Report request/byte/native/connector timings with scopes; no speed claim absent measured improvement. Explicitly qualify or reject optimizations; retain failed and negative evidence. Require exact source/tool identities, no weakened guards, no unapproved dispatch, all mandatory tests, current knowledge and recoverable checkpoints. Independent actual Codex review when supported; external transport/owner/connector limitations remain blocked rather than fake 100%. Explicit production opt-in is separate.

## Acceptance scorecard
Infrastructure: exact review/rollback/recovery, safe reuse, fault tests and measured benefit.
Continuity: current knowledge, durable versioned context, correct invalidation and restart.
Build/test: controlled caching, dependency maintenance, explicit resource and test contracts.
Measurement: native/connector accounting, controlled representative paired tests and complete evidence.
Collaboration: actual supported round-trip, acknowledgement, independent verification; no inferred identity/approval.
All five: report qualified/blocked/not applicable by objective gate, not subjective percentage.

Implementation order WA18–27; group only independently verifiable small tasks. Preserve existing native trust boundaries and full qualification. Return to EE-146G.3a then 3b after local gates are qualified or externally blocked with explicit disposition. No Engine mutation in roadmap preparation.
