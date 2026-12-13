#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include <BootstrapForge/Tests/TestSupport.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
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
    using Infrastructure::Cryptography::Hashing::Blake3Hasher;
    using Infrastructure::Filesystem::PhysicalFilesystemSnapshot;
    using Infrastructure::Filesystem::PhysicalSnapshotExcludedEvidence;
    using Infrastructure::Filesystem::PhysicalSnapshotExcludedKind;
    using Infrastructure::Filesystem::PhysicalSnapshotExclusionReason;
    using Infrastructure::Filesystem::PhysicalSnapshotEvidence;
    using Infrastructure::Filesystem::PhysicalSnapshotStatus;
    using Infrastructure::Reconciliation::ReconciliationPreview;
    using Infrastructure::Reconciliation::ReconciliationPreviewAction;
    using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
    using Infrastructure::Reconciliation::ReconciliationPreviewLimits;
    using Infrastructure::Reconciliation::ReconciliationPreviewReason;
    using Infrastructure::Reconciliation::ReconciliationPreviewStatus;
    using Infrastructure::Validation::DesiredManifestValidator;

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    Hash HashBytes(std::string_view bytes)
    {
        static const Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(bytes.data(), bytes.size())));
    }

    nlohmann::json ResourceJson(std::string id, std::string path, std::string kind,
        std::optional<std::string> content = std::nullopt)
    {
        nlohmann::json value{
            {"id", std::move(id)},
            {"path", std::move(path)},
            {"kind", std::move(kind)}};
        if (content) value["content"] = std::move(*content);
        return value;
    }

    std::string Manifest(std::vector<nlohmann::json> resources, bool pretty = false)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = std::move(resources);
        root["relationships"] = nlohmann::json::array();
        return root.dump(pretty ? 2 : -1);
    }

    DesiredManifestValidationResult Validate(std::string_view json)
    {
        static const DesiredManifestValidator validator;
        return validator.ValidateBytes(json);
    }

    std::string PhysicalId(std::size_t number)
    {
        constexpr std::string_view hex = "0123456789abcdef";
        std::string tail(32, '0');
        tail[30] = hex[(number >> 4) & 0xf];
        tail[31] = hex[number & 0xf];
        return "bf-win-fileid-v1:0000000000000001:" + tail;
    }

    std::string FoldAsciiForFixture(std::string value)
    {
        for (char& character : value)
            if (character >= 'A' && character <= 'Z')
                character = static_cast<char>(character - 'A' + 'a');
        return value;
    }

    bool IsUnderJournalTreeForFixture(std::string_view path)
    {
        std::size_t start = 0;
        std::string_view previous;
        while (start < path.size())
        {
            const std::size_t slash = path.find('/', start);
            const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
            const auto component = path.substr(start, stop - start);
            if (!previous.empty() && FoldAsciiForFixture(std::string(previous)) == ".bootstrapforge" &&
                FoldAsciiForFixture(std::string(component)) == "journals") return true;
            previous = component;
            if (slash == std::string_view::npos) break;
            start = slash + 1;
        }
        return false;
    }

    bool IsProtectedMetadataEntryForFixture(std::string_view path)
    {
        if (IsUnderJournalTreeForFixture(path)) return true;
        std::size_t start = 0;
        while (start < path.size())
        {
            const std::size_t slash = path.find('/', start);
            if (slash == std::string_view::npos) return false;
            if (FoldAsciiForFixture(std::string(path.substr(start, slash - start))) == ".bootstrapforge")
                return true;
            start = slash + 1;
        }
        return false;
    }

    struct FileSpec final
    {
        std::string Path;
        ResourceKind Kind = ResourceKind::File;
        std::string Bytes;
    };

    PhysicalFilesystemSnapshot SyntheticSnapshot(
        const std::vector<FileSpec>& resources,
        const std::vector<PhysicalSnapshotExcludedEvidence>& exclusions = {})
    {
        PhysicalFilesystemSnapshot snapshot;
        snapshot.Status = PhysicalSnapshotStatus::Complete;
        snapshot.Root.Version = "bf-win-root-v1";
        snapshot.Root.CanonicalPath = "\\\\?\\C:\\BF011C2-fixture";
        snapshot.Root.PhysicalId = PhysicalId(1);
        snapshot.RelationshipsOutOfScope = true;

        std::vector<Resource> modelResources;
        modelResources.reserve(resources.size());
        std::size_t id = 2;
        for (const auto& item : resources)
        {
            const std::filesystem::path modelPath("/" + item.Path);
            const std::string leaf = modelPath.filename().string();
            std::optional<FileContent> content;
            PhysicalSnapshotEvidence evidence;
            evidence.RelativePath = item.Path;
            evidence.Kind = item.Kind;
            evidence.PhysicalId = PhysicalId(id++);
            if (item.Kind == ResourceKind::File)
            {
                content.emplace(item.Bytes);
                evidence.RawSizeBytes = item.Bytes.size();
                evidence.RawBlake3 = HashBytes(item.Bytes);
                snapshot.Metrics.FilesRead++;
                snapshot.Metrics.BytesRead += item.Bytes.size();
                snapshot.Metrics.BytesRetained += item.Bytes.size();
            }
            else
            {
                evidence.RawSizeBytes = 0;
                evidence.RawBlake3.reset();
            }
            Resource seed(ResourceId{}, Name(leaf), Path(modelPath), item.Kind, std::move(content));
            const Hash logical = HashBytes(seed.IdentityCanonical());
            modelResources.emplace_back(ResourceId(logical), Name(leaf), Path(modelPath), item.Kind,
                seed.Content());
            snapshot.Evidence.push_back(std::move(evidence));
            if (item.Kind == ResourceKind::Directory)
                snapshot.Metrics.DirectoriesRevalidated++;
        }
        snapshot.Model = ArchitectureModel(std::move(modelResources), {});
        snapshot.ExcludedEvidence = exclusions;
        for (const auto& item : exclusions)
        {
            if (item.Reason == PhysicalSnapshotExclusionReason::ReparsePoint)
            {
                snapshot.Diagnostics.push_back({
                    Infrastructure::Filesystem::PhysicalSnapshotDiagnosticCode::ReparsePointExcluded,
                    item.RelativePath});
            }
        }
        snapshot.Metrics.EntriesVisited = resources.size() + exclusions.size();
        snapshot.Metrics.EntriesExcluded = exclusions.size();
        std::size_t listedDirectories = 1; // root directory
        for (const auto& item : resources)
            if (item.Kind == ResourceKind::Directory) ++listedDirectories;
        for (const auto& item : exclusions)
        {
            if (IsProtectedMetadataEntryForFixture(item.RelativePath))
                ++snapshot.Metrics.ProtectedMetadataEntriesInspected;
            const std::string folded = FoldAsciiForFixture(item.RelativePath);
            const std::size_t slash = folded.find_last_of('/');
            const std::string_view leaf = std::string_view(folded).substr(
                slash == std::string::npos ? 0 : slash + 1);
            const bool bootstrapRoot = item.Reason == PhysicalSnapshotExclusionReason::InternalMetadata &&
                leaf == ".bootstrapforge";
            const bool listedJournalDirectory = item.Reason == PhysicalSnapshotExclusionReason::RecoveryArtifact &&
                item.Kind == PhysicalSnapshotExcludedKind::Directory &&
                IsUnderJournalTreeForFixture(item.RelativePath);
            if (bootstrapRoot || listedJournalDirectory) ++listedDirectories;
        }
        snapshot.Metrics.DirectoriesRevalidated = listedDirectories * 2;
        return snapshot;
    }

    const Infrastructure::Reconciliation::ReconciliationPreviewEntry* FindEntry(
        const ReconciliationPreview& preview, std::string_view path)
    {
        for (const auto& entry : preview.Entries())
            if (entry.RelativePath == path) return &entry;
        return nullptr;
    }

    ReconciliationPreview Build(std::string_view manifest, const PhysicalFilesystemSnapshot& snapshot,
        const ReconciliationPreviewLimits& limits = {})
    {
        auto desired = Validate(manifest);
        Require(desired.Status() == DesiredManifestValidationStatus::Ready,
            "test desired manifest must validate before preview construction");
        return ReconciliationPreviewBuilder{}.Build(desired, snapshot, limits);
    }

    void TestMatchingCandidatesAndEmptyIntent()
    {
        auto snapshot = SyntheticSnapshot({
            {"src", ResourceKind::Directory, {}},
            {"src/keep.txt", ResourceKind::File, "same"},
            {"orphan.bin", ResourceKind::File, "orphan"}});
        const auto manifest = Manifest({
            ResourceJson("logical-dir", "/src", "directory"),
            ResourceJson("logical-file", "/src/keep.txt", "file", "same"),
            ResourceJson("new-file", "/new/deep/item.txt", "file", "new")});
        auto preview = Build(manifest, snapshot);
        Require(preview.Status() == ReconciliationPreviewStatus::Ready &&
            preview.SemanticFingerprint().has_value(), "consistent observations produce a semantic preview");
        Require(!preview.IsExecutable() && !preview.EstablishesDestructiveAuthority() &&
            !preview.VerifiesPhysicalFreshness() && !preview.IsAuthenticatedPhysicalObservation(),
            "preview cannot authenticate, authorize, or execute supplied physical evidence");
        Require(FindEntry(preview, "src/keep.txt")->Action == ReconciliationPreviewAction::Unchanged,
            "matching raw bytes are unchanged even when logical IDs differ");
        Require(FindEntry(preview, "new")->State.DesiredIsImplicitDirectory &&
            FindEntry(preview, "new/deep")->State.DesiredIsImplicitDirectory,
            "missing nested parents are represented as bounded implicit desired directories");
        for (const auto path : {"new", "new/deep", "new/deep/item.txt"})
        {
            const auto* entry = FindEntry(preview, path);
            Require(entry != nullptr && entry->Action == ReconciliationPreviewAction::CreateCandidate &&
                entry->Reason == ReconciliationPreviewReason::NotObservedInSnapshot &&
                entry->DestinationObservation == Infrastructure::Reconciliation::
                    ReconciliationDestinationObservation::NotObservedInSnapshot,
                "unmatched desired resources remain non-authoritative not-observed candidates");
        }
        Require(FindEntry(preview, "orphan.bin")->Action == ReconciliationPreviewAction::UnmanagedExtra,
            "current-only files are informational unmanaged extras, never deletes");

        auto changed = Build(Manifest({
            ResourceJson("logical-file", "/src/keep.txt", "file", "different")}), snapshot);
        Require(changed.Status() == ReconciliationPreviewStatus::Ready &&
            FindEntry(changed, "src/keep.txt")->Action == ReconciliationPreviewAction::UpdateCandidate,
            "raw BLAKE3 and size differences produce an update candidate");

        auto empty = Build(Manifest({}), snapshot);
        Require(empty.Status() == ReconciliationPreviewStatus::Ready &&
            !empty.EstablishesDestructiveAuthority() &&
            std::all_of(empty.Entries().begin(), empty.Entries().end(), [](const auto& entry)
            {
                return entry.Action == ReconciliationPreviewAction::UnmanagedExtra;
            }), "explicit empty intent does not authorize removing observed resources");
    }

    void TestConflictsExclusionsAndForgedSnapshots()
    {
        auto snapshot = SyntheticSnapshot({{"same", ResourceKind::File, "file"}});
        auto typeMismatch = Build(Manifest({ResourceJson("id", "/same", "directory")}), snapshot);
        Require(typeMismatch.Status() == ReconciliationPreviewStatus::Blocked &&
            !typeMismatch.SemanticFingerprint(), "file/directory mismatch blocks semantic identity");

        auto caseCollision = SyntheticSnapshot({{"Src", ResourceKind::Directory, {}}});
        auto casePreview = Build(Manifest({ResourceJson("id", "/src", "directory")}), caseCollision);
        Require(casePreview.Status() == ReconciliationPreviewStatus::Blocked &&
            FindEntry(casePreview, "src") != nullptr &&
            FindEntry(casePreview, "src")->Reason == ReconciliationPreviewReason::CaseOnlyPathCollision,
            "case-only destination spelling is an explicit conflict");

        auto excluded = SyntheticSnapshot({}, {{"unknown", PhysicalSnapshotExcludedKind::ReparsePoint,
            PhysicalSnapshotExclusionReason::ReparsePoint}});
        auto excludedChild = Build(Manifest({ResourceJson("id", "/unknown/child.txt", "file", "x")}), excluded);
        Require(excludedChild.Status() == ReconciliationPreviewStatus::Blocked &&
            FindEntry(excludedChild, "unknown/child.txt") != nullptr &&
            FindEntry(excludedChild, "unknown/child.txt")->Action == ReconciliationPreviewAction::Conflict &&
            FindEntry(excludedChild, "unknown/child.txt")->Reason ==
                ReconciliationPreviewReason::AncestorPathConflict &&
            FindEntry(excludedChild, "unknown/child.txt")->RelatedPath == "unknown",
            "descendants of a blocked excluded ancestor remain explicit conflicts");
        auto exactExcluded = Build(Manifest({ResourceJson("id", "/unknown", "file", "x")}), excluded);
        Require(exactExcluded.Status() == ReconciliationPreviewStatus::Blocked,
            "an excluded reparse path cannot be described as an absent destination");

        auto configuredScope = SyntheticSnapshot({}, {{"generated",
            PhysicalSnapshotExcludedKind::Directory,
            PhysicalSnapshotExclusionReason::ConfiguredScope}});
        configuredScope.AppliedLimits.ExplicitScopeExclusions = {"generated"};
        configuredScope.ScanPolicyVersion = std::string(
            Infrastructure::Filesystem::PhysicalSnapshotPolicyVersionFor(
                configuredScope.AppliedLimits));
        auto scopedChild = Build(Manifest({
            ResourceJson("hidden", "/generated/secret.bin", "file", "secret")}),
            configuredScope);
        Require(scopedChild.Status() == ReconciliationPreviewStatus::Blocked &&
            FindEntry(scopedChild, "generated/secret.bin") != nullptr &&
            FindEntry(scopedChild, "generated/secret.bin")->Action ==
                ReconciliationPreviewAction::Conflict,
            "configured excluded roots remain unknown and conflict with desired descendants");

        auto wrongScopePolicy = configuredScope;
        wrongScopePolicy.ScanPolicyVersion = std::string(
            Infrastructure::Filesystem::PhysicalSnapshotPolicyVersion);
        Require(Build(Manifest({}), wrongScopePolicy).Status() ==
                ReconciliationPreviewStatus::Blocked,
            "explicit scope limits require the explicit-scope policy identity");

        auto missingScope = SyntheticSnapshot({});
        missingScope.Status = PhysicalSnapshotStatus::Incomplete;
        missingScope.AppliedLimits.ExplicitScopeExclusions = {"not-present"};
        missingScope.ScanPolicyVersion = std::string(
            Infrastructure::Filesystem::PhysicalSnapshotPolicyVersionFor(
                missingScope.AppliedLimits));
        missingScope.Metrics.ScopeExclusionsNotFound = 1;
        missingScope.Diagnostics.push_back({
            Infrastructure::Filesystem::PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound,
            "not-present"});
        auto missingScopePreview = Build(Manifest({
            ResourceJson("missing", "/not-present/secret.bin", "file", "secret")}),
            missingScope);
        Require(missingScopePreview.Status() == ReconciliationPreviewStatus::Incomplete &&
            !missingScopePreview.SemanticFingerprint(),
            "a missing configured scope cannot turn unknown descendants into creation candidates");

        auto matchedParentWithExclusion = SyntheticSnapshot({{"src", ResourceKind::Directory, {}}},
            {{"src/link", PhysicalSnapshotExcludedKind::ReparsePoint,
                PhysicalSnapshotExclusionReason::ReparsePoint}});
        auto hiddenChild = Build(Manifest({ResourceJson("src-id", "/src", "directory")}),
            matchedParentWithExclusion);
        Require(hiddenChild.Status() == ReconciliationPreviewStatus::Blocked &&
            FindEntry(hiddenChild, "src")->Reason == ReconciliationPreviewReason::ExcludedScopeOverlap,
            "a desired directory colliding with an excluded descendant is not labeled unchanged");

        auto artifact = SyntheticSnapshot({}, {{".bootstrapforge", PhysicalSnapshotExcludedKind::Directory,
            PhysicalSnapshotExclusionReason::InternalMetadata},
            {".bootstrapforge/journals", PhysicalSnapshotExcludedKind::Directory,
                PhysicalSnapshotExclusionReason::RecoveryArtifact}});
        auto protectedResult = Build(Manifest({}), artifact);
        Require(protectedResult.Status() == ReconciliationPreviewStatus::Ready &&
            protectedResult.Exclusions().size() == 2,
            "nested conventional recovery exclusions are retained as unknown scope evidence");

        ReconciliationPreviewLimits noExclusions;
        noExclusions.MaxExcludedEntries = 0;
        Require(Build(Manifest({}), excluded, noExclusions).Status() == ReconciliationPreviewStatus::Blocked,
            "excluded-entry cap rejects evidence before it is retained in preview maps");

        auto differentVolume = SyntheticSnapshot({{"file.txt", ResourceKind::File, "x"}});
        differentVolume.Evidence.front().PhysicalId.replace(
            std::string("bf-win-fileid-v1:").size(), 16, "0000000000000002");
        Require(Build(Manifest({}), differentVolume).Status() == ReconciliationPreviewStatus::Blocked,
            "included physical IDs must match the root volume identity");

        auto invalidRootPath = SyntheticSnapshot({});
        invalidRootPath.Root.CanonicalPath = "\\\\?\\C:\\bad?name";
        Require(Build(Manifest({}), invalidRootPath).Status() == ReconciliationPreviewStatus::Blocked,
            "root canonical paths reject invalid native Windows filename characters");
        auto unicodeRootPath = SyntheticSnapshot({});
        unicodeRootPath.Root.CanonicalPath = std::string("\\\\?\\C:\\workspace-") + "\xc3\xa9";
        Require(Build(Manifest({}), unicodeRootPath).Status() == ReconciliationPreviewStatus::Ready,
            "a handle-canonicalized root may retain native Unicode even though entry paths are conservative ASCII");
        auto reservedRootPath = SyntheticSnapshot({});
        reservedRootPath.Root.CanonicalPath = std::string("\\\\?\\C:\\COM") + "\xc2\xb9";
        Require(Build(Manifest({}), reservedRootPath).Status() == ReconciliationPreviewStatus::Blocked,
            "root components reject superscript Windows device aliases");
        auto tildeRootPath = SyntheticSnapshot({});
        tildeRootPath.Root.CanonicalPath = "\\\\?\\C:\\workspace~1";
        Require(Build(Manifest({}), tildeRootPath).Status() == ReconciliationPreviewStatus::Ready,
            "canonical roots do not inherit the destination-component tilde restriction");

        auto inconsistentCounts = SyntheticSnapshot({{"file.txt", ResourceKind::File, "x"}});
        ++inconsistentCounts.Metrics.EntriesVisited;
        Require(Build(Manifest({}), inconsistentCounts).Status() == ReconciliationPreviewStatus::Blocked,
            "complete snapshots require exact visited-entry accounting");
        inconsistentCounts = SyntheticSnapshot({{"file.txt", ResourceKind::File, "x"}});
        ++inconsistentCounts.Metrics.EntriesExcluded;
        Require(Build(Manifest({}), inconsistentCounts).Status() == ReconciliationPreviewStatus::Blocked,
            "complete snapshots require exact excluded-entry accounting");
        inconsistentCounts = SyntheticSnapshot({{"file.txt", ResourceKind::File, "x"}});
        ++inconsistentCounts.Metrics.ProtectedMetadataEntriesInspected;
        Require(Build(Manifest({}), inconsistentCounts).Status() == ReconciliationPreviewStatus::Blocked,
            "complete snapshots require protected-metadata counts to match scope evidence");
        inconsistentCounts = SyntheticSnapshot({{"file.txt", ResourceKind::File, "x"}});
        ++inconsistentCounts.Metrics.DirectoriesRevalidated;
        Require(Build(Manifest({}), inconsistentCounts).Status() == ReconciliationPreviewStatus::Blocked,
            "complete snapshots require exact directory revalidation counts");

        auto exactAppliedBounds = SyntheticSnapshot({{"a", ResourceKind::Directory, {}},
            {"a/file", ResourceKind::File, "xx"}});
        exactAppliedBounds.AppliedLimits.MaxEntries = 2;
        exactAppliedBounds.AppliedLimits.MaxDepth = 2;
        exactAppliedBounds.AppliedLimits.MaxPathBytes = std::string("a/file").size();
        exactAppliedBounds.AppliedLimits.MaxFileBytes = 2;
        exactAppliedBounds.AppliedLimits.MaxAggregateBytes = 2;
        exactAppliedBounds.AppliedLimits.MaxDiagnostics = 0;
        Require(Build(Manifest({}), exactAppliedBounds).Status() == ReconciliationPreviewStatus::Ready,
            "complete evidence exactly at every recorded lower physical bound remains valid");
        auto rejectsAppliedLimit = [&](auto lower)
        {
            auto contradictory = exactAppliedBounds;
            lower(contradictory.AppliedLimits);
            return Build(Manifest({}), contradictory).Status() == ReconciliationPreviewStatus::Blocked;
        };
        Require(rejectsAppliedLimit([](auto& value) { --value.MaxEntries; }) &&
            rejectsAppliedLimit([](auto& value) { --value.MaxDepth; }) &&
            rejectsAppliedLimit([](auto& value) { --value.MaxPathBytes; }) &&
            rejectsAppliedLimit([](auto& value) { --value.MaxFileBytes; }) &&
            rejectsAppliedLimit([](auto& value) { --value.MaxAggregateBytes; }),
            "complete evidence exceeding any recorded physical bound is rejected");
        auto diagnosticBound = SyntheticSnapshot({}, {{"link", PhysicalSnapshotExcludedKind::ReparsePoint,
            PhysicalSnapshotExclusionReason::ReparsePoint}});
        diagnosticBound.AppliedLimits.MaxDiagnostics = 1;
        Require(Build(Manifest({}), diagnosticBound).Status() == ReconciliationPreviewStatus::Ready,
            "stored scanner diagnostic is accepted at the recorded diagnostic cap");
        diagnosticBound.AppliedLimits.MaxDiagnostics = 0;
        diagnosticBound.Diagnostics.clear();
        diagnosticBound.Metrics.DiagnosticsOmitted = 1;
        Require(Build(Manifest({}), diagnosticBound).Status() == ReconciliationPreviewStatus::Ready,
            "a complete scan may omit its reparse diagnostic at a zero cap while retaining exact omission evidence");
        diagnosticBound.Diagnostics.push_back({
            Infrastructure::Filesystem::PhysicalSnapshotDiagnosticCode::ReparsePointExcluded, "link"});
        diagnosticBound.Metrics.DiagnosticsOmitted = 0;
        Require(Build(Manifest({}), diagnosticBound).Status() == ReconciliationPreviewStatus::Blocked,
            "complete evidence cannot retain more diagnostics than its recorded cap");
        auto pathLimitForExclusion = SyntheticSnapshot({}, {{"a/b", PhysicalSnapshotExcludedKind::File,
            PhysicalSnapshotExclusionReason::RecoveryArtifact}});
        pathLimitForExclusion.AppliedLimits.MaxDepth = 1;
        Require(Build(Manifest({}), pathLimitForExclusion).Status() == ReconciliationPreviewStatus::Blocked,
            "recorded depth cap applies to excluded paths too");

        auto orphanExcluded = SyntheticSnapshot({}, {{"missing/child.dat",
            PhysicalSnapshotExcludedKind::File, PhysicalSnapshotExclusionReason::RecoveryArtifact}});
        Require(Build(Manifest({}), orphanExcluded).Status() == ReconciliationPreviewStatus::Blocked,
            "excluded evidence requires each observed parent or exclusion boundary");
        auto excludedBelowFile = SyntheticSnapshot({{"parent", ResourceKind::File, "x"}},
            {{"parent/child.dat", PhysicalSnapshotExcludedKind::File,
                PhysicalSnapshotExclusionReason::RecoveryArtifact}});
        Require(Build(Manifest({}), excludedBelowFile).Status() == ReconciliationPreviewStatus::Blocked,
            "excluded entries cannot appear beneath observed files");
        auto excludedParentCase = SyntheticSnapshot({{"Src", ResourceKind::Directory, {}}},
            {{"src/.git", PhysicalSnapshotExcludedKind::Directory,
                PhysicalSnapshotExclusionReason::VersionControl}});
        Require(Build(Manifest({}), excludedParentCase).Status() == ReconciliationPreviewStatus::Blocked,
            "excluded evidence must preserve exact observed parent spelling");
        auto excludedExcludedParentCase = SyntheticSnapshot({}, {{".BootStrapForge",
            PhysicalSnapshotExcludedKind::Directory, PhysicalSnapshotExclusionReason::InternalMetadata},
            {".bootstrapforge/journals", PhysicalSnapshotExcludedKind::Directory,
                PhysicalSnapshotExclusionReason::RecoveryArtifact}});
        Require(Build(Manifest({}), excludedExcludedParentCase).Status() == ReconciliationPreviewStatus::Blocked,
            "nested excluded evidence must preserve exact observed excluded-parent spelling");

        auto reparse = SyntheticSnapshot({}, {{"link", PhysicalSnapshotExcludedKind::ReparsePoint,
            PhysicalSnapshotExclusionReason::ReparsePoint}});
        Require(Build(Manifest({}), reparse).Status() == ReconciliationPreviewStatus::Ready,
            "complete reparse evidence and its diagnostic remain a coherent scanner result");
        reparse.Metrics.DiagnosticsOmitted = 1;
        Require(Build(Manifest({}), reparse).Status() == ReconciliationPreviewStatus::Blocked,
            "complete diagnostic omission counts must account exactly for excluded reparses");

        auto malformedDiagnostic = SyntheticSnapshot({}, {{"link", PhysicalSnapshotExcludedKind::ReparsePoint,
            PhysicalSnapshotExclusionReason::ReparsePoint}});
        malformedDiagnostic.Diagnostics.push_back({
            Infrastructure::Filesystem::PhysicalSnapshotDiagnosticCode::ReparsePointExcluded, ""});
        Require(Build(Manifest({}), malformedDiagnostic).Status() == ReconciliationPreviewStatus::Blocked,
            "complete reparse diagnostics require a path matching excluded evidence");

        auto zeroDiagnosticLimit = SyntheticSnapshot({{"file.txt", ResourceKind::File, "x"}});
        zeroDiagnosticLimit.Evidence.front().RawSizeBytes++;
        ReconciliationPreviewLimits noDiagnostics;
        noDiagnostics.MaxDiagnostics = 0;
        auto zeroDiagnosticPreview = Build(Manifest({}), zeroDiagnosticLimit, noDiagnostics);
        Require(zeroDiagnosticPreview.Status() == ReconciliationPreviewStatus::Blocked &&
            zeroDiagnosticPreview.Diagnostics().empty() &&
            zeroDiagnosticPreview.Metrics().DiagnosticsOmitted > 0,
            "failure remains visible through status and omitted-count when diagnostic capacity is zero");

        auto pathDiagnostic = SyntheticSnapshot({{"café.txt", ResourceKind::File, "x"}});
        ReconciliationPreviewLimits rootOnlyText;
        rootOnlyText.MaxRetainedTextBytes = pathDiagnostic.Root.CanonicalPath.size() +
            pathDiagnostic.Root.PhysicalId.size() + pathDiagnostic.Root.Version.size();
        auto boundedDiagnostic = Build(Manifest({}), pathDiagnostic, rootOnlyText);
        Require(boundedDiagnostic.Status() == ReconciliationPreviewStatus::Blocked &&
            boundedDiagnostic.Metrics().RetainedTextBytes <= rootOnlyText.MaxRetainedTextBytes &&
            boundedDiagnostic.Diagnostics().empty() && boundedDiagnostic.Metrics().DiagnosticsOmitted > 0,
            "diagnostic paths cannot exceed retained-text limits when an error path is too large");

        auto parentTypeConflict = SyntheticSnapshot({{"src", ResourceKind::File, "old"}});
        auto descendantConflict = Build(Manifest({
            ResourceJson("src-dir", "/src", "directory"),
            ResourceJson("child", "/src/new.txt", "file", "new")}), parentTypeConflict);
        Require(descendantConflict.Status() == ReconciliationPreviewStatus::Blocked &&
            FindEntry(descendantConflict, "src/new.txt") != nullptr &&
            FindEntry(descendantConflict, "src/new.txt")->Action == ReconciliationPreviewAction::Conflict &&
            FindEntry(descendantConflict, "src/new.txt")->Reason ==
                Infrastructure::Reconciliation::ReconciliationPreviewReason::AncestorPathConflict &&
            FindEntry(descendantConflict, "src/new.txt")->RelatedPath == "src",
            "a desired descendant of a kind-conflicted directory reports the ancestor conflict");

        auto forged = SyntheticSnapshot({{"file.txt", ResourceKind::File, "actual"}});
        forged.Evidence.front().RawBlake3 = HashBytes("forged");
        auto mismatch = Build(Manifest({}), forged);
        Require(mismatch.Status() == ReconciliationPreviewStatus::Blocked &&
            !mismatch.SemanticFingerprint(), "inconsistent public snapshot evidence fails closed");
        forged = SyntheticSnapshot({{"file.txt", ResourceKind::File, "actual"}});
        forged.Evidence.front().RawSizeBytes++;
        auto sizeMismatch = Build(Manifest({}), forged);
        Require(sizeMismatch.Status() == ReconciliationPreviewStatus::Blocked,
            "raw size must match the retained model content and bounded metrics");
        auto targetMismatch = SyntheticSnapshot({{"file.txt", ResourceKind::File, "actual"}});
        const auto& validModel = targetMismatch.Model.Resources().front();
        std::vector<Resource> withUnexpectedTarget;
        withUnexpectedTarget.emplace_back(validModel.Id(), validModel.Name(), validModel.Path(),
            validModel.Kind(), validModel.Content(),
            Domain::Values::SymbolicLinkTarget(std::filesystem::path("unexpected-target")));
        targetMismatch.Model = ArchitectureModel(std::move(withUnexpectedTarget), {});
        Require(Build(Manifest({}), targetMismatch).Status() == ReconciliationPreviewStatus::Blocked,
            "non-link physical resources cannot carry a symbolic-link target");

        auto duplicateIds = SyntheticSnapshot({{"a", ResourceKind::File, "x"},
            {"b", ResourceKind::File, "y"}});
        duplicateIds.Evidence[1].PhysicalId = duplicateIds.Evidence[0].PhysicalId;
        auto duplicate = Build(Manifest({}), duplicateIds);
        Require(duplicate.Status() == ReconciliationPreviewStatus::Blocked,
            "duplicate physical IDs, including conflicts with root, fail closed");
        duplicateIds = SyntheticSnapshot({{"a", ResourceKind::File, "x"}});
        duplicateIds.Evidence.front().PhysicalId = duplicateIds.Root.PhysicalId;
        auto rootDuplicate = Build(Manifest({}), duplicateIds);
        Require(rootDuplicate.Status() == ReconciliationPreviewStatus::Blocked,
            "a target physical ID cannot alias the root identity");

        auto nonAscii = SyntheticSnapshot({{"café.txt", ResourceKind::File, "x"}});
        auto aliasAmbiguous = Build(Manifest({}), nonAscii);
        Require(aliasAmbiguous.Status() == ReconciliationPreviewStatus::Blocked,
            "non-ASCII physical aliases are outside the portable preview path profile");
        auto shortName = SyntheticSnapshot({{"file~1.txt", ResourceKind::File, "x"}});
        Require(Build(Manifest({}), shortName).Status() == ReconciliationPreviewStatus::Blocked,
            "DOS short-name-prone tilde spellings are outside the accepted path profile");

        auto stateMismatch = SyntheticSnapshot({{"node", ResourceKind::File, "x"},
            {"node/child", ResourceKind::File, "y"}});
        auto inconsistentTree = Build(Manifest({}), stateMismatch);
        Require(inconsistentTree.Status() == ReconciliationPreviewStatus::Blocked,
            "physical file ancestors and missing parent observations are rejected");

        auto prefixCaseMismatch = SyntheticSnapshot({{"Src", ResourceKind::Directory, {}},
            {"src/child.txt", ResourceKind::File, "x"}});
        auto prefixCase = Build(Manifest({}), prefixCaseMismatch);
        Require(prefixCase.Status() == ReconciliationPreviewStatus::Blocked,
            "case-inconsistent physical ancestor spelling fails closed");

        auto reservedRoot = SyntheticSnapshot({});
        reservedRoot.Root.CanonicalPath = "\\\\?\\C:\\.git\\workspace";
        Require(Build(Manifest({}), reservedRoot).Status() == ReconciliationPreviewStatus::Blocked,
            "a forged reviewed preview cannot claim a reserved .git subtree as its scan root");
        reservedRoot.Root.CanonicalPath = "\\\\?\\C:\\.bootstrapforge\\journals";
        Require(Build(Manifest({}), reservedRoot).Status() == ReconciliationPreviewStatus::Blocked,
            "a forged reviewed preview cannot claim protected journal metadata as its scan root");

        auto unknownPolicy = SyntheticSnapshot({});
        unknownPolicy.ScanPolicyVersion = "future-unknown-scan-policy";
        Require(Build(Manifest({}), unknownPolicy).Status() == ReconciliationPreviewStatus::Blocked,
            "unknown physical scan policies cannot produce a C2 review identity");
        auto invalidScanLimits = SyntheticSnapshot({});
        invalidScanLimits.AppliedLimits.MaxEntries = 0;
        Require(Build(Manifest({}), invalidScanLimits).Status() == ReconciliationPreviewStatus::Blocked,
            "invalid applied scanner limits cannot produce a C2 review identity");
    }

    void TestStatusesLimitsAndMovedFrom()
    {
        auto readyDesired = Validate(Manifest({}));
        auto snapshot = SyntheticSnapshot({});
        DesiredManifestValidationResult missingDesired(DesiredManifestValidationStatus::Ready,
            std::nullopt, {}, {});
        auto missing = ReconciliationPreviewBuilder{}.Build(missingDesired, snapshot);
        Require(missing.Status() == ReconciliationPreviewStatus::Blocked &&
            !missing.SemanticFingerprint(), "missing validated desired evidence is rejected");
        for (const auto status : {DesiredManifestValidationStatus::Blocked,
                DesiredManifestValidationStatus::Incomplete,
                DesiredManifestValidationStatus::Unsupported})
        {
            DesiredManifestValidationResult notReady(status, std::nullopt, {}, {});
            auto rejected = ReconciliationPreviewBuilder{}.Build(notReady, snapshot);
            Require(rejected.Status() != ReconciliationPreviewStatus::Ready &&
                !rejected.SemanticFingerprint(), "non-ready desired evidence cannot produce a preview identity");
        }
        snapshot.Status = PhysicalSnapshotStatus::Incomplete;
        auto incomplete = ReconciliationPreviewBuilder{}.Build(readyDesired, snapshot);
        Require(incomplete.Status() == ReconciliationPreviewStatus::Incomplete &&
            !incomplete.SemanticFingerprint(), "incomplete snapshots have no semantic fingerprint");
        snapshot.Status = PhysicalSnapshotStatus::UnsupportedPlatform;
        auto unsupported = ReconciliationPreviewBuilder{}.Build(readyDesired, snapshot);
        Require(unsupported.Status() == ReconciliationPreviewStatus::Unsupported &&
            !unsupported.SemanticFingerprint(), "unsupported snapshots remain explicitly unsupported");
        snapshot.Status = PhysicalSnapshotStatus::Blocked;
        auto blocked = ReconciliationPreviewBuilder{}.Build(readyDesired, snapshot);
        Require(blocked.Status() == ReconciliationPreviewStatus::Blocked &&
            !blocked.SemanticFingerprint(), "blocked snapshots cannot produce a usable fingerprint");

        snapshot.Status = PhysicalSnapshotStatus::Complete;
        ReconciliationPreviewLimits oneEntry;
        oneEntry.MaxEntries = 1;
        auto capped = Build(Manifest({ResourceJson("id", "/a/b", "file", "x")}), snapshot, oneEntry);
        Require(capped.Status() == ReconciliationPreviewStatus::Blocked &&
            !capped.SemanticFingerprint(), "implicit parent entries count against output limits");

        const auto emptyManifest = Manifest({});
        auto emptyPreview = Build(emptyManifest, snapshot);
        const std::size_t pathBytes = snapshot.Root.CanonicalPath.size() +
            snapshot.Root.PhysicalId.size() + snapshot.Root.Version.size();
        ReconciliationPreviewLimits exactPathBudget;
        exactPathBudget.MaxTotalPathBytes = pathBytes;
        Require(Build(emptyManifest, snapshot, exactPathBudget).Status() == ReconciliationPreviewStatus::Ready,
            "aggregate path budget accepts the exact encoded input boundary");
        exactPathBudget.MaxTotalPathBytes = pathBytes - 1;
        Require(Build(emptyManifest, snapshot, exactPathBudget).Status() == ReconciliationPreviewStatus::Blocked,
            "aggregate path budget rejects one byte below its exact boundary");

        ReconciliationPreviewLimits exactTextBudget;
        exactTextBudget.MaxRetainedTextBytes = emptyPreview.Metrics().RetainedTextBytes;
        Require(Build(emptyManifest, snapshot, exactTextBudget).Status() == ReconciliationPreviewStatus::Ready,
            "retained text budget accepts the exact output boundary");
        --exactTextBudget.MaxRetainedTextBytes;
        Require(Build(emptyManifest, snapshot, exactTextBudget).Status() == ReconciliationPreviewStatus::Blocked,
            "retained text budget rejects one byte below its exact boundary");

        ReconciliationPreviewLimits exactFingerprintBudget;
        exactFingerprintBudget.MaxFingerprintBytes = emptyPreview.Metrics().FingerprintBytesEncoded;
        Require(Build(emptyManifest, snapshot, exactFingerprintBudget).Status() == ReconciliationPreviewStatus::Ready,
            "canonical fingerprint buffer accepts the exact boundary");
        --exactFingerprintBudget.MaxFingerprintBytes;
        Require(Build(emptyManifest, snapshot, exactFingerprintBudget).Status() == ReconciliationPreviewStatus::Blocked,
            "canonical fingerprint buffer rejects one byte below its exact boundary");

        auto oneObserved = SyntheticSnapshot({{"extra.txt", ResourceKind::File, "x"}});
        auto oneObservedPreview = Build(emptyManifest, oneObserved);
        ReconciliationPreviewLimits exactEntryLimit;
        exactEntryLimit.MaxEntries = oneObservedPreview.Entries().size();
        Require(Build(emptyManifest, oneObserved, exactEntryLimit).Status() == ReconciliationPreviewStatus::Ready,
            "entry limit accepts the exact number of produced entries");
        if (exactEntryLimit.MaxEntries > 0)
        {
            --exactEntryLimit.MaxEntries;
            Require(Build(emptyManifest, oneObserved, exactEntryLimit).Status() == ReconciliationPreviewStatus::Blocked,
                "entry limit rejects one fewer than the produced entries");
        }

        auto oneExclusion = SyntheticSnapshot({}, {{".git", PhysicalSnapshotExcludedKind::Directory,
            PhysicalSnapshotExclusionReason::VersionControl}});
        ReconciliationPreviewLimits exactExcludedLimit;
        exactExcludedLimit.MaxExcludedEntries = 1;
        Require(Build(emptyManifest, oneExclusion, exactExcludedLimit).Status() == ReconciliationPreviewStatus::Ready,
            "excluded evidence limit accepts its exact boundary");
        exactExcludedLimit.MaxExcludedEntries = 0;
        Require(Build(emptyManifest, oneExclusion, exactExcludedLimit).Status() == ReconciliationPreviewStatus::Blocked,
            "excluded evidence limit rejects one below its boundary");

        ReconciliationPreviewLimits noDiagnostics;
        noDiagnostics.MaxDiagnostics = 0;
        noDiagnostics.MaxEntries = 1;
        auto invalidLimits = Build(Manifest({ResourceJson("id", "/a/b", "file", "x")}), snapshot, noDiagnostics);
        Require(invalidLimits.Status() == ReconciliationPreviewStatus::Blocked &&
            invalidLimits.Diagnostics().empty() && invalidLimits.Metrics().DiagnosticsOmitted > 0,
            "preview failure obeys a zero-capacity diagnostic budget");

        auto oversizedPath = SyntheticSnapshot({{"long-name.txt", ResourceKind::File, "x"}});
        ReconciliationPreviewLimits shortPaths;
        shortPaths.MaxPathBytes = 4;
        auto pathLimited = Build(Manifest({}), oversizedPath, shortPaths);
        Require(pathLimited.Status() == ReconciliationPreviewStatus::Blocked,
            "path cap applies before the snapshot path is accepted");
        ReconciliationPreviewLimits exactPathLength;
        exactPathLength.MaxPathBytes = std::string("long-name.txt").size();
        Require(Build(Manifest({}), oversizedPath, exactPathLength).Status() == ReconciliationPreviewStatus::Ready,
            "path length accepts its exact configured byte boundary");
        --exactPathLength.MaxPathBytes;
        Require(Build(Manifest({}), oversizedPath, exactPathLength).Status() == ReconciliationPreviewStatus::Blocked,
            "path length rejects one byte below its exact configured boundary");

        auto movedDesired = Validate(Manifest({}));
        auto movedToResult = std::move(movedDesired);
        auto movedFromResult = ReconciliationPreviewBuilder{}.Build(movedDesired, snapshot);
        Require(movedFromResult.Status() == ReconciliationPreviewStatus::Blocked &&
            !movedFromResult.SemanticFingerprint() &&
            movedToResult.Status() == DesiredManifestValidationStatus::Ready,
            "moved-from validated desired evidence is rejected");

        auto first = Build(Manifest({}), snapshot);
        auto movedPreview = std::move(first);
        Require(movedPreview.Status() == ReconciliationPreviewStatus::Ready &&
            !first.IsValid() && first.Status() == ReconciliationPreviewStatus::Blocked &&
            !first.SemanticFingerprint(), "moved-from preview cannot retain a usable fingerprint");
    }

    void TestFingerprintSemanticsAndOrder()
    {
        auto firstManifest = Manifest({
            ResourceJson("dir-id", "/src", "directory"),
            ResourceJson("file-id", "/src/a.txt", "file", "contents")});
        auto reorderedManifest = Manifest({
            ResourceJson("file-id", "/src/a.txt", "file", "contents"),
            ResourceJson("dir-id", "/src", "directory")}, true);
        auto snapshot = SyntheticSnapshot({{"src", ResourceKind::Directory, {}},
            {"src/a.txt", ResourceKind::File, "contents"}});
        auto first = Build(firstManifest, snapshot);
        std::reverse(snapshot.Evidence.begin(), snapshot.Evidence.end());
        std::vector<Resource> reversedModel(snapshot.Model.Resources().rbegin(), snapshot.Model.Resources().rend());
        snapshot.Model = ArchitectureModel(std::move(reversedModel), {});
        auto reordered = Build(reorderedManifest, snapshot);
        Require(first.Status() == ReconciliationPreviewStatus::Ready &&
            reordered.Status() == ReconciliationPreviewStatus::Ready &&
            first.SemanticFingerprint() == reordered.SemanticFingerprint(),
            "semantic fingerprint ignores JSON formatting/array order and snapshot vector order");
        Require(first.RawManifestHash() != reordered.RawManifestHash(),
            "exact raw manifest provenance remains separately formatting-sensitive");

        auto changedPath = Build(Manifest({ResourceJson("file-id", "/src/other.txt", "file", "contents")}), snapshot);
        Require(changedPath.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity changes with desired path");
        auto changedId = Build(Manifest({ResourceJson("different-id", "/src/a.txt", "file", "contents")}), snapshot);
        Require(changedId.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity retains logical IDs as separate desired evidence");
        auto changedContent = Build(Manifest({ResourceJson("file-id", "/src/a.txt", "file", "different")}), snapshot);
        Require(changedContent.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity changes with exact desired content hash and size");
        auto desiredFile = Build(Manifest({ResourceJson("kind-id", "/new-item", "file", "contents")}),
            SyntheticSnapshot({}));
        auto desiredDirectory = Build(Manifest({ResourceJson("kind-id", "/new-item", "directory")}),
            SyntheticSnapshot({}));
        Require(desiredFile.SemanticFingerprint() != desiredDirectory.SemanticFingerprint(),
            "semantic identity changes when the desired resource kind changes");

        auto changedRoot = snapshot;
        changedRoot.Root.PhysicalId = PhysicalId(90);
        auto rootPreview = Build(firstManifest, changedRoot);
        Require(rootPreview.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity binds the supplied root physical identity");
        auto changedScanLimits = snapshot;
        --changedScanLimits.AppliedLimits.MaxDiagnostics;
        auto scanPolicyPreview = Build(firstManifest, changedScanLimits);
        Require(scanPolicyPreview.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity binds the physical scanner policy and applied limits");
        auto changedPhysicalIdentity = snapshot;
        changedPhysicalIdentity.Evidence.front().PhysicalId = PhysicalId(91);
        auto physicalPreview = Build(firstManifest, changedPhysicalIdentity);
        Require(physicalPreview.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity includes each observed physical identity");
        auto changedObservedBytes = SyntheticSnapshot({{"src", ResourceKind::Directory, {}},
            {"src/a.txt", ResourceKind::File, "different"}});
        auto observedPreview = Build(firstManifest, changedObservedBytes);
        Require(observedPreview.Status() == ReconciliationPreviewStatus::Ready &&
            observedPreview.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity changes with observed raw file bytes");

        auto changedScope = SyntheticSnapshot({{"src", ResourceKind::Directory, {}},
            {"src/a.txt", ResourceKind::File, "contents"}},
            {{".git", PhysicalSnapshotExcludedKind::Directory,
                PhysicalSnapshotExclusionReason::VersionControl}});
        auto scopePreview = Build(firstManifest, changedScope);
        Require(scopePreview.SemanticFingerprint() != first.SemanticFingerprint(),
            "semantic identity includes excluded scope roots and reasons");

        const auto rootIdA = Build(Manifest({ResourceJson("root-a", "/", "directory")}),
            SyntheticSnapshot({}));
        const auto rootIdB = Build(Manifest({ResourceJson("root-b", "/", "directory")}),
            SyntheticSnapshot({}));
        Require(rootIdA.Status() == ReconciliationPreviewStatus::Ready &&
            rootIdB.Status() == ReconciliationPreviewStatus::Ready &&
            rootIdA.SemanticFingerprint() == rootIdB.SemanticFingerprint() &&
            rootIdA.RawManifestHash() != rootIdB.RawManifestHash(),
            "root declaration IDs are omitted from semantic operations while exact raw provenance retains them");
    }

    class TemporaryDirectory final
    {
    public:
        TemporaryDirectory()
        {
            static std::atomic<unsigned long long> sequence{0};
            for (unsigned attempt = 0; attempt < 100; ++attempt)
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("BootstrapForge-ReconciliationPreview-" +
                        std::to_string(sequence.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
                if (error && error != std::errc::file_exists)
                    throw std::runtime_error("could not create isolated preview fixture");
            }
            throw std::runtime_error("could not reserve isolated preview directory");
        }
        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }
        const std::filesystem::path& PathValue() const noexcept { return m_path; }
    private:
        std::filesystem::path m_path;
    };

    std::string ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }

    void TestActualScannerAndNoMutation()
    {
        TemporaryDirectory workspace;
        std::filesystem::create_directories(workspace.PathValue() / "src");
        std::filesystem::create_directories(workspace.PathValue() / ".bootstrapforge" / "journals");
        std::filesystem::create_directories(workspace.PathValue() / "src" / ".BootStrapForge" / "JoUrNaLs");
        const auto source = workspace.PathValue() / "outside.cpp";
        const auto journal = workspace.PathValue() / ".bootstrapforge" / "journals" / "primary.bfjournal";
        const auto nestedArtifact = workspace.PathValue() / "src" / ".BootStrapForge" / "JoUrNaLs" /
            "arbitrary-name.dat";
        const std::string original = "int main() { return 0; }\r\n";
        const std::string privateMarker = "C2 synthetic recovery snapshot bytes";
        const std::string nestedMarker = "nested conventional recovery snapshot bytes";
        {
            std::ofstream output(source, std::ios::binary);
            output.write(original.data(), static_cast<std::streamsize>(original.size()));
            Require(output.good(), "write scanner preview fixture");
        }
        {
            std::ofstream output(journal, std::ios::binary);
            output.write(privateMarker.data(), static_cast<std::streamsize>(privateMarker.size()));
            Require(output.good(), "write protected recovery artifact fixture");
        }
        {
            std::ofstream output(nestedArtifact, std::ios::binary);
            output.write(nestedMarker.data(), static_cast<std::streamsize>(nestedMarker.size()));
            Require(output.good(), "write nested protected recovery artifact fixture");
        }
        const auto before = ReadBytes(source);
        const auto snapshot = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(
            workspace.PathValue());
        if (snapshot.Status == PhysicalSnapshotStatus::Complete)
        {
            auto exactScanLimits = snapshot.AppliedLimits;
            exactScanLimits.MaxEntries = snapshot.Metrics.EntriesVisited;
            exactScanLimits.MaxDiagnostics = snapshot.Diagnostics.size();
            exactScanLimits.MaxPathBytes = 1;
            exactScanLimits.MaxDepth = 1;
            exactScanLimits.MaxFileBytes = 1;
            for (const auto& item : snapshot.Evidence)
            {
                exactScanLimits.MaxPathBytes = std::max(exactScanLimits.MaxPathBytes,
                    item.RelativePath.size());
                exactScanLimits.MaxDepth = std::max(exactScanLimits.MaxDepth,
                    1 + static_cast<std::size_t>(std::count(item.RelativePath.begin(), item.RelativePath.end(), '/')));
                if (item.Kind == ResourceKind::File)
                    exactScanLimits.MaxFileBytes = std::max(exactScanLimits.MaxFileBytes, item.RawSizeBytes);
            }
            for (const auto& item : snapshot.ExcludedEvidence)
            {
                exactScanLimits.MaxPathBytes = std::max(exactScanLimits.MaxPathBytes,
                    item.RelativePath.size());
                exactScanLimits.MaxDepth = std::max(exactScanLimits.MaxDepth,
                    1 + static_cast<std::size_t>(std::count(item.RelativePath.begin(), item.RelativePath.end(), '/')));
            }
            for (const auto& item : snapshot.Diagnostics)
            {
                exactScanLimits.MaxPathBytes = std::max(exactScanLimits.MaxPathBytes,
                    item.RelativePath.size());
                exactScanLimits.MaxDepth = std::max(exactScanLimits.MaxDepth,
                    1 + static_cast<std::size_t>(std::count(item.RelativePath.begin(), item.RelativePath.end(), '/')));
            }
            exactScanLimits.MaxAggregateBytes = snapshot.Metrics.BytesRead;
            const auto exactBoundary = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(
                workspace.PathValue(), exactScanLimits);
            Require(exactBoundary.Status == PhysicalSnapshotStatus::Complete &&
                exactBoundary.AppliedLimits.MaxEntries == exactBoundary.Metrics.EntriesVisited &&
                ReconciliationPreviewBuilder{}.Build(Validate(Manifest({})), exactBoundary).Status() ==
                    ReconciliationPreviewStatus::Ready,
                "real scanner evidence exactly at recorded lower limits remains a valid C2 input");
            auto preview = Build(Manifest({
                ResourceJson("main-id", "/outside.cpp", "file", original),
                ResourceJson("new-id", "/new.cpp", "file", "new")}), snapshot);
            Require(preview.Status() == ReconciliationPreviewStatus::Ready &&
                FindEntry(preview, "outside.cpp") != nullptr &&
                FindEntry(preview, "outside.cpp")->Action == ReconciliationPreviewAction::Unchanged &&
                FindEntry(preview, "new.cpp") != nullptr &&
                FindEntry(preview, "new.cpp")->Action == ReconciliationPreviewAction::CreateCandidate,
                "nested recovery metadata does not block desired paths outside its ancestor scope");
            Require(std::none_of(snapshot.Evidence.begin(), snapshot.Evidence.end(), [](const auto& item)
                { return item.RelativePath == ".bootstrapforge/journals/primary.bfjournal" ||
                    item.RelativePath == "src/.BootStrapForge/JoUrNaLs/arbitrary-name.dat"; }) &&
                std::any_of(preview.Exclusions().begin(), preview.Exclusions().end(), [](const auto& item)
                    { return item.RelativePath == ".bootstrapforge/journals/primary.bfjournal"; }) &&
                std::any_of(preview.Exclusions().begin(), preview.Exclusions().end(), [](const auto& item)
                    { return item.RelativePath == "src/.BootStrapForge/JoUrNaLs/arbitrary-name.dat"; }),
                "root and nested arbitrary-name journal artifacts remain excluded path evidence");
            Require(std::none_of(preview.Entries().begin(), preview.Entries().end(),
                [&](const auto& item)
                {
                    return item.RelativePath.find(privateMarker) != std::string::npos ||
                        item.RelativePath.find(nestedMarker) != std::string::npos;
                }), "preview output does not contain protected snapshot bytes");
        }
        else
        {
#ifdef _WIN32
            throw std::runtime_error("Windows fixed-volume scanner fixture did not complete");
#else
            Require(snapshot.Status == PhysicalSnapshotStatus::UnsupportedPlatform,
                "non-Windows scanner must report unsupported rather than fabricate completeness");
            auto desired = Validate(Manifest({}));
            auto preview = ReconciliationPreviewBuilder{}.Build(desired, snapshot);
            Require(preview.Status() == ReconciliationPreviewStatus::Unsupported &&
                !preview.SemanticFingerprint(), "unsupported platform remains explicit in preview status");
#endif
        }
        Require(ReadBytes(source) == before && ReadBytes(journal) == privateMarker &&
            ReadBytes(nestedArtifact) == nestedMarker,
            "read-only preview leaves visible and protected workspace bytes unchanged");
    }
}

int main()
{
    std::cout << "BootstrapForge read-only reconciliation preview tests\n";
    try
    {
        TestMatchingCandidatesAndEmptyIntent();
        std::cout << "[PASS] Matching, candidates, updates, extras, and empty intent\n";
        TestConflictsExclusionsAndForgedSnapshots();
        std::cout << "[PASS] Conflicts, excluded scope, and forged snapshot rejection\n";
        TestStatusesLimitsAndMovedFrom();
        std::cout << "[PASS] Statuses, bounds, and moved-from evidence\n";
        TestFingerprintSemanticsAndOrder();
        std::cout << "[PASS] Semantic fingerprint invariance and sensitivity\n";
        TestActualScannerAndNoMutation();
        std::cout << "[PASS] Real scanner integration and unchanged workspace\n";
        std::cout << "All reconciliation preview tests passed.\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[FAIL] " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
