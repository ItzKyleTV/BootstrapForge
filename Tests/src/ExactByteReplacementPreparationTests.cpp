#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactByteReplacementPreparation.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace BootstrapForge;
    using Infrastructure::Generation::ExactByteReplacementPreparationContext;
    using Infrastructure::Generation::ExactByteReplacementPreparationError;
    using Infrastructure::Generation::ExactByteReplacementPreparationLimits;
    using Infrastructure::Generation::ExactByteReplacementPreparer;
    using Infrastructure::Generation::ExactByteReplacementRequest;
    using Infrastructure::Generation::PreparedExactByteReplacementBatch;
    using Infrastructure::Cryptography::Hashing::Blake3Hasher;

    class TemporaryDirectory final
    {
    public:
        TemporaryDirectory()
        {
            static std::atomic_uint64_t sequence{ 0 };
            const auto base = std::filesystem::temp_directory_path();
            for (std::size_t attempt = 0; attempt < 100; ++attempt)
            {
                m_path = base / ("BootstrapForge-ReplaceBytes-pure-" +
                    std::to_string(sequence.fetch_add(1)) + "-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
                if (error && error != std::errc::file_exists)
                    throw std::runtime_error("Could not create isolated no-side-effect fixture.");
            }
            throw std::runtime_error("Could not reserve isolated no-side-effect fixture.");
        }
        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }
        TemporaryDirectory(const TemporaryDirectory&) = delete;
        TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }
    private:
        std::filesystem::path m_path;
    };

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    std::span<const std::byte> Bytes(std::string_view value)
    {
        return { reinterpret_cast<const std::byte*>(value.data()), value.size() };
    }

    Domain::Types::Hash HashOf(std::string_view value)
    {
        return Blake3Hasher{}.Compute(Bytes(value));
    }

    std::string PhysicalId(std::string_view suffix)
    {
        return "bf-win-fileid-v1:0123456789abcdef:" + std::string(suffix);
    }

    ExactByteReplacementPreparationContext Context()
    {
        ExactByteReplacementPreparationContext context;
        context.JournalWorkspaceIdentityCandidate =
            "bf-win-workspace-v1|vol=0123456789abcdef|file=0123456789abcdef0123456789abcdef|path=C:/workspace";
        context.C2RootIdentity.Version = "bf-win-root-v1";
        context.C2RootIdentity.CanonicalPath = R"(\\?\C:\workspace)";
        context.C2RootIdentity.PhysicalId = PhysicalId("11111111111111111111111111111111");
        context.RawManifestHash = HashOf("raw manifest bytes");
        context.C2SemanticFingerprint = HashOf("semantic c2 preview");
        context.C2FingerprintVersion =
            Infrastructure::Reconciliation::ReconciliationPreview::FingerprintVersion();
        context.ScanPolicyVersion = Infrastructure::Filesystem::PhysicalSnapshotPolicyVersion;
        return context;
    }

    struct OwnedRequest final
    {
        std::string Path;
        std::string LogicalId;
        std::string Physical;
        std::string Before;
        std::string After;

        [[nodiscard]] ExactByteReplacementRequest View() const
        {
            ExactByteReplacementRequest request;
            request.RelativePath = Path;
            request.DesiredLogicalId = LogicalId;
            request.ObservedPhysicalId = Physical;
            request.ObservedKind = Domain::Models::ResourceKind::File;
            request.BeforeBytes = Bytes(Before);
            request.AfterBytes = Bytes(After);
            request.ExpectedBeforeSize = Before.size();
            request.ExpectedBeforeBlake3 = HashOf(Before);
            request.ExpectedAfterSize = After.size();
            request.ExpectedAfterBlake3 = HashOf(After);
            return request;
        }
    };

    OwnedRequest Item(std::string path, std::string before, std::string after,
        std::string physicalSuffix = "22222222222222222222222222222222",
        std::string logical = "desired-file")
    {
        return { std::move(path), std::move(logical), PhysicalId(physicalSuffix),
            std::move(before), std::move(after) };
    }

    std::vector<ExactByteReplacementRequest> Views(const std::vector<OwnedRequest>& items)
    {
        std::vector<ExactByteReplacementRequest> result;
        result.reserve(items.size());
        for (const auto& item : items) result.push_back(item.View());
        return result;
    }

    Infrastructure::Generation::ExactByteReplacementPreparationResult Prepare(
        const ExactByteReplacementPreparationContext& context,
        const std::vector<OwnedRequest>& items,
        const ExactByteReplacementPreparationLimits& limits = {})
    {
        const auto views = Views(items);
        return ExactByteReplacementPreparer{}.Prepare(context, views, limits);
    }

    void RequireError(const auto& result, ExactByteReplacementPreparationError error)
    {
        if (result.Succeeded() || !result.Failure || result.Failure->Code != error)
        {
            const auto actual = result.Failure
                ? static_cast<int>(result.Failure->Code) : -1;
            throw std::runtime_error("preparation returned structured error " +
                std::to_string(actual) + ", expected " +
                std::to_string(static_cast<int>(error)));
        }
    }

    void TestBinarySnapshotsAndPurity()
    {
        TemporaryDirectory workspace;
        const auto file = workspace.Path() / "sentinel.bin";
        const std::string sentinel("sentinel\0bytes", 14);
        {
            std::ofstream output(file, std::ios::binary | std::ios::trunc);
            output.write(sentinel.data(), static_cast<std::streamsize>(sentinel.size()));
            Require(output.good(), "side-effect sentinel fixture should be written");
        }

        const std::string before("\0\xFFold", 5);
        const std::string after("\x00\xFEnew\0tail", 10);
        std::vector<OwnedRequest> items{ Item("Assets/blob.bin", before, after) };
        const auto result = Prepare(Context(), items);
        Require(result.Succeeded(), "binary replacement request should prepare");
        const auto& batch = *result.Batch;
        Require(batch.IsReady() && batch.HasChanges() && batch.ChangedEntryCount() == 1,
            "changed batch should be ready and typed as a change");
        Require(batch.OperationKind() ==
            Infrastructure::Generation::ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes,
            "operation kind should remain explicit");
        Require(!batch.IsExecutionAuthority() && !batch.JournalWorkspaceIdentityVerified(),
            "pure preparation must not grant authority or verify workspace identity");
        Require(batch.Entries().size() == 1 && batch.Entries()[0].BeforeBytes() &&
            batch.Entries()[0].AfterBytes(), "changed entries should own both exact snapshots");
        Require(*batch.Entries()[0].BeforeBytes() == before && *batch.Entries()[0].AfterBytes() == after,
            "binary snapshots and embedded NUL bytes should be preserved exactly");
        Require(batch.Entries()[0].BeforeBlake3() == HashOf(before) &&
            batch.Entries()[0].AfterBlake3() == HashOf(after),
            "fingerprints should cover raw bytes");

        const std::string empty;
        const std::string oneNul(1, '\0');
        const auto emptyResult = Prepare(Context(), {
            Item("empty.bin", empty, oneNul, "33333333333333333333333333333333", "empty") });
        Require(emptyResult.Succeeded() && emptyResult.Batch->Entries()[0].BeforeBytes() &&
            emptyResult.Batch->Entries()[0].BeforeBytes()->empty() &&
            emptyResult.Batch->Entries()[0].AfterBytes() &&
            *emptyResult.Batch->Entries()[0].AfterBytes() == oneNul,
            "empty files and a one-byte NUL payload should remain distinct exact snapshots");

        std::ifstream input(file, std::ios::binary);
        const std::string observed{ std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
        Require(observed == sentinel, "pure preparation must leave the filesystem untouched");
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    }

    void TestDeterministicIdentityAndBindings()
    {
        std::vector<OwnedRequest> first{
            Item("src/z.bin", "old-z", "new-z", "22222222222222222222222222222222", "z"),
            Item("src/a.bin", "old-a", "new-a", "33333333333333333333333333333333", "a") };
        auto second = first;
        std::reverse(second.begin(), second.end());
        const auto base = Context();
        const auto one = Prepare(base, first);
        const auto two = Prepare(base, second);
        Require(one.Succeeded() && two.Succeeded(), "both deterministic batches should prepare");
        Require(one.Batch->BatchIdentity() == two.Batch->BatchIdentity(),
            "input order should not affect canonical batch identity");
        Require(one.Batch->Entries()[0].RelativePath() == "src/a.bin" &&
            one.Batch->Entries()[1].RelativePath() == "src/z.bin",
            "prepared entries should use deterministic case-folded path ordering");

        auto changed = base;
        changed.RawManifestHash = HashOf("different raw manifest");
        Require(Prepare(changed, first).Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "raw manifest provenance must bind the batch identity");
        changed = base;
        changed.C2SemanticFingerprint = HashOf("different semantic review");
        Require(Prepare(changed, first).Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "semantic preview identity must bind the batch identity");
        changed = base;
        const auto otherJournalIdentity =
            std::string(base.JournalWorkspaceIdentityCandidate) + "-other";
        changed.JournalWorkspaceIdentityCandidate = otherJournalIdentity;
        Require(Prepare(changed, first).Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "journal workspace candidate must bind the batch identity");
        changed = base;
        changed.C2RootIdentity.PhysicalId = PhysicalId("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
        Require(Prepare(changed, first).Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "C2 root physical identity must bind the batch identity");
        changed = base;
        changed.ScanLimits.MaxEntries--;
        Require(Prepare(changed, first).Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "scan policy limits must bind the batch identity");
        changed = base;
        changed.PreviewLimits.MaxDiagnostics--;
        Require(Prepare(changed, first).Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "preview policy limits must bind the batch identity");

        auto altered = first;
        altered[0].After = "new-z-with-different-size";
        auto alteredResult = Prepare(base, altered);
        Require(alteredResult.Succeeded() &&
            alteredResult.Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "replacement bytes and hashes must bind the batch identity");
        altered = first;
        altered[0].Path = "src/renamed-z.bin";
        alteredResult = Prepare(base, altered);
        Require(alteredResult.Succeeded() &&
            alteredResult.Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "normalized destination path must bind the batch identity");
        altered = first;
        altered[0].Physical = PhysicalId("44444444444444444444444444444444");
        alteredResult = Prepare(base, altered);
        Require(alteredResult.Succeeded() &&
            alteredResult.Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "observed physical identity must bind the batch identity");
        altered = first;
        altered[0].Before = "changed old bytes";
        alteredResult = Prepare(base, altered);
        Require(alteredResult.Succeeded() &&
            alteredResult.Batch->BatchIdentity() != one.Batch->BatchIdentity(),
            "observed before bytes and hash must bind the batch identity");
    }

    void TestNoOpsAndEmptyBatch()
    {
        std::vector<OwnedRequest> mixed{
            Item("a.bin", "same", "same", "22222222222222222222222222222222", "a"),
            Item("b.bin", "old", "new", "33333333333333333333333333333333", "b") };
        const auto result = Prepare(Context(), mixed);
        Require(result.Succeeded() && result.Batch->NoOpEntryCount() == 1 &&
            result.Batch->ChangedEntryCount() == 1 && result.Batch->HasChanges(),
            "mixed batch should classify no-op and changed entries");
        Require(result.Batch->Entries()[0].IsNoOp() &&
            !result.Batch->Entries()[0].BeforeBytes() && !result.Batch->Entries()[0].AfterBytes(),
            "no-op entry should retain metadata but not duplicate snapshots");
        Require(result.Batch->Entries()[1].BeforeBytes() && result.Batch->Entries()[1].AfterBytes(),
            "changed entry should retain exact snapshots");

        const std::string rawNoOp("\0raw", 4);
        std::vector<OwnedRequest> unchanged{
            Item("same.bin", rawNoOp, rawNoOp, "44444444444444444444444444444444", "same") };
        const auto noOp = Prepare(Context(), unchanged);
        Require(noOp.Succeeded() && !noOp.Batch->HasChanges() &&
            noOp.Batch->ChangedEntryCount() == 0 && noOp.Batch->NoOpEntryCount() == 1 &&
            noOp.Batch->RetainedSnapshotBytes() == 0 &&
            noOp.Batch->EncodedJournalBytesRequired() == 0 && noOp.Batch->Entries()[0].IsNoOp(),
            "all-no-op batch should be valid evidence with no journal payload requirement");
        auto noJournalLimits = ExactByteReplacementPreparationLimits{};
        noJournalLimits.Journal.MaxSnapshotBytes = 0;
        noJournalLimits.Journal.MaxEncodedBytes = 0;
        Require(Prepare(Context(), unchanged, noJournalLimits).Succeeded(),
            "no-op-only inputs should need neither snapshot nor encoded journal capacity");
        noJournalLimits.MaxInputBytes = 7;
        RequireError(Prepare(Context(), unchanged, noJournalLimits),
            ExactByteReplacementPreparationError::InputByteLimitExceeded);
        RequireError(Prepare(Context(), {}), ExactByteReplacementPreparationError::EmptyBatch);
    }

    void TestHashSizeAndBudgetBoundaries()
    {
        std::vector<OwnedRequest> items{ Item("a.bin", "old", "newer") };
        const auto defaultResult = Prepare(Context(), items);
        Require(defaultResult.Succeeded(), "small baseline request should prepare");
        const auto snapshotBytes = defaultResult.Batch->RetainedSnapshotBytes();
        const auto encodedBytes = defaultResult.Batch->EncodedJournalBytesRequired();
        const auto canonicalBytes = defaultResult.Batch->CanonicalIdentityBytes();
        const auto metadataBytes = defaultResult.Batch->MetadataBytes();
        constexpr std::string_view identityDomain =
            "BootstrapForge/ExactExistingFileReplaceBytesBatch/v1";
        const auto context = Context();
        const std::size_t expectedCanonicalBytes =
            8 + identityDomain.size() + 8 +
            8 + context.JournalWorkspaceIdentityCandidate.size() +
            8 + context.C2RootIdentity.Version.size() +
            8 + context.C2RootIdentity.CanonicalPath.size() +
            8 + context.C2RootIdentity.PhysicalId.size() +
            40 + 40 +
            8 + context.C2FingerprintVersion.size() +
            8 + context.ScanPolicyVersion.size() +
            26 * 8 +
            8 + items[0].Path.size() +
            8 + items[0].LogicalId.size() +
            8 + items[0].Physical.size() +
            4 + 8 + 8 + 40 + 40 + 1;
        Require(canonicalBytes == expectedCanonicalBytes,
            "canonical identity byte metric should exactly match its streaming encoding");
        const std::size_t expectedV1Bytes = 20 +
            context.JournalWorkspaceIdentityCandidate.size() + Domain::Types::Hash::Size +
            84 + items[0].Path.size() + items[0].Before.size() + items[0].After.size();
        Require(encodedBytes == expectedV1Bytes,
            "encoded byte requirement should include exact v1 header, entry framing, payload, and digest");

        auto exact = ExactByteReplacementPreparationLimits{};
        exact.Journal.MaxSnapshotBytes = snapshotBytes;
        exact.Journal.MaxEncodedBytes = encodedBytes;
        exact.MaxInputBytes = defaultResult.Batch->ProcessedInputBytes();
        exact.MaxCanonicalBytes = canonicalBytes;
        exact.MaxMetadataBytes = metadataBytes;
        Require(Prepare(Context(), items, exact).Succeeded(),
            "exact snapshot, encoded, input, metadata and canonical limits should pass");

        auto smaller = exact;
        smaller.Journal.MaxSnapshotBytes--;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::SnapshotLimitExceeded);
        smaller = exact;
        smaller.Journal.MaxEncodedBytes--;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::EncodedLimitExceeded);
        smaller = exact;
        smaller.MaxInputBytes--;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::InputByteLimitExceeded);
        smaller = exact;
        smaller.MaxCanonicalBytes--;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::CanonicalIdentityLimitExceeded);
        smaller = exact;
        smaller.MaxMetadataBytes--;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::MetadataLimitExceeded);
        smaller = {};
        smaller.MaxFileBytes = 5;
        Require(Prepare(Context(), items, smaller).Succeeded(), "exact per-file size limit should pass");
        smaller.MaxFileBytes = 4;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::InputByteLimitExceeded);
        smaller = {};
        smaller.MaxPathBytes = 5;
        smaller.MaxComponentBytes = 5;
        Require(Prepare(Context(), items, smaller).Succeeded(), "exact path and component limits should pass");
        smaller.MaxPathBytes = 4;
        RequireError(Prepare(Context(), items, smaller), ExactByteReplacementPreparationError::InvalidPath);

        const std::vector<OwnedRequest> prefixBoundaries{
            Item("src/a/file", "old", "new") };
        auto prefixLimits = ExactByteReplacementPreparationLimits{};
        prefixLimits.MaxPathPrefixEntries = 3;
        Require(Prepare(Context(), prefixBoundaries, prefixLimits).Succeeded(),
            "exact distinct directory-prefix cap should pass");
        prefixLimits.MaxPathPrefixEntries = 2;
        RequireError(Prepare(Context(), prefixBoundaries, prefixLimits),
            ExactByteReplacementPreparationError::PathPrefixLimitExceeded);

        auto malformed = Views(items);
        malformed[0].ExpectedBeforeSize++;
        auto result = ExactByteReplacementPreparer{}.Prepare(Context(), malformed);
        RequireError(result, ExactByteReplacementPreparationError::BeforeSizeMismatch);
        malformed = Views(items);
        malformed[0].ExpectedBeforeBlake3 = HashOf("not old");
        result = ExactByteReplacementPreparer{}.Prepare(Context(), malformed);
        RequireError(result, ExactByteReplacementPreparationError::BeforeHashMismatch);
        malformed = Views(items);
        malformed[0].ExpectedAfterBlake3 = HashOf("not new");
        result = ExactByteReplacementPreparer{}.Prepare(Context(), malformed);
        RequireError(result, ExactByteReplacementPreparationError::AfterHashMismatch);
        malformed = Views(items);
        malformed[0].ExpectedAfterSize++;
        result = ExactByteReplacementPreparer{}.Prepare(Context(), malformed);
        RequireError(result, ExactByteReplacementPreparationError::AfterSizeMismatch);
    }

    void TestPathAndIdentityRefusals()
    {
        const auto context = Context();
        const auto rejectedPath = [&](std::string path, ExactByteReplacementPreparationError expected)
        {
            const auto result = Prepare(context,
                { Item(std::move(path), "old", "new") });
            RequireError(result, expected);
        };
        rejectedPath("../escape", ExactByteReplacementPreparationError::InvalidPath);
        rejectedPath("a\\b", ExactByteReplacementPreparationError::InvalidPath);
        rejectedPath("C:/absolute", ExactByteReplacementPreparationError::InvalidPath);
        rejectedPath("CON.txt", ExactByteReplacementPreparationError::InvalidPath);
        rejectedPath("CONIN$.txt", ExactByteReplacementPreparationError::InvalidPath);
        rejectedPath("name~1.txt", ExactByteReplacementPreparationError::InvalidPath);
        rejectedPath("name.bfjournal", ExactByteReplacementPreparationError::ReservedPath);
        rejectedPath(".git/config", ExactByteReplacementPreparationError::ReservedPath);
        rejectedPath(".bootstrapforge/state", ExactByteReplacementPreparationError::ReservedPath);
        rejectedPath(".bf-journal-stage-12-34.tmp", ExactByteReplacementPreparationError::ReservedPath);

        const auto requireAncestor = [&](std::vector<OwnedRequest> items)
        {
            RequireError(Prepare(context, items), ExactByteReplacementPreparationError::AncestorOverlap);
            std::reverse(items.begin(), items.end());
            RequireError(Prepare(context, items), ExactByteReplacementPreparationError::AncestorOverlap);
        };
        for (const auto& sibling : { std::string("src backup/file"),
                std::string("src.backup/file"), std::string("src-backup/file") })
        {
            requireAncestor({
                Item("src", "old", "new", "22222222222222222222222222222222", "root"),
                Item(sibling, "old", "new", "33333333333333333333333333333333", "sibling"),
                Item("src/child", "old", "new", "44444444444444444444444444444444", "child") });
        }
        requireAncestor({
            Item("a/b", "old", "new", "22222222222222222222222222222222", "ancestor"),
            Item("a/bb", "old", "new", "33333333333333333333333333333333", "interleaved"),
            Item("a/b/c", "old", "new", "44444444444444444444444444444444", "nested") });
        RequireError(Prepare(context, {
            Item("src/a", "old", "new", "22222222222222222222222222222222", "a"),
            Item("src-backup/file", "old", "new", "33333333333333333333333333333333", "b"),
            Item("SRC/child", "old", "new", "44444444444444444444444444444444", "c") }),
            ExactByteReplacementPreparationError::SharedPrefixSpellingMismatch);
        Require(Prepare(context, {
            Item("src/a", "old", "new", "22222222222222222222222222222222", "a"),
            Item("src-backup/file", "old", "new", "33333333333333333333333333333333", "b"),
            Item("src/child/deeper", "old", "new", "44444444444444444444444444444444", "c") }).Succeeded(),
            "consistent shared directory spelling with interleaved siblings should pass");
        RequireError(Prepare(context, {
            Item("src/a", "old", "new", "22222222222222222222222222222222", "a"),
            Item("SRC/A", "old", "new", "33333333333333333333333333333333", "b") }),
            ExactByteReplacementPreparationError::DuplicateDestination);
        RequireError(Prepare(context, {
            Item("a", "old", "new", "22222222222222222222222222222222", "same"),
            Item("b", "old", "new", "33333333333333333333333333333333", "same") }),
            ExactByteReplacementPreparationError::InvalidLogicalId);
        RequireError(Prepare(context, {
            Item("a", "old", "new", "22222222222222222222222222222222", "a"),
            Item("b", "old", "new", "22222222222222222222222222222222", "b") }),
            ExactByteReplacementPreparationError::DuplicatePhysicalIdentity);

        auto directory = Item("directory", "old", "new");
        auto request = directory.View();
        request.ObservedKind = Domain::Models::ResourceKind::Directory;
        RequireError(ExactByteReplacementPreparer{}.Prepare(context, std::span(&request, 1)),
            ExactByteReplacementPreparationError::UnsupportedTargetKind);
        request = directory.View();
        request.ObservedPhysicalId =
            "bf-win-fileid-v1:aaaaaaaaaaaaaaaa:ffffffffffffffffffffffffffffffff";
        RequireError(ExactByteReplacementPreparer{}.Prepare(context, std::span(&request, 1)),
            ExactByteReplacementPreparationError::PhysicalVolumeMismatch);
    }

    void TestBindingAndMoveInvalidation()
    {
        auto item = Item("file.bin", "before", "after");
        auto context = Context();
        auto result = Prepare(context, { item });
        Require(result.Succeeded(), "valid binding should prepare");
        auto batch = std::move(*result.Batch);
        Require(batch.IsReady(), "moved-to batch should remain ready");
        Require(!result.Batch->IsReady() && !result.Batch->BatchIdentity() &&
            result.Batch->Entries().empty() && result.Batch->Binding().JournalWorkspaceIdentityCandidate.empty() &&
            result.Batch->Binding().C2RootIdentity.PhysicalId.empty(),
            "moved-from batch should lose identity, bindings, and entries");

        auto targetResult = Prepare(context, { item });
        auto target = std::move(*targetResult.Batch);
        target = std::move(target);
        Require(target.IsReady(), "self move assignment should preserve batch readiness");

        auto sourceResult = Prepare(context, { Item("other.bin", "old", "new") });
        auto source = std::move(*sourceResult.Batch);
        target = std::move(source);
        Require(target.IsReady() && !source.IsReady() && !source.BatchIdentity() && source.Entries().empty(),
            "move assignment should transfer valid evidence and invalidate source");

        auto wholeResult = Prepare(context, { item });
        auto movedResult = std::move(wholeResult);
        Require(movedResult.Succeeded() && !wholeResult.Succeeded(),
            "moving a result should leave its source unsuccessful");
        auto extractedResult = Prepare(context, { item });
        auto extractedBatch = std::move(*extractedResult.Batch);
        Require(extractedBatch.IsReady() && !extractedResult.Succeeded(),
            "moving a batch out of a result should clear result success");
        auto assignSource = Prepare(context, { item });
        auto assignTarget = Prepare(context, { Item("destination.bin", "before", "after") });
        assignTarget = std::move(assignSource);
        Require(assignTarget.Succeeded() && !assignSource.Succeeded(),
            "moving into a result should invalidate the moved-from result status");
        assignTarget = std::move(assignTarget);
        Require(assignTarget.Succeeded(), "self-moving a result should preserve success");
    }

    void TestInvalidContextAndLimits()
    {
        const std::vector<OwnedRequest> items{ Item("a.bin", "old", "new") };
        auto context = Context();
        context.RawManifestHash.reset();
        RequireError(Prepare(context, items), ExactByteReplacementPreparationError::InvalidBinding);
        context = Context();
        context.C2FingerprintVersion = "other-version";
        RequireError(Prepare(context, items), ExactByteReplacementPreparationError::InvalidBinding);
        context = Context();
        context.C2RootIdentity.CanonicalPath = R"(\?C:workspace)";
        RequireError(Prepare(context, items), ExactByteReplacementPreparationError::InvalidRootIdentity);
        context = Context();
        context.C2RootIdentity.CanonicalPath = std::string(R"(\\?\C:\)") + "COM\xC2\xB9";
        RequireError(Prepare(context, items), ExactByteReplacementPreparationError::InvalidRootIdentity);
        context = Context();
        std::string longUnicodeComponent;
        for (int index = 0; index < 86; ++index) longUnicodeComponent += "\xE2\x80\xA6";
        context.C2RootIdentity.CanonicalPath = std::string(R"(\\?\C:\)") + longUnicodeComponent;
        RequireError(Prepare(context, items), ExactByteReplacementPreparationError::InvalidRootIdentity);

        auto limits = ExactByteReplacementPreparationLimits{};
        limits.Journal.MaxEntries = 0;
        RequireError(Prepare(Context(), items, limits), ExactByteReplacementPreparationError::InvalidLimits);
        limits = {};
        limits.Journal.MaxEntries = 1;
        RequireError(Prepare(Context(), {
            Item("a.bin", "old", "new", "22222222222222222222222222222222", "a"),
            Item("b.bin", "old", "new", "33333333333333333333333333333333", "b") }, limits),
            ExactByteReplacementPreparationError::EntryLimitExceeded);

        auto cross = Context();
        cross.ScanLimits.MaxEntries = 1;
        const std::vector<OwnedRequest> two{
            Item("a", "old", "new", "22222222222222222222222222222222", "a"),
            Item("b", "old", "new", "33333333333333333333333333333333", "b") };
        RequireError(Prepare(cross, two), ExactByteReplacementPreparationError::ScanEntryLimitExceeded);
        cross = Context();
        cross.PreviewLimits.MaxEntries = 1;
        RequireError(Prepare(cross, two), ExactByteReplacementPreparationError::PreviewEntryLimitExceeded);
        cross = Context();
        cross.ScanLimits.MaxPathBytes = 4;
        RequireError(Prepare(cross, { Item("a.bin", "old", "new") }),
            ExactByteReplacementPreparationError::ObservationPathLimitExceeded);
        cross = Context();
        cross.PreviewLimits.MaxPathBytes = 4;
        RequireError(Prepare(cross, { Item("a.bin", "old", "new") }),
            ExactByteReplacementPreparationError::ObservationPathLimitExceeded);
        cross = Context();
        cross.ScanLimits.MaxDepth = 1;
        RequireError(Prepare(cross, { Item("dir/file", "old", "new") }),
            ExactByteReplacementPreparationError::ObservationDepthLimitExceeded);
        cross = Context();
        cross.ScanLimits.MaxFileBytes = 2;
        RequireError(Prepare(cross, { Item("a.bin", "old", "new") }),
            ExactByteReplacementPreparationError::ObservationFileLimitExceeded);
        cross = Context();
        cross.ScanLimits.MaxAggregateBytes = 5;
        RequireError(Prepare(cross, two),
            ExactByteReplacementPreparationError::ObservationAggregateLimitExceeded);
        cross = Context();
        cross.ScanLimits.MaxFileBytes = 1;
        Require(Prepare(cross, { Item("a.bin", "x", "desired bytes may be larger") }).Succeeded(),
            "desired bytes remain bounded by D1 limits, not physical before-scan file limits");
    }

    void Run(std::string_view name, void (*test)(), std::size_t& count)
    {
        test();
        ++count;
        std::cout << "[PASS] " << name << '\n';
    }
}

int main()
{
    try
    {
        std::size_t groups = 0;
        Run("binary snapshots and pure filesystem behavior", TestBinarySnapshotsAndPurity, groups);
        Run("deterministic identity and bindings", TestDeterministicIdentityAndBindings, groups);
        Run("no-op and empty batch semantics", TestNoOpsAndEmptyBatch, groups);
        Run("hash, size, and exact byte-budget boundaries", TestHashSizeAndBudgetBoundaries, groups);
        Run("path and physical identity refusals", TestPathAndIdentityRefusals, groups);
        Run("binding and move invalidation", TestBindingAndMoveInvalidation, groups);
        Run("invalid context and count limits", TestInvalidContextAndLimits, groups);
        std::cout << "Passed " << groups << " exact-byte preparation test groups.\n";
        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[FAIL] " << exception.what() << '\n';
        return 1;
    }
}
