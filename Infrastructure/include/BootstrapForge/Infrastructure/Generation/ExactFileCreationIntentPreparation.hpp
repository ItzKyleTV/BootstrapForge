#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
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
    enum class ExactFileCreationOperationKind : std::uint32_t
    {
        CreateRegularFile = 1
    };

    enum class ExactFileCreationPreimageState : std::uint8_t
    {
        Absent = 1
    };

    enum class ExactFileCreationObservedDestination : std::uint8_t
    {
        NotObservedInSnapshot = 1
    };

    enum class ExactFileCreationIntentStatus
    {
        Ready,
        Blocked,
        Incomplete,
        Unsupported
    };

    enum class ExactFileCreationIntentError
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
        SelectedResourceMissing,
        SelectedPathCaseMismatch,
        SelectedResourceNotFile,
        LogicalIdLimitExceeded,
        DesiredContentMissing,
        DesiredContentHashMismatch,
        SelectedPreviewEntryMissing,
        SelectedPreviewEntryNotCreateCandidate,
        SelectedDesiredStateMismatch,
        ParentNotObservedDirectory,
        ParentPathCaseMismatch,
        ParentPhysicalIdentityInvalid,
        ParentVolumeMismatch,
        DuplicateParentIdentity,
        ParentLimitExceeded,
        FileByteLimitExceeded,
        MetadataLimitExceeded,
        CanonicalIdentityLimitExceeded,
        AllocationFailure
    };

    struct ExactFileCreationIntentFailure final
    {
        ExactFileCreationIntentError Code =
            ExactFileCreationIntentError::PreviewNotReady;
    };

    struct ExactFileCreationIntentLimits final
    {
        std::size_t MaxPathBytes = 4'096;
        std::size_t MaxComponentBytes = 255;
        std::size_t MaxLogicalIdBytes = 256;
        std::size_t MaxPreviewEntries = 32'768;
        std::size_t MaxParentDirectories = 256;
        std::uint64_t MaxDesiredFileBytes = 48ull * 1024 * 1024;
        // Caps retained text-field bytes in the intent metadata. It does not
        // measure allocator/container overhead or actual peak allocation.
        std::size_t MaxMetadataBytes = 24 * 1024 * 1024;
        std::size_t MaxCanonicalBytes = 32 * 1024 * 1024;
    };

    struct ExactFileCreationParentDirectory final
    {
        // Relative to the reviewed workspace root, normalized with '/'.
        std::string RelativePath;
        // C2 snapshot evidence only; this is not native verification.
        std::string ObservedPhysicalId;
        Domain::Models::ResourceKind Kind = Domain::Models::ResourceKind::Directory;
    };

    struct ExactFileCreationDeferredScope final
    {
        std::size_t PreviewEntries = 0;
        std::size_t OtherCreateCandidates = 0;
        std::size_t DeferredUpdateCandidates = 0;
        std::size_t UnchangedEntries = 0;
        std::size_t InformationalUnmanagedExtras = 0;
    };

    struct ExactFileCreationIntentBinding final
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

    struct ExactFileCreationIntentMetrics final
    {
        std::size_t PreviewEntriesExamined = 0;
        std::size_t ParentDirectories = 0;
        std::size_t DesiredBytesHashed = 0;
        std::size_t DesiredBytesRetained = 0;
        // Sum of retained metadata text bytes, not allocator overhead.
        std::size_t MetadataBytes = 0;
        std::size_t CanonicalIdentityBytes = 0;
    };

    // Pure intent evidence only. The identity binds the selected semantic
    // operation and reviewed scope, but deliberately excludes a future
    // journal name, operation nonce, stage name, and OS-assigned stage ID.
    // C2 physical IDs and the Absent/NotObserved labels are observations, not
    // native absence proof, freshness, authorship, approval, or write authority.
    class PreparedExactFileCreationIntent final
    {
    public:
        PreparedExactFileCreationIntent(const PreparedExactFileCreationIntent&) = delete;
        PreparedExactFileCreationIntent& operator=(const PreparedExactFileCreationIntent&) = delete;
        PreparedExactFileCreationIntent(PreparedExactFileCreationIntent&& other) noexcept;
        PreparedExactFileCreationIntent& operator=(PreparedExactFileCreationIntent&& other) noexcept;

        [[nodiscard]] bool IsReady() const noexcept;
        [[nodiscard]] ExactFileCreationOperationKind OperationKind() const noexcept
        { return ExactFileCreationOperationKind::CreateRegularFile; }
        [[nodiscard]] ExactFileCreationPreimageState PreimageState() const noexcept
        { return ExactFileCreationPreimageState::Absent; }
        [[nodiscard]] ExactFileCreationObservedDestination DestinationObservation() const noexcept
        { return ExactFileCreationObservedDestination::NotObservedInSnapshot; }
        [[nodiscard]] bool NativeAbsenceVerified() const noexcept { return false; }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] const std::optional<Domain::Types::Hash>& IntentIdentity() const noexcept
        { return m_intentIdentity; }
        [[nodiscard]] const ExactFileCreationIntentBinding& Binding() const noexcept { return m_binding; }
        [[nodiscard]] const ExactFileCreationIntentLimits& Limits() const noexcept { return m_limits; }
        [[nodiscard]] const std::string& RelativePath() const noexcept { return m_relativePath; }
        [[nodiscard]] const std::string& DesiredLogicalId() const noexcept { return m_desiredLogicalId; }
        [[nodiscard]] Domain::Models::ResourceKind DesiredKind() const noexcept
        { return Domain::Models::ResourceKind::File; }
        [[nodiscard]] const std::string& DesiredBytes() const noexcept { return m_desiredBytes; }
        [[nodiscard]] std::uint64_t DesiredSize() const noexcept
        { return static_cast<std::uint64_t>(m_desiredBytes.size()); }
        [[nodiscard]] const Domain::Types::Hash& DesiredBlake3() const noexcept
        { return m_desiredBlake3; }
        [[nodiscard]] const std::vector<ExactFileCreationParentDirectory>& ParentDirectories() const noexcept
        { return m_parentDirectories; }
        [[nodiscard]] const ExactFileCreationDeferredScope& DeferredScope() const noexcept
        { return m_deferredScope; }
        [[nodiscard]] const ExactFileCreationIntentMetrics& Metrics() const noexcept { return m_metrics; }

    private:
        friend class ExactFileCreationIntentPreparer;
        PreparedExactFileCreationIntent() = default;
        void Invalidate() noexcept;

        bool m_ready = false;
        std::optional<Domain::Types::Hash> m_intentIdentity;
        ExactFileCreationIntentBinding m_binding;
        ExactFileCreationIntentLimits m_limits;
        std::string m_relativePath;
        std::string m_desiredLogicalId;
        std::string m_desiredBytes;
        Domain::Types::Hash m_desiredBlake3;
        std::vector<ExactFileCreationParentDirectory> m_parentDirectories;
        ExactFileCreationDeferredScope m_deferredScope;
        ExactFileCreationIntentMetrics m_metrics;
    };

    struct ExactFileCreationIntentPreparationResult final
    {
        ExactFileCreationIntentStatus Status = ExactFileCreationIntentStatus::Blocked;
        std::optional<PreparedExactFileCreationIntent> Intent;
        std::optional<ExactFileCreationIntentFailure> Failure;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == ExactFileCreationIntentStatus::Ready &&
                Intent.has_value() && Intent->IsReady() && !Failure;
        }
    };

    class ExactFileCreationIntentPreparer final
    {
    public:
        [[nodiscard]] static bool LimitsAreValid(
            const ExactFileCreationIntentLimits& limits) noexcept;

        // Exact-path syntax shared by early CLI parsing and preparation. This
        // rejects unsafe/noncanonical spellings but does not establish that a
        // resource exists, is a create candidate, or has native availability.
        [[nodiscard]] static bool IsSafeSelectedRelativePath(
            std::string_view selectedRelativePath,
            const ExactFileCreationIntentLimits& limits = {}) noexcept;

        // Selects one exact regular-file CreateCandidate from immutable
        // validated manifest and ready C2 evidence. No filesystem access or
        // native absence/alias check is performed.
        [[nodiscard]] ExactFileCreationIntentPreparationResult Prepare(
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            std::string_view selectedRelativePath,
            const ExactFileCreationIntentLimits& limits = {}) const;
    };
}
