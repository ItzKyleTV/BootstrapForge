# Adaptive agent lifecycle (ABA-08a)

This is an explicitly selected, cooperative workflow for an existing trusted CMake project. It is not a daemon, authenticated agent identity, authorization service, or global enforcement layer for the legacy CLI. No project is enabled by installing the feature.

## Command

    BootstrapForgeDependencyGraph.exe --observe-adaptive-agent --workspace ABS --manifest REL --expect-manifest BLAKE3

The command only reads workspace evidence, computes proposals, and reports readiness. It does not launch CMake, CTest or the compiler, publish files, edit source, authorize execution, select an active baseline, or start a watcher. Use the existing native commands for separately authorized build/test and checkpoint publication.

### Project policy

Create a new, explicitly reviewed policy file under an existing dedicated artifact directory outside the watched scope and build directory. The exact keys of adaptive-agent-policy-v1 are:

- format: adaptive-agent-policy-v1
- enabled: true (false is refused)
- workspace: normalized absolute workspace key, lower-case forward-slash path
- agents: distinct subset of Rogue and Codex (one or two)
- artifactDirectory: workspace-relative directory
- selection: exact configuration, coordination, dependency, managed, references, execution fields of coordinated-build-prepare-v1

Selection pins the baseline/observation manifest, dependency/managed inputs and selected execution context, including tools, index, codemodel, test inventory, static references, timeout and parallelism. This intentionally does not silently switch to a newly generated CMake context or checkpoint. Review a new policy/selection when those inputs change. Policy bytes are pinned by the caller-selected digest; the observer refuses changed bytes. Selecting an old copied policy is not prevented by an authoritative revocation ledger; the agent names are cooperative labels, not identities.

### Step manifest

adaptive-agent-step-v1 exact keys:

| Key | Meaning |
| --- | --- |
| format | adaptive-agent-step-v1 |
| phase | prepare, review, or qualification |
| agent | Rogue or Codex, selected in policy |
| policy | path/blake3 reference |
| preparation | path/blake3 reference to coordinated-build-prepare-v1 |
| packet | null for prepare; path/blake3 reference to the retained packet for review/qualification |
| completion | null for prepare/review; path/blake3 reference to coordinated-build-completion-v1 for qualification |

All step, policy, preparation, packet, generated packet artifacts, completion manifest, selected execution receipt and candidate checkpoint destinations are distinct JSON files in the same selected artifact directory, outside the watched scope/build. Paths and referenced content are checked by native bounded readers. Use exact JSON keys and lower-case BLAKE3 digests. No inferred or default project policy.

## Cooperative handoff

1. **Owner selection**: review the specific project and select the policy digest. Build a preparation manifest from those selected fields plus distinct new output paths in the artifact directory. Store a prepare step manifest and its digest.
2. **Rogue or Codex preparation**: run the observer. It returns the ordinary combined packet under packet. For no_net_change, manual_review or reconcile_and_reconfigure_review, no execution artifact is offered. Reconcile or classify separately when required. No build is launched.
3. **Transport and independent review**: retain the packet object as JSON, using its own file digest. Preserve the exact artifact bytes strings, not a reserialization of the artifact JSON. Create each artifact exclusively as UTF-8 without BOM, flush and close; never overwrite an existing file. If transport is partial, retain it and use fresh paths for a new attempt. The review step takes that packet reference and regenerates the packet, verifies all materialized exact artifact bytes, and rechecks the selected policy and live watched scope. A semantic change to outer packet fields or a byte change to materialized artifacts refuses. Record the review result.
4. **Separate execution**: ready_for_separate_execution is advisory, not authority. A caller explicitly selects the returned execution manifest digest and separately invokes --execute-coordinated-build with --expect-manifest and --authorize-execution for that exact digest. The existing executor repeats its own checks. Retain the v2 execution receipt. A failed build/test is not qualification; retain failure logs and use existing failure investigation/correction pathways with their independent approvals. No automatic retry or source correction.
5. **Qualification**: prepare a coordinated-build-completion-v1 manifest referencing that exact execution and retained success receipt, with fresh candidate baseline/coordination destinations. The qualification step verifies the same materialized packet and calls the existing completion validator in read-only mode. It checks retained logs, ordinary test pass rows, selected test executable hashes, CMake/CTest images and unchanged watched scope. ready_for_separate_completion does not publish anything.
6. **Separate publication**: a caller may explicitly authorize --complete-coordinated-build for the exact completion manifest digest. This publishes an immutable candidate checkpoint pair using the existing native guards. The old selected baseline is not advanced. Inspect the new coordination reference and explicitly review/select a new policy for the next iteration.

Each observer result records the selected policy/preparation/packet/completion references, phase, agent label, configuration, snapshot digest and readiness. Store these externally as immutable cooperative evidence. No claim of continuous pinning, authenticated provenance, exclusive actor ownership, atomic multi-file publication or automatic head selection. The qualification observer does not prove that a prior review was actually performed or that an owner authorized the legacy execution. Direct legacy commands remain available and do not enforce this policy. Policy-bound dispatch and a durable reviewed authorization handoff are a subsequent integration milestone.

## Native invariants

The legacy planner and executor are reused. Materialized packet verification recomputes the combined packet against current inputs; it compares the outer JSON semantically while retaining exact embedded artifact byte strings and their fingerprints. Missing execution artifact is required for an ineligible plan. Qualification invokes the same native completion validation and destination checks with publication disabled, before the first staging operation. Existing authorization, journal and nested-directory mutation restrictions are unchanged. Production source edits, permission changes, background execution, automatic retries and automatic baseline selection are not part of this feature.


## Policy-bound dispatch (ABA-08b)

    BootstrapForgeDependencyGraph.exe --dispatch-adaptive-agent --workspace ABS --manifest REL --expect-manifest BLAKE3 --authorize-dispatch BLAKE3 --authorize-native BLAKE3

The exact adaptive-agent-dispatch-v1 manifest has format, action, policy, reviewStep, reviewResult, qualificationStep, qualificationResult, priorDispatch, priorResult. Every non-null reference is an exact workspace-relative path and BLAKE3 pair. action is execute or complete. For execute the last four references must be null. For complete all four are required. Select the same policy and review pair in both dispatches.

Retain the exact read-only review step and result, then explicitly authorize both the dispatch manifest digest and its native execution digest. The dispatch re-runs the observer, requires the retained result to match, and checks the materialized packet against the selected context. It invokes the existing native v2 executor with the separately supplied native digest; it does not construct approval from policy or agent name. Selected dispatch, policy, step, packet, and result references are rehashed before the native call and at existing native stage/validation checkpoints. A changed selected policy can prevent subsequent stages or qualification; it cannot undo or interrupt work already launched. There is no continuous lock or real-time revocation guarantee.

The adaptive-agent-dispatch-result-v1 envelope records the action, workspace, selected dispatch digest, policy, review references, optional qualification/prior-result references, native manifest, nativeReceiptBytes (exact compact native JSON, without newline), and nativeReceiptBlake3. Save the outer envelope and separately materialize the exact receipt bytes using exclusive creation. Do not reserialize the receipt, alter its field order, or overwrite prior evidence. A failed native execution is returned with its original status/exit code and native receipt; no completion authority follows. A transport interruption or ambiguous outcome is not permission to retry. Inspect retained evidence and live state before deciding what to do.

For completion, retain the qualification step and result after native success. Include both that pair and the original execution dispatch manifest/result. The completion dispatch checks that the historical manifest selected exactly the same policy and review, and that the retained success envelope binds the exact native receipt bytes/digest referenced by the completion manifest. Regenerate the qualification with the existing read-only native validator. Authorize the completion dispatch digest and the exact native completion digest independently. The original native publisher rechecks inputs plus the selected dispatch references before publishing each candidate artifact and during its final readback. No automatic rollback on uncertain publication. Candidate checkpoint creation does not select an active head; subsequent selection requires explicit review.

This is a cooperative policy-selected dispatch path, not a mandatory enforcement layer for direct legacy commands. Agent labels, self-consistent historical manifests/results and digest arguments are not authenticated approval or proof of actual historical execution. No authoritative revocation pointer, replay ledger or exclusive actor ownership. An explicitly replayed execution can run again if the selected inputs still match; completion cannot overwrite existing destinations. No production project is enabled automatically, no unattended watcher, ACL changes or automatic source mutation. Preserve existing native journal restrictions and explicit per-project policy selection.

The fixture exercises both successful dispatch operations, wrong authorization, altered review/qualification, disabled or stale policy, changed packet/source/test artifact, receipt mismatches and completion destination collision. Additional trusted disposable tests verify compiler failure transport and policy drift caused by a registered test itself. Native execution/qualification returns failure after observing the drift even when that test exits zero; the test's actual side effect is not rolled back.

