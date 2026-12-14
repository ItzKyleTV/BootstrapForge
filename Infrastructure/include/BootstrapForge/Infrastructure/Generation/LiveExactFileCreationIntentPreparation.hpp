#pragma once

#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    namespace Detail
    {
        class LiveExactFileCreationIntentImplementation;
        class LiveExactFileCreationIntentTestAccess;
        struct ExactFileCreationBindingSession;
    }

    enum class LiveExactFileCreationStatus
    {
        Ready,
        Changed,
        Blocked,
        Incomplete,
        Unsupported,
        Unverifiable
    };

    enum class LiveExactFileCreationReason
    {
        None,
        InvalidLimits,
        UnsupportedPlatform,
        UnsafeWorkspaceRoot,
        DesiredEvidenceNotReady,
        ReviewedPreviewNotReady,
        IntentNotReady,
        RawManifestChanged,
        RootIdentityChanged,
        ScanBlocked,
        ScanIncomplete,
        SemanticPreviewChanged,
        PolicyChanged,
        ParentMissing,
        ParentIdentityChanged,
        ParentAlias,
        DestinationPresent,
        DestinationAliasCollision,
        ParentDirectoryListingChanged,
        DirectoryEnumerationFailed,
        DirectoryEnumerationLimitExceeded,
        AbsenceProbeUnverifiable,
        AllocationFailure,
        UnexpectedFailure
    };

    struct LiveExactFileCreationLimits final
    {
        ExactFileCreationIntentLimits Intent;
        // The reviewed scan limits are never silently lowered. The reviewed
        // aggregate read cap must fit within this caller operation cap.
        std::uint64_t MaxAggregateScanBytes = 256ull * 1024 * 1024;
        std::size_t MaxDirectoryEntriesPerPass = 16'384;
        std::size_t MaxDirectoryBytesPerPass = 64u * 1024u * 1024u;
        // A Win32 directory query receives a fixed 64 KiB scratch buffer.
        // This cap bounds query calls and therefore the maximum buffer bytes
        // cleared/provided to the OS for each listing pass.
        std::size_t MaxDirectoryQueryCallsPerPass = 1'024;
        std::size_t MaxRetainedDirectoryHandles = 16'384;
        std::size_t MaxConcurrentNativeHandles = 65'536;
        // Covers copied root-identity text in both evidence views.
        std::size_t MaxIdentityTextBytes = 256u * 1024u;
        std::size_t MaxDiagnostics = 32;
        std::size_t MaxDiagnosticPathBytes = 4'096;
    };

    struct LiveExactFileCreationMetrics final
    {
        Filesystem::PhysicalSnapshotMetrics PhysicalScan;
        Reconciliation::ReconciliationPreviewMetrics RebuiltPreview;
        std::size_t ParentDirectoriesPinned = 0;
        std::size_t DirectoryEnumerationPasses = 0;
        std::size_t DirectoryEntriesEnumerated = 0;
        // Validated record spans consumed, including inter-record padding;
        // this is not a count of bytes returned by the OS.
        std::size_t DirectoryEnumerationBytes = 0;
        std::size_t DirectoryQueryCalls = 0;
        // Parsed native record spans and cleared/provided query-buffer bytes
        // are separate; GetFileInformationByHandleEx exposes no returned-byte
        // count, so these metrics do not claim OS transfer-byte measurements.
        std::size_t DirectoryQueryBufferBytesCleared = 0;
        std::size_t DirectoryQueryBufferBytesProvided = 0;
        std::size_t NativeAbsenceChecks = 0;
        std::uint64_t ScanBytesReserved = 0;
        std::size_t DirectoryEntriesReserved = 0;
        std::size_t DirectoryBytesReserved = 0;
        std::size_t DirectoryQueryCallsReserved = 0;
        std::size_t DirectoryQueryBufferBytesReserved = 0;
        // Source-derived reservation; this is not an OS runtime handle meter.
        std::size_t PeakNativeHandlesReserved = 0;
        std::size_t IdentityTextBytesReserved = 0;
        std::size_t IdentityTextBytesRetained = 0;
        std::size_t DiagnosticsOmitted = 0;
    };

    struct LiveExactFileCreationDiagnostic final
    {
        LiveExactFileCreationReason Reason = LiveExactFileCreationReason::UnexpectedFailure;
        std::string RelativePath;
    };

    // Reviewed and newly observed root/provenance identities are kept
    // separate. This contains no raw file contents or native handles.
    struct LiveExactFileCreationIdentity final
    {
        std::optional<Filesystem::PhysicalSnapshotRootIdentity> Root;
        std::optional<Domain::Types::Hash> RawManifestHash;
        std::optional<Domain::Types::Hash> SemanticPreviewFingerprint;
        std::optional<Domain::Types::Hash> CreationIntentIdentity;

        [[nodiscard]] bool IsComplete() const noexcept
        {
            return Root && RawManifestHash && SemanticPreviewFingerprint && CreationIntentIdentity;
        }
    };

    // Read-only bounded observation result. Ready proves a complete fresh scan
    // matched the reviewed C2/E2 evidence and the leaf was absent at the final
    // native probe. Handles are released before return; absence is not fresh
    // after return and this result is not execution authority.
    class LiveExactFileCreationIntentResult final
    {
    public:
        LiveExactFileCreationIntentResult(const LiveExactFileCreationIntentResult&) = delete;
        LiveExactFileCreationIntentResult& operator=(const LiveExactFileCreationIntentResult&) = delete;
        LiveExactFileCreationIntentResult(LiveExactFileCreationIntentResult&& other) noexcept;
        LiveExactFileCreationIntentResult& operator=(LiveExactFileCreationIntentResult&& other) noexcept;

        [[nodiscard]] LiveExactFileCreationStatus Status() const noexcept { return m_status; }
        [[nodiscard]] LiveExactFileCreationReason Reason() const noexcept { return m_reason; }
        [[nodiscard]] bool Succeeded() const noexcept
        {
            return m_status == LiveExactFileCreationStatus::Ready &&
                m_rootMatched && m_freshPreviewMatched && m_parentChainVerified &&
                m_leafAbsentAtFinalProbe && m_intent && m_intent->IsReady() &&
                m_reviewedIdentity && m_reviewedIdentity->IsComplete() &&
                m_observedIdentity && m_observedIdentity->IsComplete();
        }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool AbsenceRemainsFreshAfterReturn() const noexcept { return false; }
        [[nodiscard]] bool RootMatched() const noexcept { return m_rootMatched; }
        [[nodiscard]] bool FreshPreviewMatched() const noexcept { return m_freshPreviewMatched; }
        [[nodiscard]] bool ParentChainVerified() const noexcept { return m_parentChainVerified; }
        [[nodiscard]] bool LeafAbsentAtFinalProbe() const noexcept { return m_leafAbsentAtFinalProbe; }
        [[nodiscard]] const std::optional<PreparedExactFileCreationIntent>& Intent() const noexcept
        { return m_intent; }
        [[nodiscard]] const std::optional<LiveExactFileCreationIdentity>& ReviewedIdentity() const noexcept
        { return m_reviewedIdentity; }
        [[nodiscard]] const std::optional<LiveExactFileCreationIdentity>& ObservedIdentity() const noexcept
        { return m_observedIdentity; }
        [[nodiscard]] const LiveExactFileCreationMetrics& Metrics() const noexcept { return m_metrics; }
        [[nodiscard]] const std::vector<LiveExactFileCreationDiagnostic>& Diagnostics() const noexcept
        { return m_diagnostics; }

    private:
        friend class Detail::LiveExactFileCreationIntentImplementation;
        friend class Detail::LiveExactFileCreationIntentTestAccess;
        friend struct Detail::ExactFileCreationBindingSession;
        LiveExactFileCreationIntentResult() = default;
        void Invalidate() noexcept;

        LiveExactFileCreationStatus m_status = LiveExactFileCreationStatus::Blocked;
        LiveExactFileCreationReason m_reason = LiveExactFileCreationReason::None;
        bool m_rootMatched = false;
        bool m_freshPreviewMatched = false;
        bool m_parentChainVerified = false;
        bool m_leafAbsentAtFinalProbe = false;
        std::optional<PreparedExactFileCreationIntent> m_intent;
        std::optional<LiveExactFileCreationIdentity> m_reviewedIdentity;
        std::optional<LiveExactFileCreationIdentity> m_observedIdentity;
        LiveExactFileCreationMetrics m_metrics;
        std::vector<LiveExactFileCreationDiagnostic> m_diagnostics;
    };

    class LiveExactFileCreationIntentPreparer final
    {
    public:
        [[nodiscard]] LiveExactFileCreationIntentResult PrepareSelectedFileCreation(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            const LiveExactFileCreationLimits& limits = {}) const;
    };
}
