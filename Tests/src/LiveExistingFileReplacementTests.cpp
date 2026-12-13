#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExistingFileReplacement.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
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
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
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
    using Application::Manifest::DesiredManifestValidationResult;
    using Infrastructure::Generation::LiveExistingFileReplacementLimits;
    using Infrastructure::Generation::LiveExistingFileReplacementPreparer;
    using Infrastructure::Generation::LiveExistingFileReplacementStatus;
    using Infrastructure::Reconciliation::ReconciliationPreview;
    using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
    using Infrastructure::Validation::DesiredManifestValidator;

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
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
                    ("bootstrapforge-d2b-" + std::to_string(ticks) + "-" +
                        std::to_string(sequence.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
            }
            throw std::runtime_error("Could not create a unique D2B temporary directory.");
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
        if (!output) throw std::runtime_error("Could not create isolated test fixture file.");
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output) throw std::runtime_error("Could not write isolated test fixture file.");
    }

    std::string ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error("Could not read isolated test fixture file.");
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }

    nlohmann::json Resource(std::string id, std::string path, std::string content)
    {
        return nlohmann::json{
            {"id", std::move(id)},
            {"path", std::move(path)},
            {"kind", "file"},
            {"content", std::move(content)}};
    }

    std::string Manifest(std::vector<nlohmann::json> resources, bool pretty = false)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = std::move(resources);
        root["relationships"] = nlohmann::json::array();
        return root.dump(pretty ? 2 : -1);
    }

    struct ReviewInput final
    {
        DesiredManifestValidationResult Desired;
        ReconciliationPreview Preview;

        ReviewInput(DesiredManifestValidationResult&& desired, ReconciliationPreview&& preview)
            : Desired(std::move(desired)), Preview(std::move(preview)) {}
        ReviewInput(const ReviewInput&) = delete;
        ReviewInput& operator=(const ReviewInput&) = delete;
        ReviewInput(ReviewInput&&) noexcept = default;
        ReviewInput& operator=(ReviewInput&&) noexcept = default;
    };

    ReviewInput BuildReview(const std::filesystem::path& root, std::string_view manifest)
    {
        DesiredManifestValidationResult desired = DesiredManifestValidator{}.ValidateBytes(manifest);
        Require(desired.Status() == Application::Manifest::DesiredManifestValidationStatus::Ready,
            "The test desired manifest did not validate.");
        auto snapshot = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(root);
        Require(snapshot.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
            "The isolated test workspace scan was not complete.");
        auto preview = ReconciliationPreviewBuilder{}.Build(desired, snapshot);
        Require(preview.Status() == Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "The isolated test C2 preview was not ready.");
        return ReviewInput(std::move(desired), std::move(preview));
    }

    enum class BoundaryMutationKind
    {
        ReplaceParentDirectories,
        RewriteTargetSameSize
    };

    struct BoundaryMutation final
    {
        BoundaryMutationKind Kind = BoundaryMutationKind::ReplaceParentDirectories;
        bool Attempted = false;
        bool Changed = false;
        bool Denied = false;
        std::string Detail;
    };

    struct SessionBoundaryProbe final
    {
        bool WriterDeniedWhilePinned = false;
        bool ParentRenameDeniedWhilePinned = false;
        bool WriterOpenedAfterPublicResult = false;
        bool ParentRenameSucceededAfterPublicResult = false;
        bool WriterOpenedAfterFailure = false;
        bool ParentRenameSucceededAfterFailure = false;
    };

    void MutateFixtureAfterFreshScan(
        const std::filesystem::path& workspaceRoot,
        void* opaque);

    bool CanOpenForWriteWithoutChangingBytes(const std::filesystem::path& file)
    {
        HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return false;
        CloseHandle(handle);
        return true;
    }

    bool CanRenameParentAndRestore(
        const std::filesystem::path& workspaceRoot,
        std::string_view parkedName)
    {
        const auto parent = workspaceRoot / "src";
        const auto parked = workspaceRoot / std::string(parkedName);
        std::error_code error;
        std::filesystem::rename(parent, parked, error);
        if (error) return false;
        std::error_code restoreError;
        std::filesystem::rename(parked, parent, restoreError);
        return !restoreError;
    }

    void ProbeWhileSessionPinned(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& probe = *static_cast<SessionBoundaryProbe*>(opaque);
        probe.WriterDeniedWhilePinned = !CanOpenForWriteWithoutChangingBytes(
            workspaceRoot / "src" / "nested" / "second.bin");
        probe.ParentRenameDeniedWhilePinned = !CanRenameParentAndRestore(
            workspaceRoot, "src-session-parked-while-pinned");
    }

    void ProbeAfterPublicResult(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& probe = *static_cast<SessionBoundaryProbe*>(opaque);
        probe.WriterOpenedAfterPublicResult = CanOpenForWriteWithoutChangingBytes(
            workspaceRoot / "src" / "nested" / "second.bin");
        probe.ParentRenameSucceededAfterPublicResult = CanRenameParentAndRestore(
            workspaceRoot, "src-session-parked-after-result");
    }

    struct PostApprovalProbe final
    {
        std::string TargetRelativePath = "src/nested/second.bin";
        bool WriterDeniedWhilePinned = false;
        bool ParentRenameDeniedWhilePinned = false;
        bool AddUnrelatedFile = false;
    };

    void ProbePinnedTargetAfterApproval(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& probe = *static_cast<PostApprovalProbe*>(opaque);
        probe.WriterDeniedWhilePinned = !CanOpenForWriteWithoutChangingBytes(
            workspaceRoot / std::filesystem::path(probe.TargetRelativePath));
        probe.ParentRenameDeniedWhilePinned = !CanRenameParentAndRestore(
            workspaceRoot, "src-session-parked-during-approval");
        if (probe.AddUnrelatedFile)
            WriteBytes(workspaceRoot / "late-added.bin", "created during approval");
    }

    void ThrowWhileSessionPinned(
        const std::filesystem::path&,
        void*)
    {
        throw std::runtime_error("deterministic private session-boundary failure");
    }

    void ProbeAfterFailedSession(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& probe = *static_cast<SessionBoundaryProbe*>(opaque);
        probe.WriterOpenedAfterFailure = CanOpenForWriteWithoutChangingBytes(
            workspaceRoot / "src" / "nested" / "item.bin");
        probe.ParentRenameSucceededAfterFailure = CanRenameParentAndRestore(
            workspaceRoot, "src-session-parked-after-failure");
    }

    struct FailedSessionBoundaryContext final
    {
        BoundaryMutation Mutation;
        SessionBoundaryProbe Probe;
    };

    void MutateFixtureAfterFreshScanWithProbe(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& context = *static_cast<FailedSessionBoundaryContext*>(opaque);
        MutateFixtureAfterFreshScan(workspaceRoot, &context.Mutation);
    }

    void ProbeAfterFailedSessionWithContext(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& context = *static_cast<FailedSessionBoundaryContext*>(opaque);
        ProbeAfterFailedSession(workspaceRoot, &context.Probe);
    }

    void MutateFixtureAfterFreshScan(
        const std::filesystem::path& workspaceRoot,
        void* opaque)
    {
        auto& mutation = *static_cast<BoundaryMutation*>(opaque);
        mutation.Attempted = true;
        if (mutation.Kind == BoundaryMutationKind::RewriteTargetSameSize)
        {
            std::ofstream output(workspaceRoot / "src" / "nested" / "item.bin",
                std::ios::binary | std::ios::trunc);
            if (!output)
            {
                mutation.Denied = true;
                mutation.Detail = "Could not open isolated fixture target after scan.";
                return;
            }
            output.write("change", 6);
            output.close();
            mutation.Changed = static_cast<bool>(output);
            mutation.Denied = !mutation.Changed;
            if (!mutation.Changed)
                mutation.Detail = "Could not rewrite isolated fixture target after scan.";
            return;
        }

        const auto originalParent = workspaceRoot / "src";
        const auto parkedParent = workspaceRoot / "src-parent-before-test-mutation";
        std::error_code error;
        std::filesystem::rename(originalParent, parkedParent, error);
        if (error)
        {
            mutation.Denied = true;
            mutation.Detail = "Could not rename the isolated fixture parent: " + error.message();
            return;
        }
        std::filesystem::create_directories(workspaceRoot / "src" / "nested", error);
        if (error)
        {
            std::error_code restoreError;
            std::filesystem::rename(parkedParent, originalParent, restoreError);
            mutation.Denied = true;
            mutation.Detail = "Could not create replacement fixture parent: " + error.message();
            if (restoreError)
                mutation.Detail += "; restore failed: " + restoreError.message();
            return;
        }
        std::filesystem::rename(parkedParent / "nested" / "item.bin",
            workspaceRoot / "src" / "nested" / "item.bin", error);
        if (error)
        {
            std::error_code removeError;
            std::filesystem::remove_all(workspaceRoot / "src", removeError);
            std::error_code restoreError;
            std::filesystem::rename(parkedParent, originalParent, restoreError);
            mutation.Denied = true;
            mutation.Detail = "Could not move the same fixture leaf into the replacement parent: " +
                error.message();
            if (removeError || restoreError)
                mutation.Detail += "; fixture restoration failed";
            return;
        }
        mutation.Changed = true;
        std::error_code cleanupError;
        std::filesystem::remove_all(parkedParent, cleanupError);
    }

    const Infrastructure::Filesystem::PhysicalSnapshotEvidence* FindEvidence(
        const Infrastructure::Filesystem::PhysicalFilesystemSnapshot& snapshot,
        std::string_view path)
    {
        const auto found = std::find_if(snapshot.Evidence.begin(), snapshot.Evidence.end(),
            [&](const auto& evidence) { return evidence.RelativePath == path; });
        return found == snapshot.Evidence.end() ? nullptr : &*found;
    }

    void TestBinaryUpdateWithDeferredCreateAndExtra()
    {
        TempRoot root;
        const std::string before("old\0bytes", 9);
        const std::string after("new\0bytes", 9);
        const std::string nestedBefore = "old nested bytes";
        const std::string nestedAfter = "new nested bytes";
        WriteBytes(root.Path() / "src" / "Update.bin", before);
        WriteBytes(root.Path() / "src" / "deep" / "Second.bin", nestedBefore);
        WriteBytes(root.Path() / "extra.txt", "extra stays unmanaged");
        const auto manifest = Manifest({
            Resource("resource-update", "/src/Update.bin", after),
            Resource("resource-nested-update", "/src/deep/Second.bin", nestedAfter),
            Resource("resource-create", "/src/new.bin", "create is deferred")});
        auto review = BuildReview(root.Path(), manifest);
        std::size_t verifiedRecordTargets = 0;
        const Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks;
        const auto prepared = Infrastructure::Generation::Detail::
            LiveExistingFileReplacementTestAccess::ProbeSessionBoundaries(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), {}, hooks, nullptr, &verifiedRecordTargets);
        Require(prepared.Status() == LiveExistingFileReplacementStatus::Ready && prepared.Succeeded(),
            "The live update-only binding did not prepare a checked journal record.");
        Require(prepared.RequestedLimits() &&
                prepared.Metrics().PhysicalScanAttempted &&
                prepared.Metrics().PhysicalScanMetricsAvailable &&
                prepared.Metrics().RebuiltPreviewAttempted &&
                prepared.Metrics().RebuiltPreviewMetricsAvailable &&
                prepared.Metrics().CandidateClassificationAttempted &&
                prepared.Metrics().CandidateClassificationComplete &&
                prepared.Metrics().CandidateEntriesExamined ==
                    prepared.Metrics().RebuiltPreview.EntriesProduced &&
                prepared.Metrics().CandidateEntriesExamined ==
                    prepared.Metrics().ReviewedUpdateCandidates +
                    prepared.Metrics().DeferredCreateCandidates +
                    prepared.Metrics().InformationalUnmanagedExtras +
                    prepared.Metrics().CandidateUnchangedEntriesObserved &&
                prepared.Metrics().CandidateConflictsObserved == 0 &&
                prepared.Metrics().TargetVerificationMetricsAvailable,
            "D2A metrics availability should follow the actual scan, preview, classification, and target-read boundaries.");
        Require(verifiedRecordTargets == 2,
            "Final session verification must validate every D1-ordered target against its pinned native identity.");
        Require(prepared.Metrics().DeferredCreateCandidates == 1 &&
                prepared.Metrics().InformationalUnmanagedExtras == 1 &&
                prepared.Metrics().CandidateUnchangedEntriesObserved > 0,
            "Create and unmanaged-extra scope was not reported separately.");
        Require(prepared.Metrics().TargetFilesVerified == 2 &&
                prepared.Metrics().TargetBytesCompared == before.size() + nestedBefore.size(),
            "Nested and shared-parent targets were not verified from native read-only handles.");
        Require(ReadBytes(root.Path() / "src" / "Update.bin") == before &&
                ReadBytes(root.Path() / "src" / "deep" / "Second.bin") == nestedBefore &&
                ReadBytes(root.Path() / "extra.txt") == "extra stays unmanaged" &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
            "D2B modified or created a workspace file.");

        const auto& record = *prepared.Prepared()->Record();
        const auto binaryEntry = std::find_if(record.Entries().begin(), record.Entries().end(),
            [](const auto& entry) { return entry.RelativePath() == "src/Update.bin"; });
        const auto nestedEntry = std::find_if(record.Entries().begin(), record.Entries().end(),
            [](const auto& entry) { return entry.RelativePath() == "src/deep/Second.bin"; });
        Require(record.Entries().size() == 2 && binaryEntry != record.Entries().end() &&
                binaryEntry->OriginalBytes() == before && binaryEntry->ProposedBytes() == after &&
                nestedEntry != record.Entries().end() &&
                nestedEntry->OriginalBytes() == nestedBefore && nestedEntry->ProposedBytes() == nestedAfter,
            "The v1 record does not preserve exact binary and nested snapshots.");
        Require(record.Entries()[0].RelativePath() == "src/deep/Second.bin" &&
                record.Entries()[1].RelativePath() == "src/Update.bin" &&
                review.Desired.Desired()->Resources()[0].Path == "/src/Update.bin",
            "The v1 record should use D1's canonical path order rather than manifest input order.");
        const auto& provenance = *prepared.Prepared()->Provenance();
        Require(provenance.Targets().size() == 2 &&
                provenance.JournalWorkspaceIdentityCandidate() == record.WorkspaceIdentity() &&
                provenance.C2RootPhysicalId() == review.Preview.RootIdentity().PhysicalId &&
                provenance.RawManifestHash() == *review.Preview.RawManifestHash() &&
                provenance.C2SemanticFingerprint() == *review.Preview.SemanticFingerprint(),
            "D1/D2A provenance was not retained separately from the v1 record.");
        const auto encoded = Infrastructure::Generation::RecoveryJournalCodec::Encode(record);
        Require(encoded.Succeeded(), "The prepared D2B v1 record did not encode.");
        const auto decoded = Infrastructure::Generation::RecoveryJournalCodec::Decode(encoded.Bytes);
        const auto decodedBinary = decoded.Succeeded()
            ? std::find_if(decoded.Record->Entries().begin(), decoded.Record->Entries().end(),
                [](const auto& entry) { return entry.RelativePath() == "src/Update.bin"; })
            : std::vector<Infrastructure::Generation::RecoveryJournalEntry>::const_iterator{};
        Require(decoded.Succeeded() && decodedBinary != decoded.Record->Entries().end() &&
                decodedBinary->OriginalBytes() == before && decodedBinary->ProposedBytes() == after,
            "The prepared D2B snapshots did not survive v1 codec round-trip.");
    }

    void TestPublicConversionRejectsInvalidReadySession()
    {
        Require(Infrastructure::Generation::Detail::LiveExistingFileReplacementTestAccess::
                    PublicConversionRejectsInvalidReadySession(),
            "Public conversion must not expose Ready when a private session fails its success predicate.");
    }

    void TestNoUpdateAndCreateOnlyAreNotRequired()
    {
        TempRoot root;
        const std::string bytes = "already current";
        const std::string nestedBytes = "nested remains current";
        WriteBytes(root.Path() / "src" / "same.txt", bytes);
        WriteBytes(root.Path() / "src" / "nested" / "same-too.txt", nestedBytes);
        auto review = BuildReview(root.Path(), Manifest({
            Resource("resource-same", "/src/same.txt", bytes),
            Resource("resource-same-nested", "/src/nested/same-too.txt", nestedBytes)}));
        auto result = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            review.Desired, review.Preview, root.Path());
        Require(result.Status() == LiveExistingFileReplacementStatus::NotRequired &&
                result.Succeeded() && !result.Prepared() &&
                result.RequestedLimits() && result.Metrics().PhysicalScanMetricsAvailable &&
                result.Metrics().RebuiltPreviewMetricsAvailable &&
                result.Metrics().CandidateClassificationComplete &&
                result.Metrics().CandidateUnchangedEntriesObserved > 0 &&
                result.Metrics().CandidateConflictsObserved == 0 &&
                result.Metrics().TargetVerificationMetricsAvailable &&
                result.Metrics().TargetFilesVerified == 0 &&
                ReadBytes(root.Path() / "src" / "same.txt") == bytes &&
                ReadBytes(root.Path() / "src" / "nested" / "same-too.txt") == nestedBytes,
            "An unchanged workspace should produce successful NotRequired without a journal.");

        auto createOnly = BuildReview(root.Path(), Manifest({
            Resource("resource-create", "/src/new.txt", "future file")}));
        auto createResult = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            createOnly.Desired, createOnly.Preview, root.Path());
        Require(createResult.Status() == LiveExistingFileReplacementStatus::NotRequired &&
                createResult.Succeeded() && createResult.Metrics().DeferredCreateCandidates == 1 &&
                !std::filesystem::exists(root.Path() / "src" / "new.txt"),
            "A create-only plan should be deferred without creating a file or journal.");
    }

    void TestChangedContentRootAndRawManifestFailClosed()
    {
        TempRoot firstRoot;
        TempRoot secondRoot;
        WriteBytes(firstRoot.Path() / "src" / "same-size.txt", "before");
        WriteBytes(secondRoot.Path() / "src" / "same-size.txt", "before");
        const auto manifest = Manifest({Resource("resource", "/src/same-size.txt", "after!")});
        auto review = BuildReview(firstRoot.Path(), manifest);

        auto wrongRoot = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            review.Desired, review.Preview, secondRoot.Path());
        Require(wrongRoot.Status() == LiveExistingFileReplacementStatus::Changed &&
                wrongRoot.Reason() == Infrastructure::Generation::LiveExistingFileReplacementReason::RootIdentityChanged &&
                wrongRoot.Metrics().PhysicalScan.EntriesVisited == 0,
            "A different root must be rejected before scanning its contents.");

        WriteBytes(firstRoot.Path() / "src" / "same-size.txt", "change");
        auto changed = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            review.Desired, review.Preview, firstRoot.Path());
        Require(changed.Status() == LiveExistingFileReplacementStatus::Changed &&
                changed.Reason() == Infrastructure::Generation::LiveExistingFileReplacementReason::SemanticPreviewChanged &&
                changed.Metrics().TargetFilesVerified == 0,
            "Same-size changed contents must invalidate the reviewed semantic identity.");
        Require(ReadBytes(firstRoot.Path() / "src" / "same-size.txt") == "change",
            "A stale review attempt modified its target.");

        TempRoot scopeRoot;
        WriteBytes(scopeRoot.Path() / "src" / "item.txt", "current");
        auto scopeReview = BuildReview(scopeRoot.Path(), Manifest({
            Resource("scope-item", "/src/item.txt", "desired! ")}));
        WriteBytes(scopeRoot.Path() / "added-after-review.txt", "new scope entry");
        auto scopeChanged = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            scopeReview.Desired, scopeReview.Preview, scopeRoot.Path());
        Require(scopeChanged.Status() == LiveExistingFileReplacementStatus::Changed &&
                scopeChanged.Reason() == Infrastructure::Generation::LiveExistingFileReplacementReason::SemanticPreviewChanged &&
                scopeChanged.Metrics().PhysicalScanMetricsAvailable &&
                scopeChanged.Metrics().RebuiltPreviewMetricsAvailable &&
                !scopeChanged.Metrics().CandidateClassificationAttempted &&
                !scopeChanged.Metrics().TargetVerificationMetricsAvailable &&
                scopeChanged.Metrics().TargetFilesVerified == 0,
            "An added physical path must invalidate the reviewed full-scope fingerprint.");

        const auto pretty = Manifest({Resource("resource", "/src/same-size.txt", "after!")}, true);
        auto differentlyEncoded = DesiredManifestValidator{}.ValidateBytes(pretty);
        Require(differentlyEncoded.Status() ==
                Application::Manifest::DesiredManifestValidationStatus::Ready,
            "The reformatted equivalent manifest did not validate.");
        auto rawMismatch = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            differentlyEncoded, review.Preview, firstRoot.Path());
        Require(rawMismatch.Status() == LiveExistingFileReplacementStatus::Changed &&
                rawMismatch.Reason() == Infrastructure::Generation::LiveExistingFileReplacementReason::RawManifestProvenanceChanged &&
                rawMismatch.Metrics().PhysicalScan.EntriesVisited == 0,
            "Different raw manifest provenance must fail before a live scan.");
    }

    void TestLimitsAndMoveInvalidation()
    {
        TempRoot root;
        WriteBytes(root.Path() / "item.bin", "old-bytes");
        auto review = BuildReview(root.Path(), Manifest({Resource("resource", "/item.bin", "new-bytes")}));
        LiveExistingFileReplacementLimits limits;
        limits.MaxRetainedDirectoryHandles = 0;
        auto preflightRejected = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            review.Desired, review.Preview, root.Path(), limits);
        Require(preflightRejected.Status() == LiveExistingFileReplacementStatus::Blocked &&
                preflightRejected.RequestedLimits() &&
                preflightRejected.RequestedLimits()->MaxRetainedDirectoryHandles == 0 &&
                !preflightRejected.Metrics().PhysicalScanAttempted &&
                !preflightRejected.Metrics().PhysicalScanMetricsAvailable &&
                !preflightRejected.Metrics().RebuiltPreviewAttempted &&
                !preflightRejected.Metrics().CandidateClassificationAttempted &&
                !preflightRejected.Metrics().TargetVerificationMetricsAvailable,
            "D2A must retain submitted limits and leave unattempted stage metrics unavailable on early rejection.");

        limits = {};
        limits.Preparation.Journal.MaxSnapshotBytes = 1;
        limits.MaxDiagnostics = 0;
        auto capped = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            review.Desired, review.Preview, root.Path(), limits);
        Require(capped.Status() == LiveExistingFileReplacementStatus::Blocked &&
                capped.Metrics().TargetBytesRead == 0 && capped.Diagnostics().empty() &&
                capped.Metrics().DiagnosticsOmitted == 1 &&
                ReadBytes(root.Path() / "item.bin") == "old-bytes",
            "Combined journal snapshot limits and zero diagnostic capacity must fail closed before reads.");

        LiveExistingFileReplacementLimits encodedLimits;
        encodedLimits.Preparation.Journal.MaxEncodedBytes = 1;
        auto encodedCapped = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            review.Desired, review.Preview, root.Path(), encodedLimits);
        Require(encodedCapped.Status() == LiveExistingFileReplacementStatus::Blocked &&
                encodedCapped.Metrics().TargetBytesRead == 0 &&
                ReadBytes(root.Path() / "item.bin") == "old-bytes",
            "The exact v1 encoded-size cap must reject before the extra native target read.");

        auto freshReview = BuildReview(root.Path(), Manifest({Resource("resource", "/item.bin", "new-bytes")}));
        auto result = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            freshReview.Desired, freshReview.Preview, root.Path());
        Require(result.Succeeded(), "Expected a fresh prepared D2B result for move tests.");
        auto moved = std::move(result);
        Require(moved.Succeeded() && !result.Succeeded() &&
                result.Status() == LiveExistingFileReplacementStatus::Blocked && !result.Prepared(),
            "Moving a result must invalidate its source readiness and evidence.");
        moved = std::move(moved);
        Require(moved.Succeeded(), "Self move assignment must preserve the live result.");
        auto destinationReview = BuildReview(root.Path(), Manifest({Resource("resource", "/item.bin", "new-bytes")}));
        auto destination = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            destinationReview.Desired, destinationReview.Preview, root.Path());
        destination = std::move(moved);
        Require(destination.Succeeded() && !moved.Succeeded(),
            "Move assignment must transfer and invalidate prepared evidence.");

        auto movedDesiredReview = BuildReview(root.Path(), Manifest({
            Resource("resource", "/item.bin", "new-bytes")}));
        DesiredManifestValidationResult movedDesired(std::move(movedDesiredReview.Desired));
        Require(movedDesired.Status() == Application::Manifest::DesiredManifestValidationStatus::Ready,
            "Move construction should preserve validated desired evidence at the destination.");
        auto sourceDesired = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            movedDesiredReview.Desired, movedDesiredReview.Preview, root.Path());
        Require(sourceDesired.Status() == LiveExistingFileReplacementStatus::Blocked &&
                !sourceDesired.Succeeded(),
            "A moved-from validated desired result must not bind live targets.");
        auto movedPreviewReview = BuildReview(root.Path(), Manifest({
            Resource("resource", "/item.bin", "new-bytes")}));
        ReconciliationPreview movedPreview(std::move(movedPreviewReview.Preview));
        Require(movedPreview.IsValid() &&
                movedPreview.Status() == Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "Move construction should preserve reviewed C2 evidence at the destination.");
        auto sourcePreview = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            movedPreviewReview.Desired, movedPreviewReview.Preview, root.Path());
        Require(sourcePreview.Status() == LiveExistingFileReplacementStatus::Blocked &&
                !sourcePreview.Succeeded(),
            "A moved-from reviewed C2 result must not bind live targets.");
    }

    void TestHardlinkAndProtectedPathsAreNotTargets()
    {
        TempRoot root;
        const auto source = root.Path() / "source.bin";
        WriteBytes(source, "original");
        auto review = BuildReview(root.Path(), Manifest({Resource("resource", "/source.bin", "proposed")}));
        std::error_code linkError;
        std::filesystem::create_hard_link(source, root.Path() / "alias.bin", linkError);
        if (linkError)
        {
            std::cout << "SKIP hard-link alias fixture: " << linkError.message() << '\n';
        }
        else
        {
            auto result = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
                review.Desired, review.Preview, root.Path());
            Require(result.Status() == LiveExistingFileReplacementStatus::Blocked ||
                    result.Status() == LiveExistingFileReplacementStatus::Incomplete,
                "A hard-link alias must prevent a complete live update binding.");
            Require(ReadBytes(source) == "original" && ReadBytes(root.Path() / "alias.bin") == "original",
                "Hard-link refusal modified a fixture target.");
        }

        TempRoot reparseRoot;
        const auto realFile = reparseRoot.Path() / "src" / "real.txt";
        const auto aliasFile = reparseRoot.Path() / "src" / "alias.txt";
        WriteBytes(realFile, "target remains unchanged");
        auto reparseReview = BuildReview(reparseRoot.Path(), Manifest({
            Resource("link-resource", "/src/alias.txt", "link would be a file")}));
        std::error_code symlinkError;
        std::filesystem::create_symlink(realFile, aliasFile, symlinkError);
        if (symlinkError)
        {
            std::cout << "SKIP reparse alias fixture: " << symlinkError.message() << '\n';
        }
        else
        {
            auto reparseResult = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
                reparseReview.Desired, reparseReview.Preview, reparseRoot.Path());
            Require(reparseResult.Status() == LiveExistingFileReplacementStatus::Blocked ||
                    reparseResult.Status() == LiveExistingFileReplacementStatus::Changed,
                "A final symlink/reparse alias must not bind as an existing regular-file update.");
            Require(ReadBytes(realFile) == "target remains unchanged" &&
                    std::filesystem::is_symlink(aliasFile),
                "Reparse refusal modified the link or its target.");
        }

        TempRoot protectedRoot;
        const auto journal = protectedRoot.Path() / ".bootstrapforge" / "journals" / "primary.bfjournal";
        WriteBytes(protectedRoot.Path() / "ordinary.txt", "ordinary");
        auto ordinaryReview = BuildReview(protectedRoot.Path(),
            Manifest({Resource("ordinary", "/ordinary.txt", "ordinary")}));
        WriteBytes(journal, "private recovery snapshot bytes");
        auto protectedManifest = DesiredManifestValidator{}.ValidateBytes(
            Manifest({Resource("private", "/.bootstrapforge/journals/primary.bfjournal", "replacement")}));
        Require(protectedManifest.Status() != Application::Manifest::DesiredManifestValidationStatus::Ready,
            "A protected recovery artifact unexpectedly validated as desired source content.");
        auto blocked = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            protectedManifest, ordinaryReview.Preview, protectedRoot.Path());
        Require(blocked.Status() == LiveExistingFileReplacementStatus::Blocked &&
                blocked.Metrics().PhysicalScan.EntriesVisited == 0,
            "Invalid protected desired content must block before filesystem reads.");
        Require(ReadBytes(journal) == "private recovery snapshot bytes",
            "A protected recovery artifact was modified.");

        const auto protectedRootPath = protectedRoot.Path() / ".bootstrapforge" / "journals";
        const auto protectedRootJournal = protectedRootPath / "primary.bfjournal";
        WriteBytes(protectedRootJournal, "must not be scanned as a workspace root");
        auto protectedRootResult = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            ordinaryReview.Desired, ordinaryReview.Preview, protectedRootPath);
        Require(protectedRootResult.Status() == LiveExistingFileReplacementStatus::Blocked &&
                protectedRootResult.Reason() ==
                    Infrastructure::Generation::LiveExistingFileReplacementReason::UnsafeWorkspaceRoot &&
                protectedRootResult.Metrics().PhysicalScan.EntriesVisited == 0 &&
                ReadBytes(protectedRootJournal) == "must not be scanned as a workspace root",
            "A protected lexical workspace root must be refused before native opening or scanning.");
    }

    void TestParentIdentityAndTargetBytesAfterScan()
    {
        {
            TempRoot root;
            const std::string original = "before";
            WriteBytes(root.Path() / "src" / "nested" / "item.bin", original);
            const auto initial = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(root.Path());
            Require(initial.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
                "The parent replacement fixture must have a complete initial scan.");
            const auto* initialParent = FindEvidence(initial, "src");
            const auto* initialNestedParent = FindEvidence(initial, "src/nested");
            const auto* initialLeaf = FindEvidence(initial, "src/nested/item.bin");
            Require(initialParent && initialNestedParent && initialLeaf,
                "The initial scan must retain directory and leaf identities for the fixture.");
            const std::string parentId = initialParent->PhysicalId;
            const std::string nestedParentId = initialNestedParent->PhysicalId;
            const std::string leafId = initialLeaf->PhysicalId;
            auto review = BuildReview(root.Path(), Manifest({
                Resource("resource", "/src/nested/item.bin", "after!")}));

            BoundaryMutation mutation;
            mutation.Kind = BoundaryMutationKind::ReplaceParentDirectories;
            const Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks{
                MutateFixtureAfterFreshScan};
            auto result = Infrastructure::Generation::Detail::LiveExistingFileReplacementTestAccess::
                PrepareAfterScanMutation(LiveExistingFileReplacementPreparer{},
                    review.Desired, review.Preview, root.Path(), {}, hooks, &mutation);
            Require(mutation.Attempted,
                "The private test seam must run after the real complete scan.");
            if (!mutation.Changed)
            {
                Require(mutation.Denied || !result.Succeeded(),
                    "A denied parent mutation must be reported, or D2B must still fail closed.");
                Require(ReadBytes(root.Path() / "src" / "nested" / "item.bin") == original,
                    "A denied parent mutation must restore the isolated fixture.");
                std::cout << "SKIP parent replacement fixture: " << mutation.Detail << '\n';
            }
            else
            {
                Require(result.Status() == LiveExistingFileReplacementStatus::Changed &&
                        result.Reason() ==
                            Infrastructure::Generation::LiveExistingFileReplacementReason::TargetChangedSinceScan &&
                        result.Metrics().TargetBytesRead == 0 && !result.Prepared(),
                    "Replacing a parent while retaining the leaf must fail before native leaf reads.");
                const auto after = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(root.Path());
                Require(after.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
                    "The mutated parent fixture must remain completely scannable.");
                const auto* afterParent = FindEvidence(after, "src");
                const auto* afterNestedParent = FindEvidence(after, "src/nested");
                const auto* afterLeaf = FindEvidence(after, "src/nested/item.bin");
                Require(afterParent && afterNestedParent && afterLeaf &&
                        afterParent->PhysicalId != parentId &&
                        afterNestedParent->PhysicalId != nestedParentId &&
                        afterLeaf->PhysicalId == leafId &&
                        ReadBytes(root.Path() / "src" / "nested" / "item.bin") == original,
                    "The fixture must prove that parent IDs changed while the same leaf ID/bytes remained.");
            }
        }

        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "nested" / "item.bin", "before");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("resource", "/src/nested/item.bin", "after!")}));
            BoundaryMutation mutation;
            mutation.Kind = BoundaryMutationKind::RewriteTargetSameSize;
            const Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks{
                MutateFixtureAfterFreshScan};
            auto result = Infrastructure::Generation::Detail::LiveExistingFileReplacementTestAccess::
                PrepareAfterScanMutation(LiveExistingFileReplacementPreparer{},
                    review.Desired, review.Preview, root.Path(), {}, hooks, &mutation);
            Require(mutation.Attempted && mutation.Changed &&
                    result.Status() == LiveExistingFileReplacementStatus::Changed &&
                    result.Reason() ==
                        Infrastructure::Generation::LiveExistingFileReplacementReason::TargetChangedSinceScan &&
                    !result.Prepared() &&
                    ReadBytes(root.Path() / "src" / "nested" / "item.bin") == "change",
                "A same-size leaf rewrite after scanning must be detected by the native read.");
        }
    }

    void TestSessionPinAndReleaseBoundaries()
    {
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "first.bin", "first-before");
            WriteBytes(root.Path() / "src" / "nested" / "second.bin", "second-before");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("first", "/src/first.bin", "first-after!"),
                Resource("second", "/src/nested/second.bin", "second-after!")}));
            SessionBoundaryProbe probe;
            Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.WhileReadySessionPinned = ProbeWhileSessionPinned;
            hooks.AfterPublicResult = ProbeAfterPublicResult;
            const auto result = Infrastructure::Generation::Detail::
                LiveExistingFileReplacementTestAccess::ProbeSessionBoundaries(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), {}, hooks, &probe);
            Require(result.Status() == LiveExistingFileReplacementStatus::Ready && result.Succeeded() &&
                    result.Prepared() && result.Prepared()->Record()->Entries().size() == 2 &&
                    result.Metrics().TargetBytesRead == std::string_view("first-before").size() +
                        std::string_view("second-before").size(),
                "A verified multi-target live session should produce the same public D2B result.");
            Require(probe.WriterDeniedWhilePinned && probe.ParentRenameDeniedWhilePinned,
                "The session must keep target and nested-parent handles pinned at its internal phase boundary.");
            Require(probe.WriterOpenedAfterPublicResult && probe.ParentRenameSucceededAfterPublicResult,
                "The public result conversion must release native target and parent handles.");
            Require(ReadBytes(root.Path() / "src" / "first.bin") == "first-before" &&
                    ReadBytes(root.Path() / "src" / "nested" / "second.bin") == "second-before",
                "Session boundary probes must not write target bytes.");

            bool callbackThrew = false;
            Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks throwingHooks;
            throwingHooks.WhileReadySessionPinned = ThrowWhileSessionPinned;
            try
            {
                auto ignored = Infrastructure::Generation::Detail::
                    LiveExistingFileReplacementTestAccess::ProbeSessionBoundaries(
                        LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                        root.Path(), {}, throwingHooks, nullptr);
                static_cast<void>(ignored);
            }
            catch (const std::runtime_error&)
            {
                callbackThrew = true;
            }
            Require(callbackThrew && CanOpenForWriteWithoutChangingBytes(
                        root.Path() / "src" / "nested" / "second.bin") &&
                    CanRenameParentAndRestore(root.Path(), "src-session-parked-after-exception"),
                "Exception unwinding from a pinned session must release every native handle.");
        }

        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "nested" / "item.bin", "before");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("second", "/src/nested/item.bin", "after! ")}));
            FailedSessionBoundaryContext context;
            context.Mutation.Kind = BoundaryMutationKind::RewriteTargetSameSize;
            Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterFreshScanBeforeNativeTargets = MutateFixtureAfterFreshScanWithProbe;
            hooks.AfterFailedSessionReturned = ProbeAfterFailedSessionWithContext;
            const auto result = Infrastructure::Generation::Detail::
                LiveExistingFileReplacementTestAccess::ProbeSessionBoundaries(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), {}, hooks, &context);
            Require(context.Mutation.Attempted && context.Mutation.Changed &&
                    result.Status() == LiveExistingFileReplacementStatus::Changed &&
                    !result.Prepared(),
                "A failed live binding must return without prepared authority-like data.");
            Require(context.Probe.WriterOpenedAfterFailure &&
                    context.Probe.ParentRenameSucceededAfterFailure &&
                    ReadBytes(root.Path() / "src" / "nested" / "item.bin") == "change",
                "A failed session must release every native handle without reverting fixture changes.");
        }
    }

    void TestPostApprovalRescanWhileSessionPinned()
    {
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "nested" / "second.bin", "original-data");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("second", "/src/nested/second.bin", "desired-bytes")}));
            PostApprovalProbe probe;
            Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterApprovalBeforeRescan = ProbePinnedTargetAfterApproval;
            const auto checked = Infrastructure::Generation::Detail::
                LiveExistingFileReplacementTestAccess::VerifyPostApprovalScope(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), {}, hooks, &probe);
            Require(checked.Status == LiveExistingFileReplacementStatus::Ready &&
                    checked.Succeeded() && probe.WriterDeniedWhilePinned &&
                    checked.TargetBytesRead == std::string_view("original-data").size() &&
                    checked.TargetBytesCompared == checked.TargetBytesRead &&
                    ReadBytes(root.Path() / "src" / "nested" / "second.bin") == "original-data",
                "The second bounded scan must work with pinned targets and reread exact preimages without writes.");
        }

        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "nested" / "second.bin", "original-data");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("second", "/src/nested/second.bin", "desired-bytes")}));
            PostApprovalProbe probe;
            probe.AddUnrelatedFile = true;
            Infrastructure::Generation::Detail::LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterApprovalBeforeRescan = ProbePinnedTargetAfterApproval;
            const auto checked = Infrastructure::Generation::Detail::
                LiveExistingFileReplacementTestAccess::VerifyPostApprovalScope(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), {}, hooks, &probe);
            Require(checked.Status == LiveExistingFileReplacementStatus::Changed &&
                    checked.Reason == Infrastructure::Generation::LiveExistingFileReplacementReason::SemanticPreviewChanged &&
                    std::filesystem::exists(root.Path() / "late-added.bin") &&
                    ReadBytes(root.Path() / "src" / "nested" / "second.bin") == "original-data",
                "An unrelated file added during approval must change the second full-scope comparison without touching targets.");
        }
    }

    struct JournalPinProbe final
    {
        bool WriteDenied = false;
        bool DeleteDenied = false;
    };


    void ProbeJournalPinned(const std::filesystem::path& journalPath, void* opaque)
    {
        auto& probe = *static_cast<JournalPinProbe*>(opaque);
        probe.WriteDenied = !CanOpenForWriteWithoutChangingBytes(journalPath);
        probe.DeleteDenied = !DeleteFileW(journalPath.c_str());
    }

    void ThrowWhileJournalPinned(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("test observer failed after verified journal publication");
    }

    void ThrowAfterJournalRename(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("test exception after journal rename");
    }

    void ThrowAfterJournalVerification(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("test exception after exact journal verification");
    }

    struct InitialScanMutation final
    {
        std::filesystem::path Target;
        std::string Replacement;
    };

    void MutateTargetAfterInitialScan(const std::filesystem::path&, void* opaque)
    {
        auto& mutation = *static_cast<InitialScanMutation*>(opaque);
        WriteBytes(mutation.Target, mutation.Replacement);
    }

    void TestSessionBoundJournalPublication()
    {
        using namespace Infrastructure::Generation::Detail;
        using PublicationStatus = SessionBoundJournalPublicationStatus;
        TempRoot root;
        const std::string beforeBinary("old\0bytes", 9);
        const std::string afterBinary("new\0payload", 11);
        WriteBytes(root.Path() / "src" / "a.txt", "alpha-old");
        WriteBytes(root.Path() / "src" / "nested" / "b.bin", beforeBinary);
        WriteBytes(root.Path() / "src" / "unmanaged.txt", "unmanaged bytes");
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("nested", "/src/nested/b.bin", afterBinary),
            Resource("alpha", "/src/a.txt", "alpha-new"),
            Resource("deferred", "/src/new.txt", "future file")}));

        std::vector<std::string> approvalOrder;
        const Infrastructure::Generation::JournaledReconciliationApprovalView* sharedRequest = nullptr;
        bool reviewWasExact = true;
        bool journalAbsentDuringApprovals = true;
        const auto journalPath = root.Path() / ".bootstrapforge" / "journals" / "batch.bfjournal";
        const auto& expectedScanLimits = review.Preview.AppliedScanLimits();
        const auto& expectedPreviewLimits = review.Preview.AppliedPreviewLimits();
        const auto sameScanLimits = [](const auto& left, const auto& right)
        {
            return left.MaxEntries == right.MaxEntries && left.MaxDepth == right.MaxDepth &&
                left.MaxPathBytes == right.MaxPathBytes && left.MaxFileBytes == right.MaxFileBytes &&
                left.MaxAggregateBytes == right.MaxAggregateBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        };
        const auto samePreviewLimits = [](const auto& left, const auto& right)
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxExcludedEntries == right.MaxExcludedEntries &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxTotalPathBytes == right.MaxTotalPathBytes &&
                left.MaxRetainedTextBytes == right.MaxRetainedTextBytes &&
                left.MaxFingerprintBytes == right.MaxFingerprintBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        };
        const SessionBoundBatchApproval approveBatch = [&](const auto& request)
        {
            sharedRequest = &request;
            approvalOrder.push_back("batch");
            journalAbsentDuringApprovals = journalAbsentDuringApprovals &&
                !std::filesystem::exists(journalPath) &&
                ReadBytes(root.Path() / "src" / "a.txt") == "alpha-old" &&
                ReadBytes(root.Path() / "src" / "nested" / "b.bin") == beforeBinary;
            reviewWasExact = reviewWasExact && request.ExistingRegularFileUpdatesOnly &&
                request.OperationKind == Infrastructure::Generation::ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes &&
                request.Targets.size() == 2 && !request.WorkspaceIdentity.empty() &&
                request.RawManifestHash == review.Preview.RawManifestHash()->ToHex() &&
                request.C2SemanticFingerprint == review.Preview.SemanticFingerprint()->ToHex() &&
                request.C2FingerprintVersion == review.Preview.FingerprintVersion() &&
                request.ScanPolicyVersion == review.Preview.ScanPolicyVersion() &&
                sameScanLimits(request.ScanLimits, expectedScanLimits) &&
                samePreviewLimits(request.PreviewLimits, expectedPreviewLimits) &&
                request.AppliedOperationLimits.MaxAggregateOperationTargetBytes ==
                    512u * 1024u * 1024u &&
                request.AppliedOperationLimits.MaxAggregateOperationScanBytes ==
                    512u * 1024u * 1024u &&
                request.AppliedOperationLimits.MaxAggregateOperationJournalBytes ==
                    512u * 1024u * 1024u &&
                request.AppliedOperationLimits.MaxConcurrentNativeHandles == 131'072 &&
                request.DeferredCreateCandidates == 1 &&
                request.InformationalUnmanagedExtras == 1 &&
                !request.CanonicalWorkspacePath.empty() && !request.RootPhysicalId.empty() &&
                !request.RawManifestHash.empty() && !request.C2SemanticFingerprint.empty() &&
                !request.D1BatchIdentity.empty() &&
                request.JournalFileName == "batch.bfjournal" &&
                !request.JournalDirectoryPhysicalId.empty() &&
                !request.PayloadIntegrityBlake3.empty() &&
                !request.EncodedJournalBlake3.empty() &&
                request.Targets[0].RelativePath == "src/a.txt" &&
                request.Targets[1].RelativePath == "src/nested/b.bin" &&
                request.Targets[1].OriginalSnapshot == beforeBinary &&
                request.Targets[1].ProposedSnapshot == afterBinary &&
                !request.Targets[0].ParentPaths.empty() &&
                request.Targets[0].ParentPaths.front().empty() &&
                request.Targets[0].ParentPhysicalIds.front() == request.RootPhysicalId &&
                request.Targets[1].ParentPaths.size() == 3 &&
                request.Targets[1].ParentPaths[0].empty() &&
                request.Targets[1].ParentPaths[1] == "src" &&
                request.Targets[1].ParentPaths[2] == "src/nested" &&
                request.Targets[1].ParentPhysicalIds.size() == 3 &&
                request.Targets[1].ParentPhysicalIds.front() == request.RootPhysicalId;
            return true;
        };
        const SessionBoundFileApproval approveFile = [&](const auto& request, const auto& target)
        {
            approvalOrder.push_back("file:" + std::string(target.RelativePath));
            journalAbsentDuringApprovals = journalAbsentDuringApprovals &&
                !std::filesystem::exists(journalPath);
            const auto bytesHash = [](std::string_view bytes)
            {
                const auto chars = std::span<const char>(bytes.data(), bytes.size());
                return Infrastructure::Cryptography::Hashing::Blake3Hasher{}
                    .Compute(std::as_bytes(chars)).ToHex();
            };
            reviewWasExact = reviewWasExact && &request == sharedRequest &&
                request.Targets.size() == 2 &&
                &target == &request.Targets[approvalOrder.size() - 2] &&
                target.OriginalBytes == target.OriginalSnapshot.size() &&
                target.ProposedBytes == target.ProposedSnapshot.size() &&
                bytesHash(target.OriginalSnapshot) == target.OriginalBlake3 &&
                bytesHash(target.ProposedSnapshot) == target.ProposedBlake3;
            return true;
        };
        const SessionBoundPublicationApproval approvePublication = [&](const auto& request)
        {
            approvalOrder.push_back("publication");
            journalAbsentDuringApprovals = journalAbsentDuringApprovals &&
                !std::filesystem::exists(journalPath) &&
                ReadBytes(root.Path() / "src" / "a.txt") == "alpha-old" &&
                ReadBytes(root.Path() / "src" / "nested" / "b.bin") == beforeBinary;
            reviewWasExact = reviewWasExact && &request == sharedRequest;
            return true;
        };
        JournalPinProbe pinProbe;
        const auto summary = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
            LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
            root.Path(), "batch.bfjournal", {}, approveBatch, approveFile,
            approvePublication, {}, ProbeJournalPinned, &pinProbe);

        Require(summary.Status == PublicationStatus::PublishedPinned &&
                summary.JournalPublished && summary.JournalPinnedAndVerified &&
                !summary.PublicationUncertain && !summary.ResidualArtifactPossible &&
                summary.BatchApprovals == 1 && summary.FileApprovals == 2 &&
                summary.PublicationApprovals == 1 && reviewWasExact &&
                journalAbsentDuringApprovals && summary.DeferredCreateCandidates == 1 &&
                summary.InformationalUnmanagedExtras == 1 &&
                approvalOrder == std::vector<std::string>{"batch", "file:src/a.txt",
                    "file:src/nested/b.bin", "publication"} &&
                pinProbe.WriteDenied && pinProbe.DeleteDenied,
            "The private coordinator must obtain ordered exact approvals before publishing and pinning the journal.");
        Require(summary.TargetBytesRead == summary.TargetBytesReserved &&
                summary.TargetBytesReserved <= 512u * 1024u * 1024u,
            "C2 actual target reads must match the reserved read work and remain bounded (read=" +
                std::to_string(summary.TargetBytesRead) + ", reserved=" +
                std::to_string(summary.TargetBytesReserved) + ").");
        Require(summary.ScanBytesRead <= summary.ScanBytesReserved &&
                summary.JournalBytesReserved <= 128u * 1024u * 1024u &&
                summary.JournalBytesWritten > 0 &&
                summary.JournalBytesRead == summary.JournalBytesWritten &&
                summary.PeakNativeHandlesReserved > 0 &&
                summary.EncodedJournalBlake3 != summary.PayloadIntegrityBlake3,
            "C2 accounting must separately bound scan, journal and native handle work and keep both digests distinct.");
        Require(ReadBytes(root.Path() / "src" / "a.txt") == "alpha-old" &&
                ReadBytes(root.Path() / "src" / "nested" / "b.bin") == beforeBinary &&
                CanOpenForWriteWithoutChangingBytes(summary.JournalPath),
            "C2 publication must not change source files and must release the private journal pin on return.");

        const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
        const auto read = Infrastructure::Generation::RecoveryJournalStore{}.Read(
            root.Path(), journalDirectory, "batch.bfjournal");
        Require(read.Succeeded() && read.Record && read.Record->Entries().size() == 2 &&
                read.Record->WorkspaceIdentity() == summary.WorkspaceIdentity &&
                read.Record->IntegrityBlake3() == summary.PayloadIntegrityBlake3 &&
                read.Record->Entries()[1].OriginalBytes() == beforeBinary &&
                read.Record->Entries()[1].ProposedBytes() == afterBinary,
            "The published v1 record must decode to the exact checked binary snapshots and native workspace identity.");
        const auto reencoded = Infrastructure::Generation::RecoveryJournalCodec::Encode(*read.Record);
        const auto actualHash = Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::span<const std::byte>(reencoded.Bytes.data(), reencoded.Bytes.size()));
        Require(reencoded.Succeeded() && actualHash.ToHex() == summary.EncodedJournalBlake3 &&
                reencoded.Bytes.size() == summary.JournalBytesRead,
            "The reported full encoded digest and journal byte count must describe the exact persisted bytes.");
    }

    void TestCallerInputsAreSnapshottedBeforeApprovals()
    {
        using namespace Infrastructure::Generation::Detail;
        TempRoot root;
        TempRoot replacementRoot;
        WriteBytes(root.Path() / "src" / "item.txt", "before");
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        std::filesystem::create_directories(
            replacementRoot.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("item", "/src/item.txt", "after")}));

        auto mutableWorkspaceRoot = root.Path();
        std::string mutableJournalName = "batch.bfjournal";
        SessionBoundJournalPublicationLimits mutableLimits;
        const auto approvedJournal = root.Path() / ".bootstrapforge" / "journals" /
            "batch.bfjournal";
        const auto unexpectedJournal = replacementRoot.Path() / ".bootstrapforge" /
            "journals" / "other.bfjournal";
        const auto summary = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
            LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
            mutableWorkspaceRoot, mutableJournalName, mutableLimits,
            [&](const auto& request)
            {
                Require(request.JournalFileName == "batch.bfjournal",
                    "The approval request must own the original validated filename.");
                mutableJournalName[0] = 'o';
                mutableJournalName[1] = 't';
                mutableJournalName[2] = 'h';
                mutableJournalName[3] = 'e';
                mutableJournalName[4] = 'r';
                mutableWorkspaceRoot = replacementRoot.Path();
                mutableLimits.MaxAggregateOperationScanBytes = 1;
                mutableLimits.MaxConcurrentNativeHandles = 1;
                return true;
            },
            [](const auto&, const auto&) { return true; },
            [](const auto&) { return true; }, {}, nullptr, nullptr);

        Require(summary.Status == SessionBoundJournalPublicationStatus::PublishedPinned &&
                summary.JournalPublished && summary.JournalPinnedAndVerified &&
                summary.JournalPath.filename() == "batch.bfjournal" &&
                std::filesystem::exists(approvedJournal) &&
                !std::filesystem::exists(unexpectedJournal) &&
                ReadBytes(root.Path() / "src" / "item.txt") == "before",
            "Callback changes to caller-owned path/name/limits must not redirect or weaken the approved publication.");
    }

    void TestPublicationProgressSurvivesExceptions()
    {
        using namespace Infrastructure::Generation::Detail;
        for (const bool failAfterExactVerification : {false, true})
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "item.txt", "before");
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("item", "/src/item.txt", "after")}));
            LiveExistingFileReplacementTestHooks hooks;
            hooks.AfterJournalRenameBeforeVerification = failAfterExactVerification
                ? nullptr : ThrowAfterJournalRename;
            hooks.AfterJournalVerificationBeforePin = failAfterExactVerification
                ? ThrowAfterJournalVerification : nullptr;
            const auto summary = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), "checkpoint.bfjournal", {},
                [](const auto&) { return true; },
                [](const auto&, const auto&) { return true; },
                [](const auto&) { return true; }, hooks, nullptr, nullptr);

            const auto journal = root.Path() / ".bootstrapforge" / "journals" /
                "checkpoint.bfjournal";
            Require(summary.Status == SessionBoundJournalPublicationStatus::Uncertain &&
                    summary.JournalRenameAttempted && summary.JournalRenameSucceeded &&
                    std::filesystem::exists(journal) &&
                    ReadBytes(root.Path() / "src" / "item.txt") == "before",
                "A deterministic exception after rename must report uncertainty, retain the journal, and never touch sources.");
            if (failAfterExactVerification)
            {
                Require(summary.JournalContentVerified && summary.JournalPublished &&
                        !summary.JournalPinnedAndVerified && summary.PublicationUncertain,
                    "An exception after exact byte verification must preserve confirmed publication while reporting the missing pin.");
            }
            else
            {
                Require(!summary.JournalContentVerified && !summary.JournalPublished &&
                        !summary.JournalPinnedAndVerified && summary.PublicationUncertain,
                    "An exception after rename but before verification must not claim confirmed publication.");
            }
        }
    }

    void TestInitialFailureMetricsArePreserved()
    {
        using namespace Infrastructure::Generation::Detail;
        TempRoot root;
        WriteBytes(root.Path() / "src" / "item.txt", "before");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("item", "/src/item.txt", "after")}));
        InitialScanMutation mutation{root.Path() / "src" / "item.txt", "changed"};
        LiveExistingFileReplacementTestHooks hooks;
        hooks.AfterFreshScanBeforeNativeTargets = MutateTargetAfterInitialScan;
        std::size_t approvals = 0;
        const auto summary = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
            LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
            root.Path(), "scan-failure.bfjournal", {},
            [&](const auto&) { ++approvals; return true; },
            [&](const auto&, const auto&) { ++approvals; return true; },
            [&](const auto&) { ++approvals; return true; }, hooks, nullptr, &mutation);
        Require(summary.Status == SessionBoundJournalPublicationStatus::Changed &&
                summary.ScanBytesReserved > 0 && summary.ScanBytesRead > 0 &&
                summary.ScanFilesRead > 0 && summary.TargetBytesRead == 0 && approvals == 0 &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge") &&
                ReadBytes(mutation.Target) == "changed",
            "A failed initial native bind must retain the actual scan counters and stop before approval or publication.");
    }

    void TestHandleReservationWithFlatAndProtectedEntries()
    {
        using namespace Infrastructure::Generation::Detail;
        TempRoot root;
        WriteBytes(root.Path() / "src" / "nested" / "deep" / "item.txt", "before");
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        std::vector<nlohmann::json> desiredResources;
        desiredResources.push_back(Resource("item", "/src/nested/deep/item.txt", "after"));
        constexpr std::size_t flatFiles = 96;
        constexpr std::size_t protectedFiles = 48;
        for (std::size_t index = 0; index < flatFiles; ++index)
        {
            WriteBytes(root.Path() / "flat" / ("item-" + std::to_string(index) + ".dat"),
                "flat observation");
        }
        for (std::size_t index = 0; index < protectedFiles; ++index)
        {
            WriteBytes(root.Path() / ".bootstrapforge" / "journals" /
                ("protected-" + std::to_string(index) + ".bfjournal"),
                "protected journal bytes must not be read by the scanner");
        }
        const auto manifestText = Manifest(std::move(desiredResources));
        const auto run = [&](const ReviewInput& review, std::string_view journalName,
            std::size_t handleCap)
        {
            SessionBoundJournalPublicationLimits limits;
            limits.MaxConcurrentNativeHandles = handleCap;
            std::size_t approvals = 0;
            const auto summary = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), journalName, limits,
                [&](const auto&) { ++approvals; return true; },
                [&](const auto&, const auto&) { ++approvals; return true; },
                [&](const auto&) { ++approvals; return true; }, {}, nullptr, nullptr);
            return std::pair{summary, approvals};
        };

        auto baselineReview = BuildReview(root.Path(), manifestText);
        const auto baseline = run(baselineReview, "many-baseline.bfjournal", 131'072);
        Require(baseline.first.Status == SessionBoundJournalPublicationStatus::PublishedPinned &&
                baseline.first.ScanEntriesVisited > flatFiles + protectedFiles &&
                baseline.first.InformationalUnmanagedExtras >= flatFiles &&
                baseline.first.PeakNativeHandlesReserved > 3 * 16'384 &&
                baseline.first.JournalPublished && baseline.second == 3 &&
                ReadBytes(root.Path() / "src" / "nested" / "deep" / "item.txt") == "before",
            "The conservative reservation must cover a flat inventory, a nested target, and protected journal handles without writing targets.");

        auto exactReview = BuildReview(root.Path(), manifestText);
        const auto exact = run(exactReview, "many-exact.bfjournal",
            baseline.first.PeakNativeHandlesReserved);
        Require(exact.first.Status == SessionBoundJournalPublicationStatus::PublishedPinned &&
                exact.first.PeakNativeHandlesReserved == baseline.first.PeakNativeHandlesReserved &&
                exact.first.JournalPublished,
            "The same bounded handle reservation must succeed exactly at its computed cap.");

        auto belowReview = BuildReview(root.Path(), manifestText);
        const auto below = run(belowReview, "many-below.bfjournal",
            baseline.first.PeakNativeHandlesReserved - 1);
        Require(below.first.Status == SessionBoundJournalPublicationStatus::Blocked &&
                below.first.DiagnosticCode == "NATIVE_HANDLE_BUDGET_EXCEEDED" &&
                below.first.ScanBytesRead == 0 && below.first.TargetBytesRead == 0 &&
                below.second == 0 &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "many-below.bfjournal") &&
                ReadBytes(root.Path() / "src" / "nested" / "deep" / "item.txt") == "before",
            "A handle cap one below the reservation must block before opening the scanner or target paths.");
    }

    void TestSessionBoundJournalDenialsAndScopeDrift()
    {
        using namespace Infrastructure::Generation::Detail;
        using PublicationStatus = SessionBoundJournalPublicationStatus;
        for (const std::string_view deniedStage : {
                "batch", "file", "publication", "throw-batch", "throw-file", "throw-publication"})
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "a.txt", "old-a");
            WriteBytes(root.Path() / "src" / "b.txt", "old-b");
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("a", "/src/a.txt", "new-a"),
                Resource("b", "/src/b.txt", "new-b")}));
            std::size_t batches = 0;
            std::size_t files = 0;
            std::size_t publications = 0;
            const auto summary = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), "denied.bfjournal", {},
                [&](const auto&) -> bool
                {
                    ++batches;
                    if (deniedStage == "throw-batch")
                        throw std::runtime_error("test batch approval callback exception");
                    return deniedStage != "batch";
                },
                [&](const auto&, const auto&) -> bool
                {
                    ++files;
                    if (deniedStage == "throw-file" && files == 2)
                        throw std::runtime_error("test approval callback exception");
                    return deniedStage != "file" || files != 2;
                },
                [&](const auto&) -> bool
                {
                    ++publications;
                    if (deniedStage == "throw-publication")
                        throw std::runtime_error("test publication approval callback exception");
                    return deniedStage != "publication";
                },
                {}, nullptr, nullptr);
            const auto expectedStatus = deniedStage.starts_with("throw-")
                ? PublicationStatus::Failed : PublicationStatus::Denied;
            Require(summary.Status == expectedStatus && !summary.JournalPublished &&
                    !summary.PublicationUncertain && !summary.ResidualArtifactPossible &&
                    summary.JournalBytesWritten == 0 && summary.JournalBytesRead == 0 &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        "denied.bfjournal") &&
                    ReadBytes(root.Path() / "src" / "a.txt") == "old-a" &&
                    ReadBytes(root.Path() / "src" / "b.txt") == "old-b",
                "A denied or throwing approval must stop before journal publication and preserve all target bytes.");
            if (deniedStage == "batch" || deniedStage == "throw-batch")
                Require(batches == 1 && files == 0 && publications == 0,
                    "Batch refusal must prevent per-file and publication prompts.");
            else if (deniedStage == "file" || deniedStage == "throw-file")
                Require(batches == 1 && files == 2 && publications == 0,
                    "Second-file refusal or exception must prevent publication approval.");
            else
                Require(batches == 1 && files == 2 && publications == 1,
                    "Publication refusal must follow the complete reviewed approval sequence.");
        }

        for (int missingStage = 0; missingStage < 3; ++missingStage)
        {
            TempRoot missingRoot;
            WriteBytes(missingRoot.Path() / "src" / "item.txt", "before");
            std::filesystem::create_directories(
                missingRoot.Path() / ".bootstrapforge" / "journals");
            auto missingReview = BuildReview(missingRoot.Path(), Manifest({
                Resource("item", "/src/item.txt", "after")}));
            std::size_t invoked = 0;
            const SessionBoundBatchApproval batch = missingStage == 0
                ? SessionBoundBatchApproval{}
                : SessionBoundBatchApproval([&](const auto&) { ++invoked; return true; });
            const SessionBoundFileApproval file = missingStage == 1
                ? SessionBoundFileApproval{}
                : SessionBoundFileApproval([&](const auto&, const auto&) { ++invoked; return true; });
            const SessionBoundPublicationApproval publication = missingStage == 2
                ? SessionBoundPublicationApproval{}
                : SessionBoundPublicationApproval([&](const auto&) { ++invoked; return true; });
            const auto missing = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, missingReview.Desired,
                missingReview.Preview, missingRoot.Path(), "missing.bfjournal", {},
                batch, file, publication, {}, nullptr, nullptr);
            Require(missing.Status == PublicationStatus::Blocked &&
                    missing.DiagnosticCode == "APPROVAL_REQUIRED" && invoked == 0 &&
                    !std::filesystem::exists(missingRoot.Path() / ".bootstrapforge" / "journals" /
                        "missing.bfjournal") &&
                    ReadBytes(missingRoot.Path() / "src" / "item.txt") == "before",
                "Every approval callback is mandatory and missing callbacks must block the whole batch before prompting or publication.");
        }

        TempRoot root;
        WriteBytes(root.Path() / "src" / "item.txt", "before");
        std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
        auto review = BuildReview(root.Path(), Manifest({
            Resource("item", "/src/item.txt", "after")}));
        std::size_t approvals = 0;
        PostApprovalProbe pinnedProbe;
        pinnedProbe.TargetRelativePath = "src/item.txt";
        pinnedProbe.AddUnrelatedFile = true;
        LiveExistingFileReplacementTestHooks driftHooks;
        driftHooks.AfterApprovalBeforeRescan = ProbePinnedTargetAfterApproval;
        const auto drift = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
            LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
            root.Path(), "drift.bfjournal", {},
            [&](const auto&) { ++approvals; return true; },
            [&](const auto&, const auto&) { ++approvals; return true; },
            [&](const auto&) { ++approvals; return true; },
            driftHooks, nullptr, &pinnedProbe);
        Require(drift.Status == PublicationStatus::Changed && !drift.JournalPublished &&
                approvals == 3 &&
                pinnedProbe.WriterDeniedWhilePinned &&
                pinnedProbe.ParentRenameDeniedWhilePinned &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "drift.bfjournal") &&
                ReadBytes(root.Path() / "src" / "item.txt") == "before",
            "The mandatory second full scan must reject scope drift after approvals without publishing or touching targets.");

        TempRoot publishedRoot;
        WriteBytes(publishedRoot.Path() / "src" / "item.txt", "before");
        std::filesystem::create_directories(
            publishedRoot.Path() / ".bootstrapforge" / "journals");
        auto publishedReview = BuildReview(publishedRoot.Path(), Manifest({
            Resource("item", "/src/item.txt", "after")}));
        const auto observerFailure = LiveExistingFileReplacementTestAccess::
            PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, publishedReview.Desired,
                publishedReview.Preview, publishedRoot.Path(), "observer.bfjournal", {},
                [](const auto&) { return true; },
                [](const auto&, const auto&) { return true; },
                [](const auto&) { return true; }, {}, ThrowWhileJournalPinned, nullptr);
        Require(observerFailure.Status == PublicationStatus::Failed &&
                observerFailure.JournalPublished && observerFailure.JournalPinnedAndVerified &&
                !observerFailure.PublicationUncertain && !observerFailure.ResidualArtifactPossible &&
                std::filesystem::exists(publishedRoot.Path() / ".bootstrapforge" / "journals" /
                    "observer.bfjournal") &&
                ReadBytes(publishedRoot.Path() / "src" / "item.txt") == "before",
            "A post-publication observer exception must preserve confirmed journal and no-target-write accounting.");
    }

    void TestSessionBoundJournalNotRequiredAndCollision()
    {
        using namespace Infrastructure::Generation::Detail;
        using PublicationStatus = SessionBoundJournalPublicationStatus;
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "item.txt", "before");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("item", "/src/item.txt", "after")}));
            std::size_t callbacks = 0;
            const auto missingDirectory = LiveExistingFileReplacementTestAccess::
                PublishSessionBoundJournal(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), "no-directory.bfjournal", {},
                    [&](const auto&) { ++callbacks; return true; },
                    [&](const auto&, const auto&) { ++callbacks; return true; },
                    [&](const auto&) { ++callbacks; return true; }, {}, nullptr, nullptr);
            Require(missingDirectory.Status == PublicationStatus::Blocked &&
                    missingDirectory.DiagnosticCode == "JOURNAL_DIRECTORY_UNTRUSTED" &&
                    callbacks == 0 && !std::filesystem::exists(root.Path() / ".bootstrapforge") &&
                    ReadBytes(root.Path() / "src" / "item.txt") == "before",
                "The opt-in coordinator must never create its recovery metadata directory.");
        }
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "item.txt", "before");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("item", "/src/item.txt", "after")}));
            std::size_t callbacks = 0;
            const auto unsafeName = LiveExistingFileReplacementTestAccess::
                PublishSessionBoundJournal(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), "../escape.bfjournal", {},
                    [&](const auto&) { ++callbacks; return true; },
                    [&](const auto&, const auto&) { ++callbacks; return true; },
                    [&](const auto&) { ++callbacks; return true; }, {}, nullptr, nullptr);
            Require(unsafeName.Status == PublicationStatus::Blocked &&
                    unsafeName.DiagnosticCode == "INVALID_JOURNAL_PATH" && callbacks == 0 &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge") &&
                    ReadBytes(root.Path() / "src" / "item.txt") == "before",
                "An unsafe journal leaf name must be rejected before approval or metadata creation.");
        }
        {
            TempRoot root;
            TempRoot external;
            WriteBytes(root.Path() / "src" / "item.txt", "before");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("item", "/src/item.txt", "after")}));
            std::filesystem::create_directories(root.Path() / ".bootstrapforge");
            std::error_code linkError;
            std::filesystem::create_directory_symlink(external.Path(),
                root.Path() / ".bootstrapforge" / "journals", linkError);
            if (linkError)
            {
                std::cout << "SKIP C2 reparse journal-directory fixture: "
                    << linkError.message() << '\n';
            }
            else
            {
                std::size_t callbacks = 0;
                const auto reparseDirectory = LiveExistingFileReplacementTestAccess::
                    PublishSessionBoundJournal(
                        LiveExistingFileReplacementPreparer{}, review.Desired,
                        review.Preview, root.Path(), "reparse.bfjournal", {},
                        [&](const auto&) { ++callbacks; return true; },
                        [&](const auto&, const auto&) { ++callbacks; return true; },
                        [&](const auto&) { ++callbacks; return true; }, {}, nullptr, nullptr);
                Require(reparseDirectory.Status != PublicationStatus::PublishedPinned &&
                        reparseDirectory.Status != PublicationStatus::NotRequired && callbacks == 0 &&
                        !std::filesystem::exists(external.Path() / "reparse.bfjournal") &&
                        ReadBytes(root.Path() / "src" / "item.txt") == "before",
                    "A reparse journal directory must fail closed without prompting, writing externally, or touching targets.");
            }
        }
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "item.txt", "same");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("item", "/src/item.txt", "same"),
                Resource("new", "/new/file.txt", "deferred")}));
            std::size_t callbacks = 0;
            SessionBoundJournalPublicationLimits exactScanLimit;
            exactScanLimit.MaxAggregateOperationScanBytes =
                review.Preview.AppliedScanLimits().MaxAggregateBytes;
            const auto noOp = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), "not-required.bfjournal", exactScanLimit,
                [&](const auto&) { ++callbacks; return true; },
                [&](const auto&, const auto&) { ++callbacks; return true; },
                [&](const auto&) { ++callbacks; return true; }, {}, nullptr, nullptr);
            Require(noOp.Status == PublicationStatus::NotRequired && callbacks == 0 &&
                    noOp.DeferredCreateCandidates == 2 && !noOp.JournalPublished &&
                    noOp.JournalBytesWritten == 0 && noOp.JournalBytesRead == 0 &&
                    noOp.ScanBytesReserved == review.Preview.AppliedScanLimits().MaxAggregateBytes &&
                    noOp.ScanBytesRead <= noOp.ScanBytesReserved &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge"),
                "No-op/create-only evidence (including its implicit parent directory) must complete without approvals, journal directories, or writes.");

            SessionBoundJournalPublicationLimits shortScanLimit;
            shortScanLimit.MaxAggregateOperationScanBytes =
                review.Preview.AppliedScanLimits().MaxAggregateBytes - 1;
            const auto rejected = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), "not-required.bfjournal", shortScanLimit,
                [&](const auto&) { ++callbacks; return true; },
                [&](const auto&, const auto&) { ++callbacks; return true; },
                [&](const auto&) { ++callbacks; return true; }, {}, nullptr, nullptr);
            Require(rejected.Status == PublicationStatus::Blocked &&
                    rejected.DiagnosticCode == "SCAN_OPERATION_BUDGET_EXCEEDED" &&
                    rejected.ScanBytesReserved == review.Preview.AppliedScanLimits().MaxAggregateBytes &&
                    rejected.ScanBytesRead == 0 && rejected.TargetBytesRead == 0 && callbacks == 0 &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge") &&
                    ReadBytes(root.Path() / "src" / "item.txt") == "same",
                "No-op operations must reserve one actual scan before IO and reject cap-minus-one without reading.");
        }
        {
            TempRoot root;
            WriteBytes(root.Path() / "src" / "item.txt", "before");
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            const auto journal = root.Path() / ".bootstrapforge" / "journals" / "existing.bfjournal";
            WriteBytes(journal, "preserve-existing-journal");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("item", "/src/item.txt", "after")}));
            std::size_t callbacks = 0;
            const auto collision = LiveExistingFileReplacementTestAccess::PublishSessionBoundJournal(
                LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                root.Path(), "existing.bfjournal", {},
                [&](const auto&) { ++callbacks; return true; },
                [&](const auto&, const auto&) { ++callbacks; return true; },
                [&](const auto&) { ++callbacks; return true; }, {}, nullptr, nullptr);
            Require(collision.Status == PublicationStatus::Blocked &&
                    collision.DiagnosticCode == "JOURNAL_COLLISION" && callbacks == 0 &&
                    ReadBytes(journal) == "preserve-existing-journal" &&
                    ReadBytes(root.Path() / "src" / "item.txt") == "before",
                "An occupied journal name must be rejected before callbacks and never overwritten.");
        }
    }

    void TestSessionBoundPublicationBudgetBoundaries()
    {
        using namespace Infrastructure::Generation::Detail;
        using Summary = SessionBoundJournalPublicationSummary;
        using PublicationStatus = SessionBoundJournalPublicationStatus;
        struct Outcome final
        {
            Summary Result;
            std::size_t RootPathCharacters = 0;
            std::size_t ApprovalCalls = 0;
            bool SourcesUnchanged = false;
            bool JournalExists = false;
        };
        const auto execute = [](SessionBoundJournalPublicationLimits limits,
            std::size_t metadataBase, std::size_t journalBase,
            std::size_t referenceRootPathCharacters) -> Outcome
        {
            TempRoot root;
            const std::string firstBefore = "before-one";
            const std::string secondBefore("old\0binary", 10);
            WriteBytes(root.Path() / "src" / "a.txt", firstBefore);
            WriteBytes(root.Path() / "src" / "nested" / "b.bin", secondBefore);
            std::filesystem::create_directories(root.Path() / ".bootstrapforge" / "journals");
            auto review = BuildReview(root.Path(), Manifest({
                Resource("a", "/src/a.txt", "after-one"),
                Resource("b", "/src/nested/b.bin", std::string("new\0binary", 10))}));
            const std::size_t rootCharacters = root.Path().native().size();
            const auto adjustForRootLength = [&](std::size_t base, std::size_t copies)
            {
                if (rootCharacters >= referenceRootPathCharacters)
                {
                    const std::size_t delta = rootCharacters - referenceRootPathCharacters;
                    if (delta > (std::numeric_limits<std::size_t>::max() - base) / copies)
                        throw std::runtime_error("Budget test path adjustment overflowed.");
                    return base + delta * copies;
                }
                const std::size_t delta = referenceRootPathCharacters - rootCharacters;
                if (delta > base / copies)
                    throw std::runtime_error("Budget test path adjustment underflowed.");
                return base - delta * copies;
            };
            if (metadataBase != 0)
                limits.MaxApprovalMetadataBytes = adjustForRootLength(metadataBase, 2);
            if (journalBase != 0)
                limits.MaxAggregateOperationJournalBytes = adjustForRootLength(journalBase, 2);

            Outcome outcome;
            outcome.RootPathCharacters = rootCharacters;
            const auto summary = LiveExistingFileReplacementTestAccess::
                PublishSessionBoundJournal(
                    LiveExistingFileReplacementPreparer{}, review.Desired, review.Preview,
                    root.Path(), "budget.bfjournal", limits,
                    [&](const auto&) { ++outcome.ApprovalCalls; return true; },
                    [&](const auto&, const auto&) { ++outcome.ApprovalCalls; return true; },
                    [&](const auto&) { ++outcome.ApprovalCalls; return true; }, {}, nullptr, nullptr);
            outcome.Result = summary;
            outcome.SourcesUnchanged = ReadBytes(root.Path() / "src" / "a.txt") == firstBefore &&
                ReadBytes(root.Path() / "src" / "nested" / "b.bin") == secondBefore;
            outcome.JournalExists = std::filesystem::exists(
                root.Path() / ".bootstrapforge" / "journals" / "budget.bfjournal");
            return outcome;
        };

        const auto baseline = execute({}, 0, 0, 0);
        Require(baseline.Result.Status == PublicationStatus::PublishedPinned &&
                baseline.Result.TargetBytesReserved > 1 &&
                baseline.Result.ScanBytesReserved > 1 &&
                baseline.Result.JournalBytesReserved > 1 &&
                baseline.Result.ApprovalMetadataBytesAccounted > 1 &&
                baseline.Result.PeakNativeHandlesReserved > 1,
            "A successful bounded publication must report every required cap dimension.");

        SessionBoundJournalPublicationLimits exactLimits;
        exactLimits.MaxAggregateOperationTargetBytes = baseline.Result.TargetBytesReserved;
        exactLimits.MaxAggregateOperationScanBytes = baseline.Result.ScanBytesReserved;
        exactLimits.MaxAggregateOperationJournalBytes = baseline.Result.JournalBytesReserved;
        exactLimits.MaxApprovalMetadataBytes = baseline.Result.ApprovalMetadataBytesAccounted;
        exactLimits.MaxConcurrentNativeHandles = baseline.Result.PeakNativeHandlesReserved;
        const auto exact = execute(exactLimits,
            baseline.Result.ApprovalMetadataBytesAccounted,
            baseline.Result.JournalBytesReserved, baseline.RootPathCharacters);
        Require(exact.Result.Status == PublicationStatus::PublishedPinned &&
                exact.ApprovalCalls == 4 && exact.JournalExists && exact.SourcesUnchanged &&
                exact.Result.TargetBytesRead == exact.Result.TargetBytesReserved &&
                exact.Result.JournalBytesWritten == exact.Result.JournalBytesRead,
            "All aggregate, metadata, and handle limits must admit the operation exactly at their measured requirement.");

        const auto checkBelowBoundary = [&](SessionBoundJournalPublicationLimits limits,
            std::size_t metadataBase, std::size_t journalBase, std::string_view expectedCode,
            bool rejectedBeforeScan = false)
        {
            const auto blocked = execute(limits, metadataBase, journalBase,
                baseline.RootPathCharacters);
            Require(blocked.Result.Status == PublicationStatus::Blocked &&
                    blocked.Result.DiagnosticCode == expectedCode && blocked.ApprovalCalls == 0 &&
                    !blocked.JournalExists && blocked.SourcesUnchanged &&
                    blocked.Result.JournalBytesWritten == 0 &&
                    (!rejectedBeforeScan || (blocked.Result.ScanBytesRead == 0 &&
                        blocked.Result.TargetBytesRead == 0)),
                "A one-byte or one-handle cap reduction must block before approval and publication.");
        };

        SessionBoundJournalPublicationLimits targetShort;
        targetShort.MaxAggregateOperationTargetBytes = baseline.Result.TargetBytesReserved - 1;
        checkBelowBoundary(targetShort, 0, 0, "TARGET_OPERATION_BUDGET_EXCEEDED", true);
        SessionBoundJournalPublicationLimits scanShort;
        scanShort.MaxAggregateOperationScanBytes = baseline.Result.ScanBytesReserved - 1;
        checkBelowBoundary(scanShort, 0, 0, "SCAN_OPERATION_BUDGET_EXCEEDED", true);
        SessionBoundJournalPublicationLimits journalShort;
        journalShort.MaxAggregateOperationJournalBytes = baseline.Result.JournalBytesReserved - 1;
        checkBelowBoundary(journalShort, 0,
            baseline.Result.JournalBytesReserved - 1,
            "JOURNAL_OPERATION_BUDGET_EXCEEDED");
        SessionBoundJournalPublicationLimits metadataShort;
        metadataShort.MaxApprovalMetadataBytes =
            baseline.Result.ApprovalMetadataBytesAccounted - 1;
        checkBelowBoundary(metadataShort,
            baseline.Result.ApprovalMetadataBytesAccounted - 1, 0,
            "APPROVAL_METADATA_LIMIT_EXCEEDED");
        SessionBoundJournalPublicationLimits handlesShort;
        handlesShort.MaxConcurrentNativeHandles =
            baseline.Result.PeakNativeHandlesReserved - 1;
        checkBelowBoundary(handlesShort, 0, 0, "NATIVE_HANDLE_BUDGET_EXCEEDED", true);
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
        Run("invalid private session conversion fails closed",
            TestPublicConversionRejectsInvalidReadySession);
#ifdef _WIN32
        Run("binary update with deferred create and extra", TestBinaryUpdateWithDeferredCreateAndExtra);
        Run("no update and create-only not required", TestNoUpdateAndCreateOnlyAreNotRequired);
        Run("changed content, root and raw manifest", TestChangedContentRootAndRawManifestFailClosed);
        Run("limits and move invalidation", TestLimitsAndMoveInvalidation);
        Run("parent chain and same-size target changes after scan", TestParentIdentityAndTargetBytesAfterScan);
        Run("private session pin and release boundaries", TestSessionPinAndReleaseBoundaries);
        Run("post-approval full rescan while session pinned", TestPostApprovalRescanWhileSessionPinned);
        Run("session-bound journal publication gate", TestSessionBoundJournalPublication);
        Run("caller inputs snapshotted before approvals", TestCallerInputsAreSnapshottedBeforeApprovals);
        Run("publication progress survives exceptions", TestPublicationProgressSurvivesExceptions);
        Run("initial failure metrics preserved", TestInitialFailureMetricsArePreserved);
        Run("handle bound with flat and protected entries", TestHandleReservationWithFlatAndProtectedEntries);
        Run("session-bound publication denials and scope drift", TestSessionBoundJournalDenialsAndScopeDrift);
        Run("session-bound not-required and collision", TestSessionBoundJournalNotRequiredAndCollision);
        Run("session-bound publication budget boundaries", TestSessionBoundPublicationBudgetBoundaries);
        Run("hardlink and protected path refusal", TestHardlinkAndProtectedPathsAreNotTargets);
#else
        std::cout << "SKIP live native D2B fixtures: supported platform is Windows only.\n";
#endif
        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "FAIL " << exception.what() << '\n';
        return 1;
    }
}
