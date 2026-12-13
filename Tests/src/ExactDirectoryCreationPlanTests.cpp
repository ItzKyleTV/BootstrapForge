#include <BootstrapForge/Domain/Models/ArchitectureModel.hpp>
#include <BootstrapForge/Domain/Models/Resource.hpp>
#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Domain/Types/Name.hpp>
#include <BootstrapForge/Domain/Types/Path.hpp>
#include <BootstrapForge/Domain/Types/ResourceId.hpp>
#include <BootstrapForge/Domain/Values/FileContent.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationPlanPreparation.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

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
    using Infrastructure::Generation::ExactDirectoryCreationPlanDisposition;
    using Infrastructure::Generation::ExactDirectoryCreationPlanError;
    using Infrastructure::Generation::ExactDirectoryCreationPlanLimits;
    using Infrastructure::Generation::ExactDirectoryCreationPlanPreparer;
    using Infrastructure::Generation::ExactDirectoryCreationPlanStatus;
    using Infrastructure::Generation::ExactDirectoryCreationDesiredProvenance;
    using Infrastructure::Reconciliation::ReconciliationPreview;
    using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
    using Infrastructure::Reconciliation::ReconciliationPreviewLimits;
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
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)}, {"kind", "directory"}};
    }

    nlohmann::json File(std::string id, std::string path, std::string bytes)
    {
        return nlohmann::json{{"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "file"}, {"content", std::move(bytes)}};
    }

    std::string Manifest(std::vector<nlohmann::json> resources, bool pretty = false)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = std::move(resources);
        root["relationships"] = nlohmann::json::array();
        return root.dump(pretty ? 2 : -1);
    }

    struct PhysicalSpec final
    {
        std::string Path;
        ResourceKind Kind = ResourceKind::Directory;
        std::string Bytes;
    };

    PhysicalFilesystemSnapshot Snapshot(
        const std::vector<PhysicalSpec>& physical,
        PhysicalSnapshotStatus status = PhysicalSnapshotStatus::Complete,
        PhysicalSnapshotLimits limits = {})
    {
        PhysicalFilesystemSnapshot snapshot;
        snapshot.Status = status;
        snapshot.AppliedLimits = limits;
        snapshot.Root.Version = "bf-win-root-v1";
        snapshot.Root.CanonicalPath = R"(\\?\C:\BF011F1a-pure-fixture)";
        snapshot.Root.PhysicalId = PhysicalId(1);
        snapshot.RelationshipsOutOfScope = true;

        std::vector<PhysicalSpec> orderedPhysical = physical;
        std::sort(orderedPhysical.begin(), orderedPhysical.end(),
            [](const auto& left, const auto& right) { return left.Path < right.Path; });
        std::vector<Resource> modelResources;
        modelResources.reserve(orderedPhysical.size());
        std::size_t nextId = 2;
        std::size_t directoryCount = 1;
        for (const auto& item : orderedPhysical)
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
                ++directoryCount;
            }
            Resource seed(ResourceId{}, Name(leaf), Path(modelPath), item.Kind, std::move(content));
            const Hash logical = HashBytes(seed.IdentityCanonical());
            modelResources.emplace_back(ResourceId(logical), Name(leaf), Path(modelPath), item.Kind,
                seed.Content());
            snapshot.Evidence.push_back(std::move(evidence));
        }
        snapshot.Model = ArchitectureModel(std::move(modelResources), {});
        snapshot.Metrics.EntriesVisited = orderedPhysical.size();
        snapshot.Metrics.DirectoriesRevalidated = directoryCount * 2;
        return snapshot;
    }

    DesiredManifestValidationResult Validate(std::string_view manifest)
    {
        return DesiredManifestValidator{}.ValidateBytes(manifest);
    }

    ReconciliationPreview Preview(
        const DesiredManifestValidationResult& desired,
        const std::vector<PhysicalSpec>& physical,
        PhysicalSnapshotStatus status = PhysicalSnapshotStatus::Complete,
        PhysicalSnapshotLimits scanLimits = {},
        ReconciliationPreviewLimits previewLimits = {})
    {
        return ReconciliationPreviewBuilder{}.Build(desired,
            Snapshot(physical, status, scanLimits), previewLimits);
    }

    struct Fixture final
    {
        DesiredManifestValidationResult Desired;
        ReconciliationPreview Reviewed;

        Fixture(std::string manifest, std::vector<PhysicalSpec> physical,
            PhysicalSnapshotStatus status = PhysicalSnapshotStatus::Complete,
            PhysicalSnapshotLimits scanLimits = {},
            ReconciliationPreviewLimits previewLimits = {})
            : Desired(Validate(manifest)),
              Reviewed(Preview(Desired, physical, status, scanLimits, previewLimits))
        {
        }
    };

    auto Prepare(const Fixture& fixture, std::string_view selected,
        const ExactDirectoryCreationPlanLimits& limits = {})
    {
        return ExactDirectoryCreationPlanPreparer{}.Prepare(
            fixture.Desired, fixture.Reviewed, selected, limits);
    }

    void RequireError(const auto& result, ExactDirectoryCreationPlanError error)
    {
        Require(!result.Succeeded() && result.Failure && result.Failure->Code == error,
            "directory plan returns the expected structured failure");
    }

    Fixture NestedImplicitFixture()
    {
        return Fixture(Manifest({File("payload", "/alpha/beta/item.txt", "content")} ), {});
    }

    void TestRootAndNestedCreatePlans()
    {
        Fixture root(Manifest({Directory("root-dir", "/new-dir")} ), {});
        const auto rootResult = Prepare(root, "new-dir");
        Require(rootResult.Succeeded() && rootResult.Status == ExactDirectoryCreationPlanStatus::Ready &&
            rootResult.Plan && !rootResult.NoOp, "root-level directory candidate produces a Ready plan");
        const auto& rootPlan = *rootResult.Plan;
        Require(rootPlan.IsReady() && !rootPlan.IsExecutionAuthority() &&
            !rootPlan.NativeAbsenceVerified() && rootPlan.Entries().size() == 1 &&
            !rootPlan.PlanIdentity().IsEmpty() &&
            rootPlan.Metrics().PlanEntries == rootPlan.Entries().size() &&
            rootPlan.Metrics().PreviewEntriesExamined == rootPlan.DeferredScope().PreviewEntries &&
            rootPlan.Entries()[0].RelativePath == "new-dir" &&
            rootPlan.Entries()[0].ParentRelativePath.empty() &&
            rootPlan.Entries()[0].DesiredProvenance == ExactDirectoryCreationDesiredProvenance::ExplicitDirectory &&
            rootPlan.Entries()[0].DesiredLogicalId == "root-dir" &&
            rootPlan.Entries()[0].Disposition == ExactDirectoryCreationPlanDisposition::CreateCandidate &&
            rootPlan.Entries()[0].RequiredPreimage ==
                Infrastructure::Generation::ExactDirectoryCreationPreimageState::Absent &&
            rootPlan.Entries()[0].SnapshotObservation ==
                Infrastructure::Generation::ExactDirectoryCreationSnapshotObservation::NotObservedInSnapshot &&
            rootPlan.Entries()[0].ObservedParentPhysicalId == PhysicalId(1),
            "a root-level create binds semantic absence separately from unobserved C2 state");

        auto nested = NestedImplicitFixture();
        const auto nestedResult = Prepare(nested, "alpha/beta");
        Require(nestedResult.Succeeded() && nestedResult.Plan && nestedResult.Plan->Entries().size() == 2,
            "an implicit nested directory includes its complete required ancestor closure");
        const auto& rows = nestedResult.Plan->Entries();
        Require(rows[0].RelativePath == "alpha" && rows[1].RelativePath == "alpha/beta" &&
            rows[0].DesiredProvenance == ExactDirectoryCreationDesiredProvenance::ImplicitDirectory &&
            rows[1].DesiredProvenance == ExactDirectoryCreationDesiredProvenance::ImplicitDirectory &&
            rows[0].Disposition == ExactDirectoryCreationPlanDisposition::CreateCandidate &&
            rows[1].Disposition == ExactDirectoryCreationPlanDisposition::DependentCreateCandidate &&
            rows[0].ObservedParentPhysicalId == PhysicalId(1) &&
            !rows[1].ObservedParentPhysicalId &&
            nestedResult.Plan->Metrics().NativeIoPerformed == false &&
            nestedResult.Plan->DeferredScope().DeferredFileCreateCandidates == 1,
            "descendants are explicit dependent candidates and remain unverified below absent parents");

        Fixture mixed(Manifest({Directory("explicit-alpha", "/alpha"),
                File("payload", "/alpha/beta/item.txt", "content")} ), {});
        const auto mixedResult = Prepare(mixed, "alpha/beta");
        Require(mixedResult.Succeeded() && mixedResult.Plan && mixedResult.Plan->Entries().size() == 2 &&
            mixedResult.Plan->Entries()[0].DesiredProvenance ==
                ExactDirectoryCreationDesiredProvenance::ExplicitDirectory &&
            mixedResult.Plan->Entries()[0].DesiredLogicalId == "explicit-alpha" &&
            mixedResult.Plan->Entries()[1].DesiredProvenance ==
                ExactDirectoryCreationDesiredProvenance::ImplicitDirectory &&
            mixedResult.Plan->Entries()[1].Disposition ==
                ExactDirectoryCreationPlanDisposition::DependentCreateCandidate,
            "explicit and implicit required ancestors keep distinct validated provenance");
    }

    void TestMixedExistingAndMissingClosureAndDeferredPartition()
    {
        Fixture fixture(Manifest({Directory("a", "/a"), Directory("selected", "/a/b"),
                Directory("other-dir", "/other"), File("new-file", "/new.txt", "new"),
                File("update", "/update.txt", "new-bytes"), File("keep", "/keep.txt", "same")} ),
            {{"a", ResourceKind::Directory, {}}, {"keep.txt", ResourceKind::File, "same"},
             {"update.txt", ResourceKind::File, "old"}, {"extra.txt", ResourceKind::File, "extra"}});
        const auto result = Prepare(fixture, "a/b");
        Require(result.Succeeded() && result.Plan && result.Plan->Entries().size() == 2,
            "selected plan contains only its directory ancestor closure");
        const auto& plan = *result.Plan;
        Require(plan.Entries()[0].Disposition == ExactDirectoryCreationPlanDisposition::AlreadyObservedDirectory &&
            plan.Entries()[0].ObservedPhysicalId == PhysicalId(2) &&
            plan.Entries()[1].Disposition == ExactDirectoryCreationPlanDisposition::CreateCandidate &&
            plan.Entries()[1].ObservedParentPhysicalId == PhysicalId(2),
            "existing parent identity is carried only from C2 and the missing child remains unverified");
        const auto& deferred = plan.DeferredScope();
        Require(deferred.PreviewEntries == 7 && deferred.SelectedClosureEntries == 2 &&
            deferred.DeferredDirectoryCreateCandidates == 1 &&
            deferred.DeferredFileCreateCandidates == 1 && deferred.DeferredUpdateCandidates == 1 &&
            deferred.DeferredUnchangedEntries == 1 && deferred.InformationalUnmanagedExtras == 1 &&
            deferred.PreviewEntries - deferred.SelectedClosureEntries ==
                deferred.DeferredDirectoryCreateCandidates + deferred.DeferredFileCreateCandidates +
                deferred.DeferredUpdateCandidates + deferred.DeferredUnchangedEntries +
                deferred.InformationalUnmanagedExtras,
            "every unrelated C2 action is counted exactly once outside the selected closure");
        Require(deferred.InformationalScopeExclusions == 0,
            "scope exclusions are reported separately from C2 action rows");
    }

    void TestVerifiedSnapshotNoOpIsNotAPlan()
    {
        Fixture fixture(Manifest({Directory("existing", "/already-here")} ),
            {{"already-here", ResourceKind::Directory, {}}});
        const auto result = Prepare(fixture, "already-here");
        Require(result.Succeeded() && result.Status == ExactDirectoryCreationPlanStatus::NotRequired &&
            !result.Plan && result.NoOp && result.NoOp->IsValid() &&
            !result.NoOp->IsExecutionAuthority() && !result.NoOp->NativeExistenceVerified() &&
            result.NoOp->SelectedRelativePath() == "already-here" &&
            result.NoOp->ObservedPhysicalId() == PhysicalId(2) &&
            result.NoOp->DesiredProvenance() ==
                ExactDirectoryCreationDesiredProvenance::ExplicitDirectory &&
            result.NoOp->DesiredLogicalId() == "existing" &&
            result.NoOp->DeferredScope().PreviewEntries == 1 &&
            result.NoOp->DeferredScope().SelectedClosureEntries == 1,
            "an exact unchanged C2 directory is a distinct snapshot no-op, not a create plan");

        Fixture nested(Manifest({Directory("a", "/a"), Directory("b", "/a/b")} ),
            {{"a", ResourceKind::Directory, {}}, {"a/b", ResourceKind::Directory, {}}});
        const auto nestedResult = Prepare(nested, "a/b");
        Require(nestedResult.Succeeded() && nestedResult.Status ==
                ExactDirectoryCreationPlanStatus::NotRequired && !nestedResult.Plan &&
            nestedResult.NoOp && nestedResult.NoOp->ObservedPhysicalId() == PhysicalId(3),
            "a nested selected directory with every required parent observed is also only a no-op");
    }

    void TestSelectionAndEvidenceFailures()
    {
        Fixture fixture(Manifest({Directory("dir", "/Dir"), File("file", "/file.txt", "x")} ), {});
        RequireError(Prepare(fixture, "dir"), ExactDirectoryCreationPlanError::SelectedPathCaseMismatch);
        RequireError(Prepare(fixture, "file.txt"), ExactDirectoryCreationPlanError::SelectedResourceNotDirectory);
        RequireError(Prepare(fixture, "missing"), ExactDirectoryCreationPlanError::SelectedDirectoryNotDeclaredOrImplicit);
        RequireError(Prepare(fixture, ".git/cache"), ExactDirectoryCreationPlanError::UnsafeSelectedPath);
        RequireError(Prepare(fixture, "a//b"), ExactDirectoryCreationPlanError::UnsafeSelectedPath);
        RequireError(Prepare(fixture, "a\\b"), ExactDirectoryCreationPlanError::UnsafeSelectedPath);

        Fixture unmanaged(Manifest({Directory("wanted", "/wanted")} ),
            {{"extra", ResourceKind::File, "unmanaged"}});
        RequireError(Prepare(unmanaged, "extra"),
            ExactDirectoryCreationPlanError::SelectedDirectoryNotDeclaredOrImplicit);

        Fixture kindConflict(Manifest({Directory("wanted", "/wanted")} ),
            {{"wanted", ResourceKind::File, "occupied"}});
        const auto conflict = Prepare(kindConflict, "wanted");
        Require(!conflict.Succeeded() && conflict.Status == ExactDirectoryCreationPlanStatus::Blocked,
            "kind-conflicted C2 evidence cannot be converted into a create plan");

        Fixture incomplete(Manifest({Directory("wanted", "/wanted")} ), {},
            PhysicalSnapshotStatus::Incomplete);
        const auto incompleteResult = Prepare(incomplete, "wanted");
        Require(!incompleteResult.Succeeded() &&
            incompleteResult.Status == ExactDirectoryCreationPlanStatus::Incomplete,
            "incomplete physical scope stays incomplete");

        Fixture relationship(Manifest({Directory("left", "/left"), Directory("right", "/right")} ), {});
        auto unsupportedDesired = DesiredManifestValidator{}.ValidateBytes(
            R"({"version":1,"resources":[{"id":"a","path":"/a","kind":"directory"}],"relationships":[{"id":"r","source":"a","target":"a"}]})");
        auto unsupportedPreview = ReconciliationPreviewBuilder{}.Build(unsupportedDesired,
            Snapshot({}));
        const auto unsupported = ExactDirectoryCreationPlanPreparer{}.Prepare(
            unsupportedDesired, unsupportedPreview, "a");
        Require(!unsupported.Succeeded() &&
            unsupported.Status == ExactDirectoryCreationPlanStatus::Unsupported,
            "unsupported relationships are not converted into directory operations");

        const auto alternateManifest = Manifest({Directory("wanted", "/wanted"),
            File("other", "/other.txt", "different formatting" )}, true);
        Fixture oldEvidence(Manifest({Directory("wanted", "/wanted"),
            File("other", "/other.txt", "different formatting")} ), {});
        auto changedDesired = Validate(alternateManifest);
        const auto rawMismatch = ExactDirectoryCreationPlanPreparer{}.Prepare(
            changedDesired, oldEvidence.Reviewed, "wanted");
        RequireError(rawMismatch, ExactDirectoryCreationPlanError::RawManifestMismatch);

        auto movedDesired = Validate(Manifest({Directory("wanted", "/wanted")} ));
        auto movedPreview = Preview(movedDesired, {});
        auto movedDesiredValue = std::move(movedDesired);
        auto movedPreviewValue = std::move(movedPreview);
        const auto moved = ExactDirectoryCreationPlanPreparer{}.Prepare(
            movedDesired, movedPreview, "wanted");
        Require(!moved.Succeeded(), "moved-from C1/C2 evidence fails closed");
        Require(movedDesiredValue.Status() ==
                Application::Manifest::DesiredManifestValidationStatus::Ready &&
            movedPreviewValue.Status() ==
                Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "move test retains the actual valid values on the owning destinations");
    }

    void TestDeterministicIdentityAndScopeBinding()
    {
        const auto manifest = Manifest({Directory("wanted", "/wanted"),
            File("unrelated", "/unrelated.txt", "new")});
        Fixture first(manifest, {{"unrelated.txt", ResourceKind::File, "old"}});
        Fixture repeated(manifest, {{"unrelated.txt", ResourceKind::File, "old"}});
        // Reordering equivalent physical evidence must not affect canonical
        // C2 or selected-plan identities.
        Fixture orderedA(manifest, {{"unrelated.txt", ResourceKind::File, "old"},
            {"extra.txt", ResourceKind::File, "extra"}});
        Fixture orderedB(manifest, {{"extra.txt", ResourceKind::File, "extra"},
            {"unrelated.txt", ResourceKind::File, "old"}});
        const auto a = Prepare(first, "wanted");
        const auto b = Prepare(repeated, "wanted");
        Require(a.Succeeded() && b.Succeeded() && a.Plan->PlanIdentity() == b.Plan->PlanIdentity(),
            "identical explicit C1/C2 evidence yields deterministic identity");
        const auto orderedPlanA = Prepare(orderedA, "wanted");
        const auto orderedPlanB = Prepare(orderedB, "wanted");
        Require(orderedA.Reviewed.SemanticFingerprint() == orderedB.Reviewed.SemanticFingerprint() &&
            orderedPlanA.Succeeded() && orderedPlanB.Succeeded() &&
            orderedPlanA.Plan->PlanIdentity() == orderedPlanB.Plan->PlanIdentity(),
            "canonical preview and plan fingerprints are stable for equivalent source order");

        Fixture changedScope(manifest,
            {{"unrelated.txt", ResourceKind::File, "changed bytes"}});
        const auto changed = Prepare(changedScope, "wanted");
        Require(changed.Succeeded() && changed.Plan->PlanIdentity() != a.Plan->PlanIdentity(),
            "unrelated scope evidence changes remain bound through the C2 fingerprint");

        Fixture formatted(Manifest({Directory("wanted", "/wanted"),
            File("unrelated", "/unrelated.txt", "new")}, true),
            {{"unrelated.txt", ResourceKind::File, "old"}});
        const auto rawChanged = Prepare(formatted, "wanted");
        Require(rawChanged.Succeeded() && rawChanged.Plan->PlanIdentity() != a.Plan->PlanIdentity(),
            "raw manifest formatting remains bound even when semantic declarations match");

        ExactDirectoryCreationPlanLimits changedLimits;
        changedLimits.MaxCanonicalBytes -= 1;
        const auto limitBound = Prepare(first, "wanted", changedLimits);
        Require(limitBound.Succeeded() && limitBound.Plan->PlanIdentity() != a.Plan->PlanIdentity(),
            "applied pure-plan limits are part of canonical identity");

        PhysicalSnapshotLimits differentScanLimits;
        differentScanLimits.MaxEntries -= 1;
        Fixture changedPolicy(manifest, {{"unrelated.txt", ResourceKind::File, "old"}},
            PhysicalSnapshotStatus::Complete, differentScanLimits);
        const auto policyPlan = Prepare(changedPolicy, "wanted");
        Require(policyPlan.Succeeded() && policyPlan.Plan->PlanIdentity() != a.Plan->PlanIdentity(),
            "reviewed scan policy and applied scan limits are bound independently of selected rows");
    }

    void TestExactAndOneUnderLimits()
    {
        Fixture fixture(Manifest({Directory("a", "/a"), Directory("selected", "/a/b")} ),
            {{"a", ResourceKind::Directory, {}}});
        const auto baseline = Prepare(fixture, "a/b");
        Require(baseline.Succeeded() && baseline.Plan, "baseline plan prepares");
        const auto& metrics = baseline.Plan->Metrics();
        const auto previewCount = fixture.Reviewed.Entries().size();
        const auto planCount = baseline.Plan->Entries().size();
        const auto parentCount = planCount - 1;

        ExactDirectoryCreationPlanLimits exact;
        exact.MaxPathBytes = 3;
        exact.MaxComponentBytes = 1;
        exact.MaxPreviewEntries = previewCount;
        exact.MaxPlanEntries = planCount;
        exact.MaxParentDirectories = parentCount;
        exact.MaxMetadataBytes = metrics.MetadataBytes;
        exact.MaxCanonicalBytes = metrics.CanonicalIdentityBytes;
        Require(Prepare(fixture, "a/b", exact).Succeeded(),
            "path, component, row, metadata and canonical limits accept their exact required values");

        Fixture widerUnrelated(Manifest({Directory("a", "/a"), Directory("selected", "/a/b"),
                Directory("long-parent", "/longer-parent"),
                Directory("long-child", "/longer-parent/child")} ),
            {{"longer-parent", ResourceKind::Directory, {}},
             {"unrelated-current.txt", ResourceKind::File, "extra"}});
        ExactDirectoryCreationPlanLimits selectedOnly;
        selectedOnly.MaxPathBytes = 3;
        selectedOnly.MaxComponentBytes = 1;
        const auto selectedOnlyPlan = Prepare(widerUnrelated, "a/b", selectedOnly);
        Require(selectedOnlyPlan.Succeeded() && selectedOnlyPlan.Plan &&
            selectedOnlyPlan.Plan->DeferredScope().DeferredDirectoryCreateCandidates == 1 &&
            selectedOnlyPlan.Plan->DeferredScope().InformationalUnmanagedExtras == 1,
            "lowered selected-path caps do not reject valid longer desired or current C2 rows");

        auto underPreview = exact;
        --underPreview.MaxPreviewEntries;
        const auto underPreviewResult = Prepare(fixture, "a/b", underPreview);
        RequireError(underPreviewResult,
            ExactDirectoryCreationPlanError::PreviewEntryLimitExceeded);
        Require(underPreviewResult.Metrics.PreviewEntriesExamined == 0,
            "a preflight row-cap failure reports no rows visited by the evidence pass");
        auto underPlan = exact;
        --underPlan.MaxPlanEntries;
        RequireError(Prepare(fixture, "a/b", underPlan),
            ExactDirectoryCreationPlanError::PlanEntryLimitExceeded);
        auto underParents = exact;
        --underParents.MaxParentDirectories;
        RequireError(Prepare(fixture, "a/b", underParents),
            ExactDirectoryCreationPlanError::ParentLimitExceeded);
        auto underMetadata = exact;
        --underMetadata.MaxMetadataBytes;
        RequireError(Prepare(fixture, "a/b", underMetadata),
            ExactDirectoryCreationPlanError::MetadataLimitExceeded);
        auto underCanonical = exact;
        --underCanonical.MaxCanonicalBytes;
        RequireError(Prepare(fixture, "a/b", underCanonical),
            ExactDirectoryCreationPlanError::CanonicalIdentityLimitExceeded);
        auto underPath = exact;
        --underPath.MaxPathBytes;
        RequireError(Prepare(fixture, "a/b", underPath),
            ExactDirectoryCreationPlanError::UnsafeSelectedPath);
        auto underComponent = exact;
        underComponent.MaxComponentBytes = 0;
        RequireError(Prepare(fixture, "a/b", underComponent),
            ExactDirectoryCreationPlanError::InvalidLimits);

        auto invalid = exact;
        invalid.MaxPathBytes = 0;
        RequireError(Prepare(fixture, "a/b", invalid), ExactDirectoryCreationPlanError::InvalidLimits);

        PhysicalSnapshotLimits shallowScan;
        shallowScan.MaxDepth = 1;
        Fixture depthBound(Manifest({Directory("a", "/a"), Directory("b", "/a/b")} ),
            {}, PhysicalSnapshotStatus::Complete, shallowScan);
        Require(depthBound.Reviewed.Status() ==
                Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "synthetic shallow-scan C2 evidence remains a valid ready preview");
        Require(Prepare(depthBound, "a").Succeeded(),
            "selected directory exactly at the reviewed scan depth is accepted");
        const auto overDepth = Prepare(depthBound, "a/b");
        RequireError(overDepth,
            ExactDirectoryCreationPlanError::SelectedClosureDepthLimitExceeded);
        Require(overDepth.Metrics.PreviewEntriesExamined == 0,
            "depth preflight failure does not report the available rows as examined");

        Fixture nestedNoOp(Manifest({Directory("a", "/a"), Directory("b", "/a/b")} ),
            {{"a", ResourceKind::Directory, {}}, {"a/b", ResourceKind::Directory, {}}});
        const auto noOpBaseline = Prepare(nestedNoOp, "a/b");
        Require(noOpBaseline.Succeeded() && noOpBaseline.NoOp &&
            noOpBaseline.Metrics.PlanEntries == 0 &&
            noOpBaseline.Metrics.AlreadyObservedDirectories == 0 &&
            noOpBaseline.Metrics.PreviewEntriesExamined ==
                noOpBaseline.NoOp->DeferredScope().PreviewEntries,
            "no-op reports actual evidence traversal and zero emitted plan rows");
        ExactDirectoryCreationPlanLimits exactNoOp;
        exactNoOp.MaxMetadataBytes = noOpBaseline.Metrics.MetadataBytes;
        const auto exactNoOpResult = Prepare(nestedNoOp, "a/b", exactNoOp);
        Require(exactNoOpResult.Succeeded() && exactNoOpResult.NoOp &&
            exactNoOpResult.Metrics.MetadataBytes == exactNoOp.MaxMetadataBytes,
            "exact retained metadata limit accepts nested no-op output without unused closure storage");
        auto underNoOp = exactNoOp;
        --underNoOp.MaxMetadataBytes;
        RequireError(Prepare(nestedNoOp, "a/b", underNoOp),
            ExactDirectoryCreationPlanError::MetadataLimitExceeded);
    }
}

int main()
{
    try
    {
        TestRootAndNestedCreatePlans();
        TestMixedExistingAndMissingClosureAndDeferredPartition();
        TestVerifiedSnapshotNoOpIsNotAPlan();
        TestSelectionAndEvidenceFailures();
        TestDeterministicIdentityAndScopeBinding();
        TestExactAndOneUnderLimits();
        std::cout << "Exact directory creation plan tests passed\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "Exact directory creation plan tests failed: " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
