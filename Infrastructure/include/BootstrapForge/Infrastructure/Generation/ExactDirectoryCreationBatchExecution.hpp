#pragma once

#include <BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationExecution.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    enum class ExactDirectoryCreationBatchStatus
    {
        NotRequired,
        ApprovalDeclined,
        Created,
        Partial,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    struct ExactDirectoryCreationBatchExecutionLimits final
    {
        ExactDirectoryCreationExecutionLimits Directory;
        std::size_t MaxSelectedDirectories = 16;
        // Total bounded scanner bytes across the complete batch, including
        // each per-directory F1c revalidation and intermediate C2 rebuilds.
        std::uint64_t MaxAggregateBatchScanBytes = 4ull * 1024 * 1024 * 1024;
    };

    struct ExactDirectoryCreationBatchTarget final
    {
        std::string RelativePath;
        std::string ParentRelativePath;
        ExactDirectoryCreationPlanDisposition InitialDisposition =
            ExactDirectoryCreationPlanDisposition::CreateCandidate;
        std::optional<std::size_t> ParentOperationIndex;
        std::optional<std::string> ExistingParentPhysicalId;
        Domain::Types::Hash SelectedPlanIdentity;
    };

    struct ExactDirectoryCreationBatchApprovalRequest final
    {
        // The complete parent-first operation list is borrowed for this
        // synchronous callback only. No approval token survives the call.
        const std::vector<ExactDirectoryCreationBatchTarget>& Operations;
        const Domain::Types::Hash& RawManifestHash;
        const Domain::Types::Hash& C2SemanticFingerprint;
        const Filesystem::PhysicalSnapshotRootIdentity& ReviewedRoot;
        const ExactDirectoryCreationBatchExecutionLimits& Limits;
    };

    using ExactDirectoryCreationBatchApprovalHandler =
        std::function<bool(const ExactDirectoryCreationBatchApprovalRequest&)>;

    struct ExactDirectoryCreationBatchExecutionMetrics final
    {
        std::size_t SelectedDirectories = 0;
        std::size_t CreationOperations = 0;
        std::size_t CompletedOperations = 0;
        std::size_t ConfirmedDirectoriesCreated = 0;
        std::size_t NativeCreateAttempts = 0;
        std::size_t ScannerPassesReserved = 0;
        std::uint64_t ScannerBytesReserved = 0;
        std::size_t ScannerPassesObserved = 0;
        std::uint64_t ScannerBytesObserved = 0;
        bool AnyMutationConfirmed = false;
        bool MutationOutcomeUncertain = false;
    };

    struct ExactDirectoryCreationBatchOperationResult final
    {
        std::string RelativePath;
        ExactDirectoryCreationExecutionResult Execution;
        bool Attempted = false;
    };

    struct ExactDirectoryCreationBatchExecutionResult final
    {
        ExactDirectoryCreationBatchStatus Status =
            ExactDirectoryCreationBatchStatus::Blocked;
        ExactDirectoryCreationExecutionReason Reason =
            ExactDirectoryCreationExecutionReason::UnexpectedFailure;
        std::string DiagnosticCode;
        std::vector<ExactDirectoryCreationBatchOperationResult> Operations;
        std::vector<std::string> NotAttemptedDirectories;
        ExactDirectoryCreationBatchExecutionMetrics Metrics;
        ExactDirectoryCreationBatchExecutionLimits AppliedLimits;
        bool ApprovalCallbackInvoked = false;
        bool ApprovalGranted = false;
        // F1d inherits F1c's no-record/no-recovery contract.
        bool HistoricalRecoveryAvailable = false;
        bool AutomaticCleanupPerformed = false;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == ExactDirectoryCreationBatchStatus::Created ||
                Status == ExactDirectoryCreationBatchStatus::NotRequired;
        }
    };

    // Executes an explicit, bounded parent-first set. Every missing parent
    // must appear as its own selected operation. The full operation set is
    // approved before the first effect; each operation is then rebound through
    // F1c under current C1/C2 evidence. Effects are retained on partial failure.
    class ExactDirectoryCreationBatchExecutor final
    {
    public:
        using ApprovalHandler = ExactDirectoryCreationBatchApprovalHandler;

        [[nodiscard]] ExactDirectoryCreationBatchExecutionResult
        CreateSelectedDirectories(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::span<const std::string> selectedRelativePaths,
            const ApprovalHandler& approve,
            const ExactDirectoryCreationBatchExecutionLimits& limits = {}) const;
    };
}
