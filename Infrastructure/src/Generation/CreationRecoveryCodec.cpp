#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include "CreationRecoveryCodecInternal.hpp"

#include "CreationIntentCanonical.hpp"
#include "GenerationPathValidation.hpp"

#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <blake3.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <utility>

namespace BootstrapForge::Infrastructure::Generation
{
    namespace
    {
        using Domain::Types::Hash;
        using Detail::CreationIntentCanonicalFields;
        using Detail::CreationIntentCanonicalParent;

        constexpr std::array<std::byte, 8> Magic{
            static_cast<std::byte>('B'), static_cast<std::byte>('F'),
            static_cast<std::byte>('C'), static_cast<std::byte>('R'),
            static_cast<std::byte>('E'), static_cast<std::byte>('A'),
            static_cast<std::byte>('\r'), static_cast<std::byte>('\n')};
        constexpr std::uint32_t Version = 1;
        constexpr std::uint8_t IntentPhase = 1;
        constexpr std::uint8_t StagePhase = 2;
        constexpr std::string_view WorkspaceIdentityPrefix = "bf-win-workspace-v1|vol=";
        constexpr std::string_view IntentDomain = "BootstrapForge/ExactRegularFileCreateIntent/v1";

        CreationRecoveryFailure Fail(CreationRecoveryError code) noexcept
        {
            return CreationRecoveryFailure{code};
        }

        bool Add(std::size_t& value, std::size_t amount, std::size_t limit) noexcept
        {
            if (value > limit || amount > limit - value) return false;
            value += amount;
            return true;
        }

        Hash HashBytes(std::span<const std::byte> bytes) noexcept
        {
            std::array<std::byte, Hash::Size> result{};
            blake3_hasher hasher{};
            blake3_hasher_init(&hasher);
            if (!bytes.empty())
                blake3_hasher_update(&hasher, reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
            blake3_hasher_finalize(&hasher, reinterpret_cast<std::uint8_t*>(result.data()), result.size());
            return Hash(result);
        }

        class Writer final
        {
        public:
            enum class Mode { Measure, Output, Compare };
            Writer(std::size_t maximum) noexcept : m_mode(Mode::Measure), m_maximum(maximum) {}
            Writer(std::vector<std::byte>& output, std::size_t maximum) noexcept
                : m_mode(Mode::Output), m_maximum(maximum), m_output(&output) {}
            Writer(std::span<const std::byte> expected, std::size_t maximum) noexcept
                : m_mode(Mode::Compare), m_maximum(maximum), m_expected(expected) {}

            bool U8(std::uint8_t value) { return Raw(&value, 1); }
            bool U16(std::uint16_t value)
            {
                std::array<std::uint8_t, 2> bytes{};
                for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(value >> (i * 8));
                return Raw(bytes.data(), bytes.size());
            }
            bool U32(std::uint32_t value)
            {
                std::array<std::uint8_t, 4> bytes{};
                for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(value >> (i * 8));
                return Raw(bytes.data(), bytes.size());
            }
            bool U64(std::uint64_t value)
            {
                std::array<std::uint8_t, 8> bytes{};
                for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(value >> (i * 8));
                return Raw(bytes.data(), bytes.size());
            }
            bool String(std::string_view value)
            {
                return U64(static_cast<std::uint64_t>(value.size())) && Raw(value.data(), value.size());
            }
            bool StringOfLength(std::size_t length)
            {
                return m_mode == Mode::Measure &&
                    U64(static_cast<std::uint64_t>(length)) && Raw(nullptr, length);
            }
            bool HashValue(const Hash& value) { return Raw(value.Bytes().data(), value.Bytes().size()); }
            bool Bytes(std::span<const std::byte> value)
            {
                return U64(static_cast<std::uint64_t>(value.size())) && Raw(value.data(), value.size());
            }
            bool Raw(const void* data, std::size_t size)
            {
                const std::size_t offset = m_size;
                if (!m_good || !Add(m_size, size, m_maximum)) return m_good = false;
                if (m_mode == Mode::Output)
                {
                    const auto* begin = static_cast<const std::byte*>(data);
                    if (size != 0) m_output->insert(m_output->end(), begin, begin + size);
                }
                else if (m_mode == Mode::Compare)
                {
                    if (offset > m_expected.size() || size > m_expected.size() - offset ||
                        (size != 0 && std::memcmp(m_expected.data() + offset, data, size) != 0))
                        return m_good = false;
                }
                return true;
            }
            [[nodiscard]] bool Good() const noexcept { return m_good; }
            [[nodiscard]] std::size_t Size() const noexcept { return m_size; }
        private:
            Mode m_mode;
            std::size_t m_maximum;
            std::size_t m_size = 0;
            std::vector<std::byte>* m_output = nullptr;
            std::span<const std::byte> m_expected;
            bool m_good = true;
        };

        class Reader final
        {
        public:
            explicit Reader(std::span<const std::byte> bytes) noexcept : m_bytes(bytes) {}
            bool Raw(void* output, std::size_t size) noexcept
            {
                if (m_offset > m_bytes.size() || size > m_bytes.size() - m_offset) return false;
                if (size != 0) std::memcpy(output, m_bytes.data() + m_offset, size);
                m_offset += size;
                return true;
            }
            bool U8(std::uint8_t& value) noexcept { return Raw(&value, 1); }
            bool U16(std::uint16_t& value) noexcept
            {
                std::array<std::uint8_t, 2> b{}; if (!Raw(b.data(), b.size())) return false;
                value = static_cast<std::uint16_t>(b[0] | (static_cast<std::uint16_t>(b[1]) << 8)); return true;
            }
            bool U32(std::uint32_t& value) noexcept
            {
                std::array<std::uint8_t, 4> b{}; if (!Raw(b.data(), b.size())) return false;
                value = 0; for (std::size_t i = 0; i < b.size(); ++i) value |= static_cast<std::uint32_t>(b[i]) << (i * 8); return true;
            }
            bool U64(std::uint64_t& value) noexcept
            {
                std::array<std::uint8_t, 8> b{}; if (!Raw(b.data(), b.size())) return false;
                value = 0; for (std::size_t i = 0; i < b.size(); ++i) value |= static_cast<std::uint64_t>(b[i]) << (i * 8); return true;
            }
            bool String(std::string_view& value, std::size_t maximum) noexcept
            {
                std::uint64_t length = 0;
                if (!U64(length) || length > maximum || length > std::numeric_limits<std::size_t>::max() ||
                    static_cast<std::size_t>(length) > m_bytes.size() - m_offset) return false;
                value = std::string_view(reinterpret_cast<const char*>(m_bytes.data() + m_offset),
                    static_cast<std::size_t>(length));
                m_offset += static_cast<std::size_t>(length); return true;
            }
            bool HashValue(Hash& value) noexcept
            {
                std::array<std::byte, Hash::Size> b{}; if (!Raw(b.data(), b.size())) return false;
                value = Hash(b); return true;
            }
            bool Bytes(std::span<const std::byte>& value, std::uint64_t length, std::size_t maximum) noexcept
            {
                if (length > maximum || length > std::numeric_limits<std::size_t>::max() ||
                    static_cast<std::size_t>(length) > m_bytes.size() - m_offset) return false;
                value = m_bytes.subspan(m_offset, static_cast<std::size_t>(length));
                m_offset += static_cast<std::size_t>(length); return true;
            }
            [[nodiscard]] std::size_t Offset() const noexcept { return m_offset; }
            [[nodiscard]] bool Done() const noexcept { return m_offset == m_bytes.size(); }
        private:
            std::span<const std::byte> m_bytes;
            std::size_t m_offset = 0;
        };

        bool WriteHeader(Writer& w, std::uint8_t phase, std::size_t payloadLength)
        {
            return w.Raw(Magic.data(), Magic.size()) && w.U32(Version) && w.U8(phase) &&
                w.U8(0) && w.U16(0) && w.U64(static_cast<std::uint64_t>(payloadLength));
        }

        bool ReadHeader(std::span<const std::byte> encoded, std::uint8_t& phase,
            std::span<const std::byte>& payload, Hash& payloadHash, CreationRecoveryError& error,
            const CreationRecoveryLimits& limits) noexcept
        {
            if (encoded.size() < CreationRecoveryCodec::HeaderBytes + CreationRecoveryCodec::TrailerBytes)
            { error = CreationRecoveryError::Truncated; return false; }
            if (encoded.size() > limits.MaxRecordBytes)
            { error = CreationRecoveryError::RecordLimitExceeded; return false; }
            // A standalone phase is still required to fit within the pair's
            // aggregate budget; the second phase is checked when paired.
            if (encoded.size() > limits.MaxPairBytes)
            { error = CreationRecoveryError::PairLimitExceeded; return false; }
            Reader r(encoded);
            std::array<std::byte, 8> magic{};
            std::uint32_t version = 0; std::uint8_t flags = 0; std::uint16_t reserved = 0; std::uint64_t payloadSize = 0;
            if (!r.Raw(magic.data(), magic.size()) || !r.U32(version) || !r.U8(phase) ||
                !r.U8(flags) || !r.U16(reserved) || !r.U64(payloadSize))
            { error = CreationRecoveryError::Truncated; return false; }
            if (magic != Magic) { error = CreationRecoveryError::UnsupportedVersion; return false; }
            if (version != Version) { error = CreationRecoveryError::UnsupportedVersion; return false; }
            if (phase != IntentPhase && phase != StagePhase) { error = CreationRecoveryError::UnsupportedPhase; return false; }
            if (flags != 0 || reserved != 0) { error = CreationRecoveryError::InvalidFlags; return false; }
            const std::size_t remaining = encoded.size() - CreationRecoveryCodec::HeaderBytes - CreationRecoveryCodec::TrailerBytes;
            if (payloadSize > std::numeric_limits<std::size_t>::max() || payloadSize > remaining)
            { error = CreationRecoveryError::Truncated; return false; }
            if (payloadSize < remaining) { error = CreationRecoveryError::TrailingData; return false; }
            payload = encoded.subspan(CreationRecoveryCodec::HeaderBytes, remaining);
            std::array<std::byte, Hash::Size> trailer{};
            std::memcpy(trailer.data(), encoded.data() + CreationRecoveryCodec::HeaderBytes + remaining, trailer.size());
            payloadHash = Hash(trailer);
            if (HashBytes(payload) != payloadHash) { error = CreationRecoveryError::IntegrityMismatch; return false; }
            return true;
        }

        template<class PayloadWriter>
        bool EncodeRecord(std::uint8_t phase, std::size_t cap, PayloadWriter&& payloadWriter,
            std::vector<std::byte>& bytes, Hash& payloadIntegrity, Hash& fullFingerprint)
        {
            Writer measure(cap);
            if (!payloadWriter(measure) || !measure.Good()) return false;
            std::size_t total = CreationRecoveryCodec::HeaderBytes;
            if (!Add(total, measure.Size(), cap) || !Add(total, CreationRecoveryCodec::TrailerBytes, cap)) return false;
            bytes.reserve(total);
            Writer output(bytes, cap);
            if (!WriteHeader(output, phase, measure.Size()) || !payloadWriter(output) || !output.Good()) return false;
            const auto payload = std::span<const std::byte>(bytes).subspan(CreationRecoveryCodec::HeaderBytes, measure.Size());
            payloadIntegrity = HashBytes(payload);
            if (!output.Raw(payloadIntegrity.Bytes().data(), payloadIntegrity.Bytes().size()) ||
                output.Size() != total || bytes.size() != total) return false;
            fullFingerprint = HashBytes(bytes);
            return true;
        }

        bool WriteHash(Writer& w, const Hash& h) { return w.HashValue(h); }
        bool WriteDesiredPolicy(Writer& w, const Application::Manifest::DesiredManifestValidationPolicy& p)
        {
            return w.U64(p.MaxManifestBytes) && w.U32(p.MaxResourcesAndRelationships) && w.U32(p.MaxPathBytes) &&
                w.U64(p.MaxFileContentBytes) && w.U64(p.MaxTotalContentBytes) && w.U32(p.MaxNestingDepth) &&
                w.U32(p.MaxStructuralEvents) && w.U32(p.MaxDiagnostics);
        }
        bool WriteScanLimits(Writer& w, const Filesystem::PhysicalSnapshotLimits& p)
        {
            return w.U64(p.MaxEntries) && w.U64(p.MaxDepth) && w.U64(p.MaxPathBytes) &&
                w.U64(p.MaxFileBytes) && w.U64(p.MaxAggregateBytes) && w.U64(p.MaxDiagnostics);
        }
        bool WritePreviewLimits(Writer& w, const Reconciliation::ReconciliationPreviewLimits& p)
        {
            return w.U64(p.MaxEntries) && w.U64(p.MaxExcludedEntries) && w.U64(p.MaxPathBytes) &&
                w.U64(p.MaxTotalPathBytes) && w.U64(p.MaxRetainedTextBytes) && w.U64(p.MaxFingerprintBytes) &&
                w.U64(p.MaxDiagnostics);
        }
        bool WriteIntentLimits(Writer& w, const ExactFileCreationIntentLimits& p)
        {
            return w.U64(p.MaxPathBytes) && w.U64(p.MaxComponentBytes) && w.U64(p.MaxLogicalIdBytes) &&
                w.U64(p.MaxPreviewEntries) && w.U64(p.MaxParentDirectories) && w.U64(p.MaxDesiredFileBytes) &&
                w.U64(p.MaxMetadataBytes) && w.U64(p.MaxCanonicalBytes);
        }
        bool WriteDeferred(Writer& w, const ExactFileCreationDeferredScope& d)
        {
            return w.U64(d.PreviewEntries) && w.U64(d.OtherCreateCandidates) && w.U64(d.DeferredUpdateCandidates) &&
                w.U64(d.UnchangedEntries) && w.U64(d.InformationalUnmanagedExtras);
        }

        struct IntentView final
        {
            std::uint64_t OperationId = 0;
            std::uint32_t OperationKind = 1;
            std::string_view WorkspaceIdentity, RootVersion, RootPath, RootPhysicalId;
            std::string_view JournalDirectoryPath, JournalDirectoryPhysicalId;
            std::string_view IntentName, StageJournalName, StageLeaf;
            std::uint32_t ManifestVersion = 0;
            bool ExplicitRoot = false, ExplicitEmpty = false;
            Hash RawManifestHash;
            std::string_view DesiredPolicyVersion;
            Application::Manifest::DesiredManifestValidationPolicy DesiredPolicy;
            Hash C2Fingerprint, IntentIdentity;
            std::string_view C2Version, ScanPolicy;
            Filesystem::PhysicalSnapshotLimits ScanLimits;
            Reconciliation::ReconciliationPreviewLimits PreviewLimits;
            ExactFileCreationIntentLimits IntentLimits;
            std::string_view RelativePath, LogicalId;
            std::uint8_t Kind = 0, Preimage = 0, DestinationObservation = 0;
            std::uint64_t DesiredSize = 0;
            Hash DesiredHash;
            std::span<const std::byte> DesiredBytes;
            std::array<CreationIntentCanonicalParent, 256> ParentViews{};
            std::array<std::string_view, 256> ParentPhysicalIds{};
            std::size_t ParentCount = 0;
            ExactFileCreationDeferredScope Deferred;
        };

        bool ReadSize(Reader& r, std::size_t& value) noexcept
        {
            std::uint64_t n = 0;
            if (!r.U64(n) || n > std::numeric_limits<std::size_t>::max()) return false;
            value = static_cast<std::size_t>(n); return true;
        }
        bool ReadDesiredPolicy(Reader& r, Application::Manifest::DesiredManifestValidationPolicy& p) noexcept
        {
            return r.U64(p.MaxManifestBytes) && r.U32(p.MaxResourcesAndRelationships) && r.U32(p.MaxPathBytes) &&
                r.U64(p.MaxFileContentBytes) && r.U64(p.MaxTotalContentBytes) && r.U32(p.MaxNestingDepth) &&
                r.U32(p.MaxStructuralEvents) && r.U32(p.MaxDiagnostics);
        }
        bool ReadScanLimits(Reader& r, Filesystem::PhysicalSnapshotLimits& p) noexcept
        {
            return ReadSize(r, p.MaxEntries) && ReadSize(r, p.MaxDepth) && ReadSize(r, p.MaxPathBytes) &&
                ReadSize(r, p.MaxFileBytes) && ReadSize(r, p.MaxAggregateBytes) && ReadSize(r, p.MaxDiagnostics);
        }
        bool ReadPreviewLimits(Reader& r, Reconciliation::ReconciliationPreviewLimits& p) noexcept
        {
            return ReadSize(r, p.MaxEntries) && ReadSize(r, p.MaxExcludedEntries) && ReadSize(r, p.MaxPathBytes) &&
                ReadSize(r, p.MaxTotalPathBytes) && ReadSize(r, p.MaxRetainedTextBytes) &&
                ReadSize(r, p.MaxFingerprintBytes) && ReadSize(r, p.MaxDiagnostics);
        }
        bool ReadIntentLimits(Reader& r, ExactFileCreationIntentLimits& p) noexcept
        {
            return ReadSize(r, p.MaxPathBytes) && ReadSize(r, p.MaxComponentBytes) && ReadSize(r, p.MaxLogicalIdBytes) &&
                ReadSize(r, p.MaxPreviewEntries) && ReadSize(r, p.MaxParentDirectories) &&
                ReadSize(r, p.MaxDesiredFileBytes) && ReadSize(r, p.MaxMetadataBytes) && ReadSize(r, p.MaxCanonicalBytes);
        }
        bool ReadDeferred(Reader& r, ExactFileCreationDeferredScope& d) noexcept
        {
            return ReadSize(r, d.PreviewEntries) && ReadSize(r, d.OtherCreateCandidates) &&
                ReadSize(r, d.DeferredUpdateCandidates) && ReadSize(r, d.UnchangedEntries) &&
                ReadSize(r, d.InformationalUnmanagedExtras);
        }

        bool WriteIntentPayload(Writer& w, const IntentView& v)
        {
            if (!w.U64(v.OperationId) || !w.U32(v.OperationKind) || !w.String(v.WorkspaceIdentity) || !w.String(v.RootVersion) ||
                !w.String(v.RootPath) || !w.String(v.RootPhysicalId) || !w.String(v.JournalDirectoryPath) ||
                !w.String(v.JournalDirectoryPhysicalId) || !w.String(v.IntentName) ||
                !w.String(v.StageJournalName) || !w.String(v.StageLeaf) || !w.U32(v.ManifestVersion) ||
                !w.U8(v.ExplicitRoot ? 1 : 0) || !w.U8(v.ExplicitEmpty ? 1 : 0) ||
                !WriteHash(w, v.RawManifestHash) || !w.String(v.DesiredPolicyVersion) ||
                !WriteDesiredPolicy(w, v.DesiredPolicy) || !WriteHash(w, v.C2Fingerprint) ||
                !WriteHash(w, v.IntentIdentity) || !w.String(v.C2Version) || !w.String(v.ScanPolicy) ||
                !WriteScanLimits(w, v.ScanLimits) || !WritePreviewLimits(w, v.PreviewLimits) ||
                !WriteIntentLimits(w, v.IntentLimits) || !w.String(v.RelativePath) || !w.String(v.LogicalId) ||
                !w.U8(v.Kind) || !w.U8(v.Preimage) || !w.U8(v.DestinationObservation) ||
                !w.U64(v.DesiredSize) || !WriteHash(w, v.DesiredHash) ||
                !w.Bytes(v.DesiredBytes) || !w.U32(static_cast<std::uint32_t>(v.ParentCount))) return false;
            for (std::size_t i = 0; i < v.ParentCount; ++i)
                if (!w.String(v.ParentViews[i].RelativePath) || !w.String(v.ParentViews[i].PhysicalId) ||
                    !w.U8(v.ParentViews[i].Kind)) return false;
            return WriteDeferred(w, v.Deferred);
        }

        struct StageView final
        {
            std::uint64_t OperationId = 0;
            std::uint32_t OperationKind = 1;
            Hash IntentFullHash;
            std::string_view WorkspaceIdentity, RootVersion, RootPath, RootPhysicalId;
            std::string_view JournalDirectoryPath, JournalDirectoryPhysicalId;
            std::string_view IntentName, StageJournalName, StageLeaf, RelativePath;
            Hash IntentIdentity;
            std::uint64_t DesiredSize = 0;
            Hash DesiredHash;
            std::string_view StagePhysicalId;
            std::uint64_t StageSize = 0;
            Hash StageHash;
        };

        bool WriteStagePayload(Writer& w, const StageView& v,
            std::optional<std::size_t> stagePhysicalIdBytes = std::nullopt)
        {
            return w.U64(v.OperationId) && w.U32(v.OperationKind) && WriteHash(w, v.IntentFullHash) &&
                w.String(v.WorkspaceIdentity) && w.String(v.RootVersion) && w.String(v.RootPath) &&
                w.String(v.RootPhysicalId) && w.String(v.JournalDirectoryPath) &&
                w.String(v.JournalDirectoryPhysicalId) && w.String(v.IntentName) &&
                w.String(v.StageJournalName) && w.String(v.StageLeaf) && w.String(v.RelativePath) &&
                WriteHash(w, v.IntentIdentity) && w.U64(v.DesiredSize) && WriteHash(w, v.DesiredHash) &&
                (stagePhysicalIdBytes ? w.StringOfLength(*stagePhysicalIdBytes) : w.String(v.StagePhysicalId)) &&
                w.U64(v.StageSize) && WriteHash(w, v.StageHash);
        }

        bool AddMetadata(std::size_t& total, std::string_view value, std::size_t cap) noexcept
        { return Add(total, value.size(), cap); }

        bool IsValidDesiredPolicy(const Application::Manifest::DesiredManifestValidationPolicy& p) noexcept
        {
            return p.MaxManifestBytes > 0 && p.MaxManifestBytes <= 64ull * 1024 * 1024 &&
                p.MaxResourcesAndRelationships > 0 && p.MaxResourcesAndRelationships <= 16'384 &&
                p.MaxPathBytes > 0 && p.MaxPathBytes <= 4'096 &&
                p.MaxFileContentBytes <= 48ull * 1024 * 1024 &&
                p.MaxTotalContentBytes <= 256ull * 1024 * 1024 &&
                p.MaxNestingDepth > 0 && p.MaxNestingDepth <= 16 &&
                p.MaxStructuralEvents > 0 && p.MaxStructuralEvents <= 262'144 && p.MaxDiagnostics <= 32;
        }

        std::string WorkspaceCandidate(const Filesystem::PhysicalSnapshotRootIdentity& root)
        {
            const auto physical = std::string_view(root.PhysicalId);
            const auto volStart = Detail::PhysicalIdPrefix.size();
            const auto separator = volStart + 16;
            return std::string(WorkspaceIdentityPrefix) + std::string(physical.substr(volStart, 16)) +
                "|file=" + std::string(physical.substr(separator + 1, 32)) + "|path=" + root.CanonicalPath;
        }

        std::string JournalDirectoryPath(std::string_view root)
        {
            std::string path(root);
            if (path.empty() || path.back() != '\\') path.push_back('\\');
            path += ".bootstrapforge\\journals";
            return path;
        }

        std::string IntentName(std::uint64_t id) { return "create-intent-" + std::to_string(id) + ".bfjournal"; }
        std::string StageJournalName(std::uint64_t id) { return "create-stage-" + std::to_string(id) + ".bfjournal"; }
        std::string StageLeaf(std::uint64_t id) { return ".bf-journal-stage-" + std::to_string(id) + "-0.tmp"; }

        bool ValidArtifactName(std::string_view name, std::string_view expected) noexcept
        { return name == expected && name.size() <= 128 && name.find_first_of("/\\:") == std::string_view::npos; }

        bool ValidateIntentView(const IntentView& v, const CreationRecoveryLimits& limits,
            CreationRecoveryError& error, std::size_t& metadataBytes)
        {
            metadataBytes = 0;
            if (v.ManifestVersion != 1 || v.OperationKind != 1 || v.ExplicitEmpty ||
                v.Kind != static_cast<std::uint8_t>(Application::Manifest::ManifestResourceKind::File) ||
                v.Preimage != static_cast<std::uint8_t>(ExactFileCreationPreimageState::Absent) ||
                v.DestinationObservation != static_cast<std::uint8_t>(ExactFileCreationObservedDestination::NotObservedInSnapshot))
            { error = CreationRecoveryError::InvalidField; return false; }
            if (v.RootVersion != "bf-win-root-v1" || v.ScanPolicy != Filesystem::PhysicalSnapshotPolicyVersion ||
                v.DesiredPolicyVersion != Application::Manifest::DesiredManifestValidationPolicyVersion ||
                v.C2Version != Reconciliation::ReconciliationPreview::FingerprintVersion())
            { error = CreationRecoveryError::InvalidField; return false; }
            if (!Filesystem::PhysicalFilesystemScanner::AreLimitsValid(v.ScanLimits) ||
                !Reconciliation::ReconciliationPreviewBuilder::AreLimitsValid(v.PreviewLimits) ||
                !ExactFileCreationIntentPreparer::LimitsAreValid(v.IntentLimits) || !IsValidDesiredPolicy(v.DesiredPolicy))
            { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
            if (v.RelativePath.empty() || v.RelativePath.size() > limits.MaxPathBytes ||
                v.LogicalId.empty() || v.LogicalId.size() > v.IntentLimits.MaxLogicalIdBytes ||
                !Detail::IsValidUtf8(v.LogicalId, true) || v.DesiredSize != v.DesiredBytes.size() ||
                v.DesiredSize > limits.MaxDesiredBytes || v.DesiredSize > v.IntentLimits.MaxDesiredFileBytes ||
                v.DesiredSize > v.DesiredPolicy.MaxFileContentBytes ||
                v.DesiredSize > v.DesiredPolicy.MaxTotalContentBytes ||
                v.ParentCount > v.IntentLimits.MaxParentDirectories ||
                v.ParentCount > v.ScanLimits.MaxDepth || v.Deferred.PreviewEntries > v.IntentLimits.MaxPreviewEntries ||
                v.Deferred.PreviewEntries > v.PreviewLimits.MaxEntries)
            { error = v.DesiredSize > limits.MaxDesiredBytes ? CreationRecoveryError::DesiredLimitExceeded : CreationRecoveryError::InvalidField; return false; }
            if (v.ParentCount > limits.MaxParents || v.ParentCount > v.ParentViews.size())
            { error = CreationRecoveryError::ParentLimitExceeded; return false; }
            bool reserved = false; std::size_t components = 0;
            if (!Detail::IsSafeRelativePath(v.RelativePath,
                    std::min(limits.MaxPathBytes, v.IntentLimits.MaxPathBytes),
                    std::min(limits.MaxComponentBytes, v.IntentLimits.MaxComponentBytes), reserved, components) ||
                components > v.ScanLimits.MaxDepth || v.RelativePath.size() > v.ScanLimits.MaxPathBytes ||
                v.RelativePath.size() > v.PreviewLimits.MaxPathBytes ||
                v.RelativePath.size() >= v.DesiredPolicy.MaxPathBytes)
            { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
            std::size_t deferredTotal = 0;
            if (v.Deferred.PreviewEntries == 0 ||
                !Add(deferredTotal, v.Deferred.OtherCreateCandidates, v.Deferred.PreviewEntries) ||
                !Add(deferredTotal, v.Deferred.DeferredUpdateCandidates, v.Deferred.PreviewEntries) ||
                !Add(deferredTotal, v.Deferred.UnchangedEntries, v.Deferred.PreviewEntries) ||
                !Add(deferredTotal, v.Deferred.InformationalUnmanagedExtras, v.Deferred.PreviewEntries) ||
                deferredTotal != v.Deferred.PreviewEntries - 1 ||
                v.Deferred.UnchangedEntries < v.ParentCount)
            { error = CreationRecoveryError::InvalidField; return false; }

            std::size_t intentMetadataBytes = 0;
            if (!AddMetadata(intentMetadataBytes, v.RootVersion, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.RootPath, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.RootPhysicalId, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.RelativePath, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.LogicalId, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.C2Version, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.DesiredPolicyVersion, v.IntentLimits.MaxMetadataBytes) ||
                !AddMetadata(intentMetadataBytes, v.ScanPolicy, v.IntentLimits.MaxMetadataBytes))
            { error = CreationRecoveryError::MetadataLimitExceeded; return false; }
            for (std::size_t i = 0; i < v.ParentCount; ++i)
                if (!AddMetadata(intentMetadataBytes, v.ParentViews[i].RelativePath,
                        v.IntentLimits.MaxMetadataBytes) ||
                    !AddMetadata(intentMetadataBytes, v.ParentViews[i].PhysicalId,
                        v.IntentLimits.MaxMetadataBytes))
                { error = CreationRecoveryError::MetadataLimitExceeded; return false; }
            if (!AddMetadata(metadataBytes, v.WorkspaceIdentity, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.RootVersion, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.RootPath, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.RootPhysicalId, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.JournalDirectoryPath, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.JournalDirectoryPhysicalId, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.IntentName, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.StageJournalName, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.StageLeaf, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.DesiredPolicyVersion, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.C2Version, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.ScanPolicy, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.RelativePath, limits.MaxMetadataBytes) ||
                !AddMetadata(metadataBytes, v.LogicalId, limits.MaxMetadataBytes))
            { error = CreationRecoveryError::MetadataLimitExceeded; return false; }
            for (std::size_t i = 0; i < v.ParentCount; ++i)
                if (!AddMetadata(metadataBytes, v.ParentViews[i].RelativePath, limits.MaxMetadataBytes) ||
                    !AddMetadata(metadataBytes, v.ParentViews[i].PhysicalId, limits.MaxMetadataBytes))
                { error = CreationRecoveryError::MetadataLimitExceeded; return false; }

            // All attacker-controlled text lengths are now under both the
            // E2 and codec caps before constructing owning root/path strings.
            Filesystem::PhysicalSnapshotRootIdentity root{std::string(v.RootVersion),
                std::string(v.RootPath), std::string(v.RootPhysicalId)};
            if (!Detail::IsSafeRootIdentity(root))
            { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
            const auto expectedWorkspace = WorkspaceCandidate(root);
            const auto expectedJournal = JournalDirectoryPath(v.RootPath);
            const auto expectedIntentName = IntentName(v.OperationId);
            const auto expectedStageName = StageJournalName(v.OperationId);
            const auto expectedStageLeaf = StageLeaf(v.OperationId);
            if (v.WorkspaceIdentity != expectedWorkspace || v.JournalDirectoryPath != expectedJournal ||
                !Detail::IsPhysicalId(v.JournalDirectoryPhysicalId) ||
                !Detail::SameVolume(v.JournalDirectoryPhysicalId, v.RootPhysicalId) ||
                v.JournalDirectoryPhysicalId == v.RootPhysicalId ||
                !ValidArtifactName(v.IntentName, expectedIntentName) ||
                !ValidArtifactName(v.StageJournalName, expectedStageName) ||
                v.IntentName == v.StageJournalName || v.StageLeaf != expectedStageLeaf)
            { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
            if (!Detail::IsPhysicalId(v.RootPhysicalId) || v.RawManifestHash.IsEmpty() ||
                v.C2Fingerprint.IsEmpty() || v.IntentIdentity.IsEmpty() || v.DesiredHash.IsEmpty())
            { error = CreationRecoveryError::InvalidField; return false; }
            if (HashBytes(v.DesiredBytes) != v.DesiredHash)
            { error = CreationRecoveryError::ContentHashMismatch; return false; }

            std::array<std::string_view, 256> expectedParents{};
            std::size_t expectedCount = 0;
            for (std::size_t i = 0; i < v.RelativePath.size(); ++i)
                if (v.RelativePath[i] == '/')
                {
                    if (expectedCount >= expectedParents.size()) { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
                    expectedParents[expectedCount++] = v.RelativePath.substr(0, i);
                }
            if (expectedCount != v.ParentCount) { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
            std::array<std::string_view, 258> ids{};
            std::size_t idCount = 0;
            ids[idCount++] = v.RootPhysicalId;
            ids[idCount++] = v.JournalDirectoryPhysicalId;
            for (std::size_t i = 0; i < v.ParentCount; ++i)
            {
                const auto& p = v.ParentViews[i];
                if (p.RelativePath != expectedParents[i] || p.Kind != static_cast<std::uint8_t>(Domain::Models::ResourceKind::Directory) ||
                    !Detail::IsPhysicalId(p.PhysicalId) || !Detail::SameVolume(p.PhysicalId, v.RootPhysicalId))
                { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
                for (std::size_t j = 0; j < idCount; ++j)
                    if (ids[j] == p.PhysicalId) { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
                ids[idCount++] = p.PhysicalId;
            }
            std::array<CreationIntentCanonicalParent, 256> parents{};
            for (std::size_t i = 0; i < v.ParentCount; ++i) parents[i] = v.ParentViews[i];
            CreationIntentCanonicalFields canonical;
            canonical.ManifestVersion = v.ManifestVersion; canonical.HasExplicitRoot = v.ExplicitRoot;
            canonical.IsExplicitEmpty = v.ExplicitEmpty; canonical.RawManifestHash = v.RawManifestHash;
            canonical.DesiredPolicy = &v.DesiredPolicy; canonical.C2Fingerprint = v.C2Fingerprint;
            canonical.C2FingerprintVersion = v.C2Version; canonical.ScanPolicyVersion = v.ScanPolicy;
            canonical.Root = &root; canonical.ScanLimits = &v.ScanLimits; canonical.PreviewLimits = &v.PreviewLimits;
            canonical.IntentLimits = &v.IntentLimits; canonical.RelativePath = v.RelativePath;
            canonical.LogicalId = v.LogicalId; canonical.DesiredSize = v.DesiredSize;
            canonical.DesiredHash = v.DesiredHash; canonical.Parents = std::span(parents.data(), v.ParentCount);
            canonical.Deferred = v.Deferred;
            const auto actual = Detail::ComputeCreationIntentIdentity(canonical, v.IntentLimits.MaxCanonicalBytes);
            if (!actual.Valid) { error = CreationRecoveryError::InvalidField; return false; }
            if (actual.Identity != v.IntentIdentity) { error = CreationRecoveryError::SemanticIdentityMismatch; return false; }
            return true;
        }

        bool ReadIntentPayload(std::span<const std::byte> payload, const CreationRecoveryLimits& limits,
            IntentView& v, CreationRecoveryError& error) noexcept
        {
            Reader r(payload);
            std::uint8_t explicitRoot = 0, explicitEmpty = 0;
            std::uint64_t dataSize = 0;
            std::uint32_t parentCount = 0;
            if (!r.U64(v.OperationId) || !r.U32(v.OperationKind) || !r.String(v.WorkspaceIdentity, limits.MaxMetadataBytes) ||
                !r.String(v.RootVersion, 64) || !r.String(v.RootPath, 32'768) ||
                !r.String(v.RootPhysicalId, 128) || !r.String(v.JournalDirectoryPath, 32'832) ||
                !r.String(v.JournalDirectoryPhysicalId, 128) || !r.String(v.IntentName, 128) ||
                !r.String(v.StageJournalName, 128) || !r.String(v.StageLeaf, 128) ||
                !r.U32(v.ManifestVersion) || !r.U8(explicitRoot) || !r.U8(explicitEmpty) ||
                explicitRoot > 1 || explicitEmpty > 1 || !r.HashValue(v.RawManifestHash) ||
                !r.String(v.DesiredPolicyVersion, 64) || !ReadDesiredPolicy(r, v.DesiredPolicy) ||
                !r.HashValue(v.C2Fingerprint) || !r.HashValue(v.IntentIdentity) ||
                !r.String(v.C2Version, 64) || !r.String(v.ScanPolicy, 64) ||
                !ReadScanLimits(r, v.ScanLimits) || !ReadPreviewLimits(r, v.PreviewLimits) ||
                !ReadIntentLimits(r, v.IntentLimits) || !r.String(v.RelativePath, limits.MaxPathBytes) ||
                !r.String(v.LogicalId, 256) || !r.U8(v.Kind) || !r.U8(v.Preimage) ||
                !r.U8(v.DestinationObservation) || !r.U64(v.DesiredSize) ||
                !r.HashValue(v.DesiredHash) || !r.U64(dataSize) ||
                !r.Bytes(v.DesiredBytes, dataSize, limits.MaxDesiredBytes) || !r.U32(parentCount))
            { error = CreationRecoveryError::Truncated; return false; }
            if (parentCount > limits.MaxParents || parentCount > v.ParentViews.size())
            { error = CreationRecoveryError::ParentLimitExceeded; return false; }
            v.ExplicitRoot = explicitRoot != 0; v.ExplicitEmpty = explicitEmpty != 0;
            v.ParentCount = parentCount;
            for (std::size_t i = 0; i < v.ParentCount; ++i)
            {
                if (!r.String(v.ParentViews[i].RelativePath, limits.MaxPathBytes) ||
                    !r.String(v.ParentViews[i].PhysicalId, 128) || !r.U8(v.ParentViews[i].Kind))
                { error = CreationRecoveryError::Truncated; return false; }
            }
            if (!ReadDeferred(r, v.Deferred))
            { error = CreationRecoveryError::Truncated; return false; }
            if (!r.Done()) { error = CreationRecoveryError::TrailingData; return false; }
            return true;
        }

        bool WriteIntentHeaderAndPayload(Writer& w, const IntentView& v)
        { return WriteIntentPayload(w, v); }

        bool CanonicalIntentEncoding(std::span<const std::byte> encoded, const IntentView& view,
            std::size_t payloadBytes, const Hash& trailer)
        {
            Writer w(encoded, encoded.size());
            return WriteHeader(w, IntentPhase, payloadBytes) && WriteIntentHeaderAndPayload(w, view) &&
                w.Raw(trailer.Bytes().data(), trailer.Bytes().size()) && w.Good() && w.Size() == encoded.size();
        }

        bool ReadStagePayload(std::span<const std::byte> payload, const CreationRecoveryLimits& limits,
            StageView& v, CreationRecoveryError& error) noexcept
        {
            Reader r(payload);
            if (!r.U64(v.OperationId) || !r.U32(v.OperationKind) || !r.HashValue(v.IntentFullHash) ||
                !r.String(v.WorkspaceIdentity, limits.MaxMetadataBytes) || !r.String(v.RootVersion, 64) ||
                !r.String(v.RootPath, 32'768) || !r.String(v.RootPhysicalId, 128) ||
                !r.String(v.JournalDirectoryPath, 32'832) || !r.String(v.JournalDirectoryPhysicalId, 128) ||
                !r.String(v.IntentName, 128) || !r.String(v.StageJournalName, 128) ||
                !r.String(v.StageLeaf, 128) || !r.String(v.RelativePath, limits.MaxPathBytes) ||
                !r.HashValue(v.IntentIdentity) || !r.U64(v.DesiredSize) || !r.HashValue(v.DesiredHash) ||
                !r.String(v.StagePhysicalId, 128) || !r.U64(v.StageSize) || !r.HashValue(v.StageHash))
            { error = CreationRecoveryError::Truncated; return false; }
            if (!r.Done()) { error = CreationRecoveryError::TrailingData; return false; }
            return true;
        }

        bool CanonicalStageEncoding(std::span<const std::byte> encoded, const StageView& view,
            std::size_t payloadBytes, const Hash& trailer)
        {
            Writer w(encoded, encoded.size());
            return WriteHeader(w, StagePhase, payloadBytes) && WriteStagePayload(w, view) &&
                w.Raw(trailer.Bytes().data(), trailer.Bytes().size()) && w.Good() && w.Size() == encoded.size();
        }

        bool ValidateStageView(const StageView& v, const CreationRecoveryLimits& limits,
            CreationRecoveryError& error)
        {
            Filesystem::PhysicalSnapshotRootIdentity root{std::string(v.RootVersion), std::string(v.RootPath), std::string(v.RootPhysicalId)};
            std::size_t metadata = 0;
            if (!AddMetadata(metadata, v.WorkspaceIdentity, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.RootVersion, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.RootPath, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.RootPhysicalId, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.JournalDirectoryPath, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.JournalDirectoryPhysicalId, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.IntentName, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.StageJournalName, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.StageLeaf, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.RelativePath, limits.MaxMetadataBytes) ||
                !AddMetadata(metadata, v.StagePhysicalId, limits.MaxMetadataBytes))
            { error = CreationRecoveryError::MetadataLimitExceeded; return false; }
            if (!Detail::IsSafeRootIdentity(root) || v.RootVersion != "bf-win-root-v1" || v.OperationKind != 1 ||
                v.WorkspaceIdentity != WorkspaceCandidate(root) ||
                v.JournalDirectoryPath != JournalDirectoryPath(v.RootPath) ||
                !Detail::IsPhysicalId(v.JournalDirectoryPhysicalId) ||
                !Detail::SameVolume(v.JournalDirectoryPhysicalId, v.RootPhysicalId) ||
                v.JournalDirectoryPhysicalId == v.RootPhysicalId ||
                !Detail::IsPhysicalId(v.StagePhysicalId) || !Detail::SameVolume(v.StagePhysicalId, v.RootPhysicalId) ||
                v.IntentFullHash.IsEmpty() || v.IntentIdentity.IsEmpty() || v.DesiredHash.IsEmpty() || v.StageHash.IsEmpty() ||
                v.StagePhysicalId == v.RootPhysicalId || v.StagePhysicalId == v.JournalDirectoryPhysicalId ||
                v.DesiredSize > limits.MaxDesiredBytes || v.StageSize != v.DesiredSize || v.StageHash != v.DesiredHash ||
                !ValidArtifactName(v.IntentName, IntentName(v.OperationId)) ||
                !ValidArtifactName(v.StageJournalName, StageJournalName(v.OperationId)) ||
                v.StageLeaf != StageLeaf(v.OperationId) || v.RelativePath.empty() ||
                v.RelativePath.size() > limits.MaxPathBytes)
            { error = v.DesiredSize > limits.MaxDesiredBytes ? CreationRecoveryError::DesiredLimitExceeded :
                CreationRecoveryError::InvalidPathOrIdentity; return false; }
            bool reserved = false; std::size_t components = 0;
            if (!Detail::IsSafeRelativePath(v.RelativePath, limits.MaxPathBytes,
                    limits.MaxComponentBytes, reserved, components) || components == 0)
            { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }
            if (components - 1 > limits.MaxParents)
            { error = CreationRecoveryError::ParentLimitExceeded; return false; }
            return true;
        }

        bool VerifyIntentEncoding(std::span<const std::byte> encoded, const CreationRecoveryLimits& limits,
            IntentView& view, Hash& payloadHash, Hash& fullHash, CreationRecoveryError& error)
        {
            std::uint8_t phase = 0; std::span<const std::byte> payload;
            if (!ReadHeader(encoded, phase, payload, payloadHash, error, limits)) return false;
            if (phase != IntentPhase) { error = CreationRecoveryError::UnsupportedPhase; return false; }
            if (!ReadIntentPayload(payload, limits, view, error)) return false;
            std::size_t metadata = 0;
            if (!ValidateIntentView(view, limits, error, metadata)) return false;
            if (!CanonicalIntentEncoding(encoded, view, payload.size(), payloadHash))
            { error = CreationRecoveryError::FullEncodingMismatch; return false; }
            fullHash = HashBytes(encoded);
            return true;
        }

        bool VerifyStageEncoding(std::span<const std::byte> encoded, const CreationRecoveryLimits& limits,
            StageView& view, Hash& payloadHash, Hash& fullHash, CreationRecoveryError& error)
        {
            std::uint8_t phase = 0; std::span<const std::byte> payload;
            if (!ReadHeader(encoded, phase, payload, payloadHash, error, limits)) return false;
            if (phase != StagePhase) { error = CreationRecoveryError::UnsupportedPhase; return false; }
            if (!ReadStagePayload(payload, limits, view, error)) return false;
            if (!ValidateStageView(view, limits, error)) return false;
            if (!CanonicalStageEncoding(encoded, view, payload.size(), payloadHash))
            { error = CreationRecoveryError::FullEncodingMismatch; return false; }
            fullHash = HashBytes(encoded);
            return true;
        }

        bool ValidatePairViews(const IntentView& iv, const StageView& sv,
            const Hash& intentFull, const Hash& stageFull,
            CreationRecoveryError& error) noexcept
        {
            if (sv.OperationId != iv.OperationId || sv.OperationKind != iv.OperationKind ||
                sv.IntentFullHash != intentFull || sv.WorkspaceIdentity != iv.WorkspaceIdentity ||
                sv.RootVersion != iv.RootVersion || sv.RootPath != iv.RootPath ||
                sv.RootPhysicalId != iv.RootPhysicalId ||
                sv.JournalDirectoryPath != iv.JournalDirectoryPath ||
                sv.JournalDirectoryPhysicalId != iv.JournalDirectoryPhysicalId ||
                sv.IntentName != iv.IntentName || sv.StageJournalName != iv.StageJournalName ||
                sv.StageLeaf != iv.StageLeaf || sv.RelativePath != iv.RelativePath ||
                sv.IntentIdentity != iv.IntentIdentity || sv.DesiredSize != iv.DesiredSize ||
                sv.DesiredHash != iv.DesiredHash || sv.StageSize != iv.DesiredSize ||
                sv.StageHash != iv.DesiredHash || sv.StagePhysicalId == iv.RootPhysicalId ||
                sv.StagePhysicalId == iv.JournalDirectoryPhysicalId || stageFull.IsEmpty())
            {
                error = CreationRecoveryError::InconsistentPair;
                return false;
            }
            for (std::size_t i = 0; i < iv.ParentCount; ++i)
            {
                if (sv.StagePhysicalId == iv.ParentViews[i].PhysicalId)
                {
                    error = CreationRecoveryError::InconsistentPair;
                    return false;
                }
            }
            return true;
        }
    }

    namespace Detail
    {
        namespace
        {
            bool IsCanonicalRootPathText(std::string_view path) noexcept
            {
                if (path.size() < 7 || path.size() > 32'768 ||
                    path.substr(0, 4) != "\\\\?\\" ||
                    !((path[4] >= 'A' && path[4] <= 'Z') ||
                      (path[4] >= 'a' && path[4] <= 'z')) ||
                    path[5] != ':' || path[6] != '\\' ||
                    (path.size() > 7 && path.back() == '\\') ||
                    path.find('/') != std::string_view::npos ||
                    !IsValidUtf8(path, true))
                    return false;
                std::size_t start = 7;
                while (start < path.size())
                {
                    const std::size_t separator = path.find('\\', start);
                    const std::size_t end = separator == std::string_view::npos
                        ? path.size() : separator;
                    const std::string_view component = path.substr(start, end - start);
                    if (component.empty() || component == "." || component == ".." ||
                        component.size() > 255 || component.back() == '.' ||
                        component.back() == ' ' || IsReservedRootDevice(component) ||
                        IsReservedComponent(component))
                        return false;
                    for (const unsigned char character : component)
                    {
                        if (character < 0x20 || character == '<' || character == '>' ||
                            character == ':' || character == '"' || character == '|' ||
                            character == '?' || character == '*')
                            return false;
                    }
                    if (separator == std::string_view::npos)
                        return true;
                    start = separator + 1;
                    if (start == path.size())
                        return false;
                }
                return true;
            }

            void ClearIntentProjection(CreationRecoveryIntentProjection& projection) noexcept
            {
                projection.WorkspaceIdentity.clear(); projection.RootVersion.clear();
                projection.RootPath.clear(); projection.RootPhysicalId.clear();
                projection.JournalDirectoryPath.clear(); projection.JournalDirectoryPhysicalId.clear();
                projection.IntentName.clear(); projection.StageJournalName.clear();
                projection.StageLeaf.clear(); projection.DesiredPolicyVersion.clear();
                projection.C2Version.clear(); projection.ScanPolicy.clear();
                projection.RelativePath.clear(); projection.LogicalId.clear();
                projection.Parents.clear(); projection = {};
            }

            void ClearStageProjection(CreationRecoveryStageProjection& projection) noexcept
            {
                projection.WorkspaceIdentity.clear(); projection.RootVersion.clear();
                projection.RootPath.clear(); projection.RootPhysicalId.clear();
                projection.JournalDirectoryPath.clear(); projection.JournalDirectoryPhysicalId.clear();
                projection.IntentName.clear(); projection.StageJournalName.clear();
                projection.StageLeaf.clear(); projection.RelativePath.clear();
                projection.StagePhysicalId.clear(); projection = {};
            }
        }

        bool ProjectCreationIntent(std::span<const std::byte> encoded,
            const CreationRecoveryLimits& limits, CreationRecoveryIntentProjection& projection,
            CreationRecoveryError& error) noexcept
        {
            try
            {
                ClearIntentProjection(projection);
                if (!CreationRecoveryCodec::LimitsAreValid(limits))
                { error = CreationRecoveryError::InvalidLimits; return false; }
                IntentView v;
                Hash payloadHash, fullHash;
                if (!VerifyIntentEncoding(encoded, limits, v, payloadHash, fullHash, error))
                    return false;
                CreationRecoveryIntentProjection value;
                value.OperationId = v.OperationId;
                value.OperationKind = v.OperationKind;
                value.WorkspaceIdentity = v.WorkspaceIdentity;
                value.RootVersion = v.RootVersion;
                value.RootPath = v.RootPath;
                value.RootPhysicalId = v.RootPhysicalId;
                value.JournalDirectoryPath = v.JournalDirectoryPath;
                value.JournalDirectoryPhysicalId = v.JournalDirectoryPhysicalId;
                value.IntentName = v.IntentName;
                value.StageJournalName = v.StageJournalName;
                value.StageLeaf = v.StageLeaf;
                value.ManifestVersion = v.ManifestVersion;
                value.ExplicitRoot = v.ExplicitRoot;
                value.ExplicitEmpty = v.ExplicitEmpty;
                value.RawManifestHash = v.RawManifestHash;
                value.DesiredPolicyVersion = v.DesiredPolicyVersion;
                value.DesiredPolicy = v.DesiredPolicy;
                value.C2Fingerprint = v.C2Fingerprint;
                value.IntentIdentity = v.IntentIdentity;
                value.C2Version = v.C2Version;
                value.ScanPolicy = v.ScanPolicy;
                value.ScanLimits = v.ScanLimits;
                value.PreviewLimits = v.PreviewLimits;
                value.IntentLimits = v.IntentLimits;
                value.RelativePath = v.RelativePath;
                value.LogicalId = v.LogicalId;
                value.Kind = v.Kind;
                value.Preimage = v.Preimage;
                value.DestinationObservation = v.DestinationObservation;
                value.DesiredSize = v.DesiredSize;
                value.DesiredHash = v.DesiredHash;
                value.DesiredBytesView = v.DesiredBytes;
                value.Deferred = v.Deferred;
                value.PayloadIntegrityBlake3 = payloadHash;
                value.FullEncodedBlake3 = fullHash;
                value.Parents.reserve(v.ParentCount);
                for (std::size_t i = 0; i < v.ParentCount; ++i)
                {
                    value.Parents.push_back({std::string(v.ParentViews[i].RelativePath),
                        std::string(v.ParentViews[i].PhysicalId), v.ParentViews[i].Kind});
                }
                projection = std::move(value);
                return true;
            }
            catch (...)
            {
                ClearIntentProjection(projection);
                error = CreationRecoveryError::AllocationFailure;
                return false;
            }
        }

        bool ProjectCreationStage(std::span<const std::byte> encoded,
            const CreationRecoveryLimits& limits, CreationRecoveryStageProjection& projection,
            CreationRecoveryError& error) noexcept
        {
            try
            {
                ClearStageProjection(projection);
                if (!CreationRecoveryCodec::LimitsAreValid(limits))
                { error = CreationRecoveryError::InvalidLimits; return false; }
                StageView v;
                Hash payloadHash, fullHash;
                if (!VerifyStageEncoding(encoded, limits, v, payloadHash, fullHash, error))
                    return false;
                CreationRecoveryStageProjection value;
                value.OperationId = v.OperationId;
                value.OperationKind = v.OperationKind;
                value.IntentFullEncodedBlake3 = v.IntentFullHash;
                value.WorkspaceIdentity = v.WorkspaceIdentity;
                value.RootVersion = v.RootVersion;
                value.RootPath = v.RootPath;
                value.RootPhysicalId = v.RootPhysicalId;
                value.JournalDirectoryPath = v.JournalDirectoryPath;
                value.JournalDirectoryPhysicalId = v.JournalDirectoryPhysicalId;
                value.IntentName = v.IntentName;
                value.StageJournalName = v.StageJournalName;
                value.StageLeaf = v.StageLeaf;
                value.RelativePath = v.RelativePath;
                value.IntentIdentity = v.IntentIdentity;
                value.DesiredSize = v.DesiredSize;
                value.DesiredHash = v.DesiredHash;
                value.StagePhysicalId = v.StagePhysicalId;
                value.StageSize = v.StageSize;
                value.StageHash = v.StageHash;
                value.PayloadIntegrityBlake3 = payloadHash;
                value.FullEncodedBlake3 = fullHash;
                projection = std::move(value);
                return true;
            }
            catch (...)
            {
                ClearStageProjection(projection);
                error = CreationRecoveryError::AllocationFailure;
                return false;
            }
        }

        bool ValidateEncodedCreationPair(std::span<const std::byte> intent,
            std::span<const std::byte> stage, const CreationRecoveryLimits& limits,
            Hash& intentFullEncodedBlake3, Hash& stageFullEncodedBlake3,
            CreationRecoveryError& error) noexcept
        {
            intentFullEncodedBlake3 = {};
            stageFullEncodedBlake3 = {};
            try
            {
                if (!CreationRecoveryCodec::LimitsAreValid(limits))
                { error = CreationRecoveryError::InvalidLimits; return false; }
                std::size_t combined = 0;
                if (!Add(combined, intent.size(), limits.MaxPairBytes) ||
                    !Add(combined, stage.size(), limits.MaxPairBytes))
                { error = CreationRecoveryError::PairLimitExceeded; return false; }
                IntentView iv;
                StageView sv;
                Hash intentPayload, stagePayload, intentFull, stageFull;
                if (!VerifyIntentEncoding(intent, limits, iv, intentPayload, intentFull, error) ||
                    !VerifyStageEncoding(stage, limits, sv, stagePayload, stageFull, error))
                    return false;
                if (!ValidatePairViews(iv, sv, intentFull, stageFull, error))
                    return false;
                intentFullEncodedBlake3 = intentFull;
                stageFullEncodedBlake3 = stageFull;
                return true;
            }
            catch (...)
            {
                intentFullEncodedBlake3 = {};
                stageFullEncodedBlake3 = {};
                error = CreationRecoveryError::AllocationFailure;
                return false;
            }
        }

        bool CreationIntentBytesMatch(std::span<const std::byte> encodedIntent,
            std::span<const std::byte> candidateBytes, const CreationRecoveryLimits& limits,
            bool& matches, std::uint64_t& desiredSize, Hash& desiredHash,
            Hash& candidateHash, CreationRecoveryError& error) noexcept
        {
            matches = false;
            desiredSize = 0;
            desiredHash = {};
            candidateHash = {};
            try
            {
                if (!CreationRecoveryCodec::LimitsAreValid(limits))
                { error = CreationRecoveryError::InvalidLimits; return false; }
                IntentView view;
                Hash payload, full;
                if (!VerifyIntentEncoding(encodedIntent, limits, view, payload, full, error))
                    return false;
                if (candidateBytes.size() > limits.MaxDesiredBytes)
                { error = CreationRecoveryError::DesiredLimitExceeded; return false; }
                const Hash candidateDigest = HashBytes(candidateBytes);
                const bool equal = candidateBytes.size() == view.DesiredBytes.size() &&
                    candidateDigest == view.DesiredHash &&
                    std::equal(candidateBytes.begin(), candidateBytes.end(), view.DesiredBytes.begin());
                desiredSize = view.DesiredSize;
                desiredHash = view.DesiredHash;
                candidateHash = candidateDigest;
                matches = equal;
                return true;
            }
            catch (...)
            {
                matches = false;
                desiredSize = 0;
                desiredHash = {};
                candidateHash = {};
                error = CreationRecoveryError::AllocationFailure;
                return false;
            }
        }

        bool MeasureCreationStageRecordEncodedBytes(
            std::span<const std::byte> encodedIntent,
            std::size_t stagePhysicalIdBytes,
            const CreationRecoveryLimits& limits,
            std::size_t& encodedBytes,
            CreationRecoveryError& error) noexcept
        {
            encodedBytes = 0;
            try
            {
                if (!CreationRecoveryCodec::LimitsAreValid(limits))
                { error = CreationRecoveryError::InvalidLimits; return false; }
                if (stagePhysicalIdBytes != Detail::PhysicalIdPrefix.size() + 49)
                { error = CreationRecoveryError::InvalidPathOrIdentity; return false; }

                IntentView intent;
                Hash payloadHash, fullHash;
                if (!VerifyIntentEncoding(encodedIntent, limits, intent,
                        payloadHash, fullHash, error))
                    return false;

                StageView stage;
                stage.OperationId = intent.OperationId;
                stage.OperationKind = intent.OperationKind;
                stage.IntentFullHash = fullHash;
                stage.WorkspaceIdentity = intent.WorkspaceIdentity;
                stage.RootVersion = intent.RootVersion;
                stage.RootPath = intent.RootPath;
                stage.RootPhysicalId = intent.RootPhysicalId;
                stage.JournalDirectoryPath = intent.JournalDirectoryPath;
                stage.JournalDirectoryPhysicalId = intent.JournalDirectoryPhysicalId;
                stage.IntentName = intent.IntentName;
                stage.StageJournalName = intent.StageJournalName;
                stage.StageLeaf = intent.StageLeaf;
                stage.RelativePath = intent.RelativePath;
                stage.IntentIdentity = intent.IntentIdentity;
                stage.DesiredSize = intent.DesiredSize;
                stage.DesiredHash = intent.DesiredHash;
                stage.StageSize = intent.DesiredSize;
                stage.StageHash = intent.DesiredHash;

                Writer payload(limits.MaxRecordBytes);
                if (!WriteStagePayload(payload, stage, stagePhysicalIdBytes) || !payload.Good())
                { error = CreationRecoveryError::RecordLimitExceeded; return false; }
                std::size_t total = CreationRecoveryCodec::HeaderBytes;
                if (!Add(total, payload.Size(), limits.MaxRecordBytes) ||
                    !Add(total, CreationRecoveryCodec::TrailerBytes, limits.MaxRecordBytes))
                { error = CreationRecoveryError::RecordLimitExceeded; return false; }
                std::size_t combined = 0;
                if (!Add(combined, encodedIntent.size(), limits.MaxPairBytes) ||
                    !Add(combined, total, limits.MaxPairBytes))
                { error = CreationRecoveryError::PairLimitExceeded; return false; }
                encodedBytes = total;
                return true;
            }
            catch (...)
            {
                encodedBytes = 0;
                error = CreationRecoveryError::AllocationFailure;
                return false;
            }
        }

        bool DeriveCreationRecoveryArtifactLocators(std::string_view rootCanonicalPath,
            std::uint64_t operationId, CreationRecoveryArtifactLocators& locators) noexcept
        {
            locators = {};
            // This helper is private to Infrastructure. Native callers must
            // first open and verify the canonical root handle; this lexical
            // check prevents arbitrary text from becoming a traversable path.
            try
            {
                if (!IsCanonicalRootPathText(rootCanonicalPath))
                    return false;
                locators.JournalDirectoryPath = JournalDirectoryPath(rootCanonicalPath);
                locators.IntentFileName = IntentName(operationId);
                locators.StageJournalFileName = StageJournalName(operationId);
                locators.StageLeafName = StageLeaf(operationId);
                return true;
            }
            catch (...)
            {
                locators = {};
                return false;
            }
        }
    }

    bool CreationRecoveryCodec::LimitsAreValid(const CreationRecoveryLimits& l) noexcept
    {
        return l.MaxRecordBytes >= HeaderBytes + TrailerBytes && l.MaxRecordBytes <= 64u * 1024u * 1024u &&
            l.MaxDesiredBytes <= 48u * 1024u * 1024u && l.MaxPairBytes <= 128u * 1024u * 1024u &&
            l.MaxMetadataBytes <= 1u * 1024u * 1024u && l.MaxPathBytes > 0 && l.MaxPathBytes <= 4'096 &&
            l.MaxComponentBytes > 0 && l.MaxComponentBytes <= 255 && l.MaxParents <= 256;
    }

    void CreationRecoveryIntentRecord::Invalidate() noexcept
    { m_ready = false; m_operationId = 0; m_intentIdentity = {}; m_payloadIntegrity = {}; m_fullEncodedBlake3 = {}; m_bytes.clear(); }
    CreationRecoveryIntentRecord::CreationRecoveryIntentRecord(CreationRecoveryIntentRecord&& o) noexcept
        : m_ready(std::exchange(o.m_ready, false)), m_operationId(std::exchange(o.m_operationId, 0)),
          m_intentIdentity(std::exchange(o.m_intentIdentity, {})), m_payloadIntegrity(std::exchange(o.m_payloadIntegrity, {})),
          m_fullEncodedBlake3(std::exchange(o.m_fullEncodedBlake3, {})), m_bytes(std::move(o.m_bytes)) { o.Invalidate(); }
    CreationRecoveryIntentRecord& CreationRecoveryIntentRecord::operator=(CreationRecoveryIntentRecord&& o) noexcept
    { if (this != &o) { Invalidate(); m_ready = std::exchange(o.m_ready, false); m_operationId = std::exchange(o.m_operationId, 0); m_intentIdentity = std::exchange(o.m_intentIdentity, {}); m_payloadIntegrity = std::exchange(o.m_payloadIntegrity, {}); m_fullEncodedBlake3 = std::exchange(o.m_fullEncodedBlake3, {}); m_bytes = std::move(o.m_bytes); o.Invalidate(); } return *this; }
    void CreationRecoveryStageRecord::Invalidate() noexcept
    { m_ready = false; m_operationId = 0; m_intentFullEncodedBlake3 = {}; m_payloadIntegrity = {}; m_fullEncodedBlake3 = {}; m_bytes.clear(); }
    CreationRecoveryStageRecord::CreationRecoveryStageRecord(CreationRecoveryStageRecord&& o) noexcept
        : m_ready(std::exchange(o.m_ready, false)), m_operationId(std::exchange(o.m_operationId, 0)),
          m_intentFullEncodedBlake3(std::exchange(o.m_intentFullEncodedBlake3, {})), m_payloadIntegrity(std::exchange(o.m_payloadIntegrity, {})),
          m_fullEncodedBlake3(std::exchange(o.m_fullEncodedBlake3, {})), m_bytes(std::move(o.m_bytes)) { o.Invalidate(); }
    CreationRecoveryStageRecord& CreationRecoveryStageRecord::operator=(CreationRecoveryStageRecord&& o) noexcept
    { if (this != &o) { Invalidate(); m_ready = std::exchange(o.m_ready, false); m_operationId = std::exchange(o.m_operationId, 0); m_intentFullEncodedBlake3 = std::exchange(o.m_intentFullEncodedBlake3, {}); m_payloadIntegrity = std::exchange(o.m_payloadIntegrity, {}); m_fullEncodedBlake3 = std::exchange(o.m_fullEncodedBlake3, {}); m_bytes = std::move(o.m_bytes); o.Invalidate(); } return *this; }
    ValidatedCreationRecoveryPair::ValidatedCreationRecoveryPair(ValidatedCreationRecoveryPair&& o) noexcept
        : m_ready(std::exchange(o.m_ready, false)), m_intentFullEncodedBlake3(std::exchange(o.m_intentFullEncodedBlake3, {})), m_stageFullEncodedBlake3(std::exchange(o.m_stageFullEncodedBlake3, {})) {}
    ValidatedCreationRecoveryPair& ValidatedCreationRecoveryPair::operator=(ValidatedCreationRecoveryPair&& o) noexcept
    { if (this != &o) { m_ready = std::exchange(o.m_ready, false); m_intentFullEncodedBlake3 = std::exchange(o.m_intentFullEncodedBlake3, {}); m_stageFullEncodedBlake3 = std::exchange(o.m_stageFullEncodedBlake3, {}); } return *this; }

    CreationRecoveryIntentResult CreationRecoveryCodec::PrepareIntent(
        const PreparedExactFileCreationIntent& intent, std::uint64_t operationId,
        std::string_view journalDirectoryPhysicalId, const CreationRecoveryLimits& limits) const try
    {
        if (!LimitsAreValid(limits)) return {{}, Fail(CreationRecoveryError::InvalidLimits)};
        if (!intent.IsReady() || !intent.IntentIdentity() || intent.Binding().RawManifestHash.IsEmpty() ||
            intent.Binding().C2SemanticFingerprint.IsEmpty() || intent.IntentIdentity()->IsEmpty())
            return {{}, Fail(CreationRecoveryError::InvalidIntent)};
        if (intent.DesiredSize() > limits.MaxDesiredBytes) return {{}, Fail(CreationRecoveryError::DesiredLimitExceeded)};

        IntentView v;
        v.OperationId = operationId;
        v.WorkspaceIdentity = {}; v.RootVersion = intent.Binding().ReviewedRoot.Version;
        v.RootPath = intent.Binding().ReviewedRoot.CanonicalPath; v.RootPhysicalId = intent.Binding().ReviewedRoot.PhysicalId;
        const std::string workspace = WorkspaceCandidate(intent.Binding().ReviewedRoot);
        const std::string journalPath = JournalDirectoryPath(v.RootPath);
        const std::string intentName = IntentName(operationId), stageName = StageJournalName(operationId), stageLeaf = StageLeaf(operationId);
        v.WorkspaceIdentity = workspace; v.JournalDirectoryPath = journalPath; v.JournalDirectoryPhysicalId = journalDirectoryPhysicalId;
        v.IntentName = intentName; v.StageJournalName = stageName; v.StageLeaf = stageLeaf;
        const auto& b = intent.Binding();
        v.ManifestVersion = b.DesiredManifestVersion; v.ExplicitRoot = b.HasExplicitLogicalRoot; v.ExplicitEmpty = b.IsExplicitEmptyIntent;
        v.RawManifestHash = b.RawManifestHash; v.DesiredPolicyVersion = b.DesiredManifestPolicyVersion; v.DesiredPolicy = b.DesiredValidationLimits;
        v.C2Fingerprint = b.C2SemanticFingerprint; v.IntentIdentity = *intent.IntentIdentity();
        v.C2Version = b.C2FingerprintVersion; v.ScanPolicy = b.ScanPolicyVersion; v.ScanLimits = b.ScanLimits;
        v.PreviewLimits = b.PreviewLimits; v.IntentLimits = intent.Limits(); v.RelativePath = intent.RelativePath(); v.LogicalId = intent.DesiredLogicalId();
        v.Kind = static_cast<std::uint8_t>(Application::Manifest::ManifestResourceKind::File);
        v.Preimage = static_cast<std::uint8_t>(ExactFileCreationPreimageState::Absent);
        v.DestinationObservation = static_cast<std::uint8_t>(ExactFileCreationObservedDestination::NotObservedInSnapshot);
        v.DesiredSize = intent.DesiredSize(); v.DesiredHash = intent.DesiredBlake3();
        v.DesiredBytes = std::as_bytes(std::span(intent.DesiredBytes().data(), intent.DesiredBytes().size()));
        if (intent.ParentDirectories().size() > limits.MaxParents || intent.ParentDirectories().size() > v.ParentViews.size())
            return {{}, Fail(CreationRecoveryError::InvalidPathOrIdentity)};
        v.ParentCount = intent.ParentDirectories().size();
        for (std::size_t i = 0; i < v.ParentCount; ++i)
        {
            const auto& parent = intent.ParentDirectories()[i];
            v.ParentViews[i] = {parent.RelativePath, parent.ObservedPhysicalId, static_cast<std::uint8_t>(parent.Kind)};
        }
        v.Deferred = intent.DeferredScope();
        std::size_t metadata = 0; CreationRecoveryError error{};
        if (!ValidateIntentView(v, limits, error, metadata)) return {{}, Fail(error)};

        CreationRecoveryIntentRecord record;
        record.m_operationId = operationId; record.m_intentIdentity = *intent.IntentIdentity();
        const auto write = [&](Writer& w) { return WriteIntentPayload(w, v); };
        Writer measure(limits.MaxRecordBytes);
        if (!write(measure) || !measure.Good()) return {{}, Fail(CreationRecoveryError::RecordLimitExceeded)};
        std::size_t intentEncodedSize = HeaderBytes;
        if (!Add(intentEncodedSize, measure.Size(), limits.MaxRecordBytes) ||
            !Add(intentEncodedSize, TrailerBytes, limits.MaxRecordBytes))
            return {{}, Fail(CreationRecoveryError::RecordLimitExceeded)};
        if (intentEncodedSize > limits.MaxPairBytes)
            return {{}, Fail(CreationRecoveryError::PairLimitExceeded)};
        if (!EncodeRecord(IntentPhase, limits.MaxRecordBytes, write, record.m_bytes,
                record.m_payloadIntegrity, record.m_fullEncodedBlake3))
            return {{}, Fail(CreationRecoveryError::RecordLimitExceeded)};
        if (record.m_bytes.size() > limits.MaxPairBytes) return {{}, Fail(CreationRecoveryError::PairLimitExceeded)};
        record.m_ready = true;
        CreationRecoveryIntentResult result; result.Record.emplace(std::move(record)); return result;
    }
    catch (...) { return {{}, Fail(CreationRecoveryError::AllocationFailure)}; }

    CreationRecoveryIntentDecodeResult CreationRecoveryCodec::DecodeIntent(
        std::span<const std::byte> encoded, const CreationRecoveryLimits& limits) const try
    {
        if (!LimitsAreValid(limits)) return {{}, Fail(CreationRecoveryError::InvalidLimits)};
        IntentView v; Hash trailer, full; CreationRecoveryError error{};
        if (!VerifyIntentEncoding(encoded, limits, v, trailer, full, error)) return {{}, Fail(error)};
        CreationRecoveryIntentRecord record;
        record.m_bytes.assign(encoded.begin(), encoded.end()); record.m_operationId = v.OperationId;
        record.m_intentIdentity = v.IntentIdentity; record.m_payloadIntegrity = trailer;
        record.m_fullEncodedBlake3 = full; record.m_ready = true;
        CreationRecoveryIntentDecodeResult result; result.Record.emplace(std::move(record)); return result;
    }
    catch (...) { return {{}, Fail(CreationRecoveryError::AllocationFailure)}; }

    CreationRecoveryStageResult CreationRecoveryCodec::PrepareStageRecord(
        const CreationRecoveryIntentRecord& intent, const CreationRecoveryStageObservation& stage,
        const CreationRecoveryLimits& limits) const try
    {
        if (!LimitsAreValid(limits)) return {{}, Fail(CreationRecoveryError::InvalidLimits)};
        if (!intent.IsReady()) return {{}, Fail(CreationRecoveryError::InvalidIntent)};
        IntentView iv; Hash intentPayload, intentFull; CreationRecoveryError error{};
        if (!VerifyIntentEncoding(intent.EncodedBytes(), limits, iv, intentPayload, intentFull, error))
            return {{}, Fail(error)};
        if (intentFull != intent.FullEncodedBlake3() || iv.OperationId != intent.OperationId() ||
            iv.IntentIdentity != intent.IntentIdentity())
            return {{}, Fail(CreationRecoveryError::InvalidIntent)};
        if (!Detail::IsPhysicalId(stage.PhysicalId) || !Detail::SameVolume(stage.PhysicalId, iv.RootPhysicalId) ||
            stage.PhysicalId == iv.RootPhysicalId || stage.PhysicalId == iv.JournalDirectoryPhysicalId ||
            stage.Size != iv.DesiredSize || stage.RawBlake3 != iv.DesiredHash)
            return {{}, Fail(CreationRecoveryError::InvalidField)};
        for (std::size_t i = 0; i < iv.ParentCount; ++i)
            if (stage.PhysicalId == iv.ParentViews[i].PhysicalId)
                return {{}, Fail(CreationRecoveryError::InvalidField)};
        StageView sv;
        sv.OperationId = iv.OperationId; sv.OperationKind = iv.OperationKind; sv.IntentFullHash = intent.FullEncodedBlake3();
        sv.WorkspaceIdentity = iv.WorkspaceIdentity; sv.RootVersion = iv.RootVersion; sv.RootPath = iv.RootPath;
        sv.RootPhysicalId = iv.RootPhysicalId; sv.JournalDirectoryPath = iv.JournalDirectoryPath;
        sv.JournalDirectoryPhysicalId = iv.JournalDirectoryPhysicalId; sv.IntentName = iv.IntentName;
        sv.StageJournalName = iv.StageJournalName; sv.StageLeaf = iv.StageLeaf; sv.RelativePath = iv.RelativePath;
        sv.IntentIdentity = iv.IntentIdentity; sv.DesiredSize = iv.DesiredSize; sv.DesiredHash = iv.DesiredHash;
        sv.StagePhysicalId = stage.PhysicalId; sv.StageSize = stage.Size; sv.StageHash = stage.RawBlake3;
        CreationRecoveryError stageError{};
        if (!ValidateStageView(sv, limits, stageError)) return {{}, Fail(stageError)};
        CreationRecoveryStageRecord record; record.m_operationId = sv.OperationId;
        record.m_intentFullEncodedBlake3 = sv.IntentFullHash;
        const auto write = [&](Writer& w) { return WriteStagePayload(w, sv); };
        Writer measure(limits.MaxRecordBytes);
        if (!write(measure) || !measure.Good()) return {{}, Fail(CreationRecoveryError::RecordLimitExceeded)};
        std::size_t combined = 0;
        if (!Add(combined, intent.EncodedBytes().size(), limits.MaxPairBytes) ||
            !Add(combined, HeaderBytes, limits.MaxPairBytes) ||
            !Add(combined, measure.Size(), limits.MaxPairBytes) ||
            !Add(combined, TrailerBytes, limits.MaxPairBytes))
            return {{}, Fail(CreationRecoveryError::PairLimitExceeded)};
        if (!EncodeRecord(StagePhase, limits.MaxRecordBytes, write, record.m_bytes,
                record.m_payloadIntegrity, record.m_fullEncodedBlake3))
            return {{}, Fail(CreationRecoveryError::RecordLimitExceeded)};
        std::size_t pairBytes = 0;
        if (!Add(pairBytes, intent.EncodedBytes().size(), limits.MaxPairBytes) ||
            !Add(pairBytes, record.m_bytes.size(), limits.MaxPairBytes))
            return {{}, Fail(CreationRecoveryError::PairLimitExceeded)};
        record.m_ready = true;
        CreationRecoveryStageResult result; result.Record.emplace(std::move(record)); return result;
    }
    catch (...) { return {{}, Fail(CreationRecoveryError::AllocationFailure)}; }

    CreationRecoveryStageDecodeResult CreationRecoveryCodec::DecodeStageRecord(
        std::span<const std::byte> encoded, const CreationRecoveryLimits& limits) const try
    {
        if (!LimitsAreValid(limits)) return {{}, Fail(CreationRecoveryError::InvalidLimits)};
        std::uint8_t phase = 0; std::span<const std::byte> payload; Hash trailer; CreationRecoveryError error{};
        if (!ReadHeader(encoded, phase, payload, trailer, error, limits)) return {{}, Fail(error)};
        if (phase != StagePhase) return {{}, Fail(CreationRecoveryError::UnsupportedPhase)};
        StageView v;
        if (!ReadStagePayload(payload, limits, v, error)) return {{}, Fail(error)};
        CreationRecoveryError stageError{};
        if (!ValidateStageView(v, limits, stageError)) return {{}, Fail(stageError)};
        if (!CanonicalStageEncoding(encoded, v, payload.size(), trailer))
            return {{}, Fail(CreationRecoveryError::FullEncodingMismatch)};
        CreationRecoveryStageRecord record; record.m_bytes.assign(encoded.begin(), encoded.end());
        record.m_operationId = v.OperationId; record.m_intentFullEncodedBlake3 = v.IntentFullHash;
        record.m_payloadIntegrity = trailer; record.m_fullEncodedBlake3 = HashBytes(encoded); record.m_ready = true;
        CreationRecoveryStageDecodeResult result; result.Record.emplace(std::move(record)); return result;
    }
    catch (...) { return {{}, Fail(CreationRecoveryError::AllocationFailure)}; }

    CreationRecoveryPairResult CreationRecoveryCodec::ValidatePair(
        const CreationRecoveryIntentRecord& intent, const CreationRecoveryStageRecord& stage,
        const CreationRecoveryLimits& limits) const try
    {
        if (!LimitsAreValid(limits)) return {{}, Fail(CreationRecoveryError::InvalidLimits)};
        if (!intent.IsReady() || !stage.IsReady()) return {{}, Fail(CreationRecoveryError::InvalidIntent)};
        std::size_t pairBytes = 0;
        if (!Add(pairBytes, intent.EncodedBytes().size(), limits.MaxPairBytes) ||
            !Add(pairBytes, stage.EncodedBytes().size(), limits.MaxPairBytes))
            return {{}, Fail(CreationRecoveryError::PairLimitExceeded)};
        IntentView iv; Hash ih, iFull; CreationRecoveryError error{};
        if (!VerifyIntentEncoding(intent.EncodedBytes(), limits, iv, ih, iFull, error))
            return {{}, Fail(error)};
        if (iFull != intent.FullEncodedBlake3() || iv.OperationId != intent.OperationId() ||
            iv.IntentIdentity != intent.IntentIdentity()) return {{}, Fail(CreationRecoveryError::FullEncodingMismatch)};
        StageView sv; Hash sh, stageFull;
        if (!VerifyStageEncoding(stage.EncodedBytes(), limits, sv, sh, stageFull, error))
            return {{}, Fail(error)};
        if (stageFull != stage.FullEncodedBlake3() || sv.OperationId != stage.OperationId() ||
            sv.IntentFullHash != stage.IntentFullEncodedBlake3()) return {{}, Fail(CreationRecoveryError::FullEncodingMismatch)};
        if (!ValidatePairViews(iv, sv, intent.FullEncodedBlake3(),
                stage.FullEncodedBlake3(), error))
            return {{}, Fail(error)};
        ValidatedCreationRecoveryPair pair; pair.m_intentFullEncodedBlake3 = intent.FullEncodedBlake3();
        pair.m_stageFullEncodedBlake3 = stage.FullEncodedBlake3(); pair.m_ready = true;
        CreationRecoveryPairResult result; result.Pair.emplace(std::move(pair)); return result;
    }
    catch (...) { return {{}, Fail(CreationRecoveryError::AllocationFailure)}; }
}
