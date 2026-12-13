#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace BootstrapForge::Infrastructure::Reconciliation
{
    enum class LiveReconciliationStatus
    {
        Match,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    enum class LiveReconciliationReason
    {
        InvalidLimits,
        DesiredEvidenceNotReady,
        ReviewedPreviewNotReady,
        ReviewedIdentityUnavailable,
        PhysicalScanBlocked,
        PhysicalScanIncomplete,
        UnsupportedPlatform,
        RebuiltPreviewNotReady,
        RootIdentityChanged,
        ScanPolicyChanged,
        PreviewPolicyChanged,
        SemanticPreviewChanged,
        RawManifestProvenanceChanged,
        AllocationFailure,
        UnexpectedFailure
    };

    struct LiveReconciliationLimits final
    {
        Filesystem::PhysicalSnapshotLimits Physical;
        ReconciliationPreviewLimits Preview;
        // Bounds returned path/exclusion summaries and diagnostic locators.
        // Identity metadata is separately bounded by scanner/C2 policies.
        std::size_t MaxEvidenceEntries = 2'048;
        std::size_t MaxPathBytes = 4'096;
        std::size_t MaxRetainedTextBytes = 4 * 1024 * 1024;
        std::size_t MaxDiagnostics = 32;
    };

    struct LiveReconciliationIdentity final
    {
        std::string FingerprintVersion;
        std::optional<Domain::Types::Hash> SemanticFingerprint;
        std::optional<Domain::Types::Hash> RawManifestHash;
        Filesystem::PhysicalSnapshotRootIdentity Root;
        std::string ScanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits PhysicalLimits;
        ReconciliationPreviewLimits PreviewLimits;
    };

    struct LiveReconciliationEntrySummary final
    {
        // Exact observed spelling on this side of the comparison. Keeping both
        // side summaries preserves case-only rename evidence.
        std::string RelativePath;
        ReconciliationPreviewAction Action = ReconciliationPreviewAction::Conflict;
        ReconciliationPreviewReason Reason = ReconciliationPreviewReason::None;
        std::optional<std::string> RelatedPath;
        std::optional<Application::Manifest::ManifestResourceKind> DesiredKind;
        std::optional<std::string> DesiredLogicalId;
        std::optional<std::uint64_t> DesiredRawSizeBytes;
        std::optional<Domain::Types::Hash> DesiredRawBlake3;
        bool DesiredIsImplicitDirectory = false;
        std::optional<Domain::Models::ResourceKind> CurrentKind;
        std::optional<Domain::Types::Hash> CurrentLogicalId;
        std::optional<std::string> CurrentPhysicalId;
        std::optional<std::uint64_t> CurrentRawSizeBytes;
        std::optional<Domain::Types::Hash> CurrentRawBlake3;
        bool NativeDestinationAvailabilityVerified = false;
    };

    struct LiveReconciliationPathEvidence final
    {
        // Ordered by the conservative ASCII case-folded path key. Unchanged
        // create/update candidates are retained as informational evidence.
        std::string RelativePath;
        bool Changed = false;
        std::optional<LiveReconciliationEntrySummary> Reviewed;
        std::optional<LiveReconciliationEntrySummary> Observed;
    };

    struct LiveReconciliationDiagnostic final
    {
        LiveReconciliationReason Reason = LiveReconciliationReason::UnexpectedFailure;
        std::string RelativePath;
        std::optional<ReconciliationPreviewDiagnosticCode> PreviewCode;
    };

    struct LiveReconciliationExclusionSummary final
    {
        std::string RelativePath;
        Filesystem::PhysicalSnapshotExcludedKind Kind =
            Filesystem::PhysicalSnapshotExcludedKind::Other;
        Filesystem::PhysicalSnapshotExclusionReason Reason =
            Filesystem::PhysicalSnapshotExclusionReason::InternalMetadata;
    };

    struct LiveReconciliationExclusionEvidence final
    {
        std::string RelativePath;
        bool Changed = false;
        std::optional<LiveReconciliationExclusionSummary> Reviewed;
        std::optional<LiveReconciliationExclusionSummary> Observed;
    };

    struct LiveReconciliationMetrics final
    {
        Filesystem::PhysicalSnapshotMetrics PhysicalScan;
        ReconciliationPreviewMetrics RebuiltPreview;
        std::size_t ReviewedEntries = 0;
        std::size_t ObservedEntries = 0;
        std::size_t ComparedPaths = 0;
        std::size_t PathEvidenceReturned = 0;
        std::size_t PathEvidenceOmitted = 0;
        std::size_t ReviewedExclusions = 0;
        std::size_t ObservedExclusions = 0;
        std::size_t ExclusionEvidenceReturned = 0;
        std::size_t ExclusionEvidenceOmitted = 0;
        std::size_t UnresolvedCreateCandidates = 0;
        std::size_t InformationalUpdateCandidates = 0;
        std::size_t DiagnosticsOmitted = 0;
        std::size_t UpstreamDiagnosticsOmitted = 0;
        std::size_t RetainedTextBytes = 0;
    };

    // A move-only, bounded report. A Match means semantic scope and exact raw
    // manifest provenance matched during the interval of one complete scan.
    // It is
    // not a lock, approval, destination-absence proof, or execution plan.
    class LiveReconciliationPreviewResult final
    {
    public:
        LiveReconciliationPreviewResult(const LiveReconciliationPreviewResult&) = delete;
        LiveReconciliationPreviewResult& operator=(const LiveReconciliationPreviewResult&) = delete;
        LiveReconciliationPreviewResult(LiveReconciliationPreviewResult&& other) noexcept;
        LiveReconciliationPreviewResult& operator=(LiveReconciliationPreviewResult&& other) noexcept;

        [[nodiscard]] LiveReconciliationStatus Status() const noexcept { return m_status; }
        [[nodiscard]] bool ScopeComparisonMatches() const noexcept { return m_scopeComparisonMatches; }
        [[nodiscard]] bool ExactRawManifestProvenanceMatches() const noexcept { return m_rawManifestMatches; }
        [[nodiscard]] bool NativeDestinationAvailabilityVerified() const noexcept { return false; }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool RemainsFreshAfterReturn() const noexcept { return false; }
        [[nodiscard]] const std::optional<LiveReconciliationIdentity>& ReviewedIdentity() const noexcept { return m_reviewedIdentity; }
        [[nodiscard]] const std::optional<LiveReconciliationIdentity>& ObservedIdentity() const noexcept { return m_observedIdentity; }
        [[nodiscard]] const std::vector<LiveReconciliationPathEvidence>& PathEvidence() const noexcept { return m_pathEvidence; }
        [[nodiscard]] const std::vector<LiveReconciliationExclusionEvidence>& ExclusionEvidence() const noexcept { return m_exclusionEvidence; }
        [[nodiscard]] const std::vector<LiveReconciliationDiagnostic>& Diagnostics() const noexcept { return m_diagnostics; }
        [[nodiscard]] const LiveReconciliationMetrics& Metrics() const noexcept { return m_metrics; }

    private:
        friend class LiveReconciliationPreviewBuilder;
        friend struct LiveReconciliationPreviewAccess;
        explicit LiveReconciliationPreviewResult(LiveReconciliationStatus status) noexcept : m_status(status) {}

        LiveReconciliationStatus m_status = LiveReconciliationStatus::Blocked;
        bool m_scopeComparisonMatches = false;
        bool m_rawManifestMatches = false;
        std::optional<LiveReconciliationIdentity> m_reviewedIdentity;
        std::optional<LiveReconciliationIdentity> m_observedIdentity;
        std::vector<LiveReconciliationPathEvidence> m_pathEvidence;
        std::vector<LiveReconciliationExclusionEvidence> m_exclusionEvidence;
        std::vector<LiveReconciliationDiagnostic> m_diagnostics;
        LiveReconciliationMetrics m_metrics;
    };

    class LiveReconciliationPreviewBuilder final
    {
    public:
        // Uses the exact bounded scan and preview policies captured in the
        // reviewed C2 evidence, while retaining default bounded output caps.
        [[nodiscard]] LiveReconciliationPreviewResult Revalidate(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot) const;

        // Explicit policy override. A valid but different policy is reported
        // as Changed; it is never silently treated as equivalent.
        [[nodiscard]] LiveReconciliationPreviewResult Revalidate(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            const LiveReconciliationLimits& limits) const;
    };
}
