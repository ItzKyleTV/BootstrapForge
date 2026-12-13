#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/Detail/CanonicalReplacementPathOrder.hpp>

#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactByteReplacementPreparation.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <set>
#include <utility>

namespace BootstrapForge::Infrastructure::Generation
{
    namespace
    {
        using BootstrapForge::Domain::Types::Hash;
        using BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher;

        constexpr std::array<std::byte, 8> JournalMagic{
            static_cast<std::byte>('B'), static_cast<std::byte>('F'),
            static_cast<std::byte>('R'), static_cast<std::byte>('J'),
            static_cast<std::byte>('N'), static_cast<std::byte>('L'),
            static_cast<std::byte>('\r'), static_cast<std::byte>('\n')};
        constexpr std::size_t IntegrityBytes = Hash::Size;
        constexpr std::size_t FixedHeaderBytes = JournalMagic.size() + 4 + 4 + 4;
        constexpr std::size_t MinimumEntryBytes = 4 + 1 + 8 + 8 + Hash::Size + Hash::Size;

        RecoveryJournalFailure Failure(
            RecoveryJournalErrorCode code,
            std::string message,
            std::optional<std::size_t> entryIndex = std::nullopt)
        {
            return RecoveryJournalFailure{code, std::move(message), entryIndex, std::nullopt};
        }

        bool AddWithinLimit(
            std::size_t& total,
            std::size_t amount,
            std::size_t limit)
        {
            if (amount > std::numeric_limits<std::size_t>::max() - total ||
                amount > limit - std::min(total, limit))
            {
                return false;
            }
            total += amount;
            return true;
        }

        bool IsValidUtf8(std::string_view value, bool rejectNul = true)
        {
            std::size_t index = 0;
            while (index < value.size())
            {
                const auto first = static_cast<unsigned char>(value[index]);
                if (first <= 0x7f)
                {
                    if (rejectNul && first == 0)
                    {
                        return false;
                    }
                    ++index;
                    continue;
                }

                std::size_t continuationCount = 0;
                std::uint32_t codepoint = 0;
                if (first >= 0xc2 && first <= 0xdf)
                {
                    continuationCount = 1;
                    codepoint = first & 0x1f;
                }
                else if (first >= 0xe0 && first <= 0xef)
                {
                    continuationCount = 2;
                    codepoint = first & 0x0f;
                }
                else if (first >= 0xf0 && first <= 0xf4)
                {
                    continuationCount = 3;
                    codepoint = first & 0x07;
                }
                else
                {
                    return false;
                }
                if (continuationCount > value.size() - index - 1)
                {
                    return false;
                }
                for (std::size_t offset = 1; offset <= continuationCount; ++offset)
                {
                    const auto next = static_cast<unsigned char>(value[index + offset]);
                    if ((next & 0xc0) != 0x80)
                    {
                        return false;
                    }
                    codepoint = (codepoint << 6) | (next & 0x3f);
                }
                if ((continuationCount == 1 && codepoint < 0x80) ||
                    (continuationCount == 2 && codepoint < 0x800) ||
                    (continuationCount == 3 && codepoint < 0x10000) ||
                    (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
                    codepoint > 0x10ffff)
                {
                    return false;
                }
                index += continuationCount + 1;
            }
            return true;
        }

        char LowerAscii(unsigned char value)
        {
            return static_cast<char>(value >= 'A' && value <= 'Z'
                ? value + ('a' - 'A') : value);
        }

        bool IsCanonicalReplacementOrder(std::string_view previous, std::string_view current)
        {
            return Detail::CompareCanonicalReplacementPaths(previous, current) < 0;
        }

        bool IsReservedWindowsName(std::string_view component)
        {
            const auto dot = component.find('.');
            auto base = component.substr(0, dot);
            while (!base.empty() && base.back() == ' ')
            {
                base.remove_suffix(1);
            }
            std::string stem(base);
            std::transform(stem.begin(), stem.end(), stem.begin(), LowerAscii);
            if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                stem == "conin$" || stem == "conout$" || stem == "clock$")
            {
                return true;
            }
            return stem.size() == 4 &&
                (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem[3] >= '1' && stem[3] <= '9';
        }

        bool IsSafeNormalizedPath(std::string_view path)
        {
            if (path.empty() || path.size() > 4096 || path.front() == '/' ||
                path.find('\\') != std::string_view::npos ||
                !IsValidUtf8(path))
            {
                return false;
            }

            std::size_t componentStart = 0;
            while (componentStart < path.size())
            {
                const std::size_t separator = path.find('/', componentStart);
                const std::size_t componentEnd = separator == std::string_view::npos
                    ? path.size() : separator;
                const auto component = path.substr(componentStart, componentEnd - componentStart);
                if (component.empty() || component.size() > 255 ||
                    component == "." || component == ".." ||
                    component.front() == ' ' || component.back() == '.' || component.back() == ' ' ||
                    IsReservedWindowsName(component))
                {
                    return false;
                }
                for (const unsigned char value : component)
                {
                    // v1 recovery is intentionally limited to portable printable
                    // ASCII paths until physical Unicode identity can be verified.
                    if (value < 32 || value >= 127 || value == '<' || value == '>' || value == ':' ||
                        value == '"' || value == '|' || value == '?' || value == '*')
                    {
                        return false;
                    }
                }
                if (separator == std::string_view::npos)
                {
                    break;
                }
                componentStart = separator + 1;
            }
            return path.back() != '/';
        }

        std::string PathKey(std::string_view path)
        {
            std::string key(path);
            std::transform(key.begin(), key.end(), key.begin(), LowerAscii);
            return key;
        }

        bool RegisterDestination(std::set<std::string>& destinations,
            std::string_view path)
        {
            const auto key = PathKey(path);
            if (destinations.contains(key))
            {
                return false;
            }
            // A file cannot simultaneously be a parent directory of another
            // file destination. Check both insertion orders.
            for (auto slash = key.find('/'); slash != std::string::npos;
                slash = key.find('/', slash + 1))
            {
                if (destinations.contains(key.substr(0, slash)))
                {
                    return false;
                }
            }
            const auto prefix = key + '/';
            const auto descendant = destinations.lower_bound(prefix);
            if (descendant != destinations.end() && descendant->starts_with(prefix))
            {
                return false;
            }
            destinations.insert(key);
            return true;
        }

        Hash HashBytes(std::span<const std::byte> bytes)
        {
            return Blake3Hasher{}.Compute(bytes);
        }

        Hash HashString(std::string_view value)
        {
            return HashBytes(std::as_bytes(std::span(value.data(), value.size())));
        }

        bool EqualBytes(std::string_view left, std::string_view right) noexcept
        {
            return left.size() == right.size() &&
                std::equal(left.begin(), left.end(), right.begin());
        }

        bool HashEquals(std::span<const std::byte> bytes, const Hash& hash)
        {
            return bytes.size() == Hash::Size &&
                std::equal(bytes.begin(), bytes.end(), hash.Bytes().begin());
        }

        void AppendU32(std::vector<std::byte>& output, std::uint32_t value)
        {
            for (unsigned int shift = 0; shift < 32; shift += 8)
            {
                output.push_back(static_cast<std::byte>((value >> shift) & 0xff));
            }
        }

        void AppendU64(std::vector<std::byte>& output, std::uint64_t value)
        {
            for (unsigned int shift = 0; shift < 64; shift += 8)
            {
                output.push_back(static_cast<std::byte>((value >> shift) & 0xff));
            }
        }

        void AppendBytes(std::vector<std::byte>& output, std::string_view value)
        {
            const auto bytes = std::as_bytes(std::span(value.data(), value.size()));
            output.insert(output.end(), bytes.begin(), bytes.end());
        }

        void AppendBytes(std::vector<std::byte>& output, std::span<const std::byte> value)
        {
            output.insert(output.end(), value.begin(), value.end());
        }

        struct EntryView
        {
            std::string_view RelativePath;
            std::span<const std::byte> OriginalBytes;
            std::span<const std::byte> ProposedBytes;
        };

        class Reader final
        {
        public:
            explicit Reader(std::span<const std::byte> source) : m_source(source) {}

            [[nodiscard]] std::size_t Remaining() const noexcept
            {
                return m_source.size() - m_offset;
            }

            [[nodiscard]] std::size_t Offset() const noexcept { return m_offset; }

            bool ReadU32(std::uint32_t& value)
            {
                if (Remaining() < 4)
                {
                    return false;
                }
                value = 0;
                for (unsigned int shift = 0; shift < 32; shift += 8)
                {
                    value |= static_cast<std::uint32_t>(
                        std::to_integer<unsigned int>(m_source[m_offset++])) << shift;
                }
                return true;
            }

            bool ReadU64(std::uint64_t& value)
            {
                if (Remaining() < 8)
                {
                    return false;
                }
                value = 0;
                for (unsigned int shift = 0; shift < 64; shift += 8)
                {
                    value |= static_cast<std::uint64_t>(
                        std::to_integer<unsigned int>(m_source[m_offset++])) << shift;
                }
                return true;
            }

            bool ReadBytes(std::uint64_t length, std::span<const std::byte>& value)
            {
                if (length > Remaining() ||
                    length > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
                {
                    return false;
                }
                const auto size = static_cast<std::size_t>(length);
                value = m_source.subspan(m_offset, size);
                m_offset += size;
                return true;
            }

            bool ReadByteSpan(std::size_t length, std::span<const std::byte>& value)
            {
                return ReadBytes(static_cast<std::uint64_t>(length), value);
            }

        private:
            std::span<const std::byte> m_source;
            std::size_t m_offset = 0;
        };

        std::string_view AsString(std::span<const std::byte> bytes)
        {
            return std::string_view(
                reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }

        std::optional<RecoveryJournalFailure> ValidateRecordFields(
            std::uint32_t version,
            std::string_view workspaceIdentity,
            const std::vector<RecoveryJournalEntry>& entries,
            const RecoveryJournalLimits& limits,
            std::size_t& snapshotBytes,
            std::size_t& payloadBytes)
        {
            if (version != RecoveryJournalRecord::CurrentVersion)
            {
                return Failure(RecoveryJournalErrorCode::UnsupportedVersion,
                    "The recovery journal record version is unsupported.");
            }
            if (workspaceIdentity.empty() || !IsValidUtf8(workspaceIdentity))
            {
                return Failure(RecoveryJournalErrorCode::InvalidWorkspaceIdentity,
                    "Workspace identity must be non-empty valid UTF-8 without NUL bytes.");
            }
            if (entries.empty())
            {
                return Failure(RecoveryJournalErrorCode::InvalidRecord,
                    "A recovery journal record must contain at least one edit.");
            }
            if (entries.size() > limits.MaxEntries ||
                entries.size() > std::numeric_limits<std::uint32_t>::max())
            {
                return Failure(RecoveryJournalErrorCode::EntryLimitExceeded,
                    "The recovery record exceeds the configured entry count limit.");
            }
            if (workspaceIdentity.size() > std::numeric_limits<std::uint32_t>::max())
            {
                return Failure(RecoveryJournalErrorCode::EncodedLimitExceeded,
                    "Workspace identity is too large to encode.");
            }

            std::size_t encodedSize = FixedHeaderBytes + IntegrityBytes;
            if (!AddWithinLimit(encodedSize, workspaceIdentity.size(), limits.MaxEncodedBytes))
            {
                return Failure(RecoveryJournalErrorCode::EncodedLimitExceeded,
                    "The recovery record exceeds the configured encoded-byte limit.");
            }
            snapshotBytes = 0;
            std::set<std::string> destinations;
            for (std::size_t index = 0; index < entries.size(); ++index)
            {
                const auto& entry = entries[index];
                if (entry.RelativePath().size() > std::numeric_limits<std::uint32_t>::max() ||
                    !IsSafeNormalizedPath(entry.RelativePath()))
                {
                    return Failure(RecoveryJournalErrorCode::InvalidPath,
                        "A recovery record path is unsafe or not normalized.", index);
                }
                if (!RegisterDestination(destinations, entry.RelativePath()))
                {
                    return Failure(RecoveryJournalErrorCode::DuplicateDestination,
                        "The recovery record contains duplicate or overlapping normalized destinations.", index);
                }

                const std::size_t originalSize = entry.OriginalBytes().size();
                const std::size_t proposedSize = entry.ProposedBytes().size();
                if (snapshotBytes > limits.MaxSnapshotBytes ||
                    originalSize > limits.MaxSnapshotBytes - snapshotBytes)
                {
                    return Failure(RecoveryJournalErrorCode::SnapshotLimitExceeded,
                        "The recovery record exceeds the configured snapshot-byte limit.", index);
                }
                snapshotBytes += originalSize;
                if (proposedSize > limits.MaxSnapshotBytes - snapshotBytes)
                {
                    return Failure(RecoveryJournalErrorCode::SnapshotLimitExceeded,
                        "The recovery record exceeds the configured snapshot-byte limit.", index);
                }
                snapshotBytes += proposedSize;

                if (!AddWithinLimit(encodedSize, 4, limits.MaxEncodedBytes) ||
                    !AddWithinLimit(encodedSize, entry.RelativePath().size(), limits.MaxEncodedBytes) ||
                    !AddWithinLimit(encodedSize, 8 + 8 + Hash::Size + Hash::Size,
                        limits.MaxEncodedBytes) ||
                    !AddWithinLimit(encodedSize, originalSize, limits.MaxEncodedBytes) ||
                    !AddWithinLimit(encodedSize, proposedSize, limits.MaxEncodedBytes))
                {
                    return Failure(RecoveryJournalErrorCode::EncodedLimitExceeded,
                        "The recovery record exceeds the configured encoded-byte limit.", index);
                }

                const auto originalHash = Hash::FromHex(entry.OriginalBlake3());
                const auto proposedHash = Hash::FromHex(entry.ProposedBlake3());
                if (!originalHash || *originalHash != HashString(entry.OriginalBytes()) ||
                    !proposedHash || *proposedHash != HashString(entry.ProposedBytes()))
                {
                    return Failure(RecoveryJournalErrorCode::ContentFingerprintMismatch,
                        "A file snapshot does not match its raw BLAKE3 fingerprint.", index);
                }
            }
            payloadBytes = encodedSize - IntegrityBytes;
            return std::nullopt;
        }

        std::optional<RecoveryJournalFailure> BuildPayload(
            std::uint32_t version,
            std::string_view workspaceIdentity,
            const std::vector<RecoveryJournalEntry>& entries,
            const RecoveryJournalLimits& limits,
            std::vector<std::byte>& payload)
        {
            std::size_t snapshotBytes = 0;
            std::size_t payloadBytes = 0;
            if (auto failure = ValidateRecordFields(version, workspaceIdentity,
                    entries, limits, snapshotBytes, payloadBytes))
            {
                return failure;
            }

            payload.clear();
            // Reserve the trailer too so appending it cannot allocate a second
            // encoded buffer after the bounded payload has been constructed.
            payload.reserve(payloadBytes + IntegrityBytes);
            AppendBytes(payload, JournalMagic);
            AppendU32(payload, version);
            AppendU32(payload, static_cast<std::uint32_t>(workspaceIdentity.size()));
            AppendBytes(payload, workspaceIdentity);
            AppendU32(payload, static_cast<std::uint32_t>(entries.size()));
            for (const auto& entry : entries)
            {
                AppendU32(payload, static_cast<std::uint32_t>(entry.RelativePath().size()));
                AppendBytes(payload, entry.RelativePath());
                AppendU64(payload, static_cast<std::uint64_t>(entry.OriginalBytes().size()));
                AppendU64(payload, static_cast<std::uint64_t>(entry.ProposedBytes().size()));
                AppendBytes(payload, Hash::FromHex(entry.OriginalBlake3())->Bytes());
                AppendBytes(payload, Hash::FromHex(entry.ProposedBlake3())->Bytes());
                AppendBytes(payload, entry.OriginalBytes());
                AppendBytes(payload, entry.ProposedBytes());
            }
            return std::nullopt;
        }

        RecoveryJournalEncodingResult FinishEncoding(
            std::vector<std::byte> payload,
            const Hash& integrity,
            const RecoveryJournalLimits& limits)
        {
            RecoveryJournalEncodingResult result;
            if (payload.size() > limits.MaxEncodedBytes -
                    std::min(IntegrityBytes, limits.MaxEncodedBytes))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::EncodedLimitExceeded,
                    "The encoded record exceeds the configured byte limit.");
                return result;
            }
            result.Bytes = std::move(payload);
            AppendBytes(result.Bytes, integrity.Bytes());
            return result;
        }

        std::string Utf8Path(const std::filesystem::path& path)
        {
            const auto value = path.generic_u8string();
            return std::string(reinterpret_cast<const char*>(value.data()), value.size());
        }
    }

    RecoveryJournalEntry::RecoveryJournalEntry(
        std::string relativePath,
        std::string originalBytes,
        std::string proposedBytes,
        std::string originalBlake3,
        std::string proposedBlake3)
        : m_relativePath(std::move(relativePath)),
          m_originalBytes(std::move(originalBytes)),
          m_proposedBytes(std::move(proposedBytes)),
          m_originalBlake3(std::move(originalBlake3)),
          m_proposedBlake3(std::move(proposedBlake3))
    {
    }

    RecoveryJournalRecord::RecoveryJournalRecord(
        std::uint32_t version,
        std::string workspaceIdentity,
        std::vector<RecoveryJournalEntry> entries,
        std::string integrityBlake3)
        : m_version(version),
          m_workspaceIdentity(std::move(workspaceIdentity)),
          m_entries(std::move(entries)),
          m_integrityBlake3(std::move(integrityBlake3))
    {
    }

    RecoveryJournalReplacementTargetEvidence::RecoveryJournalReplacementTargetEvidence(
        std::string relativePath,
        std::string desiredLogicalId,
        std::string observedPhysicalId,
        std::uint64_t beforeSize,
        Domain::Types::Hash beforeBlake3,
        std::uint64_t afterSize,
        Domain::Types::Hash afterBlake3,
        bool isNoOp)
        : m_relativePath(std::move(relativePath)),
          m_desiredLogicalId(std::move(desiredLogicalId)),
          m_observedPhysicalId(std::move(observedPhysicalId)),
          m_beforeSize(beforeSize),
          m_beforeBlake3(std::move(beforeBlake3)),
          m_afterSize(afterSize),
          m_afterBlake3(std::move(afterBlake3)),
          m_isNoOp(isNoOp)
    {
    }

    void PreparedRecoveryJournalReplacement::Invalidate() noexcept
    {
        m_ready = false;
        m_disposition = RecoveryJournalReplacementDisposition::Invalid;
        m_record.reset();
        m_provenance.reset();
        m_encodedBytesRequired = 0;
        m_encodedBytesBlake3.reset();
    }

    PreparedRecoveryJournalReplacement::PreparedRecoveryJournalReplacement(
        PreparedRecoveryJournalReplacement&& other) noexcept
        : m_ready(other.m_ready),
          m_disposition(other.m_disposition),
          m_record(std::move(other.m_record)),
          m_provenance(std::move(other.m_provenance)),
          m_encodedBytesRequired(other.m_encodedBytesRequired),
          m_encodedBytesBlake3(std::move(other.m_encodedBytesBlake3))
    {
        other.Invalidate();
    }

    PreparedRecoveryJournalReplacement& PreparedRecoveryJournalReplacement::operator=(
        PreparedRecoveryJournalReplacement&& other) noexcept
    {
        if (this == &other) return *this;
        Invalidate();
        m_ready = other.m_ready;
        m_disposition = other.m_disposition;
        m_record = std::move(other.m_record);
        m_provenance = std::move(other.m_provenance);
        m_encodedBytesRequired = other.m_encodedBytesRequired;
        m_encodedBytesBlake3 = std::move(other.m_encodedBytesBlake3);
        other.Invalidate();
        return *this;
    }

    bool PreparedRecoveryJournalReplacement::IsReady() const noexcept
    {
        if (!m_ready || !m_provenance) return false;
        const auto& provenance = *m_provenance;
        if (provenance.OperationKind() !=
            ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes)
        {
            return false;
        }
        if (m_disposition == RecoveryJournalReplacementDisposition::RecordReady)
        {
            return m_record.has_value() && !m_record->Entries().empty() &&
                m_record->Entries().size() == provenance.ChangedEntryCount() &&
                provenance.Targets().size() == provenance.ChangedEntryCount() +
                    provenance.NoOpEntryCount() &&
                m_record->WorkspaceIdentity() == provenance.JournalWorkspaceIdentityCandidate() &&
                m_encodedBytesRequired >= FixedHeaderBytes + IntegrityBytes &&
                m_encodedBytesBlake3.has_value();
        }
        if (m_disposition == RecoveryJournalReplacementDisposition::NotRequired)
        {
            return !m_record && provenance.ChangedEntryCount() == 0 &&
                provenance.NoOpEntryCount() > 0 &&
                provenance.Targets().size() == provenance.NoOpEntryCount() &&
                m_encodedBytesRequired == 0 && !m_encodedBytesBlake3;
        }
        return false;
    }

    RecoveryJournalPreparationResult RecoveryJournalCodec::PrepareRecord(
        const Application::Generation::GenerationPlan& plan,
        const GenerationPreviewReport& preview,
        std::string_view workspaceIdentity,
        const RecoveryJournalLimits& limits)
    {
        RecoveryJournalPreparationResult result;
        if (workspaceIdentity.empty() || !IsValidUtf8(workspaceIdentity))
        {
            result.Failure = Failure(
                RecoveryJournalErrorCode::InvalidWorkspaceIdentity,
                "Workspace identity must be non-empty valid UTF-8 without NUL bytes.");
            return result;
        }
        if (plan.Entries().size() > limits.MaxEntries)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::EntryLimitExceeded,
                "The recovery record exceeds the configured entry count limit.");
            return result;
        }
        std::size_t minimumEncodedBytes = FixedHeaderBytes + IntegrityBytes;
        if (workspaceIdentity.size() > std::numeric_limits<std::uint32_t>::max() ||
            !AddWithinLimit(minimumEncodedBytes, workspaceIdentity.size(),
                limits.MaxEncodedBytes))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::EncodedLimitExceeded,
                "Workspace context exceeds the configured encoded-byte limit.");
            return result;
        }

        GenerationExecutor executor;
        auto preparation = executor.PrepareEditBatch(
            plan, preview, limits.MaxSnapshotBytes);
        if (!preparation.Ready || preparation.Failure)
        {
            auto failure = Failure(
                RecoveryJournalErrorCode::PreparationFailed,
                preparation.Failure
                    ? preparation.Failure->Message
                    : "Edit preparation did not produce a ready batch.",
                preparation.Failure ? preparation.Failure->EntryIndex : std::nullopt);
            failure.PreparationFailure = preparation.Failure;
            result.Failure = std::move(failure);
            return result;
        }
        if (preparation.Files.size() > limits.MaxEntries)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::EntryLimitExceeded,
                "The recovery record exceeds the configured entry count limit.");
            return result;
        }

        std::vector<RecoveryJournalEntry> entries;
        entries.reserve(preparation.Files.size());
        for (auto& file : preparation.Files)
        {
            entries.push_back(RecoveryJournalEntry(
                Utf8Path(file.RelativePath),
                std::move(file.OriginalContent),
                std::move(file.ProposedContent),
                std::move(file.OriginalBlake3),
                std::move(file.ProposedBlake3)));
        }

        const std::string identity(workspaceIdentity);
        std::vector<std::byte> payload;
        if (auto failure = BuildPayload(RecoveryJournalRecord::CurrentVersion,
                identity, entries, limits, payload))
        {
            result.Failure = std::move(failure);
            return result;
        }
        const std::string integrity = HashBytes(
            std::span<const std::byte>(payload.data(), payload.size())).ToHex();
        result.Record = RecoveryJournalRecord(
            RecoveryJournalRecord::CurrentVersion,
            identity,
            std::move(entries),
            integrity);
        return result;
    }

    RecoveryJournalReplacementPreparationResult RecoveryJournalCodec::PrepareReplacementBatchRecord(
        const PreparedExactByteReplacementBatch& batch,
        const RecoveryJournalLimits& limits)
    {
        RecoveryJournalReplacementPreparationResult result;
        const auto fail = [&](RecoveryJournalErrorCode code, std::string message,
            std::optional<std::size_t> index = std::nullopt)
        {
            RecoveryJournalReplacementPreparationResult failed;
            failed.Failure = Failure(code, std::move(message), index);
            return failed;
        };

        try
        {
            if (!batch.IsReady() || !batch.BatchIdentity() ||
                batch.OperationKind() != ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes)
            {
                return fail(RecoveryJournalErrorCode::InvalidReplacementEvidence,
                    "A ready typed exact-byte replacement batch is required.");
            }

            const auto& d1Limits = batch.Limits();
            const auto& binding = batch.Binding();
            const auto& entries = batch.Entries();
            if (entries.empty() || entries.size() > 4096 ||
                entries.size() > d1Limits.Journal.MaxEntries ||
                d1Limits.Journal.MaxEntries == 0 || d1Limits.Journal.MaxEntries > 4096 ||
                d1Limits.Journal.MaxSnapshotBytes > 48u * 1024u * 1024u ||
                d1Limits.Journal.MaxEncodedBytes > 64u * 1024u * 1024u ||
                batch.MetadataBytes() > d1Limits.MaxMetadataBytes ||
                batch.CanonicalIdentityBytes() > d1Limits.MaxCanonicalBytes ||
                batch.ProcessedInputBytes() > d1Limits.MaxInputBytes ||
                batch.RetainedSnapshotBytes() > d1Limits.Journal.MaxSnapshotBytes ||
                binding.JournalWorkspaceIdentityCandidate.empty() ||
                binding.JournalWorkspaceIdentityCandidate.size() > d1Limits.MaxWorkspaceIdentityBytes ||
                !IsValidUtf8(binding.JournalWorkspaceIdentityCandidate) ||
                binding.C2RootIdentity.Version.empty() ||
                binding.C2RootIdentity.CanonicalPath.empty() ||
                binding.C2RootIdentity.PhysicalId.empty() ||
                binding.C2FingerprintVersion.empty() || binding.ScanPolicyVersion.empty())
            {
                return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                    "The prepared batch has inconsistent binding metadata or recorded limits.");
            }

            constexpr std::size_t HardMaxMetadataBytes = 24u * 1024u * 1024u;
            if (batch.MetadataBytes() > HardMaxMetadataBytes)
            {
                return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                    "The prepared batch exceeds the bounded metadata budget.");
            }

            std::size_t changedCount = 0;
            std::size_t noOpCount = 0;
            std::size_t snapshotBytes = 0;
            std::set<std::string> destinations;
            std::string_view previousPath;
            bool havePreviousPath = false;
            for (std::size_t index = 0; index < entries.size(); ++index)
            {
                const auto& entry = entries[index];
                const auto path = std::string_view(entry.RelativePath());
                if (!IsSafeNormalizedPath(path) || path.size() > d1Limits.MaxPathBytes)
                {
                    return fail(RecoveryJournalErrorCode::InvalidPath,
                        "A prepared replacement path is unsafe or exceeds its recorded path limit.", index);
                }
                if (havePreviousPath && !IsCanonicalReplacementOrder(previousPath, path))
                {
                    return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                        "Prepared replacement entries are not in canonical path order.", index);
                }
                previousPath = path;
                havePreviousPath = true;
                if (!RegisterDestination(destinations, path))
                {
                    return fail(RecoveryJournalErrorCode::DuplicateDestination,
                        "The prepared batch contains duplicate or overlapping destinations.", index);
                }
                if (entry.ObservedKind() != Domain::Models::ResourceKind::File ||
                    entry.DesiredLogicalId().empty() || entry.ObservedPhysicalId().empty() ||
                    entry.DesiredLogicalId().size() > d1Limits.MaxLogicalIdBytes ||
                    entry.BeforeSize() > d1Limits.MaxFileBytes || entry.AfterSize() > d1Limits.MaxFileBytes)
                {
                    return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                        "A prepared replacement has unsupported or inconsistent target metadata.", index);
                }

                if (entry.IsNoOp())
                {
                    ++noOpCount;
                    if (entry.BeforeBytes() || entry.AfterBytes() ||
                        entry.BeforeSize() != entry.AfterSize() ||
                        entry.BeforeBlake3() != entry.AfterBlake3())
                    {
                        return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                            "A no-op entry must have equal before/after metadata and no retained snapshots.", index);
                    }
                    continue;
                }

                ++changedCount;
                if (!entry.BeforeBytes() || !entry.AfterBytes() ||
                    entry.BeforeBytes()->size() != entry.BeforeSize() ||
                    entry.AfterBytes()->size() != entry.AfterSize() ||
                    EqualBytes(*entry.BeforeBytes(), *entry.AfterBytes()))
                {
                    return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                        "A changed entry must own distinct exact before and after snapshots.", index);
                }
                if (HashString(*entry.BeforeBytes()) != entry.BeforeBlake3() ||
                    HashString(*entry.AfterBytes()) != entry.AfterBlake3())
                {
                    return fail(RecoveryJournalErrorCode::ContentFingerprintMismatch,
                        "A prepared replacement snapshot does not match its raw BLAKE3 value.", index);
                }
                if (!AddWithinLimit(snapshotBytes, entry.BeforeBytes()->size(), 48u * 1024u * 1024u) ||
                    !AddWithinLimit(snapshotBytes, entry.AfterBytes()->size(), 48u * 1024u * 1024u))
                {
                    return fail(RecoveryJournalErrorCode::SnapshotLimitExceeded,
                        "The changed snapshots exceed the hard v1 combined payload limit.", index);
                }
            }

            if (changedCount != batch.ChangedEntryCount() || noOpCount != batch.NoOpEntryCount() ||
                changedCount + noOpCount != entries.size() ||
                batch.HasChanges() != (changedCount != 0) ||
                batch.RetainedSnapshotBytes() != snapshotBytes ||
                (changedCount == 0 && batch.EncodedJournalBytesRequired() != 0))
            {
                return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                    "Prepared batch counts or retained-byte metrics do not match its entries.");
            }

            RecoveryJournalReplacementProvenance provenance;
            provenance.m_operationKind = batch.OperationKind();
            provenance.m_batchIdentity = *batch.BatchIdentity();
            provenance.m_journalWorkspaceIdentityCandidate = binding.JournalWorkspaceIdentityCandidate;
            provenance.m_c2RootIdentityVersion = binding.C2RootIdentity.Version;
            provenance.m_c2CanonicalRootPath = binding.C2RootIdentity.CanonicalPath;
            provenance.m_c2RootPhysicalId = binding.C2RootIdentity.PhysicalId;
            provenance.m_rawManifestHash = binding.RawManifestHash;
            provenance.m_c2SemanticFingerprint = binding.C2SemanticFingerprint;
            provenance.m_c2FingerprintVersion = binding.C2FingerprintVersion;
            provenance.m_scanPolicyVersion = binding.ScanPolicyVersion;
            provenance.m_changedEntryCount = changedCount;
            provenance.m_noOpEntryCount = noOpCount;
            provenance.m_targets.reserve(entries.size());
            for (const auto& entry : entries)
            {
                RecoveryJournalReplacementTargetEvidence target(
                    entry.RelativePath(), entry.DesiredLogicalId(), entry.ObservedPhysicalId(),
                    entry.BeforeSize(), entry.BeforeBlake3(), entry.AfterSize(), entry.AfterBlake3(),
                    entry.IsNoOp());
                provenance.m_targets.push_back(std::move(target));
            }

            PreparedRecoveryJournalReplacement prepared;
            prepared.m_provenance = std::move(provenance);
            if (changedCount == 0)
            {
                prepared.m_disposition = RecoveryJournalReplacementDisposition::NotRequired;
                prepared.m_encodedBytesRequired = 0;
                prepared.m_ready = true;
                result.Prepared.emplace(std::move(prepared));
                return result;
            }

            const RecoveryJournalLimits effectiveLimits{
                std::min({limits.MaxEncodedBytes, d1Limits.Journal.MaxEncodedBytes,
                    static_cast<std::size_t>(64u * 1024u * 1024u)}),
                std::min({limits.MaxSnapshotBytes, d1Limits.Journal.MaxSnapshotBytes,
                    static_cast<std::size_t>(48u * 1024u * 1024u)}),
                std::min({limits.MaxEntries, d1Limits.Journal.MaxEntries,
                    static_cast<std::size_t>(4096)})};

            if (changedCount > effectiveLimits.MaxEntries)
            {
                return fail(RecoveryJournalErrorCode::EntryLimitExceeded,
                    "The changed replacement entries exceed the effective codec entry limit.");
            }
            if (snapshotBytes > effectiveLimits.MaxSnapshotBytes)
            {
                return fail(RecoveryJournalErrorCode::SnapshotLimitExceeded,
                    "The changed replacement snapshots exceed the effective codec payload limit.");
            }

            std::size_t expectedEncodedBytes = FixedHeaderBytes;
            if (!AddWithinLimit(expectedEncodedBytes,
                    binding.JournalWorkspaceIdentityCandidate.size(),
                    std::numeric_limits<std::size_t>::max()) ||
                !AddWithinLimit(expectedEncodedBytes, IntegrityBytes,
                    std::numeric_limits<std::size_t>::max()))
            {
                return fail(RecoveryJournalErrorCode::EncodedLimitExceeded,
                    "The encoded replacement size overflows the platform size type.");
            }
            for (const auto& entry : entries)
            {
                if (entry.IsNoOp()) continue;
                if (!AddWithinLimit(expectedEncodedBytes, 4, std::numeric_limits<std::size_t>::max()) ||
                    !AddWithinLimit(expectedEncodedBytes, entry.RelativePath().size(),
                        std::numeric_limits<std::size_t>::max()) ||
                    !AddWithinLimit(expectedEncodedBytes, 8 + 8 + Hash::Size + Hash::Size,
                        std::numeric_limits<std::size_t>::max()) ||
                    !AddWithinLimit(expectedEncodedBytes, entry.BeforeBytes()->size(),
                        std::numeric_limits<std::size_t>::max()) ||
                    !AddWithinLimit(expectedEncodedBytes, entry.AfterBytes()->size(),
                        std::numeric_limits<std::size_t>::max()))
                {
                    return fail(RecoveryJournalErrorCode::EncodedLimitExceeded,
                        "The encoded replacement size overflows the platform size type.");
                }
            }
            if (expectedEncodedBytes > effectiveLimits.MaxEncodedBytes)
            {
                return fail(RecoveryJournalErrorCode::EncodedLimitExceeded,
                    "The encoded replacement record exceeds the effective codec byte limit.");
            }
            if (expectedEncodedBytes != batch.EncodedJournalBytesRequired())
            {
                return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                    "The D1 encoded-byte measurement does not match v1 record framing.");
            }

            std::vector<RecoveryJournalEntry> recordEntries;
            recordEntries.reserve(changedCount);
            for (const auto& entry : entries)
            {
                if (entry.IsNoOp()) continue;
                recordEntries.push_back(RecoveryJournalEntry(
                    entry.RelativePath(), *entry.BeforeBytes(), *entry.AfterBytes(),
                    entry.BeforeBlake3().ToHex(), entry.AfterBlake3().ToHex()));
            }

            std::optional<RecoveryJournalRecord> preparedRecord;
            std::vector<std::byte> payload;
            Hash payloadIntegrity;
            {
                if (auto failure = BuildPayload(RecoveryJournalRecord::CurrentVersion,
                        binding.JournalWorkspaceIdentityCandidate, recordEntries,
                        effectiveLimits, payload))
                {
                    result.Failure = std::move(failure);
                    return result;
                }
                payloadIntegrity = HashBytes(
                    std::span<const std::byte>(payload.data(), payload.size()));
                preparedRecord = RecoveryJournalRecord(RecoveryJournalRecord::CurrentVersion,
                    binding.JournalWorkspaceIdentityCandidate, std::move(recordEntries), payloadIntegrity.ToHex());
            }

            auto encoded = FinishEncoding(std::move(payload), payloadIntegrity, effectiveLimits);
            if (!encoded.Succeeded())
            {
                result.Failure = std::move(encoded.Failure);
                return result;
            }
            if (encoded.Bytes.size() != expectedEncodedBytes)
            {
                return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                    "The codec output size differs from the checked v1 framing measurement.");
            }

            const Domain::Types::Hash encodedHash = HashBytes(
                std::span<const std::byte>(encoded.Bytes.data(), encoded.Bytes.size()));
            prepared.m_record = std::move(preparedRecord);
            prepared.m_disposition = RecoveryJournalReplacementDisposition::RecordReady;
            prepared.m_encodedBytesRequired = encoded.Bytes.size();
            prepared.m_encodedBytesBlake3 = encodedHash;
            prepared.m_ready = true;
            result.Prepared.emplace(std::move(prepared));
            return result;
        }
        catch (const std::bad_alloc&)
        {
            return fail(RecoveryJournalErrorCode::AllocationFailure,
                "Memory allocation failed within the bounded replacement bridge.");
        }
        catch (...)
        {
            return fail(RecoveryJournalErrorCode::InconsistentReplacementEvidence,
                "The exact-byte replacement batch could not be bridged to a v1 record.");
        }
    }

    RecoveryJournalEncodingResult RecoveryJournalCodec::Encode(
        const RecoveryJournalRecord& record,
        const RecoveryJournalLimits& limits)
    {
        RecoveryJournalEncodingResult result;
        std::vector<std::byte> payload;
        if (auto failure = BuildPayload(record.Version(), record.WorkspaceIdentity(),
                record.Entries(), limits, payload))
        {
            result.Failure = std::move(failure);
            return result;
        }
        const auto payloadSpan = std::span<const std::byte>(payload.data(), payload.size());
        const Hash integrity = HashBytes(payloadSpan);
        if (integrity.ToHex() != record.IntegrityBlake3())
        {
            result.Failure = Failure(
                RecoveryJournalErrorCode::IntegrityFingerprintMismatch,
                "The immutable record integrity fingerprint does not match its contents.");
            return result;
        }
        return FinishEncoding(std::move(payload), integrity, limits);
    }

    RecoveryJournalDecodingResult RecoveryJournalCodec::Decode(
        std::span<const std::byte> encoded,
        const RecoveryJournalLimits& limits)
    {
        RecoveryJournalDecodingResult result;
        if (encoded.size() > limits.MaxEncodedBytes)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::EncodedLimitExceeded,
                "The encoded record exceeds the configured byte limit.");
            return result;
        }
        if (encoded.size() < FixedHeaderBytes + IntegrityBytes)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                "The encoded record is shorter than the minimum journal header.");
            return result;
        }

        const auto payload = encoded.first(encoded.size() - IntegrityBytes);
        const auto storedIntegrity = encoded.last(IntegrityBytes);
        const Hash observedIntegrity = HashBytes(payload);
        if (!HashEquals(storedIntegrity, observedIntegrity))
        {
            result.Failure = Failure(
                RecoveryJournalErrorCode::IntegrityFingerprintMismatch,
                "The record integrity fingerprint does not match its encoded bytes.");
            return result;
        }

        Reader reader(payload);
        std::span<const std::byte> magic;
        std::uint32_t version = 0;
        std::uint32_t identityLength = 0;
        if (!reader.ReadByteSpan(JournalMagic.size(), magic))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                "The recovery journal header is truncated.");
            return result;
        }
        if (!std::equal(magic.begin(), magic.end(), JournalMagic.begin()))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::InvalidRecord,
                "The recovery journal magic is invalid.");
            return result;
        }
        if (!reader.ReadU32(version))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                "The recovery journal version field is truncated.");
            return result;
        }
        if (version != RecoveryJournalRecord::CurrentVersion)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::UnsupportedVersion,
                "The recovery journal record version is unsupported.");
            return result;
        }
        if (!reader.ReadU32(identityLength))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                "The workspace identity length is truncated.");
            return result;
        }
        std::span<const std::byte> identityBytes;
        if (!reader.ReadBytes(identityLength, identityBytes))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                "The workspace identity length exceeds the remaining record bytes.");
            return result;
        }
        const std::string_view identityView = AsString(identityBytes);
        if (identityView.empty() || !IsValidUtf8(identityView))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::InvalidWorkspaceIdentity,
                "Workspace identity must be non-empty valid UTF-8 without NUL bytes.");
            return result;
        }

        std::uint32_t count = 0;
        if (!reader.ReadU32(count))
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                "The recovery entry count is truncated.");
            return result;
        }
        if (count == 0)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::InvalidRecord,
                "A recovery journal record must contain at least one edit.");
            return result;
        }
        if (count > limits.MaxEntries || count > reader.Remaining() / MinimumEntryBytes)
        {
            result.Failure = Failure(count > limits.MaxEntries
                    ? RecoveryJournalErrorCode::EntryLimitExceeded
                    : RecoveryJournalErrorCode::TruncatedInput,
                count > limits.MaxEntries
                    ? "The recovery record exceeds the configured entry count limit."
                    : "The entry count cannot fit in the remaining encoded bytes.");
            return result;
        }

        std::vector<EntryView> views;
        views.reserve(count);
        std::set<std::string> destinations;
        std::size_t totalSnapshotBytes = 0;
        for (std::size_t index = 0; index < count; ++index)
        {
            std::uint32_t pathLength = 0;
            std::uint64_t originalLength = 0;
            std::uint64_t proposedLength = 0;
            if (!reader.ReadU32(pathLength))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                    "An entry path length is truncated.", index);
                return result;
            }
            std::span<const std::byte> pathBytes;
            if (!reader.ReadBytes(pathLength, pathBytes))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                    "An entry path length exceeds the remaining record bytes.", index);
                return result;
            }
            const auto path = AsString(pathBytes);
            if (!IsSafeNormalizedPath(path))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::InvalidPath,
                    "An entry path is unsafe or not normalized.", index);
                return result;
            }
            if (!RegisterDestination(destinations, path))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::DuplicateDestination,
                    "The recovery record contains duplicate or overlapping normalized destinations.", index);
                return result;
            }

            if (!reader.ReadU64(originalLength) || !reader.ReadU64(proposedLength))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                    "An entry snapshot length is truncated.", index);
                return result;
            }
            if (originalLength > limits.MaxSnapshotBytes -
                    std::min(totalSnapshotBytes, limits.MaxSnapshotBytes))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::SnapshotLimitExceeded,
                    "The recovery record exceeds the configured snapshot-byte limit.", index);
                return result;
            }
            totalSnapshotBytes += static_cast<std::size_t>(originalLength);
            if (proposedLength > limits.MaxSnapshotBytes -
                    std::min(totalSnapshotBytes, limits.MaxSnapshotBytes))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::SnapshotLimitExceeded,
                    "The recovery record exceeds the configured snapshot-byte limit.", index);
                return result;
            }
            totalSnapshotBytes += static_cast<std::size_t>(proposedLength);

            std::span<const std::byte> originalHash;
            std::span<const std::byte> proposedHash;
            std::span<const std::byte> originalBytes;
            std::span<const std::byte> proposedBytes;
            if (!reader.ReadByteSpan(Hash::Size, originalHash) ||
                !reader.ReadByteSpan(Hash::Size, proposedHash) ||
                !reader.ReadBytes(originalLength, originalBytes) ||
                !reader.ReadBytes(proposedLength, proposedBytes))
            {
                result.Failure = Failure(RecoveryJournalErrorCode::TruncatedInput,
                    "An entry snapshot is truncated or exceeds the remaining record bytes.", index);
                return result;
            }
            if (!HashEquals(originalHash, HashBytes(originalBytes)) ||
                !HashEquals(proposedHash, HashBytes(proposedBytes)))
            {
                result.Failure = Failure(
                    RecoveryJournalErrorCode::ContentFingerprintMismatch,
                    "An entry snapshot does not match its raw BLAKE3 fingerprint.", index);
                return result;
            }
            views.push_back({path, originalBytes, proposedBytes});
        }
        if (reader.Remaining() != 0)
        {
            result.Failure = Failure(RecoveryJournalErrorCode::TrailingData,
                "The recovery record contains bytes after the final entry.");
            return result;
        }

        std::vector<RecoveryJournalEntry> entries;
        entries.reserve(views.size());
        for (const auto& view : views)
        {
            entries.push_back(RecoveryJournalEntry(
                std::string(view.RelativePath),
                std::string(reinterpret_cast<const char*>(view.OriginalBytes.data()),
                    view.OriginalBytes.size()),
                std::string(reinterpret_cast<const char*>(view.ProposedBytes.data()),
                    view.ProposedBytes.size()),
                HashBytes(view.OriginalBytes).ToHex(),
                HashBytes(view.ProposedBytes).ToHex()));
        }
        result.Record = RecoveryJournalRecord(
            version,
            std::string(identityView),
            std::move(entries),
            observedIntegrity.ToHex());
        return result;
    }
}
