#pragma once

#include <BootstrapForge/Infrastructure/Generation/LiveExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/GuardedFileCreationContract.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <span>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    enum class CreationApprovalSessionStatus
    {
        Ready,
        Denied,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    enum class CreationApprovalSessionReason
    {
        None,
        InvalidInput,
        BindingFailed,
        JournalDirectoryUnavailable,
        ArtifactNameOccupied,
        DestinationNameOccupied,
        CallbackViewRejected,
        RecordPreparationFailed,
        MissingApproval,
        ApprovalDenied,
        ApprovalThrew,
        CallerEvidenceChanged,
        FreshScanChanged,
        NativeBindingChanged,
        LimitExceeded,
        PublicationUncertain,
        AllocationFailure,
        UnexpectedFailure
    };

    // Explicit operation boundary where the current failure was observed.
    // This remains independent of earlier publication/stage/install facts.
    enum class CreationApprovalFailureBoundary : std::uint8_t
    {
        InputPreflight,
        InitialBinding,
        BatchApproval,
        SelectedFileApproval,
        ProtocolApproval,
        IntentPublicationApproval,
        PostApprovalInputRevalidation,
        PostApprovalScopeScan,
        IntentPublication,
        TargetStagePreparation,
        PostStageInputRevalidation,
        PostStageScopeVerification,
        StageBoundPublicationApproval,
        StageBoundPublication,
        InstallationApproval,
        PreInstallInputRevalidation,
        PreInstallScopeScan,
        DestinationInstallation,
        FinalVerification
    };

    struct CreationApprovalParentView final
    {
        std::string_view RelativePath;
        std::string_view PhysicalId;
    };

    enum class CreationApprovalPurpose
    {
        ScopeContentProtocolReview,
        PhaseOneIntentPublication,
        PhaseTwoStagePublication,
        DestinationInstallation
    };

    enum class CreationFinalNameObservation : std::uint8_t
    {
        NotAttempted,
        VerifiedAbsent,
        PresentOrCollision,
        Unverifiable
    };

    // Conservative byte/query/handle ceilings tied to one protocol phase.
    // These are reservations, not measurements of actual OS work.
    struct CreationProtocolPhaseBudget final
    {
        // A full physical scan under the already reviewed scan policy.
        // Separate from directory-listing query reservations below.
        std::uint64_t FullScopeScanBytes = 0;
        std::uint64_t JournalTransferBytes = 0;
        std::uint64_t TargetTransferBytes = 0;
        std::uint64_t CodecInputSpanBytes = 0;
        std::size_t DirectoryEntries = 0;
        std::size_t DirectoryRecordBytes = 0;
        std::size_t DirectoryQueryCalls = 0;
        std::size_t DirectoryQueryBufferBytes = 0;
        // Bounded FILE_STREAM_INFORMATION calls and buffer capacities only;
        // identity, attributes, and final-path queries are separate native
        // metadata operations. The API has no returned-length field, so the
        // runtime byte counter is a parsed-record prefix, not OS bytes transferred.
        std::size_t StreamMetadataQueryCalls = 0;
        std::size_t StreamMetadataQueryBytes = 0;
        // Peak additional handles in this phase (not an additive phase total).
        std::size_t AdditionalConcurrentHandles = 0;
        // Handles retained after the phase; these accumulate across phases.
        std::size_t AdditionalRetainedHandles = 0;
        std::size_t MetadataTextBytes = 0;
    };

    struct CreationProtocolResourcePlan final
    {
        bool Ready = false;
        // Later phase estimates are planning placeholders. They are not a
        // sufficient or executable budget until each later gate recomputes
        // and approves its operation-specific plan.
        bool LaterPhaseBudgetsProvisional = true;
        std::size_t IntentRecordEncodedBytes = 0;
        std::size_t ProspectiveStageRecordEncodedBytes = 0;
        std::size_t ProspectivePairEncodedBytes = 0;
        CreationProtocolPhaseBudget PhaseOnePublication;
        // Exact bounded B2a work for the stage-only continuation.
        CreationProtocolPhaseBudget TargetStagePreparation;
        // B2b phase-two record publication budget when enabled; the B2a-only
        // path retains a provisional estimate and does not perform this work.
        CreationProtocolPhaseBudget PhaseTwoStagePublication;
        // Exact C-stage no-replace destination installation work. Zero for
        // earlier phases; this remains separate from the B2b publication.
        CreationProtocolPhaseBudget DestinationInstallation;
        // Remaining cumulative capacity after phase one and both B2 budgets.
        // Its E5C estimate remains provisional. The
        // concurrent-handle field is remaining peak capacity after retained
        // handles; concurrent phase peaks are compared with max(), not summed.
        CreationProtocolPhaseBudget FinalInstallationCeiling;
        std::uint64_t ProtocolJournalTransferCeiling = 0;
        std::uint64_t ProtocolTargetTransferCeiling = 0;
        std::uint64_t ProtocolCodecInputSpanCeiling = 0;
        std::size_t ProtocolDirectoryEntriesCeiling = 0;
        std::size_t ProtocolDirectoryRecordBytesCeiling = 0;
        std::size_t ProtocolDirectoryQueryCallsCeiling = 0;
        std::size_t ProtocolDirectoryQueryBufferBytesCeiling = 0;
        std::size_t ProtocolStreamMetadataQueryCallsCeiling = 0;
        std::size_t ProtocolStreamMetadataQueryBytesCeiling = 0;
        std::size_t ProtocolAdditionalConcurrentHandlesCeiling = 0;
        std::size_t ProtocolAdditionalRetainedHandlesCeiling = 0;
        std::size_t ProtocolMetadataTextBytesCeiling = 0;
    };

    // Caps for later write phases. These are approval-bound limits only;
    // E5A has not measured or reserved an E5B/E5C operation plan.
    struct CreationFutureProtocolCaps final
    {
        std::uint64_t MaxJournalTransferBytes = 512ull * 1024 * 1024;
        std::uint64_t MaxTargetTransferBytes = 512ull * 1024 * 1024;
        std::uint64_t MaxCodecWorkBytes = 512ull * 1024 * 1024;
        std::size_t MaxDirectoryEntries = 524'288;
        std::size_t MaxDirectoryRecordBytes = 2u * 1024u * 1024u * 1024u;
        std::size_t MaxDirectoryQueryCalls = 32'768;
        std::size_t MaxDirectoryQueryBufferBytes = 2u * 1024u * 1024u * 1024u;
        std::size_t MaxStreamMetadataQueryCalls = 16'384;
        std::size_t MaxStreamMetadataQueryBytes = 128u * 1024u * 1024u;
        std::size_t MaxAdditionalConcurrentHandles = 32'768;
        std::size_t MaxAdditionalRetainedHandles = 8'192;
        std::size_t MaxMetadataTextBytes = 4u * 1024u * 1024u;
        // Separately approved post-stage full-scan ceiling. This never changes
        // the reviewed scanner policy; it only reserves another bounded pass.
        std::uint64_t MaxPostStageScopeScanBytes = 256ull * 1024u * 1024u;
        // Separately approved fourth full scan after installation approval.
        std::uint64_t MaxPreInstallScopeScanBytes = 256ull * 1024u * 1024u;

        bool operator==(const CreationFutureProtocolCaps&) const = default;
    };

    // Borrowed only for the duration of an individual callback. It exposes
    // reviewable bytes and identities, never native handles or a reusable
    // approval capability.
    struct CreationApprovalRequestView final
    {
        CreationApprovalPurpose Purpose = CreationApprovalPurpose::ScopeContentProtocolReview;
        std::uint64_t OperationId = 0;
        ExactFileCreationOperationKind OperationKind =
            ExactFileCreationOperationKind::CreateRegularFile;
        ExactFileCreationPreimageState RequiredPreimage =
            ExactFileCreationPreimageState::Absent;
        ExactFileCreationObservedDestination ReviewedDestination =
            ExactFileCreationObservedDestination::NotObservedInSnapshot;
        bool AtomicNoReplaceInstallationRequired = true;
        // E5B2a fixture operation: after the phase-one intent is published,
        // write and retain the exact approved bytes at the reserved target
        // stage name. This does not install the destination or publish phase 2.
        bool CreateVerifiedTargetStageAfterPhaseOne = false;
        bool PublishStageBoundRecordAfterTargetStage = false;
        bool InstallDestinationAfterStageBoundRecord = false;
        std::uint32_t DesiredManifestVersion = 0;
        bool ExplicitLogicalRoot = false;
        std::string_view WorkspaceIdentity;
        std::string_view RootVersion;
        std::string_view RootCanonicalPath;
        std::string_view RootPhysicalId;
        std::string_view MetadataDirectoryPhysicalId;
        std::string_view JournalDirectoryPath;
        std::string_view JournalDirectoryPhysicalId;
        std::string_view RelativePath;
        std::string_view LogicalId;
        std::span<const std::byte> DesiredBytes;
        std::uint64_t DesiredSize = 0;
        Domain::Types::Hash DesiredBlake3;
        Domain::Types::Hash RawManifestHash;
        Domain::Types::Hash SemanticPreviewFingerprint;
        Domain::Types::Hash CreationIntentIdentity;
        Domain::Types::Hash IntentPayloadIntegrityBlake3;
        Domain::Types::Hash IntentFullEncodedBlake3;
        Domain::Types::Hash StageBoundPayloadIntegrityBlake3;
        Domain::Types::Hash StageBoundFullEncodedBlake3;
        std::span<const std::byte> IntentRecordBytes;
        std::span<const std::byte> StageRecordBytes;
        Domain::Types::Hash StageRecordPayloadIntegrityBlake3;
        Domain::Types::Hash StageRecordFullEncodedBlake3;
        std::string_view TargetStagePhysicalId;
        std::string_view TargetStageRelativePath;
        std::span<const CreationApprovalParentView> Parents;
        ExactFileCreationDeferredScope Deferred;
        std::string_view IntentRecordName;
        std::string_view StageRecordName;
        std::string_view StageLeafName;
        std::string_view IntentTemporaryName;
        std::string_view StagePublicationTemporaryName;
        std::string_view ProtocolVersion;
        std::string_view DesiredPolicyVersion;
        std::string_view C2FingerprintVersion;
        std::string_view ScanPolicyVersion;
        Application::Manifest::DesiredManifestValidationPolicy DesiredPolicy;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
        ExactFileCreationIntentLimits IntentLimits;
        CreationRecoveryLimits CodecLimits;
        CreationFutureProtocolCaps FutureProtocolCaps;
        CreationProtocolResourcePlan ProtocolResourcePlan;
        std::size_t ApprovalMetadataTextBytesCap = 0;
        std::size_t ApprovalMetadataTextBytesAccounted = 0;
        std::size_t CodecProjectionMetadataBytesCap = 0;
        bool DetailedFutureResourcePlanAvailable = false;
        std::size_t MaxStageRecordBytesCap = 0;
        bool StageRecordFullDigestAvailable = false;
        std::uint64_t OperationScanBytesCap = 0;
        std::size_t OperationDirectoryEntriesCap = 0;
        std::size_t OperationDirectoryRecordBytesCap = 0;
        std::size_t OperationDirectoryQueryCallsCap = 0;
        std::size_t OperationDirectoryQueryBufferBytesCap = 0;
        std::size_t OperationConcurrentHandlesCap = 0;
        std::size_t OperationRetainedHandlesCap = 0;
        std::size_t OperationIdentityTextCap = 0;
        std::size_t OperationDiagnosticPathCap = 0;
        std::size_t OperationDiagnosticCountCap = 0;
        std::uint64_t OperationScanBytesReserved = 0;
        std::size_t OperationDirectoryEntriesReserved = 0;
        std::size_t OperationDirectoryRecordBytesReserved = 0;
        std::size_t OperationDirectoryQueriesReserved = 0;
        std::size_t OperationDirectoryBufferBytesReserved = 0;
        std::size_t OperationNativeHandlesReserved = 0;
        std::size_t OperationRetainedNativeHandlesReserved = 0;
        std::size_t OperationIdentityTextReserved = 0;
        std::size_t OperationDiagnosticPathBytesReserved = 0;
        std::size_t OperationDiagnosticsReserved = 0;
        // Includes both expected-absent probes and expected-present identity checks.
        std::size_t OperationNativeNameProbesReserved = 0;
    };

    using CreationApprovalCallback = bool (*)(
        const CreationApprovalRequestView&, void* context);

    struct CreationApprovalSessionLimits final
    {
        LiveExactFileCreationLimits Binding;
        CreationRecoveryLimits Codec;
        // Bounds E5A-owned identity/locator/parent text retained in addition
        // to E3 evidence. Codec projections have their independent codec cap.
        std::size_t MaxApprovalMetadataTextBytes = 4u * 1024u * 1024u;
        CreationFutureProtocolCaps FutureProtocol;
        // Operation-wide caps cover the initial and approval-time scans plus
        // their native directory probes. They never reduce reviewed scan caps.
        std::uint64_t MaxAggregateScanBytes = 512ull * 1024 * 1024;
        std::size_t MaxAggregateDirectoryEntries = 524'288;
        std::size_t MaxAggregateDirectoryRecordBytes = 2u * 1024u * 1024u * 1024u;
        std::size_t MaxAggregateDirectoryQueryCalls = 32'768;
        std::size_t MaxAggregateDirectoryQueryBufferBytes = 2u * 1024u * 1024u * 1024u;
        std::size_t MaxConcurrentNativeHandles = 131'072;
        std::size_t MaxRetainedNativeHandles = 16'384;
        std::size_t MaxAggregateIdentityTextBytes = 512u * 1024u;
        std::size_t MaxAggregateDiagnosticPathBytes = 256u * 1024u;
        std::size_t MaxAggregateDiagnostics = 64;
    };

    struct CreationApprovalCallbacks final
    {
        CreationApprovalCallback Batch = nullptr;
        CreationApprovalCallback SelectedFile = nullptr;
        CreationApprovalCallback PublicationProtocol = nullptr;
        void* Context = nullptr;
        CreationApprovalCallback IntentPublication = nullptr;
        CreationApprovalCallback StagePublication = nullptr;
        CreationApprovalCallback DestinationInstallation = nullptr;
    };

    struct CreationApprovalSessionSummary final
    {
        CreationApprovalSessionStatus Status = CreationApprovalSessionStatus::Blocked;
        CreationApprovalSessionReason Reason = CreationApprovalSessionReason::InvalidInput;
        CreationApprovalFailureBoundary FailureBoundary =
            CreationApprovalFailureBoundary::InputPreflight;
        std::uint64_t OperationId = 0;
        Domain::Types::Hash IntentIdentity;
        std::optional<ExactFileCreationDeferredScope> DeferredScopeObserved;
        Domain::Types::Hash IntentPayloadIntegrityBlake3;
        Domain::Types::Hash IntentFullEncodedBlake3;
        Domain::Types::Hash StageBoundPayloadIntegrityBlake3;
        Domain::Types::Hash StageBoundFullEncodedBlake3;
        std::optional<Domain::Types::Hash> PostStageScopeSemanticFingerprint;
        std::size_t BatchApprovalCalls = 0;
        std::size_t SelectedFileApprovalCalls = 0;
        std::size_t PublicationProtocolApprovalCalls = 0;
        std::size_t IntentPublicationApprovalCalls = 0;
        std::size_t StagePublicationApprovalCalls = 0;
        std::size_t DestinationInstallationApprovalCalls = 0;
        std::uint64_t ScanBytesReserved = 0;
        std::uint64_t ScanBytesObserved = 0;
        std::size_t DirectoryEntriesReserved = 0;
        std::size_t DirectoryEntriesObserved = 0;
        std::size_t DirectoryRecordBytesReserved = 0;
        std::size_t DirectoryRecordBytesObserved = 0;
        std::size_t DirectoryQueryCallsReserved = 0;
        std::size_t DirectoryQueryCallsObserved = 0;
        std::size_t DirectoryQueryBufferBytesReserved = 0;
        std::size_t DirectoryQueryBufferBytesProvided = 0;
        std::size_t NativeNameProbesObserved = 0;
        std::size_t NativeNameProbesReserved = 0;
        std::size_t IntentJournalStreamMetadataQueriesReserved = 0;
        std::size_t IntentJournalStreamMetadataQueriesObserved = 0;
        std::size_t NativeHandlesReserved = 0;
        // Exact source-derived session pins retained after the coordinator's
        // final native verification. This is a reservation, not an OS meter.
        std::size_t RetainedNativeHandlesReserved = 0;
        std::size_t ApprovalMetadataTextBytesReserved = 0;
        std::size_t ApprovalMetadataTextBytesAccounted = 0;
        std::size_t CodecProjectionMetadataBytesCap = 0;
        std::size_t IdentityTextBytesReserved = 0;
        std::size_t IdentityTextBytesObserved = 0;
        std::size_t DiagnosticPathBytesReserved = 0;
        std::size_t DiagnosticPathBytesObserved = 0;
        std::size_t DiagnosticsReserved = 0;
        std::size_t DiagnosticsObserved = 0;
        // Counter zeroes are observations only after the first bounded scan
        // instrumentation has started.
        bool NativeObservationStarted = false;
        bool InitialBindingScanAttempted = false;
        bool AllApprovalsGranted = false;
        bool SecondBindingAttemptStarted = false;
        bool SecondFullScanMatched = false;
        bool DestinationAbsentAtFinalProbe = false;
        bool DestinationAbsentBeforeInstall = false;
        bool PreInstallScopeScanAttempted = false;
        bool PreInstallScopeScanMatched = false;
        std::optional<Domain::Types::Hash> PreInstallScopeSemanticFingerprint;
        bool DestinationInstallationApproved = false;
        bool DestinationInstallationAttempted = false;
        std::uint32_t DestinationInstallNativeStatus = 0;
        bool DestinationInstallOutcomeUncertain = false;
        bool DestinationContentVerified = false;
        bool DestinationFinalContentVerified = false;
        bool DestinationFinalVerificationAttempted = false;
        bool DestinationFinalVerificationSucceeded = false;
        bool DestinationFinalNamesAndChainsVerificationAttempted = false;
        bool DestinationPresentAtFinalProbe = false;
        bool TargetStageAbsentAtFinalProbe = false;
        CreationFinalNameObservation TargetStageNameFinalObservation =
            CreationFinalNameObservation::NotAttempted;
        bool DestinationTemporaryArtifactsAbsentAtFinalProbe = false;
        bool DestinationJournalChainFinalVerified = false;
        bool DestinationParentChainFinalVerified = false;
        bool NativePinsHeldAtPrivateContinuationBoundary = false;
        bool ApprovedFutureCapsRetainedAtPrivateContinuationBoundary = false;
        bool NativeHandlesReleased = true;
        bool IsExecutionAuthority = false;
        bool JournalOrStageWasWritten = false;
        // E5B2a target-stage progress. The stage is deliberately retained;
        // this is not destination installation or phase-two publication.
        bool TargetStageCreationAttempted = false;
        bool TargetStageCreated = false;
        bool TargetStageWriteStarted = false;
        bool TargetStageFlushed = false;
        bool TargetStageIdentityVerified = false;
        // Historical first readback; remains true if a later boundary fails.
        bool TargetStageContentVerified = false;
        bool TargetStageFinalContentVerified = false;
        bool TargetStagePinnedForContinuation = false;
        bool TargetStageFinalVerificationAttempted = false;
        bool TargetStageFinalVerificationSucceeded = false;
        bool TargetStageResidualPossible = false;
        bool TargetStageIntentJournalPreCreateVerified = false;
        bool TargetStageIntentJournalFinalVerified = false;
        bool TargetParentPinsReleasedForWritableReopen = false;
        bool TargetParentReopenedByExactIdentityAndPath = false;
        bool StageBoundRecordPublished = false;
        bool StageBoundRecordTemporaryCreated = false;
        bool StageBoundRecordTemporaryWriteStarted = false;
        bool StageBoundRecordTemporaryFlushed = false;
        // Temporary record readback before rename; distinct from the
        // published-record content verification below.
        bool StageBoundRecordTemporaryContentVerified = false;
        bool StageBoundRecordRenameAttempted = false;
        bool StageBoundRecordRenameSucceeded = false;
        bool StageBoundRecordContentVerified = false;
        bool StageBoundRecordPinnedForContinuation = false;
        bool StageBoundRecordPublicationUncertain = false;
        bool StageBoundRecordTemporaryResidualPossible = false;
        bool StageBoundRecordFinalVerificationAttempted = false;
        bool StageBoundRecordFinalVerificationSucceeded = false;
        bool StageBoundRecordPinnedAndScopeFinalVerificationSucceeded = false;
        bool PostStageScopeScanAttempted = false;
        bool PostStageScopeScanMatched = false;
        bool PostStageExpectedStageExclusionObserved = false;
        bool PostStageExpectedIntentExclusionObserved = false;
        std::size_t PostStageExpectedStageExclusionCount = 0;
        std::size_t PostStageExpectedIntentExclusionCount = 0;
        std::uint64_t PostStageScopeScanBytesReserved = 0;
        std::uint64_t PostStageScopeScanBytesObserved = 0;
        std::uint64_t PreInstallScopeScanBytesReserved = 0;
        std::uint64_t PreInstallScopeScanBytesObserved = 0;
        std::size_t PreInstallScopeDiagnosticsReserved = 0;
        std::size_t PreInstallScopeDiagnosticsObserved = 0;
        std::size_t PreInstallScopeDiagnosticPathBytesReserved = 0;
        std::size_t PreInstallScopeDiagnosticPathBytesObserved = 0;
        std::size_t PreInstallScopeFirstDiagnosticCode = 0;
        std::size_t PostStageScopeDiagnosticsReserved = 0;
        std::size_t PostStageScopeDiagnosticsObserved = 0;
        std::size_t PostStageScopeFirstDiagnosticCode = 0;
        std::size_t PostStageScopeDiagnosticPathBytesReserved = 0;
        std::size_t PostStageScopeDiagnosticPathBytesObserved = 0;
        std::uint64_t StageBoundRecordWriteBytesObserved = 0;
        std::uint64_t StageBoundRecordReadBytesObserved = 0;
        std::uint64_t StageBoundRecordTransferBytesReserved = 0;
        std::uint64_t StageBoundRecordReadBytesReserved = 0;
        std::uint64_t StageBoundRecordWriteBytesReserved = 0;
        std::uint64_t StageBoundIntentReadBytesObserved = 0;
        std::uint64_t StageBoundTargetReadBytesObserved = 0;
        std::uint64_t StageBoundIntentReadBytesReserved = 0;
        std::uint64_t StageBoundTargetReadBytesReserved = 0;
        std::size_t StageBoundRecordStreamMetadataQueriesReserved = 0;
        std::size_t StageBoundRecordStreamMetadataQueriesObserved = 0;
        // Buffer capacity reserved versus record-prefix bytes parsed. The
        // parser does not expose native OS transfer counts.
        std::size_t StageBoundRecordStreamMetadataBytesReserved = 0;
        std::size_t StageBoundRecordStreamMetadataBytesParsed = 0;
        std::uint64_t DestinationInstallJournalReadBytesReserved = 0;
        std::uint64_t DestinationInstallJournalReadBytesObserved = 0;
        std::uint64_t DestinationInstallTargetReadBytesReserved = 0;
        std::uint64_t DestinationInstallTargetReadBytesObserved = 0;
        std::uint64_t DestinationInstallCodecInputSpanBytesReserved = 0;
        std::uint64_t DestinationInstallCodecInputSpanBytesObserved = 0;
        std::size_t DestinationInstallStreamMetadataQueriesReserved = 0;
        std::size_t DestinationInstallStreamMetadataQueriesObserved = 0;
        std::size_t DestinationInstallStreamMetadataBytesReserved = 0;
        std::size_t DestinationInstallStreamMetadataBytesParsed = 0;
        std::size_t DestinationInstallNameProbesReserved = 0;
        std::size_t DestinationInstallNameProbesObserved = 0;
        bool DestinationInstalled = false;
        std::uint64_t TargetStageWriteBytesObserved = 0;
        // Cumulative B2a target read bytes: initial and final exact readbacks.
        std::uint64_t TargetStageReadBytesObserved = 0;
        std::uint64_t TargetStageFinalReadBytesObserved = 0;
        // Combined B2a stage write plus two exact reads; planned as 3x desired bytes.
        std::uint64_t TargetStageTransferBytesReserved = 0;
        // B2a P1 rereads only; phase-one IntentJournalReadBytesObserved stays
        // historical and is not charged a second time here.
        std::uint64_t TargetStageJournalReadBytesObserved = 0;
        std::uint64_t TargetStageJournalTransferBytesReserved = 0;
        std::size_t TargetStageStreamMetadataQueriesReserved = 0;
        std::size_t TargetStageStreamMetadataQueriesObserved = 0;
        std::size_t TargetStageStreamMetadataBytesReserved = 0;
        std::size_t TargetStageStreamMetadataBytesParsed = 0;
        std::size_t TargetStageIntentJournalStreamMetadataQueriesReserved = 0;
        std::size_t TargetStageIntentJournalStreamMetadataQueriesObserved = 0;
        std::size_t TargetStageIntentJournalStreamMetadataBytesReserved = 0;
        std::size_t TargetStageIntentJournalStreamMetadataBytesParsed = 0;
        bool IntentJournalTemporaryCreated = false;
        bool IntentJournalTemporaryWriteStarted = false;
        bool IntentJournalTemporaryFlushed = false;
        bool IntentJournalTemporaryContentVerified = false;
        bool IntentJournalRenameAttempted = false;
        bool IntentJournalRenameSucceeded = false;
        bool IntentJournalPublished = false;
        bool IntentJournalContentVerified = false;
        bool IntentJournalPinnedForContinuation = false;
        bool IntentJournalPublicationUncertain = false;
        bool IntentJournalTemporaryResidualPossible = false;
        bool IntentJournalFinalVerificationAttempted = false;
        bool IntentJournalFinalVerificationSucceeded = false;
        bool FinalContinuationVerificationAttempted = false;
        bool FinalContinuationVerificationSucceeded = false;
        std::uint64_t IntentJournalWriteBytesObserved = 0;
        std::uint64_t IntentJournalReadBytesObserved = 0;
        std::uint64_t IntentJournalTransferBytesReserved = 0;
        std::uint64_t IntentJournalCodecInputSpanBytesReserved = 0;
        std::size_t IntentJournalStreamMetadataBytesReserved = 0;
        std::size_t IntentJournalStreamMetadataBytesParsed = 0;
        CreationProtocolResourcePlan ProtocolResourcePlan;
        std::size_t DiagnosticsOmitted = 0;
    };

    struct CreationApprovalSessionTestHooks final
    {
        void (*AfterInitialBindingBeforeArtifactChecks)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterApprovalsBeforeRescan)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterSecondScanBeforeFinalProbe)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterIntentJournalTemporaryCreated)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterIntentJournalTemporaryFlushed)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterIntentJournalRename)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterIntentJournalVerified)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterIntentJournalPinned)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterTargetStageCreated)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterTargetStageFlushed)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterTargetStageContentVerified)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterTargetStagePinned)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*BeforeTargetStageFinalContentRead)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStagePublicationApproval)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterPhaseTwoScopeScan)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStageRecordTemporaryCreated)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStageRecordTemporaryFlushed)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStageRecordRename)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStageRecordVerified)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStageRecordPinned)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterStageRecordFinalReadback)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterDestinationInstallationApproval)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterPreInstallScopeScan)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*BeforeDestinationInstallRename)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterDestinationInstallRename)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterDestinationInstallContentReadback)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
        void (*AfterDestinationFinalContentReadback)(
            const std::filesystem::path& workspaceRoot, void* context) = nullptr;
    };

    enum class CreationDirectoryParserTestOutcome
    {
        Complete,
        Collision,
        LimitExceeded,
        Unverifiable,
        UnsupportedPlatform
    };

    struct CreationDirectoryParserTestResult final
    {
        CreationDirectoryParserTestOutcome Outcome =
            CreationDirectoryParserTestOutcome::Unverifiable;
        std::size_t Entries = 0;
        std::size_t RecordBytesParsed = 0;
    };

    struct LiveExactFileCreationIntentTestHooks final
    {
        void (*AfterFreshScanBeforeParentBinding)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterParentBindingBeforeFinalAbsenceCheck)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterPublicResult)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
    };

    // Private fixture seam: hooks may mutate only the isolated test workspace
    // at genuine native boundaries. They cannot provide or replace evidence.
    class LiveExactFileCreationIntentTestAccess final
    {
    public:
        // Pure parser fixture seam. It accepts synthetic native record bytes
        // only for validating the parser; it cannot create Ready evidence.
        [[nodiscard]] static CreationDirectoryParserTestResult ParseDirectoryRecords(
            std::span<const std::byte> bytes,
            std::string_view requestedLeaf,
            std::size_t maxEntries,
            std::size_t maxRecordBytes,
            bool forceComparisonFailure = false) noexcept;

        // Pure projection seam for checking that historical effect flags do
        // not change the explicitly recorded failure boundary or reason.
        [[nodiscard]] static GuardedFileCreationFailurePhase MapFailurePhase(
            const CreationApprovalSessionSummary& summary) noexcept;
        [[nodiscard]] static GuardedFileCreationReason MapFailureReason(
            const CreationApprovalSessionSummary& summary) noexcept;
        static void MapProgress(GuardedFileCreationResult& result,
            const CreationApprovalSessionSummary& summary) noexcept;
        static void ApplyResultConstructionFailure(GuardedFileCreationResult& result,
            const CreationApprovalSessionSummary& summary,
            GuardedFileCreationReason reason) noexcept;

        [[nodiscard]] static LiveExactFileCreationIntentResult Prepare(
            const LiveExactFileCreationIntentPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            const LiveExactFileCreationLimits& limits,
            const LiveExactFileCreationIntentTestHooks& hooks,
            void* context = nullptr);

        [[nodiscard]] static CreationApprovalSessionSummary Coordinate(
            const LiveExactFileCreationIntentPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            std::uint64_t operationId,
            const CreationApprovalSessionLimits& limits,
            const CreationApprovalCallbacks& callbacks,
            const CreationApprovalSessionTestHooks* hooks = nullptr);

        // Private fixture seam for the exact in-call E5A session. It returns
        // only a bounded summary and releases every native handle before
        // return; it cannot supply or preserve execution authority.
        [[nodiscard]] static CreationApprovalSessionSummary PublishPhaseOneIntent(
            const LiveExactFileCreationIntentPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            std::uint64_t operationId,
            const CreationApprovalSessionLimits& limits,
            const CreationApprovalCallbacks& callbacks,
            const CreationApprovalSessionTestHooks* hooks = nullptr);

        // Private B2a fixture seam: publishes phase one, exclusively stages
        // the selected file's exact bytes, verifies and pins that stage, then
        // returns only a summary and releases all native handles. It never
        // publishes phase two or installs the destination.
        [[nodiscard]] static CreationApprovalSessionSummary StageTargetAfterPhaseOneIntent(
            const LiveExactFileCreationIntentPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            std::uint64_t operationId,
            const CreationApprovalSessionLimits& limits,
            const CreationApprovalCallbacks& callbacks,
            const CreationApprovalSessionTestHooks* hooks = nullptr);

        [[nodiscard]] static CreationApprovalSessionSummary PublishStageRecordAfterTargetStage(
            const LiveExactFileCreationIntentPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            std::uint64_t operationId,
            const CreationApprovalSessionLimits& limits,
            const CreationApprovalCallbacks& callbacks,
            const CreationApprovalSessionTestHooks* hooks = nullptr);

        // Private C fixture seam: exercises the same in-call native continuation,
        // but returns only a summary and releases all pins.
        [[nodiscard]] static CreationApprovalSessionSummary InstallDestinationAfterStageRecord(
            const LiveExactFileCreationIntentPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            std::uint64_t operationId,
            const CreationApprovalSessionLimits& limits,
            const CreationApprovalCallbacks& callbacks,
            const CreationApprovalSessionTestHooks* hooks = nullptr);
    };
}
