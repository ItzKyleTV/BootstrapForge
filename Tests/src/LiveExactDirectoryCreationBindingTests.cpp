#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExactDirectoryCreationBinding.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationExecution.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationBatchExecution.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>
#include <Generation/LiveExactDirectoryCreationBindingTestAccess.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace BootstrapForge;
    using namespace Infrastructure::Generation;
    using Infrastructure::Filesystem::PhysicalFilesystemScanner;
    using Infrastructure::Reconciliation::ReconciliationPreview;
    using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
    using Infrastructure::Validation::DesiredManifestValidator;
    using Infrastructure::Generation::Detail::LiveExactDirectoryCreationBindingTestAccess;
    using Infrastructure::Generation::Detail::LiveExactDirectoryCreationBindingTestHooks;

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    class TempRoot final
    {
    public:
        TempRoot()
        {
            static std::atomic<unsigned long long> sequence{ 0 };
            for (unsigned int attempt = 0; attempt < 100; ++attempt)
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("bootstrapforge-f1b-" + std::to_string(
                        std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                        std::to_string(sequence.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
            }
            throw std::runtime_error("Could not create unique F1b fixture root.");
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
        if (!output) throw std::runtime_error("Could not create isolated F1b fixture file.");
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output) throw std::runtime_error("Could not write isolated F1b fixture file.");
    }

    nlohmann::json Directory(std::string id, std::string path)
    {
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "directory"}};
    }

    nlohmann::json File(std::string id, std::string path, std::string content = "x")
    {
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "file"}, {"content", std::move(content)}};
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

    Review MakeReview(const std::filesystem::path& root, std::string_view manifest,
        const Infrastructure::Filesystem::PhysicalSnapshotLimits& limits = {})
    {
        auto desired = DesiredManifestValidator{}.ValidateBytes(manifest);
        Require(desired.Status() == Application::Manifest::DesiredManifestValidationStatus::Ready,
            "The F1b fixture manifest did not validate.");
        auto snapshot = PhysicalFilesystemScanner{}.ScanDetailed(root, limits);
#ifdef _WIN32
        Require(snapshot.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
            "The isolated Windows F1b scan was not complete.");
#else
        Require(snapshot.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::UnsupportedPlatform,
            "The non-Windows scanner unexpectedly claimed native support.");
#endif
        auto preview = ReconciliationPreviewBuilder{}.Build(desired, snapshot);
        return Review(std::move(desired), std::move(preview));
    }

    LiveExactDirectoryCreationBindingResult Prepare(
        Review& review, const std::filesystem::path& root, std::string_view selected,
        const LiveExactDirectoryCreationBindingLimits& limits = {})
    {
        return LiveExactDirectoryCreationBindingPreparer{}.PrepareSelectedDirectory(
            review.Desired, review.Preview, root, selected, limits);
    }

    struct HookState final
    {
        std::filesystem::path Root;
        std::string Leaf;
        std::string Parent;
        bool Created = false;
        bool ParentReplaced = false;
        bool RootReplaced = false;
        std::filesystem::path SymlinkTarget;
        Application::Manifest::DesiredManifestValidationResult* Desired = nullptr;
        ReconciliationPreview* Preview = nullptr;
        std::optional<ReconciliationPreview> MovedPreview;
        std::string ReplacementManifest;
    };

    void CreateCandidateAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        state.Created = std::filesystem::create_directory(state.Root / state.Leaf, error);
    }

    void CreateCandidateAfterFirstProbe(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        state.Created = std::filesystem::create_directory(state.Root / state.Leaf, error);
    }

    void CreateFileAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::ofstream output(state.Root / state.Leaf, std::ios::binary | std::ios::trunc);
        if (!output) return;
        output << "competitor";
        state.Created = static_cast<bool>(output);
    }

    void CreateDirectorySymlinkAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        std::filesystem::create_directory_symlink(
            state.SymlinkTarget, state.Root / state.Leaf, error);
        state.Created = !error;
    }

    void ReplaceParentAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        std::filesystem::rename(state.Root / state.Parent,
            state.Root / (state.Parent + "-old"), error);
        if (error) return;
        std::filesystem::create_directory(state.Root / state.Parent, error);
        state.ParentReplaced = !error;
    }

    void ReplaceRootAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        std::error_code error;
        auto displaced = state.Root;
        displaced += "-old";
        std::filesystem::rename(state.Root, displaced, error);
        if (error) return;
        std::filesystem::create_directory(state.Root, error);
        state.RootReplaced = !error;
    }

    void ThrowBadAllocAfterFirstProbe(const std::filesystem::path&, void*)
    {
        throw std::bad_alloc();
    }

    void ThrowRuntimeErrorAfterFirstProbe(const std::filesystem::path&, void*)
    {
        throw std::runtime_error("fixture boundary exception");
    }

    std::size_t IdentityTextBytes(const LiveExactDirectoryCreationIdentity& identity)
    {
        const auto& binding = identity.Binding;
        return binding.DesiredManifestPolicyVersion.size() +
            binding.C2FingerprintVersion.size() + binding.ScanPolicyVersion.size() +
            binding.ReviewedRoot.Version.size() + binding.ReviewedRoot.CanonicalPath.size() +
            binding.ReviewedRoot.PhysicalId.size();
    }

    void MoveDesiredAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        auto replacement = DesiredManifestValidator{}.ValidateBytes(state.ReplacementManifest);
        *state.Desired = std::move(replacement);
    }

    void MovePreviewAfterScan(const std::filesystem::path&, void* context)
    {
        auto& state = *static_cast<HookState*>(context);
        state.MovedPreview.emplace(std::move(*state.Preview));
    }

    LiveExactDirectoryCreationBindingResult PrepareWithHook(
        Review& review, const std::filesystem::path& root, std::string_view selected,
        const LiveExactDirectoryCreationBindingLimits& limits,
        void (*afterScan)(const std::filesystem::path&, void*),
        void (*afterProbe)(const std::filesystem::path&, void*), void* context)
    {
        LiveExactDirectoryCreationBindingTestHooks hooks;
        hooks.AfterFreshScanBeforeNativeBinding = afterScan;
        hooks.AfterFirstAbsenceProbeBeforeFinalCheck = afterProbe;
        return LiveExactDirectoryCreationBindingTestAccess::Prepare(
            LiveExactDirectoryCreationBindingPreparer{}, review.Desired, review.Preview,
            root, selected, limits, hooks, context);
    }

    void TestRootLevelMissingDirectoryIsObservedWithoutMutation()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        auto result = Prepare(review, temp.Path(), "newdir");
#ifdef _WIN32
        Require(result.Succeeded() && result.Status() == LiveExactDirectoryCreationStatus::Ready,
            "A root-level absent directory did not produce a read-only Ready binding.");
        Require(result.NativeBindingPerformed() && result.FirstReachableNameAbsentAtFinalProbe(),
            "The root-level absence was not verified through the final native probe.");
        Require(result.RootIdentityMatched() && result.Metrics().NativeRootOpenAttempted &&
            result.ReviewedIdentity() && result.ObservedIdentity() &&
            result.Metrics().IdentityTextBytesRetained ==
                IdentityTextBytes(*result.ReviewedIdentity()) +
                IdentityTextBytes(*result.ObservedIdentity()),
            "Successful identity availability or retained-text accounting is inconsistent.");
        Require(result.FirstReachableAbsentPath() == "newdir" &&
            result.EntryObservations().size() == 1 &&
            result.EntryObservations()[0] ==
                LiveExactDirectoryCreationEntryObservation::FirstReachableNameAbsentAtFinalProbe,
            "The selected root-level row was not reported precisely.");
        Require(!std::filesystem::exists(temp.Path() / "newdir"),
            "The read-only binding created the selected directory.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported &&
            !result.NativeIoPerformed() && !result.NativeBindingPerformed(),
            "Unsupported platform did not fail closed before filesystem IO.");
#endif
        Require(!result.IsExecutionAuthority() && result.NativeHandlesReleased(),
            "The public result exposed authority or retained a native handle.");
    }

    void TestNestedExistingParentsAndRelease()
    {
        TempRoot temp;
        std::filesystem::create_directories(temp.Path() / "src" / "deep");
        auto review = MakeReview(temp.Path(), Manifest({
            Directory("src", "/src"), Directory("deep", "/src/deep"),
            Directory("new", "/src/deep/newdir") }));
        auto result = Prepare(review, temp.Path(), "src/deep/newdir");
#ifdef _WIN32
        Require(result.Succeeded() && result.Metrics().ExistingParentDirectoriesPinned == 2,
            "Nested existing parents were not bound in order.");
        Require(result.EntryObservations().size() == 3 &&
            result.EntryObservations()[0] ==
                LiveExactDirectoryCreationEntryObservation::ExistingDirectoryMatched &&
            result.EntryObservations()[1] ==
                LiveExactDirectoryCreationEntryObservation::ExistingDirectoryMatched &&
            result.EntryObservations()[2] ==
                LiveExactDirectoryCreationEntryObservation::FirstReachableNameAbsentAtFinalProbe,
            "The nested parent and first absent row observations are inconsistent.");
        std::error_code error;
        std::filesystem::rename(temp.Path() / "src", temp.Path() / "src-after-return", error);
        Require(!error, "A parent remained pinned after the public result returned.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "Non-Windows result did not report unsupported native binding.");
#endif
    }

    void TestOnlyFirstMissingAncestorIsProbed()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ File("payload", "/a/b/file.bin") }));
        auto result = Prepare(review, temp.Path(), "a/b");
#ifdef _WIN32
        Require(result.Succeeded() && result.FirstReachableAbsentPath() == "a" &&
            result.EntryObservations().size() == 2 &&
            result.EntryObservations()[0] ==
                LiveExactDirectoryCreationEntryObservation::FirstReachableNameAbsentAtFinalProbe &&
            result.EntryObservations()[1] ==
                LiveExactDirectoryCreationEntryObservation::DependentOnUnobservedParent,
            "The plan probed or misclassified a descendant behind its missing parent.");
        Require(result.Metrics().NativeNameProbes == 2 &&
            result.Metrics().DirectoryEnumerationPasses == 2,
            "The operation did not use exactly its bounded two-pass first-name check.");
        Require(!std::filesystem::exists(temp.Path() / "a") &&
            !std::filesystem::exists(temp.Path() / "a" / "b"),
            "Read-only binding created an ancestor.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "Unsupported platform result was not closed.");
#endif
    }

    void TestNotRequiredDoesNotClaimNativeExistence()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "src");
        auto review = MakeReview(temp.Path(), Manifest({ Directory("src", "/src") }));
        auto result = Prepare(review, temp.Path(), "src");
#ifdef _WIN32
        Require(result.Succeeded() && result.Status() == LiveExactDirectoryCreationStatus::NotRequired,
            "An unchanged existing directory did not return the distinct no-op result.");
        Require(!result.NativeBindingPerformed() &&
            !result.Metrics().NativeRootOpenAttempted && result.RootIdentityMatched() &&
            !result.FirstReachableNameAbsentAtFinalProbe() &&
            result.EntryObservations().empty() && result.Metrics().NativeNameProbesReserved == 0,
            "No-op incorrectly claimed native binding or absence evidence.");
        Require(result.ReviewedIdentity() && result.ObservedIdentity() &&
            result.Metrics().IdentityTextBytesRetained ==
                IdentityTextBytes(*result.ReviewedIdentity()) +
                IdentityTextBytes(*result.ObservedIdentity()),
            "No-op identity retention metrics do not match the available identities.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "Unsupported platform result was not closed.");
#endif
    }

    void TestNoOpDoesNotNeedNameProbeReservation()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "src");
        auto review = MakeReview(temp.Path(), Manifest({ Directory("src", "/src") }));
        LiveExactDirectoryCreationBindingLimits limits;
        limits.MaxDirectoryListingPasses = 1;
        limits.MaxNativeNameProbes = 1;
        auto result = Prepare(review, temp.Path(), "src", limits);
#ifdef _WIN32
        Require(result.Succeeded() && result.Status() == LiveExactDirectoryCreationStatus::NotRequired &&
            result.Metrics().DirectoryListingPassesReserved == 0 &&
            result.Metrics().NativeNameProbesReserved == 0,
            "A no-op incorrectly reserved native absence work it never performs.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "Non-Windows result did not fail closed.");
#endif
    }

    void TestPostScanCompetitorIsDetected()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Root = temp.Path();
        state.Leaf = "newdir";
        auto result = PrepareWithHook(review, temp.Path(), "newdir", {},
            CreateCandidateAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(state.Created && !result.Succeeded() &&
            result.Status() == LiveExactDirectoryCreationStatus::Changed &&
            (result.Reason() == LiveExactDirectoryCreationReason::NameOccupied ||
             result.Reason() == LiveExactDirectoryCreationReason::DirectoryAliasCollision),
            "A competing directory after the fresh scan was not rejected.");
        Require(std::filesystem::is_directory(temp.Path() / "newdir"),
            "The fixture competitor was not preserved.");
#else
        Require(!state.Created && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the native fixture hook.");
#endif
    }

    void TestCompetitorBetweenAbsenceProbesIsDetected()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Root = temp.Path();
        state.Leaf = "newdir";
        auto result = PrepareWithHook(review, temp.Path(), "newdir", {},
            nullptr, CreateCandidateAfterFirstProbe, &state);
#ifdef _WIN32
        Require(state.Created && !result.Succeeded() &&
            result.Status() == LiveExactDirectoryCreationStatus::Changed &&
            result.Reason() == LiveExactDirectoryCreationReason::DirectoryAliasCollision,
            "A competing directory between absence probes was not rejected by final listing.");
        Require(std::filesystem::is_directory(temp.Path() / "newdir"),
            "The competing directory was altered.");
#else
        Require(!state.Created && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the native fixture hook.");
#endif
    }

    void TestFileCompetitorAfterScanIsDetectedAndPreserved()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Root = temp.Path();
        state.Leaf = "newdir";
        auto result = PrepareWithHook(review, temp.Path(), "newdir", {},
            CreateFileAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(state.Created && !result.Succeeded() &&
            result.Status() == LiveExactDirectoryCreationStatus::Changed &&
            (result.Reason() == LiveExactDirectoryCreationReason::NameOccupied ||
             result.Reason() == LiveExactDirectoryCreationReason::DirectoryAliasCollision),
            "A competing file after the fresh scan was not rejected.");
        Require(std::filesystem::is_regular_file(temp.Path() / "newdir"),
            "The competing file was not preserved.");
#else
        Require(!state.Created && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the native fixture hook.");
#endif
    }

    void TestReparseCompetitorIsNotFollowed()
    {
        TempRoot workspace;
        TempRoot outside;
        std::filesystem::create_directory(outside.Path() / "target");
        WriteBytes(outside.Path() / "target" / "sentinel.bin", "outside");
        auto review = MakeReview(workspace.Path(),
            Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Root = workspace.Path();
        state.Leaf = "newdir";
        state.SymlinkTarget = outside.Path() / "target";
        auto result = PrepareWithHook(review, workspace.Path(), "newdir", {},
            CreateDirectorySymlinkAfterScan, nullptr, &state);
#ifdef _WIN32
        if (!state.Created)
        {
            std::cout << "SKIP directory-symlink fixture unavailable\n";
            Require(result.Succeeded() &&
                result.Status() == LiveExactDirectoryCreationStatus::Ready &&
                !std::filesystem::exists(workspace.Path() / "newdir"),
                "The unavailable symlink fixture left unexpected workspace evidence.");
        }
        else
        {
            Require(std::filesystem::is_symlink(workspace.Path() / "newdir") &&
                !result.Succeeded() &&
                result.Status() == LiveExactDirectoryCreationStatus::Changed &&
                (result.Reason() == LiveExactDirectoryCreationReason::DirectoryAliasCollision ||
                 result.Reason() == LiveExactDirectoryCreationReason::NameOccupied),
                "A competing directory reparse point was followed or accepted as absent.");
            Require(std::filesystem::exists(outside.Path() / "target" / "sentinel.bin"),
                "The reparse competitor probe modified its external target.");
        }
#else
        Require(!state.Created && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the reparse competitor fixture.");
#endif
    }

    void TestInteriorSpaceAndCaseFoldAlias()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "src");
        auto review = MakeReview(temp.Path(), Manifest({
            Directory("src", "/src"), Directory("new", "/src/new dir") }));
        HookState state;
        state.Root = temp.Path() / "src";
        state.Leaf = "New Dir";
        auto result = PrepareWithHook(review, temp.Path(), "src/new dir", {},
            CreateCandidateAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(state.Created && !result.Succeeded() &&
            result.Status() == LiveExactDirectoryCreationStatus::Changed &&
            result.Reason() == LiveExactDirectoryCreationReason::DirectoryAliasCollision,
            "A case-fold alias on a path with interior spaces was not rejected.");
        Require(std::filesystem::is_directory(temp.Path() / "src" / "New Dir"),
            "The case-variant competitor was altered.");
#else
        Require(!state.Created && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the native fixture hook.");
#endif
    }

    void TestReplacedParentIsRejected()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "src");
        auto review = MakeReview(temp.Path(), Manifest({
            Directory("src", "/src"), Directory("new", "/src/newdir") }));
        HookState state;
        state.Root = temp.Path();
        state.Parent = "src";
        auto result = PrepareWithHook(review, temp.Path(), "src/newdir", {},
            ReplaceParentAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(state.ParentReplaced && !result.Succeeded() &&
            result.Status() == LiveExactDirectoryCreationStatus::Changed &&
            (result.Reason() == LiveExactDirectoryCreationReason::ParentIdentityChanged ||
             result.Reason() == LiveExactDirectoryCreationReason::ParentMissing),
            "A same-path replacement parent was not rejected by physical identity.");
        Require(!std::filesystem::exists(temp.Path() / "src" / "newdir"),
            "The parent replacement fixture unexpectedly created the selected child.");
#else
        Require(!state.ParentReplaced && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the parent replacement hook.");
#endif
    }

    void TestMovedDesiredEvidenceIsRejectedAfterScan()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Desired = &review.Desired;
        state.ReplacementManifest = Manifest({ Directory("other", "/otherdir") });
        auto result = PrepareWithHook(review, temp.Path(), "newdir", {},
            MoveDesiredAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(!result.Succeeded() &&
            result.Reason() == LiveExactDirectoryCreationReason::CallerEvidenceChanged &&
            !result.NativeBindingPerformed(),
            "Moved caller evidence was not rejected before native binding.");
        Require(!std::filesystem::exists(temp.Path() / "newdir") &&
            !std::filesystem::exists(temp.Path() / "otherdir"),
            "Caller-evidence validation caused a filesystem mutation.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "Non-Windows did not fail before the private hook.");
#endif
    }

    void TestMovedReviewedPreviewIsRejectedAfterScan()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Preview = &review.Preview;
        auto result = PrepareWithHook(review, temp.Path(), "newdir", {},
            MovePreviewAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(state.MovedPreview.has_value() && !result.Succeeded() &&
            result.Reason() == LiveExactDirectoryCreationReason::CallerEvidenceChanged &&
            !result.NativeBindingPerformed(),
            "Moved reviewed C2 evidence was not rejected before native binding.");
        Require(!std::filesystem::exists(temp.Path() / "newdir"),
            "Moved reviewed evidence caused a filesystem mutation.");
#else
        Require(!state.MovedPreview && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "Non-Windows invoked the reviewed-evidence fixture hook.");
#endif
    }

    void TestUnsafeSelectionTextIsNotRetainedInDiagnostics()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        const std::vector<std::string> invalidSelections{
            "C:\\sensitive\\selected", "../outside", "bad\npath" };
        for (const auto& selected : invalidSelections)
        {
            auto result = Prepare(review, temp.Path(), selected);
            Require(!result.Succeeded() && !result.NativeIoPerformed() &&
                result.Status() == LiveExactDirectoryCreationStatus::Blocked &&
                result.Diagnostics().size() == 1 &&
                result.Diagnostics()[0].RelativePath.empty() &&
                result.Metrics().DiagnosticPathsOmitted == 1,
                "Unsafe selection text was retained or reached native IO.");
        }
    }

    void TestObservedIdentityAppearsOnlyAfterFreshMatch()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        WriteBytes(temp.Path() / "scope-drift.bin", "drift");
        auto result = Prepare(review, temp.Path(), "newdir");
#ifdef _WIN32
        Require(!result.Succeeded() &&
            result.Reason() == LiveExactDirectoryCreationReason::SemanticPreviewChanged &&
            result.RootIdentityMatched() && !result.FreshPlanMatched() &&
            !result.Metrics().NativeRootOpenAttempted && !result.NativeBindingPerformed() &&
            result.ReviewedIdentity() && !result.ObservedIdentity() &&
            result.Metrics().IdentityTextBytesRetained ==
                IdentityTextBytes(*result.ReviewedIdentity()),
            "Fresh identity was claimed before C2/F1a matched or text metrics were overstated.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform did not fail closed.");
#endif
    }

    void TestRootScanMatchIsDistinctFromNativeRootBinding()
    {
        TempRoot temp;
        const auto workspace = temp.Path() / "workspace";
        std::filesystem::create_directory(workspace);
        auto review = MakeReview(workspace, Manifest({ Directory("new", "/newdir") }));
        HookState state;
        state.Root = workspace;
        auto result = PrepareWithHook(review, workspace, "newdir", {},
            ReplaceRootAfterScan, nullptr, &state);
#ifdef _WIN32
        Require(state.RootReplaced && !result.Succeeded() &&
            result.Status() == LiveExactDirectoryCreationStatus::Changed &&
            result.Reason() == LiveExactDirectoryCreationReason::RootIdentityChanged &&
            result.RootIdentityMatched() && result.Metrics().NativeRootOpenAttempted &&
            !result.NativeBindingPerformed() && result.Metrics().NativeNameProbes == 0 &&
            !result.FirstReachableNameAbsentAtFinalProbe() && result.ObservedIdentity(),
            "Fresh-scan root match was conflated with failed native root binding.");
        Require(!std::filesystem::exists(workspace / "newdir"),
            "Root replacement caused a directory mutation.");
#else
        Require(!state.RootReplaced && result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform ran the root replacement fixture.");
#endif
    }

    void TestHookExceptionsFailClosedAndReleaseNativePins()
    {
        const auto run = [](void (*hook)(const std::filesystem::path&, void*),
            LiveExactDirectoryCreationStatus expectedStatus,
            LiveExactDirectoryCreationReason expectedReason)
        {
            TempRoot temp;
            const auto workspace = temp.Path() / "workspace";
            std::filesystem::create_directory(workspace);
            auto review = MakeReview(workspace,
                Manifest({ Directory("new", "/newdir") }));
            auto result = PrepareWithHook(review, workspace, "newdir", {},
                nullptr, hook, nullptr);
#ifdef _WIN32
            Require(!result.Succeeded() && result.Status() == expectedStatus &&
                result.Reason() == expectedReason && result.NativeHandlesReleased() &&
                result.Metrics().NativeRootOpenAttempted && result.NativeBindingPerformed() &&
                result.Metrics().NativeNameProbes == 1 &&
                !result.FirstReachableNameAbsentAtFinalProbe() &&
                !result.ExistingParentChainVerified() && result.ObservedIdentity(),
                "A throwing native-boundary hook produced false final absence evidence.");
            auto moved = temp.Path() / "workspace-moved";
            std::error_code error;
            std::filesystem::rename(workspace, moved, error);
            Require(!error, "A native root pin remained open after exception return.");
            std::filesystem::rename(moved, workspace, error);
            Require(!error, "The exception fixture could not restore its isolated workspace.");
#else
            static_cast<void>(hook);
            static_cast<void>(expectedStatus);
            static_cast<void>(expectedReason);
            Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
                "The unsupported platform ran an exception fixture hook.");
#endif
        };

        run(ThrowBadAllocAfterFirstProbe, LiveExactDirectoryCreationStatus::Incomplete,
            LiveExactDirectoryCreationReason::AllocationFailure);
        run(ThrowRuntimeErrorAfterFirstProbe, LiveExactDirectoryCreationStatus::Unverifiable,
            LiveExactDirectoryCreationReason::UnexpectedFailure);
    }

    void TestBoundReservationsRejectOneUnderBeforeScan()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        LiveExactDirectoryCreationBindingLimits limits;
        limits.MaxNativeNameProbes = 1;
        auto oneUnderProbe = Prepare(review, temp.Path(), "newdir", limits);
#ifdef _WIN32
        Require(!oneUnderProbe.Succeeded() && !oneUnderProbe.NativeIoPerformed() &&
            oneUnderProbe.Reason() == LiveExactDirectoryCreationReason::InvalidLimits,
            "A one-under native probe reservation did not fail before IO.");

        limits = {};
        limits.MaxAggregateDirectoryEntries =
            limits.MaxDirectoryEntriesPerPass * 2 - 1;
        auto oneUnderEntries = Prepare(review, temp.Path(), "newdir", limits);
        Require(!oneUnderEntries.Succeeded() && !oneUnderEntries.NativeIoPerformed() &&
            oneUnderEntries.Reason() == LiveExactDirectoryCreationReason::InvalidLimits,
            "A one-under aggregate listing reservation did not fail before IO.");

        limits = {};
        limits.MaxAggregateDirectoryQueryBufferBytes--;
        auto oneUnderBuffers = Prepare(review, temp.Path(), "newdir", limits);
        Require(!oneUnderBuffers.Succeeded() && !oneUnderBuffers.NativeIoPerformed() &&
            oneUnderBuffers.Reason() == LiveExactDirectoryCreationReason::InvalidLimits,
            "A one-under query-buffer reservation did not fail before IO.");

        limits = {};
        limits.MaxAggregateDirectoryEntries = limits.MaxDirectoryEntriesPerPass * 2;
        limits.MaxAggregateDirectoryRecordBytes = limits.MaxDirectoryRecordBytesPerPass * 2;
        limits.MaxAggregateDirectoryQueryCalls = limits.MaxDirectoryQueryCallsPerPass * 2;
        limits.MaxAggregateDirectoryQueryBufferBytes =
            limits.MaxDirectoryQueryCallsPerPass * 2 * 64u * 1024u;
        auto exact = Prepare(review, temp.Path(), "newdir", limits);
        Require(exact.Succeeded() && exact.Metrics().DirectoryEntriesReserved ==
            limits.MaxAggregateDirectoryEntries && exact.Metrics().NativeNameProbesReserved == 2,
            "Exact aggregate listing/probe reservations were rejected or misreported.");
#else
        Require(oneUnderProbe.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform result was not reported.");
#endif
    }

    void TestScanBudgetFailsBeforeFreshScan()
    {
        TempRoot temp;
        Infrastructure::Filesystem::PhysicalSnapshotLimits scanLimits;
        scanLimits.MaxAggregateBytes = 1024 * 1024;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }), scanLimits);
        LiveExactDirectoryCreationBindingLimits limits;
        limits.MaxAggregateScanBytes = scanLimits.MaxAggregateBytes - 1;
        auto result = Prepare(review, temp.Path(), "newdir", limits);
#ifdef _WIN32
        Require(!result.Succeeded() && !result.NativeIoPerformed() &&
            result.Reason() == LiveExactDirectoryCreationReason::InvalidLimits,
            "Insufficient operation scan budget was not rejected before scanning.");
        limits.MaxAggregateScanBytes = scanLimits.MaxAggregateBytes;
        auto exact = Prepare(review, temp.Path(), "newdir", limits);
        Require(exact.Succeeded() && exact.Metrics().ScanBytesReserved ==
            scanLimits.MaxAggregateBytes,
            "An exact reviewed scan budget was rejected or misreported.");
#else
        Require(result.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform result was not reported.");
#endif
    }

    void TestExactDirectoryCreationAndNoRecoveryRecord()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest& request)
            {
                approvalCalled = true;
                Require(request.Plan.SelectedRelativePath() == "newdir",
                    "Approval did not bind the exact selected path.");
                Require(request.Target.RelativePath == "newdir" &&
                    request.Target.Disposition ==
                        ExactDirectoryCreationPlanDisposition::CreateCandidate,
                    "Approval did not bind the selected create row.");
                Require(request.Plan.PlanIdentity().IsEmpty() == false &&
                    request.ObservedIdentity.IsComplete(),
                    "Approval did not receive complete F1a/F1b identities.");
                Require(request.ParentRelativePath.empty() &&
                    request.ParentPhysicalId ==
                        request.Plan.Binding().ReviewedRoot.PhysicalId,
                    "Approval did not bind the pre-existing workspace root.");
                Require(request.DestinationAbsentAtFinalProbe,
                    "Approval did not receive final native absence evidence.");
                Require(request.Limits.MaxPostApprovalListingPasses == 1 &&
                    request.Limits.MaxPostApprovalNativeNameProbes == 1 &&
                    request.Limits.MaxPostApprovalScanBytes >=
                        request.Plan.Binding().ScanLimits.MaxAggregateBytes,
                    "Approval did not receive the bounded post-approval operation policy.");
                return true;
            });
#ifdef _WIN32
        Require(approvalCalled, "The valid selected leaf did not request approval.");
        Require(result.Status == ExactDirectoryCreationExecutionStatus::Created &&
            result.Succeeded() && result.DirectoryCreatedByCall &&
            result.CreatedDirectoryIdentityVerified && !result.OutcomeUncertain,
            "The exclusive directory create did not return verified success.");
        Require(result.CreateAttempted && result.Metrics.NativeCreateAttempted &&
            result.DestinationAbsentAtApproval && result.DestinationAbsentAfterApproval &&
            result.PostApprovalScopeMatched &&
            result.Metrics.PostApprovalScanBytesReserved > 0 &&
            result.Metrics.PostApprovalScanBytesObserved <=
                result.Metrics.PostApprovalScanBytesReserved &&
            result.Metrics.PostApprovalScanPeakNativeHandlesReserved <=
                result.AppliedLimits.Binding.MaxConcurrentNativeHandles,
            "The create report omitted its approval or post-approval boundary.");
        Require(result.HistoricalRecoveryAvailable == false &&
            result.AutomaticCleanupPerformed == false &&
            result.ResidualDirectoryPossible,
            "The result misrepresented its no-history/no-cleanup contract.");
        Require(std::filesystem::is_directory(temp.Path() / "newdir") &&
            !std::filesystem::exists(temp.Path() / ".bootstrapforge"),
            "The operation did not create exactly the selected directory without a journal.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform attempted directory creation.");
#endif
    }

    void TestDirectoryCreationDeclineHasNoEffect()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                return false;
            });
#ifdef _WIN32
        Require(approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::ApprovalDeclined &&
            result.Reason == ExactDirectoryCreationExecutionReason::ApprovalDeclined &&
            !result.CreateAttempted && !result.DirectoryCreatedByCall &&
            !std::filesystem::exists(temp.Path() / "newdir"),
            "A refused directory approval caused or claimed a mutation.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered directory approval.");
#endif
    }

    void TestDirectoryCompetitorCreatedDuringApprovalIsPreserved()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                WriteBytes(temp.Path() / "newdir", "external");
                return true;
            });
#ifdef _WIN32
        std::ifstream input(temp.Path() / "newdir", std::ios::binary);
        const std::string contents((std::istreambuf_iterator<char>(input)),
            std::istreambuf_iterator<char>());
        const bool competitorRejected =
            (result.Status == ExactDirectoryCreationExecutionStatus::Changed &&
                (result.Reason ==
                        ExactDirectoryCreationExecutionReason::PostApprovalScopeChanged ||
                    result.Reason ==
                        ExactDirectoryCreationExecutionReason::DestinationChangedAfterApproval)) ||
            (result.Status == ExactDirectoryCreationExecutionStatus::Blocked &&
                result.Reason ==
                    ExactDirectoryCreationExecutionReason::PostApprovalPreviewNotReady);
        Require(approvalCalled && competitorRejected &&
            !result.CreateAttempted && !result.DirectoryCreatedByCall &&
            contents == "external",
            "A destination created during approval was overwritten or removed.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the directory race fixture.");
#endif
    }

    void TestDirectoryScopeChangeDuringApprovalIsBlocked()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                WriteBytes(temp.Path() / "unrelated.txt", "scope-change");
                return true;
            });
#ifdef _WIN32
        Require(approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Changed &&
            result.Reason ==
                ExactDirectoryCreationExecutionReason::PostApprovalScopeChanged &&
            !result.PostApprovalScopeMatched && !result.CreateAttempted &&
            !std::filesystem::exists(temp.Path() / "newdir") &&
            std::filesystem::exists(temp.Path() / "unrelated.txt"),
            "A changed workspace scope during approval reached the directory create.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the scope-change fixture.");
#endif
    }

    void TestPostApprovalScanBudgetIsPreflighted()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        ExactDirectoryCreationExecutionLimits limits;
        limits.MaxPostApprovalScanBytes = 1;
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                return true;
            }, limits);
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Blocked &&
            result.Reason == ExactDirectoryCreationExecutionReason::InvalidLimits &&
            !result.Metrics.Binding.NativeIoPerformed,
            "An insufficient post-approval scan budget was not rejected before IO.");
    }

    void TestCombinedPostApprovalHandleBudgetIsPreflighted()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        const auto binding = Prepare(review, temp.Path(), "newdir");
#ifdef _WIN32
        Require(binding.Succeeded(),
            "The handle-budget fixture did not produce a ready F1b binding.");
        ExactDirectoryCreationExecutionLimits limits;
        limits.Binding.MaxConcurrentNativeHandles =
            binding.Metrics().PeakNativeHandlesReserved;
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                return true;
            }, limits);
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Blocked &&
            result.Reason == ExactDirectoryCreationExecutionReason::InvalidLimits &&
            !result.Metrics.Binding.NativeIoPerformed &&
            result.Metrics.PostApprovalScanPeakNativeHandlesReserved >
                limits.Binding.MaxConcurrentNativeHandles &&
            !std::filesystem::exists(temp.Path() / "newdir"),
            "The combined scan-plus-pins handle peak was not preflighted.");
#else
        Require(binding.Status() == LiveExactDirectoryCreationStatus::Unsupported,
            "The unsupported platform entered the handle-budget fixture.");
#endif
    }

    void TestDirectoryTargetCreatedDuringApprovalIsPreserved()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                std::error_code error;
                Require(std::filesystem::create_directory(temp.Path() / "newdir", error) &&
                    !error, "The selected-directory race fixture could not create its competitor.");
                return true;
            });
#ifdef _WIN32
        Require(approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Changed &&
            result.Reason ==
                ExactDirectoryCreationExecutionReason::PostApprovalScopeChanged &&
            !result.CreateAttempted && !result.DirectoryCreatedByCall &&
            std::filesystem::is_directory(temp.Path() / "newdir"),
            "A directory created during approval was treated as this operation's create.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the target-competitor fixture.");
#endif
    }

    void TestCallerEvidenceMovedDuringApprovalIsRejected()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(), Manifest({ Directory("new", "/newdir") }));
        std::optional<ReconciliationPreview> movedPreview;
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "newdir",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                movedPreview.emplace(std::move(review.Preview));
                return true;
            });
#ifdef _WIN32
        Require(approvalCalled && movedPreview.has_value() &&
            result.Status == ExactDirectoryCreationExecutionStatus::Changed &&
            result.Reason ==
                ExactDirectoryCreationExecutionReason::CallerEvidenceChanged &&
            !result.CreateAttempted && !std::filesystem::exists(temp.Path() / "newdir"),
            "Moved caller preview evidence remained executable after approval.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the moved-evidence fixture.");
#endif
    }

    void TestDirectoryCreationDoesNotCreateMissingParents()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("child", "/parent/child") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "parent/child",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                return true;
            });
#ifdef _WIN32
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Blocked &&
            result.Reason ==
                ExactDirectoryCreationExecutionReason::ParentMustAlreadyExist &&
            !result.CreateAttempted &&
            !std::filesystem::exists(temp.Path() / "parent"),
            "F1c created an implicit parent instead of stopping before approval.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the implicit-parent fixture.");
#endif
    }

    void TestExistingDirectoryIsASeparateNoOp()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "existing");
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("existing", "/existing") }));
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "existing",
            [&](const ExactDirectoryCreationApprovalRequest&)
            {
                approvalCalled = true;
                return true;
            });
#ifdef _WIN32
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::NotRequired &&
            result.Reason == ExactDirectoryCreationExecutionReason::None &&
            !result.CreateAttempted && std::filesystem::is_directory(temp.Path() / "existing"),
            "An existing directory was not kept as a separate no-op.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the no-op fixture.");
#endif
    }

    void TestExistingDirectoryNoOpNeedsNoApprovalHandler()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "existing");
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("existing", "/existing") }));
        const auto result = ExactDirectoryCreationExecutor{}.CreateSelectedDirectory(
            review.Desired, review.Preview, temp.Path(), "existing", {});
#ifdef _WIN32
        Require(result.Status == ExactDirectoryCreationExecutionStatus::NotRequired &&
            result.Reason == ExactDirectoryCreationExecutionReason::None &&
            !result.CreateAttempted &&
            std::filesystem::is_directory(temp.Path() / "existing"),
            "A verified existing-directory no-op incorrectly required approval.");
#else
        Require(result.Status == ExactDirectoryCreationExecutionStatus::Unsupported,
            "The unsupported platform entered the no-op fixture.");
#endif
    }

    void TestDirectoryBatchCreatesParentFirstWithOneApproval()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("child", "/parent/child") }));
        const std::vector<std::string> selected{ "parent/child", "parent" };
        std::size_t approvalCalls = 0;
        const auto result = ExactDirectoryCreationBatchExecutor{}.CreateSelectedDirectories(
            review.Desired, review.Preview, temp.Path(), selected,
            [&](const ExactDirectoryCreationBatchApprovalRequest& request)
            {
                ++approvalCalls;
                Require(request.Operations.size() == 2 &&
                    request.Operations[0].RelativePath == "parent" &&
                    request.Operations[1].RelativePath == "parent/child",
                    "The batch approval did not receive the complete parent-first set.");
                Require(!std::filesystem::exists(temp.Path() / "parent"),
                    "A directory was created before whole-batch approval.");
                Require(request.Operations[1].ParentOperationIndex == std::optional<std::size_t>{ 0 },
                    "The child approval target did not bind its selected parent operation.");
                return true;
            });
#ifdef _WIN32
        Require(approvalCalls == 1 &&
            result.Status == ExactDirectoryCreationBatchStatus::Created &&
            result.Succeeded() && result.ApprovalGranted &&
            result.Metrics.CreationOperations == 2 &&
            result.Metrics.ConfirmedDirectoriesCreated == 2 &&
            result.Metrics.CompletedOperations == 2 &&
            result.Operations.size() == 2 &&
            result.Operations[0].RelativePath == "parent" &&
            result.Operations[1].RelativePath == "parent/child" &&
            result.Operations[0].Execution.CreatedDirectoryIdentityVerified &&
            result.Operations[1].Execution.CreatedDirectoryIdentityVerified &&
            result.NotAttemptedDirectories.empty(),
            "The approved parent-first directory batch did not complete with verified identities.");
        Require(std::filesystem::is_directory(temp.Path() / "parent") &&
            std::filesystem::is_directory(temp.Path() / "parent" / "child") &&
            !std::filesystem::exists(temp.Path() / ".bootstrapforge") &&
            !result.HistoricalRecoveryAvailable && !result.AutomaticCleanupPerformed,
            "The batch did not retain exactly its explicit directory set without recovery artifacts.");
#else
        Require(approvalCalls == 0 &&
            result.Status == ExactDirectoryCreationBatchStatus::Unsupported,
            "The unsupported platform entered the directory batch.");
#endif
    }

    void TestDirectoryBatchDeclinePreventsEveryCreate()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("child", "/parent/child") }));
        const std::vector<std::string> selected{ "parent", "parent/child" };
        std::size_t approvalCalls = 0;
        const auto result = ExactDirectoryCreationBatchExecutor{}.CreateSelectedDirectories(
            review.Desired, review.Preview, temp.Path(), selected,
            [&](const ExactDirectoryCreationBatchApprovalRequest& request)
            {
                ++approvalCalls;
                Require(request.Operations.size() == 2 &&
                    !std::filesystem::exists(temp.Path() / "parent"),
                    "A batch effect occurred before the decline decision.");
                return false;
            });
#ifdef _WIN32
        Require(approvalCalls == 1 &&
            result.Status == ExactDirectoryCreationBatchStatus::ApprovalDeclined &&
            !result.ApprovalGranted &&
            result.Metrics.ConfirmedDirectoriesCreated == 0 &&
            !std::filesystem::exists(temp.Path() / "parent") &&
            result.NotAttemptedDirectories.size() == 2,
            "Declining the batch approval did not leave all selected paths untouched.");
#else
        Require(approvalCalls == 0 &&
            result.Status == ExactDirectoryCreationBatchStatus::Unsupported,
            "The unsupported platform entered the decline fixture.");
#endif
    }

    void TestDirectoryBatchRequiresEveryMissingParentSelected()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("child", "/parent/child") }));
        const std::vector<std::string> selected{ "parent/child" };
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationBatchExecutor{}.CreateSelectedDirectories(
            review.Desired, review.Preview, temp.Path(), selected,
            [&](const ExactDirectoryCreationBatchApprovalRequest&)
            {
                approvalCalled = true;
                return true;
            });
#ifdef _WIN32
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationBatchStatus::Blocked &&
            result.Reason == ExactDirectoryCreationExecutionReason::ParentMustAlreadyExist &&
            !std::filesystem::exists(temp.Path() / "parent"),
            "The batch did not reject an omitted missing parent before approval.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationBatchStatus::Unsupported,
            "The unsupported platform entered the missing-parent fixture.");
#endif
    }

    void TestDirectoryBatchNoOpNeedsNoApproval()
    {
        TempRoot temp;
        std::filesystem::create_directory(temp.Path() / "existing");
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("existing", "/existing") }));
        const std::vector<std::string> selected{ "existing" };
        const auto result = ExactDirectoryCreationBatchExecutor{}.CreateSelectedDirectories(
            review.Desired, review.Preview, temp.Path(), selected, {});
#ifdef _WIN32
        Require(result.Status == ExactDirectoryCreationBatchStatus::NotRequired &&
            result.Succeeded() && !result.ApprovalCallbackInvoked &&
            result.Metrics.CreationOperations == 0 &&
            result.Operations.size() == 1 && result.Operations[0].Attempted &&
            result.Operations[0].Execution.Status ==
                ExactDirectoryCreationExecutionStatus::NotRequired &&
            std::filesystem::is_directory(temp.Path() / "existing"),
            "A selected existing directory did not remain a no-approval no-op.");
#else
        Require(result.Status == ExactDirectoryCreationBatchStatus::Unsupported,
            "The unsupported platform entered the no-op batch fixture.");
#endif
    }

    void TestDirectoryBatchAggregateScanBudgetPreflightsBeforeApproval()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("child", "/parent/child") }));
        const std::vector<std::string> selected{ "parent", "parent/child" };
        ExactDirectoryCreationBatchExecutionLimits limits;
        limits.MaxAggregateBatchScanBytes =
            review.Preview.AppliedScanLimits().MaxAggregateBytes;
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationBatchExecutor{}.CreateSelectedDirectories(
            review.Desired, review.Preview, temp.Path(), selected,
            [&](const ExactDirectoryCreationBatchApprovalRequest&)
            {
                approvalCalled = true;
                return true;
            }, limits);
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationBatchStatus::Blocked &&
            result.Reason == ExactDirectoryCreationExecutionReason::InvalidLimits &&
            result.Metrics.ScannerPassesObserved == 0 &&
            !std::filesystem::exists(temp.Path() / "parent"),
            "The aggregate scan budget was not rejected before approval and native observation.");
    }

    void TestDirectoryBatchRejectsUnapprovedWorkspaceDrift()
    {
        TempRoot temp;
        auto review = MakeReview(temp.Path(),
            Manifest({ Directory("child", "/parent/child") }));
        const std::vector<std::string> selected{ "parent", "parent/child" };
        bool approvalCalled = false;
        const auto result = ExactDirectoryCreationBatchExecutor{}.CreateSelectedDirectories(
            review.Desired, review.Preview, temp.Path(), selected,
            [&](const ExactDirectoryCreationBatchApprovalRequest&)
            {
                approvalCalled = true;
                WriteBytes(temp.Path() / "unrelated.txt", "outside-approved-batch");
                return true;
            });
#ifdef _WIN32
        Require(approvalCalled &&
            result.Status == ExactDirectoryCreationBatchStatus::Changed &&
            result.Metrics.ConfirmedDirectoriesCreated == 0 &&
            !std::filesystem::exists(temp.Path() / "parent") &&
            std::filesystem::exists(temp.Path() / "unrelated.txt"),
            "Workspace drift introduced during batch approval was treated as approved.");
#else
        Require(!approvalCalled &&
            result.Status == ExactDirectoryCreationBatchStatus::Unsupported,
            "The unsupported platform entered the workspace-drift fixture.");
#endif
    }

    void Run(std::string_view name, void (*test)(), std::size_t& passed)
    {
        test();
        ++passed;
        std::cout << "PASS " << name << '\n';
    }
}

int main()
{
    try
    {
        std::size_t passed = 0;
        Run("root-level-read-only-binding", TestRootLevelMissingDirectoryIsObservedWithoutMutation, passed);
        Run("nested-parent-binding-release", TestNestedExistingParentsAndRelease, passed);
        Run("first-missing-parent-only", TestOnlyFirstMissingAncestorIsProbed, passed);
        Run("not-required-no-native-claim", TestNotRequiredDoesNotClaimNativeExistence, passed);
        Run("no-op-no-name-reservation", TestNoOpDoesNotNeedNameProbeReservation, passed);
        Run("post-scan-competitor", TestPostScanCompetitorIsDetected, passed);
        Run("between-probes-competitor", TestCompetitorBetweenAbsenceProbesIsDetected, passed);
        Run("post-scan-file-competitor", TestFileCompetitorAfterScanIsDetectedAndPreserved, passed);
        Run("reparse-competitor-not-followed", TestReparseCompetitorIsNotFollowed, passed);
        Run("interior-space-casefold-alias", TestInteriorSpaceAndCaseFoldAlias, passed);
        Run("replaced-parent", TestReplacedParentIsRejected, passed);
        Run("moved-caller-evidence", TestMovedDesiredEvidenceIsRejectedAfterScan, passed);
        Run("moved-reviewed-preview", TestMovedReviewedPreviewIsRejectedAfterScan, passed);
        Run("unsafe-diagnostic-path-suppression", TestUnsafeSelectionTextIsNotRetainedInDiagnostics, passed);
        Run("fresh-identity-availability", TestObservedIdentityAppearsOnlyAfterFreshMatch, passed);
        Run("root-scan-vs-native-binding", TestRootScanMatchIsDistinctFromNativeRootBinding, passed);
        Run("hook-exception-boundaries-and-release", TestHookExceptionsFailClosedAndReleaseNativePins, passed);
        Run("directory-reservation-bounds", TestBoundReservationsRejectOneUnderBeforeScan, passed);
        Run("scan-budget-preflight", TestScanBudgetFailsBeforeFreshScan, passed);
        Run("single-leaf-directory-create", TestExactDirectoryCreationAndNoRecoveryRecord, passed);
        Run("directory-create-decline", TestDirectoryCreationDeclineHasNoEffect, passed);
        Run("post-approval-competitor", TestDirectoryCompetitorCreatedDuringApprovalIsPreserved, passed);
        Run("post-approval-scope-change", TestDirectoryScopeChangeDuringApprovalIsBlocked, passed);
        Run("post-approval-scan-budget", TestPostApprovalScanBudgetIsPreflighted, passed);
        Run("post-approval-handle-budget", TestCombinedPostApprovalHandleBudgetIsPreflighted, passed);
        Run("post-approval-target-directory", TestDirectoryTargetCreatedDuringApprovalIsPreserved, passed);
        Run("moved-caller-evidence-after-approval", TestCallerEvidenceMovedDuringApprovalIsRejected, passed);
        Run("directory-create-no-implicit-parents", TestDirectoryCreationDoesNotCreateMissingParents, passed);
        Run("existing-directory-execution-no-op", TestExistingDirectoryIsASeparateNoOp, passed);
        Run("existing-directory-no-approval-needed", TestExistingDirectoryNoOpNeedsNoApprovalHandler, passed);
        Run("directory-batch-parent-first", TestDirectoryBatchCreatesParentFirstWithOneApproval, passed);
        Run("directory-batch-decline", TestDirectoryBatchDeclinePreventsEveryCreate, passed);
        Run("directory-batch-explicit-parent-required", TestDirectoryBatchRequiresEveryMissingParentSelected, passed);
        Run("directory-batch-no-op", TestDirectoryBatchNoOpNeedsNoApproval, passed);
        Run("directory-batch-scan-budget", TestDirectoryBatchAggregateScanBudgetPreflightsBeforeApproval, passed);
        Run("directory-batch-rejects-unapproved-drift", TestDirectoryBatchRejectsUnapprovedWorkspaceDrift, passed);
        std::cout << "RESULT " << passed << "/36\n";
        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "FAIL " << exception.what() << '\n';
        return 1;
    }
}
