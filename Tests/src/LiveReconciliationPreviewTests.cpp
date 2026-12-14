#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/LiveReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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
    using Infrastructure::Filesystem::PhysicalFilesystemScanner;
    using Infrastructure::Filesystem::PhysicalSnapshotStatus;
    using Infrastructure::Reconciliation::LiveReconciliationLimits;
    using Infrastructure::Reconciliation::LiveReconciliationPreviewBuilder;
    using Infrastructure::Reconciliation::LiveReconciliationReason;
    using Infrastructure::Reconciliation::LiveReconciliationStatus;
    using Infrastructure::Reconciliation::ReconciliationPreview;
    using Infrastructure::Reconciliation::ReconciliationPreviewAction;
    using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
    using Infrastructure::Reconciliation::ReconciliationPreviewStatus;
    using Infrastructure::Validation::DesiredManifestValidator;

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    class TemporaryWorkspace final
    {
    public:
        TemporaryWorkspace()
        {
            static std::atomic<unsigned long long> sequence{ 0 };
            const auto base = std::filesystem::temp_directory_path();
            for (int attempt = 0; attempt < 100; ++attempt)
            {
                m_path = base / ("BootstrapForge-LivePreview-" +
                    std::to_string(sequence.fetch_add(1)) + "-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
                if (error && error != std::errc::file_exists)
                    throw std::runtime_error("Could not create isolated live preview fixture: " + error.message());
            }
            throw std::runtime_error("Could not reserve a unique live preview workspace.");
        }
        ~TemporaryWorkspace()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }
        TemporaryWorkspace(const TemporaryWorkspace&) = delete;
        TemporaryWorkspace& operator=(const TemporaryWorkspace&) = delete;
        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }
    private:
        std::filesystem::path m_path;
    };

    std::string Manifest(std::vector<nlohmann::json> resources, bool pretty = false)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = std::move(resources);
        root["relationships"] = nlohmann::json::array();
        return root.dump(pretty ? 2 : -1);
    }

    nlohmann::json File(std::string id, std::string path, std::string bytes)
    {
        return nlohmann::json{
            {"id", std::move(id)}, {"path", std::move(path)},
            {"kind", "file"}, {"content", std::move(bytes)}};
    }

    DesiredManifestValidationResult Validate(std::string_view bytes)
    {
        return DesiredManifestValidator{}.ValidateBytes(bytes);
    }

    void Write(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Require(output.good(), "temporary workspace fixture must be written");
    }

    std::string Read(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
    }

    ReconciliationPreview Review(const std::filesystem::path& root,
        const DesiredManifestValidationResult& desired,
        const LiveReconciliationLimits& limits = {})
    {
        const auto snapshot = PhysicalFilesystemScanner{}.ScanDetailed(root, limits.Physical);
        Require(snapshot.Status == PhysicalSnapshotStatus::Complete,
            "review fixture requires a complete platform-supported scan");
        auto preview = ReconciliationPreviewBuilder{}.Build(desired, snapshot, limits.Preview);
        Require(preview.Status() == ReconciliationPreviewStatus::Ready,
            "review fixture requires a ready C2 preview");
        return preview;
    }

    bool HasPath(const Infrastructure::Reconciliation::LiveReconciliationPreviewResult& result,
        std::string_view path)
    {
        for (const auto& evidence : result.PathEvidence())
            if (evidence.RelativePath == path) return true;
        return false;
    }

    bool HasExclusion(const Infrastructure::Reconciliation::LiveReconciliationPreviewResult& result,
        std::string_view path)
    {
        for (const auto& evidence : result.ExclusionEvidence())
            if (evidence.RelativePath == path) return true;
        return false;
    }

    std::size_t RetainedReportTextBytes(
        const Infrastructure::Reconciliation::LiveReconciliationPreviewResult& result)
    {
        std::size_t bytes = 0;
        for (const auto& diagnostic : result.Diagnostics()) bytes += diagnostic.RelativePath.size();
        for (const auto& evidence : result.PathEvidence())
        {
            bytes += evidence.RelativePath.size();
            for (const auto* summary : { evidence.Reviewed ? &*evidence.Reviewed : nullptr,
                     evidence.Observed ? &*evidence.Observed : nullptr })
            {
                if (!summary) continue;
                bytes += summary->RelativePath.size();
                if (summary->RelatedPath) bytes += summary->RelatedPath->size();
                if (summary->DesiredLogicalId) bytes += summary->DesiredLogicalId->size();
                if (summary->CurrentPhysicalId) bytes += summary->CurrentPhysicalId->size();
            }
        }
        for (const auto& evidence : result.ExclusionEvidence())
        {
            bytes += evidence.RelativePath.size();
            if (evidence.Reviewed) bytes += evidence.Reviewed->RelativePath.size();
            if (evidence.Observed) bytes += evidence.Observed->RelativePath.size();
        }
        return bytes;
    }

    void TestMatchingAndUnresolvedCreate()
    {
        TemporaryWorkspace workspace;
        Write(workspace.Path() / "src" / "existing.txt", "same\r\n");
        auto desired = Validate(Manifest({
            File("existing-id", "/src/existing.txt", "same\r\n"),
            File("new-id", "/src/new.txt", std::string("new\0bytes", 9)) }));
        Require(desired.Status() == DesiredManifestValidationStatus::Ready,
            "desired fixture validates");
        const auto before = Read(workspace.Path() / "src" / "existing.txt");
        auto reviewed = Review(workspace.Path(), desired);
        const auto result = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path());
        Require(result.Status() == LiveReconciliationStatus::Match &&
            result.ScopeComparisonMatches() && result.ExactRawManifestProvenanceMatches(),
            "same workspace and same exact manifest report a bounded match");
        Require(result.Metrics().PathEvidenceReturned == result.PathEvidence().size() &&
            result.Metrics().ExclusionEvidenceReturned == result.ExclusionEvidence().size() &&
            result.Metrics().RetainedTextBytes == RetainedReportTextBytes(result),
            "returned evidence and retained-text metrics exactly match stored summaries");
        Require(result.Metrics().UnresolvedCreateCandidates == 1 &&
            !result.NativeDestinationAvailabilityVerified() && HasPath(result, "src/new.txt"),
            "create candidate remains explicitly unresolved even on a matching complete scan");
        bool candidateMarkedUnresolved = false;
        for (const auto& evidence : result.PathEvidence())
            if (evidence.RelativePath == "src/new.txt" && evidence.Observed &&
                evidence.Observed->Action == ReconciliationPreviewAction::CreateCandidate)
                candidateMarkedUnresolved = !evidence.Observed->NativeDestinationAvailabilityVerified;
        Require(candidateMarkedUnresolved, "per-path create candidate does not claim native absence");
        Require(!std::filesystem::exists(workspace.Path() / "src" / "new.txt") &&
            Read(workspace.Path() / "src" / "existing.txt") == before,
            "live revalidation performs no target writes");

        auto implicitDesired = Validate(Manifest({File("nested", "/new/deep.txt", "value")}));
        TemporaryWorkspace emptyWorkspace;
        auto emptyReview = Review(emptyWorkspace.Path(), implicitDesired);
        const auto implicit = LiveReconciliationPreviewBuilder{}.Revalidate(
            implicitDesired, emptyReview, emptyWorkspace.Path());
        bool implicitSummaryFound = false;
        for (const auto& path : implicit.PathEvidence())
            if (path.Observed && path.Observed->DesiredIsImplicitDirectory)
                implicitSummaryFound = true;
        Require(implicitSummaryFound, "path summaries retain implicit-directory semantics");
    }

    void TestChangedSameSizeAddAndRemove()
    {
        TemporaryWorkspace workspace;
        Write(workspace.Path() / "update.txt", "aaaa");
        Write(workspace.Path() / "remove.txt", "gone");
        auto desired = Validate(Manifest({
            File("update-id", "/update.txt", "bbbb"),
            File("new-id", "/new.txt", "candidate") }));
        auto reviewed = Review(workspace.Path(), desired);
        Write(workspace.Path() / "update.txt", "cccc"); // Same byte length, different raw bytes.
        std::filesystem::remove(workspace.Path() / "remove.txt");
        Write(workspace.Path() / "added.txt", "added");
        const auto result = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path());
        Require(result.Status() == LiveReconciliationStatus::Changed &&
            !result.ScopeComparisonMatches(), "same-size content, additions, and removals change the preview");
        Require(HasPath(result, "update.txt") && HasPath(result, "remove.txt") &&
            HasPath(result, "added.txt"), "bounded path evidence reports changed paths in deterministic order");
        const auto& paths = result.PathEvidence();
        for (std::size_t index = 1; index < paths.size(); ++index)
            Require(paths[index - 1].RelativePath <= paths[index].RelativePath,
                "ASCII fixture paths are in deterministic order");
        Require(Read(workspace.Path() / "update.txt") == "cccc" &&
            Read(workspace.Path() / "added.txt") == "added" &&
            !std::filesystem::exists(workspace.Path() / "remove.txt"),
            "revalidation leaves all observed workspace mutations untouched");

        TemporaryWorkspace caseWorkspace;
        Write(caseWorkspace.Path() / "lower.txt", "case");
        auto emptyDesired = Validate(Manifest({}));
        auto caseReview = Review(caseWorkspace.Path(), emptyDesired);
        std::filesystem::rename(caseWorkspace.Path() / "lower.txt", caseWorkspace.Path() / "temporary.txt");
        std::filesystem::rename(caseWorkspace.Path() / "temporary.txt", caseWorkspace.Path() / "LOWER.txt");
        const auto caseChanged = LiveReconciliationPreviewBuilder{}.Revalidate(
            emptyDesired, caseReview, caseWorkspace.Path());
        bool exactCaseSpellingsPreserved = false;
        for (const auto& path : caseChanged.PathEvidence())
            if (path.Reviewed && path.Observed && path.Reviewed->RelativePath == "lower.txt" &&
                path.Observed->RelativePath == "LOWER.txt") exactCaseSpellingsPreserved = true;
        Require(exactCaseSpellingsPreserved,
            "case-only path changes retain exact spelling independently for each scan");
    }

    void TestRootAndRawManifestProvenance()
    {
        TemporaryWorkspace first;
        TemporaryWorkspace second;
        Write(first.Path() / "same.txt", "same");
        Write(second.Path() / "same.txt", "same");
        const std::string compact = Manifest({File("same-id", "/same.txt", "same")});
        const std::string pretty = Manifest({File("same-id", "/same.txt", "same")}, true);
        auto compactDesired = Validate(compact);
        auto prettyDesired = Validate(pretty);
        auto reviewed = Review(first.Path(), compactDesired);
        const auto formattingOnly = LiveReconciliationPreviewBuilder{}.Revalidate(
            prettyDesired, reviewed, first.Path());
        Require(formattingOnly.Status() == LiveReconciliationStatus::Changed &&
            formattingOnly.ScopeComparisonMatches() &&
            !formattingOnly.ExactRawManifestProvenanceMatches(),
            "format-only raw provenance change is distinct from identical semantic scope");
        const auto otherRoot = LiveReconciliationPreviewBuilder{}.Revalidate(
            compactDesired, reviewed, second.Path());
        Require(otherRoot.Status() == LiveReconciliationStatus::Changed &&
            !otherRoot.ScopeComparisonMatches() && otherRoot.ObservedIdentity() &&
            otherRoot.ReviewedIdentity()->Root.PhysicalId != otherRoot.ObservedIdentity()->Root.PhysicalId,
            "same contents at another physical root do not match the reviewed workspace");
    }

    void TestPolicyAndEvidenceBudgets()
    {
        TemporaryWorkspace workspace;
        Write(workspace.Path() / "file.txt", "value");
        auto desired = Validate(Manifest({File("file-id", "/file.txt", "value"),
            File("new-id", "/new.txt", "new")}));
        auto reviewed = Review(workspace.Path(), desired);
        LiveReconciliationLimits changedPolicy;
        changedPolicy.Physical.MaxDiagnostics = 0;
        changedPolicy.Preview.MaxDiagnostics = 0;
        changedPolicy.MaxDiagnostics = 0;
        const auto policyResult = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), changedPolicy);
        Require(policyResult.Status() == LiveReconciliationStatus::Changed &&
            !policyResult.ScopeComparisonMatches() && policyResult.Diagnostics().empty() &&
            policyResult.Metrics().DiagnosticsOmitted > 0,
            "different bounds are an explicit policy change and zero diagnostics preserve status");
        auto customReviewed = Review(workspace.Path(), desired, changedPolicy);
        const auto inheritedPolicy = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, customReviewed, workspace.Path());
        Require(inheritedPolicy.Status() == LiveReconciliationStatus::Match &&
            inheritedPolicy.ScopeComparisonMatches(),
            "default revalidation reuses the exact bounded policies captured by C2");

        LiveReconciliationLimits noEvidence;
        noEvidence.MaxEvidenceEntries = 0;
        const auto bounded = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), noEvidence);
        Require(bounded.Status() == LiveReconciliationStatus::Match &&
            bounded.Metrics().PathEvidenceOmitted > 0 && bounded.PathEvidence().empty() &&
            bounded.Metrics().PathEvidenceReturned == 0 &&
            bounded.Metrics().UnresolvedCreateCandidates == 1,
            "zero evidence cap preserves the complete comparison and exact omission metric");
        LiveReconciliationLimits exactEvidence;
        exactEvidence.MaxEvidenceEntries = 1;
        const auto exactBound = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), exactEvidence);
        Require(exactBound.Status() == LiveReconciliationStatus::Match &&
            exactBound.Metrics().PathEvidenceReturned == 1 && exactBound.PathEvidence().size() == 1 &&
            exactBound.Metrics().PathEvidenceOmitted == 0,
            "path evidence counters are exact at their configured cap");

        LiveReconciliationLimits invalid;
        invalid.Physical.MaxEntries = 0;
        const auto rejected = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), invalid);
        Require(rejected.Status() == LiveReconciliationStatus::Blocked &&
            rejected.Metrics().PhysicalScan.EntriesVisited == 0,
            "invalid scan bounds fail before filesystem enumeration");
    }

    void TestIncompleteBlockedAndZeroDiagnostics()
    {
        TemporaryWorkspace workspace;
        Write(workspace.Path() / "one.txt", "1");
        Write(workspace.Path() / "two.txt", "2");
        auto desired = Validate(Manifest({}));
        auto reviewed = Review(workspace.Path(), desired);
        LiveReconciliationLimits smallScan;
        smallScan.Physical.MaxEntries = 1;
        smallScan.Physical.MaxDiagnostics = 0;
        smallScan.MaxDiagnostics = 0;
        const auto incomplete = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), smallScan);
        Require(incomplete.Status() == LiveReconciliationStatus::Incomplete &&
            incomplete.Metrics().PhysicalScan.DiagnosticsOmitted > 0 &&
            incomplete.Metrics().DiagnosticsOmitted > 0 && incomplete.Diagnostics().empty(),
            "incomplete bounded scan remains incomplete when both diagnostic lists are capped at zero");

        LiveReconciliationLimits blockedPreview;
        blockedPreview.Preview.MaxEntries = 1;
        const auto blockedRebuild = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), blockedPreview);
        Require(blockedRebuild.Status() == LiveReconciliationStatus::Blocked &&
            !blockedRebuild.ScopeComparisonMatches() && !blockedRebuild.ExactRawManifestProvenanceMatches() &&
            !blockedRebuild.ObservedIdentity() && blockedRebuild.PathEvidence().empty() &&
            std::any_of(blockedRebuild.Diagnostics().begin(), blockedRebuild.Diagnostics().end(), [](const auto& diagnostic)
                { return diagnostic.PreviewCode ==
                    Infrastructure::Reconciliation::ReconciliationPreviewDiagnosticCode::EntryLimitExceeded; }),
            "blocked rebuilt previews retain the bounded C2 reason but no comparison identity/evidence");

        std::filesystem::create_directories(workspace.Path() / ".git");
        const auto blocked = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path() / ".git");
        Require(blocked.Status() == LiveReconciliationStatus::Blocked,
            "reserved internal roots fail closed at the live scanner boundary");
    }

    void TestExcludedAndReparseChanges()
    {
        TemporaryWorkspace workspace;
        auto desired = Validate(Manifest({}));
        auto reviewed = Review(workspace.Path(), desired);
        const std::string marker = "do-not-include-protected-journal-bytes";
        Write(workspace.Path() / ".bootstrapforge" / "journals" / "primary.bfjournal", marker);
        const auto changed = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path());
        Require(changed.Status() == LiveReconciliationStatus::Changed &&
            !HasPath(changed, marker) && HasExclusion(changed, ".bootstrapforge") &&
            changed.Metrics().ExclusionEvidenceReturned == changed.ExclusionEvidence().size() &&
            changed.Metrics().RetainedTextBytes == RetainedReportTextBytes(changed),
            "new protected exclusions report typed scope changes without exposing journal bytes");
        LiveReconciliationLimits noExclusionOutput;
        noExclusionOutput.MaxEvidenceEntries = 0;
        const auto omittedExclusions = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path(), noExclusionOutput);
        Require(omittedExclusions.Status() == LiveReconciliationStatus::Changed &&
            omittedExclusions.Metrics().ExclusionEvidenceReturned == 0 &&
            omittedExclusions.ExclusionEvidence().empty() &&
            omittedExclusions.Metrics().ExclusionEvidenceOmitted > 0,
            "zero shared evidence cap reports exact omitted exclusion deltas without changing status");

        TemporaryWorkspace target;
        Write(target.Path() / "sentinel.txt", "external target");
        bool linkCreated = false;
        try
        {
            std::filesystem::create_directory_symlink(target.Path(), workspace.Path() / "reparse-link");
            linkCreated = true;
        }
        catch (const std::filesystem::filesystem_error& error)
        {
            std::cout << "[SKIP] directory reparse regression: " << error.code().message() << '\n';
        }
        if (linkCreated)
        {
            const auto withReparse = LiveReconciliationPreviewBuilder{}.Revalidate(
                desired, reviewed, workspace.Path());
            Require(withReparse.Status() == LiveReconciliationStatus::Changed &&
                !HasPath(withReparse, "sentinel.txt") && HasExclusion(withReparse, "reparse-link"),
                "new reparse exclusion changes scope without traversing or exposing its target");
            Require(Read(target.Path() / "sentinel.txt") == "external target",
                "reparse handling leaves the external target unchanged");
        }
    }

    void TestMovedFromAndUnsupported()
    {
        TemporaryWorkspace workspace;
        Write(workspace.Path() / "file.txt", "same");
        auto desired = Validate(Manifest({File("file-id", "/file.txt", "same")}));
#ifndef _WIN32
        auto validDesired = Validate(Manifest({}));
        Infrastructure::Filesystem::PhysicalFilesystemSnapshot synthetic;
        synthetic.Status = PhysicalSnapshotStatus::Complete;
        synthetic.Root.Version = "bf-win-root-v1";
        synthetic.Root.CanonicalPath = "\\\\?\\C:\\C3-unsupported-fixture";
        synthetic.Root.PhysicalId =
            "bf-win-fileid-v1:0000000000000001:00000000000000000000000000000001";
        synthetic.Metrics.DirectoriesRevalidated = 2;
        auto validReview = ReconciliationPreviewBuilder{}.Build(validDesired, synthetic);
        Require(validReview.Status() == ReconciliationPreviewStatus::Ready,
            "synthetic structural review prepares the non-Windows unsupported test");
        const auto unsupported = LiveReconciliationPreviewBuilder{}.Revalidate(
            validDesired, validReview, workspace.Path());
        Require(unsupported.Status() == LiveReconciliationStatus::Unsupported,
            "platform without the verified scanner is explicitly unsupported");
#else
        auto reviewed = Review(workspace.Path(), desired);
        ReconciliationPreview movedReview(std::move(reviewed));
        auto movedResult = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, reviewed, workspace.Path());
        Require(movedResult.Status() == LiveReconciliationStatus::Blocked,
            "moved-from review cannot be used as reviewed evidence");

        DesiredManifestValidationResult movedDesired(std::move(desired));
        Require(movedDesired.Status() == DesiredManifestValidationStatus::Ready,
            "moved-to desired evidence remains ready");
        const auto desiredResult = LiveReconciliationPreviewBuilder{}.Revalidate(
            desired, movedReview, workspace.Path());
        Require(desiredResult.Status() == LiveReconciliationStatus::Blocked,
            "moved-from validated desired state is rejected");

        DesiredManifestValidationResult missingDesired(DesiredManifestValidationStatus::Ready,
            std::nullopt, {}, {});
        const auto invalidDesired = LiveReconciliationPreviewBuilder{}.Revalidate(
            missingDesired, movedReview, workspace.Path());
        Require(invalidDesired.Status() == LiveReconciliationStatus::Blocked,
            "ready status without validated desired evidence is not accepted");

        auto moveDesired = Validate(Manifest({}));
        auto moveReview = Review(workspace.Path(), moveDesired);
        auto moveSource = LiveReconciliationPreviewBuilder{}.Revalidate(
            moveDesired, moveReview, workspace.Path());
        Require(moveSource.Status() == LiveReconciliationStatus::Match &&
            moveSource.ScopeComparisonMatches() && moveSource.ObservedIdentity(),
            "matching result is prepared for move checks");
        auto moveConstructed(std::move(moveSource));
        Require(moveConstructed.Status() == LiveReconciliationStatus::Match &&
            moveConstructed.ScopeComparisonMatches() &&
            moveSource.Status() == LiveReconciliationStatus::Blocked &&
            !moveSource.ScopeComparisonMatches() && !moveSource.ExactRawManifestProvenanceMatches() &&
            !moveSource.ReviewedIdentity() && !moveSource.ObservedIdentity() &&
            moveSource.PathEvidence().empty() && moveSource.ExclusionEvidence().empty(),
            "move construction transfers match evidence and invalidates the source");
        moveSource = LiveReconciliationPreviewBuilder{}.Revalidate(
            moveDesired, moveReview, workspace.Path());
        auto moveTarget = LiveReconciliationPreviewBuilder{}.Revalidate(
            moveDesired, moveReview, workspace.Path());
        moveTarget = std::move(moveSource);
        Require(moveTarget.Status() == LiveReconciliationStatus::Match &&
            moveTarget.ScopeComparisonMatches() && moveTarget.ObservedIdentity() &&
            moveSource.Status() == LiveReconciliationStatus::Blocked &&
            !moveSource.ScopeComparisonMatches() && !moveSource.ExactRawManifestProvenanceMatches() &&
            !moveSource.ReviewedIdentity() && !moveSource.ObservedIdentity() &&
            moveSource.PathEvidence().empty() && moveSource.ExclusionEvidence().empty(),
            "move assignment transfers evidence and invalidates its source");
        moveTarget = std::move(moveTarget);
        Require(moveTarget.Status() == LiveReconciliationStatus::Match &&
            moveTarget.ScopeComparisonMatches(), "self move assignment preserves the result");
#endif
    }
}

int main()
{
    std::cout << "BootstrapForge read-only live reconciliation preview tests\n";
    try
    {
#ifdef _WIN32
        TestMatchingAndUnresolvedCreate();
        std::cout << "[PASS] Matching review and unresolved destination candidates\n";
        TestChangedSameSizeAddAndRemove();
        std::cout << "[PASS] Same-size changes, additions, and removals\n";
        TestRootAndRawManifestProvenance();
        std::cout << "[PASS] Root identity and exact raw provenance\n";
        TestPolicyAndEvidenceBudgets();
        std::cout << "[PASS] Policy changes, bounds, and omission accounting\n";
        TestIncompleteBlockedAndZeroDiagnostics();
        std::cout << "[PASS] Incomplete, blocked, and zero-diagnostic outcomes\n";
        TestExcludedAndReparseChanges();
        std::cout << "[PASS] Protected and reparse scope changes\n";
        TestMovedFromAndUnsupported();
        std::cout << "[PASS] Moved-from evidence and unsupported platforms\n";
#else
        TestMovedFromAndUnsupported();
        std::cout << "[PASS] Unsupported physical scanner status\n";
        std::cout << "[SKIP] Windows live scanner fixtures (verified scanner is unsupported on this platform)\n";
#endif
        return EXIT_SUCCESS;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[FAIL] " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
