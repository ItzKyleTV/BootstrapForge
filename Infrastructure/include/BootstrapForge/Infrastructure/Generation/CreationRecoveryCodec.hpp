#pragma once

#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    struct CreationRecoveryLimits final
    {
        std::size_t MaxRecordBytes = 64u * 1024u * 1024u;
        std::size_t MaxDesiredBytes = 48u * 1024u * 1024u;
        // Combined encoded size of an intent/stage pair. A standalone decoded
        // phase must also fit this cap individually; pair validation applies
        // it to the sum. A standalone record remains unpaired evidence.
        std::size_t MaxPairBytes = 128u * 1024u * 1024u;
        std::size_t MaxMetadataBytes = 1u * 1024u * 1024u;
        std::size_t MaxPathBytes = 4'096;
        std::size_t MaxComponentBytes = 255;
        std::size_t MaxParents = 256;
    };

    enum class CreationRecoveryError : std::uint8_t
    {
        InvalidLimits,
        InvalidIntent,
        InvalidPathOrIdentity,
        MetadataLimitExceeded,
        DesiredLimitExceeded,
        RecordLimitExceeded,
        PairLimitExceeded,
        UnsupportedVersion,
        UnsupportedPhase,
        InvalidFlags,
        Truncated,
        TrailingData,
        InvalidField,
        ContentHashMismatch,
        SemanticIdentityMismatch,
        IntegrityMismatch,
        FullEncodingMismatch,
        InconsistentPair,
        AllocationFailure,
        ParentLimitExceeded
    };

    struct CreationRecoveryFailure final
    {
        CreationRecoveryError Code = CreationRecoveryError::InvalidField;
    };

    class CreationRecoveryIntentRecord final
    {
    public:
        CreationRecoveryIntentRecord(const CreationRecoveryIntentRecord&) = delete;
        CreationRecoveryIntentRecord& operator=(const CreationRecoveryIntentRecord&) = delete;
        CreationRecoveryIntentRecord(CreationRecoveryIntentRecord&& other) noexcept;
        CreationRecoveryIntentRecord& operator=(CreationRecoveryIntentRecord&& other) noexcept;

        [[nodiscard]] bool IsReady() const noexcept { return m_ready && !m_bytes.empty(); }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] std::uint64_t OperationId() const noexcept { return m_operationId; }
        [[nodiscard]] const Domain::Types::Hash& IntentIdentity() const noexcept { return m_intentIdentity; }
        [[nodiscard]] const Domain::Types::Hash& PayloadIntegrityBlake3() const noexcept { return m_payloadIntegrity; }
        [[nodiscard]] const Domain::Types::Hash& FullEncodedBlake3() const noexcept { return m_fullEncodedBlake3; }
        [[nodiscard]] std::span<const std::byte> EncodedBytes() const noexcept { return m_bytes; }

    private:
        friend class CreationRecoveryCodec;
        CreationRecoveryIntentRecord() = default;
        void Invalidate() noexcept;

        bool m_ready = false;
        std::uint64_t m_operationId = 0;
        Domain::Types::Hash m_intentIdentity;
        Domain::Types::Hash m_payloadIntegrity;
        Domain::Types::Hash m_fullEncodedBlake3;
        std::vector<std::byte> m_bytes;
    };

    class CreationRecoveryStageRecord final
    {
    public:
        CreationRecoveryStageRecord(const CreationRecoveryStageRecord&) = delete;
        CreationRecoveryStageRecord& operator=(const CreationRecoveryStageRecord&) = delete;
        CreationRecoveryStageRecord(CreationRecoveryStageRecord&& other) noexcept;
        CreationRecoveryStageRecord& operator=(CreationRecoveryStageRecord&& other) noexcept;

        [[nodiscard]] bool IsReady() const noexcept { return m_ready && !m_bytes.empty(); }
        // A decoded stage record alone is unpaired, unauthenticated evidence.
        [[nodiscard]] bool IsPairedEvidence() const noexcept { return false; }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] std::uint64_t OperationId() const noexcept { return m_operationId; }
        [[nodiscard]] const Domain::Types::Hash& IntentFullEncodedBlake3() const noexcept
        { return m_intentFullEncodedBlake3; }
        [[nodiscard]] const Domain::Types::Hash& PayloadIntegrityBlake3() const noexcept { return m_payloadIntegrity; }
        [[nodiscard]] const Domain::Types::Hash& FullEncodedBlake3() const noexcept { return m_fullEncodedBlake3; }
        [[nodiscard]] std::span<const std::byte> EncodedBytes() const noexcept { return m_bytes; }

    private:
        friend class CreationRecoveryCodec;
        CreationRecoveryStageRecord() = default;
        void Invalidate() noexcept;

        bool m_ready = false;
        std::uint64_t m_operationId = 0;
        Domain::Types::Hash m_intentFullEncodedBlake3;
        Domain::Types::Hash m_payloadIntegrity;
        Domain::Types::Hash m_fullEncodedBlake3;
        std::vector<std::byte> m_bytes;
    };

    class ValidatedCreationRecoveryPair final
    {
    public:
        ValidatedCreationRecoveryPair(const ValidatedCreationRecoveryPair&) = delete;
        ValidatedCreationRecoveryPair& operator=(const ValidatedCreationRecoveryPair&) = delete;
        ValidatedCreationRecoveryPair(ValidatedCreationRecoveryPair&& other) noexcept;
        ValidatedCreationRecoveryPair& operator=(ValidatedCreationRecoveryPair&& other) noexcept;
        [[nodiscard]] bool IsReady() const noexcept { return m_ready; }
        [[nodiscard]] bool IsExecutionAuthority() const noexcept { return false; }
        [[nodiscard]] const Domain::Types::Hash& IntentFullEncodedBlake3() const noexcept
        { return m_intentFullEncodedBlake3; }
        [[nodiscard]] const Domain::Types::Hash& StageFullEncodedBlake3() const noexcept
        { return m_stageFullEncodedBlake3; }
    private:
        friend class CreationRecoveryCodec;
        ValidatedCreationRecoveryPair() = default;
        bool m_ready = false;
        Domain::Types::Hash m_intentFullEncodedBlake3;
        Domain::Types::Hash m_stageFullEncodedBlake3;
    };

    struct CreationRecoveryIntentResult final
    {
        std::optional<CreationRecoveryIntentRecord> Record;
        std::optional<CreationRecoveryFailure> Failure;
        [[nodiscard]] bool Succeeded() const noexcept
        { return Record.has_value() && Record->IsReady() && !Failure; }
    };
    struct CreationRecoveryStageResult final
    {
        std::optional<CreationRecoveryStageRecord> Record;
        std::optional<CreationRecoveryFailure> Failure;
        [[nodiscard]] bool Succeeded() const noexcept
        { return Record.has_value() && Record->IsReady() && !Failure; }
    };
    struct CreationRecoveryIntentDecodeResult final
    {
        std::optional<CreationRecoveryIntentRecord> Record;
        std::optional<CreationRecoveryFailure> Failure;
        [[nodiscard]] bool Succeeded() const noexcept
        { return Record.has_value() && Record->IsReady() && !Failure; }
    };
    struct CreationRecoveryStageDecodeResult final
    {
        std::optional<CreationRecoveryStageRecord> Record;
        std::optional<CreationRecoveryFailure> Failure;
        [[nodiscard]] bool Succeeded() const noexcept
        { return Record.has_value() && Record->IsReady() && !Failure; }
    };
    struct CreationRecoveryPairResult final
    {
        std::optional<ValidatedCreationRecoveryPair> Pair;
        std::optional<CreationRecoveryFailure> Failure;
        [[nodiscard]] bool Succeeded() const noexcept
        { return Pair.has_value() && Pair->IsReady() && !Failure; }
    };

    struct CreationRecoveryStageObservation final
    {
        // Caller supplied, unverified values. This records an observation claim.
        // PhysicalId is borrowed and must remain stable through the call.
        std::string_view PhysicalId;
        std::uint64_t Size = 0;
        Domain::Types::Hash RawBlake3;
    };

    // Pure codec only. It performs no filesystem access, publication, staging,
    // installation, inspection or removal. Hashes are integrity/content
    // fingerprints, not authentication, approval, authorship or authority.
    class CreationRecoveryCodec final
    {
    public:
        static constexpr std::uint32_t CurrentVersion = 1;
        static constexpr std::size_t HeaderBytes = 24;
        static constexpr std::size_t TrailerBytes = Domain::Types::Hash::Size;
        [[nodiscard]] static bool LimitsAreValid(const CreationRecoveryLimits& limits) noexcept;

        // The journal-directory physical ID is an explicitly unverified claim.
        // String views are borrowed only for the duration of each call and
        // must remain stable during that call; no caller view is retained.
        [[nodiscard]] CreationRecoveryIntentResult PrepareIntent(
            const PreparedExactFileCreationIntent& intent,
            std::uint64_t operationId,
            std::string_view journalDirectoryPhysicalId,
            const CreationRecoveryLimits& limits = {}) const;

        [[nodiscard]] CreationRecoveryIntentDecodeResult DecodeIntent(
            std::span<const std::byte> encoded,
            const CreationRecoveryLimits& limits = {}) const;

        [[nodiscard]] CreationRecoveryStageResult PrepareStageRecord(
            const CreationRecoveryIntentRecord& intent,
            const CreationRecoveryStageObservation& stage,
            const CreationRecoveryLimits& limits = {}) const;

        [[nodiscard]] CreationRecoveryStageDecodeResult DecodeStageRecord(
            std::span<const std::byte> encoded,
            const CreationRecoveryLimits& limits = {}) const;

        [[nodiscard]] CreationRecoveryPairResult ValidatePair(
            const CreationRecoveryIntentRecord& intent,
            const CreationRecoveryStageRecord& stage,
            const CreationRecoveryLimits& limits = {}) const;
    };
}
