#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation
{
    inline constexpr std::string_view GuardedFileCreationContractVersion =
        "bf-guarded-file-creation-v1";

    // Source-derived full-operation fixed costs, shared with the private E5
    // preflight so public feasibility cannot drift from the implementation.
    inline constexpr std::size_t GuardedFileCreationFullScanCount = 4;
    inline constexpr std::size_t GuardedFileCreationListingPassCount = 96;
    inline constexpr std::size_t GuardedFileCreationNativeNameProbeCount = 95;
    inline constexpr std::size_t GuardedFileCreationFullInstallStreamQueryCount = 45;
    inline constexpr std::size_t GuardedFileCreationStreamQueryBufferBytes = 8u * 1024u;

    enum class GuardedFileCreationApprovalPhase : std::uint8_t
    {
        Batch = 1,
        SelectedFile = 2,
        Protocol = 3,
        IntentRecordPublication = 4,
        StageBoundRecordPublication = 5,
        DestinationInstallation = 6
    };

    enum class GuardedFileCreationWorkPhase : std::uint8_t
    {
        InitialBinding = 0,
        IntentRecordPublication = 1,
        TargetStagePreparation = 2,
        StageBoundRecordPublication = 3,
        DestinationInstallation = 4,
        FinalVerification = 5,
        Count = 6
    };

    [[nodiscard]] constexpr std::size_t GuardedFileCreationPhaseIndex(
        GuardedFileCreationWorkPhase phase) noexcept
    {
        return static_cast<std::size_t>(phase);
    }

    [[nodiscard]] constexpr bool IsGuardedFileCreationWorkPhase(
        GuardedFileCreationWorkPhase phase) noexcept
    {
        return GuardedFileCreationPhaseIndex(phase) <
            static_cast<std::size_t>(GuardedFileCreationWorkPhase::Count);
    }

    enum class GuardedFileCreationStatus : std::uint8_t
    {
        Completed = 1,
        Denied = 2,
        Changed = 3,
        Incomplete = 4,
        Blocked = 5,
        Failed = 6,
        Partial = 7,
        Uncertain = 8,
        Unsupported = 9
    };

    enum class GuardedFileCreationFailurePhase : std::uint8_t
    {
        None = 0,
        InputPreflight = 1,
        InitialBinding = 2,
        BatchApproval = 3,
        SelectedFileApproval = 4,
        ProtocolApproval = 5,
        IntentPublicationApproval = 6,
        IntentPublication = 7,
        TargetStagePreparation = 8,
        StageBoundPublicationApproval = 9,
        StageBoundPublication = 10,
        InstallationApproval = 11,
        DestinationInstallation = 12,
        FinalVerification = 13,
        ResultConstruction = 14,
        PostApprovalInputRevalidation = 15,
        PostApprovalScopeScan = 16,
        PostStageScopeVerification = 17,
        PreInstallInputRevalidation = 18,
        PreInstallScopeScan = 19,
        PostStageInputRevalidation = 20
    };

    enum class GuardedFileCreationReason : std::uint16_t
    {
        None = 0,
        InvalidInput = 1,
        InvalidLimits = 2,
        MissingApproval = 3,
        ApprovalDenied = 4,
        ApprovalCallbackFailed = 5,
        UnsupportedPlatform = 6,
        DesiredEvidenceNotReady = 7,
        ReviewedPreviewNotReady = 8,
        UnsafePath = 9,
        DestinationPresentOrAliased = 10,
        ParentIdentityChanged = 11,
        ScopeChanged = 12,
        JournalCollision = 13,
        JournalPublicationFailed = 14,
        StagePreparationFailed = 15,
        StageRecordPublicationFailed = 16,
        InstallationFailed = 17,
        FinalVerificationFailed = 18,
        AllocationFailure = 19,
        NativeObservationUnverifiable = 20,
        UnexpectedFailure = 21,
        LimitExceeded = 22,
        ReentrantCall = 23
    };

    enum class GuardedFileCreationStageNameObservation : std::uint8_t
    {
        NotAttempted = 0,
        VerifiedAbsent = 1,
        OccupiedOrCollision = 2,
        Unverifiable = 3
    };

    // This is an explicit full-operation cap set. E7B maps matching fields
    // one-to-one to CreationApprovalSessionLimits and its FutureProtocol caps;
    // it may not silently raise a cap or substitute a tighter reviewed scan.
    // Binding contains per-scan native listing caps, while aggregate fields
    // reserve the full operation. The listing defaults are intentionally
    // lower than standalone E3 maxima so the source-derived 96-pass plan fits.
    struct GuardedFileCreationOperationLimits final
    {
        [[nodiscard]] static constexpr LiveExactFileCreationLimits
        DefaultBindingLimits() noexcept
        {
            LiveExactFileCreationLimits value;
            value.MaxDirectoryEntriesPerPass = 4'096;
            value.MaxDirectoryBytesPerPass = 16u * 1024u * 1024u;
            value.MaxDirectoryQueryCallsPerPass = 128;
            value.MaxDiagnostics = 16;
            return value;
        }

        LiveExactFileCreationLimits Binding = DefaultBindingLimits();
        CreationRecoveryLimits Codec;

        std::uint64_t MaxAggregateScanBytes = 1ull * 1024u * 1024u * 1024u;
        std::uint64_t MaxAggregateJournalTransferBytes = 1ull * 1024u * 1024u * 1024u;
        std::uint64_t MaxAggregateTargetTransferBytes = 512ull * 1024u * 1024u;
        std::uint64_t MaxAggregateCodecInputSpanBytes = 1ull * 1024u * 1024u * 1024u;

        std::size_t MaxAggregateDirectoryEntries = 524'288;
        std::size_t MaxAggregateDirectoryRecordBytes = 2u * 1024u * 1024u * 1024u;
        std::size_t MaxAggregateDirectoryQueryCalls = 32'768;
        std::size_t MaxAggregateDirectoryQueryBufferBytes = 2u * 1024u * 1024u * 1024u;
        std::size_t MaxAggregateNativeNameProbes = 1'024;
        std::size_t MaxAggregateStreamMetadataQueryCalls = 16'384;
        std::size_t MaxAggregateStreamMetadataBufferBytes = 128u * 1024u * 1024u;

        std::size_t MaxConcurrentNativeHandles = 131'072;
        std::size_t MaxRetainedNativeHandles = 16'384;
        std::size_t MaxAggregateIdentityTextBytes = 512u * 1024u;
        // These aggregate only the four binding scans. Later post-stage and
        // pre-install scan diagnostics keep their separately reported exact
        // reviewed PhysicalSnapshotLimits bounds.
        std::size_t MaxAggregateDiagnosticPathBytes = 256u * 1024u;
        std::size_t MaxAggregateDiagnostics = 64;
        std::size_t MaxApprovalMetadataTextBytes = 4u * 1024u * 1024u;
        std::size_t MaxResultMetadataBytes = 1u * 1024u * 1024u;

        // One-to-one mappings to CreationFutureProtocolCaps. These are
        // additional future-phase ceilings, separate from the total
        // operation handle caps and P1 approval-metadata cap above.
        std::size_t MaxFutureAdditionalConcurrentHandles = 32'768;
        std::size_t MaxFutureAdditionalRetainedHandles = 8'192;
        std::size_t MaxFutureMetadataTextBytes = 4u * 1024u * 1024u;

        // Each later full scan uses the exact reviewed per-scan limits.
        std::uint64_t MaxPostStageScopeScanBytes = 256ull * 1024u * 1024u;
        std::uint64_t MaxPreInstallScopeScanBytes = 256ull * 1024u * 1024u;
    };

    struct GuardedFileCreationPhaseBudget final
    {
        // False when the private coordinator does not split the operation's
        // aggregate reservation into a truthful row for this phase.
        bool Available = false;
        std::uint64_t FullScopeScanBytes = 0;
        std::uint64_t JournalTransferBytes = 0;
        std::uint64_t TargetTransferBytes = 0;
        std::uint64_t CodecInputSpanBytes = 0;
        std::size_t DirectoryEntries = 0;
        std::size_t DirectoryRecordBytes = 0;
        std::size_t DirectoryQueryCalls = 0;
        std::size_t DirectoryQueryBufferBytes = 0;
        // Some native name probes are reserved operation-wide but are not
        // attributed to a phase by the current coordinator.
        std::optional<std::size_t> NativeNameProbes;
        std::size_t StreamMetadataQueryCalls = 0;
        std::size_t StreamMetadataBufferBytes = 0;
        // Additional protocol handles beyond the initial binding reservation.
        // These are bounded reservations, not runtime OS handle counts.
        std::size_t AdditionalConcurrentHandlesPeak = 0;
        // Cumulative additional handles retained after this phase.
        std::size_t AdditionalRetainedHandlesAfterPhase = 0;
        // Retained text bytes only, not allocator/container overhead.
        std::size_t MetadataTextBytes = 0;
    };

    struct GuardedFileCreationResourcePlan final
    {
        bool Available = false;
        bool LaterPhasesProvisional = false;
        // Exact retained result-text cap is separate from operation metadata
        // and identity reservations; it excludes allocator/container overhead.
        std::size_t ResultMetadataBytesCap = 0;
        // Prospective encoded-size measurements are planning facts only. The
        // phase-two record itself is unavailable until the native stage ID
        // exists and the record is actually prepared.
        std::optional<std::size_t> ProspectiveIntentRecordEncodedBytes;
        std::optional<std::size_t> ProspectiveStageBoundRecordEncodedBytes;
        std::optional<std::size_t> ProspectivePairEncodedBytes;
        // Initial scan/session reservation to which the additional protocol
        // handle ceilings below are added for an operation-wide peak.
        std::size_t BaseConcurrentHandlesReserved = 0;
        std::size_t BaseRetainedHandlesReserved = 0;
        std::size_t PostStageScanDiagnosticsPerPass = 0;
        std::size_t PostStageScanDiagnosticPathBytesPerPass = 0;
        std::size_t PreInstallScanDiagnosticsPerPass = 0;
        std::size_t PreInstallScanDiagnosticPathBytesPerPass = 0;
        std::array<GuardedFileCreationPhaseBudget,
            static_cast<std::size_t>(GuardedFileCreationWorkPhase::Count)> Phases{};
        GuardedFileCreationPhaseBudget OperationTotal{};
    };

    enum class GuardedFileCreationLimitsIssue : std::uint8_t
    {
        None = 0,
        InvalidReviewedScan = 1,
        InvalidLimitValue = 2,
        ReviewedScanLimitNotCovered = 3,
        ArithmeticOverflow = 4,
        AggregateScanLimitTooSmall = 5,
        LaterScanLimitTooSmall = 6,
        DirectoryEntriesLimitTooSmall = 7,
        DirectoryRecordBytesLimitTooSmall = 8,
        DirectoryQueryCallsLimitTooSmall = 9,
        DirectoryBufferLimitTooSmall = 10,
        DiagnosticsLimitTooSmall = 11,
        DiagnosticPathLimitTooSmall = 12,
        IdentityTextLimitTooSmall = 13,
        StreamMetadataLimitTooSmall = 14,
        NativeNameProbesLimitTooSmall = 15,
        InvalidReviewedPreview = 16
    };

    struct GuardedFileCreationRequiredReservation final
    {
        std::uint64_t FullScopeScanBytes = 0;
        std::size_t DirectoryEntries = 0;
        std::size_t DirectoryRecordBytes = 0;
        std::size_t DirectoryQueryCalls = 0;
        std::size_t DirectoryQueryBufferBytes = 0;
        std::size_t BindingDiagnostics = 0;
        std::size_t DiagnosticPathBytes = 0;
        std::size_t IdentityTextBytes = 0;
        std::size_t NativeNameProbes = GuardedFileCreationNativeNameProbeCount;
        std::size_t StreamMetadataQueryCalls =
            GuardedFileCreationFullInstallStreamQueryCount;
        std::size_t StreamMetadataBufferBytes =
            GuardedFileCreationFullInstallStreamQueryCount *
            GuardedFileCreationStreamQueryBufferBytes;
        // E5's post-stage and pre-install scans use the exact reviewed scan
        // policy. These per-pass diagnostics remain governed by that policy,
        // separate from BindingDiagnostics and DiagnosticPathBytes.
        std::size_t PostStageScanDiagnosticsPerPass = 0;
        std::size_t PostStageScanDiagnosticPathBytesPerPass = 0;
        std::size_t PreInstallScanDiagnosticsPerPass = 0;
        std::size_t PreInstallScanDiagnosticPathBytesPerPass = 0;
    };

    struct GuardedFileCreationLimitsValidation final
    {
        GuardedFileCreationLimitsIssue Issue = GuardedFileCreationLimitsIssue::None;
        GuardedFileCreationRequiredReservation Required;

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Issue == GuardedFileCreationLimitsIssue::None;
        }
    };

    // Pure source-derived feasibility check. Variable record/target transfer
    // requirements still depend on exact prepared bytes and must be computed
    // again by the future Store call before any filesystem I/O. Binding
    // diagnostics cover the four binding scans; the post-stage and pre-install
    // diagnostic budgets are separately returned from the exact reviewed scan
    // policy below.
    [[nodiscard]] inline GuardedFileCreationLimitsValidation
    ValidateGuardedFileCreationLimits(
        const GuardedFileCreationOperationLimits& limits,
        const Filesystem::PhysicalSnapshotLimits& reviewedScan,
        const Reconciliation::ReconciliationPreviewLimits& reviewedPreview = {}) noexcept
    {
        constexpr std::size_t FullScopeScanCount = GuardedFileCreationFullScanCount;
        constexpr std::size_t DirectoryListingPasses = GuardedFileCreationListingPassCount;
        constexpr std::size_t DirectoryQueryBufferBytes = 64u * 1024u;
        constexpr std::uint64_t MaxPerScanBytes = 256ull * 1024u * 1024u;
        constexpr std::uint64_t MaxOperationScanBytes = 1ull * 1024u * 1024u * 1024u;
        constexpr std::uint64_t MaxOperationTransferBytes = 1ull * 1024u * 1024u * 1024u;
        constexpr std::size_t MaxDirectoryEntries = 524'288;
        constexpr std::size_t MaxDirectoryBytes = 2u * 1024u * 1024u * 1024u;
        constexpr std::size_t MaxDirectoryCalls = 32'768;
        constexpr std::size_t MaxDirectoryBuffer = 2u * 1024u * 1024u * 1024u;
        constexpr std::size_t MaxStreamQueries = 16'384;
        constexpr std::size_t MaxStreamBuffer = 128u * 1024u * 1024u;
        constexpr std::size_t MaxHandles = 131'072;
        constexpr std::size_t MaxRetainedHandles = 16'384;
        constexpr std::size_t MaxIdentityText = 512u * 1024u;
        constexpr std::size_t MaxDiagnosticPath = 256u * 1024u;
        constexpr std::size_t MaxDiagnostics = 64;
        constexpr std::size_t MaxMetadataText = 8u * 1024u * 1024u;
        constexpr std::size_t MaxResultText = 16u * 1024u * 1024u;
        constexpr std::size_t MaxNameProbes = 4'096;
        constexpr std::size_t MaxPerPassDirectoryEntries = 16'384;
        constexpr std::size_t MaxPerPassDirectoryBytes = 64u * 1024u * 1024u;
        constexpr std::size_t MaxPerPassDirectoryCalls = 1'024;
        constexpr std::size_t MaxPerPassDiagnostics = 32;
        constexpr std::size_t MaxPerPassDiagnosticPath = 4'096;
        constexpr std::size_t MaxPerPassIdentityText = 256u * 1024u;
        GuardedFileCreationLimitsValidation result;
        const auto reject = [&](GuardedFileCreationLimitsIssue issue)
        {
            result.Issue = issue;
            return result;
        };
        if (!Filesystem::PhysicalFilesystemScanner::AreLimitsValid(reviewedScan))
            return reject(GuardedFileCreationLimitsIssue::InvalidReviewedScan);
        if (!Reconciliation::ReconciliationPreviewBuilder::AreLimitsValid(reviewedPreview))
            return reject(GuardedFileCreationLimitsIssue::InvalidReviewedPreview);

        if (limits.Binding.MaxAggregateScanBytes == 0 ||
            limits.Binding.MaxAggregateScanBytes > MaxPerScanBytes ||
            limits.Binding.MaxDirectoryEntriesPerPass == 0 ||
            limits.Binding.MaxDirectoryEntriesPerPass > MaxPerPassDirectoryEntries ||
            limits.Binding.MaxDirectoryBytesPerPass == 0 ||
            limits.Binding.MaxDirectoryBytesPerPass > MaxPerPassDirectoryBytes ||
            limits.Binding.MaxDirectoryQueryCallsPerPass == 0 ||
            limits.Binding.MaxDirectoryQueryCallsPerPass > MaxPerPassDirectoryCalls ||
            limits.Binding.MaxRetainedDirectoryHandles == 0 ||
            limits.Binding.MaxRetainedDirectoryHandles > MaxRetainedHandles ||
            limits.Binding.MaxConcurrentNativeHandles == 0 ||
            limits.Binding.MaxConcurrentNativeHandles > MaxHandles ||
            limits.Binding.MaxDiagnostics > MaxPerPassDiagnostics ||
            limits.Binding.MaxDiagnosticPathBytes > MaxPerPassDiagnosticPath ||
            limits.Binding.MaxIdentityTextBytes == 0 ||
            limits.Binding.MaxIdentityTextBytes > MaxPerPassIdentityText ||
            !ExactFileCreationIntentPreparer::LimitsAreValid(limits.Binding.Intent) ||
            !CreationRecoveryCodec::LimitsAreValid(limits.Codec) ||
            limits.Codec.MaxRecordBytes > limits.Codec.MaxPairBytes / 2)
            return reject(GuardedFileCreationLimitsIssue::InvalidLimitValue);

        if (limits.Binding.MaxAggregateScanBytes < reviewedScan.MaxAggregateBytes)
            return reject(GuardedFileCreationLimitsIssue::ReviewedScanLimitNotCovered);
        if (reviewedScan.MaxAggregateBytes >
            std::numeric_limits<std::uint64_t>::max() / FullScopeScanCount)
            return reject(GuardedFileCreationLimitsIssue::ArithmeticOverflow);
        result.Required.FullScopeScanBytes =
            reviewedScan.MaxAggregateBytes * FullScopeScanCount;

        const auto checkedProduct = [](std::size_t left, std::size_t right,
            std::size_t& product) constexpr noexcept
        {
            if (right != 0 && left > std::numeric_limits<std::size_t>::max() / right)
                return false;
            product = left * right;
            return true;
        };
        if (!checkedProduct(limits.Binding.MaxDirectoryEntriesPerPass,
                DirectoryListingPasses, result.Required.DirectoryEntries) ||
            !checkedProduct(limits.Binding.MaxDirectoryBytesPerPass,
                DirectoryListingPasses, result.Required.DirectoryRecordBytes) ||
            !checkedProduct(limits.Binding.MaxDirectoryQueryCallsPerPass,
                DirectoryListingPasses, result.Required.DirectoryQueryCalls) ||
            !checkedProduct(result.Required.DirectoryQueryCalls,
                DirectoryQueryBufferBytes, result.Required.DirectoryQueryBufferBytes) ||
            !checkedProduct(limits.Binding.MaxDiagnostics, FullScopeScanCount,
                result.Required.BindingDiagnostics) ||
            !checkedProduct(result.Required.BindingDiagnostics,
                limits.Binding.MaxDiagnosticPathBytes, result.Required.DiagnosticPathBytes) ||
            !checkedProduct(limits.Binding.MaxIdentityTextBytes, 2,
                result.Required.IdentityTextBytes) ||
            !checkedProduct(reviewedScan.MaxDiagnostics, reviewedScan.MaxPathBytes,
                result.Required.PostStageScanDiagnosticPathBytesPerPass) ||
            !checkedProduct(reviewedScan.MaxDiagnostics, reviewedScan.MaxPathBytes,
                result.Required.PreInstallScanDiagnosticPathBytesPerPass) ||
            !checkedProduct(GuardedFileCreationFullInstallStreamQueryCount,
                GuardedFileCreationStreamQueryBufferBytes,
                result.Required.StreamMetadataBufferBytes))
            return reject(GuardedFileCreationLimitsIssue::ArithmeticOverflow);
        result.Required.PostStageScanDiagnosticsPerPass = reviewedScan.MaxDiagnostics;
        result.Required.PreInstallScanDiagnosticsPerPass = reviewedScan.MaxDiagnostics;
        result.Required.NativeNameProbes = GuardedFileCreationNativeNameProbeCount;
        result.Required.StreamMetadataQueryCalls =
            GuardedFileCreationFullInstallStreamQueryCount;

        if (limits.MaxAggregateScanBytes == 0 ||
            limits.MaxAggregateScanBytes > MaxOperationScanBytes ||
            limits.MaxAggregateJournalTransferBytes == 0 ||
            limits.MaxAggregateJournalTransferBytes > MaxOperationTransferBytes ||
            limits.MaxAggregateTargetTransferBytes == 0 ||
            limits.MaxAggregateTargetTransferBytes > MaxOperationTransferBytes ||
            limits.MaxAggregateCodecInputSpanBytes == 0 ||
            limits.MaxAggregateCodecInputSpanBytes > MaxOperationTransferBytes ||
            limits.MaxAggregateNativeNameProbes == 0 ||
            limits.MaxAggregateNativeNameProbes > MaxNameProbes ||
            limits.MaxConcurrentNativeHandles == 0 ||
            limits.MaxConcurrentNativeHandles > MaxHandles ||
            limits.MaxRetainedNativeHandles == 0 ||
            limits.MaxRetainedNativeHandles > MaxRetainedHandles ||
            limits.MaxAggregateIdentityTextBytes == 0 ||
            limits.MaxAggregateIdentityTextBytes > MaxIdentityText ||
            limits.MaxAggregateDiagnosticPathBytes > MaxDiagnosticPath ||
            limits.MaxAggregateDiagnostics > MaxDiagnostics ||
            limits.MaxApprovalMetadataTextBytes == 0 ||
            limits.MaxApprovalMetadataTextBytes > MaxMetadataText ||
            limits.MaxResultMetadataBytes == 0 ||
            limits.MaxResultMetadataBytes > MaxResultText ||
            limits.MaxAggregateDirectoryEntries == 0 ||
            limits.MaxAggregateDirectoryEntries > MaxDirectoryEntries ||
            limits.MaxAggregateDirectoryRecordBytes == 0 ||
            limits.MaxAggregateDirectoryRecordBytes > MaxDirectoryBytes ||
            limits.MaxAggregateDirectoryQueryCalls == 0 ||
            limits.MaxAggregateDirectoryQueryCalls > MaxDirectoryCalls ||
            limits.MaxAggregateDirectoryQueryBufferBytes < DirectoryQueryBufferBytes ||
            limits.MaxAggregateDirectoryQueryBufferBytes > MaxDirectoryBuffer ||
            limits.MaxAggregateStreamMetadataQueryCalls == 0 ||
            limits.MaxAggregateStreamMetadataQueryCalls > MaxStreamQueries ||
            limits.MaxAggregateStreamMetadataBufferBytes == 0 ||
            limits.MaxAggregateStreamMetadataBufferBytes > MaxStreamBuffer ||
            limits.MaxFutureAdditionalConcurrentHandles == 0 ||
            limits.MaxFutureAdditionalConcurrentHandles > MaxHandles ||
            limits.MaxFutureAdditionalRetainedHandles == 0 ||
            limits.MaxFutureAdditionalRetainedHandles > MaxRetainedHandles ||
            limits.MaxFutureMetadataTextBytes == 0 ||
            limits.MaxFutureMetadataTextBytes > MaxMetadataText ||
            limits.MaxPostStageScopeScanBytes == 0 ||
            limits.MaxPostStageScopeScanBytes > MaxOperationScanBytes ||
            limits.MaxPreInstallScopeScanBytes == 0 ||
            limits.MaxPreInstallScopeScanBytes > MaxOperationScanBytes)
            return reject(GuardedFileCreationLimitsIssue::InvalidLimitValue);

        if (limits.MaxAggregateScanBytes < result.Required.FullScopeScanBytes)
            return reject(GuardedFileCreationLimitsIssue::AggregateScanLimitTooSmall);

        if (limits.MaxAggregateDirectoryEntries < result.Required.DirectoryEntries)
            return reject(GuardedFileCreationLimitsIssue::DirectoryEntriesLimitTooSmall);
        if (limits.MaxAggregateDirectoryRecordBytes < result.Required.DirectoryRecordBytes)
            return reject(GuardedFileCreationLimitsIssue::DirectoryRecordBytesLimitTooSmall);
        if (limits.MaxAggregateDirectoryQueryCalls < result.Required.DirectoryQueryCalls)
            return reject(GuardedFileCreationLimitsIssue::DirectoryQueryCallsLimitTooSmall);
        if (limits.MaxAggregateDirectoryQueryBufferBytes <
            result.Required.DirectoryQueryBufferBytes)
            return reject(GuardedFileCreationLimitsIssue::DirectoryBufferLimitTooSmall);
        if (limits.MaxAggregateDiagnostics < result.Required.BindingDiagnostics)
            return reject(GuardedFileCreationLimitsIssue::DiagnosticsLimitTooSmall);
        if (limits.MaxAggregateDiagnosticPathBytes < result.Required.DiagnosticPathBytes)
            return reject(GuardedFileCreationLimitsIssue::DiagnosticPathLimitTooSmall);
        if (limits.MaxAggregateIdentityTextBytes < result.Required.IdentityTextBytes)
            return reject(GuardedFileCreationLimitsIssue::IdentityTextLimitTooSmall);
        if (limits.MaxAggregateStreamMetadataQueryCalls <
                result.Required.StreamMetadataQueryCalls ||
            limits.MaxAggregateStreamMetadataBufferBytes <
                result.Required.StreamMetadataBufferBytes)
            return reject(GuardedFileCreationLimitsIssue::StreamMetadataLimitTooSmall);
        if (limits.MaxAggregateNativeNameProbes < result.Required.NativeNameProbes)
            return reject(GuardedFileCreationLimitsIssue::NativeNameProbesLimitTooSmall);
        if (limits.MaxPostStageScopeScanBytes < reviewedScan.MaxAggregateBytes ||
            limits.MaxPreInstallScopeScanBytes < reviewedScan.MaxAggregateBytes)
            return reject(GuardedFileCreationLimitsIssue::LaterScanLimitTooSmall);

        return result;
    }

    struct GuardedFileCreationParentView final
    {
        std::string_view RelativePath;
        std::string_view PhysicalId;
    };

    struct GuardedFileCreationArtifactLocatorsView final
    {
        std::string_view JournalDirectoryRelativePath;
        std::string_view IntentRecordRelativePath;
        std::string_view StageRecordRelativePath;
        std::string_view IntentTemporaryRelativePath;
        std::string_view StageRecordTemporaryRelativePath;
        std::string_view TargetStageRelativePath;
    };

    struct GuardedFileCreationRecordReviewView final
    {
        // P1 is available only after its checked encoding exists. P2 remains
        // unavailable until the actual exclusive stage identity is known.
        bool Available = false;
        std::span<const std::byte> ExactEncodedBytes;
        std::optional<Domain::Types::Hash> PayloadIntegrityBlake3;
        std::optional<Domain::Types::Hash> FullEncodedBlake3;
    };

    struct GuardedFileCreationStageReviewView final
    {
        bool Available = false;
        std::string_view PhysicalId;
        std::string_view RelativePath;
        std::uint64_t ExactSizeBytes = 0;
        std::optional<Domain::Types::Hash> ExactBlake3;
    };

    // Every string/span/pointer in this view is borrowed and valid only until
    // the synchronous approval callback returns. Callback code must copy any
    // material it needs afterward. Missing optional values or Available=false
    // mean the fact does not exist yet; empty data is never a sentinel. The
    // view carries the complete applied desired/scan/preview/intent/codec
    // policies and operation limits, but no native handles or reusable token.
    struct GuardedFileCreationApprovalView final
    {
        GuardedFileCreationApprovalPhase Phase = GuardedFileCreationApprovalPhase::Batch;
        std::uint64_t OperationId = 0; // zero is a valid caller-selected value
        ExactFileCreationOperationKind OperationKind =
            ExactFileCreationOperationKind::CreateRegularFile;
        ExactFileCreationPreimageState RequiredPreimage =
            ExactFileCreationPreimageState::Absent;
        ExactFileCreationObservedDestination ReviewedDestination =
            ExactFileCreationObservedDestination::NotObservedInSnapshot;
        bool ExclusiveNoReplaceInstall = true;

        std::uint32_t DesiredManifestVersion = 0;
        bool ExplicitLogicalRoot = false;
        std::string_view DesiredPolicyVersion;
        Application::Manifest::DesiredManifestValidationPolicy DesiredPolicy;
        std::string_view WorkspaceIdentity;
        std::string_view RootVersion;
        std::string_view CanonicalWorkspacePath;
        std::string_view RootPhysicalId;
        std::string_view MetadataDirectoryPhysicalId;
        std::string_view JournalDirectoryCanonicalPath;
        std::string_view JournalDirectoryPhysicalId;
        std::string_view SelectedRelativePath;
        std::string_view DesiredLogicalId;
        std::span<const std::byte> ExactDesiredBytes;
        std::uint64_t DesiredSizeBytes = 0;
        std::optional<Domain::Types::Hash> DesiredBlake3;

        std::optional<Domain::Types::Hash> RawManifestHash;
        std::optional<Domain::Types::Hash> C2SemanticFingerprint;
        std::string_view C2FingerprintVersion;
        std::string_view ScanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
        ExactFileCreationIntentLimits IntentLimits;
        CreationRecoveryLimits CodecLimits;
        std::optional<Domain::Types::Hash> E2IntentIdentity;
        std::string_view ProtocolVersion;
        std::span<const GuardedFileCreationParentView> OrderedParents;
        GuardedFileCreationArtifactLocatorsView Locators;
        ExactFileCreationDeferredScope DeferredScope;

        GuardedFileCreationRecordReviewView IntentRecord;
        GuardedFileCreationStageReviewView TargetStage;
        GuardedFileCreationRecordReviewView StageBoundRecord;
        GuardedFileCreationOperationLimits AppliedLimits;
        const GuardedFileCreationResourcePlan* ResourcePlan = nullptr;
    };

    using GuardedFileCreationApprovalCallback = bool (*)(
        const GuardedFileCreationApprovalView&, void* context);

    // All six callbacks are mandatory and are snapshotted before native work.
    // They run synchronously in phase order. Callbacks may deny or throw; no
    // default callback grants approval. Context is borrowed and must remain
    // valid for the call. Concurrent mutation of request inputs/context is a
    // caller data race; same-workspace reentrancy is rejected by E7B.
    struct GuardedFileCreationApprovals final
    {
        GuardedFileCreationApprovalCallback Batch = nullptr;
        GuardedFileCreationApprovalCallback SelectedFile = nullptr;
        GuardedFileCreationApprovalCallback Protocol = nullptr;
        GuardedFileCreationApprovalCallback IntentRecordPublication = nullptr;
        GuardedFileCreationApprovalCallback StageBoundRecordPublication = nullptr;
        GuardedFileCreationApprovalCallback DestinationInstallation = nullptr;
        void* Context = nullptr;

        [[nodiscard]] constexpr bool AllRequiredCallbacksPresent() const noexcept
        {
            return Batch != nullptr && SelectedFile != nullptr && Protocol != nullptr &&
                IntentRecordPublication != nullptr &&
                StageBoundRecordPublication != nullptr &&
                DestinationInstallation != nullptr;
        }
    };

    struct GuardedFileCreationRequest final
    {
        // Desired, Reviewed, root, selected path, limits, callbacks and the
        // callback context are borrowed for the synchronous call. Callers
        // must not mutate them concurrently or reenter this operation for the
        // same workspace. E7B snapshots scalar/path/callback inputs before
        // callbacks and revalidates desired/reviewed evidence at each gate.
        const Application::Manifest::DesiredManifestValidationResult& Desired;
        const Reconciliation::ReconciliationPreview& Reviewed;
        const std::filesystem::path& WorkspaceRoot;
        std::string_view SelectedRelativePath;
        std::uint64_t OperationId;
        const GuardedFileCreationOperationLimits& Limits;
        const GuardedFileCreationApprovals& Approvals;
    };

    struct GuardedFileCreationJournalProgress final
    {
        bool TemporaryCreated = false;
        bool WriteStarted = false;
        bool Flushed = false;
        bool TemporaryBytesVerified = false;
        bool RenameAttempted = false;
        bool RenameSucceeded = false;
        bool PublishedBytesVerified = false;
        bool Pinned = false;
        bool FinalVerificationAttempted = false;
        bool FinalVerificationSucceeded = false;
        bool TemporaryResidualPossible = false;
        bool PublicationUncertain = false;
    };

    struct GuardedFileCreationStageProgress final
    {
        bool CreateAttempted = false;
        bool Created = false;
        bool WriteStarted = false;
        bool Flushed = false;
        bool InitialBytesVerified = false;
        bool Pinned = false;
        bool FinalVerificationAttempted = false;
        bool FinalVerificationSucceeded = false;
        bool OwnedStageAtStageNamePossible = false;
    };

    struct GuardedFileCreationInstallProgress final
    {
        bool Attempted = false;
        bool RenameSucceeded = false;
        // Confirmed event at the native no-replace rename boundary. This is
        // historical fact even if later verification fails.
        bool DestinationBytesVerified = false;
        // Independent exact-content read after the final test boundary.
        bool DestinationFinalContentVerified = false;
        bool FinalVerificationAttempted = false;
        bool FinalVerificationSucceeded = false;
        // Means an effect may have occurred without a confirming native
        // success fact; it does not mean that a confirmed rename is absent.
        bool MutationPossible = false;
        bool OutcomeUncertain = false;
    };

    struct GuardedFileCreationScanActualMetrics final
    {
        std::uint64_t FullScopeScanBytes = 0;
    };

    struct GuardedFileCreationTransferActualMetrics final
    {
        std::uint64_t JournalBytesRead = 0;
        std::uint64_t JournalBytesWritten = 0;
        std::uint64_t TargetBytesRead = 0;
        std::uint64_t TargetBytesWritten = 0;
    };

    struct GuardedFileCreationCodecActualMetrics final
    {
        std::uint64_t CodecInputSpanBytes = 0;
    };

    struct GuardedFileCreationDirectoryActualMetrics final
    {
        std::size_t EntriesParsed = 0;
        std::size_t RecordBytesParsed = 0;
        std::size_t QueryCalls = 0;
        std::size_t QueryBufferBytesProvided = 0;
        std::size_t NativeNameProbes = 0;
    };

    struct GuardedFileCreationStreamActualMetrics final
    {
        std::size_t QueryCalls = 0;
        std::size_t ParsedBytes = 0;
    };

    struct GuardedFileCreationMetadataActualMetrics final
    {
        // Retained text bytes only, not allocator/container overhead.
        std::size_t TextBytesRetained = 0;
    };

    struct GuardedFileCreationObservedMetrics final
    {
        // Optional groups distinguish unavailable from a measured zero, and
        // prevent one coarse flag from implying every counter was collected.
        // Buffer capacities are provided/parsed metrics, not OS transfer bytes.
        std::optional<GuardedFileCreationScanActualMetrics> Scan;
        std::optional<GuardedFileCreationTransferActualMetrics> Transfers;
        std::optional<GuardedFileCreationCodecActualMetrics> Codec;
        std::optional<GuardedFileCreationDirectoryActualMetrics> Directory;
        std::optional<GuardedFileCreationStreamActualMetrics> StreamMetadata;
        std::optional<GuardedFileCreationMetadataActualMetrics> MetadataText;

        [[nodiscard]] bool HasAllGroups() const noexcept
        {
            return Scan.has_value() && Transfers.has_value() && Codec.has_value() &&
                Directory.has_value() && StreamMetadata.has_value() && MetadataText.has_value();
        }

        // These are the groups the current E5 implementation measures across
        // the complete operation. Codec-span work and retained metadata text
        // are not fully metered by every phase and therefore remain absent.
        [[nodiscard]] bool HasOperationCoreGroups() const noexcept
        {
            return Scan.has_value() && Transfers.has_value() && Directory.has_value() &&
                StreamMetadata.has_value();
        }
    };

    struct GuardedFileCreationPhaseMetrics final
    {
        GuardedFileCreationObservedMetrics Actual;
        GuardedFileCreationPhaseBudget Reserved;
    };

    struct GuardedFileCreationResultLocatorSet final
    {
        bool Available = false;
        // Workspace-relative exact strings only. Never silently truncate;
        // unavailable locators remain unavailable rather than partial.
        std::string SelectedRelativePath;
        std::string IntentRecordRelativePath;
        std::string StageRecordRelativePath;
        std::string IntentTemporaryRelativePath;
        std::string StageRecordTemporaryRelativePath;
        std::string TargetStageRelativePath;
    };

    struct GuardedFileCreationDiagnostic final
    {
        GuardedFileCreationReason Reason = GuardedFileCreationReason::None;
        GuardedFileCreationFailurePhase Phase = GuardedFileCreationFailurePhase::None;
        // Bounded safe relative locator. Diagnostic text is an enum, not
        // unbounded native/OS detail or a copied absolute path.
        std::string RelativePath;
    };

    struct GuardedFileCreationResult final
    {
        static constexpr std::size_t MaxDiagnostics = 8;

        GuardedFileCreationStatus Status = GuardedFileCreationStatus::Blocked;
        GuardedFileCreationReason Reason = GuardedFileCreationReason::InvalidInput;
        GuardedFileCreationFailurePhase FailurePhase =
            GuardedFileCreationFailurePhase::InputPreflight;
        std::uint64_t OperationId = 0;
        GuardedFileCreationResultLocatorSet Locators;
        // Provenance hashes are returned only when observed. Physical IDs and
        // absolute root paths remain in the synchronous approval view only.
        // RawManifestHash and C2SemanticFingerprint identify the original
        // caller-supplied Ready evidence; they do not authenticate that input.
        std::optional<Domain::Types::Hash> RawManifestHash;
        std::optional<Domain::Types::Hash> C2SemanticFingerprint;
        std::optional<Domain::Types::Hash> E2IntentIdentity;
        std::optional<Domain::Types::Hash> IntentPayloadIntegrityBlake3;
        std::optional<Domain::Types::Hash> IntentFullEncodedBlake3;
        std::optional<Domain::Types::Hash> StageBoundPayloadIntegrityBlake3;
        std::optional<Domain::Types::Hash> StageBoundFullEncodedBlake3;
        std::optional<ExactFileCreationDeferredScope> DeferredScope;

        std::array<std::uint8_t, 6> ApprovalInvocations{};
        std::optional<GuardedFileCreationApprovalPhase> DeniedAtPhase;
        GuardedFileCreationJournalProgress IntentRecord;
        GuardedFileCreationStageProgress TargetStage;
        GuardedFileCreationJournalProgress StageBoundRecord;
        GuardedFileCreationInstallProgress Installation;
        GuardedFileCreationStageNameObservation FormerStageNameAtFinal =
            GuardedFileCreationStageNameObservation::NotAttempted;
        bool PostStageScopeScanAttempted = false;
        bool PostStageScopeScanMatched = false;
        bool PreInstallScopeScanAttempted = false;
        bool PreInstallScopeScanMatched = false;
        // Final alias-aware names and root/directory/parent-chain checks;
        // these are separate from scan-interval matches and byte readbacks.
        bool FinalNamesAndChainsVerificationAttempted = false;
        bool FinalNamesAndChainsVerificationSucceeded = false;
        // P1/P2 records are expected retained recovery artifacts after
        // success. This flag covers only a possible temporary journal file.
        bool JournalTemporaryResidualArtifactPossible = false;
        bool OutcomeUncertain = false;
        bool NativeHandlesReleased = false;

        GuardedFileCreationResourcePlan ResourcePlan;
        std::array<GuardedFileCreationPhaseMetrics,
            static_cast<std::size_t>(GuardedFileCreationWorkPhase::Count)> PhaseMetrics{};
        GuardedFileCreationObservedMetrics OperationActualTotals;
        std::size_t DiagnosticsOmitted = 0;
        std::array<GuardedFileCreationDiagnostic, MaxDiagnostics> Diagnostics{};
        std::size_t DiagnosticCount = 0;

        // This checks internal report consistency only. The public mutable
        // value is not authenticated evidence, execution authority, or a
        // reusable approval token.
        [[nodiscard]] bool IsSuccessfulReport() const noexcept
        {
            if (Status != GuardedFileCreationStatus::Completed ||
                Reason != GuardedFileCreationReason::None ||
                FailurePhase != GuardedFileCreationFailurePhase::None ||
                DeniedAtPhase || OutcomeUncertain || !Locators.Available ||
                Locators.SelectedRelativePath.empty() ||
                Locators.IntentRecordRelativePath.empty() ||
                Locators.StageRecordRelativePath.empty() ||
                Locators.IntentTemporaryRelativePath.empty() ||
                Locators.StageRecordTemporaryRelativePath.empty() ||
                Locators.TargetStageRelativePath.empty() ||
                !IntentRecord.RenameSucceeded ||
                !IntentRecord.TemporaryBytesVerified ||
                !IntentRecord.PublishedBytesVerified || !IntentRecord.Pinned ||
                IntentRecord.PublicationUncertain ||
                !IntentRecord.FinalVerificationAttempted ||
                !IntentRecord.FinalVerificationSucceeded ||
                !TargetStage.Created || !TargetStage.Flushed ||
                !TargetStage.InitialBytesVerified || !TargetStage.Pinned ||
                !TargetStage.FinalVerificationAttempted ||
                !TargetStage.FinalVerificationSucceeded ||
                TargetStage.OwnedStageAtStageNamePossible ||
                !StageBoundRecord.RenameSucceeded ||
                !StageBoundRecord.TemporaryBytesVerified ||
                !StageBoundRecord.PublishedBytesVerified || !StageBoundRecord.Pinned ||
                StageBoundRecord.PublicationUncertain ||
                !StageBoundRecord.FinalVerificationAttempted ||
                !StageBoundRecord.FinalVerificationSucceeded ||
                !Installation.Attempted || !Installation.RenameSucceeded ||
                Installation.MutationPossible || Installation.OutcomeUncertain ||
                !Installation.DestinationBytesVerified ||
                !Installation.DestinationFinalContentVerified ||
                !Installation.FinalVerificationAttempted ||
                !Installation.FinalVerificationSucceeded ||
                !PostStageScopeScanAttempted || !PostStageScopeScanMatched ||
                !PreInstallScopeScanAttempted || !PreInstallScopeScanMatched ||
                !FinalNamesAndChainsVerificationAttempted ||
                !FinalNamesAndChainsVerificationSucceeded ||
                FormerStageNameAtFinal !=
                    GuardedFileCreationStageNameObservation::VerifiedAbsent ||
                IntentRecord.TemporaryResidualPossible ||
                StageBoundRecord.TemporaryResidualPossible ||
                JournalTemporaryResidualArtifactPossible || !NativeHandlesReleased ||
                !RawManifestHash || !C2SemanticFingerprint || !E2IntentIdentity ||
                !IntentPayloadIntegrityBlake3 ||
                !IntentFullEncodedBlake3 || !StageBoundPayloadIntegrityBlake3 ||
                !StageBoundFullEncodedBlake3 || !DeferredScope || !ResourcePlan.Available ||
                ResourcePlan.LaterPhasesProvisional ||
                ResourcePlan.ResultMetadataBytesCap == 0 ||
                !ResourcePlan.OperationTotal.Available ||
                !ResourcePlan.OperationTotal.NativeNameProbes ||
                ResourcePlan.BaseConcurrentHandlesReserved == 0 ||
                !OperationActualTotals.HasOperationCoreGroups() ||
                DiagnosticCount != 0 || DiagnosticsOmitted != 0)
                return false;
            if (RawManifestHash->IsEmpty() || C2SemanticFingerprint->IsEmpty() ||
                E2IntentIdentity->IsEmpty() || IntentPayloadIntegrityBlake3->IsEmpty() ||
                IntentFullEncodedBlake3->IsEmpty() ||
                StageBoundPayloadIntegrityBlake3->IsEmpty() ||
                StageBoundFullEncodedBlake3->IsEmpty())
                return false;

            const auto journalProgressIsConsistent = [](const auto& journal) noexcept
            {
                if ((journal.WriteStarted && !journal.TemporaryCreated) ||
                    (journal.Flushed && !journal.WriteStarted) ||
                    (journal.TemporaryBytesVerified &&
                        (!journal.TemporaryCreated || !journal.WriteStarted || !journal.Flushed)) ||
                    (journal.RenameAttempted && !journal.TemporaryBytesVerified) ||
                    (journal.RenameSucceeded && !journal.RenameAttempted) ||
                    (journal.PublishedBytesVerified && !journal.RenameSucceeded) ||
                    (journal.Pinned && !journal.PublishedBytesVerified) ||
                    (journal.FinalVerificationAttempted && !journal.Pinned) ||
                    (journal.FinalVerificationSucceeded && !journal.FinalVerificationAttempted))
                    return false;
                return true;
            };
            const auto stageProgressIsConsistent = [](const auto& stage) noexcept
            {
                return !(stage.Created && !stage.CreateAttempted) &&
                    !(stage.WriteStarted && !stage.Created) &&
                    !(stage.Flushed && !stage.WriteStarted) &&
                    !(stage.InitialBytesVerified && !stage.Flushed) &&
                    !(stage.Pinned && !stage.InitialBytesVerified) &&
                    !(stage.FinalVerificationAttempted && !stage.Pinned) &&
                    !(stage.FinalVerificationSucceeded && !stage.FinalVerificationAttempted);
            };
            const auto installProgressIsConsistent = [](const auto& install) noexcept
            {
                return !(install.RenameSucceeded && !install.Attempted) &&
                    !(install.DestinationBytesVerified && !install.RenameSucceeded) &&
                    !(install.DestinationFinalContentVerified &&
                        (!install.DestinationBytesVerified || !install.FinalVerificationAttempted)) &&
                    !(install.FinalVerificationAttempted && !install.RenameSucceeded) &&
                    !(install.FinalVerificationSucceeded &&
                        (!install.FinalVerificationAttempted ||
                            !install.DestinationFinalContentVerified));
            };
            if (!journalProgressIsConsistent(IntentRecord) ||
                !journalProgressIsConsistent(StageBoundRecord) ||
                !stageProgressIsConsistent(TargetStage) ||
                !installProgressIsConsistent(Installation))
                return false;

            const auto metricsFit = [](const GuardedFileCreationObservedMetrics& actual,
                const GuardedFileCreationPhaseBudget& reserved) noexcept
            {
                if (actual.Scan &&
                    actual.Scan->FullScopeScanBytes > reserved.FullScopeScanBytes)
                    return false;
                if (actual.Transfers &&
                    (actual.Transfers->JournalBytesRead > reserved.JournalTransferBytes ||
                        actual.Transfers->JournalBytesWritten > reserved.JournalTransferBytes ||
                        actual.Transfers->TargetBytesRead > reserved.TargetTransferBytes ||
                        actual.Transfers->TargetBytesWritten > reserved.TargetTransferBytes))
                    return false;
                if (actual.Codec &&
                    actual.Codec->CodecInputSpanBytes > reserved.CodecInputSpanBytes)
                    return false;
                if (actual.Directory &&
                    (actual.Directory->EntriesParsed > reserved.DirectoryEntries ||
                        actual.Directory->RecordBytesParsed > reserved.DirectoryRecordBytes ||
                        actual.Directory->QueryCalls > reserved.DirectoryQueryCalls ||
                        actual.Directory->QueryBufferBytesProvided >
                            reserved.DirectoryQueryBufferBytes ||
                        (reserved.NativeNameProbes && actual.Directory->NativeNameProbes >
                            *reserved.NativeNameProbes)))
                    return false;
                if (actual.StreamMetadata &&
                    (actual.StreamMetadata->QueryCalls > reserved.StreamMetadataQueryCalls ||
                        actual.StreamMetadata->ParsedBytes >
                            reserved.StreamMetadataBufferBytes))
                    return false;
                if (actual.MetadataText &&
                    actual.MetadataText->TextBytesRetained > reserved.MetadataTextBytes)
                    return false;
                return true;
            };
            if (!metricsFit(OperationActualTotals, ResourcePlan.OperationTotal)) return false;
            const auto hasAnyMetrics = [](const GuardedFileCreationObservedMetrics& actual) noexcept
            {
                return actual.Scan || actual.Transfers || actual.Codec || actual.Directory ||
                    actual.StreamMetadata || actual.MetadataText;
            };
            for (const auto& phase : PhaseMetrics)
            {
                if (hasAnyMetrics(phase.Actual) && !phase.Reserved.Available) return false;
                if (phase.Reserved.Available && !metricsFit(phase.Actual, phase.Reserved))
                    return false;
            }

            for (const auto invocationCount : ApprovalInvocations)
                if (invocationCount != 1) return false;

            return true;
        }
    };
}
