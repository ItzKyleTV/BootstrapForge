#pragma once

#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    enum class ExactByteReplacementOperationKind : std::uint32_t
    {
        ReplaceExistingRegularFileBytes = 1
    };

    enum class ExactByteReplacementPreparationError
    {
        InvalidLimits,
        EmptyBatch,
        EntryLimitExceeded,
        ScanEntryLimitExceeded,
        PreviewEntryLimitExceeded,
        InvalidBinding,
        InvalidRootIdentity,
        InvalidPath,
        ObservationPathLimitExceeded,
        ObservationDepthLimitExceeded,
        ObservationFileLimitExceeded,
        ObservationAggregateLimitExceeded,
        PathPrefixLimitExceeded,
        ReservedPath,
        DuplicateDestination,
        AncestorOverlap,
        SharedPrefixSpellingMismatch,
        InvalidLogicalId,
        InvalidPhysicalId,
        PhysicalVolumeMismatch,
        DuplicatePhysicalIdentity,
        UnsupportedTargetKind,
        BeforeSizeMismatch,
        AfterSizeMismatch,
        BeforeHashMismatch,
        AfterHashMismatch,
        InputByteLimitExceeded,
        MetadataLimitExceeded,
        SnapshotLimitExceeded,
        EncodedLimitExceeded,
        CanonicalIdentityLimitExceeded,
        AllocationFailure
    };

    struct ExactByteReplacementPreparationFailure final
    {
        ExactByteReplacementPreparationError Code =
            ExactByteReplacementPreparationError::InvalidBinding;
        std::optional<std::size_t> EntryIndex;
    };

    // Non-owning caller-supplied observation/request. All views and spans must
    // remain alive and unchanged until Prepare returns. The before bytes and
    // physical ID are claims for review input; this type performs no I/O and
    // does not authenticate either claim.
    struct ExactByteReplacementRequest final
    {
        std::string_view RelativePath;
        std::string_view DesiredLogicalId;
        std::string_view ObservedPhysicalId;
        Domain::Models::ResourceKind ObservedKind = Domain::Models::ResourceKind::File;
        std::span<const std::byte> BeforeBytes;
        std::span<const std::byte> AfterBytes;
        std::uint64_t ExpectedBeforeSize = 0;
        Domain::Types::Hash ExpectedBeforeBlake3;
        std::uint64_t ExpectedAfterSize = 0;
        Domain::Types::Hash ExpectedAfterBlake3;
    };

    // D1 accepts a typed request list and an explicit binding context rather
    // than a caller-mutable C2 preview/snapshot. JournalWorkspaceIdentityCandidate
    // is an exact candidate string, not a natively verified workspace identity.
    struct ExactByteReplacementPreparationContext final
    {
        std::string_view JournalWorkspaceIdentityCandidate;
        Filesystem::PhysicalSnapshotRootIdentity C2RootIdentity;
        std::optional<Domain::Types::Hash> RawManifestHash;
        std::optional<Domain::Types::Hash> C2SemanticFingerprint;
        std::string_view C2FingerprintVersion;
        std::string_view ScanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
    };

    struct ExactByteReplacementPreparationLimits final
    {
        RecoveryJournalLimits Journal;
        std::size_t MaxPathBytes = 4'096;
        std::size_t MaxComponentBytes = 255;
        std::size_t MaxLogicalIdBytes = 256;
        std::size_t MaxWorkspaceIdentityBytes = 33 * 1024;
        std::size_t MaxMetadataBytes = 24 * 1024 * 1024;
        std::size_t MaxCanonicalBytes = 32 * 1024 * 1024;
        // Bounds path-trie nodes used to check ancestry and component spelling.
        // Keys are views into caller paths, not copied prefix strings.
        std::size_t MaxPathPrefixEntries = 65'536;
        std::uint64_t MaxFileBytes = 48ull * 1024 * 1024;
        std::uint64_t MaxInputBytes = 512ull * 1024 * 1024;
    };

    struct ExactByteReplacementBinding final
    {
        std::string JournalWorkspaceIdentityCandidate;
        Filesystem::PhysicalSnapshotRootIdentity C2RootIdentity;
        Domain::Types::Hash RawManifestHash;
        Domain::Types::Hash C2SemanticFingerprint;
        std::string C2FingerprintVersion;
        std::string ScanPolicyVersion;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
    };

    class PreparedExactByteReplacementEntry final
    {
    public:
        PreparedExactByteReplacementEntry(const PreparedExactByteReplacementEntry&) = delete;
        PreparedExactByteReplacementEntry& operator=(const PreparedExactByteReplacementEntry&) = delete;
        PreparedExactByteReplacementEntry(PreparedExactByteReplacementEntry&&) noexcept = default;
        PreparedExactByteReplacementEntry& operator=(PreparedExactByteReplacementEntry&&) noexcept = default;

        [[nodiscard]] const std::string& RelativePath() const noexcept { return m_relativePath; }
        [[nodiscard]] const std::string& DesiredLogicalId() const noexcept { return m_desiredLogicalId; }
        [[nodiscard]] const std::string& ObservedPhysicalId() const noexcept { return m_observedPhysicalId; }
        [[nodiscard]] Domain::Models::ResourceKind ObservedKind() const noexcept { return m_observedKind; }
        [[nodiscard]] std::uint64_t BeforeSize() const noexcept { return m_beforeSize; }
        [[nodiscard]] const Domain::Types::Hash& BeforeBlake3() const noexcept { return m_beforeBlake3; }
        [[nodiscard]] std::uint64_t AfterSize() const noexcept { return m_afterSize; }
        [[nodiscard]] const Domain::Types::Hash& AfterBlake3() const noexcept { return m_afterBlake3; }
        [[nodiscard]] bool IsNoOp() const noexcept { return m_noOp; }
        // Snapshots are absent for no-op entries; changed entries own exact
        // raw bytes, including binary data and embedded NULs.
        [[nodiscard]] const std::optional<std::string>& BeforeBytes() const noexcept { return m_beforeBytes; }
        [[nodiscard]] const std::optional<std::string>& AfterBytes() const noexcept { return m_afterBytes; }

    private:
        friend class ExactByteReplacementPreparer;
        PreparedExactByteReplacementEntry() = default;

        std::string m_relativePath;
        std::string m_desiredLogicalId;
        std::string m_observedPhysicalId;
        Domain::Models::ResourceKind m_observedKind = Domain::Models::ResourceKind::File;
        std::uint64_t m_beforeSize = 0;
        Domain::Types::Hash m_beforeBlake3;
        std::uint64_t m_afterSize = 0;
        Domain::Types::Hash m_afterBlake3;
        bool m_noOp = false;
        std::optional<std::string> m_beforeBytes;
        std::optional<std::string> m_afterBytes;
    };

    class PreparedExactByteReplacementBatch final
    {
    public:
        PreparedExactByteReplacementBatch(const PreparedExactByteReplacementBatch&) = delete;
        PreparedExactByteReplacementBatch& operator=(const PreparedExactByteReplacementBatch&) = delete;
        PreparedExactByteReplacementBatch(PreparedExactByteReplacementBatch&& other) noexcept;
        PreparedExactByteReplacementBatch& operator=(PreparedExactByteReplacementBatch&& other) noexcept;

        [[nodiscard]] bool IsReady() const noexcept { return m_ready && m_batchIdentity.has_value(); }
        [[nodiscard]] ExactByteReplacementOperationKind OperationKind() const noexcept
        { return ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes; }
        [[nodiscard]] bool HasChanges() const noexcept { return m_changedEntries != 0; }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] bool JournalWorkspaceIdentityVerified() const noexcept { return false; }
        [[nodiscard]] const std::optional<Domain::Types::Hash>& BatchIdentity() const noexcept { return m_batchIdentity; }
        [[nodiscard]] const ExactByteReplacementBinding& Binding() const noexcept { return m_binding; }
        [[nodiscard]] const ExactByteReplacementPreparationLimits& Limits() const noexcept { return m_limits; }
        [[nodiscard]] const std::vector<PreparedExactByteReplacementEntry>& Entries() const noexcept { return m_entries; }
        [[nodiscard]] std::size_t RetainedSnapshotBytes() const noexcept { return m_retainedSnapshotBytes; }
        [[nodiscard]] std::size_t EncodedJournalBytesRequired() const noexcept { return m_encodedJournalBytesRequired; }
        [[nodiscard]] std::size_t ChangedEntryCount() const noexcept { return m_changedEntries; }
        [[nodiscard]] std::size_t NoOpEntryCount() const noexcept { return m_noOpEntries; }
        [[nodiscard]] std::size_t ProcessedInputBytes() const noexcept { return m_processedInputBytes; }
        [[nodiscard]] std::size_t MetadataBytes() const noexcept { return m_metadataBytes; }
        [[nodiscard]] std::size_t CanonicalIdentityBytes() const noexcept { return m_canonicalIdentityBytes; }

    private:
        friend class ExactByteReplacementPreparer;
        PreparedExactByteReplacementBatch() = default;
        void Invalidate() noexcept;

        bool m_ready = false;
        std::optional<Domain::Types::Hash> m_batchIdentity;
        ExactByteReplacementBinding m_binding;
        ExactByteReplacementPreparationLimits m_limits;
        std::vector<PreparedExactByteReplacementEntry> m_entries;
        std::size_t m_retainedSnapshotBytes = 0;
        std::size_t m_encodedJournalBytesRequired = 0;
        std::size_t m_changedEntries = 0;
        std::size_t m_noOpEntries = 0;
        std::size_t m_processedInputBytes = 0;
        std::size_t m_metadataBytes = 0;
        std::size_t m_canonicalIdentityBytes = 0;
    };

    struct ExactByteReplacementPreparationResult final
    {
        std::optional<PreparedExactByteReplacementBatch> Batch;
        std::optional<ExactByteReplacementPreparationFailure> Failure;
        [[nodiscard]] bool Succeeded() const noexcept
        { return Batch.has_value() && Batch->IsReady() && !Failure; }
    };

    class ExactByteReplacementPreparer final
    {
    public:
        [[nodiscard]] static bool LimitsAreValid(
            const ExactByteReplacementPreparationLimits& limits) noexcept;

        // Pure and read-only: validates views, expected sizes/hashes, path and
        // byte budgets, then owns exact snapshots for changed entries only.
        // It does not verify native freshness, aliases, workspace identity,
        // authorization, or publication.
        [[nodiscard]] ExactByteReplacementPreparationResult Prepare(
            const ExactByteReplacementPreparationContext& context,
            std::span<const ExactByteReplacementRequest> requests,
            const ExactByteReplacementPreparationLimits& limits = {}) const;
    };
}
