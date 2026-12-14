#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactByteReplacementPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace BootstrapForge;
    using Infrastructure::Generation::RecoveryJournalCodec;
    using Infrastructure::Generation::RecoveryJournalLimits;
    using Infrastructure::Generation::ExactByteReplacementPreparationContext;
    using Infrastructure::Generation::ExactByteReplacementPreparationLimits;
    using Infrastructure::Generation::ExactByteReplacementPreparer;
    using Infrastructure::Generation::ExactByteReplacementRequest;
    using Infrastructure::Generation::RecoveryJournalReplacementDisposition;

    class TemporaryDirectory final
    {
    public:
        TemporaryDirectory()
        {
            static std::atomic<unsigned long long> next{0};
            do
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("BootstrapForge-RecoveryJournalTests-" +
                        std::to_string(next.fetch_add(1)));
            } while (std::filesystem::exists(m_path));
            std::filesystem::create_directories(m_path);
        }

        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }

        [[nodiscard]] const std::filesystem::path& Path() const noexcept
        {
            return m_path;
        }

    private:
        std::filesystem::path m_path;
    };

    void WriteAll(const std::filesystem::path& path, std::string_view bytes)
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "journal fixture file should be written");
    }

    std::string ReadAll(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }

    struct Fixture
    {
        TemporaryDirectory Workspace;
        Application::Generation::GenerationPlan Plan;
        Infrastructure::Generation::GenerationPreviewReport Preview;
        std::string OriginalA = "\xEF\xBB\xBF" "// old A\r\n";
        std::string ProposedA = "\xEF\xBB\xBF" "// new A\r\n";
        std::string OriginalB = "// old B\n";
        std::string ProposedB = "// new B\n";

        Fixture()
        {
            WriteAll(Workspace.Path() / "A.hpp", OriginalA);
            WriteAll(Workspace.Path() / "B.hpp", OriginalB);

            Application::Generation::GenerationPlanEntry first;
            first.Kind = Application::Generation::GenerationEntryKind::EditFile;
            first.RelativePath = "A.hpp";
            first.Edits.push_back({
                Application::Generation::GenerationEditKind::Replace,
                "old", "new", {}});
            Plan.AddEntry(std::move(first));

            Application::Generation::GenerationPlanEntry second;
            second.Kind = Application::Generation::GenerationEntryKind::EditFile;
            second.RelativePath = "B.hpp";
            second.Edits.push_back({
                Application::Generation::GenerationEditKind::Replace,
                "old", "new", {}});
            Plan.AddEntry(std::move(second));

            Infrastructure::Generation::GenerationExecutor executor;
            Preview = executor.Preview(Plan, Workspace.Path());
            Tests::Require(Preview.WorkspaceValid && !Preview.HasConflicts(),
                "journal fixture should have a valid edit preview");
        }
    };

    Infrastructure::Generation::RecoveryJournalRecord MakeRecord(Fixture& fixture)
    {
        const auto prepared = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, fixture.Preview, "workspace://journal-test");
        Tests::Require(prepared.Succeeded(),
            "a valid plan and preview should prepare a journal record");
        return *prepared.Record;
    }

    std::span<const std::byte> AsBytes(std::string_view bytes)
    {
        return { reinterpret_cast<const std::byte*>(bytes.data()), bytes.size() };
    }

    Domain::Types::Hash RawHash(std::string_view bytes)
    {
        return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(AsBytes(bytes));
    }

    std::string TestPhysicalId(std::string_view suffix)
    {
        return "bf-win-fileid-v1:0123456789abcdef:" + std::string(suffix);
    }

    ExactByteReplacementPreparationContext ReplacementContext()
    {
        ExactByteReplacementPreparationContext context;
        context.JournalWorkspaceIdentityCandidate =
            "bf-win-workspace-v1|vol=0123456789abcdef|file=0123456789abcdef0123456789abcdef|path=C:/bridge-workspace";
        context.C2RootIdentity.Version = "bf-win-root-v1";
        context.C2RootIdentity.CanonicalPath = R"(\\?\C:\bridge-workspace)";
        context.C2RootIdentity.PhysicalId =
            TestPhysicalId("11111111111111111111111111111111");
        context.RawManifestHash = RawHash("bridge raw manifest");
        context.C2SemanticFingerprint = RawHash("bridge semantic preview");
        context.C2FingerprintVersion =
            Infrastructure::Reconciliation::ReconciliationPreview::FingerprintVersion();
        context.ScanPolicyVersion = Infrastructure::Filesystem::PhysicalSnapshotPolicyVersion;
        return context;
    }

    struct ReplacementInput final
    {
        std::string Path;
        std::string LogicalId;
        std::string PhysicalId;
        std::string Before;
        std::string After;

        [[nodiscard]] ExactByteReplacementRequest View() const
        {
            ExactByteReplacementRequest request;
            request.RelativePath = Path;
            request.DesiredLogicalId = LogicalId;
            request.ObservedPhysicalId = PhysicalId;
            request.ObservedKind = Domain::Models::ResourceKind::File;
            request.BeforeBytes = AsBytes(Before);
            request.AfterBytes = AsBytes(After);
            request.ExpectedBeforeSize = Before.size();
            request.ExpectedBeforeBlake3 = RawHash(Before);
            request.ExpectedAfterSize = After.size();
            request.ExpectedAfterBlake3 = RawHash(After);
            return request;
        }
    };

    std::vector<ReplacementInput> ReplacementInputs()
    {
        return {
            { "src/z.bin", "logical-z", TestPhysicalId("22222222222222222222222222222222"),
                std::string("\0\xffold", 5), std::string("\0\xfe" "new", 5) },
            { "src/noop.bin", "logical-noop", TestPhysicalId("33333333333333333333333333333333"),
                "same", "same" },
            { "src/empty-after.bin", "logical-empty-after", TestPhysicalId("66666666666666666666666666666666"),
                std::string("\xff", 1), std::string() },
            { "src/a.bin", "logical-a", TestPhysicalId("44444444444444444444444444444444"),
                std::string(), std::string("\0", 1) }
        };
    }

    Infrastructure::Generation::ExactByteReplacementPreparationResult PrepareReplacementBatch(
        const ExactByteReplacementPreparationContext& context,
        const std::vector<ReplacementInput>& inputs,
        const ExactByteReplacementPreparationLimits& limits = {})
    {
        std::vector<ExactByteReplacementRequest> requests;
        requests.reserve(inputs.size());
        for (const auto& input : inputs) requests.push_back(input.View());
        return ExactByteReplacementPreparer{}.Prepare(context, requests, limits);
    }

    using Bytes = std::vector<std::byte>;

    void WriteU32(Bytes& bytes, std::size_t offset, std::uint32_t value)
    {
        Tests::Require(offset <= bytes.size() && bytes.size() - offset >= 4,
            "test mutation should target an existing u32 field");
        for (unsigned int shift = 0; shift < 32; shift += 8)
        {
            bytes[offset + shift / 8] = static_cast<std::byte>((value >> shift) & 0xff);
        }
    }

    void WriteU64(Bytes& bytes, std::size_t offset, std::uint64_t value)
    {
        Tests::Require(offset <= bytes.size() && bytes.size() - offset >= 8,
            "test mutation should target an existing u64 field");
        for (unsigned int shift = 0; shift < 64; shift += 8)
        {
            bytes[offset + shift / 8] = static_cast<std::byte>((value >> shift) & 0xff);
        }
    }

    void RefreshIntegrity(Bytes& bytes)
    {
        constexpr std::size_t hashSize = Domain::Types::Hash::Size;
        Tests::Require(bytes.size() >= hashSize,
            "test record should contain an integrity suffix");
        bytes.resize(bytes.size() - hashSize);
        const auto hash = Infrastructure::Cryptography::Hashing::Blake3Hasher{}
            .Compute(std::span<const std::byte>(bytes.data(), bytes.size()));
        bytes.insert(bytes.end(), hash.Bytes().begin(), hash.Bytes().end());
    }

    std::size_t FindBytes(const Bytes& bytes, std::string_view text)
    {
        const auto needle = std::as_bytes(std::span(text.data(), text.size()));
        const auto found = std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end());
        Tests::Require(found != bytes.end(), "test payload should contain requested bytes");
        return static_cast<std::size_t>(std::distance(bytes.begin(), found));
    }

    void TestRoundTripDeterminismAndNoWorkspaceMutation()
    {
        Fixture fixture;
        const auto beforeA = ReadAll(fixture.Workspace.Path() / "A.hpp");
        const auto beforeB = ReadAll(fixture.Workspace.Path() / "B.hpp");
        const auto preparedOne = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, fixture.Preview, "workspace://journal-test");
        const auto preparedTwo = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, fixture.Preview, "workspace://journal-test");
        Tests::Require(preparedOne.Succeeded() && preparedTwo.Succeeded(),
            "valid repeated preparation should succeed");
        const auto encodedOne = RecoveryJournalCodec::Encode(*preparedOne.Record);
        const auto encodedTwo = RecoveryJournalCodec::Encode(*preparedTwo.Record);
        Tests::Require(encodedOne.Succeeded() && encodedTwo.Succeeded() &&
            encodedOne.Bytes == encodedTwo.Bytes,
            "identical plan, preview, and workspace context should encode deterministically");

        const auto decoded = RecoveryJournalCodec::Decode(encodedOne.Bytes);
        Tests::Require(decoded.Succeeded() && decoded.Record->Version() == 1 &&
            decoded.Record->WorkspaceIdentity() == "workspace://journal-test" &&
            decoded.Record->Entries().size() == 2 &&
            decoded.Record->Entries()[0].RelativePath() == "A.hpp" &&
            decoded.Record->Entries()[0].OriginalBytes() == fixture.OriginalA &&
            decoded.Record->Entries()[0].ProposedBytes() == fixture.ProposedA &&
            decoded.Record->Entries()[1].OriginalBytes() == fixture.OriginalB &&
            decoded.Record->Entries()[1].ProposedBytes() == fixture.ProposedB,
            "decode should preserve ordered raw snapshots and explicit workspace context");
        const auto reencoded = RecoveryJournalCodec::Encode(*decoded.Record);
        Tests::Require(reencoded.Succeeded() && reencoded.Bytes == encodedOne.Bytes,
            "decoding and re-encoding should reproduce identical bytes");
        Tests::Require(ReadAll(fixture.Workspace.Path() / "A.hpp") == beforeA &&
            ReadAll(fixture.Workspace.Path() / "B.hpp") == beforeB,
            "record preparation and codec operations must not modify workspace files");
    }

    void TestCorruptionTruncationAndTrailingBytes()
    {
        Fixture fixture;
        const auto encoded = RecoveryJournalCodec::Encode(MakeRecord(fixture));
        Tests::Require(encoded.Succeeded(), "fixture record should encode");

        auto corrupted = encoded.Bytes;
        corrupted[corrupted.size() / 2] ^= std::byte{1};
        Tests::Require(!RecoveryJournalCodec::Decode(corrupted).Succeeded(),
            "an altered byte without a refreshed integrity fingerprint must be rejected");

        auto truncated = encoded.Bytes;
        truncated.pop_back();
        Tests::Require(!RecoveryJournalCodec::Decode(truncated).Succeeded(),
            "truncated records must be rejected");

        auto trailing = encoded.Bytes;
        trailing.insert(trailing.end() - static_cast<std::ptrdiff_t>(Domain::Types::Hash::Size),
            std::byte{0x7f});
        RefreshIntegrity(trailing);
        const auto trailingResult = RecoveryJournalCodec::Decode(trailing);
        Tests::Require(!trailingResult.Succeeded() && trailingResult.Failure &&
            trailingResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::TrailingData,
            "extra bytes after all declared entries must be rejected exactly");
    }

    void TestMalformedLengthsPathsDuplicatesAndVersion()
    {
        Fixture fixture;
        const auto encoded = RecoveryJournalCodec::Encode(MakeRecord(fixture));
        Tests::Require(encoded.Succeeded(), "fixture record should encode");

        auto hugeIdentityLength = encoded.Bytes;
        WriteU32(hugeIdentityLength, 12, UINT32_MAX);
        RefreshIntegrity(hugeIdentityLength);
        Tests::Require(!RecoveryJournalCodec::Decode(hugeIdentityLength).Succeeded(),
            "a claimed identity length beyond available bytes must fail before allocation");

        auto hugePathLength = encoded.Bytes;
        const std::size_t firstPathLengthOffset =
            8 + 4 + 4 + std::string("workspace://journal-test").size() + 4;
        WriteU32(hugePathLength, firstPathLengthOffset, UINT32_MAX);
        RefreshIntegrity(hugePathLength);
        Tests::Require(!RecoveryJournalCodec::Decode(hugePathLength).Succeeded(),
            "a claimed path length beyond available bytes must be rejected");

        auto hugeSnapshotLength = encoded.Bytes;
        WriteU64(hugeSnapshotLength,
            firstPathLengthOffset + 4 + std::string("A.hpp").size(), UINT64_MAX);
        RefreshIntegrity(hugeSnapshotLength);
        Tests::Require(!RecoveryJournalCodec::Decode(hugeSnapshotLength).Succeeded(),
            "a claimed snapshot length beyond configured limits must fail before allocation");

        auto traversal = encoded.Bytes;
        const auto firstPath = FindBytes(traversal, "A.hpp");
        constexpr std::string_view traversalPath = "../..";
        const auto traversalBytes = std::as_bytes(std::span(
            traversalPath.data(), traversalPath.size()));
        std::copy(traversalBytes.begin(), traversalBytes.end(), traversal.begin() +
                static_cast<std::ptrdiff_t>(firstPath));
        RefreshIntegrity(traversal);
        const auto traversalResult = RecoveryJournalCodec::Decode(traversal);
        Tests::Require(!traversalResult.Succeeded() && traversalResult.Failure &&
            traversalResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::InvalidPath,
            "path traversal must be rejected even with a valid outer integrity hash");

        auto duplicate = encoded.Bytes;
        const auto secondPath = FindBytes(duplicate, "B.hpp");
        duplicate[secondPath] = static_cast<std::byte>('A');
        RefreshIntegrity(duplicate);
        const auto duplicateResult = RecoveryJournalCodec::Decode(duplicate);
        Tests::Require(!duplicateResult.Succeeded() && duplicateResult.Failure &&
            duplicateResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::DuplicateDestination,
            "case-insensitive duplicate destinations must be rejected");

        auto unknownVersion = encoded.Bytes;
        WriteU32(unknownVersion, 8, 2);
        RefreshIntegrity(unknownVersion);
        const auto versionResult = RecoveryJournalCodec::Decode(unknownVersion);
        Tests::Require(!versionResult.Succeeded() && versionResult.Failure &&
            versionResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::UnsupportedVersion,
            "unknown format versions must be rejected");

        auto corruptContentHash = encoded.Bytes;
        const auto originalMarker = FindBytes(corruptContentHash, "old A");
        corruptContentHash[originalMarker] = std::byte{'O'};
        RefreshIntegrity(corruptContentHash);
        const auto contentHashResult = RecoveryJournalCodec::Decode(corruptContentHash);
        Tests::Require(!contentHashResult.Succeeded() && contentHashResult.Failure &&
            contentHashResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::ContentFingerprintMismatch,
            "valid outer integrity cannot hide an inconsistent raw content hash");
    }

    // Replace a complete encoded path, updating its length and integrity.
    void ReplaceJournalPath(Bytes& bytes, std::string_view from, std::string_view to)
    {
        const auto offset = FindBytes(bytes, from);
        WriteU32(bytes, offset - 4, static_cast<std::uint32_t>(to.size()));
        bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
            bytes.begin() + static_cast<std::ptrdiff_t>(offset + from.size()));
        const auto replacement = std::as_bytes(std::span(to.data(), to.size()));
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
            replacement.begin(), replacement.end());
    }

    void TestPortableRecoveryPaths()
    {
        using Infrastructure::Generation::RecoveryJournalErrorCode;
        Fixture fixture;
        const auto encoded = RecoveryJournalCodec::Encode(MakeRecord(fixture));
        Tests::Require(encoded.Succeeded(), "fixture record should encode");
        for (const std::string_view path : {
                "CONIN$", "CONOUT$.txt", "CLOCK$", "COM1 .txt",
                "dir/LPT9.log", "COM\xc2\xb9.txt", "\xc3\x84.hpp", " leading.txt"})
        {
            auto invalid = encoded.Bytes;
            ReplaceJournalPath(invalid, "A.hpp", path);
            RefreshIntegrity(invalid);
            const auto decoded = RecoveryJournalCodec::Decode(invalid);
            Tests::Require(!decoded.Succeeded() && decoded.Failure &&
                decoded.Failure->Code == RecoveryJournalErrorCode::InvalidPath,
                "unsafe or unsupported recovery path must fail closed: " + std::string(path));
        }

        auto aliases = encoded.Bytes;
        ReplaceJournalPath(aliases, "A.hpp", "Dir/A.hpp");
        ReplaceJournalPath(aliases, "B.hpp", "dir/a.HPP");
        RefreshIntegrity(aliases);
        const auto aliasResult = RecoveryJournalCodec::Decode(aliases);
        Tests::Require(!aliasResult.Succeeded() && aliasResult.Failure &&
            aliasResult.Failure->Code == RecoveryJournalErrorCode::DuplicateDestination,
            "case aliases must be rejected across all path components");

        auto prefixConflict = encoded.Bytes;
        ReplaceJournalPath(prefixConflict, "A.hpp", "dir");
        ReplaceJournalPath(prefixConflict, "B.hpp", "DIR/file.hpp");
        RefreshIntegrity(prefixConflict);
        const auto conflictResult = RecoveryJournalCodec::Decode(prefixConflict);
        Tests::Require(!conflictResult.Succeeded() && conflictResult.Failure &&
            conflictResult.Failure->Code == RecoveryJournalErrorCode::DuplicateDestination,
            "a file destination cannot also be an ancestor of another file");

        auto reverseConflict = encoded.Bytes;
        ReplaceJournalPath(reverseConflict, "A.hpp", "dir/file.hpp");
        ReplaceJournalPath(reverseConflict, "B.hpp", "DIR");
        RefreshIntegrity(reverseConflict);
        const auto reverseResult = RecoveryJournalCodec::Decode(reverseConflict);
        Tests::Require(!reverseResult.Succeeded() && reverseResult.Failure &&
            reverseResult.Failure->Code == RecoveryJournalErrorCode::DuplicateDestination,
            "overlapping destinations must fail in either order");

        auto longComponent = encoded.Bytes;
        ReplaceJournalPath(longComponent, "A.hpp", std::string(256, 'a'));
        RefreshIntegrity(longComponent);
        Tests::Require(!RecoveryJournalCodec::Decode(longComponent).Succeeded(),
            "oversized path components must be rejected");

        auto longPath = encoded.Bytes;
        std::string oversized;
        for (int index = 0; index < 2050; ++index)
        {
            oversized += "a/";
        }
        oversized += "x";
        ReplaceJournalPath(longPath, "A.hpp", oversized);
        RefreshIntegrity(longPath);
        Tests::Require(!RecoveryJournalCodec::Decode(longPath).Succeeded(),
            "oversized relative paths must be rejected");

        auto valid = encoded.Bytes;
        ReplaceJournalPath(valid, "A.hpp", "src/My File.hpp");
        RefreshIntegrity(valid);
        const auto validResult = RecoveryJournalCodec::Decode(valid);
        Tests::Require(validResult.Succeeded() &&
            validResult.Record->Entries()[0].RelativePath() == "src/My File.hpp",
            "ordinary nested portable paths must remain supported");
    }

    void TestConfiguredLimitsAndPreparationRevalidation()
    {
        Fixture fixture;
        const auto record = MakeRecord(fixture);
        const auto encoded = RecoveryJournalCodec::Encode(record);
        Tests::Require(encoded.Succeeded(), "fixture record should encode");

        auto encodedLimit = RecoveryJournalLimits{};
        encodedLimit.MaxEncodedBytes = encoded.Bytes.size() - 1;
        Tests::Require(!RecoveryJournalCodec::Encode(record, encodedLimit).Succeeded() &&
            !RecoveryJournalCodec::Decode(encoded.Bytes, encodedLimit).Succeeded(),
            "encoded-byte limits must apply to encode and decode");

        auto snapshotLimit = RecoveryJournalLimits{};
        snapshotLimit.MaxSnapshotBytes = 1;
        const auto snapshotPreparation = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, fixture.Preview, "workspace://journal-test", snapshotLimit);
        Tests::Require(!snapshotPreparation.Succeeded() &&
            !RecoveryJournalCodec::Encode(record, snapshotLimit).Succeeded() &&
            !RecoveryJournalCodec::Decode(encoded.Bytes, snapshotLimit).Succeeded(),
            "snapshot-byte limits must apply before a record is prepared and during codec operations");

        auto entryLimit = RecoveryJournalLimits{};
        entryLimit.MaxEntries = 1;
        const auto entryPreparation = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, fixture.Preview, "workspace://journal-test", entryLimit);
        Tests::Require(!entryPreparation.Succeeded() &&
            !RecoveryJournalCodec::Encode(record, entryLimit).Succeeded() &&
            !RecoveryJournalCodec::Decode(encoded.Bytes, entryLimit).Succeeded(),
            "entry-count limits must apply to preparation, encode, and decode");

        auto countOverLimit = encoded.Bytes;
        const std::size_t countOffset =
            8 + 4 + 4 + std::string("workspace://journal-test").size();
        WriteU32(countOverLimit, countOffset, 5000);
        RefreshIntegrity(countOverLimit);
        const auto countResult = RecoveryJournalCodec::Decode(countOverLimit);
        Tests::Require(!countResult.Succeeded() && countResult.Failure &&
            countResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::EntryLimitExceeded,
            "encoded entry counts beyond the configured maximum must be rejected");

        const auto invalidIdentity = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, fixture.Preview, "");
        Tests::Require(!invalidIdentity.Succeeded() && invalidIdentity.Failure &&
            invalidIdentity.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::InvalidWorkspaceIdentity,
            "record preparation requires explicit non-empty workspace context");

        auto mismatchedPreview = fixture.Preview;
        mismatchedPreview.Entries[0].ProposedContent = "caller-forged proposal";
        const auto mismatchedPreparation = RecoveryJournalCodec::PrepareRecord(
            fixture.Plan, mismatchedPreview, "workspace://journal-test");
        Tests::Require(!mismatchedPreparation.Succeeded() &&
            mismatchedPreparation.Failure &&
            mismatchedPreparation.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::PreparationFailed &&
            mismatchedPreparation.Failure->PreparationFailure &&
            mismatchedPreparation.Failure->PreparationFailure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::EditContentMismatch,
            "record preparation must replay the plan instead of trusting preview readiness or proposed bytes");
    }

    void TestTypedReplacementBridgeRoundTripAndProvenance()
    {
        auto inputs = ReplacementInputs();
        const auto context = ReplacementContext();
        auto batch = PrepareReplacementBatch(context, inputs);
        Tests::Require(batch.Succeeded(),
            "typed replacement fixture should be prepared without a workspace");

        const auto bridged = RecoveryJournalCodec::PrepareReplacementBatchRecord(*batch.Batch);
        Tests::Require(bridged.Succeeded() && bridged.Prepared->IsReady() &&
            bridged.Prepared->Disposition() == RecoveryJournalReplacementDisposition::RecordReady &&
            bridged.Prepared->Record().has_value(),
            "changed typed evidence should produce a ready v1 record disposition");
        const auto& evidence = *bridged.Prepared;
        const auto& record = *evidence.Record();
        Tests::Require(record.WorkspaceIdentity() == context.JournalWorkspaceIdentityCandidate,
            "the record must use D1's exact workspace identity candidate");
        Tests::Require(evidence.Provenance()->JournalWorkspaceIdentityCandidate() ==
                context.JournalWorkspaceIdentityCandidate &&
            evidence.Provenance()->C2CanonicalRootPath() !=
                evidence.Provenance()->JournalWorkspaceIdentityCandidate() &&
            evidence.Provenance()->OperationKind() == batch.Batch->OperationKind() &&
            evidence.Provenance()->BatchIdentity() == *batch.Batch->BatchIdentity() &&
            evidence.Provenance()->RawManifestHash() == *context.RawManifestHash &&
            evidence.Provenance()->C2SemanticFingerprint() == *context.C2SemanticFingerprint,
            "operation, batch, manifest, C2, and distinct root/workspace context must remain separate provenance");
        Tests::Require(evidence.Provenance()->Targets().size() == 4 &&
            evidence.Provenance()->ChangedEntryCount() == 3 &&
            evidence.Provenance()->NoOpEntryCount() == 1 &&
            evidence.Provenance()->Targets()[2].IsNoOp() &&
            evidence.Provenance()->Targets()[0].ObservedPhysicalId() ==
                inputs[3].PhysicalId,
            "ordered target provenance should retain physical IDs and mark no-op entries");
        Tests::Require(record.Entries().size() == 3 &&
            record.Entries()[0].RelativePath() == "src/a.bin" &&
            record.Entries()[0].OriginalBytes().empty() &&
            record.Entries()[0].ProposedBytes() == std::string("\0", 1) &&
            record.Entries()[1].RelativePath() == "src/empty-after.bin" &&
            record.Entries()[1].OriginalBytes() == std::string("\xff", 1) &&
            record.Entries()[1].ProposedBytes().empty() &&
            record.Entries()[2].RelativePath() == "src/z.bin" &&
            record.Entries()[2].OriginalBytes() == std::string("\0\xffold", 5) &&
            record.Entries()[2].ProposedBytes() == std::string("\0\xfe" "new", 5),
            "the v1 record should include only changed entries with exact binary snapshots");

        const auto encoded = RecoveryJournalCodec::Encode(record);
        Tests::Require(encoded.Succeeded() &&
            encoded.Bytes.size() == evidence.EncodedBytesRequired() &&
            evidence.EncodedBytesRequired() == batch.Batch->EncodedJournalBytesRequired(),
            "predicted encoded size should equal the actual v1 encoding");
        const auto fullEncodedHash = Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::span<const std::byte>(encoded.Bytes.data(), encoded.Bytes.size()));
        Tests::Require(evidence.EncodedBytesBlake3() == fullEncodedHash,
            "the bridge fingerprint should cover every encoded byte, including the trailer");

        const std::size_t payloadSize = encoded.Bytes.size() - Domain::Types::Hash::Size;
        const auto payloadHash = Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::span<const std::byte>(encoded.Bytes.data(), payloadSize));
        const auto recordIntegrity = Domain::Types::Hash::FromHex(record.IntegrityBlake3());
        Tests::Require(recordIntegrity == payloadHash && fullEncodedHash != payloadHash &&
            std::equal(recordIntegrity->Bytes().begin(), recordIntegrity->Bytes().end(),
                encoded.Bytes.end() - static_cast<std::ptrdiff_t>(Domain::Types::Hash::Size)),
            "v1 trailer integrity hashes the payload, while the complete encoded hash is a distinct value");

        const auto decoded = RecoveryJournalCodec::Decode(encoded.Bytes);
        const auto reencoded = decoded.Succeeded()
            ? RecoveryJournalCodec::Encode(*decoded.Record)
            : Infrastructure::Generation::RecoveryJournalEncodingResult{};
        Tests::Require(decoded.Succeeded() && reencoded.Succeeded() &&
            reencoded.Bytes == encoded.Bytes &&
            decoded.Record->Entries()[2].OriginalBytes() == std::string("\0\xffold", 5) &&
            decoded.Record->Entries()[2].ProposedBytes() == std::string("\0\xfe" "new", 5),
            "the exact binary record should survive existing v1 decode and re-encode");

        std::reverse(inputs.begin(), inputs.end());
        auto reverseBatch = PrepareReplacementBatch(context, inputs);
        Tests::Require(reverseBatch.Succeeded(), "reversed bridge batch should prepare");
        const auto reverseBridge = RecoveryJournalCodec::PrepareReplacementBatchRecord(*reverseBatch.Batch);
        Tests::Require(reverseBridge.Succeeded(), "reversed bridge evidence should remain valid");
        const auto reverseEncoding = RecoveryJournalCodec::Encode(*reverseBridge.Prepared->Record());
        Tests::Require(reverseEncoding.Succeeded() &&
            reverseEncoding.Bytes == encoded.Bytes &&
            reverseBridge.Prepared->Provenance()->BatchIdentity() ==
                evidence.Provenance()->BatchIdentity(),
            "caller request ordering must not change canonical D1 or v1 bytes");

        auto changedContext = context;
        changedContext.RawManifestHash = RawHash("same operations, new raw manifest");
        const auto provenanceChangedBatch = PrepareReplacementBatch(changedContext, inputs);
        Tests::Require(provenanceChangedBatch.Succeeded(), "provenance variant should prepare");
        const auto provenanceChanged = RecoveryJournalCodec::PrepareReplacementBatchRecord(
            *provenanceChangedBatch.Batch);
        Tests::Require(provenanceChanged.Succeeded(), "provenance variant should bridge");
        const auto provenanceChangedEncoding = RecoveryJournalCodec::Encode(
            *provenanceChanged.Prepared->Record());
        Tests::Require(provenanceChangedEncoding.Succeeded() &&
            provenanceChanged.Prepared->Provenance()->BatchIdentity() !=
                evidence.Provenance()->BatchIdentity() &&
            provenanceChanged.Prepared->Provenance()->RawManifestHash() !=
                evidence.Provenance()->RawManifestHash() &&
            provenanceChangedEncoding.Bytes == encoded.Bytes,
            "D1 provenance must differ even when v1 intentionally stores identical content records");
    }

    void TestTypedReplacementBridgeNoOpAndMoveInvalidation()
    {
        const auto context = ReplacementContext();
        const std::vector<ReplacementInput> noOpInputs{
            { "same.bin", "logical-same", TestPhysicalId("55555555555555555555555555555555"),
                "unchanged", "unchanged" }
        };
        auto noOpBatch = PrepareReplacementBatch(context, noOpInputs);
        const RecoveryJournalLimits zeroJournalLimits{ 0, 0, 0 };
        const auto notRequired = RecoveryJournalCodec::PrepareReplacementBatchRecord(
            *noOpBatch.Batch, zeroJournalLimits);
        Tests::Require(notRequired.Succeeded() && notRequired.Prepared->IsReady() &&
            notRequired.Prepared->Disposition() == RecoveryJournalReplacementDisposition::NotRequired &&
            !notRequired.Prepared->Record() &&
            notRequired.Prepared->EncodedBytesRequired() == 0 &&
            !notRequired.Prepared->EncodedBytesBlake3() &&
            notRequired.Prepared->Provenance()->ChangedEntryCount() == 0 &&
            notRequired.Prepared->Provenance()->NoOpEntryCount() == 1 &&
            notRequired.Prepared->Provenance()->Targets().size() == 1 &&
            notRequired.Prepared->Provenance()->Targets()[0].IsNoOp(),
            "all-no-op batches should be explicit successful NotRequired results even with zero journal caps");

        auto changedInputs = ReplacementInputs();
        auto batch = PrepareReplacementBatch(context, changedInputs);
        auto movedFromBatch = std::move(*batch.Batch);
        static_cast<void>(movedFromBatch);
        const auto invalidBatchResult = RecoveryJournalCodec::PrepareReplacementBatchRecord(*batch.Batch);
        Tests::Require(!invalidBatchResult.Succeeded() && invalidBatchResult.Failure &&
            invalidBatchResult.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::InvalidReplacementEvidence,
            "moved-from D1 evidence must be rejected by the bridge");

        auto readyBatch = PrepareReplacementBatch(context, changedInputs);
        auto bridgeResult = RecoveryJournalCodec::PrepareReplacementBatchRecord(*readyBatch.Batch);
        auto movedResult = std::move(bridgeResult);
        Tests::Require(movedResult.Succeeded() && !bridgeResult.Succeeded(),
            "moving a bridge result should invalidate the source readiness state");

        auto destination = RecoveryJournalCodec::PrepareReplacementBatchRecord(*readyBatch.Batch);
        *destination.Prepared = std::move(*movedResult.Prepared);
        Tests::Require(destination.Succeeded() && !movedResult.Succeeded(),
            "move assignment should transfer readiness and invalidate the source evidence");
        *destination.Prepared = std::move(*destination.Prepared);
        Tests::Require(destination.Succeeded(),
            "self move assignment should preserve valid prepared evidence");
        auto detached = std::move(*destination.Prepared);
        Tests::Require(detached.IsReady() && !destination.Succeeded(),
            "moving the prepared evidence itself should invalidate its former result");
    }

    void TestTypedReplacementBridgeLowerLimits()
    {
        const auto context = ReplacementContext();
        auto batch = PrepareReplacementBatch(context, ReplacementInputs());
        Tests::Require(batch.Succeeded(), "limit fixture should prepare as D1 evidence");
        const auto& preparedBatch = *batch.Batch;
        const RecoveryJournalLimits exactLimits{
            preparedBatch.EncodedJournalBytesRequired(),
            preparedBatch.RetainedSnapshotBytes(),
            preparedBatch.ChangedEntryCount()
        };
        const auto exact = RecoveryJournalCodec::PrepareReplacementBatchRecord(
            preparedBatch, exactLimits);
        Tests::Require(exact.Succeeded() && exact.Prepared->EncodedBytesRequired() ==
            preparedBatch.EncodedJournalBytesRequired(),
            "caller limits exactly equal to measured record requirements should pass");

        auto payloadBelow = exactLimits;
        --payloadBelow.MaxSnapshotBytes;
        const auto payloadRejected = RecoveryJournalCodec::PrepareReplacementBatchRecord(
            preparedBatch, payloadBelow);
        Tests::Require(!payloadRejected.Succeeded() && payloadRejected.Failure &&
            payloadRejected.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::SnapshotLimitExceeded,
            "one-byte-lower combined snapshot cap should fail before record snapshots are copied");

        auto encodedBelow = exactLimits;
        --encodedBelow.MaxEncodedBytes;
        const auto encodedRejected = RecoveryJournalCodec::PrepareReplacementBatchRecord(
            preparedBatch, encodedBelow);
        Tests::Require(!encodedRejected.Succeeded() && encodedRejected.Failure &&
            encodedRejected.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::EncodedLimitExceeded,
            "one-byte-lower encoded cap should fail before record snapshots are copied");

        auto entriesBelow = exactLimits;
        --entriesBelow.MaxEntries;
        const auto entriesRejected = RecoveryJournalCodec::PrepareReplacementBatchRecord(
            preparedBatch, entriesBelow);
        Tests::Require(!entriesRejected.Succeeded() && entriesRejected.Failure &&
            entriesRejected.Failure->Code ==
                Infrastructure::Generation::RecoveryJournalErrorCode::EntryLimitExceeded,
            "one-lower entry cap should reject the changed record count");
    }
}

int main()
{
    TestRoundTripDeterminismAndNoWorkspaceMutation();
    std::cout << "[PASS] Recovery journal round trip, deterministic bytes, and read-only preparation\n";
    TestCorruptionTruncationAndTrailingBytes();
    std::cout << "[PASS] Recovery journal corruption, truncation, and exact consumption\n";
    TestMalformedLengthsPathsDuplicatesAndVersion();
    std::cout << "[PASS] Recovery journal lengths, path safety, duplicates, hashes, and version\n";
    TestPortableRecoveryPaths();
    std::cout << "[PASS] Recovery journal portable path restrictions and aliases\n";
    TestConfiguredLimitsAndPreparationRevalidation();
    std::cout << "[PASS] Recovery journal configured limits and plan/preview revalidation\n";
    TestTypedReplacementBridgeRoundTripAndProvenance();
    std::cout << "[PASS] typed replacement bridge, exact v1 round trip, and provenance\n";
    TestTypedReplacementBridgeNoOpAndMoveInvalidation();
    std::cout << "[PASS] typed replacement no-op outcome and move invalidation\n";
    TestTypedReplacementBridgeLowerLimits();
    std::cout << "[PASS] typed replacement bridge exact and reduced codec limits\n";
    std::cout << "All BootstrapForge recovery journal tests passed.\n";
    return EXIT_SUCCESS;
}
