#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Reconciliation
{
    // Ready means that the supplied evidence is structurally consistent and
    // a bounded informational comparison was produced. It does not mean the
    // caller-owned snapshot is authenticated, current, or safe to execute.
    enum class ReconciliationPreviewStatus
    {
        Ready,
        Blocked,
        Incomplete,
        Unsupported
    };

    enum class ReconciliationPreviewAction
    {
        Unchanged,
        CreateCandidate,
        UpdateCandidate,
        UnmanagedExtra,
        Conflict
    };

    enum class ReconciliationPreviewReason
    {
        None,
        NotObservedInSnapshot,
        FileContentDiffers,
        CaseOnlyPathCollision,
        ResourceKindMismatch,
        ExcludedScopeOverlap,
        NonAsciiPathAmbiguity,
        UnsupportedPhysicalKind,
        AncestorPathConflict
    };

    enum class ReconciliationDestinationObservation
    {
        NotApplicable,
        // The scan contained no matching entry; native absence/alias safety
        // has not been checked and this is not an executable destination.
        NotObservedInSnapshot
    };

    enum class ReconciliationPreviewDiagnosticCode
    {
        InvalidLimits,
        UnsupportedScanPolicy,
        InvalidScanLimits,
        DesiredEvidenceNotReady,
        SnapshotNotComplete,
        InvalidRootIdentity,
        InvalidSnapshotMetrics,
        ModelEvidenceMismatch,
        InvalidPath,
        NonAsciiPath,
        CaseCollision,
        DuplicatePhysicalIdentity,
        InvalidExcludedEvidence,
        ExcludedScopeConflict,
        ResourceKindConflict,
        UnsupportedDesiredState,
        EntryLimitExceeded,
        PathBudgetExceeded,
        OutputBudgetExceeded,
        FingerprintBudgetExceeded,
        AllocationFailure,
        AncestorPathConflict
    };

    struct ReconciliationPreviewLimits final
    {
        // These defaults are also hard upper bounds. Callers can lower them.
        std::size_t MaxEntries = 32'768;
        std::size_t MaxExcludedEntries = 16'384;
        std::size_t MaxPathBytes = 4'096;
        std::size_t MaxTotalPathBytes = 16 * 1024 * 1024;
        std::size_t MaxRetainedTextBytes = 32 * 1024 * 1024;
        std::size_t MaxFingerprintBytes = 32 * 1024 * 1024;
        std::size_t MaxDiagnostics = 32;
    };

    struct ReconciliationPreviewState final
    {
        std::optional<Application::Manifest::ManifestResourceKind> DesiredKind;
        std::optional<std::string> DesiredLogicalId;
        bool DesiredIsImplicitDirectory = false;
        std::optional<std::uint64_t> DesiredRawSizeBytes;
        std::optional<Domain::Types::Hash> DesiredRawBlake3;

        std::optional<Domain::Models::ResourceKind> CurrentKind;
        std::optional<Domain::Types::Hash> CurrentLogicalId;
        std::optional<std::string> CurrentPhysicalId;
        std::optional<std::uint64_t> CurrentRawSizeBytes;
        std::optional<Domain::Types::Hash> CurrentRawBlake3;
    };

    struct ReconciliationPreviewEntry final
    {
        // Workspace-relative normalized path, without a leading slash.
        std::string RelativePath;
        // Present for a case collision or an excluded-scope conflict.
        std::optional<std::string> RelatedPath;
        ReconciliationPreviewAction Action = ReconciliationPreviewAction::Conflict;
        ReconciliationPreviewReason Reason = ReconciliationPreviewReason::None;
        ReconciliationDestinationObservation DestinationObservation =
            ReconciliationDestinationObservation::NotApplicable;
        ReconciliationPreviewState State;
    };

    struct ReconciliationPreviewExclusion final
    {
        std::string RelativePath;
        Filesystem::PhysicalSnapshotExcludedKind Kind =
            Filesystem::PhysicalSnapshotExcludedKind::Other;
        Filesystem::PhysicalSnapshotExclusionReason Reason =
            Filesystem::PhysicalSnapshotExclusionReason::InternalMetadata;
    };

    struct ReconciliationPreviewDiagnostic final
    {
        ReconciliationPreviewDiagnosticCode Code =
            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch;
        std::string RelativePath;
    };

    struct ReconciliationPreviewMetrics final
    {
        std::size_t DesiredResources = 0;
        std::size_t ImplicitDirectories = 0;
        std::size_t ObservedResources = 0;
        std::size_t ScopeExclusions = 0;
        std::size_t EntriesProduced = 0;
        std::size_t DiagnosticsOmitted = 0;
        std::size_t RetainedTextBytes = 0;
        std::size_t FingerprintBytesEncoded = 0;
    };

    class ReconciliationPreview final
    {
    public:
        ReconciliationPreview(const ReconciliationPreview&) = delete;
        ReconciliationPreview& operator=(const ReconciliationPreview&) = delete;

        ReconciliationPreview(ReconciliationPreview&& other) noexcept;
        ReconciliationPreview& operator=(ReconciliationPreview&& other) noexcept;

        [[nodiscard]] ReconciliationPreviewStatus Status() const noexcept;
        [[nodiscard]] bool IsValid() const noexcept;
        [[nodiscard]] bool IsAuthenticatedPhysicalObservation() const noexcept { return false; }
        [[nodiscard]] bool IsExecutable() const noexcept { return false; }
        [[nodiscard]] bool EstablishesDestructiveAuthority() const noexcept { return false; }
        [[nodiscard]] bool VerifiesPhysicalFreshness() const noexcept { return false; }
        [[nodiscard]] const std::vector<ReconciliationPreviewEntry>& Entries() const noexcept;
        [[nodiscard]] const std::vector<ReconciliationPreviewExclusion>& Exclusions() const noexcept;
        [[nodiscard]] const std::vector<ReconciliationPreviewDiagnostic>& Diagnostics() const noexcept;
        [[nodiscard]] const ReconciliationPreviewMetrics& Metrics() const noexcept;
        [[nodiscard]] const std::optional<Domain::Types::Hash>& SemanticFingerprint() const noexcept;
        [[nodiscard]] const std::optional<Domain::Types::Hash>& RawManifestHash() const noexcept;
        [[nodiscard]] const Filesystem::PhysicalSnapshotRootIdentity& RootIdentity() const noexcept;
        [[nodiscard]] std::string_view ScanPolicyVersion() const noexcept;
        [[nodiscard]] const Filesystem::PhysicalSnapshotLimits& AppliedScanLimits() const noexcept;
        [[nodiscard]] const ReconciliationPreviewLimits& AppliedPreviewLimits() const noexcept;
        [[nodiscard]] static constexpr std::string_view FingerprintVersion() noexcept
        {
            return "bf-reconciliation-preview-v2";
        }

    private:
        friend class ReconciliationPreviewBuilder;
        friend struct ReconciliationPreviewAccess;

        explicit ReconciliationPreview(ReconciliationPreviewStatus status) noexcept
            : m_status(status)
        {
        }

        ReconciliationPreviewStatus m_status = ReconciliationPreviewStatus::Blocked;
        bool m_valid = true;
        std::vector<ReconciliationPreviewEntry> m_entries;
        std::vector<ReconciliationPreviewExclusion> m_exclusions;
        std::vector<ReconciliationPreviewDiagnostic> m_diagnostics;
        ReconciliationPreviewMetrics m_metrics;
        std::optional<Domain::Types::Hash> m_semanticFingerprint;
        std::optional<Domain::Types::Hash> m_rawManifestHash;
        Filesystem::PhysicalSnapshotRootIdentity m_rootIdentity;
        std::string m_scanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits m_appliedScanLimits;
        ReconciliationPreviewLimits m_appliedPreviewLimits;
    };

    class ReconciliationPreviewBuilder final
    {
    public:
        [[nodiscard]]
        static bool AreLimitsValid(const ReconciliationPreviewLimits& limits) noexcept;

        [[nodiscard]] ReconciliationPreview Build(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Filesystem::PhysicalFilesystemSnapshot& snapshot,
            const ReconciliationPreviewLimits& limits = {}) const;
    };
}
