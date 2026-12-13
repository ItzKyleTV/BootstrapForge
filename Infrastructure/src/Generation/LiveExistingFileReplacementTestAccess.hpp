#pragma once

#include <BootstrapForge/Infrastructure/Generation/LiveExistingFileReplacement.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    inline constexpr std::size_t MaximumPublicPhysicalIdentityBytes = 100u * 1024u;

    // Shared by the production result assembly and a pure deterministic test.
    // This never truncates an identity into something that could be mistaken
    // for the physical object represented by the full string.
    inline bool AssignExactPhysicalIdentity(
        std::string& destination,
        std::string_view value) noexcept
    {
        if (value.size() > MaximumPublicPhysicalIdentityBytes ||
            value.size() > destination.capacity())
        {
            destination.clear();
            return false;
        }
        try
        {
            destination.assign(value.data(), value.size());
            return destination.size() == value.size() &&
                std::equal(destination.begin(), destination.end(), value.begin());
        }
        catch (...)
        {
            destination.clear();
            return false;
        }
    }

    // Internal test-only seam. It cannot provide or replace scan, preview,
    // identity, or target evidence; callbacks can only mutate isolated test
    // fixtures at the actual scan/session/result boundaries.
    struct LiveExistingFileReplacementTestHooks final
    {
        void (*AfterFreshScanBeforeNativeTargets)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*WhileReadySessionPinned)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterFailedSessionReturned)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterPublicResult)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterApprovalBeforeRescan)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        // Test-only exception checkpoints in the real private publisher. These
        // cannot supply identities or alter publication evidence.
        void (*AfterJournalRenameBeforeVerification)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterJournalVerificationBeforePin)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterReplacementStageCreated)(
            const std::filesystem::path& workspaceRoot,
            std::size_t entryIndex,
            void* context) = nullptr;
        void (*AfterReplacementRenameBeforeVerification)(
            const std::filesystem::path& workspaceRoot,
            std::size_t entryIndex,
            void* context) = nullptr;
        void (*AfterReplacementVerification)(
            const std::filesystem::path& workspaceRoot,
            std::size_t entryIndex,
            void* context) = nullptr;
        void (*AfterJournalPinnedBeforeReplacement)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        // Fail-closed probes at the final verification boundary. These can
        // only make the real check fail; they cannot supply positive evidence.
        bool (*FailFinalJournalVerification)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        bool (*FailFinalTargetVerification)(
            const std::filesystem::path& workspaceRoot,
            std::size_t entryIndex,
            void* context) = nullptr;
    };

    struct LiveExistingFileReplacementPostApprovalCheck final
    {
        LiveExistingFileReplacementStatus Status = LiveExistingFileReplacementStatus::Blocked;
        LiveExistingFileReplacementReason Reason = LiveExistingFileReplacementReason::None;
        Filesystem::PhysicalSnapshotMetrics ScanMetrics;
        Reconciliation::ReconciliationPreviewMetrics PreviewMetrics;
        std::size_t TargetBytesRead = 0;
        std::size_t TargetBytesCompared = 0;
        std::optional<Filesystem::PhysicalSnapshotDiagnosticCode> ScanFailureCode;
        std::string DiagnosticRelativePath;
        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == LiveExistingFileReplacementStatus::Ready ||
                Status == LiveExistingFileReplacementStatus::NotRequired;
        }
    };

    using SessionBoundJournalPublicationLimits = JournaledReconciliationExecutionLimits;

    struct SessionBoundJournalTargetReview final
    {
        std::string RelativePath;
        std::string PhysicalId;
        std::vector<std::string> ParentPaths;
        std::vector<std::string> ParentPhysicalIds;
        std::uint64_t OriginalBytes = 0;
        std::uint64_t ProposedBytes = 0;
        std::string OriginalBlake3;
        std::string ProposedBlake3;
        std::string_view OriginalSnapshot;
        std::string_view ProposedSnapshot;
    };

    struct SessionBoundJournalApprovalRequestStorage final
    {
        std::string WorkspaceIdentity;
        std::string CanonicalWorkspacePath;
        ExactByteReplacementOperationKind OperationKind =
            ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes;
        bool ExistingRegularFileUpdatesOnly = true;
        std::string RootPhysicalId;
        std::string RawManifestHash;
        std::string C2SemanticFingerprint;
        std::string C2FingerprintVersion;
        std::string ScanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
        SessionBoundJournalPublicationLimits AppliedOperationLimits;
        Domain::Types::Hash D1BatchIdentity;
        std::string D1BatchIdentityHex;
        std::string JournalDirectoryPhysicalId;
        std::string JournalFileName;
        std::string PayloadIntegrityBlake3;
        std::string EncodedJournalBlake3;
        std::size_t DeferredCreateCandidates = 0;
        std::size_t InformationalUnmanagedExtras = 0;
        std::vector<SessionBoundJournalTargetReview> Targets;
    };

    using SessionBoundBatchApproval =
        RecoveryJournalStore::JournaledReconciliationBatchApprovalHandler;
    using SessionBoundFileApproval =
        RecoveryJournalStore::JournaledReconciliationFileApprovalHandler;
    using SessionBoundPublicationApproval =
        RecoveryJournalStore::JournaledReconciliationPublicationApprovalHandler;

    enum class SessionBoundJournalPublicationStatus
    {
        PublishedPinned,
        NotRequired,
        Denied,
        Changed,
        Incomplete,
        Blocked,
        Failed,
        Uncertain,
        Unsupported
    };

    struct SessionBoundJournalPublicationSummary final
    {
        SessionBoundJournalPublicationStatus Status =
            SessionBoundJournalPublicationStatus::Blocked;
        bool JournalPublished = false;
        bool JournalPinnedAndVerified = false;
        bool JournalRenameAttempted = false;
        bool JournalRenameSucceeded = false;
        bool JournalContentVerified = false;
        bool PublicationUncertain = false;
        bool ResidualArtifactPossible = false;
        std::filesystem::path JournalPath;
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string PayloadIntegrityBlake3;
        std::string EncodedJournalBlake3;
        std::string DiagnosticCode;
        std::string DiagnosticRelativePath;
        std::string DiagnosticDetail;
        std::size_t BatchApprovals = 0;
        std::size_t FileApprovals = 0;
        std::size_t PublicationApprovals = 0;
        std::size_t TargetBytesReserved = 0;
        std::size_t TargetBytesRead = 0;
        std::size_t TargetBytesWrittenReserved = 0;
        std::size_t TargetOperationBytesReserved = 0;
        std::size_t TargetBytesWritten = 0;
        std::size_t ScanBytesReserved = 0;
        std::size_t ScanBytesRead = 0;
        std::size_t ScanEntriesVisited = 0;
        std::size_t ScanFilesRead = 0;
        std::size_t ScanDirectoriesRevalidated = 0;
        std::size_t JournalBytesReserved = 0;
        std::size_t JournalBytesWritten = 0;
        std::size_t JournalBytesRead = 0;
        std::size_t StreamMetadataBytesReserved = 0;
        std::size_t StreamMetadataBytesRead = 0;
        std::size_t StreamMetadataBudgetUsed = 0;
        std::size_t ApprovalMetadataBytesAccounted = 0;
        std::size_t PeakNativeHandlesReserved = 0;
        std::size_t DeferredCreateCandidates = 0;
        std::size_t InformationalUnmanagedExtras = 0;
    };

    class LiveExistingFileReplacementTestAccess final
    {
    public:
        [[nodiscard]] static LiveExistingFileReplacementResult PrepareAfterScanMutation(
            const LiveExistingFileReplacementPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            const LiveExistingFileReplacementLimits& limits,
            const LiveExistingFileReplacementTestHooks& hooks,
            void* context);

        [[nodiscard]] static LiveExistingFileReplacementResult ProbeSessionBoundaries(
            const LiveExistingFileReplacementPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            const LiveExistingFileReplacementLimits& limits,
            const LiveExistingFileReplacementTestHooks& hooks,
            void* context,
            std::size_t* verifiedRecordTargets = nullptr);

        [[nodiscard]] static bool PublicConversionRejectsInvalidReadySession();

        // Exercises the private post-approval rescan while the genuine D3A
        // session remains pinned. The hook can only mutate an isolated test
        // fixture; it cannot supply scan or identity evidence.
        [[nodiscard]] static LiveExistingFileReplacementPostApprovalCheck
        VerifyPostApprovalScope(
            const LiveExistingFileReplacementPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            const LiveExistingFileReplacementLimits& limits,
            const LiveExistingFileReplacementTestHooks& hooks,
            void* context);

        [[nodiscard]] static SessionBoundJournalPublicationSummary
        PublishSessionBoundJournal(
            const LiveExistingFileReplacementPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view journalFileName,
            const SessionBoundJournalPublicationLimits& limits,
            const SessionBoundBatchApproval& approveBatch,
            const SessionBoundFileApproval& approveFile,
            const SessionBoundPublicationApproval& approvePublication,
            const LiveExistingFileReplacementTestHooks& hooks,
            void (*whileJournalPinned)(const std::filesystem::path&, void*) = nullptr,
            void* context = nullptr);

        [[nodiscard]] static JournaledReconciliationExecutionResult
        ExecuteExistingFileReconciliationWithJournal(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view journalFileName,
            const SessionBoundBatchApproval& authorizeBatch,
            const SessionBoundFileApproval& approveFile,
            const SessionBoundPublicationApproval& authorizePublication,
            const SessionBoundJournalPublicationLimits& limits,
            const LiveExistingFileReplacementTestHooks& hooks,
            void* context = nullptr);

        [[nodiscard]] static bool CopyResultIdentitiesExactlyForTest(
            JournaledReconciliationExecutionResult& result,
            std::string_view workspaceIdentity,
            std::string_view journalIdentity) noexcept;
    };
}
