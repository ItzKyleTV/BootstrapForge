#pragma once

#include <BootstrapForge/CLI/CliApplication.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/Detail/CanonicalReplacementPathOrder.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExistingFileReplacement.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/LiveReconciliationPreview.hpp>

#include <string_view>
#include <optional>

namespace BootstrapForge::CLI::Details
{
    struct ExpectedReconciliationCreationIdentity final
    {
        std::optional<Domain::Types::Hash> RawManifestHash;
        std::optional<Domain::Types::Hash> C2SemanticFingerprint;
        std::optional<Domain::Types::Hash> E2IntentFingerprint;
        std::string_view SelectedRelativePath;
    };

    struct ExpectedReconciliationUpdateIdentity final
    {
        std::optional<Domain::Types::Hash> RawManifestHash;
        std::optional<Domain::Types::Hash> C2SemanticFingerprint;
        std::optional<Domain::Types::Hash> D1BatchIdentity;
    };

    [[nodiscard]] inline bool HasDefaultUpdateBindingLimits(
        const Infrastructure::Generation::LiveExistingFileReplacementLimits& value) noexcept
    {
        using namespace Infrastructure;
        const Generation::LiveExistingFileReplacementLimits defaults;
        const auto& actualPrep = value.Preparation;
        const auto& defaultPrep = defaults.Preparation;
        return value.MaxTargetFileReadBytes == defaults.MaxTargetFileReadBytes &&
            value.MaxAggregateTargetReadBytes == defaults.MaxAggregateTargetReadBytes &&
            value.MaxRetainedDirectoryHandles == defaults.MaxRetainedDirectoryHandles &&
            value.MaxDiagnostics == defaults.MaxDiagnostics &&
            value.MaxDiagnosticPathBytes == defaults.MaxDiagnosticPathBytes &&
            actualPrep.Journal.MaxEncodedBytes == defaultPrep.Journal.MaxEncodedBytes &&
            actualPrep.Journal.MaxSnapshotBytes == defaultPrep.Journal.MaxSnapshotBytes &&
            actualPrep.Journal.MaxEntries == defaultPrep.Journal.MaxEntries &&
            actualPrep.MaxPathBytes == defaultPrep.MaxPathBytes &&
            actualPrep.MaxComponentBytes == defaultPrep.MaxComponentBytes &&
            actualPrep.MaxLogicalIdBytes == defaultPrep.MaxLogicalIdBytes &&
            actualPrep.MaxWorkspaceIdentityBytes == defaultPrep.MaxWorkspaceIdentityBytes &&
            actualPrep.MaxMetadataBytes == defaultPrep.MaxMetadataBytes &&
            actualPrep.MaxCanonicalBytes == defaultPrep.MaxCanonicalBytes &&
            actualPrep.MaxPathPrefixEntries == defaultPrep.MaxPathPrefixEntries &&
            actualPrep.MaxFileBytes == defaultPrep.MaxFileBytes &&
            actualPrep.MaxInputBytes == defaultPrep.MaxInputBytes;
    }

    [[nodiscard]] inline bool HasDefaultD1PreparationLimits(
        const Infrastructure::Generation::ExactByteReplacementPreparationLimits& value) noexcept
    {
        const Infrastructure::Generation::ExactByteReplacementPreparationLimits defaults;
        return value.Journal.MaxEncodedBytes == defaults.Journal.MaxEncodedBytes &&
            value.Journal.MaxSnapshotBytes == defaults.Journal.MaxSnapshotBytes &&
            value.Journal.MaxEntries == defaults.Journal.MaxEntries &&
            value.MaxPathBytes == defaults.MaxPathBytes &&
            value.MaxComponentBytes == defaults.MaxComponentBytes &&
            value.MaxLogicalIdBytes == defaults.MaxLogicalIdBytes &&
            value.MaxWorkspaceIdentityBytes == defaults.MaxWorkspaceIdentityBytes &&
            value.MaxMetadataBytes == defaults.MaxMetadataBytes &&
            value.MaxCanonicalBytes == defaults.MaxCanonicalBytes &&
            value.MaxPathPrefixEntries == defaults.MaxPathPrefixEntries &&
            value.MaxFileBytes == defaults.MaxFileBytes &&
            value.MaxInputBytes == defaults.MaxInputBytes;
    }

    [[nodiscard]] inline bool HasConsistentNotRequiredUpdateEvidence(
        const Infrastructure::Generation::LiveExistingFileReplacementResult& prepared) noexcept
    {
        using namespace Infrastructure;
        using Generation::LiveExistingFileReplacementStatus;
        if (prepared.Status() != LiveExistingFileReplacementStatus::NotRequired ||
            !prepared.Succeeded() || !prepared.Identity() || prepared.Prepared() ||
            !prepared.RequestedLimits() ||
            !HasDefaultUpdateBindingLimits(*prepared.RequestedLimits()))
            return false;
        const auto& identity = *prepared.Identity();
        const auto& reviewed = identity.Reviewed;
        const auto& observed = identity.Observed;
        const auto& metrics = prepared.Metrics();
        const Filesystem::PhysicalSnapshotLimits scan;
        const Reconciliation::ReconciliationPreviewLimits preview;
        const auto sameRoot = [](const auto& left, const auto& right) noexcept
        {
            return left.Version == right.Version &&
                left.CanonicalPath == right.CanonicalPath &&
                left.PhysicalId == right.PhysicalId;
        };
        const auto sameScan = [](const auto& left, const auto& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxDepth == right.MaxDepth &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxFileBytes == right.MaxFileBytes &&
                left.MaxAggregateBytes == right.MaxAggregateBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        };
        const auto samePreview = [](const auto& left, const auto& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxExcludedEntries == right.MaxExcludedEntries &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxTotalPathBytes == right.MaxTotalPathBytes &&
                left.MaxRetainedTextBytes == right.MaxRetainedTextBytes &&
                left.MaxFingerprintBytes == right.MaxFingerprintBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        };
        return !identity.JournalWorkspaceIdentity.empty() &&
            !reviewed.RawManifestHash.IsEmpty() &&
            reviewed.RawManifestHash == observed.RawManifestHash &&
            !reviewed.C2SemanticFingerprint.IsEmpty() &&
            reviewed.C2SemanticFingerprint == observed.C2SemanticFingerprint &&
            sameRoot(reviewed.Root, observed.Root) &&
            sameScan(reviewed.ScanLimits, observed.ScanLimits) &&
            sameScan(observed.ScanLimits, scan) &&
            samePreview(reviewed.PreviewLimits, observed.PreviewLimits) &&
            samePreview(observed.PreviewLimits, preview) &&
            reviewed.C2FingerprintVersion ==
                Reconciliation::ReconciliationPreview::FingerprintVersion() &&
            observed.C2FingerprintVersion == reviewed.C2FingerprintVersion &&
            reviewed.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            observed.ScanPolicyVersion == reviewed.ScanPolicyVersion &&
            metrics.PhysicalScanAttempted && metrics.PhysicalScanMetricsAvailable &&
            metrics.RebuiltPreviewAttempted && metrics.RebuiltPreviewMetricsAvailable &&
            metrics.CandidateClassificationComplete &&
            metrics.CandidateEntriesExamined == metrics.RebuiltPreview.EntriesProduced &&
            metrics.CandidateConflictsObserved == 0 &&
            metrics.CandidateEntriesExamined ==
                metrics.ReviewedUpdateCandidates + metrics.DeferredCreateCandidates +
                metrics.InformationalUnmanagedExtras + metrics.CandidateUnchangedEntriesObserved &&
            metrics.ReviewedUpdateCandidates == 0 &&
            metrics.TargetVerificationMetricsAvailable && metrics.TargetFilesVerified == 0;
    }

    [[nodiscard]] inline bool HasConsistentReadyUpdateEvidence(
        const Infrastructure::Generation::LiveExistingFileReplacementResult& prepared)
    {
        using namespace Infrastructure;
        using Generation::LiveExistingFileReplacementStatus;
        if (prepared.Status() != LiveExistingFileReplacementStatus::Ready ||
            !prepared.Succeeded() || !prepared.Identity() || !prepared.Prepared() ||
            !prepared.RequestedLimits() ||
            !HasDefaultUpdateBindingLimits(*prepared.RequestedLimits()))
            return false;

        const auto& identity = *prepared.Identity();
        const auto& value = *prepared.Prepared();
        if (!value.IsReady() ||
            value.Disposition() != Generation::RecoveryJournalReplacementDisposition::RecordReady ||
            !value.Record() || !value.Provenance() || !value.EncodedBytesBlake3() ||
            value.EncodedBytesBlake3()->IsEmpty() || value.EncodedBytesRequired() == 0 ||
            !HasDefaultD1PreparationLimits(prepared.RequestedLimits()->Preparation))
            return false;

        const auto& record = *value.Record();
        const auto& provenance = *value.Provenance();
        const auto& reviewed = identity.Reviewed;
        const auto& observed = identity.Observed;
        const Filesystem::PhysicalSnapshotLimits defaultScan;
        const Reconciliation::ReconciliationPreviewLimits defaultPreview;
        const auto sameRoot = [](const auto& left, const auto& right) noexcept
        {
            return left.Version == right.Version &&
                left.CanonicalPath == right.CanonicalPath &&
                left.PhysicalId == right.PhysicalId;
        };
        const auto sameScan = [](const auto& left, const auto& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxDepth == right.MaxDepth &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxFileBytes == right.MaxFileBytes &&
                left.MaxAggregateBytes == right.MaxAggregateBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        };
        const auto samePreview = [](const auto& left, const auto& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxExcludedEntries == right.MaxExcludedEntries &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxTotalPathBytes == right.MaxTotalPathBytes &&
                left.MaxRetainedTextBytes == right.MaxRetainedTextBytes &&
                left.MaxFingerprintBytes == right.MaxFingerprintBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        };
        const auto& targets = provenance.Targets();
        const auto& recordEntries = record.Entries();
        const auto& metrics = prepared.Metrics();
        if (record.Version() != Generation::RecoveryJournalRecord::CurrentVersion ||
            record.IntegrityBlake3().size() != 64 ||
            record.WorkspaceIdentity().empty() || identity.JournalWorkspaceIdentity.empty() ||
            reviewed.Root.Version.empty() || reviewed.Root.CanonicalPath.empty() ||
            reviewed.Root.PhysicalId.empty() ||
            record.WorkspaceIdentity() != identity.JournalWorkspaceIdentity ||
            provenance.JournalWorkspaceIdentityCandidate() != record.WorkspaceIdentity() ||
            provenance.OperationKind() != Generation::ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes ||
            provenance.BatchIdentity().IsEmpty() ||
            provenance.RawManifestHash().IsEmpty() || provenance.C2SemanticFingerprint().IsEmpty() ||
            reviewed.RawManifestHash.IsEmpty() || observed.RawManifestHash.IsEmpty() ||
            reviewed.C2SemanticFingerprint.IsEmpty() || observed.C2SemanticFingerprint.IsEmpty() ||
            reviewed.RawManifestHash != provenance.RawManifestHash() ||
            observed.RawManifestHash != provenance.RawManifestHash() ||
            reviewed.C2SemanticFingerprint != provenance.C2SemanticFingerprint() ||
            observed.C2SemanticFingerprint != provenance.C2SemanticFingerprint() ||
            !sameRoot(reviewed.Root, observed.Root) ||
            provenance.C2RootIdentityVersion() != reviewed.Root.Version ||
            provenance.C2CanonicalRootPath() != reviewed.Root.CanonicalPath ||
            provenance.C2RootPhysicalId() != reviewed.Root.PhysicalId ||
            provenance.C2FingerprintVersion() != reviewed.C2FingerprintVersion ||
            provenance.C2FingerprintVersion() != observed.C2FingerprintVersion ||
            provenance.ScanPolicyVersion() != reviewed.ScanPolicyVersion ||
            provenance.ScanPolicyVersion() != observed.ScanPolicyVersion ||
            provenance.C2FingerprintVersion() != Reconciliation::ReconciliationPreview::FingerprintVersion() ||
            provenance.ScanPolicyVersion() != Filesystem::PhysicalSnapshotPolicyVersion ||
            !sameScan(reviewed.ScanLimits, observed.ScanLimits) ||
            !sameScan(reviewed.ScanLimits, defaultScan) ||
            !samePreview(reviewed.PreviewLimits, observed.PreviewLimits) ||
            !samePreview(reviewed.PreviewLimits, defaultPreview) ||
            targets.empty() ||
            targets.size() != recordEntries.size() ||
            provenance.ChangedEntryCount() != targets.size() || provenance.NoOpEntryCount() != 0 ||
            metrics.ReviewedUpdateCandidates != targets.size() ||
            !metrics.PhysicalScanAttempted || !metrics.PhysicalScanMetricsAvailable ||
            !metrics.RebuiltPreviewAttempted || !metrics.RebuiltPreviewMetricsAvailable ||
            !metrics.CandidateClassificationAttempted ||
            !metrics.CandidateClassificationComplete ||
            metrics.CandidateEntriesExamined != metrics.RebuiltPreview.EntriesProduced ||
            metrics.CandidateConflictsObserved != 0 ||
            metrics.CandidateEntriesExamined !=
                metrics.ReviewedUpdateCandidates + metrics.DeferredCreateCandidates +
                metrics.InformationalUnmanagedExtras + metrics.CandidateUnchangedEntriesObserved ||
            !metrics.TargetVerificationMetricsAvailable ||
            metrics.TargetFilesVerified != targets.size())
            return false;

        for (std::size_t index = 0; index < targets.size(); ++index)
        {
            const auto& target = targets[index];
            const auto& recordEntry = recordEntries[index];
            if (target.IsNoOp() || target.RelativePath().empty() ||
                target.DesiredLogicalId().empty() || target.ObservedPhysicalId().empty() ||
                target.BeforeBlake3().IsEmpty() || target.AfterBlake3().IsEmpty() ||
                (index != 0 &&
                    (Generation::Detail::CompareFoldedReplacementPaths(
                        targets[index - 1].RelativePath(), target.RelativePath()) == 0 ||
                     Generation::Detail::CompareCanonicalReplacementPaths(
                        targets[index - 1].RelativePath(), target.RelativePath()) >= 0)) ||
                recordEntry.RelativePath() != target.RelativePath() ||
                recordEntry.OriginalBytes().size() != target.BeforeSize() ||
                recordEntry.ProposedBytes().size() != target.AfterSize() ||
                recordEntry.OriginalBlake3() != target.BeforeBlake3().ToHex() ||
                recordEntry.ProposedBlake3() != target.AfterBlake3().ToHex())
                return false;
        }
        return true;
    }

    [[nodiscard]] inline bool MatchesExpectedReconciliationUpdateIdentity(
        const Infrastructure::Generation::LiveExistingFileReplacementResult& prepared,
        const ExpectedReconciliationUpdateIdentity& expected)
    {
        using namespace Infrastructure;
        if (!HasConsistentReadyUpdateEvidence(prepared) ||
            !expected.RawManifestHash || !expected.C2SemanticFingerprint ||
            !expected.D1BatchIdentity || expected.RawManifestHash->IsEmpty() ||
            expected.C2SemanticFingerprint->IsEmpty() || expected.D1BatchIdentity->IsEmpty())
            return false;

        const auto& identity = *prepared.Identity();
        const auto& batch = *prepared.Prepared();
        const auto& provenance = *batch.Provenance();
        const auto& reviewed = identity.Reviewed;
        const auto& observed = identity.Observed;
        const Filesystem::PhysicalSnapshotLimits defaultScan;
        const Reconciliation::ReconciliationPreviewLimits defaultPreview;
        const auto sameRoot = [](const auto& left, const auto& right) noexcept
        {
            return left.Version == right.Version &&
                left.CanonicalPath == right.CanonicalPath &&
                left.PhysicalId == right.PhysicalId;
        };
        const auto sameScan = [](const auto& value, const auto& limits) noexcept
        {
            return value.MaxEntries == limits.MaxEntries &&
                value.MaxDepth == limits.MaxDepth &&
                value.MaxPathBytes == limits.MaxPathBytes &&
                value.MaxFileBytes == limits.MaxFileBytes &&
                value.MaxAggregateBytes == limits.MaxAggregateBytes &&
                value.MaxDiagnostics == limits.MaxDiagnostics;
        };
        const auto samePreview = [](const auto& value, const auto& limits) noexcept
        {
            return value.MaxEntries == limits.MaxEntries &&
                value.MaxExcludedEntries == limits.MaxExcludedEntries &&
                value.MaxPathBytes == limits.MaxPathBytes &&
                value.MaxTotalPathBytes == limits.MaxTotalPathBytes &&
                value.MaxRetainedTextBytes == limits.MaxRetainedTextBytes &&
                value.MaxFingerprintBytes == limits.MaxFingerprintBytes &&
                value.MaxDiagnostics == limits.MaxDiagnostics;
        };
        return provenance.OperationKind() ==
                Generation::ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes &&
            provenance.BatchIdentity() == *expected.D1BatchIdentity &&
            provenance.RawManifestHash() == *expected.RawManifestHash &&
            provenance.C2SemanticFingerprint() == *expected.C2SemanticFingerprint &&
            reviewed.RawManifestHash == *expected.RawManifestHash &&
            observed.RawManifestHash == *expected.RawManifestHash &&
            reviewed.C2SemanticFingerprint == *expected.C2SemanticFingerprint &&
            observed.C2SemanticFingerprint == *expected.C2SemanticFingerprint &&
            sameRoot(reviewed.Root, observed.Root) &&
            sameScan(reviewed.ScanLimits, defaultScan) &&
            sameScan(observed.ScanLimits, defaultScan) &&
            samePreview(reviewed.PreviewLimits, defaultPreview) &&
            samePreview(observed.PreviewLimits, defaultPreview) &&
            reviewed.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            observed.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            reviewed.C2FingerprintVersion == Reconciliation::ReconciliationPreview::FingerprintVersion() &&
            observed.C2FingerprintVersion == Reconciliation::ReconciliationPreview::FingerprintVersion();
    }

    inline bool HasDefaultCreationIdentityPolicies(
        const Infrastructure::Generation::PreparedExactFileCreationIntent& intent) noexcept
    {
        using namespace Infrastructure;
        const Application::Manifest::DesiredManifestValidationPolicy desired;
        const Filesystem::PhysicalSnapshotLimits scan;
        const Reconciliation::ReconciliationPreviewLimits preview;
        const Generation::ExactFileCreationIntentLimits intentLimits;
        const auto& binding = intent.Binding();
        const auto& appliedDesired = binding.DesiredValidationLimits;
        const auto& appliedScan = binding.ScanLimits;
        const auto& appliedPreview = binding.PreviewLimits;
        const auto& appliedIntent = intent.Limits();
        return binding.DesiredManifestVersion == 1 &&
            binding.DesiredManifestPolicyVersion ==
                Application::Manifest::DesiredManifestValidationPolicyVersion &&
            binding.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            binding.C2FingerprintVersion == Reconciliation::ReconciliationPreview::FingerprintVersion() &&
            appliedDesired.MaxManifestBytes == desired.MaxManifestBytes &&
            appliedDesired.MaxResourcesAndRelationships == desired.MaxResourcesAndRelationships &&
            appliedDesired.MaxPathBytes == desired.MaxPathBytes &&
            appliedDesired.MaxFileContentBytes == desired.MaxFileContentBytes &&
            appliedDesired.MaxTotalContentBytes == desired.MaxTotalContentBytes &&
            appliedDesired.MaxNestingDepth == desired.MaxNestingDepth &&
            appliedDesired.MaxStructuralEvents == desired.MaxStructuralEvents &&
            appliedDesired.MaxDiagnostics == desired.MaxDiagnostics &&
            appliedScan.MaxEntries == scan.MaxEntries && appliedScan.MaxDepth == scan.MaxDepth &&
            appliedScan.MaxPathBytes == scan.MaxPathBytes && appliedScan.MaxFileBytes == scan.MaxFileBytes &&
            appliedScan.MaxAggregateBytes == scan.MaxAggregateBytes &&
            appliedScan.MaxDiagnostics == scan.MaxDiagnostics &&
            appliedPreview.MaxEntries == preview.MaxEntries &&
            appliedPreview.MaxExcludedEntries == preview.MaxExcludedEntries &&
            appliedPreview.MaxPathBytes == preview.MaxPathBytes &&
            appliedPreview.MaxTotalPathBytes == preview.MaxTotalPathBytes &&
            appliedPreview.MaxRetainedTextBytes == preview.MaxRetainedTextBytes &&
            appliedPreview.MaxFingerprintBytes == preview.MaxFingerprintBytes &&
            appliedPreview.MaxDiagnostics == preview.MaxDiagnostics &&
            appliedIntent.MaxPathBytes == intentLimits.MaxPathBytes &&
            appliedIntent.MaxComponentBytes == intentLimits.MaxComponentBytes &&
            appliedIntent.MaxLogicalIdBytes == intentLimits.MaxLogicalIdBytes &&
            appliedIntent.MaxPreviewEntries == intentLimits.MaxPreviewEntries &&
            appliedIntent.MaxParentDirectories == intentLimits.MaxParentDirectories &&
            appliedIntent.MaxDesiredFileBytes == intentLimits.MaxDesiredFileBytes &&
            appliedIntent.MaxMetadataBytes == intentLimits.MaxMetadataBytes &&
            appliedIntent.MaxCanonicalBytes == intentLimits.MaxCanonicalBytes;
    }

    [[nodiscard]]
    inline bool MatchesExpectedReconciliationCreationIdentity(
        const Infrastructure::Generation::ExactFileCreationIntentPreparationResult& prepared,
        const ExpectedReconciliationCreationIdentity& expected) noexcept
    {
        if (!prepared.Succeeded() || !expected.RawManifestHash ||
            !expected.C2SemanticFingerprint || !expected.E2IntentFingerprint ||
            expected.RawManifestHash->IsEmpty() ||
            expected.C2SemanticFingerprint->IsEmpty() ||
            expected.E2IntentFingerprint->IsEmpty() ||
            expected.SelectedRelativePath.empty() || !prepared.Intent)
            return false;
        const auto& intent = *prepared.Intent;
        return intent.IsReady() && HasDefaultCreationIdentityPolicies(intent) &&
            intent.RelativePath() == expected.SelectedRelativePath &&
            intent.DesiredKind() == Domain::Models::ResourceKind::File &&
            intent.PreimageState() ==
                Infrastructure::Generation::ExactFileCreationPreimageState::Absent &&
            intent.DestinationObservation() ==
                Infrastructure::Generation::ExactFileCreationObservedDestination::NotObservedInSnapshot &&
            !intent.NativeAbsenceVerified() && intent.IntentIdentity() &&
            *intent.IntentIdentity() == *expected.E2IntentFingerprint &&
            intent.Binding().RawManifestHash == *expected.RawManifestHash &&
            intent.Binding().C2SemanticFingerprint == *expected.C2SemanticFingerprint;
    }

    [[nodiscard]]
    constexpr bool ReconciliationPreviewOutputOmitted(
        bool evidenceArrayOmitted,
        bool upstreamDiagnosticsOmitted,
        bool boundedTruncated,
        bool doesNotFit) noexcept
    {
        return evidenceArrayOmitted || upstreamDiagnosticsOmitted ||
            boundedTruncated || doesNotFit;
    }

    [[nodiscard]]
    constexpr CliExitCode ReconciliationPreviewExitCode(
        Infrastructure::Reconciliation::LiveReconciliationStatus status,
        bool scopeMatches,
        bool rawManifestMatches,
        bool evidenceOmitted) noexcept
    {
        using Status = Infrastructure::Reconciliation::LiveReconciliationStatus;
        switch (status)
        {
        case Status::Blocked:
        case Status::Unsupported:
        case Status::Unverifiable:
            return CliExitCode::FilesystemFailure;
        case Status::Changed:
        case Status::Incomplete:
            return CliExitCode::PartialExecution;
        case Status::Match:
            if (!scopeMatches || !rawManifestMatches)
                return CliExitCode::FilesystemFailure;
            return evidenceOmitted ? CliExitCode::PartialExecution : CliExitCode::Success;
        }
        return CliExitCode::FilesystemFailure;
    }

    [[nodiscard]]
    constexpr bool ReconciliationPreviewHandoffAllowed(
        CliExitCode initialExitCode,
        bool initialEligible,
        bool currentMatch,
        bool evidenceOmitted) noexcept
    {
        return initialExitCode == CliExitCode::Success &&
            initialEligible && currentMatch && !evidenceOmitted;
    }
}
