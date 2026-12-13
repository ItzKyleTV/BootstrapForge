#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    enum class ExactDirectoryCreationPlanStatus
    {
        Ready,
        NotRequired,
        Blocked,
        Incomplete,
        Unsupported
    };

    enum class ExactDirectoryCreationPlanError
    {
        InvalidLimits,
        DesiredEvidenceNotReady,
        DesiredEvidenceIncomplete,
        DesiredEvidenceUnsupported,
        UnsupportedManifestVersion,
        RelationshipsUnsupported,
        EmptyIntent,
        InvalidRootIdentity,
        UnsupportedScanPolicy,
        InvalidAppliedLimits,
        RawManifestMismatch,
        PreviewNotReady,
        PreviewEvidenceInconsistent,
        PreviewEntryLimitExceeded,
        UnsafeSelectedPath,
        SelectedDirectoryNotDeclaredOrImplicit,
        SelectedPathCaseMismatch,
        SelectedResourceNotDirectory,
        DesiredPathEvidenceInconsistent,
        SelectedPreviewEntryMissing,
        ParentPreviewEntryMissing,
        PreviewEntryStateMismatch,
        ParentNotObservedDirectory,
        ParentPathCaseMismatch,
        ParentPhysicalIdentityInvalid,
        ParentVolumeMismatch,
        DuplicateParentIdentity,
        ParentLimitExceeded,
        SelectedClosureDepthLimitExceeded,
        PlanEntryLimitExceeded,
        MetadataLimitExceeded,
        CanonicalIdentityLimitExceeded,
        AllocationFailure
    };

    enum class ExactDirectoryCreationDesiredProvenance : std::uint8_t
    {
        ExplicitDirectory = 1,
        ImplicitDirectory = 2
    };

    enum class ExactDirectoryCreationPlanDisposition : std::uint8_t
    {
        AlreadyObservedDirectory = 1,
        CreateCandidate = 2,
        DependentCreateCandidate = 3
    };

    enum class ExactDirectoryCreationPreimageState : std::uint8_t
    {
        NotApplicable = 0,
        Absent = 1
    };

    enum class ExactDirectoryCreationSnapshotObservation : std::uint8_t
    {
        ObservedDirectory = 1,
        NotObservedInSnapshot = 2
    };

    struct ExactDirectoryCreationPlanLimits final
    {
        std::size_t MaxPathBytes = 4'096;
        std::size_t MaxComponentBytes = 255;
        std::size_t MaxPreviewEntries = 32'768;
        std::size_t MaxParentDirectories = 256;
        // Includes the selected directory and its directory-ancestor closure.
        std::size_t MaxPlanEntries = 256;
        // Retained UTF-8 text bytes only; excludes object and allocator overhead.
        std::size_t MaxMetadataBytes = 1024 * 1024;
        std::size_t MaxCanonicalBytes = 1024 * 1024;
    };

    struct ExactDirectoryCreationPlanBinding final
    {
        std::uint32_t DesiredManifestVersion = 0;
        bool HasExplicitLogicalRoot = false;
        bool IsExplicitEmptyIntent = false;
        Domain::Types::Hash RawManifestHash;
        std::string DesiredManifestPolicyVersion;
        Application::Manifest::DesiredManifestValidationPolicy DesiredValidationLimits;
        Domain::Types::Hash C2SemanticFingerprint;
        std::string C2FingerprintVersion;
        std::string ScanPolicyVersion;
        Filesystem::PhysicalSnapshotRootIdentity ReviewedRoot;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
    };

    struct ExactDirectoryCreationPlanEntry final
    {
        // Workspace-relative canonical ASCII path, slash separated.
        std::string RelativePath;
        // Empty only for a child of the workspace root.
        std::string ParentRelativePath;
        ExactDirectoryCreationDesiredProvenance DesiredProvenance =
            ExactDirectoryCreationDesiredProvenance::ImplicitDirectory;
        std::optional<std::string> DesiredLogicalId;
        ExactDirectoryCreationPlanDisposition Disposition =
            ExactDirectoryCreationPlanDisposition::CreateCandidate;
        ExactDirectoryCreationPreimageState RequiredPreimage =
            ExactDirectoryCreationPreimageState::Absent;
        ExactDirectoryCreationSnapshotObservation SnapshotObservation =
            ExactDirectoryCreationSnapshotObservation::NotObservedInSnapshot;
        // Present only when this directory or its parent was observed as an
        // existing directory in the reviewed C2 snapshot. These are not live
        // native bindings and do not prove absence for a create candidate.
        std::optional<std::string> ObservedPhysicalId;
        std::optional<std::string> ObservedParentPhysicalId;
    };

    struct ExactDirectoryCreationDeferredScope final
    {
        std::size_t PreviewEntries = 0;
        std::size_t SelectedClosureEntries = 0;
        std::size_t DeferredDirectoryCreateCandidates = 0;
        std::size_t DeferredFileCreateCandidates = 0;
        std::size_t DeferredUpdateCandidates = 0;
        std::size_t DeferredUnchangedEntries = 0;
        std::size_t InformationalUnmanagedExtras = 0;
        // Exclusions are bound by the C2 fingerprint and counted separately;
        // they are not C2 action entries and do not enter the action partition.
        std::size_t InformationalScopeExclusions = 0;
    };

    struct ExactDirectoryCreationPlanMetrics final
    {
        // Rows visited by the full C2 validation/partition pass. The total
        // available row count is DeferredScope::PreviewEntries. Plan counters
        // describe an emitted Ready plan and remain zero for a no-op.
        std::size_t PreviewEntriesExamined = 0;
        std::size_t PlanEntries = 0;
        std::size_t ExplicitDirectories = 0;
        std::size_t ImplicitDirectories = 0;
        std::size_t AlreadyObservedDirectories = 0;
        std::size_t CreateCandidates = 0;
        std::size_t DependentCreateCandidates = 0;
        std::size_t MetadataBytes = 0;
        std::size_t CanonicalIdentityBytes = 0;
        // This preparer is pure and does not perform native observation.
        bool NativeIoPerformed = false;
    };

    class PreparedExactDirectoryCreationPlan final
    {
    public:
        PreparedExactDirectoryCreationPlan(const PreparedExactDirectoryCreationPlan&) = delete;
        PreparedExactDirectoryCreationPlan& operator=(const PreparedExactDirectoryCreationPlan&) = delete;
        PreparedExactDirectoryCreationPlan(PreparedExactDirectoryCreationPlan&& other) noexcept;
        PreparedExactDirectoryCreationPlan& operator=(PreparedExactDirectoryCreationPlan&& other) noexcept;

        [[nodiscard]] bool IsReady() const noexcept;
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool NativeAbsenceVerified() const noexcept { return false; }
        [[nodiscard]] const Domain::Types::Hash& PlanIdentity() const noexcept { return m_planIdentity; }
        [[nodiscard]] const ExactDirectoryCreationPlanBinding& Binding() const noexcept { return m_binding; }
        [[nodiscard]] const ExactDirectoryCreationPlanLimits& Limits() const noexcept { return m_limits; }
        [[nodiscard]] const std::string& SelectedRelativePath() const noexcept { return m_selectedRelativePath; }
        [[nodiscard]] const std::vector<ExactDirectoryCreationPlanEntry>& Entries() const noexcept { return m_entries; }
        [[nodiscard]] const ExactDirectoryCreationDeferredScope& DeferredScope() const noexcept { return m_deferredScope; }
        [[nodiscard]] const ExactDirectoryCreationPlanMetrics& Metrics() const noexcept { return m_metrics; }

    private:
        friend class ExactDirectoryCreationPlanPreparer;
        PreparedExactDirectoryCreationPlan() = default;
        void Invalidate() noexcept;

        bool m_ready = false;
        Domain::Types::Hash m_planIdentity;
        ExactDirectoryCreationPlanBinding m_binding;
        ExactDirectoryCreationPlanLimits m_limits;
        std::string m_selectedRelativePath;
        std::vector<ExactDirectoryCreationPlanEntry> m_entries;
        ExactDirectoryCreationDeferredScope m_deferredScope;
        ExactDirectoryCreationPlanMetrics m_metrics;
    };

    // A successful no-op is kept separate from a Ready creation plan so it
    // cannot be mistaken for an executable create request.
    class ExactDirectoryCreationNoOp final
    {
    public:
        ExactDirectoryCreationNoOp(const ExactDirectoryCreationNoOp&) = delete;
        ExactDirectoryCreationNoOp& operator=(const ExactDirectoryCreationNoOp&) = delete;
        ExactDirectoryCreationNoOp(ExactDirectoryCreationNoOp&& other) noexcept;
        ExactDirectoryCreationNoOp& operator=(ExactDirectoryCreationNoOp&& other) noexcept;

        [[nodiscard]] bool IsValid() const noexcept;
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool NativeExistenceVerified() const noexcept { return false; }
        [[nodiscard]] const ExactDirectoryCreationPlanBinding& Binding() const noexcept { return m_binding; }
        [[nodiscard]] const ExactDirectoryCreationPlanLimits& Limits() const noexcept { return m_limits; }
        [[nodiscard]] const std::string& SelectedRelativePath() const noexcept { return m_selectedRelativePath; }
        [[nodiscard]] const std::string& ObservedPhysicalId() const noexcept { return m_observedPhysicalId; }
        [[nodiscard]] ExactDirectoryCreationDesiredProvenance DesiredProvenance() const noexcept
        { return m_desiredProvenance; }
        [[nodiscard]] const std::optional<std::string>& DesiredLogicalId() const noexcept
        { return m_desiredLogicalId; }
        [[nodiscard]] const ExactDirectoryCreationDeferredScope& DeferredScope() const noexcept
        { return m_deferredScope; }
        [[nodiscard]] const Domain::Types::Hash& C2SemanticFingerprint() const noexcept
        { return m_binding.C2SemanticFingerprint; }

    private:
        friend class ExactDirectoryCreationPlanPreparer;
        ExactDirectoryCreationNoOp() = default;
        void Invalidate() noexcept;

        bool m_valid = false;
        ExactDirectoryCreationPlanBinding m_binding;
        ExactDirectoryCreationPlanLimits m_limits;
        std::string m_selectedRelativePath;
        std::string m_observedPhysicalId;
        ExactDirectoryCreationDesiredProvenance m_desiredProvenance =
            ExactDirectoryCreationDesiredProvenance::ImplicitDirectory;
        std::optional<std::string> m_desiredLogicalId;
        ExactDirectoryCreationDeferredScope m_deferredScope;
    };

    struct ExactDirectoryCreationPlanFailure final
    {
        ExactDirectoryCreationPlanError Code =
            ExactDirectoryCreationPlanError::PreviewNotReady;
    };

    struct ExactDirectoryCreationPlanPreparationResult final
    {
        ExactDirectoryCreationPlanStatus Status = ExactDirectoryCreationPlanStatus::Blocked;
        std::optional<PreparedExactDirectoryCreationPlan> Plan;
        std::optional<ExactDirectoryCreationNoOp> NoOp;
        std::optional<ExactDirectoryCreationPlanFailure> Failure;
        ExactDirectoryCreationPlanMetrics Metrics;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return !Failure &&
                ((Status == ExactDirectoryCreationPlanStatus::Ready &&
                    Plan.has_value() && Plan->IsReady() && !NoOp) ||
                 (Status == ExactDirectoryCreationPlanStatus::NotRequired &&
                    NoOp.has_value() && NoOp->IsValid() && !Plan));
        }
    };

    class ExactDirectoryCreationPlanPreparer final
    {
    public:
        [[nodiscard]] static bool LimitsAreValid(
            const ExactDirectoryCreationPlanLimits& limits) noexcept;

        [[nodiscard]] static bool IsSafeSelectedRelativePath(
            std::string_view selectedRelativePath,
            const ExactDirectoryCreationPlanLimits& limits = {}) noexcept;

        // Purely derives one selected directory and its required directory
        // ancestor closure from validator-owned C1 and informational C2
        // evidence. It performs no native IO and grants no execution authority.
        [[nodiscard]] ExactDirectoryCreationPlanPreparationResult Prepare(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            std::string_view selectedRelativePath,
            const ExactDirectoryCreationPlanLimits& limits = {}) const;
    };
}
