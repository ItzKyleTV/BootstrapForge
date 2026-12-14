#pragma once

#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    class PreparedExactByteReplacementBatch;
    enum class ExactByteReplacementOperationKind : std::uint32_t;

    struct RecoveryJournalLimits
    {
        std::size_t MaxEncodedBytes = 64u * 1024u * 1024u;
        std::size_t MaxSnapshotBytes = 48u * 1024u * 1024u;
        std::size_t MaxEntries = 4096;
    };

    enum class RecoveryJournalErrorCode
    {
        InvalidWorkspaceIdentity,
        PreparationFailed,
        EntryLimitExceeded,
        SnapshotLimitExceeded,
        EncodedLimitExceeded,
        InvalidRecord,
        UnsupportedVersion,
        TruncatedInput,
        TrailingData,
        InvalidPath,
        DuplicateDestination,
        ContentFingerprintMismatch,
        IntegrityFingerprintMismatch,
        InvalidReplacementEvidence,
        InconsistentReplacementEvidence,
        AllocationFailure
    };

    struct RecoveryJournalFailure
    {
        RecoveryJournalErrorCode Code = RecoveryJournalErrorCode::InvalidRecord;
        std::string Message;
        std::optional<std::size_t> EntryIndex;
        std::optional<GenerationEditPreparationFailure> PreparationFailure;
    };

    class RecoveryJournalEntry final
    {
    public:
        [[nodiscard]] const std::string& RelativePath() const noexcept { return m_relativePath; }
        [[nodiscard]] const std::string& OriginalBytes() const noexcept { return m_originalBytes; }
        [[nodiscard]] const std::string& ProposedBytes() const noexcept { return m_proposedBytes; }
        [[nodiscard]] const std::string& OriginalBlake3() const noexcept { return m_originalBlake3; }
        [[nodiscard]] const std::string& ProposedBlake3() const noexcept { return m_proposedBlake3; }

    private:
        friend class RecoveryJournalCodec;

        RecoveryJournalEntry(
            std::string relativePath,
            std::string originalBytes,
            std::string proposedBytes,
            std::string originalBlake3,
            std::string proposedBlake3);

        std::string m_relativePath;
        std::string m_originalBytes;
        std::string m_proposedBytes;
        std::string m_originalBlake3;
        std::string m_proposedBlake3;
    };

    // Immutable through the public API. The workspace identity is caller
    // supplied context, not authenticated identity or proof of approval.
    class RecoveryJournalRecord final
    {
    public:
        static constexpr std::uint32_t CurrentVersion = 1;

        [[nodiscard]] std::uint32_t Version() const noexcept { return m_version; }
        [[nodiscard]] const std::string& WorkspaceIdentity() const noexcept { return m_workspaceIdentity; }
        [[nodiscard]] const std::vector<RecoveryJournalEntry>& Entries() const noexcept { return m_entries; }
        [[nodiscard]] const std::string& IntegrityBlake3() const noexcept { return m_integrityBlake3; }

    private:
        friend class RecoveryJournalCodec;

        RecoveryJournalRecord(
            std::uint32_t version,
            std::string workspaceIdentity,
            std::vector<RecoveryJournalEntry> entries,
            std::string integrityBlake3);

        std::uint32_t m_version = CurrentVersion;
        std::string m_workspaceIdentity;
        std::vector<RecoveryJournalEntry> m_entries;
        std::string m_integrityBlake3;
    };

    struct RecoveryJournalPreparationResult
    {
        std::optional<RecoveryJournalRecord> Record;
        std::optional<RecoveryJournalFailure> Failure;

        [[nodiscard]] bool Succeeded() const noexcept { return Record.has_value() && !Failure; }
    };

    struct RecoveryJournalEncodingResult
    {
        std::vector<std::byte> Bytes;
        std::optional<RecoveryJournalFailure> Failure;

        [[nodiscard]] bool Succeeded() const noexcept { return !Failure; }
    };

    struct RecoveryJournalDecodingResult
    {
        std::optional<RecoveryJournalRecord> Record;
        std::optional<RecoveryJournalFailure> Failure;

        [[nodiscard]] bool Succeeded() const noexcept { return Record.has_value() && !Failure; }
    };

    enum class RecoveryJournalReplacementDisposition : std::uint8_t
    {
        Invalid = 0,
        RecordReady,
        NotRequired
    };

    class RecoveryJournalReplacementTargetEvidence final
    {
    public:
        RecoveryJournalReplacementTargetEvidence(const RecoveryJournalReplacementTargetEvidence&) = delete;
        RecoveryJournalReplacementTargetEvidence& operator=(const RecoveryJournalReplacementTargetEvidence&) = delete;
        RecoveryJournalReplacementTargetEvidence(RecoveryJournalReplacementTargetEvidence&&) noexcept = default;
        RecoveryJournalReplacementTargetEvidence& operator=(RecoveryJournalReplacementTargetEvidence&&) noexcept = default;

        [[nodiscard]] const std::string& RelativePath() const noexcept { return m_relativePath; }
        [[nodiscard]] const std::string& DesiredLogicalId() const noexcept { return m_desiredLogicalId; }
        [[nodiscard]] const std::string& ObservedPhysicalId() const noexcept { return m_observedPhysicalId; }
        [[nodiscard]] std::uint64_t BeforeSize() const noexcept { return m_beforeSize; }
        [[nodiscard]] const Domain::Types::Hash& BeforeBlake3() const noexcept { return m_beforeBlake3; }
        [[nodiscard]] std::uint64_t AfterSize() const noexcept { return m_afterSize; }
        [[nodiscard]] const Domain::Types::Hash& AfterBlake3() const noexcept { return m_afterBlake3; }
        [[nodiscard]] bool IsNoOp() const noexcept { return m_isNoOp; }

    private:
        friend class RecoveryJournalCodec;
        RecoveryJournalReplacementTargetEvidence(
            std::string relativePath,
            std::string desiredLogicalId,
            std::string observedPhysicalId,
            std::uint64_t beforeSize,
            Domain::Types::Hash beforeBlake3,
            std::uint64_t afterSize,
            Domain::Types::Hash afterBlake3,
            bool isNoOp);

        std::string m_relativePath;
        std::string m_desiredLogicalId;
        std::string m_observedPhysicalId;
        std::uint64_t m_beforeSize = 0;
        Domain::Types::Hash m_beforeBlake3;
        std::uint64_t m_afterSize = 0;
        Domain::Types::Hash m_afterBlake3;
        bool m_isNoOp = false;
    };

    // Immutable binding evidence carried beside v1. None of these fields are
    // authenticated by, or serialized into, the RecoveryJournalRecord.
    class RecoveryJournalReplacementProvenance final
    {
    public:
        RecoveryJournalReplacementProvenance(const RecoveryJournalReplacementProvenance&) = delete;
        RecoveryJournalReplacementProvenance& operator=(const RecoveryJournalReplacementProvenance&) = delete;
        RecoveryJournalReplacementProvenance(RecoveryJournalReplacementProvenance&&) noexcept = default;
        RecoveryJournalReplacementProvenance& operator=(RecoveryJournalReplacementProvenance&&) noexcept = default;

        [[nodiscard]] ExactByteReplacementOperationKind OperationKind() const noexcept
        { return m_operationKind; }
        [[nodiscard]] const Domain::Types::Hash& BatchIdentity() const noexcept
        { return m_batchIdentity; }
        [[nodiscard]] const std::string& JournalWorkspaceIdentityCandidate() const noexcept
        { return m_journalWorkspaceIdentityCandidate; }
        [[nodiscard]] const std::string& C2RootIdentityVersion() const noexcept
        { return m_c2RootIdentityVersion; }
        [[nodiscard]] const std::string& C2CanonicalRootPath() const noexcept
        { return m_c2CanonicalRootPath; }
        [[nodiscard]] const std::string& C2RootPhysicalId() const noexcept
        { return m_c2RootPhysicalId; }
        [[nodiscard]] const Domain::Types::Hash& RawManifestHash() const noexcept
        { return m_rawManifestHash; }
        [[nodiscard]] const Domain::Types::Hash& C2SemanticFingerprint() const noexcept
        { return m_c2SemanticFingerprint; }
        [[nodiscard]] const std::string& C2FingerprintVersion() const noexcept
        { return m_c2FingerprintVersion; }
        [[nodiscard]] const std::string& ScanPolicyVersion() const noexcept
        { return m_scanPolicyVersion; }
        [[nodiscard]] std::size_t ChangedEntryCount() const noexcept { return m_changedEntryCount; }
        [[nodiscard]] std::size_t NoOpEntryCount() const noexcept { return m_noOpEntryCount; }
        [[nodiscard]] const std::vector<RecoveryJournalReplacementTargetEvidence>& Targets() const noexcept
        { return m_targets; }

    private:
        friend class RecoveryJournalCodec;
        RecoveryJournalReplacementProvenance() = default;

        ExactByteReplacementOperationKind m_operationKind =
            static_cast<ExactByteReplacementOperationKind>(0);
        Domain::Types::Hash m_batchIdentity;
        std::string m_journalWorkspaceIdentityCandidate;
        std::string m_c2RootIdentityVersion;
        std::string m_c2CanonicalRootPath;
        std::string m_c2RootPhysicalId;
        Domain::Types::Hash m_rawManifestHash;
        Domain::Types::Hash m_c2SemanticFingerprint;
        std::string m_c2FingerprintVersion;
        std::string m_scanPolicyVersion;
        std::size_t m_changedEntryCount = 0;
        std::size_t m_noOpEntryCount = 0;
        std::vector<RecoveryJournalReplacementTargetEvidence> m_targets;
    };

    // Ready codec output, not publication, approval, or mutation authority.
    // RecordReady carries an immutable v1 record plus separately retained D1
    // provenance. NotRequired is a successful all-no-op result with no record.
    class PreparedRecoveryJournalReplacement final
    {
    public:
        PreparedRecoveryJournalReplacement(const PreparedRecoveryJournalReplacement&) = delete;
        PreparedRecoveryJournalReplacement& operator=(const PreparedRecoveryJournalReplacement&) = delete;
        PreparedRecoveryJournalReplacement(PreparedRecoveryJournalReplacement&& other) noexcept;
        PreparedRecoveryJournalReplacement& operator=(PreparedRecoveryJournalReplacement&& other) noexcept;

        [[nodiscard]] bool IsReady() const noexcept;
        [[nodiscard]] RecoveryJournalReplacementDisposition Disposition() const noexcept
        { return IsReady() ? m_disposition : RecoveryJournalReplacementDisposition::Invalid; }
        [[nodiscard]] const std::optional<RecoveryJournalRecord>& Record() const noexcept { return m_record; }
        [[nodiscard]] const std::optional<RecoveryJournalReplacementProvenance>& Provenance() const noexcept
        { return m_provenance; }
        [[nodiscard]] std::size_t EncodedBytesRequired() const noexcept { return m_encodedBytesRequired; }
        // BLAKE3 over the complete encoded record; distinct from the v1
        // payload integrity hash in Record()->IntegrityBlake3().
        [[nodiscard]] const std::optional<Domain::Types::Hash>& EncodedBytesBlake3() const noexcept
        { return m_encodedBytesBlake3; }

    private:
        friend class RecoveryJournalCodec;
        PreparedRecoveryJournalReplacement() = default;
        void Invalidate() noexcept;

        bool m_ready = false;
        RecoveryJournalReplacementDisposition m_disposition = RecoveryJournalReplacementDisposition::Invalid;
        std::optional<RecoveryJournalRecord> m_record;
        std::optional<RecoveryJournalReplacementProvenance> m_provenance;
        std::size_t m_encodedBytesRequired = 0;
        std::optional<Domain::Types::Hash> m_encodedBytesBlake3;
    };

    struct RecoveryJournalReplacementPreparationResult final
    {
        std::optional<PreparedRecoveryJournalReplacement> Prepared;
        std::optional<RecoveryJournalFailure> Failure;

        [[nodiscard]] bool Succeeded() const noexcept
        { return Prepared.has_value() && Prepared->IsReady() && !Failure; }
    };

    class RecoveryJournalCodec final
    {
    public:
        // Re-prepares from plan and preview. This observes content and does not
        // prove approval, freshness, authority, or durable publication.
        [[nodiscard]] static RecoveryJournalPreparationResult PrepareRecord(
            const Application::Generation::GenerationPlan& plan,
            const GenerationPreviewReport& preview,
            std::string_view workspaceIdentity,
            const RecoveryJournalLimits& limits = {});

        // Pure checked bridge from immutable D1 exact-byte evidence to a v1
        // record. The D1 journal workspace identity remains an unverified
        // caller candidate; returned provenance is separate from the record.
        [[nodiscard]] static RecoveryJournalReplacementPreparationResult PrepareReplacementBatchRecord(
            const PreparedExactByteReplacementBatch& batch,
            const RecoveryJournalLimits& limits = {});

        [[nodiscard]] static RecoveryJournalEncodingResult Encode(
            const RecoveryJournalRecord& record,
            const RecoveryJournalLimits& limits = {});

        [[nodiscard]] static RecoveryJournalDecodingResult Decode(
            std::span<const std::byte> encoded,
            const RecoveryJournalLimits& limits = {});
    };
}
