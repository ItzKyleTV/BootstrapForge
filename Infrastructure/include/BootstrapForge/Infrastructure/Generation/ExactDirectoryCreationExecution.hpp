#pragma once

#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExactDirectoryCreationBinding.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation
{
    enum class ExactDirectoryCreationExecutionStatus
    {
        NotRequired,
        ApprovalDeclined,
        Created,
        CreatedButUnverified,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    enum class ExactDirectoryCreationExecutionReason
    {
        None,
        InvalidLimits,
        MissingApprovalHandler,
        UnsupportedPlatform,
        BindingNotReady,
        NoSingleSelectedLeaf,
        ParentMustAlreadyExist,
        ApprovalDeclined,
        ApprovalThrew,
        CallerEvidenceChanged,
        PostApprovalScanFailed,
        PostApprovalScanIncomplete,
        PostApprovalPreviewNotReady,
        PostApprovalScopeChanged,
        ParentIdentityChanged,
        DestinationChangedAfterApproval,
        DirectoryListingChanged,
        DirectoryEnumerationFailed,
        DirectoryEnumerationLimitExceeded,
        NativeAbsenceProbeUnverifiable,
        NativeCreateFailed,
        CreatedDirectoryVerificationFailed,
        AllocationFailure,
        UnexpectedFailure
    };

    struct ExactDirectoryCreationExecutionLimits;

    struct ExactDirectoryCreationApprovalRequest final
    {
        // All referenced objects and views are borrowed for this callback only.
        const PreparedExactDirectoryCreationPlan& Plan;
        const LiveExactDirectoryCreationIdentity& ObservedIdentity;
        const ExactDirectoryCreationPlanEntry& Target;
        const ExactDirectoryCreationExecutionLimits& Limits;
        std::string_view ParentRelativePath;
        std::string_view ParentPhysicalId;
        bool DestinationAbsentAtFinalProbe = false;
    };

    using ExactDirectoryCreationApprovalHandler =
        std::function<bool(const ExactDirectoryCreationApprovalRequest&)>;

    struct ExactDirectoryCreationExecutionLimits final
    {
        LiveExactDirectoryCreationBindingLimits Binding;
        // The reviewed scan policy is repeated after approval. This is a
        // separate caller ceiling; it must cover one complete reviewed scan
        // and remains bounded independently of the first F1b scan.
        std::uint64_t MaxPostApprovalScanBytes = 256ull * 1024 * 1024;
        // F1c reserves one additional bounded listing and one exact-name probe
        // after approval. These are fixed at one; this operation never batches.
        std::size_t MaxPostApprovalListingPasses = 1;
        std::size_t MaxPostApprovalNativeNameProbes = 1;
    };

    struct ExactDirectoryCreationExecutionMetrics final
    {
        LiveExactDirectoryCreationMetrics Binding;
        Filesystem::PhysicalSnapshotMetrics PostApprovalPhysicalScan;
        Reconciliation::ReconciliationPreviewMetrics PostApprovalPreview;
        std::uint64_t PostApprovalScanBytesReserved = 0;
        std::uint64_t PostApprovalScanBytesObserved = 0;
        std::size_t PostApprovalScanPeakNativeHandlesReserved = 0;
        std::size_t PostApprovalListingPassesReserved = 1;
        std::size_t PostApprovalDirectoryEntriesReserved = 0;
        std::size_t PostApprovalDirectoryRecordBytesReserved = 0;
        std::size_t PostApprovalDirectoryQueryCallsReserved = 0;
        std::size_t PostApprovalQueryBufferBytesReserved = 0;
        std::size_t PostApprovalDirectoryEntriesEnumerated = 0;
        std::size_t PostApprovalDirectoryRecordBytesParsed = 0;
        std::size_t PostApprovalDirectoryQueryCalls = 0;
        std::size_t PostApprovalQueryBufferBytesCleared = 0;
        std::size_t PostApprovalQueryBufferBytesProvided = 0;
        std::size_t PostApprovalNativeNameProbesReserved = 1;
        std::size_t PostApprovalNativeNameProbes = 0;
        bool NativeCreateAttempted = false;
    };

    struct ExactDirectoryCreationExecutionResult final
    {
        ExactDirectoryCreationExecutionStatus Status =
            ExactDirectoryCreationExecutionStatus::Blocked;
        ExactDirectoryCreationExecutionReason Reason =
            ExactDirectoryCreationExecutionReason::UnexpectedFailure;
        LiveExactDirectoryCreationStatus BindingStatus =
            LiveExactDirectoryCreationStatus::Blocked;
        LiveExactDirectoryCreationReason BindingReason =
            LiveExactDirectoryCreationReason::None;
        std::string RelativePath;
        std::string DiagnosticCode;
        std::optional<std::int32_t> NativeStatus;
        ExactDirectoryCreationExecutionMetrics Metrics;
        ExactDirectoryCreationExecutionLimits AppliedLimits;
        bool FreshPlanMatched = false;
        bool NativeRootMatched = false;
        bool ExistingParentChainVerified = false;
        bool PostApprovalScopeMatched = false;
        bool DestinationAbsentAtApproval = false;
        bool DestinationAbsentAfterApproval = false;
        bool CreateAttempted = false;
        bool DirectoryCreatedByCall = false;
        bool CreatedDirectoryIdentityVerified = false;
        std::optional<std::string> CreatedDirectoryPhysicalId;
        bool OutcomeUncertain = false;
        bool ResidualDirectoryPossible = false;
        // F1c deliberately publishes no operation record and offers no
        // historical recovery or automatic cleanup.
        bool HistoricalRecoveryAvailable = false;
        bool AutomaticCleanupPerformed = false;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == ExactDirectoryCreationExecutionStatus::Created;
        }
    };

    // Creates exactly one selected directory leaf whose complete parent chain
    // already exists. The operation performs a fresh F1b binding, obtains
    // synchronous approval for the exact plan and observed identities, repeats
    // bounded parent/name checks, then uses relative FILE_CREATE semantics.
    // It never creates parents, replaces an entry, publishes a recovery record,
    // or removes a directory. Any successful create is retained for explicit
    // manual handling if later verification fails. Caller evidence and callback
    // context must remain stable for the call; callback views are borrowed.
    class ExactDirectoryCreationExecutor final
    {
    public:
        using ApprovalHandler = ExactDirectoryCreationApprovalHandler;

        [[nodiscard]] ExactDirectoryCreationExecutionResult CreateSelectedDirectory(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            const ApprovalHandler& approve,
            const ExactDirectoryCreationExecutionLimits& limits = {}) const;
    };
}
