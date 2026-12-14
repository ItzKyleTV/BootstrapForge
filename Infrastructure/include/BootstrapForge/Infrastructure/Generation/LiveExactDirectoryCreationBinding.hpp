#pragma once

#include <BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationPlanPreparation.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Application::Manifest
{
    class DesiredManifestValidationResult;
}

namespace BootstrapForge::Infrastructure::Generation
{
    namespace Detail
    {
        class LiveExactDirectoryCreationBindingImplementation;
        class LiveExactDirectoryCreationBindingTestAccess;
    }

    enum class LiveExactDirectoryCreationStatus
    {
        Ready,
        NotRequired,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    enum class LiveExactDirectoryCreationReason
    {
        None,
        InvalidLimits,
        UnsupportedPlatform,
        UnsafeWorkspaceRoot,
        DesiredEvidenceNotReady,
        ReviewedPreviewNotReady,
        ReviewedPlanNotReady,
        CallerEvidenceChanged,
        RawManifestChanged,
        SemanticPreviewChanged,
        RootIdentityChanged,
        PolicyChanged,
        PreviewBlocked,
        PreviewIncomplete,
        PreviewUnsupported,
        ScanBlocked,
        ScanIncomplete,
        ParentIdentityChanged,
        ParentMissing,
        ParentAlias,
        NameOccupied,
        DirectoryAliasCollision,
        DirectoryListingChanged,
        DirectoryEnumerationFailed,
        DirectoryEnumerationLimitExceeded,
        NativeAbsenceProbeUnverifiable,
        AllocationFailure,
        UnexpectedFailure
    };

    enum class LiveExactDirectoryCreationEntryObservation
    {
        NotAttempted,
        ExistingDirectoryMatched,
        FirstReachableNameAbsentAtFinalProbe,
        PresentOrAliasCollision,
        DependentOnUnobservedParent
    };

    struct LiveExactDirectoryCreationBindingLimits final
    {
        ExactDirectoryCreationPlanLimits Plan;
        // Ceiling for this call's one fresh scan. Reviewed C2 is caller evidence,
        // not scan IO performed here. The applied scanner policy is never lowered.
        std::uint64_t MaxAggregateScanBytes = 256ull * 1024 * 1024;
        std::size_t MaxDirectoryEntriesPerPass = 16'384;
        std::size_t MaxDirectoryRecordBytesPerPass = 64u * 1024u * 1024u;
        std::size_t MaxDirectoryQueryCallsPerPass = 1'024;
        std::size_t MaxDirectoryListingPasses = 2;
        std::size_t MaxNativeNameProbes = 2;
        std::size_t MaxAggregateDirectoryEntries = 32'768;
        std::size_t MaxAggregateDirectoryRecordBytes = 128u * 1024u * 1024u;
        std::size_t MaxAggregateDirectoryQueryCalls = 2'048;
        std::size_t MaxAggregateDirectoryQueryBufferBytes = 128u * 1024u * 1024u;
        std::size_t MaxRetainedDirectoryHandles = 16'384;
        std::size_t MaxConcurrentNativeHandles = 131'072;
        std::size_t MaxIdentityTextBytes = 256u * 1024u;
        std::size_t MaxDiagnostics = 32;
        std::size_t MaxDiagnosticPathBytes = 4'096;
    };

    struct LiveExactDirectoryCreationIdentity final
    {
        ExactDirectoryCreationPlanBinding Binding;
        // Empty only for a verified F1a NotRequired no-op, which has no plan
        // identity and does not claim native existence or absence.
        std::optional<Domain::Types::Hash> PlanIdentity;

        [[nodiscard]] bool IsComplete() const noexcept
        {
            return Binding.DesiredManifestVersion == 1 &&
                !Binding.RawManifestHash.IsEmpty() &&
                !Binding.C2SemanticFingerprint.IsEmpty() &&
                Binding.ReviewedRoot.Version == "bf-win-root-v1" &&
                !Binding.ReviewedRoot.CanonicalPath.empty() &&
                !Binding.ReviewedRoot.PhysicalId.empty() &&
                !Binding.C2FingerprintVersion.empty() && !Binding.ScanPolicyVersion.empty() &&
                (PlanIdentity.has_value() ? !PlanIdentity->IsEmpty() : true);
        }
    };

    struct LiveExactDirectoryCreationMetrics final
    {
        Filesystem::PhysicalSnapshotMetrics PhysicalScan;
        Reconciliation::ReconciliationPreviewMetrics RebuiltPreview;
        ExactDirectoryCreationPlanMetrics ReviewedPlan;
        ExactDirectoryCreationPlanMetrics FreshPlan;
        std::size_t ExistingParentDirectoriesPinned = 0;
        std::size_t DirectoryEnumerationPasses = 0;
        std::size_t DirectoryEntriesEnumerated = 0;
        // Parsed native record spans, not OS-reported transfer bytes.
        std::size_t DirectoryRecordBytesParsed = 0;
        std::size_t DirectoryQueryCalls = 0;
        // GetFileInformationByHandleEx has no returned-byte field. These are
        // query-buffer capacities cleared/provided, not OS transfer telemetry.
        std::size_t DirectoryQueryBufferBytesCleared = 0;
        std::size_t DirectoryQueryBufferBytesProvided = 0;
        std::size_t NativeNameProbes = 0;
        std::uint64_t ScanBytesReserved = 0;
        std::size_t DirectoryEntriesReserved = 0;
        std::size_t DirectoryRecordBytesReserved = 0;
        std::size_t DirectoryQueryCallsReserved = 0;
        std::size_t DirectoryQueryBufferBytesReserved = 0;
        std::size_t DirectoryListingPassesReserved = 0;
        std::size_t NativeNameProbesReserved = 0;
        // Source-derived peak/retained bounds; not runtime handle counts.
        std::size_t PeakNativeHandlesReserved = 0;
        std::size_t RetainedDirectoryHandlesReserved = 0;
        std::size_t IdentityTextBytesReserved = 0;
        // Exact bytes in public ReviewedIdentity/ObservedIdentity binding text;
        // excludes plan text and allocator overhead.
        std::size_t IdentityTextBytesRetained = 0;
        std::size_t DiagnosticsOmitted = 0;
        std::size_t DiagnosticPathsOmitted = 0;
        bool NativeIoPerformed = false;
        // Set immediately before attempting the root path open; distinct from
        // NativeBindingPerformed, which means the open matched exact identity.
        bool NativeRootOpenAttempted = false;
    };

    struct LiveExactDirectoryCreationDiagnostic final
    {
        LiveExactDirectoryCreationReason Reason =
            LiveExactDirectoryCreationReason::UnexpectedFailure;
        std::string RelativePath;
    };

    // Read-only, interval-bound observation. Ready proves the fresh C2 scope
    // matched F1a and the first reachable absent directory name was observed
    // absent at the final native probe. Descendants below it are not probed.
    // Handles are released before return; the result is not execution
    // authority and makes no freshness claim after return.
    class LiveExactDirectoryCreationBindingResult final
    {
    public:
        LiveExactDirectoryCreationBindingResult(
            const LiveExactDirectoryCreationBindingResult&) = delete;
        LiveExactDirectoryCreationBindingResult& operator=(
            const LiveExactDirectoryCreationBindingResult&) = delete;
        LiveExactDirectoryCreationBindingResult(
            LiveExactDirectoryCreationBindingResult&& other) noexcept;
        LiveExactDirectoryCreationBindingResult& operator=(
            LiveExactDirectoryCreationBindingResult&& other) noexcept;

        [[nodiscard]] LiveExactDirectoryCreationStatus Status() const noexcept { return m_status; }
        [[nodiscard]] LiveExactDirectoryCreationReason Reason() const noexcept { return m_reason; }
        [[nodiscard]] bool Succeeded() const noexcept;
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool NativeHandlesReleased() const noexcept { return true; }
        [[nodiscard]] bool NativeIoPerformed() const noexcept { return m_metrics.NativeIoPerformed; }
        // True only after the root handle's exact path and physical identity match.
        [[nodiscard]] bool NativeBindingPerformed() const noexcept { return m_nativeBindingPerformed; }
        [[nodiscard]] bool AbsenceRemainsFreshAfterReturn() const noexcept { return false; }
        [[nodiscard]] bool FreshPlanMatched() const noexcept { return m_freshPlanMatched; }
        // True when reviewed and fresh-scan root identities matched. This is
        // independent of NativeRootOpenAttempted/NativeBindingPerformed.
        [[nodiscard]] bool RootIdentityMatched() const noexcept { return m_rootIdentityMatched; }
        [[nodiscard]] bool ExistingParentChainVerified() const noexcept
        { return m_existingParentChainVerified; }
        [[nodiscard]] bool FirstReachableNameAbsentAtFinalProbe() const noexcept
        { return m_firstReachableNameAbsentAtFinalProbe; }
        [[nodiscard]] std::optional<std::size_t> FirstReachableEntryIndex() const noexcept
        { return m_firstReachableEntryIndex; }
        [[nodiscard]] std::string_view FirstReachableAbsentPath() const noexcept;
        [[nodiscard]] const std::optional<PreparedExactDirectoryCreationPlan>& Plan() const noexcept
        { return m_plan; }
        [[nodiscard]] const std::optional<ExactDirectoryCreationNoOp>& NoOp() const noexcept
        { return m_noOp; }
        [[nodiscard]] const std::optional<LiveExactDirectoryCreationIdentity>& ReviewedIdentity() const noexcept
        { return m_reviewedIdentity; }
        // Populated only after the fresh typed C2/F1a evidence matches. It is
        // not itself proof that the later native root open matched.
        [[nodiscard]] const std::optional<LiveExactDirectoryCreationIdentity>& ObservedIdentity() const noexcept
        { return m_observedIdentity; }
        [[nodiscard]] const std::vector<LiveExactDirectoryCreationEntryObservation>&
            EntryObservations() const noexcept { return m_entryObservations; }
        [[nodiscard]] const LiveExactDirectoryCreationBindingLimits& Limits() const noexcept
        { return m_limits; }
        [[nodiscard]] const LiveExactDirectoryCreationMetrics& Metrics() const noexcept
        { return m_metrics; }
        [[nodiscard]] const std::vector<LiveExactDirectoryCreationDiagnostic>& Diagnostics() const noexcept
        { return m_diagnostics; }

    private:
        friend class Detail::LiveExactDirectoryCreationBindingImplementation;
        friend class Detail::LiveExactDirectoryCreationBindingTestAccess;
        LiveExactDirectoryCreationBindingResult() = default;
        void Invalidate() noexcept;

        LiveExactDirectoryCreationStatus m_status = LiveExactDirectoryCreationStatus::Blocked;
        LiveExactDirectoryCreationReason m_reason = LiveExactDirectoryCreationReason::None;
        bool m_nativeBindingPerformed = false;
        bool m_freshPlanMatched = false;
        bool m_rootIdentityMatched = false;
        bool m_existingParentChainVerified = false;
        bool m_firstReachableNameAbsentAtFinalProbe = false;
        std::optional<std::size_t> m_firstReachableEntryIndex;
        std::optional<PreparedExactDirectoryCreationPlan> m_plan;
        std::optional<ExactDirectoryCreationNoOp> m_noOp;
        std::optional<LiveExactDirectoryCreationIdentity> m_reviewedIdentity;
        std::optional<LiveExactDirectoryCreationIdentity> m_observedIdentity;
        std::vector<LiveExactDirectoryCreationEntryObservation> m_entryObservations;
        LiveExactDirectoryCreationBindingLimits m_limits;
        LiveExactDirectoryCreationMetrics m_metrics;
        std::vector<LiveExactDirectoryCreationDiagnostic> m_diagnostics;
    };

    class LiveExactDirectoryCreationBindingPreparer final
    {
    public:
        [[nodiscard]] static bool LimitsAreValid(
            const LiveExactDirectoryCreationBindingLimits& limits) noexcept;

        [[nodiscard]] LiveExactDirectoryCreationBindingResult PrepareSelectedDirectory(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            const LiveExactDirectoryCreationBindingLimits& limits = {}) const;

    private:
        friend class Detail::LiveExactDirectoryCreationBindingTestAccess;
    };
}
