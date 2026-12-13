# Build artifact retention and verified archival

Status: owner-approved retention policy, manual operations only. Native enforcement is not yet integrated.
Scope: Bootstrap Forge and project build output managed by Bootstrap Forge. No automatic storage monitoring, scheduled cleanup, background migration or permanent deletion.

## Retention classes

- Active: keep current build trees, active test processes, current Release/Debug tools, and any inputs or output required by a running operation. Never relocate a live build.
- Qualified/pending: keep candidate builds awaiting promotion, rollback, combined qualification, or blocked review; do not use archival to bypass a gate. Preserve frozen baselines and any artifact with an unresolved direct evidence reference.
- Historical: explicitly identify superseded build roots. Archive eligible .ilk, .obj and .pdb files to E:\EndlessBuilds\Historical, retaining their original relative paths and exact bytes. Linker intermediates and compiled objects are regenerable, but historical PDBs are evidence and must be recoverable with their matching images. No age-only classification.
- Evidence: retain source, test reports, logs, receipts, manifests, source inventories, executable/library identities, historical runnable executables and libraries at their original locations unless separately reviewed. Keep .bootstrapforge and docs/AgentTaskState.json intact.
- New isolated build output: use E:\EndlessBuilds\Experiments. Do not move an existing CMake cache or build tree and assume it remains valid; configure a fresh build when changing roots.

## Explicit archive operation

1. Require an owner-approved named set of historical build directories; exclude live and pending candidates, active tooling, the evidence tree, and the frozen baseline. Reject links/reparse points, unknown extensions, path escape, duplicate identities, and destination collisions.
2. Observe idle build/test state and verify the persistent checkpoint and evidence references. A running build/test is a hold, not a reason to interrupt it. Check capacity as part of a requested operation only.
3. Generate a fixed manifest of workspace-relative paths, lengths, last-write UTC and SHA-256. Resolve direct artifact references before relocation; keep pinned artifacts in place or explicitly review their archive mapping. Record the review scope and any incomplete reference inventory.
4. Copy each selected file to a new archive destination on E:. Verify length and SHA-256 at the destination and confirm unchanged source identity. Flush data and journal the verified copy before removing the source. Fail closed on disagreement or I/O error. No recursive removal.
5. Record every relocation individually; support interruption by retaining both copies or a verified archive copy. Never remove the original when a verified durable archive is absent.
6. Re-verify destination bytes, report missing/remaining source files, and verify the protected checkpoint and evidence. Report measured reclaimed space separately from planned bytes.
7. Restoration requires a separate explicit operation: only restore to an absent original path, verify archive digest before and restored digest after copy, and preserve the archive. Historical incremental builds may require restoration or a fresh build; never silently reuse stale cache state.

## First approved review batch

Historical G3b v8, G4 compound-v2 and G4 native-key build directories are candidates for .obj/.pdb archival. Their .ilk files were previously archived with an independent receipt. Keep the G4 bounded-matter baseline and all G5 candidate builds in place pending review. Selection is not authorization to remove a referenced file. Start with an inventory and defer relocation until the current qualification is idle and the reference review is complete.

## Enforcement implementation

A future explicit native command must implement plan, archive and restore operations with the above guards and fixture tests (collision, drift, interruption, reparse point, active build, protected reference). No automatic monitoring or cleanup scheduler. Do not describe this policy document alone as runtime enforcement.