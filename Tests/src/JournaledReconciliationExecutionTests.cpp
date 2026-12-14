#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>
#include <Generation/LiveExistingFileReplacementTestAccess.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace
{
    using namespace BootstrapForge;
    using namespace Infrastructure::Generation;
    using Infrastructure::Reconciliation::ReconciliationPreview;

    void Require(bool value, std::string_view message)
    {
        if (!value) throw std::runtime_error(std::string(message));
    }

    class TempRoot final
    {
    public:
        TempRoot()
        {
            static std::atomic<unsigned long long> sequence{0};
            for (unsigned int attempt = 0; attempt < 100; ++attempt)
            {
                const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
                m_path = std::filesystem::temp_directory_path() /
                    ("bootstrapforge-d3b-c3-" + std::to_string(ticks) + "-" +
                        std::to_string(sequence.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
            }
            throw std::runtime_error("Could not create a unique C3 temporary workspace.");
        }
        ~TempRoot()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }
        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }
    private:
        std::filesystem::path m_path;
    };

    void WriteBytes(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("Could not create isolated C3 fixture file.");
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output) throw std::runtime_error("Could not write isolated C3 fixture file.");
    }

    std::string ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Could not read isolated C3 fixture file.");
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }

    nlohmann::json Resource(std::string id, std::string path, std::string content)
    {
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "file"}, {"content", std::move(content)}};
    }

    std::string Manifest(std::vector<nlohmann::json> resources)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = std::move(resources);
        root["relationships"] = nlohmann::json::array();
        return root.dump();
    }

    struct Review final
    {
        Application::Manifest::DesiredManifestValidationResult Desired;
        ReconciliationPreview Preview;
        Review(Application::Manifest::DesiredManifestValidationResult&& desired,
            ReconciliationPreview&& preview)
            : Desired(std::move(desired)), Preview(std::move(preview)) {}
        Review(const Review&) = delete;
        Review& operator=(const Review&) = delete;
        Review(Review&&) noexcept = default;
        Review& operator=(Review&&) noexcept = default;
    };

    Review BuildReview(const std::filesystem::path& root, std::string_view bytes)
    {
        auto desired = Infrastructure::Validation::DesiredManifestValidator{}.ValidateBytes(bytes);
        Require(desired.Status() ==
                Application::Manifest::DesiredManifestValidationStatus::Ready,
            "C3 desired manifest was not ready.");
        auto snapshot = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(root);
        Require(snapshot.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
            "C3 fixture scan was not complete.");
        auto preview = Infrastructure::Reconciliation::ReconciliationPreviewBuilder{}.Build(
            desired, snapshot);
        Require(preview.Status() ==
                Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "C3 review was not ready.");
        return Review(std::move(desired), std::move(preview));
    }

    std::string Blake3(std::string_view bytes)
    {
        return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
    }

    struct StageProbe final
    {
        std::filesystem::path Root;
        std::string FirstOriginal;
        std::string SecondOriginal;
        std::size_t Stages = 0;
        std::size_t Pinned = 0;
        std::size_t ThrowAtStage = 0;
        bool JournalPrecededStage = true;
        bool OriginalBeforeFirstStage = true;
    };

    void AfterPinned(const std::filesystem::path&, void* opaque)
    {
        auto& probe = *static_cast<StageProbe*>(opaque);
        ++probe.Pinned;
    }

    void ThrowAfterPinned(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("deterministic C3 stop after verified journal pin");
    }

    void ThrowAfterRename(const std::filesystem::path&, std::size_t, void*)
    {
        throw std::runtime_error("deterministic C3 stop after target rename");
    }

    void ThrowAfterInstalledVerification(const std::filesystem::path&,
        std::size_t, void*)
    {
        throw std::runtime_error("deterministic C3 stop after installed-byte verification");
    }

    bool FailFinalJournalVerification(const std::filesystem::path&, void*)
    {
        return true;
    }

    bool FailFinalTargetVerification(const std::filesystem::path&,
        std::size_t, void*)
    {
        return true;
    }

    void CountInitialScan(const std::filesystem::path&, void* context)
    {
        ++*static_cast<std::size_t*>(context);
    }

    void AfterStage(const std::filesystem::path& root, std::size_t index, void* opaque)
    {
        auto& probe = *static_cast<StageProbe*>(opaque);
        ++probe.Stages;
        probe.JournalPrecededStage = probe.JournalPrecededStage &&
            std::filesystem::exists(root / ".bootstrapforge" / "journals" / "batch.bfjournal");
        if (index == 0)
            probe.OriginalBeforeFirstStage = probe.OriginalBeforeFirstStage &&
                ReadBytes(root / "src" / "a.bin") == probe.FirstOriginal &&
                ReadBytes(root / "src" / "deep" / "b.txt") == probe.SecondOriginal;
        if (probe.ThrowAtStage == index + 1)
            throw std::runtime_error("deterministic C3 stage checkpoint failure");
    }

    void AddUnrelatedAfterApproval(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / "unrelated-after-approval.txt", "scope drift");
    }

    enum class InitialMutationKind
    {
        RewriteLeafSameSize,
        ReplaceParentKeepLeaf
    };

    struct InitialMutation final
    {
        InitialMutationKind Kind = InitialMutationKind::RewriteLeafSameSize;
        bool Succeeded = false;
    };

    void MutateAfterC3InitialScan(const std::filesystem::path& root, void* opaque)
    {
        auto& mutation = *static_cast<InitialMutation*>(opaque);
        try
        {
            if (mutation.Kind == InitialMutationKind::RewriteLeafSameSize)
            {
                WriteBytes(root / "src" / "nested" / "target.bin", "changed-old!!");
            }
            else
            {
                const auto parent = root / "src" / "nested";
                const auto movedParent = root / "src" / "nested-old";
                std::filesystem::rename(parent, movedParent);
                std::filesystem::create_directory(parent);
                std::filesystem::rename(movedParent / "target.bin", parent / "target.bin");
            }
            mutation.Succeeded = true;
        }
        catch (const std::exception&)
        {
            mutation.Succeeded = false;
        }
    }

    Review BuildBinaryUpdateReview(const std::filesystem::path& root,
        std::string_view firstAfter, std::string_view secondAfter,
        bool includeCreate = true)
    {
        std::vector<nlohmann::json> resources;
        resources.push_back(Resource("first", "/src/a.bin", std::string(firstAfter)));
        resources.push_back(Resource("second", "/src/deep/b.txt", std::string(secondAfter)));
        if (includeCreate)
            resources.push_back(Resource("future", "/src/new.bin", "deferred"));
        return BuildReview(root, Manifest(std::move(resources)));
    }

    void TestEndToEndBinaryReplacementAndRollback()
    {
        TempRoot root;
        const std::string oldFirst("old\0first", 9);
        // Validated JSON manifest strings are UTF-8; the internal journal
        // writer remains binary-safe, but this public reconciliation input
        // cannot express malformed UTF-8 bytes. NUL and multibyte UTF-8 are
        // covered here; D1 codec tests exercise arbitrary raw bytes.
        const std::string newFirst("new\0first\xC3\xA9", 11);
        const std::string oldSecond("old-second\r\n", 12);
        const std::string newSecond("new-second\n", 11);
        WriteBytes(root.Path() / "src" / "a.bin", oldFirst);
        WriteBytes(root.Path() / "src" / "deep" / "b.txt", oldSecond);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildBinaryUpdateReview(root.Path(), newFirst, newSecond);

        std::vector<std::string> order;
        bool exactApproval = true;
        bool journalAbsentDuringApproval = true;
        const auto journal = root.Path() / ".bootstrapforge" / "journals" / "batch.bfjournal";
        const auto approveBatch = [&](const JournaledReconciliationApprovalView& view)
        {
            order.push_back("batch");
            journalAbsentDuringApproval = journalAbsentDuringApproval &&
                !std::filesystem::exists(journal) &&
                ReadBytes(root.Path() / "src" / "a.bin") == oldFirst &&
                ReadBytes(root.Path() / "src" / "deep" / "b.txt") == oldSecond;
            exactApproval = exactApproval && view.Targets.size() == 2 &&
                view.ExistingRegularFileUpdatesOnly &&
                view.JournalFileName == "batch.bfjournal" &&
                view.Targets[0].RelativePath == "src/a.bin" &&
                view.Targets[1].RelativePath == "src/deep/b.txt" &&
                view.Targets[0].OriginalSnapshot == oldFirst &&
                view.Targets[0].ProposedSnapshot == newFirst &&
                view.Targets[1].OriginalSnapshot == oldSecond &&
                view.Targets[1].ProposedSnapshot == newSecond &&
                view.Targets[0].OriginalBlake3 == Blake3(oldFirst) &&
                view.Targets[0].ProposedBlake3 == Blake3(newFirst) &&
                view.DeferredCreateCandidates == 1 &&
                !view.D1BatchIdentity.empty() && !view.RootPhysicalId.empty() &&
                !view.JournalDirectoryPhysicalId.empty() &&
                view.PayloadIntegrityBlake3.size() == 64 &&
                view.EncodedJournalBlake3.size() == 64;
            return true;
        };
        const auto approveFile = [&](const JournaledReconciliationApprovalView&,
            const JournaledReconciliationTargetApprovalView& target)
        {
            order.push_back("file:" + std::string(target.RelativePath));
            journalAbsentDuringApproval = journalAbsentDuringApproval &&
                !std::filesystem::exists(journal);
            return target.OriginalBytes == target.OriginalSnapshot.size() &&
                target.ProposedBytes == target.ProposedSnapshot.size() &&
                Blake3(target.OriginalSnapshot) == target.OriginalBlake3 &&
                Blake3(target.ProposedSnapshot) == target.ProposedBlake3;
        };
        const auto approvePublication = [&](const JournaledReconciliationApprovalView&)
        {
            order.push_back("journal");
            return !std::filesystem::exists(journal) &&
                ReadBytes(root.Path() / "src" / "a.bin") == oldFirst &&
                ReadBytes(root.Path() / "src" / "deep" / "b.txt") == oldSecond;
        };
        StageProbe stageProbe{root.Path(), oldFirst, oldSecond};
        Detail::LiveExistingFileReplacementTestHooks hooks;
        hooks.AfterJournalPinnedBeforeReplacement = AfterPinned;
        hooks.AfterReplacementStageCreated = AfterStage;
        auto result = Detail::LiveExistingFileReplacementTestAccess::
            ExecuteExistingFileReconciliationWithJournal(
                review.Desired, review.Preview, root.Path(), "batch.bfjournal",
                approveBatch, approveFile, approvePublication, {}, hooks, &stageProbe);

        Require(result.Status == JournaledReconciliationStatus::Completed &&
                result.JournalPublished && result.JournalContentVerified &&
                result.JournalPinnedAndVerified && result.JournalFinalVerificationAttempted &&
                result.JournalFinalVerificationSucceeded &&
                result.TargetsFinalVerificationAttempted &&
                result.TargetsFinalVerificationSucceeded && !result.Partial &&
                !result.OutcomeUncertain && result.Steps.size() == 2 &&
                result.Steps[0].Status == JournaledReconciliationStepStatus::Replaced &&
                result.Steps[1].Status == JournaledReconciliationStepStatus::Replaced &&
                result.Steps[0].MutationConfirmed && result.Steps[1].MutationConfirmed &&
                exactApproval && journalAbsentDuringApproval && stageProbe.Pinned == 1 &&
                stageProbe.Stages == 2 && stageProbe.JournalPrecededStage &&
                stageProbe.OriginalBeforeFirstStage &&
                order == std::vector<std::string>{"batch", "file:src/a.bin",
                    "file:src/deep/b.txt", "journal"},
            "C3 must publish and pin an exact journal after ordered approvals, then replace both files.");
        Require(ReadBytes(root.Path() / "src" / "a.bin") == newFirst &&
                ReadBytes(root.Path() / "src" / "deep" / "b.txt") == newSecond &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                result.PayloadIntegrityBlake3 != result.EncodedJournalBlake3 &&
                result.TargetBytesRead <= result.TargetBytesReserved &&
                result.TargetBytesWritten == newFirst.size() + newSecond.size() &&
                result.TargetBytesWritten <= result.TargetBytesWrittenReserved &&
                result.TargetOperationBytesReserved == result.TargetBytesReserved +
                    result.TargetBytesWrittenReserved &&
                result.JournalBytesRead <= result.JournalBytesReserved &&
                result.StreamMetadataBytesRead <= result.StreamMetadataBytesReserved,
            "C3 must preserve raw bytes, defer creates, distinguish digests, and stay within reservations.");

        RecoveryJournalStore store;
        const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
        const auto inspection = store.Inspect(root.Path(), journalDirectory, "batch.bfjournal");
        Require(inspection.IsComplete() && inspection.Entries.size() == 2 &&
                inspection.Entries[0].State == RecoveryJournalEntryState::Proposed &&
                inspection.Entries[1].State == RecoveryJournalEntryState::Proposed,
            "The persisted journal must inspect both replacements as proposed.");
        const auto rollback = store.Rollback(root.Path(), journalDirectory, "batch.bfjournal",
            [](const auto& request)
            {
                return request.Candidates.size() == 2 &&
                    request.JournalFingerprint.size() == 64;
            },
            [](const auto&) { return true; });
        Require(rollback.Status == RecoveryJournalRollbackStatus::Completed &&
                ReadBytes(root.Path() / "src" / "a.bin") == oldFirst &&
                ReadBytes(root.Path() / "src" / "deep" / "b.txt") == oldSecond &&
                std::filesystem::exists(journal),
            "Explicit rollback must restore exact binary originals and retain the journal.");
    }

    void TestNoOpAndCreateOnlyDoNotPublish()
    {
        TempRoot root;
        WriteBytes(root.Path() / "src" / "same.txt", "same bytes");
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("same", "/src/same.txt", "same bytes"),
            Resource("new", "/src/new.txt", "future bytes")}));
        RecoveryJournalStore store;
        const auto result = store.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "noop.bfjournal", {}, {}, {});
        Require(result.Status == JournaledReconciliationStatus::NotRequired &&
                !result.JournalPublished && result.Steps.empty() && result.JournalPath.empty() &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "noop.bfjournal") &&
                ReadBytes(root.Path() / "src" / "same.txt") == "same bytes" &&
                !std::filesystem::exists(root.Path() / "src" / "new.txt"),
            "Unchanged and create-only desired state must return NotRequired without callbacks or writes.");
    }

    void TestApprovalDenialsAndCallbackFailure()
    {
        for (int scenario = 0; scenario < 6; ++scenario)
        {
            TempRoot root;
            const std::string original("before\0bytes", 12);
            WriteBytes(root.Path() / "src" / "file.bin", original);
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("file", "/src/file.bin", std::string("after\0bytes", 11))}));
            const int rejectedAt = scenario % 3;
            const bool throwCallback = scenario >= 3;
            int batchCalls = 0;
            int fileCalls = 0;
            int publicationCalls = 0;
            const auto batch = [&](const auto&)
            {
                ++batchCalls;
                if (rejectedAt == 0)
                {
                    if (throwCallback) throw std::runtime_error("batch approval fixture");
                    return false;
                }
                return true;
            };
            const auto file = [&](const auto&, const auto&)
            {
                ++fileCalls;
                if (rejectedAt == 1)
                {
                    if (throwCallback) throw std::runtime_error("file approval fixture");
                    return false;
                }
                return true;
            };
            const auto publication = [&](const auto&)
            {
                ++publicationCalls;
                if (rejectedAt == 2)
                {
                    if (throwCallback) throw std::runtime_error("publication approval fixture");
                    return false;
                }
                return true;
            };
            const auto result = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
                review.Desired, review.Preview, root.Path(), "denial.bfjournal",
                batch, file, publication);
            const bool expectedDenied = !throwCallback;
            const int expectedBatch = 1;
            const int expectedFile = rejectedAt == 0 ? 0 : 1;
            const int expectedPublication = rejectedAt < 2 ? 0 : 1;
            Require((expectedDenied && result.Status == JournaledReconciliationStatus::Denied) ||
                    (!expectedDenied && result.Status == JournaledReconciliationStatus::Failed),
                "Each declined or throwing batch, file, or publication approval must stop before journal publication.");
            Require(!result.JournalPublished && !std::filesystem::exists(
                    root.Path() / ".bootstrapforge" / "journals" / "denial.bfjournal") &&
                    ReadBytes(root.Path() / "src" / "file.bin") == original &&
                    result.Steps.size() == 1 && !result.Steps[0].MutationConfirmed &&
                    batchCalls == expectedBatch && fileCalls == expectedFile &&
                    publicationCalls == expectedPublication,
                "Approval failure must be one-shot and leave targets and journal unchanged.");
        }
    }

    void TestPostApprovalScopeDriftAndImmutableJournalName()
    {
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "file.txt", "old content");
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("file", "/src/file.txt", "new content")}));
            Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterApprovalBeforeRescan = AddUnrelatedAfterApproval;
            const auto approve = [](const auto&) { return true; };
            const auto result = Detail::LiveExistingFileReplacementTestAccess::
                ExecuteExistingFileReconciliationWithJournal(review.Desired, review.Preview,
                    root.Path(), "drift.bfjournal", approve,
                    [](const auto&, const auto&) { return true; }, approve, {}, hooks);
            Require(result.Status == JournaledReconciliationStatus::Changed &&
                    !result.JournalPublished &&
                    ReadBytes(root.Path() / "src" / "file.txt") == "old content" &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        "drift.bfjournal") &&
                    std::filesystem::exists(root.Path() / "unrelated-after-approval.txt"),
                "A full post-approval scan must block publication after unrelated scope drift.");
        }

        {
            TempRoot root;
            TempRoot redirectedRoot;
            WriteBytes(root.Path() / "src" / "file.txt", "old content");
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            WriteBytes(redirectedRoot.Path() / "src" / "file.txt", "redirected root");
            std::filesystem::create_directories(redirectedRoot.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("file", "/src/file.txt", "new content")}));
            std::string name = "stable.bfjournal";
            std::filesystem::path workspacePath = root.Path();
            JournaledReconciliationExecutionLimits limits;
            bool approvedExpectedName = false;
            bool approvedExpectedRootAndLimits = false;
            bool approvedExpectedCanonicalRoot = false;
            bool approvedExpectedLimit = false;
            const auto batch = [&](const JournaledReconciliationApprovalView& view)
            {
                approvedExpectedName = view.JournalFileName == "stable.bfjournal";
                approvedExpectedCanonicalRoot = !view.CanonicalWorkspacePath.empty() &&
                    view.CanonicalWorkspacePath.find(root.Path().filename().string()) !=
                        std::string_view::npos;
                approvedExpectedLimit = view.AppliedOperationLimits.MaxAggregateOperationTargetBytes ==
                    limits.MaxAggregateOperationTargetBytes;
                approvedExpectedRootAndLimits = approvedExpectedCanonicalRoot && approvedExpectedLimit;
                name = "changed.bfjournal";
                workspacePath = redirectedRoot.Path();
                limits.MaxAggregateOperationTargetBytes = 0;
                return true;
            };
            const auto result = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
                review.Desired, review.Preview, workspacePath, name,
                batch, [](const auto&, const auto&) { return true; },
                [](const auto&) { return true; }, limits);
            Require(result.Status == JournaledReconciliationStatus::Completed &&
                    approvedExpectedName && approvedExpectedRootAndLimits &&
                    std::filesystem::exists(root.Path() /
                        ".bootstrapforge" / "journals" / "stable.bfjournal") &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        "changed.bfjournal") &&
                    !std::filesystem::exists(redirectedRoot.Path() / ".bootstrapforge" /
                        "journals" / "stable.bfjournal") &&
                    ReadBytes(root.Path() / "src" / "file.txt") == "new content" &&
                    ReadBytes(redirectedRoot.Path() / "src" / "file.txt") == "redirected root",
                "The caller path, filename, and limits must be snapshotted before callbacks and used throughout.");
        }
    }

    void TestInitialScanLeafAndParentRevalidation()
    {
        for (const auto kind : {InitialMutationKind::RewriteLeafSameSize,
                InitialMutationKind::ReplaceParentKeepLeaf})
        {
            TempRoot root;
            const std::string original = "same-size-old";
            const std::string proposed = "desired-bytes";
            WriteBytes(root.Path() / "src" / "nested" / "target.bin", original);
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("target", "/src/nested/target.bin", proposed)}));
            InitialMutation mutation{kind};
            Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterFreshScanBeforeNativeTargets = MutateAfterC3InitialScan;
            int approvals = 0;
            const auto allow = [&](const auto&) { ++approvals; return true; };
            const auto result = Detail::LiveExistingFileReplacementTestAccess::
                ExecuteExistingFileReconciliationWithJournal(review.Desired, review.Preview,
                    root.Path(), "initial-stale.bfjournal", allow,
                    [&](const auto&, const auto&) { ++approvals; return true; },
                    allow, {}, hooks, &mutation);
            const auto changedTarget = root.Path() / "src" / "nested" / "target.bin";
            const auto expectedObserved = kind == InitialMutationKind::RewriteLeafSameSize
                ? std::string("changed-old!!") : original;
            Require(mutation.Succeeded && result.Status != JournaledReconciliationStatus::Completed &&
                    approvals == 0 && !result.JournalPublished &&
                    ReadBytes(changedTarget) == expectedObserved &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        "initial-stale.bfjournal"),
                kind == InitialMutationKind::RewriteLeafSameSize
                    ? "A same-size leaf rewrite after scanning must fail native binding before approval or publication."
                    : "Replacing a parent directory while retaining the same leaf file must fail native binding before approval or publication.");
        }
    }

    void TestMissingCallbacksAndJournalNameGuards()
    {
        for (int missing = 0; missing < 3; ++missing)
        {
            TempRoot root;
            const std::string original = "callback original";
            WriteBytes(root.Path() / "src" / "callback.txt", original);
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("callback", "/src/callback.txt", "callback proposed")}));
            int calls = 0;
            RecoveryJournalStore::JournaledReconciliationBatchApprovalHandler batch;
            RecoveryJournalStore::JournaledReconciliationFileApprovalHandler file;
            RecoveryJournalStore::JournaledReconciliationPublicationApprovalHandler publication;
            if (missing != 0)
                batch = [&](const auto&) { ++calls; return true; };
            if (missing != 1)
                file = [&](const auto&, const auto&) { ++calls; return true; };
            if (missing != 2)
                publication = [&](const auto&) { ++calls; return true; };
            const auto result = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
                review.Desired, review.Preview, root.Path(), "missing.bfjournal",
                batch, file, publication);
            Require(result.Status == JournaledReconciliationStatus::Blocked && calls == 0 &&
                    !result.JournalPublished &&
                    ReadBytes(root.Path() / "src" / "callback.txt") == original &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        "missing.bfjournal"),
                "Every missing approval callback must fail closed before publication and source writes.");
        }

        TempRoot root;
        const std::string original = "collision original";
        WriteBytes(root.Path() / "src" / "collision.txt", original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        const auto occupied = root.Path() / ".bootstrapforge" / "journals" / "occupied.bfjournal";
        WriteBytes(occupied, "preserve existing journal bytes");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("collision", "/src/collision.txt", "collision proposed")}));
        int callbacks = 0;
        const auto allow = [&](const auto&) { ++callbacks; return true; };
        const auto collision = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "occupied.bfjournal", allow,
            [&](const auto&, const auto&) { ++callbacks; return true; }, allow);
        const auto unsafe = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "unsafe.txt", allow,
            [&](const auto&, const auto&) { ++callbacks; return true; }, allow);
        Require(collision.Status != JournaledReconciliationStatus::Completed &&
                unsafe.Status != JournaledReconciliationStatus::Completed && callbacks == 0 &&
                ReadBytes(occupied) == "preserve existing journal bytes" &&
                ReadBytes(root.Path() / "src" / "collision.txt") == original &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "unsafe.txt"),
            "Occupied or unsafe journal destinations must be refused before callbacks without overwriting or editing targets.");
    }

    void TestFailureAfterFirstReplacementReportsPartialProgress()
    {
        TempRoot root;
        const std::string firstOriginal("first-old\0", 10);
        const std::string secondOriginal("second-old\0", 11);
        const std::string firstProposed("first-new\0", 10);
        const std::string secondProposed("second-new\0", 11);
        WriteBytes(root.Path() / "src" / "a.bin", firstOriginal);
        WriteBytes(root.Path() / "src" / "deep" / "b.txt", secondOriginal);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildBinaryUpdateReview(root.Path(), firstProposed, secondProposed, false);
        StageProbe probe{root.Path(), firstOriginal, secondOriginal};
        probe.ThrowAtStage = 2;
        Detail::LiveExistingFileReplacementTestHooks hooks;
        hooks.AfterReplacementStageCreated = AfterStage;
        const auto allow = [](const auto&) { return true; };
        const auto result = Detail::LiveExistingFileReplacementTestAccess::
            ExecuteExistingFileReconciliationWithJournal(review.Desired, review.Preview,
                root.Path(), "batch.bfjournal", allow,
                [](const auto&, const auto&) { return true; }, allow, {}, hooks, &probe);
        Require(result.Status == JournaledReconciliationStatus::Partial && result.Partial &&
                result.JournalPublished && result.Steps.size() == 2 &&
                result.Steps[0].Status == JournaledReconciliationStepStatus::Replaced &&
                result.Steps[0].MutationConfirmed &&
                result.Steps[1].Status == JournaledReconciliationStepStatus::Failed &&
                result.Steps[1].StageCreated && result.Steps[1].ResidualArtifactPossible &&
                ReadBytes(root.Path() / "src" / "a.bin") == firstProposed &&
                ReadBytes(root.Path() / "src" / "deep" / "b.txt") == secondOriginal &&
                result.TargetBytesWritten == firstProposed.size() &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "batch.bfjournal"),
            "A failure in a later target must retain the journal and truthfully report earlier confirmed writes and stage residue.");
    }

    void TestExactAndInsufficientOperationBudgets()
    {
        TempRoot root;
        const std::string original("budget-old\0", 11);
        const std::string proposed("budget-new\0", 11);
        WriteBytes(root.Path() / "src" / "budget.bin", original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("budget", "/src/budget.bin", proposed)}));

        const auto allow = [](const auto&) { return true; };
        const auto allowFile = [](const auto&, const auto&) { return true; };
        const auto baseline = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "base.bfjournal",
            allow, allowFile, allow);
        Require(baseline.Status == JournaledReconciliationStatus::Completed &&
                baseline.JournalPublished && baseline.JournalPinnedAndVerified &&
                !baseline.Steps.empty() && baseline.Steps[0].MutationConfirmed &&
                ReadBytes(root.Path() / "src" / "budget.bin") == proposed,
            "The baseline operation must complete so its reservations can be tested exactly.");
        const auto rollback = RecoveryJournalStore{}.Rollback(root.Path(),
            root.Path() / ".bootstrapforge" / "journals", "base.bfjournal",
            [](const auto&) { return true; }, [](const auto&) { return true; });
        Require(rollback.Status == RecoveryJournalRollbackStatus::Completed &&
                ReadBytes(root.Path() / "src" / "budget.bin") == original,
            "The budget fixture must restore its original bytes before cap tests.");
        std::filesystem::remove(root.Path() / ".bootstrapforge" / "journals" /
            "base.bfjournal");
        review = BuildReview(root.Path(), Manifest({
            Resource("budget", "/src/budget.bin", proposed)}));

        struct LimitCase final
        {
            std::string_view Name;
            std::size_t Required;
            void (*Set)(JournaledReconciliationExecutionLimits&, std::size_t);
        };
        const LimitCase cases[] = {
            {"target", baseline.TargetOperationBytesReserved,
                [](auto& limits, auto value) { limits.MaxAggregateOperationTargetBytes = value; }},
            {"scan", baseline.ScanBytesReserved,
                [](auto& limits, auto value) { limits.MaxAggregateOperationScanBytes = value; }},
            {"journal", baseline.JournalBytesReserved,
                [](auto& limits, auto value) { limits.MaxAggregateOperationJournalBytes = value; }},
            {"stream", baseline.StreamMetadataBytesReserved,
                [](auto& limits, auto value) { limits.MaxAggregateStreamMetadataBytes = value; }},
            {"approval", baseline.ApprovalMetadataBytesAccounted,
                [](auto& limits, auto value) { limits.MaxApprovalMetadataBytes = value; }},
            {"result metadata", baseline.ResultMetadataBytesReserved,
                [](auto& limits, auto value) { limits.MaxResultMetadataBytes = value; }},
            {"handles", baseline.PeakNativeHandlesReserved,
                [](auto& limits, auto value) { limits.MaxConcurrentNativeHandles = value; }}
        };

        for (std::size_t index = 0; index < std::size(cases); ++index)
        {
            Require(cases[index].Required > 0,
                "The operation must report a positive reservation for each bounded resource.");
            auto limits = JournaledReconciliationExecutionLimits{};
            cases[index].Set(limits, cases[index].Required - 1);
            int callbackCount = 0;
            const auto countApproval = [&](const auto&) { ++callbackCount; return true; };
            const auto countFileApproval = [&](const auto&, const auto&)
            {
                ++callbackCount;
                return true;
            };
            const std::string name = "cap" + std::to_string(index) + ".bfjournal";
            const auto blocked = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
                review.Desired, review.Preview, root.Path(), name,
                countApproval, countFileApproval, countApproval, limits);
            Require(blocked.Status != JournaledReconciliationStatus::Completed &&
                    blocked.Status != JournaledReconciliationStatus::Partial &&
                    callbackCount == 0 &&
                    ReadBytes(root.Path() / "src" / "budget.bin") == original &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" / name),
                std::string("One-below ") + std::string(cases[index].Name) +
                    " budget must refuse before approvals, journal publication, and target mutation.");
        }

        auto exact = JournaledReconciliationExecutionLimits{};
        for (const auto& item : cases) item.Set(exact, item.Required);
        const auto completed = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "pass.bfjournal",
            allow, allowFile, allow, exact);
        Require(completed.Status == JournaledReconciliationStatus::Completed &&
                completed.JournalPinnedAndVerified && completed.Steps.size() == 1 &&
                completed.Steps[0].MutationConfirmed &&
                ReadBytes(root.Path() / "src" / "budget.bin") == proposed,
            "The operation must accept the exact reservations reported for the same reviewed workspace.");
    }

    void TestPublishedJournalObserverFailureHasNoTargetWrites()
    {
        TempRoot root;
        const std::string original = "still original";
        WriteBytes(root.Path() / "src" / "observer.txt", original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("observer", "/src/observer.txt", "proposed bytes")}));
        Detail::LiveExistingFileReplacementTestHooks hooks;
        hooks.AfterJournalPinnedBeforeReplacement = ThrowAfterPinned;
        const auto allow = [](const auto&) { return true; };
        const auto result = Detail::LiveExistingFileReplacementTestAccess::
            ExecuteExistingFileReconciliationWithJournal(review.Desired, review.Preview,
                root.Path(), "observer.bfjournal", allow,
                [](const auto&, const auto&) { return true; }, allow, {}, hooks);
        Require(result.Status != JournaledReconciliationStatus::Completed &&
                result.JournalPublished && result.JournalContentVerified &&
                result.JournalPinnedAndVerified && !result.Steps.empty() &&
                !result.Steps[0].StageCreated && !result.Steps[0].MutationConfirmed &&
                ReadBytes(root.Path() / "src" / "observer.txt") == original &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "observer.bfjournal"),
            "An exception after verified publication must retain the journal and report no target mutation.");
    }

    void TestPinnedTargetRejectsCallbackWriter()
    {
        TempRoot root;
        const auto target = root.Path() / "src" / "pinned.txt";
        const std::string original = "pinned original";
        const std::string proposed = "pinned proposed";
        WriteBytes(target, original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("pinned", "/src/pinned.txt", proposed)}));
        bool callbackWriteSucceeded = false;
        const auto batch = [&](const auto&)
        {
            try
            {
                WriteBytes(target, "callback attempted replacement");
                callbackWriteSucceeded = true;
            }
            catch (const std::exception&)
            {
                callbackWriteSucceeded = false;
            }
            return true;
        };
        const auto allow = [](const auto&) { return true; };
        const auto result = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "pinned.bfjournal",
            batch, [](const auto&, const auto&) { return true; }, allow);
        const auto journal = root.Path() / ".bootstrapforge" / "journals" / "pinned.bfjournal";
        if (callbackWriteSucceeded)
        {
            Require(result.Status == JournaledReconciliationStatus::Changed &&
                    !result.JournalPublished && !std::filesystem::exists(journal) &&
                    ReadBytes(target) == "callback attempted replacement",
                "If a callback can change a target, the mandatory post-approval scan must block publication.");
        }
        else
        {
            Require(result.Status == JournaledReconciliationStatus::Completed &&
                    result.JournalPublished && ReadBytes(target) == proposed &&
                    std::filesystem::exists(journal),
                "A pinned restrictive handle should deny callback-time writes before the approved replacement proceeds.");
        }
    }

    void TestAlternateDataStreamRefusal()
    {
        TempRoot root;
        const auto target = root.Path() / "src" / "ads.txt";
        const std::string original = "default stream bytes";
        WriteBytes(target, original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        const auto alternate = std::filesystem::path(target.string() + ":bf011d3bc3");
        bool streamCreated = false;
        try
        {
            WriteBytes(alternate, "named stream fixture");
            streamCreated = true;
        }
        catch (const std::exception&)
        {
            std::cout << "SKIP ADS refusal fixture: this filesystem could not create a named stream.\n";
            return;
        }

        auto review = BuildReview(root.Path(), Manifest({
            Resource("ads", "/src/ads.txt", "updated default bytes")}));
        int approvals = 0;
        const auto countApproval = [&](const auto&) { ++approvals; return true; };
        const auto result = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, root.Path(), "ads.bfjournal",
            countApproval,
            [&](const auto&, const auto&) { ++approvals; return true; },
            countApproval);
        Require(streamCreated && result.Status != JournaledReconciliationStatus::Completed &&
                approvals == 0 && !result.JournalPublished &&
                ReadBytes(target) == original &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "ads.bfjournal"),
            "A target with an alternate data stream must be rejected before approvals/publication, preserving all bytes.");
    }

    void TestPostRenameAndPostVerificationAccounting()
    {
        const auto run = [](bool throwAfterRename)
        {
            TempRoot root;
            const std::string original("rename-old\0", 11);
            const std::string proposed("rename-new\0", 11);
            WriteBytes(root.Path() / "src" / "rename.bin", original);
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("rename", "/src/rename.bin", proposed)}));
            Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterReplacementRenameBeforeVerification = throwAfterRename
                ? ThrowAfterRename : nullptr;
            hooks.AfterReplacementVerification = throwAfterRename
                ? nullptr : ThrowAfterInstalledVerification;
            const auto allow = [](const auto&) { return true; };
            const auto result = Detail::LiveExistingFileReplacementTestAccess::
                ExecuteExistingFileReconciliationWithJournal(review.Desired,
                    review.Preview, root.Path(), throwAfterRename
                        ? "rename.bfjournal" : "verify.bfjournal",
                    allow, [](const auto&, const auto&) { return true; },
                    allow, {}, hooks);
            const auto journalName = throwAfterRename ? "rename.bfjournal" : "verify.bfjournal";
            const auto actual = ReadBytes(root.Path() / "src" / "rename.bin");
            Require(result.JournalPublished && result.Steps.size() == 1 &&
                    result.Steps[0].RenameAttempted && result.Steps[0].RenameSucceeded &&
                    result.TargetBytesWritten == proposed.size() &&
                    actual == proposed &&
                    std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        journalName),
                "Both post-rename checkpoints must leave the journal and report that rename succeeded.");
            if (throwAfterRename)
                Require(!result.Steps[0].MutationConfirmed &&
                        result.Steps[0].MutationPossible && result.OutcomeUncertain &&
                        result.Status == JournaledReconciliationStatus::Uncertain,
                    "A throw after rename but before verification must report possible mutation, not confirmed bytes.");
            else
            {
                Require(result.Steps[0].MutationConfirmed &&
                        result.Steps[0].InstalledBytesVerified,
                    "An exception after installed-byte verification must preserve confirmed progress.");
                Require(result.Status == JournaledReconciliationStatus::Partial ||
                        result.Status == JournaledReconciliationStatus::Uncertain,
                    "A post-install observer exception must not turn a verified write into an unqualified success.");
            }
        };
        run(true);
        run(false);
    }

    void TestFinalJournalAndTargetVerificationFactsAreSeparate()
    {
        const auto run = [](bool failJournal)
        {
            TempRoot root;
            const std::string original("final-old\0", 10);
            const std::string proposed("final-new\0", 10);
            WriteBytes(root.Path() / "src" / "final.bin", original);
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("final", "/src/final.bin", proposed)}));
            Detail::LiveExistingFileReplacementTestHooks hooks;
            if (failJournal)
                hooks.FailFinalJournalVerification = FailFinalJournalVerification;
            else
                hooks.FailFinalTargetVerification = FailFinalTargetVerification;
            const auto allow = [](const auto&) { return true; };
            const std::string_view journalName = failJournal
                ? "final-journal.bfjournal" : "final-target.bfjournal";
            const auto result = Detail::LiveExistingFileReplacementTestAccess::
                ExecuteExistingFileReconciliationWithJournal(review.Desired, review.Preview,
                    root.Path(), journalName, allow,
                    [](const auto&, const auto&) { return true; }, allow, {}, hooks);
            Require(result.JournalPublished && result.JournalContentVerified &&
                    result.JournalPinnedAndVerified && result.JournalFinalVerificationAttempted &&
                    result.Steps.size() == 1 && result.Steps[0].MutationConfirmed &&
                    ReadBytes(root.Path() / "src" / "final.bin") == proposed &&
                    std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        journalName),
                "Final-check failures must preserve historical publication and confirmed target facts.");
            Require(result.Status == JournaledReconciliationStatus::Partial && result.Partial &&
                    result.OutcomeUncertain,
                "A post-replacement final verification failure must report partial, uncertain execution.");
            if (failJournal)
            {
                Require(!result.JournalFinalVerificationSucceeded &&
                        !result.TargetsFinalVerificationAttempted &&
                        !result.TargetsFinalVerificationSucceeded &&
                        result.JournalError == RecoveryJournalStoreError::JournalFinalVerificationFailed &&
                        result.DiagnosticCode == "FINAL_JOURNAL_VERIFICATION_FAILED",
                    "A failed final journal check must not be overwritten by the earlier publication pin fact.");
            }
            else
            {
                Require(result.JournalFinalVerificationSucceeded &&
                        result.TargetsFinalVerificationAttempted &&
                        !result.TargetsFinalVerificationSucceeded &&
                        result.JournalError == RecoveryJournalStoreError::None &&
                        result.DiagnosticCode == "FINAL_TARGET_VERIFICATION_FAILED",
                    "A target-only final failure must leave independently successful journal verification visible.");
            }
        };
        run(true);
        run(false);
    }

    void TestStageExceptionSetsGlobalResidualFlag()
    {
        TempRoot root;
        const std::string original("stage-old\0", 10);
        const std::string proposed("stage-new\0", 10);
        WriteBytes(root.Path() / "src" / "stage.bin", original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("stage", "/src/stage.bin", proposed)}));
        StageProbe probe{root.Path(), original, {}};
        probe.ThrowAtStage = 1;
        Detail::LiveExistingFileReplacementTestHooks hooks;
        hooks.AfterReplacementStageCreated = AfterStage;
        const auto allow = [](const auto&) { return true; };
        const auto result = Detail::LiveExistingFileReplacementTestAccess::
            ExecuteExistingFileReconciliationWithJournal(review.Desired, review.Preview,
                root.Path(), "stage-residual.bfjournal", allow,
                [](const auto&, const auto&) { return true; }, allow, {}, hooks, &probe);
        Require(result.JournalPublished && result.TargetResidualArtifactPossible &&
                result.JournalFinalVerificationSucceeded &&
                result.TargetsFinalVerificationSucceeded &&
                result.Status == JournaledReconciliationStatus::Failed &&
                result.Steps.size() == 1 && result.Steps[0].StageCreated &&
                result.Steps[0].ResidualArtifactPossible && !result.Steps[0].MutationConfirmed &&
                !result.Partial && ReadBytes(root.Path() / "src" / "stage.bin") == original &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "stage-residual.bfjournal"),
            "A post-stage exception must report the residual globally without claiming target mutation.");
    }

    void TestInputAndEntryCapsRejectBeforeFilesystemObservation()
    {
        TempRoot root;
        const std::string original("caps-old\0", 9);
        WriteBytes(root.Path() / "src" / "a.bin", original);
        WriteBytes(root.Path() / "src" / "b.bin", original);
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("a", "/src/a.bin", "proposed-a"),
            Resource("b", "/src/b.bin", "proposed-b")}));
        int callbackCount = 0;
        std::size_t initialScans = 0;
        const auto approve = [&](const auto&) { ++callbackCount; return true; };
        const auto approveFile = [&](const auto&, const auto&) { ++callbackCount; return true; };
        const auto call = [&](const std::filesystem::path& workspace,
            std::string_view journalName, const JournaledReconciliationExecutionLimits& limits)
        {
            Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterFreshScanBeforeNativeTargets = CountInitialScan;
            return Detail::LiveExistingFileReplacementTestAccess::
                ExecuteExistingFileReconciliationWithJournal(review.Desired,
                    review.Preview, workspace, journalName, approve, approveFile,
                    approve, limits, hooks, &initialScans);
        };

        const std::string oversizedName(2'048, 'x');
        const auto invalidName = call(root.Path(), oversizedName, {});
        Require(invalidName.Status == JournaledReconciliationStatus::Blocked &&
                invalidName.JournalPath.empty() && invalidName.ScanBytesRead == 0 &&
                invalidName.ScanBytesReserved == 0 && callbackCount == 0 && initialScans == 0,
            "Oversized journal names must fail before copying, scanning, approval or path reporting.");

        const std::filesystem::path oversizedRoot(
            std::wstring(L"C:\\") + std::wstring(32'768, L'x'));
        const auto invalidRoot = call(oversizedRoot, "root.bfjournal", {});
        Require(invalidRoot.Status == JournaledReconciliationStatus::Blocked &&
                invalidRoot.JournalPath.empty() && invalidRoot.ScanBytesRead == 0 &&
                invalidRoot.ScanBytesReserved == 0 && callbackCount == 0 && initialScans == 0,
            "Oversized roots must fail before filesystem observation or journal path reporting.");

        auto lowEntryLimit = JournaledReconciliationExecutionLimits{};
        lowEntryLimit.Binding.Preparation.Journal.MaxEntries = 1;
        const auto tooManyEntries = call(root.Path(), "entries.bfjournal", lowEntryLimit);
        Require(tooManyEntries.Status == JournaledReconciliationStatus::Blocked &&
                tooManyEntries.JournalPath.empty() && tooManyEntries.ScanBytesRead == 0 &&
                tooManyEntries.ScanBytesReserved == 0 && tooManyEntries.Steps.empty() &&
                callbackCount == 0 && initialScans == 0 &&
                ReadBytes(root.Path() / "src" / "a.bin") == original &&
                ReadBytes(root.Path() / "src" / "b.bin") == original &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "entries.bfjournal"),
            "A caller's lower entry cap must fail before result-path copies, scanning or approval.");
    }

    void TestLongPhysicalIdentitiesRemainExact()
    {
        TempRoot root;
        auto longRoot = root.Path();
        std::error_code error;
        while (longRoot.native().size() <= 1'100)
        {
            longRoot /= std::string(90, 'l');
            if (!std::filesystem::create_directory(longRoot, error) || error)
            {
                std::cout << "SKIP long identity regression: filesystem rejected a >1024-character workspace path.\n";
                return;
            }
        }
        try
        {
            WriteBytes(longRoot / "src" / "long.txt", "long path original");
            std::filesystem::create_directories(longRoot / ".bootstrapforge" / "journals");
        }
        catch (const std::exception&)
        {
            std::cout << "SKIP long identity regression: filesystem could not create the journal fixture.\n";
            return;
        }
        std::optional<Review> reviewStorage;
        try
        {
            reviewStorage.emplace(BuildReview(longRoot, Manifest({
                Resource("long", "/src/long.txt", "long path proposed")})));
        }
        catch (const std::exception&)
        {
            std::cout << "SKIP long identity regression: scanner could not observe the long-path fixture.\n";
            return;
        }
        auto& review = *reviewStorage;
        std::string approvedWorkspaceIdentity;
        const auto approveBatch = [&](const JournaledReconciliationApprovalView& view)
        {
            approvedWorkspaceIdentity.assign(view.WorkspaceIdentity);
            return true;
        };
        const auto approveFile = [](const auto&, const auto&) { return true; };
        const auto approvePublication = [](const auto&) { return true; };
        const auto result = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
            review.Desired, review.Preview, longRoot, "long.bfjournal",
            approveBatch, approveFile, approvePublication);
        if (result.Status != JournaledReconciliationStatus::Completed)
        {
            Require(!result.JournalPublished &&
                    !std::filesystem::exists(longRoot / ".bootstrapforge" / "journals" /
                        "long.bfjournal") &&
                    ReadBytes(longRoot / "src" / "long.txt") == "long path original",
                "A long-path platform limitation must fail closed before journal or target mutation.");
            std::cout << "SKIP long identity regression: native binding rejected the long-path fixture ("
                << result.DiagnosticCode << ").\n";
            return;
        }
        const auto read = RecoveryJournalStore{}.Read(longRoot,
            longRoot / ".bootstrapforge" / "journals", "long.bfjournal");
        const auto pathMarker = result.JournalIdentity.find("|path=");
        const auto workspaceMarker = result.WorkspaceIdentity.find("|path=");
        Require(approvedWorkspaceIdentity.size() > 1'024 &&
                result.WorkspaceIdentity == approvedWorkspaceIdentity && read.Succeeded() &&
                read.Record->WorkspaceIdentity() == result.WorkspaceIdentity &&
                result.JournalIdentity.size() > 1'024 && pathMarker != std::string::npos &&
                workspaceMarker != std::string::npos &&
                result.JournalIdentity.substr(pathMarker + 6) ==
                    result.WorkspaceIdentity.substr(workspaceMarker + 6) +
                        "\\.bootstrapforge\\journals\\long.bfjournal",
            "Long physical identities must be exact and agree with approval and the persisted record.");
    }

    void TestLongResultIdentityCopyIsExactWithoutFilesystem()
    {
        JournaledReconciliationExecutionResult result;
        const std::string workspaceIdentity =
            "bf-win-workspace-v1|vol=0000000000000001|file=00000000000000000000000000000001|path=" +
            std::string(2'048, 'w');
        const std::string journalIdentity =
            "vol=0000000000000001|file=00000000000000000000000000000002|path=" +
            std::string(2'048, 'j');
        Require(Detail::LiveExistingFileReplacementTestAccess::
                    CopyResultIdentitiesExactlyForTest(result, workspaceIdentity, journalIdentity) &&
                result.WorkspaceIdentity == workspaceIdentity &&
                result.JournalIdentity == journalIdentity &&
                result.WorkspaceIdentity.size() > 1'024 &&
                result.JournalIdentity.size() > 1'024,
            "The shared pure result identity assignment must preserve complete identities beyond diagnostic bounds.");

        JournaledReconciliationExecutionResult oversized;
        const std::string tooLong(Detail::MaximumPublicPhysicalIdentityBytes + 1, 'x');
        Require(!Detail::LiveExistingFileReplacementTestAccess::
                    CopyResultIdentitiesExactlyForTest(oversized, workspaceIdentity, tooLong) &&
                oversized.JournalIdentity.empty(),
            "An identity beyond the explicit bound must be unavailable, never silently truncated.");
    }

    void Run(std::string_view name, void (*test)())
    {
        test();
        std::cout << "PASS " << name << '\n';
    }
}

int main()
{
    try
    {
#ifdef _WIN32
        Run("binary existing-file replacement, journal verification and rollback",
            TestEndToEndBinaryReplacementAndRollback);
        Run("no-op and create-only do not publish", TestNoOpAndCreateOnlyDoNotPublish);
        Run("approval denial and callback exception block all writes",
            TestApprovalDenialsAndCallbackFailure);
        Run("post-approval scope drift and immutable journal name",
            TestPostApprovalScopeDriftAndImmutableJournalName);
        Run("initial scan leaf and parent revalidation",
            TestInitialScanLeafAndParentRevalidation);
        Run("missing approvals, collision and unsafe journal name fail closed",
            TestMissingCallbacksAndJournalNameGuards);
        Run("later failure reports partial progress and retained journal",
            TestFailureAfterFirstReplacementReportsPartialProgress);
        Run("exact and one-under operation budget boundaries",
            TestExactAndInsufficientOperationBudgets);
        Run("post-publication exception retains journal before target staging",
            TestPublishedJournalObserverFailureHasNoTargetWrites);
        Run("pinned target blocks callback writer or forces fresh-scan refusal",
            TestPinnedTargetRejectsCallbackWriter);
        Run("alternate data stream targets fail closed", TestAlternateDataStreamRefusal);
        Run("rename and post-verification exceptions preserve progress",
            TestPostRenameAndPostVerificationAccounting);
        Run("final journal and target verification facts stay separate",
            TestFinalJournalAndTargetVerificationFactsAreSeparate);
        Run("stage exceptions report aggregate residual artifacts",
            TestStageExceptionSetsGlobalResidualFlag);
        Run("input and entry caps fail before filesystem observation",
            TestInputAndEntryCapsRejectBeforeFilesystemObservation);
        Run("long physical identities remain exact", TestLongPhysicalIdentitiesRemainExact);
        Run("long result identity copy is exact without filesystem",
            TestLongResultIdentityCopyIsExactWithoutFilesystem);
#else
        std::cout << "SKIP native journaled reconciliation tests: Windows-only verified replacement is unsupported here.\n";
#endif
        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "FAIL " << exception.what() << '\n';
        return 1;
    }
}
