#include <BootstrapForge/Infrastructure/Generation/GuardedFileCreationContract.hpp>
#include "Generation/LiveExactFileCreationIntentTestAccess.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace
{
    using namespace BootstrapForge::Infrastructure;
    using Generation::GuardedFileCreationApprovals;
    using Generation::GuardedFileCreationLimitsIssue;
    using Generation::GuardedFileCreationOperationLimits;
    using Generation::GuardedFileCreationStatus;
    using Generation::GuardedFileCreationResult;
    using Generation::GuardedFileCreationWorkPhase;
    using Generation::GuardedFileCreationPhaseIndex;
    using Generation::GuardedFileCreationReason;
    using Generation::GuardedFileCreationFailurePhase;
    using Generation::GuardedFileCreationPhaseMetrics;
    using Generation::GuardedFileCreationObservedMetrics;
    using Generation::ValidateGuardedFileCreationLimits;

    void Require(bool value, std::string_view message)
    {
        if (!value) throw std::runtime_error(std::string(message));
    }

    bool Approve(const Generation::GuardedFileCreationApprovalView&, void*)
    {
        return true;
    }

    void MarkAllMetricGroupsObserved(GuardedFileCreationObservedMetrics& metrics)
    {
        metrics.Scan.emplace();
        metrics.Transfers.emplace();
        metrics.Codec.emplace();
        metrics.Directory.emplace();
        metrics.StreamMetadata.emplace();
        metrics.MetadataText.emplace();
    }

    BootstrapForge::Domain::Types::Hash NonEmptyHash()
    {
        std::array<std::byte, BootstrapForge::Domain::Types::Hash::Size> bytes{};
        bytes[0] = std::byte{ 1 };
        return BootstrapForge::Domain::Types::Hash(bytes);
    }

    GuardedFileCreationResult MakeInternallyConsistentSuccessReport()
    {
        GuardedFileCreationResult result;
        result.Status = GuardedFileCreationStatus::Completed;
        result.Reason = Generation::GuardedFileCreationReason::None;
        result.FailurePhase = Generation::GuardedFileCreationFailurePhase::None;
        result.Locators = { true, "src/new.bin", ".bootstrapforge/journals/create-intent-0.bfjournal",
            ".bootstrapforge/journals/create-stage-0.bfjournal",
            ".bootstrapforge/journals/.bf-journal-stage-0-0.tmp",
            ".bootstrapforge/journals/.bf-journal-stage-0-1.tmp", "src/.bf-journal-stage-0-0.tmp" };
        result.RawManifestHash = NonEmptyHash();
        result.C2SemanticFingerprint = NonEmptyHash();
        result.E2IntentIdentity = NonEmptyHash();
        result.IntentPayloadIntegrityBlake3 = NonEmptyHash();
        result.IntentFullEncodedBlake3 = NonEmptyHash();
        result.StageBoundPayloadIntegrityBlake3 = NonEmptyHash();
        result.StageBoundFullEncodedBlake3 = NonEmptyHash();
        result.DeferredScope = Generation::ExactFileCreationDeferredScope{};
        result.ApprovalInvocations.fill(1);

        const auto markJournal = [](auto& journal)
        {
            journal.TemporaryCreated = true;
            journal.WriteStarted = true;
            journal.Flushed = true;
            journal.TemporaryBytesVerified = true;
            journal.RenameAttempted = true;
            journal.RenameSucceeded = true;
            journal.PublishedBytesVerified = true;
            journal.Pinned = true;
            journal.FinalVerificationAttempted = true;
            journal.FinalVerificationSucceeded = true;
        };
        markJournal(result.IntentRecord);
        markJournal(result.StageBoundRecord);
        result.TargetStage.CreateAttempted = true;
        result.TargetStage.Created = true;
        result.TargetStage.WriteStarted = true;
        result.TargetStage.Flushed = true;
        result.TargetStage.InitialBytesVerified = true;
        result.TargetStage.Pinned = true;
        result.TargetStage.FinalVerificationAttempted = true;
        result.TargetStage.FinalVerificationSucceeded = true;
        result.Installation.Attempted = true;
        result.Installation.RenameSucceeded = true;
        result.Installation.DestinationBytesVerified = true;
        result.Installation.DestinationFinalContentVerified = true;
        result.Installation.FinalVerificationAttempted = true;
        result.Installation.FinalVerificationSucceeded = true;
        result.PostStageScopeScanAttempted = true;
        result.PostStageScopeScanMatched = true;
        result.PreInstallScopeScanAttempted = true;
        result.PreInstallScopeScanMatched = true;
        result.FinalNamesAndChainsVerificationAttempted = true;
        result.FinalNamesAndChainsVerificationSucceeded = true;
        result.FormerStageNameAtFinal =
            Generation::GuardedFileCreationStageNameObservation::VerifiedAbsent;
        result.ResourcePlan.Available = true;
        result.ResourcePlan.OperationTotal.Available = true;
        result.ResourcePlan.OperationTotal.NativeNameProbes = 95;
        result.ResourcePlan.BaseConcurrentHandlesReserved = 1;
        result.ResourcePlan.ResultMetadataBytesCap = 1;
        MarkAllMetricGroupsObserved(result.OperationActualTotals);
        result.NativeHandlesReleased = true;
        return result;
    }

    template<typename Mutator>
    void RequireInconsistentReportRejected(std::string_view name, Mutator mutate)
    {
        auto report = MakeInternallyConsistentSuccessReport();
        Require(report.IsSuccessfulReport(), "synthetic consistency baseline is accepted");
        mutate(report);
        Require(!report.IsSuccessfulReport(), name);
    }

    void TestFullProtocolDefaultsFitOneFourScanOperation()
    {
        const GuardedFileCreationOperationLimits limits;
        const Filesystem::PhysicalSnapshotLimits reviewedScan;
        const auto validation = ValidateGuardedFileCreationLimits(limits, reviewedScan);
        Require(validation.IsValid(), "default full protocol limits are feasible");
        Require(validation.Required.FullScopeScanBytes == 1ull * 1024u * 1024u * 1024u,
            "four default scan reservations are reported exactly");
        Require(validation.Required.DirectoryEntries == 4096u * 96u,
            "source-derived directory entry reservation is exact");
        Require(validation.Required.DirectoryRecordBytes ==
                16u * 1024u * 1024u * 96u,
            "source-derived directory record reservation is exact");
        Require(validation.Required.DirectoryQueryCalls == 128u * 96u,
            "source-derived query call reservation is exact");
        Require(validation.Required.DirectoryQueryBufferBytes ==
                128u * 96u * 64u * 1024u,
            "query buffer capacity is separated and exact");
        Require(validation.Required.BindingDiagnostics == 64,
            "four binding observations fit the diagnostics default");
        Require(validation.Required.DiagnosticPathBytes == 256u * 1024u,
            "diagnostic path text reservation is exact");
        Require(validation.Required.IdentityTextBytes == 512u * 1024u,
            "identity text reservation is exact");
        Require(limits.MaxFutureAdditionalConcurrentHandles == 32'768 &&
                limits.MaxFutureAdditionalRetainedHandles == 8'192 &&
                limits.MaxFutureMetadataTextBytes == 4u * 1024u * 1024u &&
                limits.MaxResultMetadataBytes == 1u * 1024u * 1024u,
            "future protocol and result-storage caps are independently represented");
        Require(validation.Required.StreamMetadataQueryCalls == 45 &&
                validation.Required.StreamMetadataBufferBytes == 45u * 8u * 1024u,
            "full protocol reserves 45 stream checks and their exact buffer capacity");
        Require(validation.Required.NativeNameProbes == 95,
            "full protocol reports the 95 source-derived native-name probes");
        Require(validation.Required.PostStageScanDiagnosticsPerPass == reviewedScan.MaxDiagnostics &&
                validation.Required.PreInstallScanDiagnosticsPerPass == reviewedScan.MaxDiagnostics &&
                validation.Required.PostStageScanDiagnosticPathBytesPerPass ==
                    reviewedScan.MaxDiagnostics * reviewedScan.MaxPathBytes &&
                validation.Required.PreInstallScanDiagnosticPathBytesPerPass ==
                    reviewedScan.MaxDiagnostics * reviewedScan.MaxPathBytes,
            "later scan diagnostics remain separately bounded by reviewed per-scan policy");
    }

    void TestExactAggregateCapsPassAndOneBelowFails()
    {
        const Filesystem::PhysicalSnapshotLimits reviewedScan;
        GuardedFileCreationOperationLimits limits;
        auto initial = ValidateGuardedFileCreationLimits(limits, reviewedScan);
        Require(initial.IsValid(), "baseline operation limits validate");

        limits.MaxAggregateScanBytes = initial.Required.FullScopeScanBytes;
        limits.MaxPostStageScopeScanBytes = reviewedScan.MaxAggregateBytes;
        limits.MaxPreInstallScopeScanBytes = reviewedScan.MaxAggregateBytes;
        limits.MaxAggregateDirectoryEntries = initial.Required.DirectoryEntries;
        limits.MaxAggregateDirectoryRecordBytes = initial.Required.DirectoryRecordBytes;
        limits.MaxAggregateDirectoryQueryCalls = initial.Required.DirectoryQueryCalls;
        limits.MaxAggregateDirectoryQueryBufferBytes =
            initial.Required.DirectoryQueryBufferBytes;
        limits.MaxAggregateDiagnostics = initial.Required.BindingDiagnostics;
        limits.MaxAggregateDiagnosticPathBytes = initial.Required.DiagnosticPathBytes;
        limits.MaxAggregateIdentityTextBytes = initial.Required.IdentityTextBytes;
        limits.MaxAggregateStreamMetadataQueryCalls =
            initial.Required.StreamMetadataQueryCalls;
        limits.MaxAggregateStreamMetadataBufferBytes =
            initial.Required.StreamMetadataBufferBytes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).IsValid(),
            "exact derived aggregate caps pass");

        limits.MaxAggregateNativeNameProbes = initial.Required.NativeNameProbes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).IsValid(),
            "exact 95-probe cap passes");
        --limits.MaxAggregateNativeNameProbes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::NativeNameProbesLimitTooSmall,
            "94 native-name probes fails before effects");
        ++limits.MaxAggregateNativeNameProbes;

        limits.MaxAggregateScanBytes--;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::AggregateScanLimitTooSmall,
            "one byte below the four-scan reservation fails");
        limits.MaxAggregateScanBytes++;

        --limits.MaxAggregateDirectoryEntries;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::DirectoryEntriesLimitTooSmall,
            "one entry below directory reservation fails");
        ++limits.MaxAggregateDirectoryEntries;

        --limits.MaxAggregateDirectoryRecordBytes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::DirectoryRecordBytesLimitTooSmall,
            "one byte below directory record reservation fails");
        ++limits.MaxAggregateDirectoryRecordBytes;

        --limits.MaxAggregateDirectoryQueryCalls;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::DirectoryQueryCallsLimitTooSmall,
            "one query below directory reservation fails");
        ++limits.MaxAggregateDirectoryQueryCalls;

        --limits.MaxAggregateDirectoryQueryBufferBytes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::DirectoryBufferLimitTooSmall,
            "one byte below query buffer reservation fails");
        ++limits.MaxAggregateDirectoryQueryBufferBytes;

        --limits.MaxAggregateDiagnostics;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::DiagnosticsLimitTooSmall,
            "one diagnostic below reservation fails");
        ++limits.MaxAggregateDiagnostics;

        --limits.MaxAggregateDiagnosticPathBytes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::DiagnosticPathLimitTooSmall,
            "one byte below diagnostic path reservation fails");
        ++limits.MaxAggregateDiagnosticPathBytes;

        --limits.MaxAggregateIdentityTextBytes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::IdentityTextLimitTooSmall,
            "one byte below identity reservation fails");
        ++limits.MaxAggregateIdentityTextBytes;

        --limits.MaxAggregateStreamMetadataQueryCalls;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::StreamMetadataLimitTooSmall,
            "44 stream queries fails the 45-query reservation");
        ++limits.MaxAggregateStreamMetadataQueryCalls;

        limits.MaxAggregateStreamMetadataBufferBytes = 45u * 8u * 1024u;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).IsValid(),
            "exact 45-query buffer capacity passes");
        limits.MaxAggregateStreamMetadataBufferBytes = 44u * 8u * 1024u;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::StreamMetadataLimitTooSmall,
            "44 query buffers fail the 45-query capacity requirement");
        limits.MaxAggregateStreamMetadataBufferBytes = 45u * 8u * 1024u;
        limits.MaxAggregateStreamMetadataBufferBytes--;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::StreamMetadataLimitTooSmall,
            "one byte below the exact 45-query buffer capacity fails");
        limits.MaxAggregateStreamMetadataBufferBytes++;

        --limits.MaxAggregateStreamMetadataBufferBytes;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::StreamMetadataLimitTooSmall,
            "one stream buffer byte below reservation fails");
    }

    void TestReviewedPolicyAndLaterScanCapsCannotBeSilentlyLowered()
    {
        GuardedFileCreationOperationLimits limits;
        Filesystem::PhysicalSnapshotLimits reviewedScan;
        limits.Binding.MaxAggregateScanBytes = reviewedScan.MaxAggregateBytes - 1;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::ReviewedScanLimitNotCovered,
            "binding cap cannot undercut reviewed scan");

        limits = GuardedFileCreationOperationLimits{};
        limits.MaxPostStageScopeScanBytes = reviewedScan.MaxAggregateBytes - 1;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::LaterScanLimitTooSmall,
            "post-stage scan cap cannot undercut reviewed policy");

        limits = GuardedFileCreationOperationLimits{};
        limits.MaxPreInstallScopeScanBytes = reviewedScan.MaxAggregateBytes - 1;
        Require(ValidateGuardedFileCreationLimits(limits, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::LaterScanLimitTooSmall,
            "pre-install scan cap cannot undercut reviewed policy");

        reviewedScan.MaxAggregateBytes++;
        Require(ValidateGuardedFileCreationLimits(
                GuardedFileCreationOperationLimits{}, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidReviewedScan,
            "the scanner's shared validator rejects an over-limit scan policy");

        reviewedScan.MaxAggregateBytes = Filesystem::PhysicalSnapshotLimits{}.MaxAggregateBytes;
        reviewedScan.MaxDepth = 0;
        Require(ValidateGuardedFileCreationLimits(
                GuardedFileCreationOperationLimits{}, reviewedScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidReviewedScan,
            "every reviewed scan field uses the scanner's shared limit validator");

        Filesystem::PhysicalSnapshotLimits validScan;
        auto invalidPreview = Reconciliation::ReconciliationPreviewLimits{};
        invalidPreview.MaxPathBytes = 0;
        Require(ValidateGuardedFileCreationLimits(
                GuardedFileCreationOperationLimits{}, validScan, invalidPreview).Issue ==
                GuardedFileCreationLimitsIssue::InvalidReviewedPreview,
            "reviewed preview limits use the existing shared validator");

        const auto requireInvalidScan = [](auto change)
        {
            auto invalid = Filesystem::PhysicalSnapshotLimits{};
            change(invalid);
            Require(ValidateGuardedFileCreationLimits(
                    GuardedFileCreationOperationLimits{}, invalid).Issue ==
                    GuardedFileCreationLimitsIssue::InvalidReviewedScan,
                "each reviewed scan field is checked by the scanner's shared validator");
        };
        requireInvalidScan([](auto& value) { value.MaxEntries = 16'385; });
        requireInvalidScan([](auto& value) { value.MaxDepth = 257; });
        requireInvalidScan([](auto& value) { value.MaxPathBytes = 4'097; });
        requireInvalidScan([](auto& value) { value.MaxFileBytes = 48ull * 1024u * 1024u + 1; });
        requireInvalidScan([](auto& value) { value.MaxAggregateBytes = 256ull * 1024u * 1024u + 1; });
        requireInvalidScan([](auto& value) { value.MaxDiagnostics = 129; });

        auto invalidFuture = GuardedFileCreationOperationLimits{};
        invalidFuture.MaxFutureAdditionalConcurrentHandles = 0;
        Require(ValidateGuardedFileCreationLimits(invalidFuture, validScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidLimitValue,
            "future additional handle ceilings are explicit validated operation caps");
        invalidFuture = GuardedFileCreationOperationLimits{};
        invalidFuture.MaxFutureAdditionalRetainedHandles = 0;
        Require(ValidateGuardedFileCreationLimits(invalidFuture, validScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidLimitValue,
            "future retained-handle ceiling is independently required");
        invalidFuture = GuardedFileCreationOperationLimits{};
        invalidFuture.MaxFutureMetadataTextBytes = 0;
        Require(ValidateGuardedFileCreationLimits(invalidFuture, validScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidLimitValue,
            "future metadata ceiling is independently required");
        invalidFuture = GuardedFileCreationOperationLimits{};
        invalidFuture.Binding.Intent.MaxPathBytes = 0;
        Require(ValidateGuardedFileCreationLimits(invalidFuture, validScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidLimitValue,
            "E2 intent limits use the existing shared validator");
        invalidFuture = GuardedFileCreationOperationLimits{};
        invalidFuture.Codec.MaxPathBytes = 0;
        Require(ValidateGuardedFileCreationLimits(invalidFuture, validScan).Issue ==
                GuardedFileCreationLimitsIssue::InvalidLimitValue,
            "codec limits use the existing shared validator");
    }

    void TestApprovalsAreExplicitAndAllSixAreRequired()
    {
        GuardedFileCreationApprovals approvals;
        Require(!approvals.AllRequiredCallbacksPresent(),
            "default callbacks deny by absence");
        approvals.Batch = &Approve;
        approvals.SelectedFile = &Approve;
        approvals.Protocol = &Approve;
        approvals.IntentRecordPublication = &Approve;
        approvals.StageBoundRecordPublication = &Approve;
        approvals.DestinationInstallation = &Approve;
        Require(approvals.AllRequiredCallbacksPresent(), "all six explicit callbacks validate");

        approvals.Batch = nullptr;
        Require(!approvals.AllRequiredCallbacksPresent(), "batch approval is mandatory");
        approvals.Batch = &Approve;
        approvals.SelectedFile = nullptr;
        Require(!approvals.AllRequiredCallbacksPresent(), "selected-file approval is mandatory");
        approvals.SelectedFile = &Approve;
        approvals.Protocol = nullptr;
        Require(!approvals.AllRequiredCallbacksPresent(), "protocol approval is mandatory");
        approvals.Protocol = &Approve;
        approvals.IntentRecordPublication = nullptr;
        Require(!approvals.AllRequiredCallbacksPresent(), "intent publication approval is mandatory");
        approvals.IntentRecordPublication = &Approve;
        approvals.StageBoundRecordPublication = nullptr;
        Require(!approvals.AllRequiredCallbacksPresent(), "stage-record approval is mandatory");
        approvals.StageBoundRecordPublication = &Approve;
        approvals.DestinationInstallation = nullptr;
        Require(!approvals.AllRequiredCallbacksPresent(), "installation approval is mandatory");
    }

    void TestDefaultResultCannotClaimSuccessOrInventEvidence()
    {
        const GuardedFileCreationResult result;
        Require(result.Status == GuardedFileCreationStatus::Blocked,
            "default result is fail-closed");
        Require(!result.IsSuccessfulReport(), "default result is not success");
        Require(!result.Locators.Available && result.Locators.SelectedRelativePath.empty(),
            "unavailable locators are not partial strings");
        Require(!result.E2IntentIdentity && !result.IntentFullEncodedBlake3 &&
                !result.StageBoundFullEncodedBlake3,
            "unobserved hashes are absent rather than empty sentinels");
        Require(result.ApprovalInvocations == std::array<std::uint8_t, 6>{},
            "default result records no approvals");
        Require(!result.OperationActualTotals.Scan &&
                !result.PhaseMetrics[0].Actual.Scan &&
                !result.OperationActualTotals.HasAllGroups(),
            "unobserved metrics are absent, distinct from measured zero");
        Require(!result.IntentRecord.RenameSucceeded && !result.TargetStage.Created &&
                !result.StageBoundRecord.RenameSucceeded &&
                !result.Installation.RenameSucceeded && !result.OutcomeUncertain,
            "default result records no effects");
        Require(result.DiagnosticCount == 0 && result.DiagnosticsOmitted == 0,
            "default diagnostics are bounded and empty");
    }

    void TestWorkPhaseIndicesAreExplicitAndZeroBased()
    {
        Require(GuardedFileCreationPhaseIndex(GuardedFileCreationWorkPhase::InitialBinding) == 0 &&
                GuardedFileCreationPhaseIndex(GuardedFileCreationWorkPhase::IntentRecordPublication) == 1 &&
                GuardedFileCreationPhaseIndex(GuardedFileCreationWorkPhase::TargetStagePreparation) == 2 &&
                GuardedFileCreationPhaseIndex(GuardedFileCreationWorkPhase::StageBoundRecordPublication) == 3 &&
                GuardedFileCreationPhaseIndex(GuardedFileCreationWorkPhase::DestinationInstallation) == 4 &&
                GuardedFileCreationPhaseIndex(GuardedFileCreationWorkPhase::FinalVerification) == 5,
            "phase indices map directly to the six-element metrics array");
        Require(!Generation::IsGuardedFileCreationWorkPhase(GuardedFileCreationWorkPhase::Count),
            "Count is a size, not an indexable work phase");
    }

    void TestFinalVerificationReasonProjectionIsSpecific()
    {
        using Generation::Detail::CreationApprovalFailureBoundary;
        using Generation::Detail::CreationApprovalSessionReason;
        using Generation::Detail::CreationApprovalSessionSummary;

        CreationApprovalSessionSummary summary;
        summary.FailureBoundary = CreationApprovalFailureBoundary::FinalVerification;
        summary.Reason = CreationApprovalSessionReason::PublicationUncertain;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::FinalVerificationFailed,
            "final publication reread failure is not mislabeled as journal publication failure");

        summary.Reason = CreationApprovalSessionReason::ArtifactNameOccupied;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::FinalVerificationFailed,
            "final artifact-name drift has a boundary-specific generic reason");
        summary.Reason = CreationApprovalSessionReason::NativeBindingChanged;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::FinalVerificationFailed,
            "final native drift is not mislabeled as an earlier parent failure");
        summary.Reason = CreationApprovalSessionReason::RecordPreparationFailed;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::FinalVerificationFailed,
            "generic final record verification failure maps to final verification");

        summary.Reason = CreationApprovalSessionReason::LimitExceeded;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::LimitExceeded,
            "specific final limit failures retain their reason");
        summary.Reason = CreationApprovalSessionReason::AllocationFailure;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::AllocationFailure,
            "specific final allocation failures retain their reason");

        summary.FailureBoundary = CreationApprovalFailureBoundary::IntentPublication;
        summary.Reason = CreationApprovalSessionReason::PublicationUncertain;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::JournalPublicationFailed,
            "phase-one publication failure remains distinct");
        summary.FailureBoundary = CreationApprovalFailureBoundary::StageBoundPublication;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::StageRecordPublicationFailed,
            "phase-two publication failure remains distinct");
        summary.FailureBoundary = CreationApprovalFailureBoundary::DestinationInstallation;
        Require(Generation::Detail::LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                GuardedFileCreationReason::InstallationFailed,
            "installation failure remains distinct");
    }

    void TestReportConstructionFailurePreservesNativeCertainty()
    {
        using Generation::Detail::CreationApprovalSessionReason;
        using Generation::Detail::CreationApprovalSessionStatus;
        using Generation::Detail::CreationApprovalSessionSummary;

        CreationApprovalSessionSummary verifiedInstall;
        verifiedInstall.Status = CreationApprovalSessionStatus::Ready;
        verifiedInstall.Reason = CreationApprovalSessionReason::None;
        verifiedInstall.IntentJournalRenameSucceeded = true;
        verifiedInstall.IntentJournalTemporaryContentVerified = true;
        verifiedInstall.IntentJournalContentVerified = true;
        verifiedInstall.IntentJournalPinnedForContinuation = true;
        verifiedInstall.IntentJournalFinalVerificationAttempted = true;
        verifiedInstall.IntentJournalFinalVerificationSucceeded = true;
        verifiedInstall.TargetStageCreated = true;
        verifiedInstall.TargetStageFlushed = true;
        verifiedInstall.TargetStageContentVerified = true;
        verifiedInstall.TargetStagePinnedForContinuation = true;
        verifiedInstall.StageBoundRecordRenameSucceeded = true;
        verifiedInstall.StageBoundRecordTemporaryContentVerified = true;
        verifiedInstall.StageBoundRecordContentVerified = true;
        verifiedInstall.StageBoundRecordPinnedForContinuation = true;
        verifiedInstall.StageBoundRecordFinalVerificationAttempted = true;
        verifiedInstall.StageBoundRecordFinalVerificationSucceeded = true;
        verifiedInstall.DestinationInstallationAttempted = true;
        verifiedInstall.DestinationInstalled = true;
        verifiedInstall.DestinationContentVerified = true;
        verifiedInstall.DestinationFinalContentVerified = true;
        verifiedInstall.DestinationFinalVerificationAttempted = true;
        verifiedInstall.DestinationFinalVerificationSucceeded = true;
        verifiedInstall.DestinationInstallOutcomeUncertain = false;

        GuardedFileCreationResult report;
        Generation::Detail::LiveExactFileCreationIntentTestAccess::ApplyResultConstructionFailure(
            report, verifiedInstall, GuardedFileCreationReason::NativeObservationUnverifiable);
        Require(report.Status == GuardedFileCreationStatus::Partial &&
                report.Reason == GuardedFileCreationReason::NativeObservationUnverifiable &&
                report.FailurePhase == GuardedFileCreationFailurePhase::ResultConstruction,
            "report assembly failure after verified install is Partial at result construction");
        Require(report.Installation.RenameSucceeded &&
                report.Installation.DestinationFinalContentVerified &&
                report.Installation.FinalVerificationSucceeded,
            "confirmed installation and final-read facts survive report assembly failure");
        Require(!report.Installation.MutationPossible &&
                !report.Installation.OutcomeUncertain && !report.OutcomeUncertain,
            "report assembly failure does not invent native mutation uncertainty");

        CreationApprovalSessionSummary uncertainJournal;
        uncertainJournal.Status = CreationApprovalSessionStatus::Unverifiable;
        uncertainJournal.Reason = CreationApprovalSessionReason::PublicationUncertain;
        uncertainJournal.IntentJournalTemporaryCreated = true;
        uncertainJournal.IntentJournalRenameAttempted = true;
        uncertainJournal.IntentJournalPublicationUncertain = true;
        uncertainJournal.JournalOrStageWasWritten = true;

        Generation::Detail::LiveExactFileCreationIntentTestAccess::ApplyResultConstructionFailure(
            report, uncertainJournal, GuardedFileCreationReason::UnexpectedFailure);
        Require(report.Status == GuardedFileCreationStatus::Uncertain &&
                report.OutcomeUncertain && report.IntentRecord.PublicationUncertain,
            "native journal uncertainty remains visible through report fallback");
        Require(!report.Installation.OutcomeUncertain &&
                !report.Installation.MutationPossible && !report.Installation.RenameSucceeded,
            "journal uncertainty does not become destination-install uncertainty");

        CreationApprovalSessionSummary possibleInstall;
        possibleInstall.Status = CreationApprovalSessionStatus::Unverifiable;
        possibleInstall.DestinationInstallationAttempted = true;
        possibleInstall.DestinationInstallOutcomeUncertain = true;
        Generation::Detail::LiveExactFileCreationIntentTestAccess::ApplyResultConstructionFailure(
            report, possibleInstall, GuardedFileCreationReason::AllocationFailure);
        Require(report.Status == GuardedFileCreationStatus::Uncertain &&
                report.OutcomeUncertain && report.Installation.OutcomeUncertain &&
                report.Installation.MutationPossible,
            "unconfirmed install uncertainty survives allocation fallback consistently");
    }

    void TestSuccessReportRequiresConsistentHistoricalAndFinalFacts()
    {
        const auto valid = MakeInternallyConsistentSuccessReport();
        Require(valid.IsSuccessfulReport(), "complete internally consistent report passes");

        RequireInconsistentReportRejected("available locators must all be exact and nonempty",
            [](auto& report) { report.Locators.StageRecordRelativePath.clear(); });
        RequireInconsistentReportRejected("an unavailable resource plan cannot report success",
            [](auto& report) { report.ResourcePlan.Available = false; });
        RequireInconsistentReportRejected("provisional resource plans cannot report success",
            [](auto& report) { report.ResourcePlan.LaterPhasesProvisional = true; });
        RequireInconsistentReportRejected("missing operation scan metrics are not zero metrics",
            [](auto& report) { report.OperationActualTotals.Scan.reset(); });
        RequireInconsistentReportRejected("phase metrics require an explicitly reserved phase row",
            [](auto& report) { report.PhaseMetrics[2].Actual.StreamMetadata.emplace(); });
        RequireInconsistentReportRejected("rename success requires a rename attempt",
            [](auto& report) { report.IntentRecord.RenameAttempted = false; });
        RequireInconsistentReportRejected("temp verification requires a flushed write",
            [](auto& report) { report.StageBoundRecord.Flushed = false; });
        RequireInconsistentReportRejected("stage creation requires an attempted create",
            [](auto& report) { report.TargetStage.CreateAttempted = false; });
        RequireInconsistentReportRejected("destination rename success requires an attempt",
            [](auto& report) { report.Installation.Attempted = false; });
        RequireInconsistentReportRejected("success requires the last exact destination readback",
            [](auto& report) { report.Installation.DestinationFinalContentVerified = false; });
        RequireInconsistentReportRejected("post-stage scope match requires an attempted scan",
            [](auto& report) { report.PostStageScopeScanAttempted = false; });
        RequireInconsistentReportRejected("pre-install scope match requires an attempted scan",
            [](auto& report) { report.PreInstallScopeScanAttempted = false; });
        RequireInconsistentReportRejected("final name/chain success requires an attempt",
            [](auto& report) { report.FinalNamesAndChainsVerificationAttempted = false; });
        RequireInconsistentReportRejected("a successful report requires each of six approvals once",
            [](auto& report) { report.ApprovalInvocations[4] = 0; });
        RequireInconsistentReportRejected("possible temporary journal residue blocks success",
            [](auto& report) { report.JournalTemporaryResidualArtifactPossible = true; });
        RequireInconsistentReportRejected("expected retained journals are not mislabeled as residue",
            [](auto& report) { report.IntentRecord.TemporaryResidualPossible = true; });
        RequireInconsistentReportRejected("missing raw manifest provenance blocks success",
            [](auto& report) { report.RawManifestHash.reset(); });
        RequireInconsistentReportRejected("empty digest sentinel is not available provenance",
            [](auto& report) {
                report.C2SemanticFingerprint = BootstrapForge::Domain::Types::Hash{};
            });
        RequireInconsistentReportRejected("possible unconfirmed mutation blocks success",
            [](auto& report) { report.Installation.MutationPossible = true; });
        RequireInconsistentReportRejected("omitted diagnostics cannot accompany success",
            [](auto& report) { report.DiagnosticsOmitted = 1; });
    }
}

int main()
{
    try
    {
        TestFullProtocolDefaultsFitOneFourScanOperation();
        TestExactAggregateCapsPassAndOneBelowFails();
        TestReviewedPolicyAndLaterScanCapsCannotBeSilentlyLowered();
        TestApprovalsAreExplicitAndAllSixAreRequired();
        TestDefaultResultCannotClaimSuccessOrInventEvidence();
        TestWorkPhaseIndicesAreExplicitAndZeroBased();
        TestFinalVerificationReasonProjectionIsSpecific();
        TestReportConstructionFailurePreservesNativeCertainty();
        TestSuccessReportRequiresConsistentHistoricalAndFinalFacts();
        std::cout << "9 guarded file creation contract groups passed\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Guarded file creation contract failure: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
