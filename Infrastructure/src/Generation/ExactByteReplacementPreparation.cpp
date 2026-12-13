#include <BootstrapForge/Infrastructure/Generation/ExactByteReplacementPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/Detail/CanonicalReplacementPathOrder.hpp>

#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include "GenerationPathValidation.hpp"
#include <blake3.h>

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <utility>

namespace BootstrapForge::Infrastructure::Generation
{
    namespace
    {
        using BootstrapForge::Domain::Types::Hash;

        constexpr std::size_t V1FixedHeaderBytes = 8 + 4 + 4 + 4;
        constexpr std::size_t V1IntegrityBytes = Hash::Size;
        constexpr std::size_t V1EntryFixedBytes = 4 + 8 + 8 + Hash::Size + Hash::Size;
        constexpr std::size_t HardMaxEntries = 4'096;
        constexpr std::size_t HardMaxPathBytes = 4'096;
        constexpr std::size_t HardMaxComponentBytes = 255;
        constexpr std::size_t HardMaxLogicalIdBytes = 256;
        constexpr std::size_t HardMaxWorkspaceIdentityBytes = 33 * 1024;
        constexpr std::size_t HardMaxMetadataBytes = 24 * 1024 * 1024;
        constexpr std::size_t HardMaxCanonicalBytes = 32 * 1024 * 1024;
        constexpr std::size_t HardMaxPathPrefixEntries = 65'536;
        constexpr std::size_t HardMaxEncodedBytes = 64 * 1024 * 1024;
        constexpr std::size_t HardMaxSnapshotBytes = 48 * 1024 * 1024;
        constexpr std::uint64_t HardMaxFileBytes = 48ull * 1024 * 1024;
        constexpr std::uint64_t HardMaxInputBytes = 512ull * 1024 * 1024;
        constexpr std::string_view PhysicalIdPrefix = "bf-win-fileid-v1:";
        constexpr std::string_view BatchIdentityDomain =
            "BootstrapForge/ExactExistingFileReplaceBytesBatch/v1";

        using Detail::IsReservedComponent;
        using Detail::IsReservedDevice;
        ExactByteReplacementPreparationResult Fail(
            ExactByteReplacementPreparationError code,
            std::optional<std::size_t> index = std::nullopt)
        {
            ExactByteReplacementPreparationResult result;
            result.Failure = ExactByteReplacementPreparationFailure{ code, index };
            return result;
        }

        bool AddWithin(std::size_t& total, std::size_t amount, std::size_t limit) noexcept
        {
            if (total > limit || amount > limit - total) return false;
            total += amount;
            return true;
        }

        bool AddUnbounded(std::size_t& total, std::size_t amount) noexcept
        {
            if (amount > std::numeric_limits<std::size_t>::max() - total) return false;
            total += amount;
            return true;
        }

        int CompareFolded(std::string_view left, std::string_view right) noexcept
        {
            return Detail::CompareFoldedReplacementPaths(left, right);
        }

        bool IsValidUtf8(std::string_view value, bool rejectControls = false) noexcept
        {
            std::size_t index = 0;
            while (index < value.size())
            {
                const auto first = static_cast<unsigned char>(value[index]);
                if (first == 0) return false;
                if (first <= 0x7f)
                {
                    if (rejectControls && (first < 0x20 || first == 0x7f)) return false;
                    ++index;
                    continue;
                }
                std::size_t count = 0;
                std::uint32_t scalar = 0;
                if (first >= 0xc2 && first <= 0xdf) { count = 1; scalar = first & 0x1f; }
                else if (first >= 0xe0 && first <= 0xef) { count = 2; scalar = first & 0x0f; }
                else if (first >= 0xf0 && first <= 0xf4) { count = 3; scalar = first & 0x07; }
                else return false;
                if (count > value.size() - index - 1) return false;
                for (std::size_t offset = 1; offset <= count; ++offset)
                {
                    const auto next = static_cast<unsigned char>(value[index + offset]);
                    if ((next & 0xc0) != 0x80) return false;
                    scalar = (scalar << 6) | (next & 0x3f);
                }
                if ((count == 1 && scalar < 0x80) || (count == 2 && scalar < 0x800) ||
                    (count == 3 && scalar < 0x10000) || (scalar >= 0xd800 && scalar <= 0xdfff) ||
                    scalar > 0x10ffff || (rejectControls && scalar >= 0x80 && scalar <= 0x9f))
                    return false;
                index += count + 1;
            }
            return true;
        }

        bool IsReservedRootDevice(std::string_view component) noexcept
        {
            if (IsReservedDevice(component)) return true;
            const std::size_t dot = component.find('.');
            const auto stem = component.substr(0, dot);
            if (stem.size() != 5 ||
                (CompareFolded(stem.substr(0, 3), "com") != 0 &&
                    CompareFolded(stem.substr(0, 3), "lpt") != 0)) return false;
            const auto suffix = stem.substr(3);
            return suffix == "\xC2\xB9" || suffix == "\xC2\xB2" || suffix == "\xC2\xB3";
        }

        bool IsSafeRelativePath(std::string_view path,
            const ExactByteReplacementPreparationLimits& limits,
            bool& reserved,
            std::size_t& componentCount) noexcept
        {
            return Detail::IsSafeRelativePath(path, limits.MaxPathBytes,
                limits.MaxComponentBytes, reserved, componentCount);
        }

        bool IsPhysicalId(std::string_view value) noexcept
        {
            if (value.size() != PhysicalIdPrefix.size() + 49 || !value.starts_with(PhysicalIdPrefix))
                return false;
            const std::size_t separator = PhysicalIdPrefix.size() + 16;
            if (value[separator] != ':') return false;
            for (std::size_t index = PhysicalIdPrefix.size(); index < value.size(); ++index)
            {
                if (index == separator) continue;
                const char character = value[index];
                if (!((character >= '0' && character <= '9') ||
                    (character >= 'a' && character <= 'f'))) return false;
            }
            return true;
        }

        bool SameVolume(std::string_view left, std::string_view right) noexcept
        {
            return IsPhysicalId(left) && IsPhysicalId(right) &&
                left.substr(PhysicalIdPrefix.size(), 16) == right.substr(PhysicalIdPrefix.size(), 16);
        }

        bool IsSafeRootIdentity(const Filesystem::PhysicalSnapshotRootIdentity& root) noexcept
        {
            const auto path = std::string_view(root.CanonicalPath);
            if (root.Version != "bf-win-root-v1" || !IsPhysicalId(root.PhysicalId) ||
                path.size() < 7 || path.size() > 32'768 || path.substr(0, 4) != "\\\\?\\" ||
                !((path[4] >= 'A' && path[4] <= 'Z') || (path[4] >= 'a' && path[4] <= 'z')) ||
                path[5] != ':' || path[6] != '\\' || !IsValidUtf8(path, true) ||
                path.find('/') != std::string_view::npos ||
                (path.size() > 7 && path.back() == '\\')) return false;
            std::size_t start = 7;
            while (start < path.size())
            {
                const std::size_t slash = path.find('\\', start);
                const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
                const auto component = path.substr(start, stop - start);
                if (component.empty() || component.size() > 255 || component == "." || component == ".." ||
                    component.back() == '.' || component.back() == ' ' || IsReservedRootDevice(component))
                    return false;
                for (const unsigned char character : component)
                    if (character < 0x20 || character == '<' || character == '>' || character == ':' ||
                        character == '"' || character == '|' || character == '?' || character == '*')
                        return false;
                if (IsReservedComponent(component)) return false;
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            return true;
        }

        bool ArePreparationLimitsValid(const ExactByteReplacementPreparationLimits& limits) noexcept
        {
            return limits.Journal.MaxEntries > 0 && limits.Journal.MaxEntries <= HardMaxEntries &&
                limits.Journal.MaxSnapshotBytes <= HardMaxSnapshotBytes &&
                limits.Journal.MaxEncodedBytes <= HardMaxEncodedBytes &&
                limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
                limits.MaxComponentBytes > 0 && limits.MaxComponentBytes <= HardMaxComponentBytes &&
                limits.MaxLogicalIdBytes > 0 && limits.MaxLogicalIdBytes <= HardMaxLogicalIdBytes &&
                limits.MaxWorkspaceIdentityBytes > 0 &&
                    limits.MaxWorkspaceIdentityBytes <= HardMaxWorkspaceIdentityBytes &&
                limits.MaxMetadataBytes > 0 && limits.MaxMetadataBytes <= HardMaxMetadataBytes &&
                limits.MaxCanonicalBytes > 0 && limits.MaxCanonicalBytes <= HardMaxCanonicalBytes &&
                limits.MaxPathPrefixEntries > 0 &&
                    limits.MaxPathPrefixEntries <= HardMaxPathPrefixEntries &&
                limits.MaxFileBytes > 0 && limits.MaxFileBytes <= HardMaxFileBytes &&
                limits.MaxInputBytes > 0 && limits.MaxInputBytes <= HardMaxInputBytes;
        }

        struct Candidate final
        {
            const ExactByteReplacementRequest* Request = nullptr;
            std::size_t OriginalIndex = 0;
            Hash BeforeHash;
            Hash AfterHash;
            bool NoOp = false;
        };

        class CanonicalWriter final
        {
        public:
            CanonicalWriter() { blake3_hasher_init(&m_hasher); }
            void U8(std::uint8_t value) noexcept { Update(&value, 1); }
            void U32(std::uint32_t value) noexcept
            {
                std::array<std::uint8_t, 4> bytes{};
                for (unsigned int index = 0; index < bytes.size(); ++index)
                    bytes[index] = static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
                Update(bytes.data(), bytes.size());
            }
            void U64(std::uint64_t value) noexcept
            {
                std::array<std::uint8_t, 8> bytes{};
                for (unsigned int index = 0; index < bytes.size(); ++index)
                    bytes[index] = static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
                Update(bytes.data(), bytes.size());
            }
            void String(std::string_view value) noexcept
            {
                U64(static_cast<std::uint64_t>(value.size()));
                Update(value.data(), value.size());
            }
            void Bytes(std::span<const std::byte> value) noexcept
            {
                U64(static_cast<std::uint64_t>(value.size()));
                Update(value.data(), value.size());
            }
            void HashValue(const Hash& value) noexcept { Bytes(value.Bytes()); }
            [[nodiscard]] Hash Finalize() noexcept
            {
                std::array<std::byte, Hash::Size> bytes{};
                blake3_hasher_finalize(&m_hasher,
                    reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size());
                return Hash(bytes);
            }
        private:
            void Update(const void* data, std::size_t size) noexcept
            {
                if (size == 0) return;
                blake3_hasher_update(&m_hasher, data, size);
            }
            blake3_hasher m_hasher{};
        };

        bool Measure(std::size_t& total, std::size_t amount,
            std::size_t maximum) noexcept
        {
            return AddWithin(total, amount, maximum);
        }

        bool MeasureString(std::size_t& total, std::size_t size, std::size_t maximum) noexcept
        {
            return Measure(total, 8, maximum) && Measure(total, size, maximum);
        }

        bool MeasureHash(std::size_t& total, std::size_t maximum) noexcept
        {
            return MeasureString(total, Hash::Size, maximum);
        }

        bool MeasureCanonicalBytes(
            const ExactByteReplacementPreparationContext& context,
            std::span<const Candidate> ordered,
            const ExactByteReplacementPreparationLimits& limits,
            std::size_t& bytes) noexcept
        {
            bytes = 0;
            constexpr std::size_t u32 = 4;
            constexpr std::size_t u64 = 8;
            if (!MeasureString(bytes, BatchIdentityDomain.size(), limits.MaxCanonicalBytes) ||
                !Measure(bytes, u32 * 2, limits.MaxCanonicalBytes) ||
                !MeasureString(bytes, context.JournalWorkspaceIdentityCandidate.size(), limits.MaxCanonicalBytes) ||
                !MeasureString(bytes, context.C2RootIdentity.Version.size(), limits.MaxCanonicalBytes) ||
                !MeasureString(bytes, context.C2RootIdentity.CanonicalPath.size(), limits.MaxCanonicalBytes) ||
                !MeasureString(bytes, context.C2RootIdentity.PhysicalId.size(), limits.MaxCanonicalBytes) ||
                !MeasureHash(bytes, limits.MaxCanonicalBytes) || !MeasureHash(bytes, limits.MaxCanonicalBytes) ||
                !MeasureString(bytes, context.C2FingerprintVersion.size(), limits.MaxCanonicalBytes) ||
                !MeasureString(bytes, context.ScanPolicyVersion.size(), limits.MaxCanonicalBytes)) return false;

            const std::array<std::uint64_t, 18> policyValues{
                limits.Journal.MaxEncodedBytes, limits.Journal.MaxSnapshotBytes, limits.Journal.MaxEntries,
                limits.MaxPathBytes, limits.MaxComponentBytes, limits.MaxLogicalIdBytes,
                limits.MaxWorkspaceIdentityBytes, limits.MaxMetadataBytes, limits.MaxCanonicalBytes,
                limits.MaxPathPrefixEntries, limits.MaxFileBytes, limits.MaxInputBytes,
                context.ScanLimits.MaxEntries, context.ScanLimits.MaxDepth, context.ScanLimits.MaxPathBytes,
                context.ScanLimits.MaxFileBytes, context.ScanLimits.MaxAggregateBytes,
                context.ScanLimits.MaxDiagnostics};
            for (const auto value : policyValues)
            {
                static_cast<void>(value);
                if (!Measure(bytes, u64, limits.MaxCanonicalBytes)) return false;
            }
            const std::array<std::uint64_t, 7> previewValues{
                context.PreviewLimits.MaxEntries, context.PreviewLimits.MaxExcludedEntries,
                context.PreviewLimits.MaxPathBytes, context.PreviewLimits.MaxTotalPathBytes,
                context.PreviewLimits.MaxRetainedTextBytes, context.PreviewLimits.MaxFingerprintBytes,
                context.PreviewLimits.MaxDiagnostics};
            for (const auto value : previewValues)
            {
                static_cast<void>(value);
                if (!Measure(bytes, u64, limits.MaxCanonicalBytes)) return false;
            }
            if (!Measure(bytes, u64, limits.MaxCanonicalBytes)) return false;
            for (const auto& candidate : ordered)
            {
                const auto& request = *candidate.Request;
                if (!MeasureString(bytes, request.RelativePath.size(), limits.MaxCanonicalBytes) ||
                    !MeasureString(bytes, request.DesiredLogicalId.size(), limits.MaxCanonicalBytes) ||
                    !MeasureString(bytes, request.ObservedPhysicalId.size(), limits.MaxCanonicalBytes) ||
                    !Measure(bytes, u32 + u64 * 2, limits.MaxCanonicalBytes) ||
                    !MeasureHash(bytes, limits.MaxCanonicalBytes) || !MeasureHash(bytes, limits.MaxCanonicalBytes) ||
                    !Measure(bytes, 1, limits.MaxCanonicalBytes)) return false;
            }
            return true;
        }

        Hash ComputeBatchIdentity(
            const ExactByteReplacementPreparationContext& context,
            std::span<const Candidate> ordered,
            const ExactByteReplacementPreparationLimits& limits)
        {
            CanonicalWriter writer;
            writer.String(BatchIdentityDomain);
            writer.U32(1);
            writer.U32(static_cast<std::uint32_t>(ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes));
            writer.String(context.JournalWorkspaceIdentityCandidate);
            writer.String(context.C2RootIdentity.Version);
            writer.String(context.C2RootIdentity.CanonicalPath);
            writer.String(context.C2RootIdentity.PhysicalId);
            writer.HashValue(*context.RawManifestHash);
            writer.HashValue(*context.C2SemanticFingerprint);
            writer.String(context.C2FingerprintVersion);
            writer.String(context.ScanPolicyVersion);
            writer.U64(limits.Journal.MaxEncodedBytes);
            writer.U64(limits.Journal.MaxSnapshotBytes);
            writer.U64(limits.Journal.MaxEntries);
            writer.U64(limits.MaxPathBytes);
            writer.U64(limits.MaxComponentBytes);
            writer.U64(limits.MaxLogicalIdBytes);
            writer.U64(limits.MaxWorkspaceIdentityBytes);
            writer.U64(limits.MaxMetadataBytes);
            writer.U64(limits.MaxCanonicalBytes);
            writer.U64(limits.MaxPathPrefixEntries);
            writer.U64(limits.MaxFileBytes);
            writer.U64(limits.MaxInputBytes);
            writer.U64(context.ScanLimits.MaxEntries);
            writer.U64(context.ScanLimits.MaxDepth);
            writer.U64(context.ScanLimits.MaxPathBytes);
            writer.U64(context.ScanLimits.MaxFileBytes);
            writer.U64(context.ScanLimits.MaxAggregateBytes);
            writer.U64(context.ScanLimits.MaxDiagnostics);
            writer.U64(context.PreviewLimits.MaxEntries);
            writer.U64(context.PreviewLimits.MaxExcludedEntries);
            writer.U64(context.PreviewLimits.MaxPathBytes);
            writer.U64(context.PreviewLimits.MaxTotalPathBytes);
            writer.U64(context.PreviewLimits.MaxRetainedTextBytes);
            writer.U64(context.PreviewLimits.MaxFingerprintBytes);
            writer.U64(context.PreviewLimits.MaxDiagnostics);
            writer.U64(static_cast<std::uint64_t>(ordered.size()));
            for (const auto& candidate : ordered)
            {
                const auto& request = *candidate.Request;
                writer.String(request.RelativePath);
                writer.String(request.DesiredLogicalId);
                writer.String(request.ObservedPhysicalId);
                writer.U32(static_cast<std::uint32_t>(request.ObservedKind));
                writer.U64(request.ExpectedBeforeSize);
                writer.U64(request.ExpectedAfterSize);
                writer.HashValue(candidate.BeforeHash);
                writer.HashValue(candidate.AfterHash);
                writer.U8(candidate.NoOp ? 1 : 0);
            }
            return writer.Finalize();
        }

        std::string CopyBytes(std::span<const std::byte> bytes)
        {
            if (bytes.empty()) return {};
            return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
    }

    void PreparedExactByteReplacementBatch::Invalidate() noexcept
    {
        m_ready = false;
        m_batchIdentity.reset();
        m_binding.JournalWorkspaceIdentityCandidate.clear();
        m_binding.C2RootIdentity.Version.clear();
        m_binding.C2RootIdentity.CanonicalPath.clear();
        m_binding.C2RootIdentity.PhysicalId.clear();
        m_binding.RawManifestHash = {};
        m_binding.C2SemanticFingerprint = {};
        m_binding.C2FingerprintVersion.clear();
        m_binding.ScanPolicyVersion.clear();
        m_binding.ScanLimits = {};
        m_binding.PreviewLimits = {};
        m_entries.clear();
        m_limits = {};
        m_retainedSnapshotBytes = 0;
        m_encodedJournalBytesRequired = 0;
        m_changedEntries = 0;
        m_noOpEntries = 0;
        m_processedInputBytes = 0;
        m_metadataBytes = 0;
        m_canonicalIdentityBytes = 0;
    }

    PreparedExactByteReplacementBatch::PreparedExactByteReplacementBatch(
        PreparedExactByteReplacementBatch&& other) noexcept
        : m_ready(other.m_ready),
          m_batchIdentity(std::move(other.m_batchIdentity)),
          m_binding(std::move(other.m_binding)),
          m_limits(other.m_limits),
          m_entries(std::move(other.m_entries)),
          m_retainedSnapshotBytes(other.m_retainedSnapshotBytes),
          m_encodedJournalBytesRequired(other.m_encodedJournalBytesRequired),
          m_changedEntries(other.m_changedEntries),
          m_noOpEntries(other.m_noOpEntries),
          m_processedInputBytes(other.m_processedInputBytes),
          m_metadataBytes(other.m_metadataBytes),
          m_canonicalIdentityBytes(other.m_canonicalIdentityBytes)
    {
        other.Invalidate();
    }

    PreparedExactByteReplacementBatch& PreparedExactByteReplacementBatch::operator=(
        PreparedExactByteReplacementBatch&& other) noexcept
    {
        if (this == &other) return *this;
        m_ready = other.m_ready;
        m_batchIdentity = std::move(other.m_batchIdentity);
        m_binding = std::move(other.m_binding);
        m_limits = other.m_limits;
        m_entries = std::move(other.m_entries);
        m_retainedSnapshotBytes = other.m_retainedSnapshotBytes;
        m_encodedJournalBytesRequired = other.m_encodedJournalBytesRequired;
        m_changedEntries = other.m_changedEntries;
        m_noOpEntries = other.m_noOpEntries;
        m_processedInputBytes = other.m_processedInputBytes;
        m_metadataBytes = other.m_metadataBytes;
        m_canonicalIdentityBytes = other.m_canonicalIdentityBytes;
        other.Invalidate();
        return *this;
    }

    ExactByteReplacementPreparationResult ExactByteReplacementPreparer::Prepare(
        const ExactByteReplacementPreparationContext& context,
        std::span<const ExactByteReplacementRequest> requests,
        const ExactByteReplacementPreparationLimits& limits) const
    {
        if (!ArePreparationLimitsValid(limits))
            return Fail(ExactByteReplacementPreparationError::InvalidLimits);
        if (requests.empty()) return Fail(ExactByteReplacementPreparationError::EmptyBatch);
        if (requests.size() > limits.Journal.MaxEntries)
            return Fail(ExactByteReplacementPreparationError::EntryLimitExceeded);
        if (!context.RawManifestHash || !context.C2SemanticFingerprint ||
            context.C2FingerprintVersion != Reconciliation::ReconciliationPreview::FingerprintVersion() ||
            context.ScanPolicyVersion != Filesystem::PhysicalSnapshotPolicyVersion ||
            context.JournalWorkspaceIdentityCandidate.empty() ||
            context.JournalWorkspaceIdentityCandidate.size() > limits.MaxWorkspaceIdentityBytes ||
            !IsValidUtf8(context.JournalWorkspaceIdentityCandidate, true) ||
            !Filesystem::PhysicalFilesystemScanner::AreLimitsValid(context.ScanLimits) ||
            !Reconciliation::ReconciliationPreviewBuilder::AreLimitsValid(context.PreviewLimits))
            return Fail(ExactByteReplacementPreparationError::InvalidBinding);
        if (!IsSafeRootIdentity(context.C2RootIdentity))
            return Fail(ExactByteReplacementPreparationError::InvalidRootIdentity);
        if (requests.size() > context.ScanLimits.MaxEntries)
            return Fail(ExactByteReplacementPreparationError::ScanEntryLimitExceeded);
        if (requests.size() > context.PreviewLimits.MaxEntries)
            return Fail(ExactByteReplacementPreparationError::PreviewEntryLimitExceeded);

        try
        {
            std::size_t metadataBytes = 0;
            const std::array<std::size_t, 6> bindingTextSizes{
                context.JournalWorkspaceIdentityCandidate.size(),
                context.C2RootIdentity.Version.size(), context.C2RootIdentity.CanonicalPath.size(),
                context.C2RootIdentity.PhysicalId.size(), context.C2FingerprintVersion.size(),
                context.ScanPolicyVersion.size()};
            for (const auto size : bindingTextSizes)
                if (!AddWithin(metadataBytes, size, limits.MaxMetadataBytes))
                    return Fail(ExactByteReplacementPreparationError::MetadataLimitExceeded);
            if (context.JournalWorkspaceIdentityCandidate.size() > limits.MaxWorkspaceIdentityBytes)
                return Fail(ExactByteReplacementPreparationError::MetadataLimitExceeded);

            std::vector<const ExactByteReplacementRequest*> ordered;
            ordered.reserve(requests.size());
            std::vector<std::string_view> logicalIds;
            std::vector<std::string_view> physicalIds;
            logicalIds.reserve(requests.size());
            physicalIds.reserve(requests.size());
            std::size_t processedInputBytes = 0;
            std::size_t physicalBeforeBytes = 0;
            for (std::size_t index = 0; index < requests.size(); ++index)
            {
                const auto& request = requests[index];
                bool reserved = false;
                std::size_t componentCount = 0;
                if (!IsSafeRelativePath(request.RelativePath, limits, reserved, componentCount))
                    return Fail(reserved ? ExactByteReplacementPreparationError::ReservedPath
                        : ExactByteReplacementPreparationError::InvalidPath, index);
                if (request.RelativePath.size() > context.ScanLimits.MaxPathBytes ||
                    request.RelativePath.size() > context.PreviewLimits.MaxPathBytes)
                    return Fail(ExactByteReplacementPreparationError::ObservationPathLimitExceeded, index);
                if (componentCount > context.ScanLimits.MaxDepth)
                    return Fail(ExactByteReplacementPreparationError::ObservationDepthLimitExceeded, index);
                if (request.DesiredLogicalId.empty() || request.DesiredLogicalId.size() > limits.MaxLogicalIdBytes ||
                    !IsValidUtf8(request.DesiredLogicalId, true))
                    return Fail(ExactByteReplacementPreparationError::InvalidLogicalId, index);
                if (!IsPhysicalId(request.ObservedPhysicalId))
                    return Fail(ExactByteReplacementPreparationError::InvalidPhysicalId, index);
                if (!SameVolume(request.ObservedPhysicalId, context.C2RootIdentity.PhysicalId))
                    return Fail(ExactByteReplacementPreparationError::PhysicalVolumeMismatch, index);
                if (request.ObservedPhysicalId == context.C2RootIdentity.PhysicalId)
                    return Fail(ExactByteReplacementPreparationError::DuplicatePhysicalIdentity, index);
                if (request.ObservedKind != Domain::Models::ResourceKind::File)
                    return Fail(ExactByteReplacementPreparationError::UnsupportedTargetKind, index);
                if (request.BeforeBytes.size() != request.ExpectedBeforeSize)
                    return Fail(ExactByteReplacementPreparationError::BeforeSizeMismatch, index);
                if (request.AfterBytes.size() != request.ExpectedAfterSize)
                    return Fail(ExactByteReplacementPreparationError::AfterSizeMismatch, index);
                if (request.ExpectedBeforeSize > limits.MaxFileBytes || request.ExpectedAfterSize > limits.MaxFileBytes)
                    return Fail(ExactByteReplacementPreparationError::InputByteLimitExceeded, index);
                if (request.BeforeBytes.size() > context.ScanLimits.MaxFileBytes)
                    return Fail(ExactByteReplacementPreparationError::ObservationFileLimitExceeded, index);
                if (!AddWithin(physicalBeforeBytes, request.BeforeBytes.size(),
                    static_cast<std::size_t>(context.ScanLimits.MaxAggregateBytes)))
                    return Fail(ExactByteReplacementPreparationError::ObservationAggregateLimitExceeded, index);
                if (request.BeforeBytes.size() > std::numeric_limits<std::size_t>::max() - request.AfterBytes.size() ||
                    !AddWithin(processedInputBytes, request.BeforeBytes.size() + request.AfterBytes.size(),
                        static_cast<std::size_t>(limits.MaxInputBytes)))
                    return Fail(ExactByteReplacementPreparationError::InputByteLimitExceeded, index);
                if (!AddWithin(metadataBytes, request.RelativePath.size(), limits.MaxMetadataBytes) ||
                    !AddWithin(metadataBytes, request.DesiredLogicalId.size(), limits.MaxMetadataBytes) ||
                    !AddWithin(metadataBytes, request.ObservedPhysicalId.size(), limits.MaxMetadataBytes))
                    return Fail(ExactByteReplacementPreparationError::MetadataLimitExceeded, index);
                logicalIds.push_back(request.DesiredLogicalId);
                physicalIds.push_back(request.ObservedPhysicalId);
                ordered.push_back(&request);
            }

            std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right)
            {
                return Detail::CompareCanonicalReplacementPaths(
                    left->RelativePath, right->RelativePath) < 0;
            });
            for (std::size_t index = 1; index < ordered.size(); ++index)
            {
                const auto previous = ordered[index - 1]->RelativePath;
                const auto current = ordered[index]->RelativePath;
                if (CompareFolded(previous, current) == 0)
                    return Fail(ExactByteReplacementPreparationError::DuplicateDestination,
                        static_cast<std::size_t>(ordered[index] - requests.data()));
            }

            struct FoldedComponentLess final
            {
                using is_transparent = void;
                bool operator()(std::string_view left, std::string_view right) const noexcept
                { return CompareFolded(left, right) < 0; }
            };
            struct PathTrieNode final
            {
                std::map<std::string_view, std::unique_ptr<PathTrieNode>, FoldedComponentLess> Children;
                bool IsFile = false;
            };
            PathTrieNode pathRoot;
            std::size_t indexedPathComponents = 0;
            for (const auto* request : ordered)
            {
                const auto path = request->RelativePath;
                const auto originalIndex = static_cast<std::size_t>(request - requests.data());
                PathTrieNode* node = &pathRoot;
                std::size_t componentStart = 0;
                while (componentStart < path.size())
                {
                    const std::size_t slash = path.find('/', componentStart);
                    const std::size_t componentEnd = slash == std::string_view::npos
                        ? path.size() : slash;
                    const auto component = path.substr(componentStart, componentEnd - componentStart);
                    if (node->IsFile)
                        return Fail(ExactByteReplacementPreparationError::AncestorOverlap, originalIndex);

                    auto child = node->Children.find(component);
                    if (child == node->Children.end())
                    {
                        if (indexedPathComponents >= limits.MaxPathPrefixEntries)
                            return Fail(ExactByteReplacementPreparationError::PathPrefixLimitExceeded,
                                originalIndex);
                        auto inserted = node->Children.emplace(component,
                            std::make_unique<PathTrieNode>());
                        child = inserted.first;
                        ++indexedPathComponents;
                    }
                    else if (child->first != component)
                    {
                        return Fail(ExactByteReplacementPreparationError::SharedPrefixSpellingMismatch,
                            originalIndex);
                    }

                    node = child->second.get();
                    if (slash == std::string_view::npos)
                    {
                        if (node->IsFile)
                            return Fail(ExactByteReplacementPreparationError::DuplicateDestination,
                                originalIndex);
                        if (!node->Children.empty())
                            return Fail(ExactByteReplacementPreparationError::AncestorOverlap, originalIndex);
                        node->IsFile = true;
                        break;
                    }
                    componentStart = slash + 1;
                }
            }
            std::sort(logicalIds.begin(), logicalIds.end());
            if (std::adjacent_find(logicalIds.begin(), logicalIds.end()) != logicalIds.end())
                return Fail(ExactByteReplacementPreparationError::InvalidLogicalId);
            std::sort(physicalIds.begin(), physicalIds.end());
            if (std::adjacent_find(physicalIds.begin(), physicalIds.end()) != physicalIds.end())
                return Fail(ExactByteReplacementPreparationError::DuplicatePhysicalIdentity);

            std::size_t canonicalBytes = 0;
            std::vector<Candidate> candidates;
            candidates.reserve(ordered.size());
            std::size_t retainedSnapshotBytes = 0;
            std::size_t changedEntries = 0;
            std::size_t noOpEntries = 0;
            for (const auto* request : ordered)
            {
                const std::size_t originalIndex = static_cast<std::size_t>(request - requests.data());
                const auto beforeHash = Cryptography::Hashing::Blake3Hasher{}.Compute(request->BeforeBytes);
                if (beforeHash != request->ExpectedBeforeBlake3)
                    return Fail(ExactByteReplacementPreparationError::BeforeHashMismatch, originalIndex);
                const auto afterHash = Cryptography::Hashing::Blake3Hasher{}.Compute(request->AfterBytes);
                if (afterHash != request->ExpectedAfterBlake3)
                    return Fail(ExactByteReplacementPreparationError::AfterHashMismatch, originalIndex);
                const bool noOp = request->BeforeBytes.size() == request->AfterBytes.size() &&
                    std::equal(request->BeforeBytes.begin(), request->BeforeBytes.end(), request->AfterBytes.begin());
                if (noOp) ++noOpEntries;
                else
                {
                    ++changedEntries;
                    if (!AddWithin(retainedSnapshotBytes, request->BeforeBytes.size(), limits.Journal.MaxSnapshotBytes) ||
                        !AddWithin(retainedSnapshotBytes, request->AfterBytes.size(), limits.Journal.MaxSnapshotBytes))
                        return Fail(ExactByteReplacementPreparationError::SnapshotLimitExceeded, originalIndex);
                }
                candidates.push_back({ request, originalIndex, beforeHash, afterHash, noOp });
            }

            std::size_t encodedBytesRequired = 0;
            if (changedEntries > limits.Journal.MaxEntries)
                return Fail(ExactByteReplacementPreparationError::EntryLimitExceeded);
            if (changedEntries != 0)
            {
                encodedBytesRequired = V1FixedHeaderBytes;
                if (!AddUnbounded(encodedBytesRequired, context.JournalWorkspaceIdentityCandidate.size()) ||
                    !AddUnbounded(encodedBytesRequired, V1IntegrityBytes))
                    return Fail(ExactByteReplacementPreparationError::EncodedLimitExceeded);
                for (const auto& candidate : candidates)
                {
                    if (candidate.NoOp) continue;
                    const auto& request = *candidate.Request;
                    if (!AddUnbounded(encodedBytesRequired, V1EntryFixedBytes) ||
                        !AddUnbounded(encodedBytesRequired, request.RelativePath.size()) ||
                        !AddUnbounded(encodedBytesRequired, request.BeforeBytes.size()) ||
                        !AddUnbounded(encodedBytesRequired, request.AfterBytes.size()))
                        return Fail(ExactByteReplacementPreparationError::EncodedLimitExceeded,
                            candidate.OriginalIndex);
                }
                if (encodedBytesRequired > limits.Journal.MaxEncodedBytes)
                    return Fail(ExactByteReplacementPreparationError::EncodedLimitExceeded);
            }

            if (!MeasureCanonicalBytes(context, candidates, limits, canonicalBytes))
                return Fail(ExactByteReplacementPreparationError::CanonicalIdentityLimitExceeded);

            PreparedExactByteReplacementBatch batch;
            batch.m_binding.JournalWorkspaceIdentityCandidate.assign(context.JournalWorkspaceIdentityCandidate);
            batch.m_binding.C2RootIdentity = context.C2RootIdentity;
            batch.m_binding.RawManifestHash = *context.RawManifestHash;
            batch.m_binding.C2SemanticFingerprint = *context.C2SemanticFingerprint;
            batch.m_binding.C2FingerprintVersion.assign(context.C2FingerprintVersion);
            batch.m_binding.ScanPolicyVersion.assign(context.ScanPolicyVersion);
            batch.m_binding.ScanLimits = context.ScanLimits;
            batch.m_binding.PreviewLimits = context.PreviewLimits;
            batch.m_limits = limits;
            batch.m_entries.reserve(candidates.size());
            for (const auto& candidate : candidates)
            {
                const auto& request = *candidate.Request;
                PreparedExactByteReplacementEntry entry;
                entry.m_relativePath.assign(request.RelativePath);
                entry.m_desiredLogicalId.assign(request.DesiredLogicalId);
                entry.m_observedPhysicalId.assign(request.ObservedPhysicalId);
                entry.m_observedKind = request.ObservedKind;
                entry.m_beforeSize = request.ExpectedBeforeSize;
                entry.m_beforeBlake3 = candidate.BeforeHash;
                entry.m_afterSize = request.ExpectedAfterSize;
                entry.m_afterBlake3 = candidate.AfterHash;
                entry.m_noOp = candidate.NoOp;
                if (!candidate.NoOp)
                {
                    entry.m_beforeBytes.emplace(CopyBytes(request.BeforeBytes));
                    entry.m_afterBytes.emplace(CopyBytes(request.AfterBytes));
                }
                batch.m_entries.push_back(std::move(entry));
            }
            batch.m_batchIdentity = ComputeBatchIdentity(context, candidates, limits);
            batch.m_ready = true;
            batch.m_retainedSnapshotBytes = retainedSnapshotBytes;
            batch.m_encodedJournalBytesRequired = encodedBytesRequired;
            batch.m_changedEntries = changedEntries;
            batch.m_noOpEntries = noOpEntries;
            batch.m_processedInputBytes = processedInputBytes;
            batch.m_metadataBytes = metadataBytes;
            batch.m_canonicalIdentityBytes = canonicalBytes;

            ExactByteReplacementPreparationResult result;
            result.Batch.emplace(std::move(batch));
            return result;
        }
        catch (const std::bad_alloc&)
        {
            return Fail(ExactByteReplacementPreparationError::AllocationFailure);
        }
        catch (...)
        {
            return Fail(ExactByteReplacementPreparationError::InvalidBinding);
        }
    }

    bool ExactByteReplacementPreparer::LimitsAreValid(
        const ExactByteReplacementPreparationLimits& limits) noexcept
    {
        return ArePreparationLimitsValid(limits);
    }
}
