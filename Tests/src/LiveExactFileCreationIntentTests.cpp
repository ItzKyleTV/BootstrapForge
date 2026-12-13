#include <BootstrapForge/Infrastructure/Generation/LiveExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>
#include <Generation/LiveExactFileCreationIntentTestAccess.hpp>
#include "../../Infrastructure/src/Generation/CreationRecoveryCodecInternal.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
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
    using namespace Infrastructure::Generation;
    using Infrastructure::Generation::LiveExactFileCreationIntentPreparer;
    using Infrastructure::Generation::CreationRecoveryCodec;
    using Infrastructure::Generation::CreationRecoveryConclusion;
    using Infrastructure::Generation::CreationRecoveryLimits;
    using Infrastructure::Generation::CreationRecoveryError;
    using Infrastructure::Generation::CreationRecoveryInspectionStatus;
    using Infrastructure::Generation::RecoveryJournalStore;
    using Infrastructure::Generation::LiveExactFileCreationReason;
    using Infrastructure::Generation::LiveExactFileCreationStatus;
    using Infrastructure::Generation::LiveExactFileCreationLimits;
    using Infrastructure::Generation::Detail::CreationApprovalCallbacks;
    using Infrastructure::Generation::Detail::CreationFutureProtocolCaps;
    using Infrastructure::Generation::Detail::CreationApprovalRequestView;
    using Infrastructure::Generation::Detail::CreationApprovalSessionLimits;
    using Infrastructure::Generation::Detail::CreationApprovalSessionReason;
    using Infrastructure::Generation::Detail::CreationApprovalSessionStatus;
    using Infrastructure::Generation::Detail::CreationApprovalSessionTestHooks;
    using Infrastructure::Generation::Detail::CreationApprovalParentView;
    using Infrastructure::Generation::Detail::CreationApprovalPurpose;
    using Infrastructure::Generation::Detail::CreationFinalNameObservation;
    using Infrastructure::Generation::Detail::CreationProtocolResourcePlan;
    using Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestAccess;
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
                m_path = std::filesystem::temp_directory_path() /
                    ("bootstrapforge-e3-" + std::to_string(
                        std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                        std::to_string(sequence.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
            }
            throw std::runtime_error("Could not create unique E3 fixture root.");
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
        if (!output) throw std::runtime_error("Could not create isolated E3 fixture file.");
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output) throw std::runtime_error("Could not write isolated E3 fixture file.");
    }

    std::string ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        if (!input) throw std::runtime_error(
            "Could not read isolated E3 fixture file: " + path.string());
        return std::string(std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }

    nlohmann::json File(std::string id, std::string path, std::string bytes)
    {
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "file"}, {"content", std::move(bytes)}};
    }

    nlohmann::json Directory(std::string id, std::string path)
    {
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "directory"}};
    }

    std::string Manifest(std::vector<nlohmann::json> resources)
    {
        return nlohmann::json{{"version", 1}, {"resources", std::move(resources)},
            {"relationships", nlohmann::json::array()}}.dump();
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

    Review MakeReviewWithScanLimits(const std::filesystem::path& root,
        std::string_view manifest,
        const Infrastructure::Filesystem::PhysicalSnapshotLimits& scanLimits)
    {
        auto desired = DesiredManifestValidator{}.ValidateBytes(manifest);
        Require(desired.Status() == Application::Manifest::DesiredManifestValidationStatus::Ready,
            "The E3 test manifest did not validate.");
        auto snapshot = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(
            root, scanLimits);
        Require(snapshot.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
            "The isolated E3 workspace scan was not complete.");
        auto preview = ReconciliationPreviewBuilder{}.Build(desired, snapshot);
        Require(preview.Status() == Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "The isolated E3 C2 preview was not ready.");
        return Review(std::move(desired), std::move(preview));
    }

    Review MakeReview(const std::filesystem::path& root, std::string_view manifest)
    {
        return MakeReviewWithScanLimits(root, manifest,
            Infrastructure::Filesystem::PhysicalSnapshotLimits{});
    }

    bool TryRename(const std::filesystem::path& from, const std::filesystem::path& to)
    {
        std::error_code error;
        std::filesystem::rename(from, to, error);
        return !error;
    }

    struct HookState final
    {
        bool ParentReplaced = false;
        bool LeafCreated = false;
        bool LeafCreationDenied = false;
        bool RenameDeniedWhilePinned = false;
        bool RenameSucceededAfterReturn = false;
        std::filesystem::path SymlinkTarget;
        bool SymlinkCreated = false;
        std::string SymlinkError;
    };

    struct MutableCallerInputs final
    {
        std::filesystem::path* Root = nullptr;
        std::string* SelectedPath = nullptr;
        LiveExactFileCreationLimits* Limits = nullptr;
        std::filesystem::path ReplacementRoot;
        std::filesystem::path ExpectedHookRoot;
        bool HookReceivedOwnedRoot = false;
    };

    void MutateCallerInputsAfterScan(const std::filesystem::path& root, void* context)
    {
        auto& inputs = *static_cast<MutableCallerInputs*>(context);
        inputs.HookReceivedOwnedRoot = root == inputs.ExpectedHookRoot;
        *inputs.Root = inputs.ReplacementRoot;
        *inputs.SelectedPath = "other.bin";
        inputs.Limits->MaxDirectoryBytesPerPass = 1;
        inputs.Limits->MaxDiagnostics = 0;
    }

    void ReplaceParentAfterScan(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        std::filesystem::rename(root / "src", root / "src-replaced", error);
        if (error) return;
        std::filesystem::create_directory(root / "src", error);
        state.ParentReplaced = !error;
    }

    void CreateLeafAfterParentBinding(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::ofstream output(root / "src" / "new.bin", std::ios::binary | std::ios::trunc);
        if (!output)
        {
            state.LeafCreationDenied = true;
            return;
        }
        output << "appeared";
        state.LeafCreated = static_cast<bool>(output);
    }

    void CreateLeafAfterFreshScan(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        WriteBytes(root / "src" / "new.bin", "appeared");
        state.LeafCreated = true;
    }

    void CreateCaseVariantAfterFreshScan(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        WriteBytes(root / "src" / "NEW.BIN", "alias");
        state.LeafCreated = true;
    }

    void CreateSpacedCaseVariantAfterFreshScan(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        WriteBytes(root / "src" / "NEW FILE.bin", "alias");
        state.LeafCreated = true;
    }

    void CreateDirectoryLeafAfterFreshScan(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        state.LeafCreated = std::filesystem::create_directory(root / "src" / "new.bin", error);
    }

    void CreateSymlinkLeafAfterFreshScan(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        std::filesystem::create_symlink(state.SymlinkTarget,
            root / "src" / "new.bin", error);
        state.SymlinkCreated = !error;
        if (error) state.SymlinkError = error.message();
    }

    void ReplaceParentWithDirectorySymlinkAfterScan(
        const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        std::filesystem::rename(root / "src", root / "src-original", error);
        if (error)
        {
            state.SymlinkError = error.message();
            return;
        }
        std::filesystem::create_directory_symlink(state.SymlinkTarget,
            root / "src", error);
        state.SymlinkCreated = !error;
        if (error) state.SymlinkError = error.message();
    }

    void TryParentRenameWhilePinned(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        state.RenameDeniedWhilePinned = !TryRename(root / "src", root / "src-moved");
    }

    void TryParentRenameAfterReturn(const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        const auto moved = root / "src-after-return";
        if (!TryRename(root / "src", moved)) return;
        state.RenameSucceededAfterReturn = TryRename(moved, root / "src");
    }

    void TestRootLevelBinaryAbsenceAndNoMutation()
    {
        TempRoot root;
        std::string desiredBytes("zero\0byte", 9);
        const auto manifest = Manifest({File("new", "/new.bin", desiredBytes)});
        auto review = MakeReview(root.Path(), manifest);
        const auto result = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "new.bin");
        Require(result.Succeeded() && result.Status() == LiveExactFileCreationStatus::Ready,
            "a fresh root-level file absence should produce Ready evidence");
        Require(result.Intent()->DesiredBytes() == desiredBytes &&
            result.Intent()->ParentDirectories().empty(),
            "the ready result must retain exact binary bytes and the empty parent chain");
        Require(result.RootMatched() && result.FreshPreviewMatched() &&
            result.ParentChainVerified() && result.LeafAbsentAtFinalProbe() &&
            result.Metrics().NativeAbsenceChecks == 2 &&
            result.Metrics().PhysicalScan.BytesRead <= result.Metrics().ScanBytesReserved,
            "the status must expose the completed scan, parent and final absence checks");
        Require(result.ReviewedIdentity() && result.ReviewedIdentity()->IsComplete() &&
            result.ObservedIdentity() && result.ObservedIdentity()->IsComplete() &&
            result.ReviewedIdentity()->Root->PhysicalId ==
                result.ObservedIdentity()->Root->PhysicalId &&
            result.ReviewedIdentity()->SemanticPreviewFingerprint ==
                result.ObservedIdentity()->SemanticPreviewFingerprint &&
            result.Metrics().IdentityTextBytesRetained <=
                result.Metrics().IdentityTextBytesReserved,
            "reviewed and freshly observed root/manifest/C2/E2 identities must be separately reported");
        Require(!result.IsExecutionAuthority() && !result.AbsenceRemainsFreshAfterReturn() &&
            !std::filesystem::exists(root.Path() / "new.bin"),
            "E3 must not authorize or create the destination");
    }

    void TestInteriorSpaceDestinationsAndCaseFoldCollision()
    {
        {
            TempRoot root;
            auto review = MakeReview(root.Path(),
                Manifest({File("new", "/new file.bin", "root bytes")}));
            const auto result = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, root.Path(), "new file.bin");
            Require(result.Succeeded() && result.Intent()->RelativePath() == "new file.bin" &&
                !std::filesystem::exists(root.Path() / "new file.bin"),
                "a root-level leaf with an interior ASCII space must be supported without mutation");
        }
        {
            TempRoot root;
            std::filesystem::create_directory(root.Path() / "src");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new file.bin", "nested bytes")}));
            const auto result = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, root.Path(), "src/new file.bin");
            Require(result.Succeeded() && result.Intent()->RelativePath() == "src/new file.bin" &&
                !std::filesystem::exists(root.Path() / "src" / "new file.bin"),
                "a nested leaf with an interior ASCII space must be supported without mutation");
        }
        {
            TempRoot root;
            std::filesystem::create_directory(root.Path() / "src");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new file.bin", "payload")}));
            HookState state;
            Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
            hooks.AfterFreshScanBeforeParentBinding = CreateSpacedCaseVariantAfterFreshScan;
            const auto result = Infrastructure::Generation::Detail::
                LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new file.bin", LiveExactFileCreationLimits{}, hooks, &state);
            Require(state.LeafCreated && !result.Succeeded() &&
                result.Reason() == LiveExactFileCreationReason::DestinationAliasCollision &&
                std::filesystem::exists(root.Path() / "src" / "NEW FILE.bin"),
                "a case-fold collision with an interior space must fail closed");
        }
    }

    void TestNestedParentChainAndUnrelatedFiles()
    {
        TempRoot root;
        std::filesystem::create_directories(root.Path() / "src" / "nested");
        WriteBytes(root.Path() / "src" / "other.txt", "unrelated");
        const auto manifest = Manifest({Directory("src", "/src"),
            Directory("nested", "/src/nested"),
            File("new", "/src/nested/new.bin", std::string("a\0b", 3))});
        auto review = MakeReview(root.Path(), manifest);
        const auto result = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "src/nested/new.bin");
        Require(result.Succeeded() && result.Metrics().ParentDirectoriesPinned == 2 &&
            result.Intent()->ParentDirectories().size() == 2,
            "nested existing parent identities should be natively pinned");
        Require(!std::filesystem::exists(root.Path() / "src" / "nested" / "new.bin") &&
            std::filesystem::exists(root.Path() / "src" / "other.txt"),
            "the read-only probe must leave selected and unrelated files unchanged");
    }

    void TestParentReplacementAfterScanIsChanged()
    {
        TempRoot root;
        std::filesystem::create_directory(root.Path() / "src");
        const auto manifest = Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")});
        auto review = MakeReview(root.Path(), manifest);
        HookState state;
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterFreshScanBeforeParentBinding = ReplaceParentAfterScan;
        const auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
        Require(state.ParentReplaced && result.Status() == LiveExactFileCreationStatus::Changed &&
            result.Reason() == LiveExactFileCreationReason::ParentAlias && !result.Intent(),
            "replacing a scanned parent with the same absent leaf must fail on physical identity");
    }

    void TestLeafCreatedAfterScanIsDetected()
    {
        TempRoot root;
        std::filesystem::create_directory(root.Path() / "src");
        const auto manifest = Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")});
        auto review = MakeReview(root.Path(), manifest);
        HookState state;
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterFreshScanBeforeParentBinding = CreateLeafAfterFreshScan;
        const auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
        Require(state.LeafCreated && result.Status() == LiveExactFileCreationStatus::Changed &&
            (result.Reason() == LiveExactFileCreationReason::DestinationAliasCollision ||
                result.Reason() == LiveExactFileCreationReason::DestinationPresent) &&
            !result.Intent() && std::filesystem::exists(root.Path() / "src" / "new.bin"),
            "a leaf appearing after the full scan must never be reported absent");
    }

    void TestCaseFoldAndDirectoryCollisionsAfterScan()
    {
        {
            TempRoot root;
            std::filesystem::create_directory(root.Path() / "src");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            HookState state;
            Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
            hooks.AfterFreshScanBeforeParentBinding = CreateCaseVariantAfterFreshScan;
            const auto result = Infrastructure::Generation::Detail::
                LiveExactFileCreationIntentTestAccess::Prepare(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
            Require(state.LeafCreated && !result.Succeeded() &&
                result.Reason() == LiveExactFileCreationReason::DestinationAliasCollision &&
                std::filesystem::exists(root.Path() / "src" / "NEW.BIN"),
                "a case-fold-equivalent native name must block the absent-file observation");
        }
        {
            TempRoot root;
            std::filesystem::create_directory(root.Path() / "src");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            HookState state;
            Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
            hooks.AfterFreshScanBeforeParentBinding = CreateDirectoryLeafAfterFreshScan;
            const auto result = Infrastructure::Generation::Detail::
                LiveExactFileCreationIntentTestAccess::Prepare(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
            Require(state.LeafCreated && !result.Succeeded() &&
                result.Reason() == LiveExactFileCreationReason::DestinationAliasCollision &&
                std::filesystem::is_directory(root.Path() / "src" / "new.bin"),
                "an existing directory at the selected leaf must block creation intent");
        }
    }

    void TestReparseLeafIsNotFollowedWhenSupported()
    {
        TempRoot root;
        TempRoot outside;
        std::filesystem::create_directory(root.Path() / "src");
        const auto sentinel = outside.Path() / "sentinel.bin";
        WriteBytes(sentinel, "outside-marker");
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));

        HookState state;
        state.SymlinkTarget = sentinel;
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterFreshScanBeforeParentBinding = CreateSymlinkLeafAfterFreshScan;
        const auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
        if (!state.SymlinkCreated)
        {
            std::cout << "SKIP: filesystem did not permit the isolated E3 file-symlink fixture ("
                << state.SymlinkError << ").\n";
            return;
        }
        Require(!result.Succeeded() &&
            result.Reason() == LiveExactFileCreationReason::DestinationAliasCollision &&
            ReadBytes(sentinel) == "outside-marker",
            "a final symlink leaf must be rejected by name without following its target");
    }

    void TestReparseParentAfterScanIsNotFollowedWhenSupported()
    {
        TempRoot root;
        TempRoot outside;
        std::filesystem::create_directory(root.Path() / "src");
        WriteBytes(root.Path() / "src" / "observed.txt", "scanned parent");
        const auto sentinel = outside.Path() / "sentinel.bin";
        WriteBytes(sentinel, "outside-marker");
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));

        HookState state;
        state.SymlinkTarget = outside.Path();
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterFreshScanBeforeParentBinding = ReplaceParentWithDirectorySymlinkAfterScan;
        const auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
        if (!state.SymlinkCreated)
        {
            std::cout << "SKIP: filesystem did not permit the isolated E3 directory-symlink fixture ("
                << state.SymlinkError << ").\n";
            return;
        }
        Require(!result.Succeeded() &&
            (result.Status() == LiveExactFileCreationStatus::Changed ||
                result.Status() == LiveExactFileCreationStatus::Unverifiable) &&
            ReadBytes(sentinel) == "outside-marker",
            "a parent replaced by a reparse point must fail closed without following it");
    }

    void TestMissingParentIsNotLeafAbsence()
    {
        TempRoot root;
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        const auto result = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "src/new.bin");
        Require(!result.Succeeded() && result.Status() == LiveExactFileCreationStatus::Blocked &&
            result.Reason() == LiveExactFileCreationReason::IntentNotReady &&
            result.Metrics().NativeAbsenceChecks == 0,
            "an unobserved parent directory must not be confused with an absent leaf");
    }

    void TestOrdinaryLeafCreationDeniedWhileParentPinned()
    {
        TempRoot root;
        std::filesystem::create_directory(root.Path() / "src");
        const auto manifest = Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")});
        auto review = MakeReview(root.Path(), manifest);
        HookState state;
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterParentBindingBeforeFinalAbsenceCheck = CreateLeafAfterParentBinding;
        const auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
        const bool createdDuringProbe = std::filesystem::exists(root.Path() / "src" / "new.bin");
        const bool creationWasDetected = !result.Succeeded() &&
            result.Status() == LiveExactFileCreationStatus::Changed &&
            (result.Reason() == LiveExactFileCreationReason::DestinationAliasCollision ||
                result.Reason() == LiveExactFileCreationReason::DestinationPresent ||
                result.Reason() == LiveExactFileCreationReason::ParentDirectoryListingChanged);
        Require((state.LeafCreationDenied && !createdDuringProbe && result.Succeeded()) ||
            (state.LeafCreated && createdDuringProbe && creationWasDetected),
            "a parent pin is not a directory lock: leaf creation must be denied or detected before Ready");
        std::cout << (state.LeafCreationDenied
            ? "Pinned-parent fixture denied competing leaf creation.\n"
            : "Pinned-parent fixture allowed competing creation; E3 detected and rejected it.\n");
    }

    void TestParentPinLifetime()
    {
        TempRoot root;
        std::filesystem::create_directory(root.Path() / "src");
        const auto manifest = Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")});
        auto review = MakeReview(root.Path(), manifest);
        HookState state;
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterParentBindingBeforeFinalAbsenceCheck = TryParentRenameWhilePinned;
        hooks.AfterPublicResult = TryParentRenameAfterReturn;
        auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", LiveExactFileCreationLimits{}, hooks, &state);
        Require(result.Succeeded() && state.RenameDeniedWhilePinned &&
            state.RenameSucceededAfterReturn,
            "parent pins must narrow rename races and release before the public return");
        auto moved = std::move(result);
        Require(moved.Succeeded() && !result.Succeeded() && !result.Intent() &&
            !result.ReviewedIdentity() && !result.ObservedIdentity(),
            "moving a live result must invalidate the source");
    }

    void TestChangedRootAndPreflightLimits()
    {
        TempRoot first;
        TempRoot second;
        const auto manifest = Manifest({File("new", "/new.bin", "payload")});
        auto review = MakeReview(first.Path(), manifest);
        const auto changedRoot = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, second.Path(), "new.bin");
        Require(changedRoot.Status() == LiveExactFileCreationStatus::Changed &&
            changedRoot.Reason() == LiveExactFileCreationReason::RootIdentityChanged &&
            changedRoot.ReviewedIdentity() && changedRoot.ObservedIdentity() &&
            changedRoot.ReviewedIdentity()->Root->PhysicalId !=
                changedRoot.ObservedIdentity()->Root->PhysicalId,
            "same-content workspace roots must not share the reviewed physical identity");

        LiveExactFileCreationLimits limits;
        limits.MaxAggregateScanBytes = 1;
        const auto rejected = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, first.Path(), "new.bin", limits);
        Require(rejected.Status() == LiveExactFileCreationStatus::Blocked &&
            rejected.Reason() == LiveExactFileCreationReason::InvalidLimits &&
            rejected.Metrics().PhysicalScan.EntriesVisited == 0,
            "a too-small operation scan budget must fail before filesystem scanning");

        const auto identityBaseline =
            LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, first.Path(), "new.bin");
        Require(identityBaseline.Succeeded() &&
            identityBaseline.Metrics().IdentityTextBytesReserved > 1,
            "baseline should report a positive bounded identity-text reservation");
        auto identityExact = LiveExactFileCreationLimits{};
        identityExact.MaxIdentityTextBytes =
            identityBaseline.Metrics().IdentityTextBytesReserved;
        const auto identityAtLimit =
            LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, first.Path(), "new.bin", identityExact);
        Require(identityAtLimit.Succeeded(), "the exact identity-text budget must fit");
        --identityExact.MaxIdentityTextBytes;
        const auto identityBelow =
            LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, first.Path(), "new.bin", identityExact);
        Require(!identityBelow.Succeeded() &&
            identityBelow.Reason() == LiveExactFileCreationReason::InvalidLimits &&
            identityBelow.Metrics().PhysicalScan.EntriesVisited == 0,
            "one byte below the identity-text reservation must fail before scanning");
    }

    void TestCallerInputsAreSnapshottedBeforeNativeCallbacks()
    {
        TempRoot root;
        TempRoot replacementRoot;
        const auto manifest = Manifest({File("new", "/new.bin", "payload")});
        auto review = MakeReview(root.Path(), manifest);
        std::filesystem::path rootInput = root.Path();
        std::string selectedPath = "new.bin";
        LiveExactFileCreationLimits limits;
        MutableCallerInputs state{&rootInput, &selectedPath, &limits,
            replacementRoot.Path(), root.Path(), false};
        Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestHooks hooks;
        hooks.AfterFreshScanBeforeParentBinding = MutateCallerInputsAfterScan;
        const auto result = Infrastructure::Generation::Detail::
            LiveExactFileCreationIntentTestAccess::Prepare(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                rootInput, selectedPath, limits, hooks, &state);

        Require(result.Succeeded() && state.HookReceivedOwnedRoot &&
            result.Intent()->RelativePath() == "new.bin" &&
            result.Metrics().DirectoryBytesReserved ==
                LiveExactFileCreationLimits{}.MaxDirectoryBytesPerPass * 2 &&
            rootInput == replacementRoot.Path() && selectedPath == "other.bin" &&
            limits.MaxDirectoryBytesPerPass == 1,
            "post-scan fixture callbacks must not retarget or change caller-owned inputs");
        Require(!std::filesystem::exists(root.Path() / "new.bin") &&
            !std::filesystem::exists(replacementRoot.Path() / "new.bin"),
            "input snapshot verification must remain read-only in both workspaces");
    }

    void TestDirectoryEnumerationExactAndBelowLimit()
    {
        TempRoot root;
        const auto manifest = Manifest({File("new", "/new.bin", "payload")});
        auto review = MakeReview(root.Path(), manifest);
        const auto baseline = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "new.bin");
        Require(baseline.Succeeded() && baseline.Metrics().DirectoryEnumerationPasses == 2 &&
            baseline.Metrics().DirectoryEntriesEnumerated % 2 == 0 &&
            baseline.Metrics().DirectoryEnumerationBytes % 2 == 0 &&
            baseline.Metrics().DirectoryQueryCalls % 2 == 0 &&
            baseline.Metrics().DirectoryQueryBufferBytesCleared ==
                baseline.Metrics().DirectoryQueryBufferBytesProvided &&
            baseline.Metrics().DirectoryQueryCalls <=
                baseline.Metrics().DirectoryQueryCallsReserved &&
            baseline.Metrics().DirectoryEnumerationBytes <=
                baseline.Metrics().DirectoryBytesReserved &&
            baseline.Metrics().DirectoryQueryBufferBytesProvided <=
                baseline.Metrics().DirectoryQueryBufferBytesReserved &&
            baseline.Metrics().DirectoryQueryCallsReserved ==
                LiveExactFileCreationLimits{}.MaxDirectoryQueryCallsPerPass * 2 &&
            baseline.Metrics().DirectoryQueryBufferBytesReserved ==
                baseline.Metrics().DirectoryQueryCallsReserved * 64u * 1024u,
            "baseline should expose two complete bounded listing observations");

        LiveExactFileCreationLimits exact;
        exact.MaxDirectoryEntriesPerPass =
            baseline.Metrics().DirectoryEntriesEnumerated / 2;
        exact.MaxDirectoryBytesPerPass =
            baseline.Metrics().DirectoryEnumerationBytes / 2;
        Require(exact.MaxDirectoryEntriesPerPass > 0 &&
            exact.MaxDirectoryBytesPerPass > 0,
            "the isolated volume should return at least one bounded directory record");
        const auto atLimit = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "new.bin", exact);
        Require(atLimit.Succeeded(), "an exact observed directory-listing budget must fit");

        auto below = exact;
        --below.MaxDirectoryEntriesPerPass;
        const auto entryBelow = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "new.bin", below);
        Require(!entryBelow.Succeeded() &&
            entryBelow.Status() == LiveExactFileCreationStatus::Incomplete &&
            entryBelow.Reason() == LiveExactFileCreationReason::DirectoryEnumerationLimitExceeded,
            "one fewer allowed directory entry must fail closed as incomplete");

        below = exact;
        --below.MaxDirectoryBytesPerPass;
        const auto bytesBelow = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "new.bin", below);
        Require(!bytesBelow.Succeeded() &&
            bytesBelow.Status() == LiveExactFileCreationStatus::Incomplete &&
            bytesBelow.Reason() == LiveExactFileCreationReason::DirectoryEnumerationLimitExceeded,
            "one fewer allowed native record byte must fail closed as incomplete");

        LiveExactFileCreationLimits queryExact;
        queryExact.MaxDirectoryQueryCallsPerPass =
            baseline.Metrics().DirectoryQueryCalls / 2;
        Require(queryExact.MaxDirectoryQueryCallsPerPass > 0 &&
            LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, root.Path(), "new.bin", queryExact).Succeeded(),
            "the exact observed per-pass query count must fit");
        if (queryExact.MaxDirectoryQueryCallsPerPass > 1)
        {
            --queryExact.MaxDirectoryQueryCallsPerPass;
            const auto queryBelow = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, root.Path(), "new.bin", queryExact);
            Require(!queryBelow.Succeeded() &&
                queryBelow.Status() == LiveExactFileCreationStatus::Incomplete &&
                queryBelow.Reason() ==
                    LiveExactFileCreationReason::DirectoryEnumerationLimitExceeded,
                "one fewer allowed query call must fail closed as incomplete");
        }
        else
        {
            queryExact.MaxDirectoryQueryCallsPerPass = 0;
            const auto zeroQueries = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
                review.Desired, review.Preview, root.Path(), "new.bin", queryExact);
            Require(!zeroQueries.Succeeded() &&
                zeroQueries.Status() == LiveExactFileCreationStatus::Blocked &&
                zeroQueries.Reason() == LiveExactFileCreationReason::InvalidLimits &&
                zeroQueries.Metrics().DirectoryQueryCalls == 0,
                "zero query calls must be rejected before native enumeration");
        }

        TempRoot pagedRoot;
        for (std::size_t index = 0; index < 700; ++index)
        {
            const auto name = "existing-entry-" + std::to_string(index) + ".dat";
            WriteBytes(pagedRoot.Path() / name, {});
        }
        auto pagedReview = MakeReview(pagedRoot.Path(),
            Manifest({File("new", "/new.bin", "payload")}));
        const auto pagedBaseline = LiveExactFileCreationIntentPreparer{}.
            PrepareSelectedFileCreation(pagedReview.Desired, pagedReview.Preview,
                pagedRoot.Path(), "new.bin");
        const std::size_t pagedCallsPerPass =
            pagedBaseline.Metrics().DirectoryQueryCalls / 2;
        Require(pagedBaseline.Succeeded() &&
            pagedBaseline.Metrics().DirectoryQueryCalls % 2 == 0 && pagedCallsPerPass > 1,
            "the multi-page fixture must require multiple bounded directory queries");
        auto pagedExact = LiveExactFileCreationLimits{};
        pagedExact.MaxDirectoryQueryCallsPerPass = pagedCallsPerPass;
        const auto pagedAtLimit = LiveExactFileCreationIntentPreparer{}.
            PrepareSelectedFileCreation(pagedReview.Desired, pagedReview.Preview,
                pagedRoot.Path(), "new.bin", pagedExact);
        Require(pagedAtLimit.Succeeded(), "the exact multi-page query cap must fit");
        --pagedExact.MaxDirectoryQueryCallsPerPass;
        const auto pagedBelow = LiveExactFileCreationIntentPreparer{}.
            PrepareSelectedFileCreation(pagedReview.Desired, pagedReview.Preview,
                pagedRoot.Path(), "new.bin", pagedExact);
        Require(!pagedBelow.Succeeded() &&
            pagedBelow.Status() == LiveExactFileCreationStatus::Incomplete &&
            pagedBelow.Reason() == LiveExactFileCreationReason::DirectoryEnumerationLimitExceeded &&
            pagedBelow.Metrics().DirectoryEnumerationPasses == 1 &&
            pagedBelow.Metrics().DirectoryQueryCalls == pagedCallsPerPass - 1,
            "one fewer multi-page query call must stop before claiming complete enumeration");
    }

#ifdef _WIN32
    std::vector<std::byte> MakeDirectoryRecord(
        std::wstring_view name,
        std::wstring_view shortName = {},
        std::size_t shortNameBytesOverride = std::numeric_limits<std::size_t>::max())
    {
        constexpr std::size_t nameOffset = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
        const std::size_t nameBytes = name.size() * sizeof(wchar_t);
        std::vector<std::byte> bytes(nameOffset + nameBytes);
        FILE_ID_BOTH_DIR_INFO entry{};
        entry.FileNameLength = static_cast<ULONG>(nameBytes);
        const auto shortBytes = shortNameBytesOverride == std::numeric_limits<std::size_t>::max()
            ? shortName.size() * sizeof(wchar_t) : shortNameBytesOverride;
        entry.ShortNameLength = static_cast<CCHAR>(shortBytes);
        if (!shortName.empty())
            std::memcpy(entry.ShortName, shortName.data(), shortName.size() * sizeof(wchar_t));
        std::memcpy(bytes.data(), &entry, nameOffset);
        if (!name.empty())
            std::memcpy(bytes.data() + nameOffset, name.data(), nameBytes);
        return bytes;
    }

    void TestDirectoryRecordParserRejectsMalformedRecords()
    {
        using Infrastructure::Generation::Detail::CreationDirectoryParserTestOutcome;
        using Infrastructure::Generation::Detail::LiveExactFileCreationIntentTestAccess;
        auto valid = MakeDirectoryRecord(L"other.txt");
        const auto validResult = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            valid, "target.txt", 1, valid.size());
        Require(validResult.Outcome == CreationDirectoryParserTestOutcome::Complete &&
            validResult.Entries == 1 && validResult.RecordBytesParsed == valid.size(),
            "a bounded final directory record should parse from its exact span");

        std::vector<std::byte> unaligned(valid.size() + 1);
        std::memcpy(unaligned.data() + 1, valid.data(), valid.size());
        const auto unalignedResult = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            std::span<const std::byte>(unaligned).subspan(1), "target.txt", 1, valid.size());
        Require(unalignedResult.Outcome == CreationDirectoryParserTestOutcome::Complete,
            "fixed fields and UTF-16 names must be safely copied from unaligned spans");

        const auto truncatedHeader = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            std::span<const std::byte>(valid).first(offsetof(FILE_ID_BOTH_DIR_INFO, FileName) - 1),
            "target.txt", 1, valid.size());
        const auto truncatedName = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            std::span<const std::byte>(valid).first(valid.size() - 1),
            "target.txt", 1, valid.size());
        Require(truncatedHeader.Outcome == CreationDirectoryParserTestOutcome::Unverifiable &&
            truncatedName.Outcome == CreationDirectoryParserTestOutcome::Unverifiable,
            "truncated native headers and names must fail closed");

        auto misaligned = MakeDirectoryRecord(L"x");
        const ULONG badNextOffset = static_cast<ULONG>(alignof(FILE_ID_BOTH_DIR_INFO) + 1);
        std::memcpy(misaligned.data(), &badNextOffset, sizeof(badNextOffset));
        const auto misalignedResult = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            misaligned, "target", 1, 1024);
        Require(misalignedResult.Outcome == CreationDirectoryParserTestOutcome::Unverifiable,
            "a nonzero next-record offset must meet the native structure alignment");

        auto emptyName = MakeDirectoryRecord(L"");
        const auto emptyNameResult = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            emptyName, "target", 1, emptyName.size());
        auto badShortName = MakeDirectoryRecord(L"other", {}, 26);
        const auto badShortNameResult = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            badShortName, "target", 1, badShortName.size());
        const auto comparisonFailure = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            valid, "target.txt", 1, valid.size(), true);
        Require(emptyNameResult.Outcome == CreationDirectoryParserTestOutcome::Unverifiable &&
            badShortNameResult.Outcome == CreationDirectoryParserTestOutcome::Unverifiable &&
            comparisonFailure.Outcome == CreationDirectoryParserTestOutcome::Unverifiable,
            "empty names, invalid short-name lengths and comparison errors must fail closed");

        auto collision = MakeDirectoryRecord(L"NEW FILE.bin");
        const auto collisionResult = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            collision, "new file.bin", 1, collision.size());
        Require(collisionResult.Outcome == CreationDirectoryParserTestOutcome::Collision,
            "the parser must detect case-fold collisions for interior-space names");

        const auto entryLimit = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            valid, "target.txt", 0, valid.size());
        const auto byteLimit = LiveExactFileCreationIntentTestAccess::ParseDirectoryRecords(
            valid, "target.txt", 1, valid.size() - 1);
        Require(entryLimit.Outcome == CreationDirectoryParserTestOutcome::LimitExceeded &&
            byteLimit.Outcome == CreationDirectoryParserTestOutcome::LimitExceeded,
            "the parser must enforce exact entry and record-span byte caps");
    }
#endif

    void TestChangedWorkspaceScopeIsNotReady()
    {
        TempRoot root;
        auto review = MakeReview(root.Path(), Manifest({File("new", "/new.bin", "payload")}));
        WriteBytes(root.Path() / "unreviewed.txt", "scope changed");
        const auto result = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            review.Desired, review.Preview, root.Path(), "new.bin");
        Require(!result.Succeeded() && result.Status() == LiveExactFileCreationStatus::Changed &&
            result.Reason() == LiveExactFileCreationReason::SemanticPreviewChanged &&
            !result.Intent(),
            "a changed whole-workspace scope must not produce Ready creation evidence");
    }

    void TestExistingDestinationIsNotAnAbsentIntent()
    {
        TempRoot emptyRoot;
        WriteBytes(emptyRoot.Path() / "existing.bin", "");
        auto emptyReview = MakeReview(emptyRoot.Path(),
            Manifest({File("existing", "/existing.bin", "")}));
        const auto emptyResult = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            emptyReview.Desired, emptyReview.Preview, emptyRoot.Path(), "existing.bin");
        Require(emptyResult.Status() == LiveExactFileCreationStatus::Blocked &&
            emptyResult.Reason() == LiveExactFileCreationReason::IntentNotReady,
            "an existing empty regular file must not be represented as absence");

        TempRoot nonemptyRoot;
        WriteBytes(nonemptyRoot.Path() / "existing.bin", "old");
        auto nonemptyReview = MakeReview(nonemptyRoot.Path(),
            Manifest({File("existing", "/existing.bin", "new")}));
        const auto nonemptyResult = LiveExactFileCreationIntentPreparer{}.PrepareSelectedFileCreation(
            nonemptyReview.Desired, nonemptyReview.Preview, nonemptyRoot.Path(), "existing.bin");
        Require(nonemptyResult.Status() == LiveExactFileCreationStatus::Blocked &&
            nonemptyResult.Reason() == LiveExactFileCreationReason::IntentNotReady,
            "an existing update candidate must not be selected for create intent");
    }

    struct ApprovalTrace final
    {
        int Next = 1;
        int DenyStep = 0;
        int ThrowStep = 0;
        bool ViewValid = true;
        unsigned ValidationFailureMask = 0;
        unsigned DestinationPlanFailureMask = 0;
        bool MutateCallerInputs = false;
        bool AddDestinationAfterApprovals = false;
        bool AddDestinationAfterSecondScan = false;
        bool AddScopeEntryAfterApprovals = false;
        bool AddUnexpectedProtectedArtifactAfterApprovals = false;
        bool AddIntentTemporaryAfterApproval = false;
        bool AddReservedStageLeafAfterInitialScan = false;
        bool ParentRenameDeniedWhilePinned = false;
        bool AttemptJournalDirectoryRenameWhileWritable = false;
        bool JournalDirectoryRenameDeniedWhileWritable = false;
        bool AttemptJournalDirectoryRenameWhilePinned = false;
        bool JournalDirectoryRenameDeniedWhilePinned = false;
        bool TargetStageWriteDenied = false;
        bool CompetingDestinationCreated = false;
        bool DestinationWriteDeniedWhilePinned = false;
        bool DestinationRenameDeniedWhilePinned = false;
        bool MutateCallbackSet = false;
        bool ExpectPhaseOnePublication = false;
        bool ExpectTargetStageCreation = false;
        bool ExpectStageRecordPublication = false;
        bool ExpectDestinationInstallation = false;
        std::uint64_t ExpectedOperationScanBytes = 512ull * 1024 * 1024;
        std::string ExpectedRelativePath = "src/new.bin";
        std::string ExpectedTargetStageRelativePath =
            "src/.bf-journal-stage-0-0.tmp";
        std::string ExpectedLogicalId = "new";
        std::vector<std::string> ExpectedParentPaths = {"src"};
        CreationProtocolResourcePlan LastPlan;
        bool MutateHookSet = false;
        std::filesystem::path Workspace;
        std::filesystem::path* CallerRoot = nullptr;
        std::string* CallerSelectedPath = nullptr;
        CreationApprovalSessionLimits* CallerLimits = nullptr;
        CreationApprovalCallbacks* CallerCallbacks = nullptr;
        CreationApprovalSessionTestHooks* CallerHooks = nullptr;
        Review* CallerReview = nullptr;
        Review* ReplacementReview = nullptr;
        bool ReplaceReviewOnFirstApproval = false;
        bool MoveReviewEvidenceOnFirstApproval = false;
        int BeforeRescanHookCalls = 0;
        std::size_t ApprovalMetadataTextBytesSeen = 0;
        std::string ExpectedDesiredBytes = "payload";
        CreationFutureProtocolCaps ExpectedFutureCaps;
        std::size_t ExpectedApprovalMetadataCap = 4u * 1024u * 1024u;
        std::size_t ExpectedTargetStageDirectoryEntries = 0;
        std::size_t ExpectedTargetStageDirectoryRecordBytes = 0;
        std::size_t ExpectedTargetStageDirectoryQueries = 0;
        std::filesystem::path AlternateRoot;
    };

    std::atomic<int> UnexpectedApprovalCallbackCalls{0};

    bool UnexpectedApprovalCallback(const CreationApprovalRequestView&, void*)
    {
        UnexpectedApprovalCallbackCalls.fetch_add(1);
        return true;
    }

    std::atomic<int> UnexpectedSessionHookCalls{0};

    void UnexpectedSessionHook(const std::filesystem::path&, void*)
    {
        UnexpectedSessionHookCalls.fetch_add(1);
    }

    bool RecordApproval(const CreationApprovalRequestView& view,
        ApprovalTrace& trace, int step)
    {
        const bool phaseOne = step == 4;
        const bool phaseTwo = step == 5;
        const bool phaseThree = step == 6;
        const bool phaseTwoOrLater = phaseTwo || phaseThree;
        const bool coreValid = trace.Next == step &&
            view.Purpose == (phaseThree ? CreationApprovalPurpose::DestinationInstallation
                : phaseTwo ? CreationApprovalPurpose::PhaseTwoStagePublication
                : phaseOne ? CreationApprovalPurpose::PhaseOneIntentPublication
                           : CreationApprovalPurpose::ScopeContentProtocolReview) &&
            view.OperationId == 0 &&
            view.OperationKind == Infrastructure::Generation::ExactFileCreationOperationKind::CreateRegularFile &&
            view.RequiredPreimage == Infrastructure::Generation::ExactFileCreationPreimageState::Absent &&
            view.ReviewedDestination == Infrastructure::Generation::ExactFileCreationObservedDestination::NotObservedInSnapshot &&
            view.AtomicNoReplaceInstallationRequired &&
            view.RelativePath == trace.ExpectedRelativePath &&
            view.CreateVerifiedTargetStageAfterPhaseOne ==
                trace.ExpectTargetStageCreation &&
            view.PublishStageBoundRecordAfterTargetStage ==
                trace.ExpectStageRecordPublication &&
            view.InstallDestinationAfterStageBoundRecord ==
                trace.ExpectDestinationInstallation &&
            view.LogicalId == trace.ExpectedLogicalId &&
            view.DesiredSize == trace.ExpectedDesiredBytes.size() &&
            view.DesiredBytes.size() == trace.ExpectedDesiredBytes.size() &&
            std::equal(view.DesiredBytes.begin(), view.DesiredBytes.end(),
                std::as_bytes(std::span(trace.ExpectedDesiredBytes.data(),
                    trace.ExpectedDesiredBytes.size())).begin()) &&
            !view.DesiredBlake3.IsEmpty() && !view.RawManifestHash.IsEmpty() &&
            !view.SemanticPreviewFingerprint.IsEmpty() &&
            !view.CreationIntentIdentity.IsEmpty() &&
            !view.IntentPayloadIntegrityBlake3.IsEmpty() &&
            !view.IntentFullEncodedBlake3.IsEmpty() &&
            !view.IntentRecordBytes.empty() &&
            view.Parents.size() == trace.ExpectedParentPaths.size() &&
            std::equal(view.Parents.begin(), view.Parents.end(),
                trace.ExpectedParentPaths.begin(),
                [](const CreationApprovalParentView& actual,
                    const std::string& expected)
                { return actual.RelativePath == expected && !actual.PhysicalId.empty(); });
        unsigned coreFailureMask = 0;
        if (view.Purpose != (phaseThree ? CreationApprovalPurpose::DestinationInstallation
                : phaseTwo ? CreationApprovalPurpose::PhaseTwoStagePublication
                : phaseOne ? CreationApprovalPurpose::PhaseOneIntentPublication
                           : CreationApprovalPurpose::ScopeContentProtocolReview) ||
            view.OperationKind != Infrastructure::Generation::
                ExactFileCreationOperationKind::CreateRegularFile)
            coreFailureMask |= 1u;
        if (view.OperationId != 0 || view.RequiredPreimage != Infrastructure::Generation::
                ExactFileCreationPreimageState::Absent ||
            view.ReviewedDestination != Infrastructure::Generation::
                ExactFileCreationObservedDestination::NotObservedInSnapshot)
            coreFailureMask |= 2u;
        if (!view.AtomicNoReplaceInstallationRequired) coreFailureMask |= 4u;
        if (view.CreateVerifiedTargetStageAfterPhaseOne != trace.ExpectTargetStageCreation)
            coreFailureMask |= 8u;
        if (view.PublishStageBoundRecordAfterTargetStage != trace.ExpectStageRecordPublication)
            coreFailureMask |= 16u;
        if (view.InstallDestinationAfterStageBoundRecord != trace.ExpectDestinationInstallation)
            coreFailureMask |= 32u;
        if (view.RelativePath != trace.ExpectedRelativePath) coreFailureMask |= 64u;
        if (view.LogicalId != trace.ExpectedLogicalId) coreFailureMask |= 128u;
        if (view.DesiredSize != trace.ExpectedDesiredBytes.size() ||
            view.DesiredBytes.size() != trace.ExpectedDesiredBytes.size() ||
            !std::equal(view.DesiredBytes.begin(), view.DesiredBytes.end(),
                std::as_bytes(std::span(trace.ExpectedDesiredBytes.data(),
                    trace.ExpectedDesiredBytes.size())).begin()))
            coreFailureMask |= 256u;
        if (view.DesiredBlake3.IsEmpty() || view.RawManifestHash.IsEmpty() ||
            view.SemanticPreviewFingerprint.IsEmpty() || view.CreationIntentIdentity.IsEmpty() ||
            view.IntentPayloadIntegrityBlake3.IsEmpty() ||
            view.IntentFullEncodedBlake3.IsEmpty() || view.IntentRecordBytes.empty())
            coreFailureMask |= 512u;
        if (view.Parents.size() != trace.ExpectedParentPaths.size() ||
            !std::equal(view.Parents.begin(), view.Parents.end(),
                trace.ExpectedParentPaths.begin(),
                [](const CreationApprovalParentView& actual,
                    const std::string& expected)
                { return actual.RelativePath == expected && !actual.PhysicalId.empty(); }))
            coreFailureMask |= 1024u;
        const bool directoryIdentityValid =
            !view.MetadataDirectoryPhysicalId.empty() &&
            view.MetadataDirectoryPhysicalId != view.RootPhysicalId &&
            view.MetadataDirectoryPhysicalId != view.JournalDirectoryPhysicalId &&
            std::none_of(view.Parents.begin(), view.Parents.end(),
                [&](const CreationApprovalParentView& parent)
                { return parent.PhysicalId == view.MetadataDirectoryPhysicalId ||
                    parent.PhysicalId == view.JournalDirectoryPhysicalId; });
        const bool locatorValid =
            view.IntentRecordName == "create-intent-0.bfjournal" &&
            view.StageRecordName == "create-stage-0.bfjournal" &&
            view.StageLeafName == ".bf-journal-stage-0-0.tmp" &&
            view.IntentTemporaryName == (phaseOne
                ? ".bf-journal-publish-stage-0-0.tmp" :
                    (trace.ExpectPhaseOnePublication
                        ? ".bf-journal-publish-stage-0-0.tmp" : "")) &&
            view.StagePublicationTemporaryName ==
                (trace.ExpectTargetStageCreation
                    ? ".bf-journal-publish-stage-0-1.tmp" : "") &&
            (phaseTwoOrLater ? (!view.StageRecordBytes.empty() &&
                !view.StageRecordPayloadIntegrityBlake3.IsEmpty() &&
                !view.StageRecordFullEncodedBlake3.IsEmpty() &&
                !view.TargetStagePhysicalId.empty() &&
                view.TargetStageRelativePath == trace.ExpectedTargetStageRelativePath)
                : view.StageRecordBytes.empty()) &&
            view.ProtocolVersion == "bf-create-approval-revalidation-v1" &&
            !view.RootVersion.empty() && !view.DesiredPolicyVersion.empty() &&
            !view.C2FingerprintVersion.empty() && !view.ScanPolicyVersion.empty() &&
            view.MaxStageRecordBytesCap == view.CodecLimits.MaxRecordBytes;
        const bool operationLimitsValid =
            view.OperationScanBytesCap == trace.ExpectedOperationScanBytes &&
            view.OperationScanBytesReserved == view.OperationScanBytesCap &&
            view.OperationDirectoryQueriesReserved <= view.OperationDirectoryQueryCallsCap &&
            view.OperationDirectoryBufferBytesReserved <=
                view.OperationDirectoryQueryBufferBytesCap &&
            view.OperationNativeHandlesReserved <= view.OperationConcurrentHandlesCap &&
            view.OperationNativeNameProbesReserved ==
            (trace.ExpectDestinationInstallation ? 95u :
                trace.ExpectStageRecordPublication ? 83u :
                    trace.ExpectTargetStageCreation ? 59u :
                    (trace.ExpectPhaseOnePublication ? 26u : 11u));
        const bool approvalMetadataValid =
            view.FutureProtocolCaps == trace.ExpectedFutureCaps &&
            view.ApprovalMetadataTextBytesCap == trace.ExpectedApprovalMetadataCap &&
            view.ApprovalMetadataTextBytesAccounted <= view.ApprovalMetadataTextBytesCap &&
            view.CodecProjectionMetadataBytesCap == view.CodecLimits.MaxMetadataBytes;
        const auto& phaseOnePlan = view.ProtocolResourcePlan.PhaseOnePublication;
        const auto& targetStagePlan = view.ProtocolResourcePlan.TargetStagePreparation;
        const auto& phaseTwoPlan = view.ProtocolResourcePlan.PhaseTwoStagePublication;
        const auto& installPlan = view.ProtocolResourcePlan.FinalInstallationCeiling;
        const auto& destinationPlan = view.ProtocolResourcePlan.DestinationInstallation;
        const auto& futureCaps = view.FutureProtocolCaps;
        const auto retainedBeforePhaseTwo = phaseOnePlan.AdditionalRetainedHandles +
            targetStagePlan.AdditionalRetainedHandles;
        const auto retainedBeforeInstall = retainedBeforePhaseTwo +
            phaseTwoPlan.AdditionalRetainedHandles;
        const bool resourcePlanTotalsValid =
            phaseOnePlan.JournalTransferBytes + targetStagePlan.JournalTransferBytes +
                phaseTwoPlan.JournalTransferBytes +
                installPlan.JournalTransferBytes == futureCaps.MaxJournalTransferBytes &&
            phaseOnePlan.TargetTransferBytes + targetStagePlan.TargetTransferBytes +
                phaseTwoPlan.TargetTransferBytes +
                installPlan.TargetTransferBytes == futureCaps.MaxTargetTransferBytes &&
            phaseOnePlan.CodecInputSpanBytes + targetStagePlan.CodecInputSpanBytes +
                phaseTwoPlan.CodecInputSpanBytes +
                installPlan.CodecInputSpanBytes == futureCaps.MaxCodecWorkBytes &&
            phaseOnePlan.DirectoryEntries + targetStagePlan.DirectoryEntries +
                phaseTwoPlan.DirectoryEntries +
                installPlan.DirectoryEntries == futureCaps.MaxDirectoryEntries &&
            phaseOnePlan.DirectoryRecordBytes + targetStagePlan.DirectoryRecordBytes +
                phaseTwoPlan.DirectoryRecordBytes +
                installPlan.DirectoryRecordBytes == futureCaps.MaxDirectoryRecordBytes &&
            phaseOnePlan.DirectoryQueryCalls + targetStagePlan.DirectoryQueryCalls +
                phaseTwoPlan.DirectoryQueryCalls +
                installPlan.DirectoryQueryCalls == futureCaps.MaxDirectoryQueryCalls &&
            phaseOnePlan.DirectoryQueryBufferBytes + targetStagePlan.DirectoryQueryBufferBytes +
                phaseTwoPlan.DirectoryQueryBufferBytes +
                installPlan.DirectoryQueryBufferBytes ==
                    futureCaps.MaxDirectoryQueryBufferBytes &&
            phaseOnePlan.StreamMetadataQueryCalls + targetStagePlan.StreamMetadataQueryCalls +
                phaseTwoPlan.StreamMetadataQueryCalls +
                installPlan.StreamMetadataQueryCalls ==
                    futureCaps.MaxStreamMetadataQueryCalls &&
            phaseOnePlan.StreamMetadataQueryBytes + targetStagePlan.StreamMetadataQueryBytes +
                phaseTwoPlan.StreamMetadataQueryBytes +
                installPlan.StreamMetadataQueryBytes ==
                    futureCaps.MaxStreamMetadataQueryBytes &&
            phaseOnePlan.AdditionalRetainedHandles + targetStagePlan.AdditionalRetainedHandles +
                phaseTwoPlan.AdditionalRetainedHandles +
                installPlan.AdditionalRetainedHandles ==
                    futureCaps.MaxAdditionalRetainedHandles &&
            phaseOnePlan.AdditionalConcurrentHandles <=
                futureCaps.MaxAdditionalConcurrentHandles &&
            phaseOnePlan.AdditionalRetainedHandles +
                targetStagePlan.AdditionalConcurrentHandles <=
                    futureCaps.MaxAdditionalConcurrentHandles &&
            retainedBeforePhaseTwo + phaseTwoPlan.AdditionalConcurrentHandles <=
                    futureCaps.MaxAdditionalConcurrentHandles &&
            retainedBeforeInstall + installPlan.AdditionalConcurrentHandles <=
                    futureCaps.MaxAdditionalConcurrentHandles &&
            phaseOnePlan.MetadataTextBytes + targetStagePlan.MetadataTextBytes +
                phaseTwoPlan.MetadataTextBytes +
                installPlan.MetadataTextBytes == futureCaps.MaxMetadataTextBytes;
        const bool planIntentValid = !trace.ExpectPhaseOnePublication ||
            (view.ProtocolResourcePlan.IntentRecordEncodedBytes == view.IntentRecordBytes.size() &&
                view.ProtocolResourcePlan.ProspectiveStageRecordEncodedBytes > 0 &&
                view.ProtocolResourcePlan.ProspectivePairEncodedBytes ==
                    view.ProtocolResourcePlan.IntentRecordEncodedBytes +
                        view.ProtocolResourcePlan.ProspectiveStageRecordEncodedBytes &&
                (view.ProtocolResourcePlan.LaterPhaseBudgetsProvisional ==
                    !trace.ExpectDestinationInstallation) &&
                view.ProtocolResourcePlan.PhaseOnePublication.JournalTransferBytes ==
                    4ull * view.IntentRecordBytes.size() &&
                view.ProtocolResourcePlan.PhaseOnePublication.AdditionalRetainedHandles == 1 &&
                view.ProtocolResourcePlan.PhaseOnePublication.StreamMetadataQueryCalls == 3 &&
                view.ProtocolResourcePlan.ProtocolJournalTransferCeiling ==
                    view.FutureProtocolCaps.MaxJournalTransferBytes);
        const bool stageDigestValid =
            view.StageRecordFullDigestAvailable == phaseTwoOrLater;
        const bool planStageValid = !trace.ExpectTargetStageCreation ||
            (targetStagePlan.TargetTransferBytes ==
                    3ull * trace.ExpectedDesiredBytes.size() &&
                 targetStagePlan.JournalTransferBytes ==
                    2ull * view.IntentRecordBytes.size() &&
                 targetStagePlan.DirectoryEntries ==
                    trace.ExpectedTargetStageDirectoryEntries &&
                 targetStagePlan.DirectoryRecordBytes ==
                    trace.ExpectedTargetStageDirectoryRecordBytes &&
                 targetStagePlan.DirectoryQueryCalls ==
                    trace.ExpectedTargetStageDirectoryQueries &&
                 targetStagePlan.StreamMetadataQueryCalls == 8 &&
                 targetStagePlan.AdditionalConcurrentHandles == 8 &&
                 targetStagePlan.AdditionalRetainedHandles == 1);
        const bool phaseTwoTargetBudgetValid = phaseTwoPlan.TargetTransferBytes ==
                    (trace.ExpectStageRecordPublication ? 3ull : 2ull) *
                        trace.ExpectedDesiredBytes.size();
        const bool phaseTwoStreamsValid = phaseTwoPlan.StreamMetadataQueryCalls ==
            (trace.ExpectStageRecordPublication ? 19u : 3u);
        const std::size_t plannedStageRecordBytes = phaseTwo
            ? view.StageRecordBytes.size()
            : view.ProtocolResourcePlan.ProspectiveStageRecordEncodedBytes;
        const bool phaseTwoCodecValid = !trace.ExpectStageRecordPublication ||
            phaseTwoPlan.CodecInputSpanBytes ==
                3ull * view.IntentRecordBytes.size() +
                    4ull * plannedStageRecordBytes;
        const bool phaseTwoScopeValid = phaseTwoPlan.FullScopeScanBytes ==
            (trace.ExpectStageRecordPublication
                ? view.ScanLimits.MaxAggregateBytes : 0u);
        const bool planPhaseTwoValid = !trace.ExpectTargetStageCreation ||
            (phaseTwoTargetBudgetValid && phaseTwoStreamsValid &&
                (!trace.ExpectStageRecordPublication || phaseTwoCodecValid) &&
                phaseTwoScopeValid);
        const std::uint64_t recordPairBytes = view.IntentRecordBytes.size() +
            (view.StageRecordBytes.empty()
                ? view.ProtocolResourcePlan.ProspectiveStageRecordEncodedBytes
                : view.StageRecordBytes.size());
        unsigned destinationPlanFailureMask = 0;
        if (view.ProtocolResourcePlan.LaterPhaseBudgetsProvisional ||
            destinationPlan.FullScopeScanBytes != view.ScanLimits.MaxAggregateBytes)
            destinationPlanFailureMask |= 1u;
        if (destinationPlan.JournalTransferBytes != 2ull * recordPairBytes)
            destinationPlanFailureMask |= 2u;
        if (destinationPlan.TargetTransferBytes !=
            3ull * trace.ExpectedDesiredBytes.size()) destinationPlanFailureMask |= 4u;
        if (destinationPlan.CodecInputSpanBytes != 2ull * recordPairBytes)
            destinationPlanFailureMask |= 8u;
        if (destinationPlan.DirectoryEntries != 12u *
            view.ProtocolResourcePlan.PhaseOnePublication.DirectoryEntries / 15u)
            destinationPlanFailureMask |= 16u;
        if (destinationPlan.DirectoryRecordBytes != 12u *
            view.ProtocolResourcePlan.PhaseOnePublication.DirectoryRecordBytes / 15u)
            destinationPlanFailureMask |= 32u;
        if (destinationPlan.DirectoryQueryCalls != 12u * 320u)
            destinationPlanFailureMask |= 64u;
        if (destinationPlan.DirectoryQueryBufferBytes !=
            destinationPlan.DirectoryQueryCalls * 64u * 1024u)
            destinationPlanFailureMask |= 128u;
        if (destinationPlan.StreamMetadataQueryCalls != 15u)
            destinationPlanFailureMask |= 512u;
        if (destinationPlan.StreamMetadataQueryBytes != 15u * 8u * 1024u)
            destinationPlanFailureMask |= 1024u;
        if (destinationPlan.AdditionalConcurrentHandles != 8u)
            destinationPlanFailureMask |= 2048u;
        if (destinationPlan.AdditionalRetainedHandles != 0u)
            destinationPlanFailureMask |= 4096u;
        if (destinationPlan.MetadataTextBytes != 4'096u)
            destinationPlanFailureMask |= 8192u;
        if (destinationPlan.JournalTransferBytes > installPlan.JournalTransferBytes ||
            destinationPlan.TargetTransferBytes > installPlan.TargetTransferBytes ||
            destinationPlan.CodecInputSpanBytes > installPlan.CodecInputSpanBytes ||
            destinationPlan.DirectoryEntries > installPlan.DirectoryEntries ||
            destinationPlan.DirectoryRecordBytes > installPlan.DirectoryRecordBytes ||
            destinationPlan.DirectoryQueryCalls > installPlan.DirectoryQueryCalls ||
            destinationPlan.DirectoryQueryBufferBytes > installPlan.DirectoryQueryBufferBytes ||
            destinationPlan.StreamMetadataQueryCalls > installPlan.StreamMetadataQueryCalls ||
            destinationPlan.StreamMetadataQueryBytes > installPlan.StreamMetadataQueryBytes ||
            destinationPlan.MetadataTextBytes > installPlan.MetadataTextBytes ||
            view.FutureProtocolCaps.MaxPreInstallScopeScanBytes <
                view.ScanLimits.MaxAggregateBytes)
            destinationPlanFailureMask |= 256u;
        trace.DestinationPlanFailureMask |= destinationPlanFailureMask;
        const bool destinationPlanValid = !trace.ExpectDestinationInstallation ||
            (!view.ProtocolResourcePlan.LaterPhaseBudgetsProvisional &&
                destinationPlan.FullScopeScanBytes == view.ScanLimits.MaxAggregateBytes &&
                destinationPlan.JournalTransferBytes == 2ull * recordPairBytes &&
                destinationPlan.TargetTransferBytes ==
                    3ull * trace.ExpectedDesiredBytes.size() &&
                destinationPlan.CodecInputSpanBytes == 2ull * recordPairBytes &&
                destinationPlan.DirectoryEntries == 12u *
                    view.ProtocolResourcePlan.PhaseOnePublication.DirectoryEntries /
                        15u &&
                destinationPlan.DirectoryRecordBytes == 12u *
                    view.ProtocolResourcePlan.PhaseOnePublication.DirectoryRecordBytes /
                        15u &&
                destinationPlan.DirectoryQueryCalls == 12u * 320u &&
                destinationPlan.DirectoryQueryBufferBytes ==
                    destinationPlan.DirectoryQueryCalls * 64u * 1024u &&
                destinationPlan.StreamMetadataQueryCalls == 15u &&
                destinationPlan.StreamMetadataQueryBytes == 15u * 8u * 1024u &&
                destinationPlan.AdditionalConcurrentHandles == 8u &&
                destinationPlan.AdditionalRetainedHandles == 0u &&
                destinationPlan.MetadataTextBytes == 4'096u &&
                destinationPlan.JournalTransferBytes <= installPlan.JournalTransferBytes &&
                destinationPlan.TargetTransferBytes <= installPlan.TargetTransferBytes &&
                destinationPlan.CodecInputSpanBytes <= installPlan.CodecInputSpanBytes &&
                destinationPlan.DirectoryEntries <= installPlan.DirectoryEntries &&
                destinationPlan.DirectoryRecordBytes <= installPlan.DirectoryRecordBytes &&
                destinationPlan.DirectoryQueryCalls <= installPlan.DirectoryQueryCalls &&
                destinationPlan.DirectoryQueryBufferBytes <=
                    installPlan.DirectoryQueryBufferBytes &&
                destinationPlan.StreamMetadataQueryCalls <=
                    installPlan.StreamMetadataQueryCalls &&
                destinationPlan.StreamMetadataQueryBytes <=
                    installPlan.StreamMetadataQueryBytes &&
                destinationPlan.MetadataTextBytes <= installPlan.MetadataTextBytes &&
                view.FutureProtocolCaps.MaxPreInstallScopeScanBytes >=
                    view.ScanLimits.MaxAggregateBytes);
        unsigned planFailureMask = 0;
        if (!planIntentValid) planFailureMask |= 1u;
        if (!stageDigestValid) planFailureMask |= 2u;
        if (!planStageValid) planFailureMask |= 4u;
        if (!planPhaseTwoValid) planFailureMask |= 8u;
        if (!destinationPlanValid) planFailureMask |= 16u;
        if (trace.ExpectPhaseOnePublication && !resourcePlanTotalsValid)
            planFailureMask |= 32u;
        if (view.DetailedFutureResourcePlanAvailable != trace.ExpectPhaseOnePublication ||
            view.ProtocolResourcePlan.Ready != trace.ExpectPhaseOnePublication)
            planFailureMask |= 64u;
        planFailureMask |= destinationPlanFailureMask << 8u;
        const bool planValid =
            view.DetailedFutureResourcePlanAvailable == trace.ExpectPhaseOnePublication &&
            view.ProtocolResourcePlan.Ready == trace.ExpectPhaseOnePublication &&
            planIntentValid && stageDigestValid && planStageValid && planPhaseTwoValid &&
            destinationPlanValid &&
            (!trace.ExpectPhaseOnePublication || resourcePlanTotalsValid);
        bool phaseTwoRecordValid = !phaseTwoOrLater;
        if (phaseTwoOrLater)
        {
            auto intent = CreationRecoveryCodec{}.DecodeIntent(
                view.IntentRecordBytes, view.CodecLimits);
            auto stage = CreationRecoveryCodec{}.DecodeStageRecord(
                view.StageRecordBytes, view.CodecLimits);
            if (intent.Succeeded() && stage.Succeeded())
            {
                auto pair = CreationRecoveryCodec{}.ValidatePair(
                    *intent.Record, *stage.Record, view.CodecLimits);
                phaseTwoRecordValid = pair.Succeeded() &&
                    stage.Record->OperationId() == view.OperationId &&
                    stage.Record->FullEncodedBlake3() ==
                        view.StageRecordFullEncodedBlake3 &&
                    stage.Record->PayloadIntegrityBlake3() ==
                        view.StageRecordPayloadIntegrityBlake3;
            }
        }
        trace.ViewValid = trace.ViewValid && coreValid && directoryIdentityValid &&
            locatorValid && operationLimitsValid && approvalMetadataValid && planValid &&
            phaseTwoRecordValid;
        if (!coreValid) trace.ValidationFailureMask |= 1u;
        trace.ValidationFailureMask |= coreFailureMask << 8u;
        if (!directoryIdentityValid) trace.ValidationFailureMask |= 2u;
        if (!locatorValid) trace.ValidationFailureMask |= 4u;
        if (!operationLimitsValid) trace.ValidationFailureMask |= 8u;
        if (!approvalMetadataValid) trace.ValidationFailureMask |= 16u;
        if (!planValid) trace.ValidationFailureMask |= 32u;
        trace.ValidationFailureMask |= planFailureMask << 16u;
        if (!phaseTwoRecordValid) trace.ValidationFailureMask |= 64u;
        if (phaseOne)
            trace.LastPlan = view.ProtocolResourcePlan;
        if (step == 1)
            trace.ApprovalMetadataTextBytesSeen = view.ApprovalMetadataTextBytesAccounted;
        else
            trace.ViewValid = trace.ViewValid && trace.ApprovalMetadataTextBytesSeen ==
                view.ApprovalMetadataTextBytesAccounted;
        ++trace.Next;
        if (step == 1 && trace.MutateCallerInputs)
        {
            *trace.CallerRoot = trace.AlternateRoot;
            *trace.CallerSelectedPath = "different.bin";
            trace.CallerLimits->Binding.MaxDirectoryBytesPerPass = 1;
            trace.CallerLimits->FutureProtocol.MaxJournalTransferBytes = 0;
            std::error_code error;
            std::filesystem::rename(trace.Workspace / "src",
                trace.Workspace / "src-moved", error);
            trace.ParentRenameDeniedWhilePinned = static_cast<bool>(error);
        }
        if (step == 1 && trace.MutateCallbackSet && trace.CallerCallbacks != nullptr)
        {
            trace.CallerCallbacks->SelectedFile = nullptr;
            trace.CallerCallbacks->PublicationProtocol = UnexpectedApprovalCallback;
            trace.CallerCallbacks->Context = nullptr;
        }
        if (step == 1 && trace.MutateHookSet && trace.CallerHooks != nullptr)
        {
            trace.CallerHooks->AfterApprovalsBeforeRescan = nullptr;
            trace.CallerHooks->AfterSecondScanBeforeFinalProbe = UnexpectedSessionHook;
        }
        if (step == 1 && trace.ReplaceReviewOnFirstApproval &&
            trace.CallerReview != nullptr && trace.ReplacementReview != nullptr)
            *trace.CallerReview = std::move(*trace.ReplacementReview);
        if (step == 1 && trace.MoveReviewEvidenceOnFirstApproval &&
            trace.CallerReview != nullptr)
        {
            auto movedReview = std::move(*trace.CallerReview);
            static_cast<void>(movedReview);
        }
        const int lastApproval = trace.ExpectDestinationInstallation ? 6 :
            trace.ExpectStageRecordPublication ? 5 :
            trace.ExpectPhaseOnePublication ? 4 : 3;
        if (step == lastApproval && trace.AddDestinationAfterApprovals)
            WriteBytes(trace.Workspace / "src" / "new.bin", "appeared");
        if (step == lastApproval && trace.AddScopeEntryAfterApprovals)
            WriteBytes(trace.Workspace / "late.txt", "scope drift");
        if (step == lastApproval && trace.AddUnexpectedProtectedArtifactAfterApprovals)
            WriteBytes(trace.Workspace / "late.bfjournal", "unexpected protected artifact");
        if (step == lastApproval && trace.AddIntentTemporaryAfterApproval)
            WriteBytes(trace.Workspace / ".bootstrapforge" / "journals" /
                ".bf-journal-publish-stage-0-0.tmp", "competitor");
        if (trace.ThrowStep == step) throw std::runtime_error("approval fixture exception");
        return trace.DenyStep != step;
    }

    bool ApproveBatch(const CreationApprovalRequestView& view, void* context)
    { return RecordApproval(view, *static_cast<ApprovalTrace*>(context), 1); }
    bool ApproveSelected(const CreationApprovalRequestView& view, void* context)
    { return RecordApproval(view, *static_cast<ApprovalTrace*>(context), 2); }
    bool ApprovePublicationProtocol(const CreationApprovalRequestView& view, void* context)
    { return RecordApproval(view, *static_cast<ApprovalTrace*>(context), 3); }
    bool ApproveIntentPublication(const CreationApprovalRequestView& view, void* context)
    { return RecordApproval(view, *static_cast<ApprovalTrace*>(context), 4); }
    bool ApproveStagePublication(const CreationApprovalRequestView& view, void* context)
    { return RecordApproval(view, *static_cast<ApprovalTrace*>(context), 5); }
    bool ApproveDestinationInstallation(const CreationApprovalRequestView& view, void* context)
    { return RecordApproval(view, *static_cast<ApprovalTrace*>(context), 6); }

    void CreateLeafAfterSecondApprovalScan(const std::filesystem::path& root, void* context)
    {
        auto& trace = *static_cast<ApprovalTrace*>(context);
        if (trace.AddDestinationAfterSecondScan)
            WriteBytes(root / "src" / "new.bin", "late leaf");
    }

    void CreateDestinationAtInstallRename(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / "src" / "new.bin", "competing fixture");
    }

    void ThrowAfterDestinationInstallRename(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture interruption after destination rename");
    }

    void AddTemporaryAfterInstalledReadback(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / ".bootstrapforge" / "journals" /
            ".bf-journal-publish-stage-0-1.tmp", "late temp artifact");
    }

    void AddFormerTargetStageLeafAfterInstalledReadback(
        const std::filesystem::path& root, void*)
    {
        WriteBytes(root / "src" / ".bf-journal-stage-0-0.tmp",
            "unowned replacement at former stage name");
    }

    void VerifyDestinationWriterAndRenameDenied(
        const std::filesystem::path& root, void* context)
    {
        auto& trace = *static_cast<ApprovalTrace*>(context);
        const auto target = root / std::filesystem::path(trace.ExpectedRelativePath);
        std::ofstream writer(target, std::ios::binary | std::ios::app);
        trace.DestinationWriteDeniedWhilePinned = !writer.is_open();
        writer.close();

        const auto moved = target.parent_path() /
            (target.filename().string() + ".private-pin-probe");
        std::error_code error;
        std::filesystem::rename(target, moved, error);
        trace.DestinationRenameDeniedWhilePinned = static_cast<bool>(error);
        if (!error)
        {
            error.clear();
            std::filesystem::rename(moved, target, error);
            if (error)
                trace.DestinationRenameDeniedWhilePinned = false;
        }
    }

    void ThrowAfterDestinationFinalReadback(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture interruption after final destination readback");
    }

    void CountBeforeApprovalRescan(const std::filesystem::path&, void* context)
    {
        ++static_cast<ApprovalTrace*>(context)->BeforeRescanHookCalls;
    }

    void ThrowAtIntentTemporaryCreated(const std::filesystem::path&, void*)
    { throw std::runtime_error("intent temp boundary fixture"); }

    void ThrowAtIntentRename(const std::filesystem::path&, void*)
    { throw std::runtime_error("intent rename boundary fixture"); }

    void AttemptJournalDirectoryRenameWhileWritable(
        const std::filesystem::path& root, void* context)
    {
        auto& trace = *static_cast<ApprovalTrace*>(context);
        if (!trace.AttemptJournalDirectoryRenameWhileWritable) return;
        const auto journalDirectory = root / ".bootstrapforge" / "journals";
        const auto movedDirectory = root / ".bootstrapforge" / "journals-rename-probe";
        std::error_code error;
        std::filesystem::rename(journalDirectory, movedDirectory, error);
        trace.JournalDirectoryRenameDeniedWhileWritable = static_cast<bool>(error);
        if (!error)
        {
            error.clear();
            std::filesystem::rename(movedDirectory, journalDirectory, error);
        }
    }

    void AttemptJournalDirectoryRenameWhilePinned(
        const std::filesystem::path& root, void* context)
    {
        auto& trace = *static_cast<ApprovalTrace*>(context);
        if (!trace.AttemptJournalDirectoryRenameWhilePinned) return;
        const auto journalDirectory = root / ".bootstrapforge" / "journals";
        const auto movedDirectory = root / ".bootstrapforge" / "journals-pin-probe";
        std::error_code error;
        std::filesystem::rename(journalDirectory, movedDirectory, error);
        trace.JournalDirectoryRenameDeniedWhilePinned = static_cast<bool>(error);
        if (!error)
        {
            error.clear();
            std::filesystem::rename(movedDirectory, journalDirectory, error);
        }
    }

    void CreateDestinationAfterIntentRename(const std::filesystem::path& root, void*)
    { WriteBytes(root / "src" / "new.bin", "late destination"); }

    void CreateTargetStageAfterIntentVerification(const std::filesystem::path& root, void*)
    { WriteBytes(root / "src" / ".bf-journal-stage-0-0.tmp", "late stage"); }

    void CreatePhaseTwoRecordAfterIntentPin(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / ".bootstrapforge" / "journals" /
            "create-stage-0.bfjournal", "late phase two record");
    }

    void CreateDestinationAfterStageRecordPin(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / "src" / "new.bin", "late destination after phase two");
    }

    void CreateDestinationAfterStageRecordFinalReadback(
        const std::filesystem::path& root, void*)
    {
        WriteBytes(root / "src" / "new.bin", "late destination after final readback");
    }

    void CreatePhaseTwoTemporaryAfterFinalReadback(
        const std::filesystem::path& root, void*)
    {
        WriteBytes(root / ".bootstrapforge" / "journals" /
            ".bf-journal-publish-stage-0-1.tmp", "late phase two temp");
    }

    void ThrowAtStageRecordTemporaryCreated(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture interruption at phase-two temporary create");
    }

    void ThrowAtStageRecordRename(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture interruption after phase-two rename");
    }

    void ThrowAtStageRecordPinned(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture interruption after phase-two pin");
    }

    void CreateIntentTemporaryAfterIntentPin(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / ".bootstrapforge" / "journals" /
            ".bf-journal-publish-stage-0-0.tmp", "late publication temp");
    }

    void ThrowAtTargetStageBoundary(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture interruption at target-stage boundary");
    }

    void AttemptTargetStageAndDestinationWrites(
        const std::filesystem::path& root, void* context)
    {
        auto& state = *static_cast<ApprovalTrace*>(context);
        std::ofstream stage(root / "src" / ".bf-journal-stage-0-0.tmp",
            std::ios::binary | std::ios::app);
        state.TargetStageWriteDenied = !stage;
        if (stage) stage << "must-not-append";
        std::ofstream destination(root / "src" / "new.bin",
            std::ios::binary | std::ios::trunc);
        state.CompetingDestinationCreated = static_cast<bool>(destination);
        if (destination) destination << "competing fixture";
    }

    void CreateIntentCollisionAfterFlush(const std::filesystem::path& root, void*)
    {
        WriteBytes(root / ".bootstrapforge" / "journals" /
            "create-intent-0.bfjournal", "competitor-record");
    }

    void CreateReservedStageLeafAfterInitialScan(
        const std::filesystem::path& root, void* context)
    {
        auto& trace = *static_cast<ApprovalTrace*>(context);
        if (trace.AddReservedStageLeafAfterInitialScan)
            WriteBytes(root / "src" / ".bf-journal-stage-16-0.tmp", "occupied stage leaf");
    }

    CreationApprovalCallbacks MakeApprovalCallbacks(ApprovalTrace& trace)
    {
        return {ApproveBatch, ApproveSelected, ApprovePublicationProtocol, &trace};
    }

    CreationApprovalCallbacks MakePhaseOnePublicationCallbacks(ApprovalTrace& trace)
    {
        auto callbacks = MakeApprovalCallbacks(trace);
        callbacks.IntentPublication = ApproveIntentPublication;
        trace.ExpectPhaseOnePublication = true;
        return callbacks;
    }

    CreationApprovalCallbacks MakeStageRecordPublicationCallbacks(ApprovalTrace& trace)
    {
        auto callbacks = MakePhaseOnePublicationCallbacks(trace);
        callbacks.StagePublication = ApproveStagePublication;
        trace.ExpectStageRecordPublication = true;
        return callbacks;
    }

    CreationApprovalCallbacks MakeDestinationInstallationCallbacks(ApprovalTrace& trace)
    {
        auto callbacks = MakeStageRecordPublicationCallbacks(trace);
        callbacks.DestinationInstallation = ApproveDestinationInstallation;
        trace.ExpectTargetStageCreation = true;
        trace.ExpectDestinationInstallation = true;
        trace.ExpectedOperationScanBytes = 1024ull * 1024u * 1024u;
        return callbacks;
    }

    void PrepareApprovalWorkspace(const std::filesystem::path& root)
    {
        std::filesystem::create_directories(root / ".bootstrapforge" / "journals");
        std::filesystem::create_directory(root / "src");
    }

    CreationApprovalSessionLimits StageRecordPublicationLimits()
    {
        CreationApprovalSessionLimits limits;
        limits.Binding.MaxDirectoryEntriesPerPass = 6'200;
        limits.Binding.MaxDirectoryBytesPerPass = 24u * 1024u * 1024u;
        limits.Binding.MaxDirectoryQueryCallsPerPass = 380;
        constexpr std::size_t totalNativeListingPasses = 11 + 4 + 15 + 30 + 24;
        limits.MaxAggregateDirectoryEntries =
            totalNativeListingPasses * limits.Binding.MaxDirectoryEntriesPerPass;
        limits.MaxAggregateDirectoryRecordBytes =
            totalNativeListingPasses * limits.Binding.MaxDirectoryBytesPerPass;
        limits.MaxAggregateDirectoryQueryCalls =
            totalNativeListingPasses * limits.Binding.MaxDirectoryQueryCallsPerPass;
        limits.MaxAggregateDirectoryQueryBufferBytes =
            limits.MaxAggregateDirectoryQueryCalls * 64u * 1024u;
        limits.MaxAggregateScanBytes = 768ull * 1024u * 1024u;
        limits.FutureProtocol.MaxPostStageScopeScanBytes = 256ull * 1024u * 1024u;
        return limits;
    }

    CreationApprovalSessionLimits DestinationInstallationLimits()
    {
        auto limits = StageRecordPublicationLimits();
        limits.Binding.MaxDirectoryEntriesPerPass = 5'400;
        limits.Binding.MaxDirectoryBytesPerPass = 21u * 1024u * 1024u;
        limits.Binding.MaxDirectoryQueryCallsPerPass = 320;
        limits.Binding.MaxDiagnostics = 16;
        constexpr std::size_t totalNativeListingPasses = 11 + 4 + 15 + 30 + 24 + 12;
        limits.MaxAggregateDirectoryEntries =
            totalNativeListingPasses * limits.Binding.MaxDirectoryEntriesPerPass;
        limits.MaxAggregateDirectoryRecordBytes =
            totalNativeListingPasses * limits.Binding.MaxDirectoryBytesPerPass;
        limits.MaxAggregateDirectoryQueryCalls =
            totalNativeListingPasses * limits.Binding.MaxDirectoryQueryCallsPerPass;
        limits.MaxAggregateDirectoryQueryBufferBytes =
            limits.MaxAggregateDirectoryQueryCalls * 64u * 1024u;
        limits.MaxAggregateScanBytes = 1024ull * 1024u * 1024u;
        limits.FutureProtocol.MaxPreInstallScopeScanBytes = 256ull * 1024u * 1024u;
        constexpr std::size_t plannedProtocolListingPasses = 15 + 30 + 24 + 12;
        limits.FutureProtocol.MaxDirectoryEntries =
            plannedProtocolListingPasses * limits.Binding.MaxDirectoryEntriesPerPass;
        limits.FutureProtocol.MaxDirectoryRecordBytes =
            plannedProtocolListingPasses * limits.Binding.MaxDirectoryBytesPerPass;
        limits.FutureProtocol.MaxDirectoryQueryCalls =
            plannedProtocolListingPasses * limits.Binding.MaxDirectoryQueryCallsPerPass;
        limits.FutureProtocol.MaxDirectoryQueryBufferBytes =
            limits.FutureProtocol.MaxDirectoryQueryCalls * 64u * 1024u;
        limits.FutureProtocol.MaxStreamMetadataQueryCalls = 45;
        limits.FutureProtocol.MaxStreamMetadataQueryBytes = 45u * 8u * 1024u;
        limits.FutureProtocol.MaxAdditionalConcurrentHandles = 11;
        limits.FutureProtocol.MaxAdditionalRetainedHandles = 3;
        limits.FutureProtocol.MaxMetadataTextBytes = 16u * 1024u;
        return limits;
    }

    void TestRetainedApprovalSessionSuccessAndRelease()
    {
        TempRoot root;
        PrepareApprovalWorkspace(root.Path());
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        auto callerRoot = root.Path();
        std::string selected = "src/new.bin";
        CreationApprovalSessionLimits limits;
        ApprovalTrace trace;
        trace.Workspace = root.Path();
        trace.CallerRoot = &callerRoot;
        trace.CallerSelectedPath = &selected;
        trace.CallerLimits = &limits;
        trace.MutateCallerInputs = true;
        trace.MutateCallbackSet = true;
        trace.ExpectedFutureCaps = limits.FutureProtocol;
        trace.ExpectedApprovalMetadataCap = limits.MaxApprovalMetadataTextBytes;
        trace.AlternateRoot = root.Path().parent_path() / "not-the-approved-root";
        auto callbacks = MakeApprovalCallbacks(trace);
        trace.CallerCallbacks = &callbacks;
        UnexpectedApprovalCallbackCalls.store(0);
        CreationApprovalSessionTestHooks hooks;
        hooks.AfterApprovalsBeforeRescan = CountBeforeApprovalRescan;
        hooks.AfterSecondScanBeforeFinalProbe = nullptr;
        trace.CallerHooks = &hooks;
        trace.MutateHookSet = true;
        UnexpectedSessionHookCalls.store(0);
        const auto summary = LiveExactFileCreationIntentTestAccess::Coordinate(
            LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
            callerRoot, selected, 0, limits, callbacks, &hooks);
        Require(summary.Status == CreationApprovalSessionStatus::Ready &&
            summary.Reason == CreationApprovalSessionReason::None &&
            summary.AllApprovalsGranted && summary.SecondFullScanMatched &&
            summary.DestinationAbsentAtFinalProbe && summary.NativeHandlesReleased &&
            summary.NativePinsHeldAtPrivateContinuationBoundary &&
            !summary.IsExecutionAuthority && !summary.JournalOrStageWasWritten &&
            summary.OperationId == 0 && trace.Next == 4 && trace.ViewValid &&
            trace.ParentRenameDeniedWhilePinned &&
            UnexpectedApprovalCallbackCalls.load() == 0 && trace.BeforeRescanHookCalls == 1 &&
            UnexpectedSessionHookCalls.load() == 0 &&
            summary.SecondBindingAttemptStarted &&
            summary.ApprovedFutureCapsRetainedAtPrivateContinuationBoundary,
            "approval-bound revalidation should preserve the pinned session and all exact review data");
        Require(summary.ScanBytesObserved <= summary.ScanBytesReserved &&
            summary.DirectoryEntriesObserved <= summary.DirectoryEntriesReserved &&
            summary.DirectoryRecordBytesObserved <= summary.DirectoryRecordBytesReserved &&
            summary.DirectoryQueryCallsObserved <= summary.DirectoryQueryCallsReserved &&
            summary.DirectoryQueryBufferBytesProvided <=
                summary.DirectoryQueryBufferBytesReserved &&
            summary.NativeNameProbesObserved == 11 &&
            summary.NativeNameProbesReserved == 11 &&
            summary.ApprovalMetadataTextBytesAccounted ==
                trace.ApprovalMetadataTextBytesSeen &&
            summary.ApprovalMetadataTextBytesAccounted > 0,
            "the two scans and final native probes must remain within preflight reservations (absence=" +
                std::to_string(summary.NativeNameProbesObserved) + ", reserved=" +
                std::to_string(summary.NativeNameProbesReserved) + ")");
        Require(callerRoot == trace.AlternateRoot && selected == "different.bin" &&
            !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
            !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                "create-intent-0.bfjournal") &&
            !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                "create-stage-0.bfjournal") &&
            !std::filesystem::exists(root.Path() / "src" / ".bf-journal-stage-0-0.tmp"),
            "the private coordinator must not write a target, record, or stage");
        Require(TryRename(root.Path() / "src", root.Path() / "src-after-return") &&
            TryRename(root.Path() / "src-after-return", root.Path() / "src"),
            "all native handles must be released before the private summary returns");
    }

    void TestPhaseOneIntentPublicationAndProtocolPlan()
    {
        TempRoot root;
        PrepareApprovalWorkspace(root.Path());
        const std::string desired("a\0b", 3);
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", desired)}));
        CreationApprovalSessionLimits limits;
        ApprovalTrace trace;
        trace.Workspace = root.Path();
        trace.ExpectedFutureCaps = limits.FutureProtocol;
        trace.ExpectedDesiredBytes = desired;
        auto callbacks = MakePhaseOnePublicationCallbacks(trace);
        trace.AttemptJournalDirectoryRenameWhileWritable = true;
        trace.AttemptJournalDirectoryRenameWhilePinned = true;
        CreationApprovalSessionTestHooks hooks;
        hooks.AfterIntentJournalTemporaryCreated =
            AttemptJournalDirectoryRenameWhileWritable;
        hooks.AfterIntentJournalPinned = AttemptJournalDirectoryRenameWhilePinned;
        const auto summary = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
            LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
            root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
        const auto journalPath = root.Path() / ".bootstrapforge" / "journals" /
            "create-intent-0.bfjournal";
        const auto intentTempPath = root.Path() / ".bootstrapforge" / "journals" /
            ".bf-journal-publish-stage-0-0.tmp";
        const auto targetStagePath = root.Path() / "src" / ".bf-journal-stage-0-0.tmp";
        const auto stageRecordPath = root.Path() / ".bootstrapforge" / "journals" /
            "create-stage-0.bfjournal";
        Require(summary.Status == CreationApprovalSessionStatus::Ready &&
            summary.Reason == CreationApprovalSessionReason::None &&
            summary.AllApprovalsGranted && summary.IntentPublicationApprovalCalls == 1 &&
            summary.BatchApprovalCalls == 1 && summary.SelectedFileApprovalCalls == 1 &&
            summary.PublicationProtocolApprovalCalls == 1 && trace.Next == 5 && trace.ViewValid &&
            trace.LastPlan.Ready && summary.ProtocolResourcePlan.Ready &&
            trace.LastPlan.IntentRecordEncodedBytes == trace.LastPlan.ProspectivePairEncodedBytes -
                trace.LastPlan.ProspectiveStageRecordEncodedBytes &&
            summary.IntentJournalTemporaryCreated && summary.IntentJournalTemporaryWriteStarted &&
            summary.IntentJournalTemporaryFlushed && summary.IntentJournalRenameAttempted &&
            summary.IntentJournalRenameSucceeded && summary.IntentJournalPublished &&
            summary.IntentJournalContentVerified && summary.IntentJournalPinnedForContinuation &&
            summary.IntentJournalFinalVerificationAttempted &&
            summary.IntentJournalFinalVerificationSucceeded &&
            summary.FinalContinuationVerificationAttempted &&
            summary.FinalContinuationVerificationSucceeded &&
            summary.DestinationAbsentAtFinalProbe &&
            !summary.IntentJournalPublicationUncertain &&
            !summary.IntentJournalTemporaryResidualPossible &&
            summary.NativePinsHeldAtPrivateContinuationBoundary && summary.NativeHandlesReleased &&
            trace.JournalDirectoryRenameDeniedWhileWritable &&
            trace.JournalDirectoryRenameDeniedWhilePinned &&
            summary.ProtocolResourcePlan.PhaseOnePublication.AdditionalConcurrentHandles == 8 &&
            !summary.IsExecutionAuthority && summary.JournalOrStageWasWritten &&
            summary.NativeNameProbesReserved == 26 &&
            summary.NativeNameProbesObserved == 26 &&
            summary.IntentJournalTransferBytesReserved ==
                4ull * trace.LastPlan.IntentRecordEncodedBytes &&
            summary.IntentJournalWriteBytesObserved == trace.LastPlan.IntentRecordEncodedBytes &&
            summary.IntentJournalReadBytesObserved ==
                3ull * trace.LastPlan.IntentRecordEncodedBytes &&
            summary.IntentJournalStreamMetadataQueriesReserved == 3 &&
            summary.IntentJournalStreamMetadataQueriesObserved == 3 &&
            summary.IntentJournalStreamMetadataBytesReserved == 3u * 8u * 1024u &&
            summary.IntentJournalStreamMetadataBytesParsed > 0 &&
            summary.IntentJournalStreamMetadataBytesParsed <=
                summary.IntentJournalStreamMetadataBytesReserved &&
            std::filesystem::exists(journalPath) && !std::filesystem::exists(intentTempPath) &&
            !std::filesystem::exists(targetStagePath) && !std::filesystem::exists(stageRecordPath) &&
            !std::filesystem::exists(root.Path() / "src" / "new.bin"),
            "phase one must publish and pin the exact intent while leaving target and phase two absent (status=" +
                std::to_string(static_cast<int>(summary.Status)) + ", reason=" +
                std::to_string(static_cast<int>(summary.Reason)) + ", names=" +
                std::to_string(summary.NativeNameProbesObserved) + "/" +
                std::to_string(summary.NativeNameProbesReserved) + ", p1Final=" +
                std::to_string(summary.IntentJournalFinalVerificationSucceeded) + ", continuation=" +
                std::to_string(summary.FinalContinuationVerificationSucceeded) + ", view=" +
                std::to_string(trace.ViewValid) + ", validationMask=" +
                std::to_string(trace.ValidationFailureMask) + ", planMask=" +
                std::to_string(trace.DestinationPlanFailureMask) + ")");
        const auto inspected = RecoveryJournalStore{}.InspectCreationRecovery(root.Path(), 0);
        Require(inspected.Status() == CreationRecoveryInspectionStatus::Complete &&
            inspected.Conclusion() == CreationRecoveryConclusion::IntentOnlyNoObjectsObserved &&
            inspected.FinalVerificationPassed(),
            "the read-only inspector must observe the exact published intent and absent objects");
        Require(summary.ScanBytesObserved <= summary.ScanBytesReserved &&
            summary.DirectoryEntriesObserved <= summary.DirectoryEntriesReserved &&
            summary.DirectoryRecordBytesObserved <= summary.DirectoryRecordBytesReserved &&
            summary.DirectoryQueryCallsObserved <= summary.DirectoryQueryCallsReserved &&
            summary.DirectoryQueryBufferBytesProvided <=
                summary.DirectoryQueryBufferBytesReserved &&
            summary.IntentJournalWriteBytesObserved <=
                summary.IntentJournalTransferBytesReserved &&
            summary.IntentJournalReadBytesObserved <=
                summary.IntentJournalTransferBytesReserved,
            "actual phase-one transfer and scan work must stay within the preapproved reservations");
        const auto& phaseOne = trace.LastPlan.PhaseOnePublication;
        const auto& phaseTwo = trace.LastPlan.PhaseTwoStagePublication;
        const auto& installCeiling = trace.LastPlan.FinalInstallationCeiling;
        const auto& futureCaps = limits.FutureProtocol;
        const std::size_t priorRetained = phaseOne.AdditionalRetainedHandles +
            phaseTwo.AdditionalRetainedHandles;
        const std::size_t concurrentPeak = std::max({
            phaseOne.AdditionalConcurrentHandles,
            phaseOne.AdditionalRetainedHandles + phaseTwo.AdditionalConcurrentHandles,
            priorRetained + 4});
        Require(phaseOne.JournalTransferBytes + phaseTwo.JournalTransferBytes +
                    2 * trace.LastPlan.ProspectivePairEncodedBytes <=
                    futureCaps.MaxJournalTransferBytes &&
                phaseOne.TargetTransferBytes + phaseTwo.TargetTransferBytes +
                    2 * trace.ExpectedDesiredBytes.size() <= futureCaps.MaxTargetTransferBytes &&
                phaseOne.CodecInputSpanBytes + phaseTwo.CodecInputSpanBytes +
                    trace.LastPlan.ProspectivePairEncodedBytes +
                    trace.ExpectedDesiredBytes.size() <= futureCaps.MaxCodecWorkBytes &&
                phaseOne.DirectoryEntries + phaseTwo.DirectoryEntries +
                    2 * limits.Binding.MaxDirectoryEntriesPerPass <=
                    futureCaps.MaxDirectoryEntries &&
                phaseOne.DirectoryRecordBytes + phaseTwo.DirectoryRecordBytes +
                    2 * limits.Binding.MaxDirectoryBytesPerPass <=
                    futureCaps.MaxDirectoryRecordBytes &&
                phaseOne.DirectoryQueryCalls + phaseTwo.DirectoryQueryCalls +
                    2 * limits.Binding.MaxDirectoryQueryCallsPerPass <=
                    futureCaps.MaxDirectoryQueryCalls &&
                phaseOne.StreamMetadataQueryCalls + phaseTwo.StreamMetadataQueryCalls + 2 <=
                    futureCaps.MaxStreamMetadataQueryCalls &&
                concurrentPeak <= futureCaps.MaxAdditionalConcurrentHandles &&
                priorRetained + 1 <= futureCaps.MaxAdditionalRetainedHandles &&
                phaseOne.MetadataTextBytes + phaseTwo.MetadataTextBytes + 4'096 <=
                    futureCaps.MaxMetadataTextBytes &&
                installCeiling.JournalTransferBytes == futureCaps.MaxJournalTransferBytes -
                    phaseOne.JournalTransferBytes - phaseTwo.JournalTransferBytes &&
                installCeiling.TargetTransferBytes == futureCaps.MaxTargetTransferBytes -
                    phaseOne.TargetTransferBytes - phaseTwo.TargetTransferBytes &&
                installCeiling.CodecInputSpanBytes == futureCaps.MaxCodecWorkBytes -
                    phaseOne.CodecInputSpanBytes - phaseTwo.CodecInputSpanBytes &&
                installCeiling.DirectoryEntries == futureCaps.MaxDirectoryEntries -
                    phaseOne.DirectoryEntries - phaseTwo.DirectoryEntries &&
                installCeiling.DirectoryRecordBytes == futureCaps.MaxDirectoryRecordBytes -
                    phaseOne.DirectoryRecordBytes - phaseTwo.DirectoryRecordBytes &&
                installCeiling.DirectoryQueryCalls == futureCaps.MaxDirectoryQueryCalls -
                    phaseOne.DirectoryQueryCalls - phaseTwo.DirectoryQueryCalls &&
                installCeiling.DirectoryQueryBufferBytes ==
                    futureCaps.MaxDirectoryQueryBufferBytes -
                    phaseOne.DirectoryQueryBufferBytes - phaseTwo.DirectoryQueryBufferBytes &&
                installCeiling.StreamMetadataQueryCalls ==
                    futureCaps.MaxStreamMetadataQueryCalls -
                    phaseOne.StreamMetadataQueryCalls - phaseTwo.StreamMetadataQueryCalls &&
                installCeiling.StreamMetadataQueryBytes ==
                    futureCaps.MaxStreamMetadataQueryBytes -
                    phaseOne.StreamMetadataQueryBytes - phaseTwo.StreamMetadataQueryBytes &&
                installCeiling.AdditionalConcurrentHandles ==
                    futureCaps.MaxAdditionalConcurrentHandles - priorRetained &&
                installCeiling.AdditionalRetainedHandles ==
                    futureCaps.MaxAdditionalRetainedHandles - priorRetained &&
                installCeiling.MetadataTextBytes == futureCaps.MaxMetadataTextBytes -
                    phaseOne.MetadataTextBytes - phaseTwo.MetadataTextBytes,
            "cumulative protocol reservations must sum within caps and the final ceiling must subtract every prior phase");
        const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
        const auto movedJournalDirectory = root.Path() / ".bootstrapforge" / "journals-after-return";
        Require(TryRename(journalDirectory, movedJournalDirectory) &&
            TryRename(movedJournalDirectory, journalDirectory),
            "the pinned journal directory must be released after the private summary returns");

        const std::string encodedText = ReadBytes(journalPath);
        const auto encoded = std::as_bytes(std::span(encodedText.data(), encodedText.size()));
        const auto decoded = CreationRecoveryCodec{}.DecodeIntent(encoded, limits.Codec);
        Require(decoded.Succeeded() && decoded.Record->OperationId() == 0 &&
            decoded.Record->FullEncodedBlake3() == summary.IntentFullEncodedBlake3 &&
            decoded.Record->PayloadIntegrityBlake3() == summary.IntentPayloadIntegrityBlake3 &&
            decoded.Record->EncodedBytes().size() == encoded.size() &&
            std::equal(decoded.Record->EncodedBytes().begin(), decoded.Record->EncodedBytes().end(),
                encoded.begin()),
            "published phase one must decode as the exact approved immutable codec record");
        Infrastructure::Generation::Detail::CreationRecoveryIntentProjection projection;
        CreationRecoveryError projectionError = CreationRecoveryError::InvalidIntent;
        Require(Infrastructure::Generation::Detail::ProjectCreationIntent(
                encoded, limits.Codec, projection, projectionError) &&
            projection.DesiredBytesView.size() == desired.size() &&
            std::equal(projection.DesiredBytesView.begin(), projection.DesiredBytesView.end(),
                std::as_bytes(std::span(desired.data(), desired.size())).begin()),
            "phase-one roundtrip must preserve exact NUL-containing desired bytes");

        TempRoot deniedRoot;
        PrepareApprovalWorkspace(deniedRoot.Path());
        auto deniedReview = MakeReview(deniedRoot.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        ApprovalTrace deniedTrace;
        deniedTrace.Workspace = deniedRoot.Path();
        deniedTrace.DenyStep = 4;
        auto deniedCallbacks = MakePhaseOnePublicationCallbacks(deniedTrace);
        const auto denied = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
            LiveExactFileCreationIntentPreparer{}, deniedReview.Desired,
            deniedReview.Preview, deniedRoot.Path(), "src/new.bin", 0,
            CreationApprovalSessionLimits{}, deniedCallbacks);
        Require(denied.Status == CreationApprovalSessionStatus::Denied &&
            denied.Reason == CreationApprovalSessionReason::ApprovalDenied &&
            denied.IntentPublicationApprovalCalls == 1 && !denied.AllApprovalsGranted &&
            !denied.JournalOrStageWasWritten &&
            !std::filesystem::exists(deniedRoot.Path() / ".bootstrapforge" / "journals" /
                "create-intent-0.bfjournal") &&
            !std::filesystem::exists(deniedRoot.Path() / ".bootstrapforge" / "journals" /
                ".bf-journal-publish-stage-0-0.tmp"),
            "phase-one publication denial must happen before any journal metadata write");

        TempRoot missingRoot;
        PrepareApprovalWorkspace(missingRoot.Path());
        auto missingReview = MakeReview(missingRoot.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        ApprovalTrace missingTrace;
        auto missingCallbacks = MakePhaseOnePublicationCallbacks(missingTrace);
        missingCallbacks.IntentPublication = nullptr;
        const auto missing = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
            LiveExactFileCreationIntentPreparer{}, missingReview.Desired,
            missingReview.Preview, missingRoot.Path(), "src/new.bin", 0,
            CreationApprovalSessionLimits{}, missingCallbacks);
        Require(missing.Status == CreationApprovalSessionStatus::Blocked &&
            missing.Reason == CreationApprovalSessionReason::MissingApproval &&
            missingTrace.Next == 1 && !missing.JournalOrStageWasWritten,
            "missing phase-one publication authorization must be rejected before native observation");

        const std::string capDesired("a\0b", 3);
        const auto& plan = trace.LastPlan;
        const std::uint64_t pairBytes = plan.ProspectivePairEncodedBytes;
        const std::uint64_t desiredBytes = capDesired.size();
        const std::uint64_t exactJournalCap =
            plan.PhaseOnePublication.JournalTransferBytes +
            plan.TargetStagePreparation.JournalTransferBytes +
            plan.PhaseTwoStagePublication.JournalTransferBytes + 2 * pairBytes;
        const std::uint64_t exactTargetCap =
            plan.TargetStagePreparation.TargetTransferBytes +
            plan.PhaseTwoStagePublication.TargetTransferBytes + 2 * desiredBytes;
        const std::uint64_t exactCodecCap =
            plan.PhaseOnePublication.CodecInputSpanBytes +
            plan.TargetStagePreparation.CodecInputSpanBytes +
            plan.PhaseTwoStagePublication.CodecInputSpanBytes + pairBytes + desiredBytes;
        const std::size_t exactEntriesCap =
            plan.PhaseOnePublication.DirectoryEntries +
            plan.TargetStagePreparation.DirectoryEntries +
            plan.PhaseTwoStagePublication.DirectoryEntries +
            2 * limits.Binding.MaxDirectoryEntriesPerPass;
        const std::size_t exactRecordBytesCap =
            plan.PhaseOnePublication.DirectoryRecordBytes +
            plan.TargetStagePreparation.DirectoryRecordBytes +
            plan.PhaseTwoStagePublication.DirectoryRecordBytes +
            2 * limits.Binding.MaxDirectoryBytesPerPass;
        const std::size_t exactQueryCallsCap =
            plan.PhaseOnePublication.DirectoryQueryCalls +
            plan.TargetStagePreparation.DirectoryQueryCalls +
            plan.PhaseTwoStagePublication.DirectoryQueryCalls +
            2 * limits.Binding.MaxDirectoryQueryCallsPerPass;
        const std::size_t exactQueryBuffersCap =
            plan.PhaseOnePublication.DirectoryQueryBufferBytes +
            plan.TargetStagePreparation.DirectoryQueryBufferBytes +
            plan.PhaseTwoStagePublication.DirectoryQueryBufferBytes +
            2 * limits.Binding.MaxDirectoryQueryCallsPerPass *
                (64u * 1024u);
        const std::size_t exactMetadataQueryCallsCap =
            plan.PhaseOnePublication.StreamMetadataQueryCalls +
            plan.TargetStagePreparation.StreamMetadataQueryCalls +
            plan.PhaseTwoStagePublication.StreamMetadataQueryCalls + 2;
        const std::size_t exactStreamMetadataBytesCap =
            plan.PhaseOnePublication.StreamMetadataQueryBytes +
            plan.TargetStagePreparation.StreamMetadataQueryBytes +
            plan.PhaseTwoStagePublication.StreamMetadataQueryBytes + 2 * 8u * 1024u;
        const std::size_t exactConcurrentHandlesCap = std::max({
            plan.PhaseOnePublication.AdditionalConcurrentHandles,
            plan.PhaseOnePublication.AdditionalRetainedHandles +
                plan.TargetStagePreparation.AdditionalConcurrentHandles,
            plan.PhaseOnePublication.AdditionalRetainedHandles +
                plan.TargetStagePreparation.AdditionalRetainedHandles +
                plan.PhaseTwoStagePublication.AdditionalConcurrentHandles,
            plan.PhaseOnePublication.AdditionalRetainedHandles +
                plan.TargetStagePreparation.AdditionalRetainedHandles +
                plan.PhaseTwoStagePublication.AdditionalRetainedHandles + 4});
        const std::size_t exactRetainedHandlesCap =
            plan.PhaseOnePublication.AdditionalRetainedHandles +
            plan.TargetStagePreparation.AdditionalRetainedHandles +
            plan.PhaseTwoStagePublication.AdditionalRetainedHandles + 1;
        const std::size_t exactMetadataTextCap =
            plan.PhaseOnePublication.MetadataTextBytes +
            plan.TargetStagePreparation.MetadataTextBytes +
            plan.PhaseTwoStagePublication.MetadataTextBytes + 4'096;

        const auto runSizeProtocolCap = [&](std::string_view label, std::size_t exactCap,
            std::size_t CreationFutureProtocolCaps::*member)
        {
            for (const bool oneBelow : {false, true})
            {
                TempRoot root;
                PrepareApprovalWorkspace(root.Path());
                auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", capDesired)}));
                CreationApprovalSessionLimits trialLimits;
                trialLimits.FutureProtocol.*member = exactCap - (oneBelow ? 1 : 0);
                ApprovalTrace trialTrace;
                trialTrace.Workspace = root.Path();
                trialTrace.ExpectedDesiredBytes = capDesired;
                trialTrace.ExpectedFutureCaps = trialLimits.FutureProtocol;
                auto trialCallbacks = MakePhaseOnePublicationCallbacks(trialTrace);
                const auto trial = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, trialLimits, trialCallbacks);
                const auto finalPath = root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal";
                const auto temporaryPath = root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp";
                if (oneBelow)
                {
                    Require(trial.Status == CreationApprovalSessionStatus::Blocked &&
                        trial.Reason == CreationApprovalSessionReason::LimitExceeded &&
                        trialTrace.Next == 1 && !trial.JournalOrStageWasWritten &&
                        !std::filesystem::exists(finalPath) &&
                        !std::filesystem::exists(temporaryPath),
                        std::string(label) + " one byte below the plan must fail before approval or writes");
                }
                else
                {
                    Require(trial.Status == CreationApprovalSessionStatus::Ready &&
                        trial.ProtocolResourcePlan.Ready && trialTrace.Next == 5 &&
                        std::filesystem::exists(finalPath),
                        std::string(label) + " exact planned cap must be accepted");
                    std::filesystem::remove(finalPath);
                }
            }
        };
        const auto runByteProtocolCap = [&](std::string_view label, std::uint64_t exactCap,
            std::uint64_t CreationFutureProtocolCaps::*member)
        {
            for (const bool oneBelow : {false, true})
            {
                TempRoot root;
                PrepareApprovalWorkspace(root.Path());
                auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", capDesired)}));
                CreationApprovalSessionLimits trialLimits;
                trialLimits.FutureProtocol.*member = exactCap - (oneBelow ? 1 : 0);
                ApprovalTrace trialTrace;
                trialTrace.Workspace = root.Path();
                trialTrace.ExpectedDesiredBytes = capDesired;
                trialTrace.ExpectedFutureCaps = trialLimits.FutureProtocol;
                auto trialCallbacks = MakePhaseOnePublicationCallbacks(trialTrace);
                const auto trial = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, trialLimits, trialCallbacks);
                const auto finalPath = root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal";
                const auto temporaryPath = root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp";
                if (oneBelow)
                {
                    Require(trial.Status == CreationApprovalSessionStatus::Blocked &&
                        trial.Reason == CreationApprovalSessionReason::LimitExceeded &&
                        trialTrace.Next == 1 && !trial.JournalOrStageWasWritten &&
                        !std::filesystem::exists(finalPath) &&
                        !std::filesystem::exists(temporaryPath),
                        std::string(label) + " one byte below the plan must fail before approval or writes");
                }
                else
                {
                    Require(trial.Status == CreationApprovalSessionStatus::Ready &&
                        trial.ProtocolResourcePlan.Ready && trialTrace.Next == 5 &&
                        std::filesystem::exists(finalPath),
                        std::string(label) + " exact planned cap must be accepted");
                    std::filesystem::remove(finalPath);
                }
            }
        };
        runByteProtocolCap("journal transfer", exactJournalCap,
            &CreationFutureProtocolCaps::MaxJournalTransferBytes);
        runByteProtocolCap("target transfer", exactTargetCap,
            &CreationFutureProtocolCaps::MaxTargetTransferBytes);
        runByteProtocolCap("codec span work", exactCodecCap,
            &CreationFutureProtocolCaps::MaxCodecWorkBytes);
        runSizeProtocolCap("directory entries", exactEntriesCap,
            &CreationFutureProtocolCaps::MaxDirectoryEntries);
        runSizeProtocolCap("directory record bytes", exactRecordBytesCap,
            &CreationFutureProtocolCaps::MaxDirectoryRecordBytes);
        runSizeProtocolCap("directory query calls", exactQueryCallsCap,
            &CreationFutureProtocolCaps::MaxDirectoryQueryCalls);
        runSizeProtocolCap("directory query buffers", exactQueryBuffersCap,
            &CreationFutureProtocolCaps::MaxDirectoryQueryBufferBytes);
        runSizeProtocolCap("stream metadata query calls", exactMetadataQueryCallsCap,
                &CreationFutureProtocolCaps::MaxStreamMetadataQueryCalls);
        runSizeProtocolCap("stream metadata query bytes", exactStreamMetadataBytesCap,
            &CreationFutureProtocolCaps::MaxStreamMetadataQueryBytes);
        runSizeProtocolCap("additional concurrent handles", exactConcurrentHandlesCap,
            &CreationFutureProtocolCaps::MaxAdditionalConcurrentHandles);
        runSizeProtocolCap("additional retained handles", exactRetainedHandlesCap,
            &CreationFutureProtocolCaps::MaxAdditionalRetainedHandles);
        runSizeProtocolCap("retained metadata text", exactMetadataTextCap,
            &CreationFutureProtocolCaps::MaxMetadataTextBytes);
    }

    void TestPhaseOnePublicationFailuresAndResidueAccounting()
    {
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterIntentJournalTemporaryCreated = ThrowAtIntentTemporaryCreated;
            const auto failed = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, CreationApprovalSessionLimits{},
                callbacks, &hooks);
            Require(failed.Status == CreationApprovalSessionStatus::Unverifiable &&
                failed.Reason == CreationApprovalSessionReason::UnexpectedFailure &&
                failed.IntentJournalTemporaryCreated &&
                failed.IntentJournalTemporaryResidualPossible &&
                !failed.IntentJournalPublished && !failed.IntentJournalPublicationUncertain &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "a failure after exclusive staging must report the owned journal-temp residue without target effects");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterIntentJournalRename = ThrowAtIntentRename;
            const auto failed = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, CreationApprovalSessionLimits{},
                callbacks, &hooks);
            Require(failed.Status == CreationApprovalSessionStatus::Unverifiable &&
                failed.Reason == CreationApprovalSessionReason::PublicationUncertain &&
                failed.IntentJournalRenameSucceeded && failed.IntentJournalPublished &&
                failed.IntentJournalPublicationUncertain &&
                !failed.IntentJournalFinalVerificationAttempted &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                !std::filesystem::exists(root.Path() / "src" / ".bf-journal-stage-0-0.tmp"),
                "an exception after no-replace rename must retain and truthfully classify the unverified intent");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.AddIntentTemporaryAfterApproval = true;
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            const auto collision = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, CreationApprovalSessionLimits{}, callbacks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                (collision.Reason == CreationApprovalSessionReason::ArtifactNameOccupied ||
                 collision.Reason == CreationApprovalSessionReason::FreshScanChanged) &&
                !collision.IntentJournalTemporaryCreated &&
                ReadBytes(root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp") == "competitor" &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "a collision after approval must not overwrite the competing temporary name");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.AddScopeEntryAfterApprovals = true;
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            const auto changed = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, CreationApprovalSessionLimits{}, callbacks);
            Require(changed.Status == CreationApprovalSessionStatus::Changed &&
                changed.Reason == CreationApprovalSessionReason::FreshScanChanged &&
                !changed.IntentJournalTemporaryCreated &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal"),
                "scope drift in the last publication callback must fail before journal staging");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterIntentJournalTemporaryFlushed = CreateIntentCollisionAfterFlush;
            const auto collision = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, CreationApprovalSessionLimits{},
                callbacks, &hooks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.IntentJournalTemporaryCreated &&
                collision.IntentJournalTemporaryResidualPossible &&
                !collision.IntentJournalRenameSucceeded &&
                ReadBytes(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") == "competitor-record" &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "a competing final record after flush must be preserved and the owned temp residue reported");
        }
    }

    void TestPostPublicationFinalNameRevalidation()
    {
        struct DriftCase final
        {
            void (*Hook)(const std::filesystem::path&, void*);
            std::filesystem::path (*Artifact)(const std::filesystem::path&);
            bool DestinationShouldRemainAbsent;
            bool IntentTemporaryExpected;
        };
        const std::array<DriftCase, 4> cases{{
            {CreateDestinationAfterIntentRename,
                [](const std::filesystem::path& root)
                { return root / "src" / "new.bin"; }, false, false},
            {CreateTargetStageAfterIntentVerification,
                [](const std::filesystem::path& root)
                { return root / "src" / ".bf-journal-stage-0-0.tmp"; }, true, false},
            {CreatePhaseTwoRecordAfterIntentPin,
                [](const std::filesystem::path& root)
                { return root / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"; }, true, false},
            {CreateIntentTemporaryAfterIntentPin,
                [](const std::filesystem::path& root)
                { return root / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp"; }, true, true}
        }};

        for (std::size_t index = 0; index < cases.size(); ++index)
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            if (index == 0) hooks.AfterIntentJournalRename = cases[index].Hook;
            if (index == 1) hooks.AfterIntentJournalVerified = cases[index].Hook;
            if (index >= 2) hooks.AfterIntentJournalPinned = cases[index].Hook;

            const auto result = LiveExactFileCreationIntentTestAccess::PublishPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, CreationApprovalSessionLimits{}, callbacks, &hooks);
            Require(result.Status == CreationApprovalSessionStatus::Changed &&
                result.Reason == (index == 0
                    ? CreationApprovalSessionReason::DestinationNameOccupied
                    : CreationApprovalSessionReason::ArtifactNameOccupied) &&
                result.IntentJournalPublished && result.IntentJournalContentVerified &&
                result.IntentJournalPinnedForContinuation &&
                result.IntentJournalFinalVerificationSucceeded &&
                result.FinalContinuationVerificationAttempted &&
                !result.FinalContinuationVerificationSucceeded &&
                result.DestinationAbsentAtFinalProbe == cases[index].DestinationShouldRemainAbsent &&
                result.NativeNameProbesReserved == 26 &&
                result.NativeNameProbesObserved <= result.NativeNameProbesReserved &&
                !result.IntentJournalPublicationUncertain && result.NativeHandlesReleased &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(cases[index].Artifact(root.Path())) &&
                (std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-0.tmp") == cases[index].IntentTemporaryExpected),
                "post-publication artifact drift case " + std::to_string(index) +
                    " must fail final verification without erasing historical journal facts (status=" +
                    std::to_string(static_cast<int>(result.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(result.Reason)) + ", probes=" +
                    std::to_string(result.NativeNameProbesObserved) + ", destinationAbsent=" +
                    std::to_string(result.DestinationAbsentAtFinalProbe) + ", final=" +
                    std::to_string(result.FinalContinuationVerificationSucceeded) + ")");
            Require(!std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") || index == 1,
                "phase-one revalidation must not create the reserved target stage");
        }
    }

    void TestPhaseTwoATargetStageOnly()
    {
        const auto boundedStageLimits = []()
        {
            CreationApprovalSessionLimits limits;
            // These are explicit tighter native-directory bounds for the
            // fixture protocol plan. The reviewed full-scan policy is untouched.
            limits.Binding.MaxDirectoryEntriesPerPass = 7'000;
            limits.Binding.MaxDirectoryBytesPerPass = 28u * 1024u * 1024u;
            limits.Binding.MaxDirectoryQueryCallsPerPass = 450;
            constexpr std::size_t operationDirectoryPasses = 11 + 4 + 15 + 30;
            limits.MaxAggregateDirectoryEntries =
                operationDirectoryPasses * limits.Binding.MaxDirectoryEntriesPerPass;
            limits.MaxAggregateDirectoryRecordBytes =
                operationDirectoryPasses * limits.Binding.MaxDirectoryBytesPerPass;
            limits.MaxAggregateDirectoryQueryCalls =
                operationDirectoryPasses * limits.Binding.MaxDirectoryQueryCallsPerPass;
            limits.MaxAggregateDirectoryQueryBufferBytes =
                limits.MaxAggregateDirectoryQueryCalls * 64u * 1024u;
            return limits;
        };
        struct Fixture final
        {
            std::vector<nlohmann::json> Resources;
            std::string RelativePath;
            std::string LogicalId;
            std::vector<std::string> Parents;
            std::string Bytes;
        };
        const std::vector<Fixture> fixtures{
            {{Directory("src", "/src"), File("new", "/src/new.bin",
                std::string("a\0b", 3))},
                "src/new.bin", "new", {"src"}, std::string("a\0b", 3)},
            {{File("root", "/root.bin", "")},
                "root.bin", "root", {}, ""},
            {{Directory("src", "/src"),
                Directory("nested", "/src/nested space"),
                File("spaced", "/src/nested space/new file.bin", "line\r\n")},
                "src/nested space/new file.bin", "spaced",
                {"src", "src/nested space"}, "line\r\n"}
        };
        CreationProtocolResourcePlan acceptedStagePlan;

        for (std::size_t fixtureIndex = 0; fixtureIndex < fixtures.size(); ++fixtureIndex)
        {
            const auto& fixture = fixtures[fixtureIndex];
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            if (fixtureIndex == 2)
                std::filesystem::create_directories(root.Path() / "src" / "nested space");
            auto review = MakeReview(root.Path(), Manifest(fixture.Resources));
            auto limits = boundedStageLimits();
            if (!fixture.Bytes.empty())
            limits.FutureProtocol.MaxTargetTransferBytes =
                    7ull * static_cast<std::uint64_t>(fixture.Bytes.size());
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            trace.ExpectedDesiredBytes = fixture.Bytes;
            trace.ExpectedRelativePath = fixture.RelativePath;
            trace.ExpectedLogicalId = fixture.LogicalId;
            trace.ExpectedParentPaths = fixture.Parents;
            trace.ExpectTargetStageCreation = true;
            trace.ExpectedTargetStageDirectoryEntries =
                30 * limits.Binding.MaxDirectoryEntriesPerPass;
            trace.ExpectedTargetStageDirectoryRecordBytes =
                30 * limits.Binding.MaxDirectoryBytesPerPass;
            trace.ExpectedTargetStageDirectoryQueries =
                30 * limits.Binding.MaxDirectoryQueryCallsPerPass;
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            const auto result =
                LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), fixture.RelativePath, 0, limits, callbacks, &hooks);

            const auto selected = std::filesystem::path(fixture.RelativePath);
            const auto parent = selected.has_parent_path()
                ? root.Path() / selected.parent_path() : root.Path();
            const auto stagePath = parent / ".bf-journal-stage-0-0.tmp";
            const auto destinationPath = root.Path() / selected;
            const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
            const auto intentPath = journalDirectory / "create-intent-0.bfjournal";
            const auto stageRecordPath = journalDirectory / "create-stage-0.bfjournal";
            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.Reason == CreationApprovalSessionReason::None &&
                result.AllApprovalsGranted && trace.Next == 5 && trace.ViewValid &&
                result.ProtocolResourcePlan.Ready &&
                result.ProtocolResourcePlan.LaterPhaseBudgetsProvisional &&
                result.ProtocolResourcePlan.TargetStagePreparation.TargetTransferBytes ==
                    3ull * fixture.Bytes.size() &&
                result.ProtocolResourcePlan.TargetStagePreparation.JournalTransferBytes ==
                    2ull * result.ProtocolResourcePlan.IntentRecordEncodedBytes &&
                result.ProtocolResourcePlan.PhaseTwoStagePublication.TargetTransferBytes ==
                    2ull * fixture.Bytes.size() &&
                result.TargetStageCreationAttempted && result.TargetStageCreated &&
                result.TargetStageWriteStarted && result.TargetStageFlushed &&
                result.TargetStageIdentityVerified && result.TargetStageContentVerified &&
                result.TargetStageFinalContentVerified &&
                result.TargetStagePinnedForContinuation &&
                result.TargetStageFinalVerificationAttempted &&
                result.TargetStageFinalVerificationSucceeded &&
                result.TargetStageIntentJournalPreCreateVerified &&
                result.TargetStageIntentJournalFinalVerified &&
                result.TargetParentPinsReleasedForWritableReopen &&
                result.TargetParentReopenedByExactIdentityAndPath &&
                result.TargetStageResidualPossible &&
                !result.StageBoundRecordPublished && !result.DestinationInstalled &&
                result.TargetStageStreamMetadataQueriesReserved == 4 &&
                result.TargetStageStreamMetadataQueriesObserved == 4 &&
                result.TargetStageStreamMetadataBytesParsed > 0 &&
                result.TargetStageStreamMetadataBytesParsed <=
                    result.TargetStageStreamMetadataBytesReserved &&
                result.TargetStageIntentJournalStreamMetadataQueriesReserved == 4 &&
                result.TargetStageIntentJournalStreamMetadataQueriesObserved == 4 &&
                result.TargetStageIntentJournalStreamMetadataBytesParsed > 0 &&
                result.TargetStageIntentJournalStreamMetadataBytesParsed <=
                    result.TargetStageIntentJournalStreamMetadataBytesReserved &&
                result.TargetStageTransferBytesReserved == 3ull * fixture.Bytes.size() &&
                result.TargetStageWriteBytesObserved == fixture.Bytes.size() &&
                result.TargetStageReadBytesObserved == 2ull * fixture.Bytes.size() &&
                result.TargetStageFinalReadBytesObserved == fixture.Bytes.size() &&
                result.TargetStageJournalReadBytesObserved ==
                    2ull * result.ProtocolResourcePlan.IntentRecordEncodedBytes &&
                result.TargetStageJournalReadBytesObserved <=
                    result.TargetStageJournalTransferBytesReserved &&
                result.TargetStageJournalTransferBytesReserved ==
                    2ull * result.ProtocolResourcePlan.IntentRecordEncodedBytes &&
                result.NativeNameProbesReserved == 59 &&
                result.NativeNameProbesObserved == 59 &&
                result.IntentJournalReadBytesObserved ==
                    3ull * result.ProtocolResourcePlan.IntentRecordEncodedBytes &&
                result.IntentJournalReadBytesObserved <=
                    result.IntentJournalTransferBytesReserved,
                "B2a staging summary failed: status=" +
                    std::to_string(static_cast<int>(result.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(result.Reason)) + ", approvals=" +
                    std::to_string(trace.Next) + ", view=" +
                    std::to_string(trace.ViewValid) + ", fixture=" +
                    std::to_string(fixtureIndex) + ", created=" +
                    std::to_string(result.TargetStageCreated) + ", flushed=" +
                    std::to_string(result.TargetStageFlushed) + ", content=" +
                    std::to_string(result.TargetStageContentVerified) + ", stream=" +
                    std::to_string(result.TargetStageStreamMetadataQueriesObserved) + "/" +
                    std::to_string(result.TargetStageStreamMetadataQueriesReserved) + ", streamBytes=" +
                    std::to_string(result.TargetStageStreamMetadataBytesParsed) + "/" +
                    std::to_string(result.TargetStageStreamMetadataBytesReserved) + ", targetBytes=" +
                    std::to_string(result.TargetStageWriteBytesObserved) + "/" +
                    std::to_string(result.TargetStageReadBytesObserved) + ", journalBytes=" +
                    std::to_string(result.TargetStageJournalReadBytesObserved) + "/" +
                    std::to_string(result.TargetStageJournalTransferBytesReserved) +
                    ", names=" + std::to_string(result.NativeNameProbesObserved) + "/" +
                    std::to_string(result.NativeNameProbesReserved) + ", p1=" +
                    std::to_string(result.IntentJournalPublished) + "/" +
                    std::to_string(result.IntentJournalFinalVerificationSucceeded) + "/" +
                    std::to_string(result.IntentJournalPinnedForContinuation) +
                    ", p1Temp=" + std::to_string(result.IntentJournalTemporaryCreated) + "/" +
                    std::to_string(result.IntentJournalRenameAttempted) + "/" +
                    std::to_string(result.IntentJournalTemporaryResidualPossible) +
                    ", destinationAbsent=" +
                    std::to_string(result.DestinationAbsentAtFinalProbe) +
                    ", b2aFinal=" + std::to_string(result.TargetStageFinalContentVerified) + "/" +
                    std::to_string(result.TargetStageFinalVerificationAttempted) + "/" +
                    std::to_string(result.TargetStageFinalVerificationSucceeded) +
                    ", stageCap=" + std::to_string(result.TargetStageTransferBytesReserved) +
                    ", p1StageStream=" +
                    std::to_string(result.TargetStageIntentJournalStreamMetadataQueriesObserved) + "/" +
                    std::to_string(result.TargetStageIntentJournalStreamMetadataQueriesReserved) +
                    ", directoryQueries=" +
                    std::to_string(result.DirectoryQueryCallsObserved) + "/" +
                    std::to_string(result.DirectoryQueryCallsReserved) +
                    ", final=" +
                    std::to_string(result.FinalContinuationVerificationSucceeded));
            Require(std::filesystem::exists(intentPath) &&
                ReadBytes(stagePath) == fixture.Bytes &&
                !std::filesystem::exists(destinationPath) &&
                !std::filesystem::exists(stageRecordPath) &&
                !std::filesystem::exists(journalDirectory /
                    ".bf-journal-publish-stage-0-1.tmp") &&
                result.NativePinsHeldAtPrivateContinuationBoundary &&
                result.NativeHandlesReleased,
                "B2a must retain only the verified stage and intent, never install or publish phase two");
            if (fixtureIndex == 0)
                acceptedStagePlan = result.ProtocolResourcePlan;
            const auto inspected = RecoveryJournalStore{}.InspectCreationRecovery(
                root.Path(), 0);
            Require(inspected.Status() == CreationRecoveryInspectionStatus::Complete &&
                inspected.Conclusion() == CreationRecoveryConclusion::IntentOnlyStageUnpaired &&
                inspected.StageLeaf().State() ==
                    Infrastructure::Generation::CreationRecoveryObjectState::ContentMatchesUnpaired,
                "the released B2a fixture must remain read-only inspectable as an unpaired stage");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", std::string("a\0b", 3))}));
            auto limits = boundedStageLimits();
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.ExpectedDesiredBytes = std::string("a\0b", 3);
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            trace.ExpectTargetStageCreation = true;
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterTargetStageFlushed = AttemptTargetStageAndDestinationWrites;
            const auto drift =
                LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.Reason == CreationApprovalSessionReason::DestinationNameOccupied &&
                drift.TargetStageCreated && drift.TargetStageFlushed &&
                drift.TargetStageContentVerified && drift.TargetStageResidualPossible &&
                drift.TargetStageFinalVerificationAttempted &&
                !drift.TargetStageFinalContentVerified &&
                !drift.TargetStageFinalVerificationSucceeded &&
                !drift.DestinationAbsentAtFinalProbe &&
                trace.TargetStageWriteDenied && trace.CompetingDestinationCreated &&
                ReadBytes(root.Path() / "src" / ".bf-journal-stage-0-0.tmp") ==
                    std::string("a\0b", 3) &&
                ReadBytes(root.Path() / "src" / "new.bin") == "competing fixture" &&
                !drift.StageBoundRecordPublished && !drift.DestinationInstalled,
                "B2a must reject a competing destination while retaining its exact stage and intent");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", std::string("a\0b", 3))}));
            auto limits = boundedStageLimits();
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.ExpectedDesiredBytes = std::string("a\0b", 3);
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            trace.ExpectTargetStageCreation = true;
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.BeforeTargetStageFinalContentRead = AttemptTargetStageAndDestinationWrites;
            const auto finalBoundary =
                LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            Require(finalBoundary.Status == CreationApprovalSessionStatus::Changed &&
                finalBoundary.Reason == CreationApprovalSessionReason::DestinationNameOccupied &&
                finalBoundary.TargetStageContentVerified &&
                finalBoundary.TargetStageFinalContentVerified &&
                finalBoundary.TargetStageFinalVerificationAttempted &&
                !finalBoundary.TargetStageFinalVerificationSucceeded &&
                !finalBoundary.DestinationAbsentAtFinalProbe &&
                trace.TargetStageWriteDenied && trace.CompetingDestinationCreated &&
                ReadBytes(root.Path() / "src" / ".bf-journal-stage-0-0.tmp") ==
                    std::string("a\0b", 3) &&
                ReadBytes(root.Path() / "src" / "new.bin") == "competing fixture" &&
                !finalBoundary.StageBoundRecordPublished &&
                !finalBoundary.DestinationInstalled,
                "the final stage read must follow the hook and final name check must catch its competing destination");
        }

        for (const int boundary : {0, 1})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = boundedStageLimits();
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.ExpectedDesiredBytes = "payload";
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            trace.ExpectTargetStageCreation = true;
            auto callbacks = MakePhaseOnePublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            if (boundary == 0)
                hooks.AfterTargetStageContentVerified = ThrowAtTargetStageBoundary;
            else
                hooks.AfterTargetStagePinned = ThrowAtTargetStageBoundary;
            const auto interrupted =
                LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            const auto stagePath = root.Path() / "src" / ".bf-journal-stage-0-0.tmp";
            Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
                interrupted.Reason == CreationApprovalSessionReason::UnexpectedFailure &&
                interrupted.IntentJournalPublished && interrupted.IntentJournalContentVerified &&
                interrupted.TargetStageCreated && interrupted.TargetStageFlushed &&
                interrupted.TargetStageContentVerified && interrupted.TargetStageResidualPossible &&
                interrupted.TargetStagePinnedForContinuation == (boundary == 1) &&
                !interrupted.TargetStageFinalContentVerified &&
                !interrupted.TargetStageFinalVerificationAttempted &&
                !interrupted.TargetStageFinalVerificationSucceeded &&
                !interrupted.StageBoundRecordPublished && !interrupted.DestinationInstalled &&
                std::filesystem::exists(stagePath) && ReadBytes(stagePath) == "payload" &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "exceptions after stage verification/pinning must retain historical facts but not claim final verification");
        }

        const std::string capDesired("a\0b", 3);
        const auto& plan = acceptedStagePlan;
        const std::uint64_t exactJournalCap =
            plan.PhaseOnePublication.JournalTransferBytes +
            plan.TargetStagePreparation.JournalTransferBytes +
            plan.PhaseTwoStagePublication.JournalTransferBytes +
            2ull * plan.ProspectivePairEncodedBytes;
        const std::uint64_t exactTargetCap =
            plan.PhaseOnePublication.TargetTransferBytes +
            plan.TargetStagePreparation.TargetTransferBytes +
            plan.PhaseTwoStagePublication.TargetTransferBytes +
            2ull * capDesired.size();
        const std::size_t exactStreamQueryCap =
            plan.PhaseOnePublication.StreamMetadataQueryCalls +
            plan.TargetStagePreparation.StreamMetadataQueryCalls +
            plan.PhaseTwoStagePublication.StreamMetadataQueryCalls + 2;
        const std::size_t exactStreamByteCap =
            plan.PhaseOnePublication.StreamMetadataQueryBytes +
            plan.TargetStagePreparation.StreamMetadataQueryBytes +
            plan.PhaseTwoStagePublication.StreamMetadataQueryBytes + 2 * 8u * 1024u;

        const auto runStageByteCap = [&](std::string_view label,
            std::uint64_t exactCap,
            std::uint64_t CreationFutureProtocolCaps::*member)
        {
            for (const bool oneBelow : {false, true})
            {
                TempRoot capRoot;
                PrepareApprovalWorkspace(capRoot.Path());
                auto capReview = MakeReview(capRoot.Path(), Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", capDesired)}));
                auto capLimits = boundedStageLimits();
                capLimits.FutureProtocol.*member = exactCap - (oneBelow ? 1 : 0);
                ApprovalTrace capTrace;
                capTrace.Workspace = capRoot.Path();
                capTrace.ExpectedFutureCaps = capLimits.FutureProtocol;
                capTrace.ExpectedDesiredBytes = capDesired;
                capTrace.ExpectedRelativePath = "src/new.bin";
                capTrace.ExpectedLogicalId = "new";
                capTrace.ExpectedParentPaths = {"src"};
                capTrace.ExpectedTargetStageDirectoryEntries =
                    30 * capLimits.Binding.MaxDirectoryEntriesPerPass;
                capTrace.ExpectedTargetStageDirectoryRecordBytes =
                    30 * capLimits.Binding.MaxDirectoryBytesPerPass;
                capTrace.ExpectedTargetStageDirectoryQueries =
                    30 * capLimits.Binding.MaxDirectoryQueryCallsPerPass;
                capTrace.ExpectTargetStageCreation = true;
                auto capCallbacks = MakePhaseOnePublicationCallbacks(capTrace);
                const auto capped =
                    LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                        LiveExactFileCreationIntentPreparer{}, capReview.Desired,
                        capReview.Preview, capRoot.Path(), "src/new.bin", 0,
                        capLimits, capCallbacks);
                const auto stagePath = capRoot.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp";
                const auto intentPath = capRoot.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal";
                if (oneBelow)
                {
                    Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                        capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                        !capped.TargetStageCreationAttempted && !capped.TargetStageCreated &&
                        !capped.IntentJournalPublished && capTrace.Next == 1 &&
                        !std::filesystem::exists(stagePath) &&
                        !std::filesystem::exists(intentPath),
                        std::string(label) +
                            " one below the complete protocol reservation must fail before effects");
                }
                else
                {
                    Require(capped.Status == CreationApprovalSessionStatus::Ready &&
                        capped.ProtocolResourcePlan.Ready && capTrace.Next == 5 &&
                        capped.TargetStageWriteBytesObserved == capDesired.size() &&
                        capped.TargetStageReadBytesObserved == 2 * capDesired.size() &&
                        capped.TargetStageJournalReadBytesObserved ==
                            2 * capped.ProtocolResourcePlan.IntentRecordEncodedBytes &&
                        std::filesystem::exists(stagePath) &&
                        std::filesystem::exists(intentPath),
                        std::string(label) + " exact complete-protocol reservation must pass");
                }
            }
        };
        const auto runStageSizeCap = [&](std::string_view label,
            std::size_t exactCap, std::size_t CreationFutureProtocolCaps::*member)
        {
            for (const bool oneBelow : {false, true})
            {
                TempRoot capRoot;
                PrepareApprovalWorkspace(capRoot.Path());
                auto capReview = MakeReview(capRoot.Path(), Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", capDesired)}));
                auto capLimits = boundedStageLimits();
                capLimits.FutureProtocol.*member = exactCap - (oneBelow ? 1 : 0);
                ApprovalTrace capTrace;
                capTrace.Workspace = capRoot.Path();
                capTrace.ExpectedFutureCaps = capLimits.FutureProtocol;
                capTrace.ExpectedDesiredBytes = capDesired;
                capTrace.ExpectedRelativePath = "src/new.bin";
                capTrace.ExpectedLogicalId = "new";
                capTrace.ExpectedParentPaths = {"src"};
                capTrace.ExpectedTargetStageDirectoryEntries =
                    30 * capLimits.Binding.MaxDirectoryEntriesPerPass;
                capTrace.ExpectedTargetStageDirectoryRecordBytes =
                    30 * capLimits.Binding.MaxDirectoryBytesPerPass;
                capTrace.ExpectedTargetStageDirectoryQueries =
                    30 * capLimits.Binding.MaxDirectoryQueryCallsPerPass;
                capTrace.ExpectTargetStageCreation = true;
                auto capCallbacks = MakePhaseOnePublicationCallbacks(capTrace);
                const auto capped =
                    LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                        LiveExactFileCreationIntentPreparer{}, capReview.Desired,
                        capReview.Preview, capRoot.Path(), "src/new.bin", 0,
                        capLimits, capCallbacks);
                if (oneBelow)
                {
                    Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                        capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                        !capped.TargetStageCreated && !capped.IntentJournalPublished &&
                        capTrace.Next == 1,
                        std::string(label) + " one below must fail before publication or staging");
                }
                else
                {
                    Require(capped.Status == CreationApprovalSessionStatus::Ready &&
                        capped.ProtocolResourcePlan.Ready && capTrace.Next == 5,
                        std::string(label) + " at the exact cap must complete the B2a fixture");
                }
            }
        };
        runStageByteCap("journal transfer", exactJournalCap,
            &CreationFutureProtocolCaps::MaxJournalTransferBytes);
        runStageByteCap("target transfer", exactTargetCap,
            &CreationFutureProtocolCaps::MaxTargetTransferBytes);
        runStageSizeCap("stream metadata query calls", exactStreamQueryCap,
            &CreationFutureProtocolCaps::MaxStreamMetadataQueryCalls);
        runStageSizeCap("stream metadata query bytes", exactStreamByteCap,
            &CreationFutureProtocolCaps::MaxStreamMetadataQueryBytes);

        TempRoot root;
        PrepareApprovalWorkspace(root.Path());
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        auto limits = boundedStageLimits();
        ApprovalTrace trace;
        trace.Workspace = root.Path();
        trace.ExpectedFutureCaps = limits.FutureProtocol;
        trace.ExpectTargetStageCreation = true;
        auto callbacks = MakePhaseOnePublicationCallbacks(trace);
        CreationApprovalSessionTestHooks hooks;
        hooks.AfterTargetStageCreated = ThrowAtTargetStageBoundary;
        const auto interrupted =
            LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 0, limits,
                callbacks, &hooks);
        Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
            interrupted.Reason == CreationApprovalSessionReason::UnexpectedFailure &&
            interrupted.IntentJournalPublished && interrupted.IntentJournalContentVerified &&
            interrupted.TargetStageCreationAttempted && interrupted.TargetStageCreated &&
            interrupted.TargetStageResidualPossible &&
            !interrupted.TargetStageWriteStarted &&
            !interrupted.StageBoundRecordPublished && !interrupted.DestinationInstalled &&
            std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                "create-intent-0.bfjournal") &&
            std::filesystem::exists(root.Path() / "src" / ".bf-journal-stage-0-0.tmp") &&
            !std::filesystem::exists(root.Path() / "src" / "new.bin"),
            "stage-create interruption mismatch: status=" +
                std::to_string(static_cast<int>(interrupted.Status)) + ", reason=" +
                std::to_string(static_cast<int>(interrupted.Reason)) + ", created=" +
                std::to_string(interrupted.TargetStageCreated) + ", residual=" +
                std::to_string(interrupted.TargetStageResidualPossible) + ", write=" +
                std::to_string(interrupted.TargetStageWriteStarted) + ", p1=" +
                std::to_string(interrupted.IntentJournalPublished) + ", stageExists=" +
                std::to_string(std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp")) + ", destExists=" +
                std::to_string(std::filesystem::exists(root.Path() / "src" / "new.bin")));

        {
            TempRoot collisionRoot;
            PrepareApprovalWorkspace(collisionRoot.Path());
            auto collisionReview = MakeReview(collisionRoot.Path(),
                Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", "payload")}));
            auto collisionLimits = boundedStageLimits();
            ApprovalTrace collisionTrace;
            collisionTrace.Workspace = collisionRoot.Path();
            collisionTrace.ExpectedFutureCaps = collisionLimits.FutureProtocol;
            collisionTrace.ExpectTargetStageCreation = true;
            auto collisionCallbacks = MakePhaseOnePublicationCallbacks(collisionTrace);
            CreationApprovalSessionTestHooks collisionHooks;
            collisionHooks.AfterIntentJournalPinned = CreateTargetStageAfterIntentVerification;
            const auto collision =
                LiveExactFileCreationIntentTestAccess::StageTargetAfterPhaseOneIntent(
                    LiveExactFileCreationIntentPreparer{}, collisionReview.Desired,
                    collisionReview.Preview, collisionRoot.Path(), "src/new.bin", 0,
                    collisionLimits, collisionCallbacks, &collisionHooks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.Reason == CreationApprovalSessionReason::ArtifactNameOccupied &&
                collision.IntentJournalPublished && !collision.TargetStageCreationAttempted &&
                !collision.DestinationInstalled &&
                std::filesystem::exists(collisionRoot.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                !std::filesystem::exists(collisionRoot.Path() / "src" / "new.bin"),
                "a competing reserved stage leaf must stop B2a before its exclusive stage creation");
        }
    }

    void TestPhaseTwoBStageRecordPublication()
    {
        const std::string desiredBytes("create\0payload", 14);
        const auto configureTrace = [&](ApprovalTrace& trace,
            const std::filesystem::path& root,
            const CreationApprovalSessionLimits& limits)
        {
            trace.Workspace = root;
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            trace.ExpectedOperationScanBytes = limits.MaxAggregateScanBytes;
            trace.ExpectedDesiredBytes = desiredBytes;
            trace.ExpectedRelativePath = "src/new.bin";
            trace.ExpectedLogicalId = "new";
            trace.ExpectedParentPaths = {"src"};
            trace.ExpectedTargetStageDirectoryEntries =
                30 * limits.Binding.MaxDirectoryEntriesPerPass;
            trace.ExpectedTargetStageDirectoryRecordBytes =
                30 * limits.Binding.MaxDirectoryBytesPerPass;
            trace.ExpectedTargetStageDirectoryQueries =
                30 * limits.Binding.MaxDirectoryQueryCallsPerPass;
            trace.ExpectTargetStageCreation = true;
        };

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            limits.FutureProtocol.MaxPostStageScopeScanBytes =
                review.Preview.AppliedScanLimits().MaxAggregateBytes;
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            const auto result = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks);

            const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
            const auto p1Path = journalDirectory / "create-intent-0.bfjournal";
            const auto p2Path = journalDirectory / "create-stage-0.bfjournal";
            const auto p1Temporary = journalDirectory / ".bf-journal-publish-stage-0-0.tmp";
            const auto p2Temporary = journalDirectory / ".bf-journal-publish-stage-0-1.tmp";
            const auto stagePath = root.Path() / "src" / ".bf-journal-stage-0-0.tmp";
            const auto destinationPath = root.Path() / "src" / "new.bin";
            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.StageBoundRecordPublished && std::filesystem::exists(p1Path) &&
                std::filesystem::exists(p2Path),
                "B2b must publish a complete linked phase-one and stage-bound record pair: status=" +
                    std::to_string(static_cast<int>(result.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(result.Reason)) + ", p1=" +
                    std::to_string(result.IntentJournalPublished) + ", stage=" +
                    std::to_string(result.TargetStageCreated) + ", p2=" +
                    std::to_string(result.StageBoundRecordPublished) + ", scope=" +
                    std::to_string(result.PostStageScopeScanAttempted) + "/" +
                    std::to_string(result.PostStageScopeScanMatched) + ", scanBytes=" +
                    std::to_string(result.PostStageScopeScanBytesObserved) + "/" +
                    std::to_string(result.PostStageScopeScanBytesReserved) + ", scanDiags=" +
                    std::to_string(result.PostStageScopeDiagnosticsObserved) + "/" +
                    std::to_string(result.PostStageScopeFirstDiagnosticCode) + ", names=" +
                    std::to_string(result.NativeNameProbesObserved) + "/" +
                    std::to_string(result.NativeNameProbesReserved) + ", stream=" +
                    std::to_string(result.StageBoundRecordStreamMetadataQueriesObserved) +
                    "/" + std::to_string(result.StageBoundRecordStreamMetadataQueriesReserved) +
                    ", streamBytes=" +
                    std::to_string(result.StageBoundRecordStreamMetadataBytesParsed) + "/" +
                    std::to_string(result.StageBoundRecordStreamMetadataBytesReserved));
            const auto p1Bytes = ReadBytes(p1Path);
            const auto p2Bytes = ReadBytes(p2Path);
            auto p1 = CreationRecoveryCodec{}.DecodeIntent(
                std::as_bytes(std::span(p1Bytes.data(), p1Bytes.size())), limits.Codec);
            auto p2 = CreationRecoveryCodec{}.DecodeStageRecord(
                std::as_bytes(std::span(p2Bytes.data(), p2Bytes.size())), limits.Codec);
            Require(p1.Succeeded() && p2.Succeeded() &&
                CreationRecoveryCodec{}.ValidatePair(
                    *p1.Record, *p2.Record, limits.Codec).Succeeded(),
                "B2b must publish the exact linked phase-one and stage-bound records");
            const auto inspected = RecoveryJournalStore{}.InspectCreationRecovery(
                root.Path(), 0);

            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.Reason == CreationApprovalSessionReason::None &&
                result.AllApprovalsGranted && trace.Next == 6 && trace.ViewValid &&
                result.PostStageScopeScanAttempted && result.PostStageScopeScanMatched &&
                result.PostStageExpectedStageExclusionObserved &&
                result.PostStageExpectedIntentExclusionObserved &&
                result.PostStageScopeSemanticFingerprint.has_value() &&
                result.PostStageScopeScanBytesObserved <=
                    result.PostStageScopeScanBytesReserved &&
                result.ProtocolResourcePlan.PhaseTwoStagePublication.FullScopeScanBytes ==
                    review.Preview.AppliedScanLimits().MaxAggregateBytes &&
                result.StageBoundRecordPublished && result.StageBoundRecordRenameSucceeded &&
                result.StageBoundRecordContentVerified &&
                result.StageBoundRecordTemporaryContentVerified &&
                result.StageBoundRecordPinnedForContinuation &&
                result.StageBoundRecordFinalVerificationAttempted &&
                result.StageBoundRecordFinalVerificationSucceeded &&
                result.StageBoundRecordPinnedAndScopeFinalVerificationSucceeded &&
                result.StageBoundRecordWriteBytesObserved == p2Bytes.size() &&
                result.StageBoundRecordReadBytesObserved == 3ull * p2Bytes.size() &&
                result.StageBoundRecordTransferBytesReserved == 4ull * p2Bytes.size() &&
                result.StageBoundIntentReadBytesObserved == 3ull * p1Bytes.size() &&
                result.StageBoundTargetReadBytesObserved == 3ull * desiredBytes.size() &&
                result.TargetStageContentVerified &&
                result.TargetStageFinalVerificationSucceeded &&
                result.DestinationAbsentAtFinalProbe && !result.DestinationInstalled &&
                result.NativeNameProbesReserved == 83 &&
                result.NativeNameProbesObserved == 83 &&
                result.StageBoundRecordStreamMetadataQueriesObserved == 19 &&
                result.StageBoundRecordStreamMetadataQueriesObserved <=
                    result.StageBoundRecordStreamMetadataQueriesReserved &&
                result.StageBoundRecordStreamMetadataBytesReserved ==
                    19u * 8u * 1024u &&
                result.StageBoundRecordStreamMetadataBytesParsed > 0 &&
                result.StageBoundRecordStreamMetadataBytesParsed <=
                    result.StageBoundRecordStreamMetadataBytesReserved &&
                result.NativePinsHeldAtPrivateContinuationBoundary &&
                result.NativeHandlesReleased &&
                inspected.Status() == CreationRecoveryInspectionStatus::Complete &&
                inspected.Conclusion() ==
                    CreationRecoveryConclusion::PairedStagePresentDestinationAbsent,
                "B2b publication, approval, scope verification, or accounting mismatch");
            Require(ReadBytes(stagePath) == desiredBytes &&
                !std::filesystem::exists(destinationPath) &&
                !std::filesystem::exists(p1Temporary) &&
                !std::filesystem::exists(p2Temporary) &&
                std::filesystem::exists(p1Path) && std::filesystem::exists(p2Path),
                "B2b must retain exact staged bytes and both records without installing the destination");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(),
                Manifest({File("new", "/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            trace.ExpectedRelativePath = "new.bin";
            trace.ExpectedTargetStageRelativePath = ".bf-journal-stage-0-0.tmp";
            trace.ExpectedParentPaths.clear();
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            const auto result = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "new.bin", 0, limits, callbacks);
            const auto ordinaryScan =
                Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(
                    root.Path());
            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.PostStageScopeScanMatched && result.StageBoundRecordPublished &&
                result.StageBoundRecordPinnedAndScopeFinalVerificationSucceeded &&
                result.DestinationAbsentAtFinalProbe &&
                std::filesystem::exists(root.Path() / ".bf-journal-stage-0-0.tmp") &&
                !std::filesystem::exists(root.Path() / "new.bin") &&
                ordinaryScan.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
                "root-level pinned-stage scan must use only its verified writable root and preserve ordinary scan behavior");
        }

        for (const bool oneBelow : {false, true})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            constexpr std::size_t ExactProtocolStreamBytes = 32u * 8u * 1024u;
            limits.FutureProtocol.MaxStreamMetadataQueryBytes =
                ExactProtocolStreamBytes - static_cast<std::size_t>(oneBelow);
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            const auto bounded = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks);
            if (oneBelow)
            {
                Require(bounded.Status == CreationApprovalSessionStatus::Blocked &&
                    bounded.Reason == CreationApprovalSessionReason::LimitExceeded &&
                    bounded.ScanBytesObserved == 0 && trace.Next == 1 &&
                    !bounded.IntentJournalPublished && !bounded.TargetStageCreated &&
                    !bounded.StageBoundRecordTemporaryCreated &&
                    !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                        "create-intent-0.bfjournal") &&
                    !std::filesystem::exists(root.Path() / "src" /
                        ".bf-journal-stage-0-0.tmp"),
                    "one byte below the aggregate stream-buffer reservation must fail before scan or effects");
            }
            else
            {
                Require(bounded.Status == CreationApprovalSessionStatus::Ready &&
                    bounded.StageBoundRecordStreamMetadataBytesReserved ==
                        19u * 8u * 1024u &&
                    bounded.StageBoundRecordStreamMetadataBytesParsed <=
                        bounded.StageBoundRecordStreamMetadataBytesReserved &&
                    bounded.ProtocolResourcePlan.Ready,
                    "the exact aggregate stream-buffer reservation must complete B2b");
            }
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            callbacks.StagePublication = nullptr;
            const auto missing = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(missing.Status == CreationApprovalSessionStatus::Blocked &&
                missing.Reason == CreationApprovalSessionReason::MissingApproval &&
                missing.ScanBytesObserved == 0 && trace.Next == 1 &&
                !missing.IntentJournalPublished && !missing.TargetStageCreated &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal"),
                "a missing phase-two approval must be rejected before initial observation or effects");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterIntentJournalRename = ThrowAtIntentRename;
            const auto interrupted = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
                interrupted.Reason == CreationApprovalSessionReason::PublicationUncertain &&
                interrupted.IntentJournalRenameSucceeded && interrupted.IntentJournalPublished &&
                interrupted.IntentJournalPublicationUncertain &&
                !interrupted.IntentJournalFinalVerificationSucceeded &&
                !interrupted.TargetStageCreated &&
                !interrupted.StageBoundRecordTemporaryCreated &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                !std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp"),
                "a phase-one rename exception must remain visible when B2b was requested");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterStageRecordTemporaryCreated = ThrowAtStageRecordTemporaryCreated;
            const auto interrupted = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            const auto p2Temporary = root.Path() / ".bootstrapforge" / "journals" /
                ".bf-journal-publish-stage-0-1.tmp";
            Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
                interrupted.Reason == CreationApprovalSessionReason::UnexpectedFailure &&
                interrupted.IntentJournalPublished &&
                interrupted.IntentJournalFinalVerificationSucceeded &&
                interrupted.TargetStageCreated && interrupted.TargetStageResidualPossible &&
                interrupted.StageBoundRecordTemporaryCreated &&
                interrupted.StageBoundRecordTemporaryResidualPossible &&
                !interrupted.StageBoundRecordTemporaryWriteStarted &&
                !interrupted.StageBoundRecordTemporaryFlushed &&
                !interrupted.StageBoundRecordTemporaryContentVerified &&
                interrupted.StageBoundRecordWriteBytesObserved == 0 &&
                !interrupted.StageBoundRecordPublished && !interrupted.DestinationInstalled &&
                std::filesystem::exists(p2Temporary) && ReadBytes(p2Temporary).empty() &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "the create-boundary hook must run immediately after exclusive empty-temp creation");
        }

        for (const bool throwAfterPin : {false, true})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            if (throwAfterPin)
                hooks.AfterStageRecordPinned = ThrowAtStageRecordPinned;
            else
                hooks.AfterStageRecordRename = ThrowAtStageRecordRename;
            const auto interrupted = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            const auto p2Path = root.Path() / ".bootstrapforge" / "journals" /
                "create-stage-0.bfjournal";
            Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
                interrupted.Reason == (throwAfterPin
                    ? CreationApprovalSessionReason::UnexpectedFailure
                    : CreationApprovalSessionReason::PublicationUncertain) &&
                interrupted.IntentJournalPublished &&
                interrupted.IntentJournalFinalVerificationSucceeded &&
                interrupted.TargetStageCreated && interrupted.TargetStageResidualPossible &&
                interrupted.StageBoundRecordPublished &&
                interrupted.StageBoundRecordRenameSucceeded &&
                interrupted.StageBoundRecordContentVerified == throwAfterPin &&
                interrupted.StageBoundRecordPinnedForContinuation == throwAfterPin &&
                interrupted.StageBoundRecordPublicationUncertain == !throwAfterPin &&
                interrupted.StageBoundRecordFinalVerificationAttempted == throwAfterPin &&
                !interrupted.StageBoundRecordFinalVerificationSucceeded &&
                interrupted.StageBoundRecordTemporaryResidualPossible == false &&
                std::filesystem::exists(p2Path) && !interrupted.DestinationInstalled &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "phase-two rename/pin exception accounting mismatch: pin=" +
                    std::to_string(throwAfterPin) + ", status=" +
                    std::to_string(static_cast<int>(interrupted.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(interrupted.Reason)) + ", pub=" +
                    std::to_string(interrupted.StageBoundRecordPublished) + ", rename=" +
                    std::to_string(interrupted.StageBoundRecordRenameSucceeded) + ", content=" +
                    std::to_string(interrupted.StageBoundRecordContentVerified) + ", pinned=" +
                    std::to_string(interrupted.StageBoundRecordPinnedForContinuation) +
                    ", uncertain=" +
                    std::to_string(interrupted.StageBoundRecordPublicationUncertain) +
                    ", finalAttempt=" +
                    std::to_string(interrupted.StageBoundRecordFinalVerificationAttempted) +
                    ", tempResidual=" +
                    std::to_string(interrupted.StageBoundRecordTemporaryResidualPossible));
        }

        for (const bool throwFromApproval : {false, true})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            trace.DenyStep = throwFromApproval ? -1 : 5;
            trace.ThrowStep = throwFromApproval ? 5 : -1;
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            const auto stopped = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(stopped.Status == CreationApprovalSessionStatus::Denied &&
                stopped.Reason == (throwFromApproval
                    ? CreationApprovalSessionReason::ApprovalThrew
                    : CreationApprovalSessionReason::ApprovalDenied) &&
                trace.Next == 6 && stopped.IntentJournalPublished &&
                stopped.TargetStageCreated && stopped.TargetStageResidualPossible &&
                !stopped.StageBoundRecordPublished &&
                !stopped.StageBoundRecordTemporaryCreated && !stopped.DestinationInstalled &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "phase-two refusal must retain P1 and stage without publishing P2 or installing destination");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            trace.AddUnexpectedProtectedArtifactAfterApprovals = true;
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            const auto drift = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.Reason == CreationApprovalSessionReason::FreshScanChanged &&
                drift.PostStageScopeScanAttempted && !drift.PostStageScopeScanMatched &&
                drift.IntentJournalPublished && drift.TargetStageCreated &&
                !drift.StageBoundRecordPublished && !drift.DestinationInstalled &&
                std::filesystem::exists(root.Path() / "late.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "the postapproval scan must reject an unrelated protected-artifact exclusion");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterStageRecordPinned = CreateDestinationAfterStageRecordPin;
            const auto drift = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.StageBoundRecordPublished && drift.StageBoundRecordContentVerified &&
                drift.StageBoundRecordPinnedForContinuation &&
                drift.StageBoundRecordFinalVerificationAttempted &&
                !drift.StageBoundRecordFinalVerificationSucceeded &&
                !drift.StageBoundRecordPinnedAndScopeFinalVerificationSucceeded &&
                !drift.DestinationAbsentAtFinalProbe && !drift.DestinationInstalled &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal") &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                ReadBytes(root.Path() / "src" / "new.bin") ==
                    "late destination after phase two",
                "a destination appearing after phase-two pinning must invalidate the continuation");
        }

        for (const bool addTemporary : {false, true})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterStageRecordFinalReadback = addTemporary
                ? CreatePhaseTwoTemporaryAfterFinalReadback
                : CreateDestinationAfterStageRecordFinalReadback;
            const auto drift = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            const auto destination = root.Path() / "src" / "new.bin";
            const auto p2Temporary = root.Path() / ".bootstrapforge" / "journals" /
                ".bf-journal-publish-stage-0-1.tmp";
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.Reason == (addTemporary
                    ? CreationApprovalSessionReason::ArtifactNameOccupied
                    : CreationApprovalSessionReason::DestinationNameOccupied) &&
                drift.StageBoundRecordPublished && drift.StageBoundRecordContentVerified &&
                drift.StageBoundRecordPinnedForContinuation &&
                drift.StageBoundRecordFinalVerificationAttempted &&
                !drift.StageBoundRecordFinalVerificationSucceeded &&
                !drift.StageBoundRecordPinnedAndScopeFinalVerificationSucceeded &&
                !drift.StageBoundRecordPublicationUncertain &&
                !drift.DestinationAbsentAtFinalProbe && !drift.DestinationInstalled &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal") &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                (addTemporary ? std::filesystem::exists(p2Temporary)
                              : std::filesystem::exists(destination)),
                "a competing destination or phase-two temp after final readback must fail the final name probe");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            limits.FutureProtocol.MaxPostStageScopeScanBytes =
                review.Preview.AppliedScanLimits().MaxAggregateBytes - 1;
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            const auto capped = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                capped.ScanBytesObserved == 0 && trace.Next == 1 &&
                !capped.IntentJournalPublished && !capped.TargetStageCreated &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                !std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp"),
                "an insufficient separately approved poststage scan cap must fail before I/O/effects");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = StageRecordPublicationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits);
            auto callbacks = MakeStageRecordPublicationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterStageRecordTemporaryFlushed = CreatePhaseTwoRecordAfterIntentPin;
            const auto collision = LiveExactFileCreationIntentTestAccess::
                PublishStageRecordAfterTargetStage(
                    LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                    root.Path(), "src/new.bin", 0, limits, callbacks, &hooks);
            const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.Reason == CreationApprovalSessionReason::ArtifactNameOccupied &&
                collision.IntentJournalPublished && collision.TargetStageCreated &&
                !collision.StageBoundRecordPublished &&
                collision.StageBoundRecordTemporaryCreated &&
                collision.StageBoundRecordTemporaryResidualPossible &&
                collision.StageBoundRecordWriteBytesObserved > 0 &&
                !collision.DestinationInstalled &&
                ReadBytes(journalDirectory / "create-stage-0.bfjournal") ==
                    "late phase two record" &&
                std::filesystem::exists(journalDirectory /
                    ".bf-journal-publish-stage-0-1.tmp") &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "phase-two no-replace collision must preserve the competitor and report our temp residue");
        }
    }

    void TestPhaseTwoCDestinationInstallation()
    {
        const auto configureTrace = [&](ApprovalTrace& trace,
            const std::filesystem::path& root,
            const CreationApprovalSessionLimits& limits,
            const std::string& desiredBytes)
        {
            trace.Workspace = root;
            trace.ExpectedDesiredBytes = desiredBytes;
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            trace.ExpectedOperationScanBytes = limits.MaxAggregateScanBytes;
            trace.ExpectedTargetStageDirectoryEntries =
                limits.Binding.MaxDirectoryEntriesPerPass * 30;
            trace.ExpectedTargetStageDirectoryRecordBytes =
                limits.Binding.MaxDirectoryBytesPerPass * 30;
            trace.ExpectedTargetStageDirectoryQueries =
                limits.Binding.MaxDirectoryQueryCallsPerPass * 30;
        };

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            const std::string desiredBytes("R\0", 2);
            auto review = MakeReview(root.Path(), Manifest({
                File("new", "/new.bin", desiredBytes)}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, desiredBytes);
            trace.ExpectedRelativePath = "new.bin";
            trace.ExpectedTargetStageRelativePath = ".bf-journal-stage-0-0.tmp";
            trace.ExpectedParentPaths.clear();
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            const auto result = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "new.bin", 0, limits, callbacks);
            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.DestinationInstalled && result.DestinationFinalVerificationSucceeded &&
                result.DestinationFinalContentVerified &&
                result.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::VerifiedAbsent &&
                ReadBytes(root.Path() / "new.bin") == desiredBytes,
                "root-level C installation must preserve exact NUL-containing bytes; status=" +
                    std::to_string(static_cast<int>(result.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(result.Reason)) + ", install=" +
                    std::to_string(result.DestinationInstallationAttempted) + "/" +
                    std::to_string(result.DestinationInstalled) + ", verify=" +
                    std::to_string(result.DestinationContentVerified) + "/" +
                    std::to_string(result.DestinationFinalVerificationSucceeded) + ", names=" +
                    std::to_string(result.DestinationPresentAtFinalProbe) + "/" +
                    std::to_string(result.TargetStageAbsentAtFinalProbe) + "/" +
                    std::to_string(result.DestinationTemporaryArtifactsAbsentAtFinalProbe) +
                    ", chains=" + std::to_string(result.DestinationJournalChainFinalVerified) +
                    "/" + std::to_string(result.DestinationParentChainFinalVerified) +
                    ", callbacks=" + std::to_string(trace.Next) + "/" +
                    std::to_string(trace.ViewValid) + "/" +
                    std::to_string(trace.ValidationFailureMask) +
                    ", probes=" + std::to_string(result.DestinationInstallNameProbesObserved) +
                    ", journalRead=" +
                    std::to_string(result.DestinationInstallJournalReadBytesObserved) +
                    ", native=" +
                    std::to_string(result.DestinationInstallNativeStatus));
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            const std::string desiredBytes("A\0B", 3);
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = DestinationInstallationLimits();
            limits.FutureProtocol.MaxTargetTransferBytes =
                9ull * desiredBytes.size();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, desiredBytes);
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            CreationApprovalSessionTestHooks pinHooks;
            pinHooks.AfterDestinationFinalContentReadback =
                VerifyDestinationWriterAndRenameDenied;
            const auto result = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits, callbacks,
                    &pinHooks);
            const auto installedPath = root.Path() / "src" / "new.bin";
            const auto installedBytesImmediatelyAfterReturn =
                std::filesystem::exists(installedPath)
                    ? ReadBytes(installedPath) : std::string("<missing>");
            const auto journalDirectory = root.Path() / ".bootstrapforge" / "journals";
            const auto intentPath = journalDirectory / "create-intent-0.bfjournal";
            const auto stageRecordPath = journalDirectory / "create-stage-0.bfjournal";
            const auto intentTemp = journalDirectory /
                ".bf-journal-publish-stage-0-0.tmp";
            const auto stageTemp = journalDirectory /
                ".bf-journal-publish-stage-0-1.tmp";
            const auto targetStage = root.Path() / "src" /
                ".bf-journal-stage-0-0.tmp";
            const auto inspected = RecoveryJournalStore{}.InspectCreationRecovery(
                root.Path(), 0);
            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.Reason == CreationApprovalSessionReason::None &&
                result.AllApprovalsGranted && trace.ViewValid && trace.Next == 7 &&
                result.DestinationInstallationApprovalCalls == 1 &&
                result.DestinationInstallationApproved &&
                result.PreInstallScopeScanAttempted && result.PreInstallScopeScanMatched &&
                result.PreInstallScopeScanBytesObserved <=
                    result.PreInstallScopeScanBytesReserved &&
                result.ProtocolResourcePlan.DestinationInstallation.FullScopeScanBytes ==
                    review.Preview.AppliedScanLimits().MaxAggregateBytes &&
                result.DestinationAbsentBeforeInstall &&
                result.DestinationInstallationAttempted && result.DestinationInstalled &&
                result.DestinationContentVerified &&
                result.DestinationFinalVerificationAttempted &&
                result.DestinationFinalVerificationSucceeded &&
                result.DestinationPresentAtFinalProbe &&
                result.TargetStageAbsentAtFinalProbe &&
                result.DestinationTemporaryArtifactsAbsentAtFinalProbe &&
                !result.DestinationAbsentAtFinalProbe &&
                !result.DestinationInstallOutcomeUncertain &&
                !result.TargetStageResidualPossible &&
                result.DestinationInstallJournalReadBytesObserved ==
                    result.DestinationInstallJournalReadBytesReserved &&
                result.DestinationInstallTargetReadBytesObserved ==
                    result.DestinationInstallTargetReadBytesReserved &&
                result.DestinationInstallTargetReadBytesReserved ==
                    3ull * desiredBytes.size() &&
                result.DestinationInstallCodecInputSpanBytesObserved ==
                    result.DestinationInstallCodecInputSpanBytesReserved &&
                result.DestinationInstallStreamMetadataQueriesObserved == 15 &&
                result.DestinationInstallStreamMetadataQueriesReserved == 15 &&
                result.DestinationInstallStreamMetadataBytesReserved ==
                    15u * 8u * 1024u &&
                result.DestinationFinalContentVerified &&
                result.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::VerifiedAbsent &&
                result.DestinationInstallStreamMetadataBytesParsed > 0 &&
                result.DestinationInstallNameProbesObserved == 12 &&
                result.NativeNameProbesObserved == result.NativeNameProbesReserved &&
                result.NativeNameProbesReserved == 95 &&
                result.NativePinsHeldAtPrivateContinuationBoundary &&
                result.NativeHandlesReleased &&
                trace.DestinationWriteDeniedWhilePinned &&
                trace.DestinationRenameDeniedWhilePinned &&
                !std::filesystem::exists(targetStage) &&
                !std::filesystem::exists(intentTemp) &&
                !std::filesystem::exists(stageTemp) &&
                std::filesystem::exists(intentPath) &&
                std::filesystem::exists(stageRecordPath) &&
                installedBytesImmediatelyAfterReturn == desiredBytes &&
                inspected.Status() == CreationRecoveryInspectionStatus::Complete &&
                inspected.Conclusion() ==
                    CreationRecoveryConclusion::PairedDestinationPresentStageAbsent,
                "C must install exact approved bytes with both verified records retained and all final checks complete; status=" +
                    std::to_string(static_cast<int>(result.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(result.Reason)) + ", scans=" +
                    std::to_string(result.PreInstallScopeScanAttempted) + "/" +
                    std::to_string(result.PreInstallScopeScanMatched) + ", callbacks=" +
                    std::to_string(trace.Next) + "/" + std::to_string(trace.ViewValid) +
                    "/" + std::to_string(trace.ValidationFailureMask) + "/" +
                    std::to_string(trace.DestinationPlanFailureMask) + ", install=" +
                    std::to_string(result.DestinationInstallationAttempted) + "/" +
                    std::to_string(result.DestinationInstalled) + "/" +
                    std::to_string(result.DestinationContentVerified) + "/" +
                    std::to_string(result.DestinationFinalVerificationSucceeded) +
                    ", callbacks=" + std::to_string(trace.Next) + "/" +
                    std::to_string(trace.ViewValid) + "/" +
                    std::to_string(result.AllApprovalsGranted) +
                    ", native=0x" + [&]()
                    {
                        constexpr char digits[] = "0123456789abcdef";
                        std::string text(8, '0');
                        auto value = result.DestinationInstallNativeStatus;
                        for (std::size_t index = 0; index < text.size(); ++index)
                        {
                            text[text.size() - index - 1] = digits[value & 0xfu];
                            value >>= 4u;
                        }
                        return text;
                    }() + ", bytes=" +
                    std::to_string(result.DestinationInstallTargetReadBytesObserved) + "/" +
                    std::to_string(result.DestinationInstallTargetReadBytesReserved) + ", jbytes=" +
                    std::to_string(result.DestinationInstallJournalReadBytesObserved) + "/" +
                    std::to_string(result.DestinationInstallJournalReadBytesReserved) +
                    ", codec=" +
                    std::to_string(result.DestinationInstallCodecInputSpanBytesObserved) + "/" +
                    std::to_string(result.DestinationInstallCodecInputSpanBytesReserved) +
                    ", streams=" +
                    std::to_string(result.DestinationInstallStreamMetadataQueriesObserved) + "/" +
                    std::to_string(result.DestinationInstallStreamMetadataQueriesReserved) +
                    ", names=" +
                    std::to_string(result.DestinationInstallNameProbesObserved) + "/" +
                    std::to_string(result.NativeNameProbesObserved) + "/" +
                    std::to_string(result.NativeNameProbesReserved) +
                    ", inspect=" + std::to_string(static_cast<int>(inspected.Status())) + "/" +
                    std::to_string(static_cast<int>(inspected.Conclusion())));
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            const std::string desiredBytes;
            auto review = MakeReview(root.Path(), Manifest({
                File("empty", "/empty.bin", desiredBytes)}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, desiredBytes);
            trace.ExpectedRelativePath = "empty.bin";
            trace.ExpectedLogicalId = "empty";
            trace.ExpectedTargetStageRelativePath = ".bf-journal-stage-0-0.tmp";
            trace.ExpectedParentPaths.clear();
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            const auto result = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "empty.bin", 0, limits, callbacks);
            const auto inspected = RecoveryJournalStore{}.InspectCreationRecovery(
                root.Path(), 0);
            Require(result.Status == CreationApprovalSessionStatus::Ready &&
                result.DestinationInstalled && result.DestinationContentVerified &&
                result.DestinationFinalContentVerified &&
                result.DestinationFinalVerificationSucceeded &&
                result.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::VerifiedAbsent &&
                std::filesystem::exists(root.Path() / "empty.bin") &&
                std::filesystem::file_size(root.Path() / "empty.bin") == 0 &&
                inspected.Status() == CreationRecoveryInspectionStatus::Complete &&
                inspected.Conclusion() ==
                    CreationRecoveryConclusion::PairedDestinationPresentStageAbsent &&
                trace.ViewValid && trace.Next == 7,
                "C must install a zero-byte destination and verify the paired recovery records; status=" +
                    std::to_string(static_cast<int>(result.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(result.Reason)) + ", install=" +
                    std::to_string(result.DestinationInstallationAttempted) + "/" +
                    std::to_string(result.DestinationInstalled) + "/" +
                    std::to_string(result.DestinationContentVerified) + "/" +
                    std::to_string(result.DestinationFinalVerificationSucceeded) +
                    ", inspect=" + std::to_string(static_cast<int>(inspected.Status())) + "/" +
                    std::to_string(static_cast<int>(inspected.Conclusion())) + ", callbacks=" +
                    std::to_string(trace.Next) + "/" + std::to_string(trace.ViewValid) + "/" +
                    std::to_string(trace.ValidationFailureMask));
        }

        for (const bool throwApproval : {false, true})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            const std::string desiredBytes = "payload";
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", desiredBytes)}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, desiredBytes);
            trace.DenyStep = throwApproval ? 0 : 6;
            trace.ThrowStep = throwApproval ? 6 : 0;
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            if (throwApproval)
                trace.DenyStep = 0;
            const auto denied = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(denied.Status == CreationApprovalSessionStatus::Denied &&
                denied.StageBoundRecordPublished && denied.TargetStageCreated &&
                denied.DestinationInstallationApprovalCalls == 1 &&
                !denied.DestinationInstallationApproved &&
                !denied.DestinationInstallationAttempted &&
                !denied.PreInstallScopeScanAttempted &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "installation denial/exception must retain paired records and stage without destination mutation");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            callbacks.DestinationInstallation = nullptr;
            const auto missing = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(missing.Status == CreationApprovalSessionStatus::Blocked &&
                missing.Reason == CreationApprovalSessionReason::MissingApproval &&
                trace.Next == 1 && !missing.JournalOrStageWasWritten &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal"),
                "missing destination installation authorization must fail before effects");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            trace.AddScopeEntryAfterApprovals = true;
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            const auto drift = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.DestinationInstallationApproved &&
                drift.PreInstallScopeScanAttempted && !drift.PreInstallScopeScanMatched &&
                !drift.DestinationInstallationAttempted &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                std::filesystem::exists(root.Path() / "late.txt") &&
                std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp"),
                "the postapproval fourth scan must block unrelated workspace drift before install");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.BeforeDestinationInstallRename = CreateDestinationAtInstallRename;
            const auto collision = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits,
                    callbacks, &hooks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.Reason == CreationApprovalSessionReason::DestinationNameOccupied &&
                collision.DestinationInstallationAttempted &&
                !collision.DestinationInstalled &&
                !collision.DestinationInstallOutcomeUncertain &&
                collision.TargetStageResidualPossible &&
                ReadBytes(root.Path() / "src" / "new.bin") == "competing fixture" &&
                ReadBytes(root.Path() / "src" / ".bf-journal-stage-0-0.tmp") ==
                    "payload" &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "no-replace installation must preserve a competing destination and retain recovery evidence");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterDestinationInstallRename = ThrowAfterDestinationInstallRename;
            const auto interrupted = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits,
                    callbacks, &hooks);
            Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
                interrupted.DestinationInstallationAttempted &&
                interrupted.DestinationInstalled &&
                !interrupted.TargetStageResidualPossible &&
                interrupted.DestinationInstallOutcomeUncertain &&
                !interrupted.DestinationContentVerified &&
                !interrupted.DestinationFinalContentVerified &&
                !interrupted.DestinationFinalVerificationSucceeded &&
                interrupted.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::NotAttempted &&
                ReadBytes(root.Path() / "src" / "new.bin") == "payload" &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "post-rename exception must preserve confirmed rename and report unverified installation");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterDestinationInstallContentReadback = AddTemporaryAfterInstalledReadback;
            const auto drift = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits,
                    callbacks, &hooks);
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.DestinationInstalled && drift.DestinationContentVerified &&
                drift.DestinationFinalContentVerified &&
                !drift.DestinationFinalVerificationSucceeded &&
                drift.DestinationInstallOutcomeUncertain &&
                drift.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::NotAttempted &&
                !drift.DestinationTemporaryArtifactsAbsentAtFinalProbe &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    ".bf-journal-publish-stage-0-1.tmp") &&
                ReadBytes(root.Path() / "src" / "new.bin") == "payload",
                "final native names must reject an artifact appearing after installed-byte readback");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterDestinationFinalContentReadback =
                AddFormerTargetStageLeafAfterInstalledReadback;
            const auto drift = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits,
                    callbacks, &hooks);
            const auto formerStageName = root.Path() / "src" /
                ".bf-journal-stage-0-0.tmp";
            Require(drift.Status == CreationApprovalSessionStatus::Changed &&
                drift.DestinationInstalled && drift.DestinationContentVerified &&
                drift.DestinationFinalContentVerified &&
                !drift.DestinationFinalVerificationSucceeded &&
                drift.DestinationInstallOutcomeUncertain &&
                !drift.TargetStageResidualPossible &&
                !drift.TargetStageAbsentAtFinalProbe &&
                drift.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::PresentOrCollision &&
                ReadBytes(root.Path() / "src" / "new.bin") == "payload" &&
                ReadBytes(formerStageName) ==
                    "unowned replacement at former stage name" &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "a new object at the former stage name is a collision, not residue of the installed object");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterDestinationFinalContentReadback = ThrowAfterDestinationFinalReadback;
            const auto interrupted = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits,
                    callbacks, &hooks);
            Require(interrupted.Status == CreationApprovalSessionStatus::Unverifiable &&
                interrupted.DestinationInstalled && interrupted.DestinationContentVerified &&
                interrupted.DestinationFinalContentVerified &&
                interrupted.DestinationFinalVerificationAttempted &&
                !interrupted.DestinationFinalVerificationSucceeded &&
                interrupted.DestinationInstallOutcomeUncertain &&
                !interrupted.TargetStageResidualPossible &&
                interrupted.TargetStageNameFinalObservation ==
                    CreationFinalNameObservation::NotAttempted &&
                ReadBytes(root.Path() / "src" / "new.bin") == "payload" &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "an exception after the final exact read preserves install history without claiming final completion");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            limits.FutureProtocol.MaxStreamMetadataQueryCalls = 44;
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            const auto capped = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                trace.Next == 1 && !capped.JournalOrStageWasWritten &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal"),
                "C's cap-minus-one stream budget must be rejected before any scan or write");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            auto limits = DestinationInstallationLimits();
            limits.FutureProtocol.MaxTargetTransferBytes = 9u * 7u - 1u;
            ApprovalTrace trace;
            configureTrace(trace, root.Path(), limits, "payload");
            auto callbacks = MakeDestinationInstallationCallbacks(trace);
            trace.ExpectedFutureCaps = limits.FutureProtocol;
            const auto capped = LiveExactFileCreationIntentTestAccess::
                InstallDestinationAfterStageRecord(
                    LiveExactFileCreationIntentPreparer{}, review.Desired,
                    review.Preview, root.Path(), "src/new.bin", 0, limits, callbacks);
            Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                trace.Next == 1 && !capped.JournalOrStageWasWritten &&
                capped.DestinationInstallTargetReadBytesObserved == 0 &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                !std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp"),
                "the C target-read reservation minus one must fail before scan, approval, or effects");
        }
    }

    void TestApprovalDenialExceptionAndMissingCallbacks()
    {
        for (const int stopStep : {2, 3})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.DenyStep = stopStep;
            auto callbacks = MakeApprovalCallbacks(trace);
            const auto denied = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 91, CreationApprovalSessionLimits{}, callbacks);
            Require(denied.Status == CreationApprovalSessionStatus::Denied &&
                denied.Reason == CreationApprovalSessionReason::ApprovalDenied &&
                !denied.AllApprovalsGranted && !denied.JournalOrStageWasWritten &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-91.bfjournal"),
                "a declined approval must stop before any artifact or destination write");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.ThrowStep = 1;
            auto callbacks = MakeApprovalCallbacks(trace);
            const auto thrown = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 2, CreationApprovalSessionLimits{}, callbacks);
            Require(thrown.Status == CreationApprovalSessionStatus::Denied &&
                thrown.Reason == CreationApprovalSessionReason::ApprovalThrew &&
                thrown.BatchApprovalCalls == 1 && thrown.SelectedFileApprovalCalls == 0 &&
                !thrown.JournalOrStageWasWritten,
                "a throwing approval callback must fail closed and stop the callback sequence");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            callbacks.PublicationProtocol = nullptr;
            const auto missing = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 3, CreationApprovalSessionLimits{}, callbacks);
            Require(missing.Status == CreationApprovalSessionStatus::Blocked &&
                missing.Reason == CreationApprovalSessionReason::MissingApproval &&
                missing.ScanBytesObserved == 0 && missing.NativeNameProbesObserved == 0,
                "a missing required callback must be rejected before filesystem observation");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            CreationApprovalSessionLimits limits;
            limits.MaxAggregateScanBytes = 512ull * 1024 * 1024 - 1;
            const auto capped = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 4, limits, callbacks);
            Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                capped.ScanBytesObserved == 0 && trace.Next == 1,
                "an operation scan cap below both reviewed passes must fail before scanning or approval");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            CreationApprovalSessionLimits limits;
            limits.MaxAggregateDirectoryQueryBufferBytes =
                15u * 1'024u * 64u * 1'024u - 1;
            const auto capped = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 7, limits, callbacks);
            Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                capped.DirectoryQueryBufferBytesProvided == 0 && trace.Next == 1,
                "a directory-query reservation cap one byte too small must fail before the first scan");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            CreationApprovalSessionLimits limits;
            limits.FutureProtocol.MaxCodecWorkBytes = 0;
            const auto capped = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 8, limits, callbacks);
            Require(capped.Status == CreationApprovalSessionStatus::Blocked &&
                capped.Reason == CreationApprovalSessionReason::LimitExceeded &&
                capped.ScanBytesObserved == 0 && trace.Next == 1,
                "an invalid future-effect cap must fail before scanning or approval");
        }
    }

    void TestApprovalTimeScopeAndDestinationDrift()
    {
        for (const bool addDestination : {true, false})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.AddDestinationAfterApprovals = addDestination;
            trace.AddScopeEntryAfterApprovals = !addDestination;
            auto callbacks = MakeApprovalCallbacks(trace);
            const auto result = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 5, CreationApprovalSessionLimits{}, callbacks);
            Require(result.Status == CreationApprovalSessionStatus::Changed &&
                !result.SecondFullScanMatched && !result.DestinationAbsentAtFinalProbe &&
                result.AllApprovalsGranted && trace.Next == 4 &&
                !result.JournalOrStageWasWritten,
                "approval-time destination or workspace drift must be rejected by full rescanning");
            Require(addDestination == std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-5.bfjournal"),
                "revalidation must not overwrite or publish over a caller-created object");
        }

        TempRoot root;
        PrepareApprovalWorkspace(root.Path());
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        ApprovalTrace trace;
        trace.Workspace = root.Path();
        trace.AddDestinationAfterSecondScan = true;
        auto callbacks = MakeApprovalCallbacks(trace);
        CreationApprovalSessionTestHooks hooks;
        hooks.AfterSecondScanBeforeFinalProbe = CreateLeafAfterSecondApprovalScan;
        const auto finalProbe = LiveExactFileCreationIntentTestAccess::Coordinate(
            LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
            root.Path(), "src/new.bin", 6, CreationApprovalSessionLimits{}, callbacks, &hooks);
        Require(finalProbe.Status == CreationApprovalSessionStatus::Changed &&
            finalProbe.Reason == CreationApprovalSessionReason::DestinationNameOccupied &&
            finalProbe.AllApprovalsGranted && finalProbe.SecondFullScanMatched &&
            !finalProbe.DestinationAbsentAtFinalProbe &&
            std::filesystem::exists(root.Path() / "src" / "new.bin") &&
            !finalProbe.JournalOrStageWasWritten,
            "the final handle-relative absence check must catch a leaf arriving after the second scan (reason=" +
                std::to_string(static_cast<int>(finalProbe.Reason)) + ", probes=" +
                std::to_string(finalProbe.NativeNameProbesObserved) + "/" +
                std::to_string(finalProbe.NativeNameProbesReserved) + ")");
    }

    void TestCallerEvidenceRevalidationPrecedesSecondScan()
    {
        const auto runReplacementCase = [&](std::string replacementManifest,
            const Infrastructure::Filesystem::PhysicalSnapshotLimits& initialLimits,
            const Infrastructure::Filesystem::PhysicalSnapshotLimits& replacementLimits)
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            const std::string originalManifest = Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")});
            auto review = MakeReviewWithScanLimits(root.Path(), originalManifest, initialLimits);
            auto replacement = MakeReviewWithScanLimits(root.Path(), replacementManifest,
                replacementLimits);
            const auto firstScan = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.
                ScanDetailed(root.Path(), initialLimits);
            Require(firstScan.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
                "The caller-evidence fixture baseline scan must be complete.");

            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.CallerReview = &review;
            trace.ReplacementReview = &replacement;
            trace.ReplaceReviewOnFirstApproval = true;
            auto callbacks = MakeApprovalCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterApprovalsBeforeRescan = CountBeforeApprovalRescan;
            const auto result = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 42, CreationApprovalSessionLimits{}, callbacks, &hooks);
            Require(result.Status == CreationApprovalSessionStatus::Changed &&
                result.Reason == CreationApprovalSessionReason::CallerEvidenceChanged &&
                result.AllApprovalsGranted && !result.SecondBindingAttemptStarted &&
                !result.SecondFullScanMatched && trace.BeforeRescanHookCalls == 0 &&
                result.ScanBytesObserved == firstScan.Metrics.BytesRead &&
                result.NativeHandlesReleased && !result.JournalOrStageWasWritten,
                "a replaced valid review must be rejected before the second native scan");
        };

        auto baselineLimits = Infrastructure::Filesystem::PhysicalSnapshotLimits{};
        baselineLimits.MaxEntries = 100;
        auto higherLimits = baselineLimits;
        ++higherLimits.MaxEntries;
        runReplacementCase(Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}), baselineLimits, higherLimits);

        runReplacementCase(Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "different desired bytes")}),
            baselineLimits, baselineLimits);

        TempRoot root;
        PrepareApprovalWorkspace(root.Path());
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        const auto firstScan = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.
            ScanDetailed(root.Path(), Infrastructure::Filesystem::PhysicalSnapshotLimits{});
        ApprovalTrace trace;
        trace.Workspace = root.Path();
        trace.CallerReview = &review;
        trace.MoveReviewEvidenceOnFirstApproval = true;
        auto callbacks = MakeApprovalCallbacks(trace);
        CreationApprovalSessionTestHooks hooks;
        hooks.AfterApprovalsBeforeRescan = CountBeforeApprovalRescan;
        const auto moved = LiveExactFileCreationIntentTestAccess::Coordinate(
            LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
            root.Path(), "src/new.bin", 43, CreationApprovalSessionLimits{}, callbacks, &hooks);
        Require(moved.Status == CreationApprovalSessionStatus::Changed &&
            moved.Reason == CreationApprovalSessionReason::CallerEvidenceChanged &&
            moved.AllApprovalsGranted && !moved.SecondBindingAttemptStarted &&
            !moved.SecondFullScanMatched && trace.BeforeRescanHookCalls == 0 &&
            moved.ScanBytesObserved == firstScan.Metrics.BytesRead &&
            moved.NativeHandlesReleased && !moved.JournalOrStageWasWritten,
            "moved-from desired/reviewed evidence must fail before another scan");
    }

    void TestJournalRootAndArtifactPreflight()
    {
        {
            TempRoot root;
            std::filesystem::create_directory(root.Path() / "src");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            const auto missingDirectory = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 13, CreationApprovalSessionLimits{}, callbacks);
            Require(missingDirectory.Status == CreationApprovalSessionStatus::Unverifiable &&
                missingDirectory.Reason == CreationApprovalSessionReason::JournalDirectoryUnavailable &&
                trace.Next == 1,
                "a missing conventional journal directory must block before approval");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            WriteBytes(root.Path() / ".bootstrapforge" / "journals" /
                "create-intent-14.bfjournal", "occupied fixture artifact");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            const auto collision = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 14, CreationApprovalSessionLimits{}, callbacks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.Reason == CreationApprovalSessionReason::ArtifactNameOccupied &&
                trace.Next == 1 &&
                ReadBytes(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-14.bfjournal") == "occupied fixture artifact",
                "a derived record collision must be preserved and rejected before approval");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            WriteBytes(root.Path() / ".bootstrapforge" / "journals" /
                "create-stage-15.bfjournal", "occupied stage record");
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            auto callbacks = MakeApprovalCallbacks(trace);
            const auto collision = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 15, CreationApprovalSessionLimits{}, callbacks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.Reason == CreationApprovalSessionReason::ArtifactNameOccupied &&
                trace.Next == 1,
                "a preexisting stage-record name must block before approvals");
        }
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            ApprovalTrace trace;
            trace.Workspace = root.Path();
            trace.AddReservedStageLeafAfterInitialScan = true;
            auto callbacks = MakeApprovalCallbacks(trace);
            CreationApprovalSessionTestHooks hooks;
            hooks.AfterInitialBindingBeforeArtifactChecks =
                CreateReservedStageLeafAfterInitialScan;
            const auto collision = LiveExactFileCreationIntentTestAccess::Coordinate(
                LiveExactFileCreationIntentPreparer{}, review.Desired, review.Preview,
                root.Path(), "src/new.bin", 16, CreationApprovalSessionLimits{}, callbacks, &hooks);
            Require(collision.Status == CreationApprovalSessionStatus::Changed &&
                collision.Reason == CreationApprovalSessionReason::ArtifactNameOccupied &&
                trace.Next == 1,
                "a preexisting reserved stage leaf must block before approvals");
        }
    }

    struct PublicCreationApprovalTrace final
    {
        int Next = 0;
        int DenyPhase = 0;
        int ThrowPhase = 0;
        bool ViewsValid = true;
        std::uint32_t ViewFailureMask = 0;
        int FirstInvalidViewPhase = 0;
        bool Reenter = false;
        bool Reentered = false;
        bool MutateCallbackSet = false;
        int UnexpectedCallbackCalls = 0;
        std::string ExpectedPath = "src/new.bin";
        std::string ExpectedBytes;
        std::string ExpectedStagePath = "src/.bf-journal-stage-0-0.tmp";
        GuardedFileCreationApprovals* OriginalCallbacks = nullptr;
        const GuardedFileCreationRequest* ReentrantRequest = nullptr;
        GuardedFileCreationStatus NestedStatus = GuardedFileCreationStatus::Completed;
        GuardedFileCreationReason NestedReason = GuardedFileCreationReason::None;
        int CreateSiblingAtPhase = 0;
        std::filesystem::path SiblingPath;
        std::string SiblingBytes;
        int ReplaceDesiredAtPhase = 0;
        Application::Manifest::DesiredManifestValidationResult* DesiredToReplace = nullptr;
        std::optional<Application::Manifest::DesiredManifestValidationResult> ReplacementDesired;
        int MoveDesiredAtPhase = 0;
        Application::Manifest::DesiredManifestValidationResult* DesiredToMove = nullptr;
        std::optional<Application::Manifest::DesiredManifestValidationResult> MovedDesired;
        int MoveReviewedAtPhase = 0;
        ReconciliationPreview* ReviewedToMove = nullptr;
        std::optional<ReconciliationPreview> MovedReviewed;
        int ReplaceInputPairAtPhase = 0;
        Review* InputPairToReplace = nullptr;
        std::optional<Review> ReplacementReview;
    };

    bool UnexpectedGuardedCreationCallback(
        const GuardedFileCreationApprovalView&, void* rawContext)
    {
        auto& trace = *static_cast<PublicCreationApprovalTrace*>(rawContext);
        ++trace.UnexpectedCallbackCalls;
        return false;
    }

    bool PublicGuardedCreationCallback(
        const GuardedFileCreationApprovalView& view, void* rawContext)
    {
        auto& trace = *static_cast<PublicCreationApprovalTrace*>(rawContext);
        const auto expectedPhase = static_cast<GuardedFileCreationApprovalPhase>(trace.Next + 1);
        const auto expectedBytes = std::as_bytes(std::span(
            trace.ExpectedBytes.data(), trace.ExpectedBytes.size()));
        const bool phaseTwo = view.Phase ==
                GuardedFileCreationApprovalPhase::StageBoundRecordPublication ||
            view.Phase == GuardedFileCreationApprovalPhase::DestinationInstallation;
        std::uint32_t viewFailures = 0;
        if (view.Phase != expectedPhase || view.OperationId != 0 ||
            view.OperationKind != ExactFileCreationOperationKind::CreateRegularFile)
            viewFailures |= 1u;
        if (view.RequiredPreimage != ExactFileCreationPreimageState::Absent ||
            view.ReviewedDestination != ExactFileCreationObservedDestination::NotObservedInSnapshot ||
            !view.ExclusiveNoReplaceInstall)
            viewFailures |= 2u;
        if (view.SelectedRelativePath != trace.ExpectedPath ||
            view.ExactDesiredBytes.size() != expectedBytes.size() ||
            !std::equal(view.ExactDesiredBytes.begin(), view.ExactDesiredBytes.end(),
                expectedBytes.begin()) || view.DesiredSizeBytes != expectedBytes.size() ||
            !view.DesiredBlake3)
            viewFailures |= 4u;
        if (view.WorkspaceIdentity.empty() || view.RootPhysicalId.empty() ||
            view.JournalDirectoryPhysicalId.empty())
            viewFailures |= 8u;
        if (!view.IntentRecord.Available || view.IntentRecord.ExactEncodedBytes.empty() ||
            !view.IntentRecord.PayloadIntegrityBlake3 || !view.IntentRecord.FullEncodedBlake3)
            viewFailures |= 16u;
        if (view.StageBoundRecord.Available != phaseTwo || view.TargetStage.Available != phaseTwo)
            viewFailures |= 32u;
        if (!phaseTwo && (!view.TargetStage.PhysicalId.empty() ||
                !view.TargetStage.RelativePath.empty() ||
                view.TargetStage.ExactSizeBytes != 0 || view.TargetStage.ExactBlake3))
            viewFailures |= 1024u;
        if (view.ResourcePlan == nullptr || !view.ResourcePlan->Available ||
            view.ResourcePlan->LaterPhasesProvisional)
            viewFailures |= 64u;
        if (view.Locators.JournalDirectoryRelativePath != ".bootstrapforge/journals" ||
            view.Locators.IntentRecordRelativePath.find("create-intent-0.bfjournal") ==
                std::string_view::npos ||
            view.Locators.StageRecordRelativePath.find("create-stage-0.bfjournal") ==
                std::string_view::npos ||
            view.Locators.TargetStageRelativePath != trace.ExpectedStagePath)
            viewFailures |= 128u;
        if (view.OrderedParents.size() !=
                (trace.ExpectedPath.find('/') == std::string::npos ? 0u : 1u) ||
            view.DeferredScope.PreviewEntries < 1 ||
            view.AppliedLimits.MaxResultMetadataBytes == 0)
            viewFailures |= 256u;
        if (viewFailures != 0 && trace.FirstInvalidViewPhase == 0)
            trace.FirstInvalidViewPhase = static_cast<int>(view.Phase);
        trace.ViewFailureMask |= viewFailures;
        trace.ViewsValid = trace.ViewsValid && viewFailures == 0;
        if (phaseTwo)
        {
            const auto stageRecordFailure =
                view.TargetStage.PhysicalId.empty() || !view.TargetStage.ExactBlake3 ||
                view.StageBoundRecord.ExactEncodedBytes.empty() ||
                !view.StageBoundRecord.PayloadIntegrityBlake3 ||
                !view.StageBoundRecord.FullEncodedBlake3;
            if (stageRecordFailure)
            {
                trace.ViewFailureMask |= 512u;
                if (trace.FirstInvalidViewPhase == 0)
                    trace.FirstInvalidViewPhase = static_cast<int>(view.Phase);
                trace.ViewsValid = false;
            }
        }

        if (trace.Reenter && !trace.Reentered)
        {
            trace.Reentered = true;
            const auto nested = RecoveryJournalStore{}.CreateRegularFileWithRecovery(
                *trace.ReentrantRequest);
            trace.NestedStatus = nested.Status;
            trace.NestedReason = nested.Reason;
        }

        ++trace.Next;
        if (trace.MutateCallbackSet && trace.Next == 1 && trace.OriginalCallbacks != nullptr)
        {
            trace.OriginalCallbacks->SelectedFile = UnexpectedGuardedCreationCallback;
            trace.OriginalCallbacks->Protocol = nullptr;
            trace.OriginalCallbacks->Context = nullptr;
        }
        if (trace.ReplaceDesiredAtPhase == trace.Next && trace.DesiredToReplace != nullptr &&
            trace.ReplacementDesired.has_value())
            *trace.DesiredToReplace = std::move(*trace.ReplacementDesired);
        if (trace.MoveDesiredAtPhase == trace.Next && trace.DesiredToMove != nullptr)
            trace.MovedDesired.emplace(std::move(*trace.DesiredToMove));
        if (trace.MoveReviewedAtPhase == trace.Next && trace.ReviewedToMove != nullptr)
            trace.MovedReviewed.emplace(std::move(*trace.ReviewedToMove));
        if (trace.ReplaceInputPairAtPhase == trace.Next &&
            trace.InputPairToReplace != nullptr && trace.ReplacementReview.has_value())
        {
            trace.InputPairToReplace->Desired =
                std::move(trace.ReplacementReview->Desired);
            trace.InputPairToReplace->Preview =
                std::move(trace.ReplacementReview->Preview);
        }
        if (trace.CreateSiblingAtPhase == trace.Next && !trace.SiblingPath.empty())
            WriteBytes(trace.SiblingPath, trace.SiblingBytes);
        if (trace.ThrowPhase == trace.Next)
            throw std::runtime_error("fixture approval exception");
        return trace.DenyPhase != trace.Next;
    }

    GuardedFileCreationApprovals MakePublicGuardedCallbacks(
        PublicCreationApprovalTrace& trace)
    {
        GuardedFileCreationApprovals callbacks;
        callbacks.Batch = PublicGuardedCreationCallback;
        callbacks.SelectedFile = PublicGuardedCreationCallback;
        callbacks.Protocol = PublicGuardedCreationCallback;
        callbacks.IntentRecordPublication = PublicGuardedCreationCallback;
        callbacks.StageBoundRecordPublication = PublicGuardedCreationCallback;
        callbacks.DestinationInstallation = PublicGuardedCreationCallback;
        callbacks.Context = &trace;
        return callbacks;
    }

    GuardedFileCreationRequest PublicCreationRequest(
        Review& review,
        const std::filesystem::path& root,
        std::string_view selectedPath,
        const GuardedFileCreationOperationLimits& limits,
        const GuardedFileCreationApprovals& callbacks)
    {
        return GuardedFileCreationRequest{review.Desired, review.Preview, root,
            selectedPath, 0, limits, callbacks};
    }

    void TestPublicGuardedCreationAdapterSuccessAndNoOpEvidence()
    {
        const std::string bytes("A\0B", 3);
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", bytes)}));
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = bytes;
            auto callbacks = MakePublicGuardedCallbacks(trace);
            trace.OriginalCallbacks = &callbacks;
            trace.MutateCallbackSet = true;
            GuardedFileCreationOperationLimits limits;
            auto request = PublicCreationRequest(review, root.Path(), "src/new.bin",
                limits, callbacks);
            trace.ReentrantRequest = &request;
            trace.Reenter = true;
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            const auto destinationPath = root.Path() / "src" / "new.bin";
            const auto observedBytes = std::filesystem::exists(destinationPath)
                ? ReadBytes(destinationPath) : std::string("<missing>");
            const auto reportState = "status=" + std::to_string(static_cast<int>(result.Status)) +
                ", reason=" + std::to_string(static_cast<int>(result.Reason)) +
                ", phase=" + std::to_string(static_cast<int>(result.FailurePhase)) +
                ", successful=" + std::to_string(result.IsSuccessfulReport()) +
                ", views=" + std::to_string(trace.ViewsValid) +
                ", viewMask=" + std::to_string(trace.ViewFailureMask) + "/" +
                    std::to_string(trace.FirstInvalidViewPhase) +
                ", callbacks=" + std::to_string(trace.Next) +
                ", unexpected=" + std::to_string(trace.UnexpectedCallbackCalls) +
                ", handlesReleased=" + std::to_string(result.NativeHandlesReleased) +
                ", deferred=" + std::to_string(result.DeferredScope.has_value()) +
                ", plan=" + std::to_string(result.ResourcePlan.Available) + "/" +
                    std::to_string(result.ResourcePlan.LaterPhasesProvisional) +
                ", coreMetrics=" + std::to_string(result.OperationActualTotals.HasOperationCoreGroups()) +
                ", final=" + std::to_string(result.FinalNamesAndChainsVerificationSucceeded) +
                ", bytesMatch=" + std::to_string(observedBytes == bytes);
            Require(result.Status == GuardedFileCreationStatus::Completed &&
                result.IsSuccessfulReport() && trace.ViewsValid && trace.Next == 6 &&
                trace.UnexpectedCallbackCalls == 0 && trace.Reentered &&
                trace.NestedStatus == GuardedFileCreationStatus::Blocked &&
                trace.NestedReason == GuardedFileCreationReason::ReentrantCall &&
                result.OperationId == 0 && result.NativeHandlesReleased &&
                result.DeferredScope.has_value() && result.ResourcePlan.Available &&
                result.ResourcePlan.OperationTotal.FullScopeScanBytes ==
                    limits.MaxAggregateScanBytes &&
                result.ResourcePlan.BaseConcurrentHandlesReserved > 0 &&
                result.ResourcePlan.BaseConcurrentHandlesReserved <=
                    limits.MaxConcurrentNativeHandles &&
                result.ResourcePlan.BaseRetainedHandlesReserved <=
                    limits.MaxRetainedNativeHandles &&
                result.ResourcePlan.OperationTotal.AdditionalConcurrentHandlesPeak <=
                    limits.MaxFutureAdditionalConcurrentHandles &&
                result.ResourcePlan.OperationTotal.AdditionalRetainedHandlesAfterPhase <=
                    limits.MaxFutureAdditionalRetainedHandles &&
                ReadBytes(root.Path() / "src" / "new.bin") == bytes,
                "public nested creation should complete with exact approved bytes and six stable approvals (" +
                    reportState + ")");
            const auto inspected = RecoveryJournalStore{}.InspectCreationRecovery(root.Path(), 0);
            Require(inspected.Status() == CreationRecoveryInspectionStatus::Complete &&
                inspected.Conclusion() == CreationRecoveryConclusion::PairedDestinationPresentStageAbsent,
                "released public creation artifacts should inspect as paired destination evidence");

            const auto p1Path = root.Path() / ".bootstrapforge" / "journals" /
                "create-intent-0.bfjournal";
            const auto p2Path = root.Path() / ".bootstrapforge" / "journals" /
                "create-stage-0.bfjournal";
            const auto p1BeforeRepeat = ReadBytes(p1Path);
            const auto p2BeforeRepeat = ReadBytes(p2Path);
            PublicCreationApprovalTrace repeatTrace;
            repeatTrace.ExpectedBytes = bytes;
            const auto repeatCallbacks = MakePublicGuardedCallbacks(repeatTrace);
            auto repeatRequest = PublicCreationRequest(review, root.Path(), "src/new.bin",
                limits, repeatCallbacks);
            const auto repeated = RecoveryJournalStore{}.CreateRegularFileWithRecovery(repeatRequest);
            Require(repeated.Status == GuardedFileCreationStatus::Changed &&
                repeated.FailurePhase == GuardedFileCreationFailurePhase::InitialBinding &&
                repeatTrace.Next == 0 && ReadBytes(root.Path() / "src" / "new.bin") == bytes &&
                ReadBytes(p1Path) == p1BeforeRepeat && ReadBytes(p2Path) == p2BeforeRepeat,
                "repeating an operation ID must detect the changed destination without callback, overwrite, or journal retry (status=" +
                    std::to_string(static_cast<int>(repeated.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(repeated.Reason)) + ", phase=" +
                    std::to_string(static_cast<int>(repeated.FailurePhase)) + ", callbacks=" +
                    std::to_string(repeatTrace.Next) + ", p1Stable=" +
                    std::to_string(ReadBytes(p1Path) == p1BeforeRepeat) + ", p2Stable=" +
                    std::to_string(ReadBytes(p2Path) == p2BeforeRepeat) + ")");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({
                File("empty", "/empty.bin", "")}));
            PublicCreationApprovalTrace trace;
            trace.ExpectedPath = "empty.bin";
            trace.ExpectedStagePath = ".bf-journal-stage-0-0.tmp";
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            auto request = PublicCreationRequest(review, root.Path(), "empty.bin",
                limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            Require(result.Status == GuardedFileCreationStatus::Completed &&
                result.IsSuccessfulReport() && trace.ViewsValid && trace.Next == 6 &&
                std::filesystem::file_size(root.Path() / "empty.bin") == 0,
                "public root-level zero-byte creation should remain distinct from absence");
        }
    }

    void TestPublicGuardedCreationDenialAndThrowMapping()
    {
        for (int phase = 1; phase <= 6; ++phase)
        {
            for (const bool throws : {false, true})
            {
                TempRoot root;
                PrepareApprovalWorkspace(root.Path());
                const std::string bytes = "approval fixture";
                auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", bytes)}));
                PublicCreationApprovalTrace trace;
                trace.ExpectedBytes = bytes;
                trace.DenyPhase = throws ? 0 : phase;
                trace.ThrowPhase = throws ? phase : 0;
                auto callbacks = MakePublicGuardedCallbacks(trace);
                GuardedFileCreationOperationLimits limits;
                auto request = PublicCreationRequest(review, root.Path(), "src/new.bin",
                    limits, callbacks);
                const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
                const bool priorPhaseEffects = phase >= 5;
                Require(result.Status == (priorPhaseEffects
                            ? GuardedFileCreationStatus::Partial
                            : GuardedFileCreationStatus::Denied) &&
                    result.Reason == (throws
                            ? GuardedFileCreationReason::ApprovalCallbackFailed
                            : GuardedFileCreationReason::ApprovalDenied) &&
                    result.DeniedAtPhase == static_cast<GuardedFileCreationApprovalPhase>(phase) &&
                    trace.ViewsValid &&
                    trace.Next == phase && result.ApprovalInvocations[phase - 1] == 1 &&
                    result.IntentRecord.RenameSucceeded == (phase >= 5) &&
                    result.TargetStage.Created == (phase >= 5) &&
                    result.StageBoundRecord.RenameSucceeded == (phase >= 6) &&
                    !result.Installation.Attempted &&
                    !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                    (priorPhaseEffects == std::filesystem::exists(root.Path() / "src" /
                        ".bf-journal-stage-0-0.tmp")) &&
                    (priorPhaseEffects == std::filesystem::exists(root.Path() /
                        ".bootstrapforge" / "journals" / "create-intent-0.bfjournal")),
                    "each public approval denial/throw must stop at its phase with truthful prior effects");
            }
        }
    }

    void TestPublicGuardedCreationRejectsMissingAndInfeasibleInputsBeforeIo()
    {
        TempRoot root;
        std::filesystem::create_directory(root.Path() / "src");
        auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", "payload")}));
        PublicCreationApprovalTrace trace;
        trace.ExpectedBytes = "payload";
        auto callbacks = MakePublicGuardedCallbacks(trace);
        GuardedFileCreationOperationLimits limits;
        auto missing = callbacks;
        missing.DestinationInstallation = nullptr;
        auto missingRequest = PublicCreationRequest(review, root.Path(), "src/new.bin",
            limits, missing);
        const auto noCallback = RecoveryJournalStore{}.CreateRegularFileWithRecovery(missingRequest);
        Require(noCallback.Status == GuardedFileCreationStatus::Blocked &&
            noCallback.Reason == GuardedFileCreationReason::MissingApproval && trace.Next == 0 &&
            !std::filesystem::exists(root.Path() / ".bootstrapforge"),
            "missing public approval must fail before scan or journal-directory access");

        limits.MaxAggregateNativeNameProbes =
            GuardedFileCreationNativeNameProbeCount - 1;
        auto cappedRequest = PublicCreationRequest(review, root.Path(), "src/new.bin",
            limits, callbacks);
        const auto capped = RecoveryJournalStore{}.CreateRegularFileWithRecovery(cappedRequest);
        Require(capped.Status == GuardedFileCreationStatus::Blocked &&
            capped.Reason == GuardedFileCreationReason::LimitExceeded && trace.Next == 0 &&
            !capped.OperationActualTotals.Scan &&
            !std::filesystem::exists(root.Path() / ".bootstrapforge"),
            "one-under fixed native-name budget must fail before filesystem observation");

        const auto exactLocatorBytes = std::string("src/new.bin").size() +
            std::string(".bootstrapforge/journals/create-intent-0.bfjournal").size() +
            std::string(".bootstrapforge/journals/create-stage-0.bfjournal").size() +
            std::string(".bootstrapforge/journals/.bf-journal-publish-stage-0-0.tmp").size() +
            std::string(".bootstrapforge/journals/.bf-journal-publish-stage-0-1.tmp").size() +
            std::string("src/.bf-journal-stage-0-0.tmp").size();
        {
            TempRoot exactRoot;
            PrepareApprovalWorkspace(exactRoot.Path());
            auto exactReview = MakeReview(exactRoot.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            PublicCreationApprovalTrace exactTrace;
            exactTrace.ExpectedBytes = "payload";
            auto exactCallbacks = MakePublicGuardedCallbacks(exactTrace);
            auto exactLimits = GuardedFileCreationOperationLimits{};
            exactLimits.MaxResultMetadataBytes = exactLocatorBytes;
            const auto exactRequest = PublicCreationRequest(exactReview, exactRoot.Path(),
                "src/new.bin", exactLimits, exactCallbacks);
            const auto exactResult =
                RecoveryJournalStore{}.CreateRegularFileWithRecovery(exactRequest);
            const auto& locators = exactResult.Locators;
            const auto observedLocatorBytes = locators.SelectedRelativePath.size() +
                locators.IntentRecordRelativePath.size() +
                locators.StageRecordRelativePath.size() +
                locators.IntentTemporaryRelativePath.size() +
                locators.StageRecordTemporaryRelativePath.size() +
                locators.TargetStageRelativePath.size();
            Require(exactResult.Status == GuardedFileCreationStatus::Completed &&
                exactResult.IsSuccessfulReport() && observedLocatorBytes == exactLocatorBytes &&
                exactTrace.Next == 6,
                "exact retained locator text budget should permit the complete operation");
        }
        {
            TempRoot shortRoot;
            PrepareApprovalWorkspace(shortRoot.Path());
            auto shortReview = MakeReview(shortRoot.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "payload")}));
            PublicCreationApprovalTrace shortTrace;
            shortTrace.ExpectedBytes = "payload";
            auto shortCallbacks = MakePublicGuardedCallbacks(shortTrace);
            auto shortLimits = GuardedFileCreationOperationLimits{};
            shortLimits.MaxResultMetadataBytes = exactLocatorBytes - 1;
            const auto shortRequest = PublicCreationRequest(shortReview, shortRoot.Path(),
                "src/new.bin", shortLimits, shortCallbacks);
            const auto shortResult =
                RecoveryJournalStore{}.CreateRegularFileWithRecovery(shortRequest);
            Require(shortResult.Status == GuardedFileCreationStatus::Blocked &&
                shortResult.Reason == GuardedFileCreationReason::LimitExceeded &&
                shortTrace.Next == 0 && !shortResult.OperationActualTotals.Scan &&
                !std::filesystem::exists(shortRoot.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                !std::filesystem::exists(shortRoot.Path() / "src" / "new.bin"),
                "one-under retained locator metadata budget should fail before native observation (status=" +
                    std::to_string(static_cast<int>(shortResult.Status)) + ", reason=" +
                    std::to_string(static_cast<int>(shortResult.Reason)) + ", phase=" +
                    std::to_string(static_cast<int>(shortResult.FailurePhase)) + ", callbacks=" +
                    std::to_string(shortTrace.Next) + ", scan=" +
                    std::to_string(shortResult.OperationActualTotals.Scan.has_value()) +
                    ")");
        }
    }

    void TestPublicGuardedCreationRejectsCallerMutationAndScopeDrift()
    {
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "original bytes")}));
            const auto originalRaw = review.Desired.Desired()->RawManifestHash();
            const auto originalC2 = *review.Preview.SemanticFingerprint();
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = "original bytes";
            trace.DesiredToReplace = &review.Desired;
            trace.ReplacementDesired.emplace(DesiredManifestValidator{}.ValidateBytes(
                Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", "changed bytes")})));
            trace.ReplaceDesiredAtPhase = 1;
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(), "src/new.bin",
                limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            Require(result.Status == GuardedFileCreationStatus::Changed &&
                result.Reason == GuardedFileCreationReason::ScopeChanged &&
                result.FailurePhase ==
                    GuardedFileCreationFailurePhase::PostApprovalInputRevalidation &&
                result.RawManifestHash == originalRaw &&
                result.C2SemanticFingerprint == originalC2 &&
                trace.Next == 4 && !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal"),
                "public callback evidence mutation must fail pure revalidation before any journal effect");
        }

        for (const bool competeForDestination : {false, true})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), Manifest({Directory("src", "/src"),
                File("new", "/src/new.bin", "approved bytes")}));
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = "approved bytes";
            trace.CreateSiblingAtPhase = 6;
            trace.SiblingPath = competeForDestination
                ? root.Path() / "src" / "new.bin"
                : root.Path() / "src" / "unrelated.bin";
            trace.SiblingBytes = "competing bytes";
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(), "src/new.bin",
                limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            Require(result.Status == GuardedFileCreationStatus::Partial &&
                result.Reason == GuardedFileCreationReason::ScopeChanged &&
                result.FailurePhase == GuardedFileCreationFailurePhase::PreInstallScopeScan &&
                trace.Next == 6 && result.IntentRecord.RenameSucceeded &&
                result.TargetStage.Created && result.StageBoundRecord.RenameSucceeded &&
                !result.Installation.Attempted &&
                std::filesystem::exists(root.Path() / "src" / ".bf-journal-stage-0-0.tmp") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal") &&
                std::filesystem::exists(trace.SiblingPath) &&
                ReadBytes(trace.SiblingPath) == trace.SiblingBytes,
                competeForDestination
                    ? "public install approval-time destination competitor must be preserved and block installation"
                    : "public install approval-time workspace drift must retain evidence but block installation");
        }
    }

    void TestPublicGuardedCreationOwnsInputProvenanceAcrossCallbacks()
    {
        const std::string originalBytes = "original approved bytes";
        const std::string originalManifest = Manifest({Directory("src", "/src"),
            File("new", "/src/new.bin", originalBytes)});
        const auto checkOriginalProvenance = [](const GuardedFileCreationResult& result,
            const Domain::Types::Hash& raw, const Domain::Types::Hash& c2)
        {
            return result.RawManifestHash == raw && result.C2SemanticFingerprint == c2;
        };

        for (const int movePhase : {1, 5})
        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), originalManifest);
            const auto originalRaw = review.Desired.Desired()->RawManifestHash();
            const auto originalC2 = *review.Preview.SemanticFingerprint();
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = originalBytes;
            trace.MoveDesiredAtPhase = movePhase;
            trace.DesiredToMove = &review.Desired;
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(),
                "src/new.bin", limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            const bool beforeEffects = movePhase == 1;
            Require(result.Status == (beforeEffects
                        ? GuardedFileCreationStatus::Changed
                        : GuardedFileCreationStatus::Partial) &&
                result.Reason == GuardedFileCreationReason::ScopeChanged &&
                result.FailurePhase == (beforeEffects
                    ? GuardedFileCreationFailurePhase::PostApprovalInputRevalidation
                    : GuardedFileCreationFailurePhase::PostStageInputRevalidation) &&
                trace.Next == (beforeEffects ? 4 : 5) && trace.MovedDesired.has_value() &&
                checkOriginalProvenance(result, originalRaw, originalC2) &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                (beforeEffects == !std::filesystem::exists(root.Path() /
                    ".bootstrapforge" / "journals" / "create-intent-0.bfjournal")) &&
                (beforeEffects == !std::filesystem::exists(root.Path() / "src" /
                    ".bf-journal-stage-0-0.tmp")),
                "moving desired evidence from a callback must not crash or replace reported provenance"
                    " (movePhase=" + std::to_string(movePhase) +
                    ", status=" + std::to_string(static_cast<int>(result.Status)) +
                    ", reason=" + std::to_string(static_cast<int>(result.Reason)) +
                    ", failurePhase=" + std::to_string(static_cast<int>(result.FailurePhase)) +
                    ", callbackNext=" + std::to_string(trace.Next) +
                    ", moved=" + std::to_string(trace.MovedDesired.has_value()) +
                    ", originalProvenance=" + std::to_string(checkOriginalProvenance(
                        result, originalRaw, originalC2)) + ")");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), originalManifest);
            const auto originalRaw = review.Desired.Desired()->RawManifestHash();
            const auto originalC2 = *review.Preview.SemanticFingerprint();
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = originalBytes;
            trace.MoveReviewedAtPhase = 1;
            trace.ReviewedToMove = &review.Preview;
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(),
                "src/new.bin", limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            Require(result.Status == GuardedFileCreationStatus::Changed &&
                result.FailurePhase ==
                    GuardedFileCreationFailurePhase::PostApprovalInputRevalidation &&
                trace.Next == 4 && trace.MovedReviewed.has_value() &&
                checkOriginalProvenance(result, originalRaw, originalC2) &&
                !std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-intent-0.bfjournal"),
                "moving reviewed preview evidence from a callback must fail closed using the original hashes");
        }

        {
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), originalManifest);
            const auto originalRaw = review.Desired.Desired()->RawManifestHash();
            const auto originalC2 = *review.Preview.SemanticFingerprint();
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = originalBytes;
            trace.MoveReviewedAtPhase = 6;
            trace.ReviewedToMove = &review.Preview;
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(),
                "src/new.bin", limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            Require(result.Status == GuardedFileCreationStatus::Partial &&
                result.Reason == GuardedFileCreationReason::ScopeChanged &&
                result.FailurePhase ==
                    GuardedFileCreationFailurePhase::PreInstallInputRevalidation &&
                trace.Next == 6 && trace.MovedReviewed.has_value() &&
                checkOriginalProvenance(result, originalRaw, originalC2) &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin") &&
                std::filesystem::exists(root.Path() / ".bootstrapforge" / "journals" /
                    "create-stage-0.bfjournal"),
                "moving reviewed evidence at installation approval must preserve prior effects and original provenance");
        }

        {
            constexpr int phase = 1;
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), originalManifest);
            const auto originalRaw = review.Desired.Desired()->RawManifestHash();
            const auto originalC2 = *review.Preview.SemanticFingerprint();
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = originalBytes;
            trace.ReplaceInputPairAtPhase = phase;
            trace.InputPairToReplace = &review;
            trace.ReplacementReview.emplace(MakeReview(root.Path(),
                Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", "callback replacement bytes")})));
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(),
                "src/new.bin", limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            Require(result.Status == GuardedFileCreationStatus::Changed &&
                result.Reason == GuardedFileCreationReason::ScopeChanged &&
                result.FailurePhase ==
                    GuardedFileCreationFailurePhase::PostApprovalInputRevalidation &&
                trace.Next == 4 && checkOriginalProvenance(result, originalRaw, originalC2) &&
                !result.IntentRecord.TemporaryCreated && !result.TargetStage.CreateAttempted &&
                !result.StageBoundRecord.TemporaryCreated &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "replacing both caller evidence values with a new valid pair must fail before effects and report original hashes");
        }

        for (const int phase : {5, 6})
        {
            const bool deny = phase == 5;
            const bool throws = phase == 6;
            TempRoot root;
            PrepareApprovalWorkspace(root.Path());
            auto review = MakeReview(root.Path(), originalManifest);
            const auto originalRaw = review.Desired.Desired()->RawManifestHash();
            const auto originalC2 = *review.Preview.SemanticFingerprint();
            PublicCreationApprovalTrace trace;
            trace.ExpectedBytes = originalBytes;
            trace.ReplaceInputPairAtPhase = phase;
            trace.InputPairToReplace = &review;
            trace.ReplacementReview.emplace(MakeReview(root.Path(),
                Manifest({Directory("src", "/src"),
                    File("new", "/src/new.bin", "callback replacement bytes")})));
            trace.DenyPhase = deny ? phase : 0;
            trace.ThrowPhase = throws ? phase : 0;
            auto callbacks = MakePublicGuardedCallbacks(trace);
            GuardedFileCreationOperationLimits limits;
            const auto request = PublicCreationRequest(review, root.Path(),
                "src/new.bin", limits, callbacks);
            const auto result = RecoveryJournalStore{}.CreateRegularFileWithRecovery(request);
            const bool effectsExpected = phase >= 5;
            Require(result.Status == (effectsExpected
                        ? GuardedFileCreationStatus::Partial
                        : GuardedFileCreationStatus::Denied) &&
                result.Reason == (throws
                    ? GuardedFileCreationReason::ApprovalCallbackFailed
                    : deny ? GuardedFileCreationReason::ApprovalDenied
                           : GuardedFileCreationReason::ScopeChanged) &&
                result.FailurePhase == static_cast<GuardedFileCreationFailurePhase>(
                    phase == 1 ? 3 : phase == 5 ? 9 : 11) &&
                trace.Next == phase && checkOriginalProvenance(result, originalRaw, originalC2) &&
                !std::filesystem::exists(root.Path() / "src" / "new.bin"),
                "callback replacement followed by approval denial/throw must preserve original provenance and stop");
        }
    }

    void TestPublicGuardedCreationFailureProjectionUsesBoundary()
    {
        using Detail::CreationApprovalFailureBoundary;
        using Detail::CreationApprovalSessionReason;
        using Detail::CreationApprovalSessionStatus;
        using Detail::CreationApprovalSessionSummary;
        using Detail::LiveExactFileCreationIntentTestAccess;

        struct ProjectionCase final
        {
            CreationApprovalFailureBoundary Boundary;
            CreationApprovalSessionReason PrivateReason;
            GuardedFileCreationFailurePhase PublicPhase;
            GuardedFileCreationReason PublicReason;
        };
        const std::array cases{
            ProjectionCase{CreationApprovalFailureBoundary::InitialBinding,
                CreationApprovalSessionReason::ArtifactNameOccupied,
                GuardedFileCreationFailurePhase::InitialBinding,
                GuardedFileCreationReason::JournalCollision},
            ProjectionCase{CreationApprovalFailureBoundary::TargetStagePreparation,
                CreationApprovalSessionReason::ArtifactNameOccupied,
                GuardedFileCreationFailurePhase::TargetStagePreparation,
                GuardedFileCreationReason::StagePreparationFailed},
            ProjectionCase{CreationApprovalFailureBoundary::StageBoundPublication,
                CreationApprovalSessionReason::ArtifactNameOccupied,
                GuardedFileCreationFailurePhase::StageBoundPublication,
                GuardedFileCreationReason::StageRecordPublicationFailed},
            ProjectionCase{CreationApprovalFailureBoundary::DestinationInstallation,
                CreationApprovalSessionReason::DestinationNameOccupied,
                GuardedFileCreationFailurePhase::DestinationInstallation,
                GuardedFileCreationReason::DestinationPresentOrAliased},
            ProjectionCase{CreationApprovalFailureBoundary::PreInstallScopeScan,
                CreationApprovalSessionReason::FreshScanChanged,
                GuardedFileCreationFailurePhase::PreInstallScopeScan,
                GuardedFileCreationReason::ScopeChanged},
            ProjectionCase{CreationApprovalFailureBoundary::PostApprovalInputRevalidation,
                CreationApprovalSessionReason::CallerEvidenceChanged,
                GuardedFileCreationFailurePhase::PostApprovalInputRevalidation,
                GuardedFileCreationReason::ScopeChanged}};

        for (const auto& item : cases)
        {
            CreationApprovalSessionSummary summary;
            summary.Status = CreationApprovalSessionStatus::Changed;
            summary.Reason = item.PrivateReason;
            summary.FailureBoundary = item.Boundary;
            // Prior artifacts do not override the failure point reported by
            // the operation, nor do they turn a destination collision into a
            // journal collision.
            summary.IntentJournalRenameSucceeded = true;
            summary.TargetStageCreated = true;
            summary.StageBoundRecordRenameSucceeded = true;
            Require(LiveExactFileCreationIntentTestAccess::MapFailurePhase(summary) ==
                    item.PublicPhase &&
                LiveExactFileCreationIntentTestAccess::MapFailureReason(summary) ==
                    item.PublicReason,
                "public creation failure projection must follow the recorded phase boundary");
        }

        CreationApprovalSessionSummary unsupported;
        unsupported.Status = CreationApprovalSessionStatus::Unsupported;
        unsupported.Reason = CreationApprovalSessionReason::BindingFailed;
        unsupported.FailureBoundary = CreationApprovalFailureBoundary::InitialBinding;
        Require(LiveExactFileCreationIntentTestAccess::MapFailureReason(unsupported) ==
                GuardedFileCreationReason::UnsupportedPlatform,
            "unsupported native binding must retain the public unsupported reason");

        CreationApprovalSessionSummary renamed;
        renamed.DestinationInstallationAttempted = true;
        renamed.DestinationInstalled = true;
        renamed.DestinationInstallOutcomeUncertain = true;
        renamed.TargetStageResidualPossible = false;
        renamed.TargetStageNameFinalObservation =
            Detail::CreationFinalNameObservation::PresentOrCollision;
        GuardedFileCreationResult renamedResult;
        LiveExactFileCreationIntentTestAccess::MapProgress(renamedResult, renamed);
        Require(renamedResult.Installation.Attempted &&
                renamedResult.Installation.RenameSucceeded &&
                !renamedResult.Installation.MutationPossible &&
                renamedResult.Installation.OutcomeUncertain &&
                !renamedResult.TargetStage.OwnedStageAtStageNamePossible &&
                renamedResult.FormerStageNameAtFinal ==
                    GuardedFileCreationStageNameObservation::OccupiedOrCollision &&
                !renamedResult.FinalNamesAndChainsVerificationAttempted,
            "post-rename uncertainty must preserve confirmed installation and separate former-name evidence");

        CreationApprovalSessionSummary collidedStage;
        collidedStage.TargetStageCreationAttempted = true;
        collidedStage.TargetStageResidualPossible = true;
        collidedStage.FailureBoundary = CreationApprovalFailureBoundary::DestinationInstallation;
        collidedStage.TargetStageNameFinalObservation =
            Detail::CreationFinalNameObservation::NotAttempted;
        GuardedFileCreationResult collidedStageResult;
        LiveExactFileCreationIntentTestAccess::MapProgress(collidedStageResult, collidedStage);
        Require(!collidedStageResult.Installation.RenameSucceeded &&
                !collidedStageResult.Installation.MutationPossible &&
                collidedStageResult.TargetStage.OwnedStageAtStageNamePossible &&
                collidedStageResult.FormerStageNameAtFinal ==
                    GuardedFileCreationStageNameObservation::NotAttempted,
            "pre-rename destination conflict must keep stage residue separate from possible installation");
    }
}

int main()
{
#ifndef _WIN32
    std::cout << "Live E3 native creation probes are unsupported on this platform; skipped.\n";
    return 0;
#else
    try
    {
        TestRootLevelBinaryAbsenceAndNoMutation();
        TestInteriorSpaceDestinationsAndCaseFoldCollision();
        TestNestedParentChainAndUnrelatedFiles();
        TestParentReplacementAfterScanIsChanged();
        TestLeafCreatedAfterScanIsDetected();
        TestCaseFoldAndDirectoryCollisionsAfterScan();
        TestReparseLeafIsNotFollowedWhenSupported();
        TestReparseParentAfterScanIsNotFollowedWhenSupported();
        TestMissingParentIsNotLeafAbsence();
        TestOrdinaryLeafCreationDeniedWhileParentPinned();
        TestParentPinLifetime();
        TestChangedRootAndPreflightLimits();
        TestCallerInputsAreSnapshottedBeforeNativeCallbacks();
        TestDirectoryEnumerationExactAndBelowLimit();
#ifdef _WIN32
        TestDirectoryRecordParserRejectsMalformedRecords();
#endif
        TestChangedWorkspaceScopeIsNotReady();
        TestExistingDestinationIsNotAnAbsentIntent();
        TestRetainedApprovalSessionSuccessAndRelease();
        TestPhaseOneIntentPublicationAndProtocolPlan();
        TestPhaseOnePublicationFailuresAndResidueAccounting();
        TestPostPublicationFinalNameRevalidation();
        TestPhaseTwoATargetStageOnly();
        TestPhaseTwoBStageRecordPublication();
        TestPhaseTwoCDestinationInstallation();
        TestApprovalDenialExceptionAndMissingCallbacks();
        TestCallerEvidenceRevalidationPrecedesSecondScan();
        TestApprovalTimeScopeAndDestinationDrift();
        TestJournalRootAndArtifactPreflight();
        TestPublicGuardedCreationAdapterSuccessAndNoOpEvidence();
        TestPublicGuardedCreationDenialAndThrowMapping();
        TestPublicGuardedCreationRejectsMissingAndInfeasibleInputsBeforeIo();
        TestPublicGuardedCreationRejectsCallerMutationAndScopeDrift();
        TestPublicGuardedCreationOwnsInputProvenanceAcrossCallbacks();
        TestPublicGuardedCreationFailureProjectionUsesBoundary();
        std::cout << "Live E3/E5A/E5B1/B2a/B2b/E5C and public guarded creation tests passed.\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Live E3 creation intent test failed: " << error.what() << '\n';
        return 1;
    }
#endif
}
