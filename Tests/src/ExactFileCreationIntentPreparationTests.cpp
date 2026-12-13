#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include <BootstrapForge/Domain/Models/ArchitectureModel.hpp>
#include <BootstrapForge/Domain/Models/Resource.hpp>
#include <BootstrapForge/Domain/Types/Name.hpp>
#include <BootstrapForge/Domain/Types/Path.hpp>
#include <BootstrapForge/Domain/Types/ResourceId.hpp>
#include <BootstrapForge/Domain/Values/FileContent.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace BootstrapForge;
    using Application::Manifest::DesiredManifestValidationResult;
    using Application::Manifest::DesiredManifestValidationStatus;
    using Application::Manifest::ManifestResourceKind;
    using Domain::Models::ArchitectureModel;
    using Domain::Models::Resource;
    using Domain::Models::ResourceKind;
    using Domain::Types::Hash;
    using Domain::Types::Name;
    using Domain::Types::Path;
    using Domain::Types::ResourceId;
    using Domain::Values::FileContent;
    using Infrastructure::Filesystem::PhysicalFilesystemSnapshot;
    using Infrastructure::Filesystem::PhysicalSnapshotLimits;
    using Infrastructure::Filesystem::PhysicalSnapshotStatus;
    using Infrastructure::Generation::ExactFileCreationIntentError;
    using Infrastructure::Generation::ExactFileCreationIntentLimits;
    using Infrastructure::Generation::ExactFileCreationIntentPreparer;
    using Infrastructure::Generation::ExactFileCreationIntentStatus;
    using Infrastructure::Generation::PreparedExactFileCreationIntent;
    using Infrastructure::Reconciliation::ReconciliationPreview;
    using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
    using Infrastructure::Reconciliation::ReconciliationPreviewLimits;
    using Infrastructure::Reconciliation::ReconciliationPreviewStatus;
    using Infrastructure::Validation::DesiredManifestValidator;

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    Hash HashBytes(std::string_view value)
    {
        return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::as_bytes(std::span(value.data(), value.size())));
    }

    std::string PhysicalId(std::size_t number)
    {
        constexpr std::string_view hex = "0123456789abcdef";
        std::string tail(32, '0');
        tail[30] = hex[(number >> 4) & 0xf];
        tail[31] = hex[number & 0xf];
        return "bf-win-fileid-v1:0000000000000001:" + tail;
    }

    nlohmann::json Directory(std::string id, std::string path)
    {
        return nlohmann::json{
            {"id", std::move(id)}, {"path", std::move(path)}, {"kind", "directory"}};
    }

    nlohmann::json File(std::string id, std::string path, std::string bytes)
    {
        return nlohmann::json{
            {"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "file"}, {"content", std::move(bytes)}};
    }

    nlohmann::json SymbolicLink(std::string id, std::string path, std::string target)
    {
        return nlohmann::json{
            {"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "symbolic-link"}, {"target", std::move(target)}};
    }

    std::string Manifest(std::vector<nlohmann::json> resources, bool pretty = false)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = std::move(resources);
        root["relationships"] = nlohmann::json::array();
        return root.dump(pretty ? 2 : -1);
    }

    std::string RelationshipManifest()
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = nlohmann::json::array({
            Directory("left", "/left"), Directory("right", "/right")});
        root["relationships"] = nlohmann::json::array({
            nlohmann::json{{"id", "edge"}, {"source", "left"}, {"target", "right"}}});
        return root.dump();
    }

    struct PhysicalSpec final
    {
        std::string Path;
        ResourceKind Kind = ResourceKind::File;
        std::string Bytes;
    };

    PhysicalFilesystemSnapshot Snapshot(
        const std::vector<PhysicalSpec>& resources,
        PhysicalSnapshotStatus status = PhysicalSnapshotStatus::Complete,
        PhysicalSnapshotLimits limits = {},
        std::string rootPath = R"(\\?\C:\BF011E2-fixture)",
        std::string rootId = PhysicalId(1))
    {
        PhysicalFilesystemSnapshot snapshot;
        snapshot.Status = status;
        snapshot.AppliedLimits = limits;
        snapshot.Root.Version = "bf-win-root-v1";
        snapshot.Root.CanonicalPath = std::move(rootPath);
        snapshot.Root.PhysicalId = std::move(rootId);
        snapshot.RelationshipsOutOfScope = true;

        std::vector<Resource> modelResources;
        modelResources.reserve(resources.size());
        std::size_t nextId = 2;
        std::size_t directories = 1; // root
        for (const auto& item : resources)
        {
            const std::filesystem::path modelPath("/" + item.Path);
            const std::string leaf = modelPath.filename().string();
            std::optional<FileContent> content;
            Infrastructure::Filesystem::PhysicalSnapshotEvidence evidence;
            evidence.RelativePath = item.Path;
            evidence.Kind = item.Kind;
            evidence.PhysicalId = PhysicalId(nextId++);
            if (item.Kind == ResourceKind::File)
            {
                content.emplace(item.Bytes);
                evidence.RawSizeBytes = item.Bytes.size();
                evidence.RawBlake3 = HashBytes(item.Bytes);
                ++snapshot.Metrics.FilesRead;
                snapshot.Metrics.BytesRead += item.Bytes.size();
                snapshot.Metrics.BytesRetained += item.Bytes.size();
            }
            else
            {
                ++directories;
            }
            Resource seed(ResourceId{}, Name(leaf), Path(modelPath), item.Kind, std::move(content));
            const Hash logical = HashBytes(seed.IdentityCanonical());
            modelResources.emplace_back(ResourceId(logical), Name(leaf), Path(modelPath), item.Kind,
                seed.Content());
            snapshot.Evidence.push_back(std::move(evidence));
        }
        snapshot.Model = ArchitectureModel(std::move(modelResources), {});
        snapshot.Metrics.EntriesVisited = resources.size();
        snapshot.Metrics.DirectoriesRevalidated = directories * 2;
        return snapshot;
    }

    DesiredManifestValidationResult Validate(std::string_view bytes)
    {
        return DesiredManifestValidator{}.ValidateBytes(bytes);
    }

    ReconciliationPreview Preview(
        const DesiredManifestValidationResult& desired,
        const std::vector<PhysicalSpec>& physical,
        PhysicalSnapshotStatus status = PhysicalSnapshotStatus::Complete,
        PhysicalSnapshotLimits scanLimits = {},
        ReconciliationPreviewLimits previewLimits = {},
        std::string rootPath = R"(\\?\C:\BF011E2-fixture)",
        std::string rootId = PhysicalId(1))
    {
        return ReconciliationPreviewBuilder{}.Build(desired,
            Snapshot(physical, status, scanLimits, std::move(rootPath), std::move(rootId)),
            previewLimits);
    }

    struct Fixture final
    {
        DesiredManifestValidationResult Desired;
        ReconciliationPreview Reviewed;

        Fixture(std::string manifest, std::vector<PhysicalSpec> physical,
            PhysicalSnapshotStatus status = PhysicalSnapshotStatus::Complete,
            PhysicalSnapshotLimits scanLimits = {},
            ReconciliationPreviewLimits previewLimits = {},
            std::string rootPath = R"(\\?\C:\BF011E2-fixture)",
            std::string rootId = PhysicalId(1))
            : Desired(Validate(manifest)),
              Reviewed(Preview(Desired, physical, status, scanLimits, previewLimits,
                  std::move(rootPath), std::move(rootId)))
        {
        }
    };

    auto Prepare(const Fixture& fixture, std::string_view path,
        const ExactFileCreationIntentLimits& limits = {})
    {
        return ExactFileCreationIntentPreparer{}.Prepare(fixture.Desired, fixture.Reviewed, path, limits);
    }

    void RequireError(const auto& result, ExactFileCreationIntentError expected)
    {
        Require(!result.Succeeded() && result.Failure && result.Failure->Code == expected,
            "creation-intent preparation must fail with the expected structured code");
    }

    Fixture MainFixture(std::string selectedBytes = std::string("x\0y", 3))
    {
        return Fixture(Manifest({
            Directory("src-dir", "/src"),
            File("selected", "/src/new.bin", std::move(selectedBytes)),
            File("deferred-create", "/src/other.bin", "new"),
            File("update", "/update.bin", "new bytes"),
            File("keep", "/keep.bin", "same")}),
            {{"src", ResourceKind::Directory, {}},
             {"update.bin", ResourceKind::File, "old bytes"},
             {"keep.bin", ResourceKind::File, "same"},
             {"extra.bin", ResourceKind::File, "unmanaged"}});
    }

    void TestReadyIntentAndDeferredScope()
    {
        auto fixture = MainFixture();
        Require(fixture.Desired.Status() == DesiredManifestValidationStatus::Ready &&
            fixture.Reviewed.Status() == ReconciliationPreviewStatus::Ready,
            "fixtures use validated desired and ready C2 evidence");
        const auto result = Prepare(fixture, "src/new.bin");
        Require(result.Succeeded(), "one exact regular-file create candidate is prepared");
        const auto& intent = *result.Intent;
        Require(intent.IsReady() && intent.OperationKind() ==
                Infrastructure::Generation::ExactFileCreationOperationKind::CreateRegularFile &&
            intent.PreimageState() ==
                Infrastructure::Generation::ExactFileCreationPreimageState::Absent &&
            intent.DestinationObservation() ==
                Infrastructure::Generation::ExactFileCreationObservedDestination::NotObservedInSnapshot &&
            !intent.NativeAbsenceVerified() && !intent.IsExecutionAuthority(),
            "the intent separates semantic absence from unverified native availability and authority");
        Require(intent.RelativePath() == "src/new.bin" && intent.DesiredLogicalId() == "selected" &&
            intent.DesiredBytes() == std::string("x\0y", 3) && intent.DesiredSize() == 3 &&
            intent.DesiredBlake3() == HashBytes(std::string("x\0y", 3)),
            "selected desired bytes are retained exactly, including embedded NUL");
        Require(intent.ParentDirectories().size() == 1 &&
            intent.ParentDirectories()[0].RelativePath == "src" &&
            intent.ParentDirectories()[0].Kind == ResourceKind::Directory &&
            intent.ParentDirectories()[0].ObservedPhysicalId == PhysicalId(2),
            "only the already-observed parent chain is bound");
        Require(intent.DeferredScope().PreviewEntries == fixture.Reviewed.Entries().size() &&
            intent.DeferredScope().OtherCreateCandidates == 1 &&
            intent.DeferredScope().DeferredUpdateCandidates == 1 &&
            intent.DeferredScope().UnchangedEntries == 2 &&
            intent.DeferredScope().InformationalUnmanagedExtras == 1,
            "other creates and updates are deferred while unchanged and extra scope is counted");
        Require(intent.IntentIdentity().has_value() && intent.Metrics().DesiredBytesHashed == 3 &&
            intent.Metrics().DesiredBytesRetained == 3 &&
            !intent.IsExecutionAuthority(), "a ready identity is review evidence, not authority");
    }

    void TestZeroByteRootLevelAndImplicitParents()
    {
        Fixture rootFile(Manifest({File("empty", "/root-empty.dat", "")}), {});
        const auto rootResult = Prepare(rootFile, "root-empty.dat");
        Require(rootResult.Succeeded() && rootResult.Intent->DesiredSize() == 0 &&
            rootResult.Intent->DesiredBytes().empty() && rootResult.Intent->ParentDirectories().empty() &&
            rootResult.Intent->PreimageState() ==
                Infrastructure::Generation::ExactFileCreationPreimageState::Absent,
            "zero-byte root-level file is distinct from an absent preimage snapshot");
        auto zeroByteLimit = ExactFileCreationIntentLimits{};
        zeroByteLimit.MaxDesiredFileBytes = 0;
        Require(Prepare(rootFile, "root-empty.dat", zeroByteLimit).Succeeded(),
            "zero-byte desired content fits an explicit zero-byte payload cap");

        Fixture explicitRoot(Manifest({
            Directory("logical-root", "/"), File("root-child", "/child.bin", "root bytes")}), {});
        const auto rootBinding = Prepare(explicitRoot, "child.bin");
        Require(rootBinding.Succeeded() && rootBinding.Intent->Binding().HasExplicitLogicalRoot &&
            rootBinding.Intent->ParentDirectories().empty(),
            "an explicit logical root is bound as context, never treated as a create operation or parent");

        Fixture implicitParents(Manifest({
            File("nested", "/src/deep/new.bin", "payload")}),
            {{"src", ResourceKind::Directory, {}},
             {"src/deep", ResourceKind::Directory, {}}});
        const auto nested = Prepare(implicitParents, "src/deep/new.bin");
        Require(nested.Succeeded() && nested.Intent->ParentDirectories().size() == 2 &&
            nested.Intent->ParentDirectories()[0].RelativePath == "src" &&
            nested.Intent->ParentDirectories()[1].RelativePath == "src/deep",
            "implicit desired parents are accepted only when C2 observed both as directories");

        Fixture missingParent(Manifest({File("nested", "/missing/new.bin", "payload")}), {});
        RequireError(Prepare(missingParent, "missing/new.bin"),
            ExactFileCreationIntentError::ParentNotObservedDirectory);
    }

    void TestDeterministicAndBoundIdentity()
    {
        auto first = MainFixture();
        auto second = MainFixture();
        const auto one = Prepare(first, "src/new.bin");
        const auto two = Prepare(second, "src/new.bin");
        Require(one.Succeeded() && two.Succeeded() &&
            one.Intent->IntentIdentity() == two.Intent->IntentIdentity(),
            "canonical identity is deterministic for identical reviewed inputs");
        const auto secondCandidate = Prepare(first, "src/other.bin");
        Require(secondCandidate.Succeeded() &&
            secondCandidate.Intent->IntentIdentity() != one.Intent->IntentIdentity(),
            "selection of a different create candidate changes the intent identity");

        auto changedContent = MainFixture("different");
        const auto changed = Prepare(changedContent, "src/new.bin");
        Require(changed.Succeeded() && changed.Intent->IntentIdentity() != one.Intent->IntentIdentity(),
            "different desired bytes change the intent identity");

        Fixture changedRoot(Manifest({Directory("src-dir", "/src"),
            File("selected", "/src/new.bin", std::string("x\0y", 3))}),
            {{"src", ResourceKind::Directory, {}}}, PhysicalSnapshotStatus::Complete, {}, {},
            R"(\\?\C:\BF011E2-other-root)", PhysicalId(99));
        const auto otherRoot = Prepare(changedRoot, "src/new.bin");
        Require(otherRoot.Succeeded() && otherRoot.Intent->IntentIdentity() != one.Intent->IntentIdentity(),
            "root identity changes the canonical intent identity");

        auto changedLimits = ExactFileCreationIntentLimits{};
        changedLimits.MaxMetadataBytes--;
        const auto differentPolicy = Prepare(second, "src/new.bin", changedLimits);
        Require(differentPolicy.Succeeded() &&
            differentPolicy.Intent->IntentIdentity() != one.Intent->IntentIdentity(),
            "the applied intent limits are bound into identity");
    }

    void TestDesiredValidationPolicyBinding()
    {
        const auto manifest = Manifest({
            Directory("src-dir", "/src"), File("selected", "/src/new.bin", "payload")});
        Fixture defaults(manifest, {{"src", ResourceKind::Directory, {}}});
        const auto defaultIntent = Prepare(defaults, "src/new.bin");
        Require(defaultIntent.Succeeded(), "default validator policy prepares a create intent");

        Infrastructure::Validation::DesiredManifestValidationLimits customLimits;
        customLimits.MaxManifestBytes = manifest.size();
        customLimits.MaxDiagnostics = 31;
        auto customDesired = DesiredManifestValidator{}.ValidateBytes(manifest, customLimits);
        Require(customDesired.Status() == DesiredManifestValidationStatus::Ready &&
            customDesired.Desired()->AppliedPolicy().MaxManifestBytes == manifest.size() &&
            customDesired.Desired()->AppliedPolicy().MaxDiagnostics == 31,
            "validated desired evidence retains caller-selected validation limits");
        auto customPreview = ReconciliationPreviewBuilder{}.Build(customDesired,
            Snapshot({{"src", ResourceKind::Directory, {}}}));
        Require(customPreview.Status() == ReconciliationPreviewStatus::Ready &&
            customPreview.SemanticFingerprint() == defaults.Reviewed.SemanticFingerprint(),
            "validator limits do not change the C2 semantic snapshot for identical desired content");
        const auto customIntent = ExactFileCreationIntentPreparer{}.Prepare(
            customDesired, customPreview, "src/new.bin");
        Require(customIntent.Succeeded() &&
            customIntent.Intent->Binding().DesiredValidationLimits.MaxManifestBytes == manifest.size() &&
            customIntent.Intent->Binding().DesiredValidationLimits.MaxDiagnostics == 31 &&
            customIntent.Intent->Binding().DesiredManifestPolicyVersion ==
                Application::Manifest::DesiredManifestValidationPolicyVersion &&
            customIntent.Intent->IntentIdentity() != defaultIntent.Intent->IntentIdentity(),
            "the exact validator policy and version are bound into the create-intent identity");
    }

    void TestRawManifestProvenanceAndSelection()
    {
        const auto compact = Manifest({Directory("src-dir", "/src"),
            File("selected", "/src/new.bin", "bytes")});
        const auto pretty = Manifest({Directory("src-dir", "/src"),
            File("selected", "/src/new.bin", "bytes")}, true);
        Fixture compactFixture(compact, {{"src", ResourceKind::Directory, {}}});
        Fixture prettyFixture(pretty, {{"src", ResourceKind::Directory, {}}});
        Require(compactFixture.Reviewed.SemanticFingerprint() == prettyFixture.Reviewed.SemanticFingerprint(),
            "format-only manifest changes retain semantic C2 identity");
        RequireError(ExactFileCreationIntentPreparer{}.Prepare(
            prettyFixture.Desired, compactFixture.Reviewed, "src/new.bin"),
            ExactFileCreationIntentError::RawManifestMismatch);

        RequireError(Prepare(compactFixture, "SRC/new.bin"),
            ExactFileCreationIntentError::SelectedPathCaseMismatch);
        RequireError(Prepare(compactFixture, "src/missing.bin"),
            ExactFileCreationIntentError::SelectedResourceMissing);

        Fixture existingEmpty(Manifest({File("existing", "/existing.bin", "")} ),
            {{"existing.bin", ResourceKind::File, ""}});
        RequireError(Prepare(existingEmpty, "existing.bin"),
            ExactFileCreationIntentError::SelectedPreviewEntryNotCreateCandidate);

        Fixture existingNonempty(Manifest({File("existing", "/existing.bin", "new bytes")} ),
            {{"existing.bin", ResourceKind::File, "old bytes"}});
        RequireError(Prepare(existingNonempty, "existing.bin"),
            ExactFileCreationIntentError::SelectedPreviewEntryNotCreateCandidate);

        for (const auto unsafe : {".git/file", ".bootstrapforge/metadata", "src/CON.txt",
                 "src/name~1.bin", "src/trailing."})
            RequireError(Prepare(compactFixture, unsafe), ExactFileCreationIntentError::UnsafeSelectedPath);
    }

    void TestStatusesAndMovedFromEvidence()
    {
        const auto manifest = Manifest({File("new", "/new.bin", "bytes")});
        Fixture incomplete(manifest, {}, PhysicalSnapshotStatus::Incomplete);
        const auto incompleteResult = Prepare(incomplete, "new.bin");
        Require(!incompleteResult.Succeeded() &&
            incompleteResult.Status == ExactFileCreationIntentStatus::Incomplete,
            "incomplete C2 evidence remains incomplete");

        Fixture unsupported(manifest, {}, PhysicalSnapshotStatus::UnsupportedPlatform);
        const auto unsupportedResult = Prepare(unsupported, "new.bin");
        Require(!unsupportedResult.Succeeded() &&
            unsupportedResult.Status == ExactFileCreationIntentStatus::Unsupported,
            "unsupported platform evidence remains unsupported");

        Fixture blocked(manifest, {}, PhysicalSnapshotStatus::Blocked);
        RequireError(Prepare(blocked, "new.bin"), ExactFileCreationIntentError::PreviewNotReady);

        Fixture unsupportedLink(Manifest({SymbolicLink("link", "/new.bin", "target")}), {});
        const auto unsupportedDesired = Prepare(unsupportedLink, "new.bin");
        Require(!unsupportedDesired.Succeeded() &&
            unsupportedDesired.Status == ExactFileCreationIntentStatus::Unsupported,
            "symbolic-link desired resources are explicitly unsupported");
        Fixture unsupportedRelationship(RelationshipManifest(), {});
        const auto unsupportedRelation = Prepare(unsupportedRelationship, "left");
        Require(!unsupportedRelation.Succeeded() &&
            unsupportedRelation.Status == ExactFileCreationIntentStatus::Unsupported,
            "desired relationships remain outside the single-file creation contract");

        Fixture explicitEmpty(Manifest({}), {});
        RequireError(Prepare(explicitEmpty, "new.bin"), ExactFileCreationIntentError::EmptyIntent);

        Fixture invalidDesired("{invalid", {});
        RequireError(Prepare(invalidDesired, "new.bin"),
            ExactFileCreationIntentError::DesiredEvidenceNotReady);

        auto movedPreview = Fixture(manifest, {});
        auto owner = std::move(movedPreview.Reviewed);
        Require(owner.Status() == ReconciliationPreviewStatus::Ready,
            "move transfers the valid preview to its owner");
        RequireError(Prepare(movedPreview, "new.bin"), ExactFileCreationIntentError::PreviewNotReady);

        auto movedDesired = Fixture(manifest, {});
        auto desiredOwner = std::move(movedDesired.Desired);
        Require(desiredOwner.Status() == DesiredManifestValidationStatus::Ready,
            "move transfers validated desired evidence");
        RequireError(Prepare(movedDesired, "new.bin"), ExactFileCreationIntentError::DesiredEvidenceNotReady);
    }

    void TestLimitsAndIndependentScanBudget()
    {
        auto fixture = MainFixture();
        const std::string_view selected("x\0y", 3);
        ExactFileCreationIntentLimits limits;
        limits.MaxDesiredFileBytes = selected.size();
        limits.MaxPreviewEntries = fixture.Reviewed.Entries().size();
        limits.MaxParentDirectories = 1;
        limits.MaxPathBytes = std::string_view("src/new.bin").size();
        limits.MaxComponentBytes = std::string_view("new.bin").size();
        limits.MaxLogicalIdBytes = std::string_view("selected").size();
        const auto exact = Prepare(fixture, "src/new.bin", limits);
        Require(exact.Succeeded(), "exact desired, path, ID, preview-entry, and parent limits are accepted");

        limits.MaxDesiredFileBytes = selected.size() - 1;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::FileByteLimitExceeded);
        limits = {};
        limits.MaxPreviewEntries = fixture.Reviewed.Entries().size() - 1;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::PreviewEntryLimitExceeded);
        limits = {};
        limits.MaxParentDirectories = 0;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::ParentLimitExceeded);
        limits = {};
        limits.MaxPathBytes = std::string_view("src/new.bin").size() - 1;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::UnsafeSelectedPath);
        limits = {};
        limits.MaxComponentBytes = std::string_view("new.bin").size() - 1;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::UnsafeSelectedPath);
        limits = {};
        limits.MaxLogicalIdBytes = std::string_view("selected").size() - 1;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::LogicalIdLimitExceeded);

        const auto baseline = Prepare(fixture, "src/new.bin");
        Require(baseline.Succeeded(), "baseline provides exact metadata and canonical work counts");
        limits = {};
        limits.MaxMetadataBytes = baseline.Intent->Metrics().MetadataBytes;
        Require(Prepare(fixture, "src/new.bin", limits).Succeeded(),
            "exact measured metadata cap is accepted");
        --limits.MaxMetadataBytes;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::MetadataLimitExceeded);
        limits = {};
        limits.MaxCanonicalBytes = baseline.Intent->Metrics().CanonicalIdentityBytes;
        Require(Prepare(fixture, "src/new.bin", limits).Succeeded(),
            "exact measured canonical stream cap is accepted");
        --limits.MaxCanonicalBytes;
        RequireError(Prepare(fixture, "src/new.bin", limits),
            ExactFileCreationIntentError::CanonicalIdentityLimitExceeded);

        auto scanLimits = PhysicalSnapshotLimits{};
        scanLimits.MaxFileBytes = 1;
        Fixture payloadBeyondScanCap(Manifest({File("new", "/new.bin", "five!")}), {},
            PhysicalSnapshotStatus::Complete, scanLimits);
        const auto separateCaps = Prepare(payloadBeyondScanCap, "new.bin");
        Require(separateCaps.Succeeded() && separateCaps.Intent->DesiredSize() == 5,
            "proposed bytes use the intent cap, not the physical scan read cap");
    }

    void TestNoMutationAuthorityAndMoveInvalidation()
    {
        auto fixture = MainFixture();
        auto result = Prepare(fixture, "src/new.bin");
        Require(result.Succeeded(), "ready intent is prepared");
        PreparedExactFileCreationIntent moved = std::move(*result.Intent);
        Require(moved.IsReady() && !result.Intent->IsReady() && !result.Succeeded(),
            "moving an intent invalidates its previous owner and result readiness");
        Require(!moved.NativeAbsenceVerified() && !moved.IsExecutionAuthority(),
            "moving does not grant native freshness or execution authority");
        moved = std::move(moved);
        Require(moved.IsReady(), "self-move assignment preserves a valid intent");
    }
}

int main()
{
    std::cout << "BootstrapForge exact file creation intent preparation tests\n";
    try
    {
        TestReadyIntentAndDeferredScope();
        std::cout << "[PASS] Selected create intent, exact bytes, and deferred scope\n";
        TestZeroByteRootLevelAndImplicitParents();
        std::cout << "[PASS] Empty files, root leaves, and observed implicit parents\n";
        TestDeterministicAndBoundIdentity();
        std::cout << "[PASS] Deterministic, context-bound identity\n";
        TestDesiredValidationPolicyBinding();
        std::cout << "[PASS] Applied desired-validation policy binding\n";
        TestRawManifestProvenanceAndSelection();
        std::cout << "[PASS] Raw provenance, exact selection, and path rejection\n";
        TestStatusesAndMovedFromEvidence();
        std::cout << "[PASS] Evidence status and moved-from rejection\n";
        TestLimitsAndIndependentScanBudget();
        std::cout << "[PASS] Exact limits and independent proposed-byte budget\n";
        TestNoMutationAuthorityAndMoveInvalidation();
        std::cout << "[PASS] Move invalidation and no execution authority\n";
        std::cout << "All exact file creation intent tests passed.\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[FAIL] " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
