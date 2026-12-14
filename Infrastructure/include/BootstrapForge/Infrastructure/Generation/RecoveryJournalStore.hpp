#pragma once

#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/GuardedFileCreationContract.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExistingFileReplacement.hpp>

#include <filesystem>
#include <functional>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    enum class RecoveryJournalStoreError
    {
        None,
        UnsupportedPlatform,
        InvalidPath,
        WorkspaceIdentityUnavailable,
        JournalDirectoryUntrusted,
        TargetIdentityUnavailable,
        DuplicatePhysicalDestination,
        StaleTarget,
        JournalCollision,
        ApprovalRequired,
        PublicationDenied,
        ApprovalCallbackFailed,
        CodecFailure,
        FilesystemFailure,
        PublicationUncertain,
        JournalNotFound,
        JournalIdentityMismatch,
        JournalFinalVerificationFailed
    };

    struct RecoveryJournalStoreResult
    {
        bool Published = false;
        bool PublicationUncertain = false;
        bool ResidualArtifactPossible = false;
        RecoveryJournalStoreError Error = RecoveryJournalStoreError::None;
        std::string DiagnosticCode;
        std::string Detail;
        std::filesystem::path JournalPath;
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string JournalFingerprint;
        std::optional<RecoveryJournalFailure> CodecFailure;
    };

    struct RecoveryJournalReadResult
    {
        std::optional<RecoveryJournalRecord> Record;
        RecoveryJournalStoreError Error = RecoveryJournalStoreError::None;
        std::string DiagnosticCode;
        std::string Detail;
        std::optional<RecoveryJournalFailure> CodecFailure;

        [[nodiscard]] bool Succeeded() const noexcept { return Record.has_value() && Error == RecoveryJournalStoreError::None; }
    };

    enum class RecoveryJournalEntryState
    {
        Original,
        Proposed,
        Unchanged,
        Missing,
        Diverged,
        Unverifiable
    };

    enum class RecoveryJournalEntryReason
    {
        None,
        MissingLeaf,
        MissingAncestor,
        DefiniteSizeMismatch,
        ContentMismatch,
        PerFileByteLimit,
        AggregateByteLimit,
        ReparsePoint,
        DirectoryConflict,
        PermissionDenied,
        ReadFailure,
        PathAlias,
        PhysicalAlias,
        DuplicatePhysicalDestination,
        IdentityChanged,
        JournalChanged
    };

    enum class RecoveryJournalInspectionStatus
    {
        Complete,
        Incomplete,
        Blocked,
        UnsupportedPlatform
    };

    struct RecoveryJournalInspectionLimits
    {
        RecoveryJournalLimits Journal;
        std::size_t MaxEntries = 4096;
        std::size_t MaxFileBytes = 48u * 1024u * 1024u;
        std::size_t MaxAggregateBytes = 128u * 1024u * 1024u;
        std::size_t MaxJournalReadBytes = 256u * 1024u * 1024u;
    };

    struct RecoveryJournalEntryInspection
    {
        std::string RelativePath;
        RecoveryJournalEntryState State = RecoveryJournalEntryState::Unverifiable;
        RecoveryJournalEntryReason Reason = RecoveryJournalEntryReason::None;
        std::string Detail;
        std::optional<std::uint64_t> ObservedBytes;
    };

    struct RecoveryJournalInspectionResult
    {
        RecoveryJournalInspectionStatus Status = RecoveryJournalInspectionStatus::Blocked;
        std::vector<RecoveryJournalEntryInspection> Entries;
        // Conservatively reserved against the aggregate read budget. A failed
        // read may leave this larger than the bytes returned to the caller.
        std::size_t BytesRead = 0;
        std::size_t EntriesOmitted = 0;
        std::string DiagnosticCode;
        std::string Detail;
        std::string WorkspaceIdentity;
        // Exposed only after the journal and both directory identities have
        // been revalidated at the end of a complete observation.
        std::string JournalFingerprint;

        [[nodiscard]] bool IsComplete() const noexcept
        {
            return Status == RecoveryJournalInspectionStatus::Complete;
        }
    };

    enum class CreationRecoveryInspectionStatus
    {
        Complete,
        Incomplete,
        Blocked,
        UnsupportedPlatform
    };

    enum class CreationRecoveryRecordState
    {
        NotObserved,
        Absent,
        Valid,
        Invalid,
        Unverifiable
    };

    enum class CreationRecoveryObjectState
    {
        NotObserved,
        Absent,
        ContentMatchesUnpaired,
        MatchesPairedStageIdentityAndBytes,
        ContentMatchesDifferentIdentity,
        IdentityMatchesButBytesDiffer,
        DifferentBytes,
        Unverifiable
    };

    enum class CreationRecoveryConclusion
    {
        NoRecordEvidence,
        StageRecordUnpaired,
        IntentOnlyNoObjectsObserved,
        IntentOnlyStageUnpaired,
        DestinationPresentWithoutStageBinding,
        PairedStagePresentDestinationAbsent,
        PairedDestinationPresentStageAbsent,
        BothObjectsAbsentAmbiguous,
        BothObjectsPresentConflict,
        ObjectOrRecordMismatch,
        ObservationBlocked
    };

    enum class CreationRecoveryInspectionReason
    {
        None,
        JournalDirectoryUnavailable,
        PermissionDenied,
        UnsafePath,
        AliasAmbiguous,
        UnsupportedTypeOrStream,
        PerRecordLimit,
        AggregateRecordLimit,
        PerObjectLimit,
        AggregateObjectLimit,
        DirectoryWorkLimit,
        HandleLimit,
        RecordReadFailure,
        ObjectReadFailure,
        InvalidRecord,
        WrongWorkspace,
        WrongJournalDirectory,
        WrongParentChain,
        DuplicatePhysicalIdentity,
        FinalVerificationFailed,
        AllocationFailure,
        StreamMetadataLimitExceeded
    };

    struct CreationRecoveryInspectionLimits final
    {
        CreationRecoveryLimits Codec;
        std::size_t MaxAggregateRecordReadBytes = 256u * 1024u * 1024u;
        std::size_t MaxObjectBytes = 48u * 1024u * 1024u;
        std::size_t MaxAggregateObjectReadBytes = 192u * 1024u * 1024u;
        std::size_t MaxDirectoryEntries = 16'384;
        std::size_t MaxDirectoryRecordBytes = 64u * 1024u * 1024u;
        std::size_t MaxDirectoryQueryCalls = 4'096;
        std::size_t MaxDirectoryBufferBytes = 256u * 1024u * 1024u;
        std::size_t MaxRetainedHandles = 1'024;
        std::size_t MaxMetadataBytes = 2u * 1024u * 1024u;
        std::size_t MaxDiagnosticBytes = 4'096;
        std::size_t MaxCodecValidationInputBytes = 1u * 1024u * 1024u * 1024u;
        // Separate from retained result text: bounded native stream-info
        // query capacity (at most eight 8 KiB queries per inspection).
        std::size_t MaxStreamMetadataQueryBytes = 64u * 1024u;
    };

    struct CreationRecoveryInspectionMetrics final
    {
        // Actual bytes consumed by successful and partial ReadFile calls.
        std::size_t RecordBytesRead = 0;
        std::size_t ObjectBytesRead = 0;
        // Conservative reservation budgets are separate from actual reads.
        std::size_t RecordBytesReserved = 0;
        std::size_t ObjectBytesReserved = 0;
        std::size_t DirectoryRecordBytesReserved = 0;
        std::size_t DirectoryBufferBytesReserved = 0;
        // Directory API capacity is reported separately from parsed record
        // spans; Win32 does not provide a returned-byte count for this query.
        std::size_t DirectoryEntriesParsed = 0;
        std::size_t DirectoryRecordBytesParsed = 0;
        std::size_t DirectoryQueryCalls = 0;
        std::size_t DirectoryBufferBytesProvided = 0;
        std::size_t StreamMetadataBytesObserved = 0;
        std::size_t PeakHandlesReserved = 0;
        std::size_t CodecValidationCalls = 0;
        // Exact input spans passed to successful or attempted codec checks;
        // the reservation below is the conservative preflight work bound.
        std::size_t CodecValidationInputBytes = 0;
        std::size_t CodecValidationInputBytesReserved = 0;
        std::size_t MetadataTextBytesReserved = 0;
        std::size_t StreamMetadataBytesReserved = 0;
    };

    class RecoveryJournalStore;

    class CreationRecoveryRecordInspection final
    {
    public:
        [[nodiscard]] CreationRecoveryRecordState State() const noexcept { return m_state; }
        [[nodiscard]] CreationRecoveryInspectionReason Reason() const noexcept { return m_reason; }
        [[nodiscard]] const std::string& RelativeLocator() const noexcept { return m_relativeLocator; }
        [[nodiscard]] const std::string& PhysicalId() const noexcept { return m_physicalId; }
        [[nodiscard]] const std::optional<std::uint64_t>& ObservedBytes() const noexcept { return m_observedBytes; }
        [[nodiscard]] const std::optional<Domain::Types::Hash>& PayloadIntegrityBlake3() const noexcept
        { return m_payloadIntegrity; }
        [[nodiscard]] const std::optional<Domain::Types::Hash>& FullEncodedBlake3() const noexcept
        { return m_fullEncodedBlake3; }
        [[nodiscard]] const std::string& Detail() const noexcept { return m_detail; }

    private:
        friend class RecoveryJournalStore;
        CreationRecoveryRecordState m_state = CreationRecoveryRecordState::NotObserved;
        CreationRecoveryInspectionReason m_reason = CreationRecoveryInspectionReason::None;
        std::string m_relativeLocator;
        std::string m_physicalId;
        std::optional<std::uint64_t> m_observedBytes;
        std::optional<Domain::Types::Hash> m_payloadIntegrity;
        std::optional<Domain::Types::Hash> m_fullEncodedBlake3;
        std::string m_detail;
    };

    class CreationRecoveryObjectInspection final
    {
    public:
        [[nodiscard]] CreationRecoveryObjectState State() const noexcept { return m_state; }
        [[nodiscard]] CreationRecoveryInspectionReason Reason() const noexcept { return m_reason; }
        [[nodiscard]] const std::string& RelativePath() const noexcept { return m_relativePath; }
        [[nodiscard]] const std::string& PhysicalId() const noexcept { return m_physicalId; }
        [[nodiscard]] const std::optional<std::uint64_t>& ObservedBytes() const noexcept { return m_observedBytes; }
        [[nodiscard]] const std::optional<Domain::Types::Hash>& ObservedBlake3() const noexcept
        { return m_observedBlake3; }
        [[nodiscard]] const std::string& Detail() const noexcept { return m_detail; }

    private:
        friend class RecoveryJournalStore;
        CreationRecoveryObjectState m_state = CreationRecoveryObjectState::NotObserved;
        CreationRecoveryInspectionReason m_reason = CreationRecoveryInspectionReason::None;
        std::string m_relativePath;
        std::string m_physicalId;
        std::optional<std::uint64_t> m_observedBytes;
        std::optional<Domain::Types::Hash> m_observedBlake3;
        std::string m_detail;
    };

    // Immutable bounded observation summary. It is not proof of authorship,
    // transaction completion, historical continuity, or recovery authority.
    class CreationRecoveryInspectionResult final
    {
    public:
        [[nodiscard]] CreationRecoveryInspectionStatus Status() const noexcept { return m_status; }
        [[nodiscard]] std::uint64_t OperationId() const noexcept { return m_operationId; }
        [[nodiscard]] CreationRecoveryConclusion Conclusion() const noexcept { return m_conclusion; }
        [[nodiscard]] CreationRecoveryInspectionReason Reason() const noexcept { return m_reason; }
        [[nodiscard]] bool PairValidated() const noexcept { return m_pairValidated; }
        [[nodiscard]] bool FinalVerificationPassed() const noexcept { return m_finalVerificationPassed; }
        [[nodiscard]] const CreationRecoveryRecordInspection& IntentRecord() const noexcept { return m_intent; }
        [[nodiscard]] const CreationRecoveryRecordInspection& StageRecord() const noexcept { return m_stageRecord; }
        [[nodiscard]] const CreationRecoveryObjectInspection& Destination() const noexcept { return m_destination; }
        [[nodiscard]] const CreationRecoveryObjectInspection& StageLeaf() const noexcept { return m_stageLeaf; }
        // A digest is exposed instead of the identity text because that text
        // embeds the absolute workspace path.
        [[nodiscard]] const Domain::Types::Hash& WorkspaceIdentityBlake3() const noexcept
        { return m_workspaceIdentityBlake3; }
        [[nodiscard]] const std::string& RootPhysicalId() const noexcept { return m_rootPhysicalId; }
        [[nodiscard]] const std::string& JournalDirectoryPhysicalId() const noexcept { return m_journalDirectoryPhysicalId; }
        [[nodiscard]] const std::string& Diagnostic() const noexcept { return m_diagnostic; }
        [[nodiscard]] const CreationRecoveryInspectionMetrics& Metrics() const noexcept { return m_metrics; }

    private:
        friend class RecoveryJournalStore;
        CreationRecoveryInspectionStatus m_status = CreationRecoveryInspectionStatus::Blocked;
        std::uint64_t m_operationId = 0;
        CreationRecoveryConclusion m_conclusion = CreationRecoveryConclusion::ObservationBlocked;
        CreationRecoveryInspectionReason m_reason = CreationRecoveryInspectionReason::None;
        bool m_pairValidated = false;
        bool m_finalVerificationPassed = false;
        CreationRecoveryRecordInspection m_intent;
        CreationRecoveryRecordInspection m_stageRecord;
        CreationRecoveryObjectInspection m_destination;
        CreationRecoveryObjectInspection m_stageLeaf;
        Domain::Types::Hash m_workspaceIdentityBlake3;
        std::string m_rootPhysicalId;
        std::string m_journalDirectoryPhysicalId;
        std::string m_diagnostic;
        CreationRecoveryInspectionMetrics m_metrics;
    };

    enum class RecoveryJournalRollbackStatus
    {
        Completed,
        Blocked,
        Denied,
        Failed,
        Partial,
        Uncertain,
        UnsupportedPlatform
    };

    enum class RecoveryJournalRollbackEntryStatus
    {
        NotExecuted,
        NoOp,
        Restored,
        Failed
    };

    struct RecoveryJournalRollbackCandidate
    {
        std::string RelativePath;
        std::string ExpectedProposedBlake3;
        std::uint64_t ExpectedProposedBytes = 0;
        std::string RestoreOriginalBlake3;
        std::uint64_t RestoreOriginalBytes = 0;
    };

    struct RecoveryJournalRollbackAuthorizationRequest
    {
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string JournalFingerprint;
        std::vector<RecoveryJournalRollbackCandidate> Candidates;
    };

    struct RecoveryJournalRollbackEntryApprovalRequest
    {
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string JournalFingerprint;
        RecoveryJournalRollbackCandidate Candidate;
    };

    struct RecoveryJournalRollbackEntryResult
    {
        std::string RelativePath;
        RecoveryJournalEntryState ObservedState = RecoveryJournalEntryState::Unverifiable;
        RecoveryJournalRollbackEntryStatus Status = RecoveryJournalRollbackEntryStatus::NotExecuted;
        RecoveryJournalEntryReason Reason = RecoveryJournalEntryReason::None;
        bool MutationConfirmed = false;
        bool MutationPossible = false;
        bool ResidualArtifactPossible = false;
        std::string DiagnosticCode;
        std::string Detail;
    };

    struct RecoveryJournalRollbackResult
    {
        RecoveryJournalRollbackStatus Status = RecoveryJournalRollbackStatus::Blocked;
        std::vector<RecoveryJournalRollbackEntryResult> Entries;
        std::vector<std::string> PersistentlyRestoredPaths;
        bool JournalVerified = false;
        bool OutcomeUncertain = false;
        bool ResidualArtifactPossible = false;
        std::string DiagnosticCode;
        std::string Detail;
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string JournalFingerprint;
    };

    // Bounds for the opt-in, update-only reconciliation executor. Views passed
    // to callbacks borrow immutable strings and snapshot bytes from this call;
    // they are valid only for the synchronous callback invocation and must not
    // be retained. No callback receives a native handle or reusable
    // authorization token. Byte reservations bound the operation's specified
    // reads/writes; the native-handle reservation is source-derived, not a
    // runtime OS handle meter.
    struct JournaledReconciliationExecutionLimits final
    {
        LiveExistingFileReplacementLimits Binding;
        std::size_t MaxAggregateOperationTargetBytes = 512u * 1024u * 1024u;
        std::size_t MaxAggregateOperationScanBytes = 512u * 1024u * 1024u;
        std::size_t MaxAggregateOperationJournalBytes = 512u * 1024u * 1024u;
        std::size_t MaxAggregateStreamMetadataBytes = 384u * 1024u * 1024u;
        std::size_t MaxApprovalMetadataBytes = 16u * 1024u * 1024u;
        // Bounds C3's preallocated public step/identity/diagnostic result data.
        std::size_t MaxResultMetadataBytes = 16u * 1024u * 1024u;
        std::size_t MaxConcurrentNativeHandles = 131'072;
    };

    enum class JournaledReconciliationMetadataPolicy
    {
        DefaultStreamBytesOnly
    };

    struct JournaledReconciliationTargetApprovalView final
    {
        std::string_view RelativePath;
        std::string_view PhysicalId;
        std::span<const std::string> ParentPaths;
        std::span<const std::string> ParentPhysicalIds;
        std::uint64_t OriginalBytes = 0;
        std::uint64_t ProposedBytes = 0;
        std::string_view OriginalBlake3;
        std::string_view ProposedBlake3;
        std::string_view OriginalSnapshot;
        std::string_view ProposedSnapshot;
    };

    struct JournaledReconciliationApprovalView final
    {
        std::string_view WorkspaceIdentity;
        std::string_view CanonicalWorkspacePath;
        ExactByteReplacementOperationKind OperationKind =
            ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes;
        bool ExistingRegularFileUpdatesOnly = true;
        std::string_view RootPhysicalId;
        std::string_view RawManifestHash;
        std::string_view C2SemanticFingerprint;
        std::string_view C2FingerprintVersion;
        std::string_view ScanPolicyVersion;
        std::string_view D1BatchIdentity;
        std::string_view JournalDirectoryPhysicalId;
        std::string_view JournalFileName;
        std::string_view PayloadIntegrityBlake3;
        std::string_view EncodedJournalBlake3;
        const Filesystem::PhysicalSnapshotLimits& ScanLimits;
        const Reconciliation::ReconciliationPreviewLimits& PreviewLimits;
        const JournaledReconciliationExecutionLimits& AppliedOperationLimits;
        std::span<const JournaledReconciliationTargetApprovalView> Targets;
        std::size_t DeferredCreateCandidates = 0;
        std::size_t InformationalUnmanagedExtras = 0;
        JournaledReconciliationMetadataPolicy MetadataPolicy =
            JournaledReconciliationMetadataPolicy::DefaultStreamBytesOnly;
    };

    enum class JournaledReconciliationStatus
    {
        Completed,
        NotRequired,
        Denied,
        Changed,
        Incomplete,
        Blocked,
        Failed,
        Partial,
        Uncertain,
        Unsupported
    };

    enum class JournaledReconciliationStepStatus
    {
        NotExecuted,
        NoOp,
        Replaced,
        Failed
    };

    struct JournaledReconciliationStepResult final
    {
        std::string RelativePath;
        JournaledReconciliationStepStatus Status =
            JournaledReconciliationStepStatus::NotExecuted;
        bool StageCreated = false;
        bool StageCleanupVerified = false;
        bool RenameAttempted = false;
        bool RenameSucceeded = false;
        bool InstalledBytesVerified = false;
        bool MutationConfirmed = false;
        bool MutationPossible = false;
        bool ResidualArtifactPossible = false;
        std::string DiagnosticCode;
        std::string Detail;
    };

    struct JournaledReconciliationExecutionResult final
    {
        JournaledReconciliationStatus Status = JournaledReconciliationStatus::Blocked;
        std::vector<JournaledReconciliationStepResult> Steps;
        bool JournalPublished = false;
        bool JournalContentVerified = false;
        // Historical publication fact: the published journal was verified
        // and pinned before target execution. Final checks are reported below.
        bool JournalPinnedAndVerified = false;
        // These flags describe the final journal bracket and ordered target
        // observation independently; false Succeeded means either not reached
        // or failed, distinguished by Attempted.
        bool JournalFinalVerificationAttempted = false;
        bool JournalFinalVerificationSucceeded = false;
        bool TargetsFinalVerificationAttempted = false;
        bool TargetsFinalVerificationSucceeded = false;
        bool JournalPublicationUncertain = false;
        bool JournalResidualArtifactPossible = false;
        bool Partial = false;
        bool OutcomeUncertain = false;
        bool TargetResidualArtifactPossible = false;
        RecoveryJournalStoreError JournalError = RecoveryJournalStoreError::None;
        std::filesystem::path JournalPath;
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string PayloadIntegrityBlake3;
        std::string EncodedJournalBlake3;
        std::string DiagnosticCode;
        std::string Detail;
        std::string RecoveryGuidance;
        std::size_t BatchApprovals = 0;
        std::size_t FileApprovals = 0;
        std::size_t PublicationApprovals = 0;
        std::size_t DeferredCreateCandidates = 0;
        std::size_t InformationalUnmanagedExtras = 0;
        // TargetBytesReserved covers target reads; stage writes are reported
        // separately and also count against TargetOperationBytesReserved.
        std::size_t TargetBytesReserved = 0;
        std::size_t TargetBytesRead = 0;
        std::size_t TargetBytesWrittenReserved = 0;
        std::size_t TargetOperationBytesReserved = 0;
        std::size_t TargetBytesWritten = 0;
        std::size_t ScanBytesReserved = 0;
        std::size_t ScanBytesRead = 0;
        std::size_t JournalBytesReserved = 0;
        std::size_t JournalBytesRead = 0;
        std::size_t JournalBytesWritten = 0;
        std::size_t StreamMetadataBytesReserved = 0;
        std::size_t StreamMetadataBytesRead = 0;
        std::size_t StreamMetadataBytesReservationConsumed = 0;
        std::size_t ApprovalMetadataBytesAccounted = 0;
        std::size_t ResultMetadataBytesReserved = 0;
        std::size_t PeakNativeHandlesReserved = 0;
    };

    enum class RecoveryJournalExecutionStepStatus
    {
        NotExecuted,
        NoOp,
        Completed,
        Failed
    };

    struct RecoveryJournalExecutionStepResult
    {
        std::string RelativePath;
        RecoveryJournalExecutionStepStatus Status =
            RecoveryJournalExecutionStepStatus::NotExecuted;
        bool Changed = false;
        bool MutationPossible = false;
        bool ResidualArtifactPossible = false;
        std::string DiagnosticCode;
        std::string Detail;
    };

    struct RecoveryJournalBackedExecutionResult
    {
        bool Completed = false;
        bool Stopped = false;
        bool Partial = false;
        bool WorkspaceChanged = false;
        bool JournalPublished = false;
        bool JournalVerified = false;
        bool JournalPublicationUncertain = false;
        bool JournalResidualArtifactPossible = false;
        bool TargetResidualArtifactPossible = false;
        bool OutcomeUncertain = false;
        RecoveryJournalStoreError JournalError = RecoveryJournalStoreError::None;
        std::filesystem::path JournalPath;
        std::string WorkspaceIdentity;
        std::string JournalIdentity;
        std::string JournalFingerprint;
        std::string DiagnosticCode;
        std::string Detail;
        std::string RecoveryGuidance;
        std::optional<GenerationEditPreparationFailure> PreparationFailure;
        std::vector<RecoveryJournalExecutionStepResult> Steps;
    };

    // Native evidence from the same prepared edit operation. Borrowed views
    // are valid only during the callback. A successful gate is additional
    // consent, never a replacement for the ordinary three approval callbacks.
    struct PinnedEditBatchEvidence final
    {
        std::string_view WorkspaceIdentityBlake3;
        std::string_view JournalDirectoryIdentityBlake3;
        std::string_view JournalFileName;
        std::span<const GenerationPreparedEditSnapshot> OrderedTargets;
    };

    // Synchronous trusted-host directory admission. No source content is read.
    // Handles for the workspace, journal directory and their ancestors remain
    // pinned throughout the callback. Unsupported platforms fail closed.
    struct PinnedEditDirectories final
    {
        std::string WorkspaceIdentityBlake3;
        std::string JournalDirectoryIdentityBlake3;
    };

    // Retain the workspace and ancestor directory handles during a
    // bounded, owner-controlled local inspection session (Windows only).
    [[nodiscard]] bool WithPinnedInspectionWorkspace(
        const std::filesystem::path& workspace,
        const std::function<bool()>& callback);

    [[nodiscard]] bool WithPinnedEditDirectories(
        const std::filesystem::path& workspace,
        const std::filesystem::path& journalDirectory,
        const std::function<bool(const PinnedEditDirectories&)>& callback);

    // Pin the private root and all workspace roots for the callback. Reject
    // overlap in either direction by physical directory and ancestor identity,
    // not just by string prefixes. This is an observation, not an ACL check.
    [[nodiscard]] bool WithDisjointPinnedDirectoryTrees(
        const std::filesystem::path& privateRoot,
        std::span<const std::filesystem::path> workspaceRoots,
        const std::function<bool()>& callback);

    // Bounded existing-source read using handle-relative traversal. No
    // reparse, physical alias, reserved path or pathname read fallback.
    [[nodiscard]] bool ReadPinnedEditSource(
        const std::filesystem::path& workspace,
        const std::filesystem::path& relativePath,
        std::size_t maximumBytes, std::string& bytes, std::string& detail);

    // Non-mutating observation of the exact legacy executor target-open probe.
    // No staging file, journal, content read, approval or guarantee of future access.
    [[nodiscard]] bool ProbePinnedEditStagingAccess(
        const std::filesystem::path& workspace, const std::filesystem::path& relativePath,
        RecoveryJournalEntryReason& reason, std::string& detail);

    class RecoveryJournalStore final
    {
    public:
        using PublicationAuthorizationHandler =
            std::function<bool(const RecoveryJournalRecord&)>;
        using RollbackAuthorizationHandler =
            std::function<bool(const RecoveryJournalRollbackAuthorizationRequest&)>;
        using RollbackEntryApprovalHandler =
            std::function<bool(const RecoveryJournalRollbackEntryApprovalRequest&)>;
        using EditBatchAuthorizationHandler =
            GenerationExecutor::EditBatchAuthorizationHandler;
        using EditAuthorizationHandler = GenerationExecutor::CollisionHandler;
        using JournalReadyHandler = std::function<void(const RecoveryJournalStoreResult&)>;
        using PinnedEditEvidenceGate = std::function<bool(const PinnedEditBatchEvidence&)>;
        using JournaledReconciliationBatchApprovalHandler =
            std::function<bool(const JournaledReconciliationApprovalView&)>;
        using JournaledReconciliationFileApprovalHandler =
            std::function<bool(const JournaledReconciliationApprovalView&,
                const JournaledReconciliationTargetApprovalView&)>;
        using JournaledReconciliationPublicationApprovalHandler =
            std::function<bool(const JournaledReconciliationApprovalView&)>;

        // Publication authorization approves writing the journal record only;
        // it does not authorize applying its proposed file contents.
        [[nodiscard]] RecoveryJournalStoreResult Publish(
            const Application::Generation::GenerationPlan& plan,
            const GenerationPreviewReport& preview,
            const std::filesystem::path& workspaceRoot,
            const std::filesystem::path& trustedJournalDirectory,
            std::string_view journalFileName,
            const PublicationAuthorizationHandler& authorizePublication,
            const RecoveryJournalLimits& limits = {}) const;

        // Opt-in coordinated edit flow: approvals are collected first, a
        // journal is then published and verified for this exact plan before
        // any target staging or mutation, and execution consumes that pinned
        // record. The journal is intentionally retained on every post-publish
        // outcome for explicit inspection/recovery.
        [[nodiscard]] RecoveryJournalBackedExecutionResult ExecuteEditBatchWithJournal(
            const Application::Generation::GenerationPlan& plan,
            const GenerationPreviewReport& preview,
            const std::filesystem::path& workspaceRoot,
            const std::filesystem::path& trustedJournalDirectory,
            std::string_view journalFileName,
            std::size_t maxRetainedSnapshotBytes,
            const PublicationAuthorizationHandler& authorizePublication,
            const EditBatchAuthorizationHandler& authorizeBatch,
            const EditAuthorizationHandler& authorizeEdit,
            const RecoveryJournalInspectionLimits& limits = {},
            JournalReadyHandler onJournalReady = {},
            PinnedEditEvidenceGate pinnedEvidenceGate = {}) const;

        // Windows-only opt-in, update-only exact-byte reconciliation. It
        // rebuilds a private live session from the validated manifest and
        // reviewed preview, obtains one batch, one approval per changed file,
        // and one journal-publication approval before publishing. It then pins
        // the verified journal and replaces existing regular files within the
        // same call. Create candidates are deferred; unmanaged extras are
        // informational. Missing, refused, or throwing callbacks fail closed.
        // Callback views borrow exact bytes only for the callback duration.
        // The caller must keep the validated desired and reviewed preview
        // objects stable for the duration of this call; their evidence is
        // revalidated after approvals. Workspace path, journal name, and limits
        // are copied before callbacks run.
        // The result reports ordered confirmed/possible changes and residual
        // stages; a published journal is retained for explicit inspection or
        // rollback, with no automatic rollback. The operation is not an atomic
        // multi-file transaction and Windows has a narrow close-before-rename
        // interval without a file-ID compare-and-swap.
        // The v1 journal stores only default-stream bytes. The executor rejects
        // named alternate streams and selected unsupported file attributes,
        // but does not preserve ACLs, owner, timestamps, ordinary attributes,
        // or other object metadata. The journal is unkeyed, and directory-entry
        // power-loss durability is not guaranteed.
        [[nodiscard]] JournaledReconciliationExecutionResult
        ExecuteExistingFileReconciliationWithJournal(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view journalFileName,
            const JournaledReconciliationBatchApprovalHandler& authorizeBatch,
            const JournaledReconciliationFileApprovalHandler& approveFile,
            const JournaledReconciliationPublicationApprovalHandler& authorizePublication,
            const JournaledReconciliationExecutionLimits& limits = {}) const;

        // Performs one complete, opt-in guarded regular-file creation using
        // the private E5 intent/stage-record/no-replace protocol. All six
        // synchronous approvals are mandatory. Their borrowed views are valid
        // only during each callback; caller inputs and callback context must
        // remain stable for the duration of the call. Same-thread recursive
        // calls are rejected. This returns a bounded report, never handles or
        // reusable authority. A successful report confirms the in-call
        // operation only; the unkeyed records do not establish historical
        // authorship or authorize later cleanup/recovery.
        [[nodiscard]] GuardedFileCreationResult CreateRegularFileWithRecovery(
            const GuardedFileCreationRequest& request) const;

        // Reads one bounded journal from the designated directory and verifies
        // that its derived workspace identity matches the supplied workspace.
        [[nodiscard]] RecoveryJournalReadResult Read(
            const std::filesystem::path& workspaceRoot,
            const std::filesystem::path& trustedJournalDirectory,
            std::string_view journalFileName,
            const RecoveryJournalLimits& limits = {}) const;

        // Loads and validates the named journal itself, then observes each
        // target. States describe a bounded, non-atomic observation only; they
        // do not prove transaction completion or authorize recovery actions.
        [[nodiscard]] RecoveryJournalInspectionResult Inspect(
            const std::filesystem::path& workspaceRoot,
            const std::filesystem::path& trustedJournalDirectory,
            std::string_view journalFileName,
            const RecoveryJournalInspectionLimits& limits = {}) const;

        // Reads only the operation-ID-derived creation records in the
        // conventional .bootstrapforge/journals directory and, only after a
        // valid workspace-bound intent, observes that intent's destination
        // and reserved stage leaf. This read-only result is non-atomic and
        // never grants authorship, ownership, completion, or cleanup authority.
        [[nodiscard]] CreationRecoveryInspectionResult InspectCreationRecovery(
            const std::filesystem::path& workspaceRoot,
            std::uint64_t operationId,
            const CreationRecoveryInspectionLimits& limits = {}) const;

        // Loads and pins the persisted journal, validates every target, then
        // requires batch authorization and separate approval for each write.
        // Only exact Proposed targets can be restored; Original/Unchanged are
        // no-ops, while any other state blocks the whole batch. Windows
        // replacement has no conditional file-ID compare-and-swap, so a narrow
        // race remains after the final target check and handle close. This is
        // not atomic multi-file rollback, provenance, or crash recovery.
        [[nodiscard]] RecoveryJournalRollbackResult Rollback(
            const std::filesystem::path& workspaceRoot,
            const std::filesystem::path& trustedJournalDirectory,
            std::string_view journalFileName,
            const RollbackAuthorizationHandler& authorizeBatch,
            const RollbackEntryApprovalHandler& approveEntry,
            const RecoveryJournalInspectionLimits& limits = {}) const;
    };
}
