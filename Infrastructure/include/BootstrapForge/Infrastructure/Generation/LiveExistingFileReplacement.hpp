#pragma once

#include <BootstrapForge/Infrastructure/Generation/ExactByteReplacementPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace BootstrapForge::Application::Manifest
{
    class DesiredManifestValidationResult;
}

namespace BootstrapForge::Infrastructure::Generation
{
    namespace Detail
    {
        class LiveExistingFileReplacementTestAccess;
        class LiveExistingFileReplacementImplementation;
    }

    enum class LiveExistingFileReplacementStatus
    {
        Ready,
        NotRequired,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    enum class LiveExistingFileReplacementReason
    {
        None,
        InvalidLimits,
        UnsupportedPlatform,
        UnsafeWorkspaceRoot,
        DesiredEvidenceNotReady,
        ReviewedPreviewNotReady,
        RawManifestProvenanceChanged,
        SemanticPreviewChanged,
        RootIdentityChanged,
        PolicyChanged,
        PhysicalScanBlocked,
        PhysicalScanIncomplete,
        PreviewNotReady,
        WorkspaceIdentityUnavailable,
        NativeTargetUnverifiable,
        TargetChangedSinceScan,
        TargetAlias,
        TargetReadLimitExceeded,
        PreparationFailed,
        CodecBridgeFailed,
        AllocationFailure,
        UnexpectedFailure
    };

    struct LiveExistingFileReplacementLimits final
    {
        ExactByteReplacementPreparationLimits Preparation;
        // Bounds the additional native target verification pass. This is
        // accounted separately from ScanDetailed's full-workspace read budget.
        std::size_t MaxTargetFileReadBytes = 48u * 1024u * 1024u;
        std::size_t MaxAggregateTargetReadBytes = 256u * 1024u * 1024u;
        std::size_t MaxRetainedDirectoryHandles = 16'384;
        std::size_t MaxDiagnostics = 32;
        std::size_t MaxDiagnosticPathBytes = 4'096;
    };

    struct LiveExistingFileReplacementMetrics final
    {
        // True immediately before the D2A ScanDetailed call. This lets callers
        // distinguish early native-binding rejection from an attempted scan.
        bool PhysicalScanAttempted = false;
        // Metrics become available only after the corresponding call returns.
        bool PhysicalScanMetricsAvailable = false;
        bool RebuiltPreviewAttempted = false;
        bool RebuiltPreviewMetricsAvailable = false;
        bool CandidateClassificationAttempted = false;
        bool CandidateClassificationComplete = false;
        std::size_t CandidateEntriesExamined = 0;
        std::size_t CandidateUnchangedEntriesObserved = 0;
        std::size_t CandidateConflictsObserved = 0;
        bool TargetVerificationMetricsAvailable = false;
        Filesystem::PhysicalSnapshotMetrics PhysicalScan;
        Reconciliation::ReconciliationPreviewMetrics RebuiltPreview;
        std::size_t ReviewedUpdateCandidates = 0;
        std::size_t DeferredCreateCandidates = 0;
        std::size_t InformationalUnmanagedExtras = 0;
        std::size_t TargetFilesVerified = 0;
        std::size_t TargetBytesRead = 0;
        std::size_t TargetBytesCompared = 0;
        std::size_t DiagnosticsOmitted = 0;
    };

    struct LiveExistingFileReplacementComparisonIdentity final
    {
        Filesystem::PhysicalSnapshotRootIdentity Root;
        Domain::Types::Hash RawManifestHash;
        Domain::Types::Hash C2SemanticFingerprint;
        std::string C2FingerprintVersion;
        std::string ScanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
    };

    struct LiveExistingFileReplacementIdentity final
    {
        // Store's v1 identity derived from an opened native workspace handle.
        std::string JournalWorkspaceIdentity;
        LiveExistingFileReplacementComparisonIdentity Reviewed;
        LiveExistingFileReplacementComparisonIdentity Observed;
    };

    struct LiveExistingFileReplacementDiagnostic final
    {
        LiveExistingFileReplacementReason Reason =
            LiveExistingFileReplacementReason::UnexpectedFailure;
        std::string RelativePath;
    };

    // Read-only result. Ready contains a checked v1 journal record; NotRequired
    // means the fresh observation contained no changed existing-file updates.
    // Neither status grants approval or execution authority, and all native
    // handles are closed when PrepareExistingFileUpdates returns.
    class LiveExistingFileReplacementResult final
    {
    public:
        LiveExistingFileReplacementResult(const LiveExistingFileReplacementResult&) = delete;
        LiveExistingFileReplacementResult& operator=(const LiveExistingFileReplacementResult&) = delete;
        LiveExistingFileReplacementResult(LiveExistingFileReplacementResult&& other) noexcept;
        LiveExistingFileReplacementResult& operator=(LiveExistingFileReplacementResult&& other) noexcept;

        [[nodiscard]] LiveExistingFileReplacementStatus Status() const noexcept { return m_status; }
        [[nodiscard]] LiveExistingFileReplacementReason Reason() const noexcept { return m_reason; }
        [[nodiscard]] bool Succeeded() const noexcept
        {
            return (m_status == LiveExistingFileReplacementStatus::Ready &&
                       m_identity && m_prepared && m_prepared->IsReady() &&
                       m_prepared->Disposition() == RecoveryJournalReplacementDisposition::RecordReady) ||
                (m_status == LiveExistingFileReplacementStatus::NotRequired && m_identity && !m_prepared);
        }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool RemainsFreshAfterReturn() const noexcept { return false; }
        [[nodiscard]] const std::optional<LiveExistingFileReplacementIdentity>& Identity() const noexcept
        { return m_identity; }
        [[nodiscard]] const std::optional<PreparedRecoveryJournalReplacement>& Prepared() const noexcept
        { return m_prepared; }
        // Exact caller-supplied limits. They are requested limits on failures;
        // successful results used these same limits for the operation.
        [[nodiscard]] const std::optional<LiveExistingFileReplacementLimits>& RequestedLimits() const noexcept
        { return m_requestedLimits; }
        [[nodiscard]] const LiveExistingFileReplacementMetrics& Metrics() const noexcept { return m_metrics; }
        [[nodiscard]] const std::vector<LiveExistingFileReplacementDiagnostic>& Diagnostics() const noexcept
        { return m_diagnostics; }

    private:
        friend class LiveExistingFileReplacementPreparer;
        friend class Detail::LiveExistingFileReplacementImplementation;
        explicit LiveExistingFileReplacementResult(LiveExistingFileReplacementStatus status) noexcept
            : m_status(status) {}
        void Invalidate() noexcept;

        LiveExistingFileReplacementStatus m_status = LiveExistingFileReplacementStatus::Blocked;
        LiveExistingFileReplacementReason m_reason = LiveExistingFileReplacementReason::None;
        std::optional<LiveExistingFileReplacementIdentity> m_identity;
        std::optional<PreparedRecoveryJournalReplacement> m_prepared;
        std::optional<LiveExistingFileReplacementLimits> m_requestedLimits;
        LiveExistingFileReplacementMetrics m_metrics;
        std::vector<LiveExistingFileReplacementDiagnostic> m_diagnostics;
    };

    class LiveExistingFileReplacementPreparer final
    {
    public:
        // Explicitly update-only: create candidates are reported as deferred,
        // and unmanaged extras are informational. No file is created, deleted,
        // renamed, journal-published, or modified by this operation.
        [[nodiscard]] LiveExistingFileReplacementResult PrepareExistingFileUpdates(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            const LiveExistingFileReplacementLimits& limits = {}) const;

    private:
        friend class Detail::LiveExistingFileReplacementTestAccess;
        friend class Detail::LiveExistingFileReplacementImplementation;
    };
}
