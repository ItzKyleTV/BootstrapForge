#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <stdexcept>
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
    using Infrastructure::Generation::RecoveryJournalBackedExecutionResult;
    using Infrastructure::Generation::RecoveryJournalExecutionStepStatus;
    using Infrastructure::Generation::RecoveryJournalInspectionStatus;
    using Infrastructure::Generation::RecoveryJournalRollbackStatus;
    using Infrastructure::Generation::RecoveryJournalStore;

    class TemporaryDirectory final
    {
    public:
        TemporaryDirectory()
        {
            static std::atomic<unsigned long long> next{0};
            for (;;)
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("BootstrapForge-RecoveryJournalExecutionTests-" +
                        std::to_string(next.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error))
                {
                    return;
                }
                if (!error || error == std::errc::file_exists)
                {
                    continue;
                }
                Tests::Require(false, "execution temporary directory should be created atomically");
            }
        }

        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }

        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }

    private:
        std::filesystem::path m_path;
    };

    constexpr std::string_view OriginalCrlf = "\xef\xbb\xbfold\r\n";
    constexpr std::string_view ProposedCrlf = "\xef\xbb\xbfnew\r\n";

    void WriteAll(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "fixture should write exact raw bytes");
    }

    std::string ReadAll(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }

    Application::Generation::GenerationPlan MakePlan(
        const std::vector<std::string>& paths,
        std::string search = "old",
        std::string replacement = "new")
    {
        Application::Generation::GenerationPlan plan;
        for (const auto& path : paths)
        {
            Application::Generation::GenerationPlanEntry entry;
            entry.Kind = Application::Generation::GenerationEntryKind::EditFile;
            entry.RelativePath = path;
            entry.Edits.push_back({
                Application::Generation::GenerationEditKind::Replace,
                search, replacement, {}});
            plan.AddEntry(std::move(entry));
        }
        return plan;
    }

    std::filesystem::path JournalDirectory(const TemporaryDirectory& workspace)
    {
        return workspace.Path() / ".bootstrapforge" / "journals";
    }

    void PrepareSources(
        const TemporaryDirectory& workspace,
        const std::vector<std::string>& paths,
        std::string_view bytes = OriginalCrlf)
    {
        for (const auto& path : paths)
        {
            WriteAll(workspace.Path() / path, bytes);
        }
        std::filesystem::create_directories(JournalDirectory(workspace));
    }

    RecoveryJournalBackedExecutionResult Execute(
        RecoveryJournalStore& store,
        const TemporaryDirectory& workspace,
        const Application::Generation::GenerationPlan& plan,
        const RecoveryJournalStore::PublicationAuthorizationHandler& publication =
            [](const auto&) { return true; },
        const RecoveryJournalStore::EditBatchAuthorizationHandler& batch =
            [](const auto&, const auto&) { return true; },
        const RecoveryJournalStore::EditAuthorizationHandler& edit =
            [](const auto&, const auto&, const auto&)
            { return Infrastructure::Generation::CollisionDecision::Replace; },
        RecoveryJournalStore::JournalReadyHandler ready = {},
        RecoveryJournalStore::PinnedEditEvidenceGate gate = {})
    {
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        return store.ExecuteEditBatchWithJournal(plan, preview, workspace.Path(),
            JournalDirectory(workspace), "execute.bfjournal", 16u * 1024u * 1024u,
            publication, batch, edit, {}, std::move(ready), std::move(gate));
    }

#ifdef _WIN32
    void TestPinnedEditEvidenceGate()
    {
        TemporaryDirectory workspace;
        PrepareSources(workspace, {"A.hpp", "B.hpp"});
        const auto plan = MakePlan({"A.hpp", "B.hpp"});
        RecoveryJournalStore store;
        const auto digest = [](std::string_view bytes)
        {
            return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
        };
        std::string workspaceDigest;
        std::string journalDigest;
        unsigned int gateCalls = 0;
        unsigned int approvals = 0;
        const auto publication = [&](const auto&) { ++approvals; return true; };
        const auto batch = [&](const auto&, const auto&) { ++approvals; return true; };
        const auto edit = [&](const auto&, const auto&, const auto&)
        {
            ++approvals;
            return Infrastructure::Generation::CollisionDecision::Replace;
        };
        const auto observe = [&](const auto& evidence)
        {
            ++gateCalls;
            Tests::Require(approvals == 0 && evidence.OrderedTargets.size() == 2 &&
                evidence.JournalFileName == "execute.bfjournal" &&
                evidence.WorkspaceIdentityBlake3.size() == 64 &&
                evidence.JournalDirectoryIdentityBlake3.size() == 64 &&
                evidence.WorkspaceIdentityBlake3 != evidence.JournalDirectoryIdentityBlake3,
                "gate should see exact native evidence before ordinary approvals");
            const auto& first = evidence.OrderedTargets[0];
            const auto& second = evidence.OrderedTargets[1];
            Tests::Require(first.RelativePath.generic_string() == "A.hpp" &&
                second.RelativePath.generic_string() == "B.hpp" &&
                first.OriginalContent == OriginalCrlf &&
                first.ProposedContent == ProposedCrlf &&
                first.OriginalBlake3 == digest(OriginalCrlf) &&
                first.ProposedBlake3 == digest(ProposedCrlf),
                "gate snapshots must bind exact ordered before and after bytes");
            if (workspaceDigest.empty())
            {
                workspaceDigest = evidence.WorkspaceIdentityBlake3;
                journalDigest = evidence.JournalDirectoryIdentityBlake3;
            }
            else
            {
                Tests::Require(workspaceDigest == evidence.WorkspaceIdentityBlake3 &&
                    journalDigest == evidence.JournalDirectoryIdentityBlake3,
                    "unchanged pinned directories must reproduce identities");
            }
        };
        const auto denied = Execute(store, workspace, plan, publication, batch, edit, {},
            [&](const auto& evidence) { observe(evidence); return false; });
        Tests::Require(denied.Stopped && !denied.WorkspaceChanged &&
            !denied.JournalPublished && approvals == 0 &&
            denied.DiagnosticCode == "PINNED_EDIT_EVIDENCE_DENIED" &&
            !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal") &&
            ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf,
            "gate denial must leave workspace and journal untouched");

        const auto throwing = Execute(store, workspace, plan, publication, batch, edit, {},
            [&](const auto& evidence) -> bool
            {
                observe(evidence);
                throw std::runtime_error("fixture refusal");
            });
        Tests::Require(throwing.Stopped && !throwing.WorkspaceChanged &&
            !throwing.JournalPublished && approvals == 0 &&
            throwing.DiagnosticCode == "PINNED_EDIT_EVIDENCE_CALLBACK_FAILED",
            "throwing gate must fail closed");

        const auto noOp = Execute(store, workspace, MakePlan({"A.hpp"}, "old", "old"),
            publication, batch, edit, {},
            [&](const auto&) { ++gateCalls; return true; });
        Tests::Require(noOp.Stopped && !noOp.Completed && !noOp.JournalPublished &&
            noOp.DiagnosticCode == "PINNED_EDIT_CHANGED_ONLY" && gateCalls == 2 &&
            approvals == 0, "gated no-op must not bypass authorization");

        const auto ordinaryDenial = Execute(store, workspace, plan, publication,
            [&](const auto&, const auto&) { ++approvals; return false; }, edit, {},
            [&](const auto& evidence) { observe(evidence); return true; });
        Tests::Require(ordinaryDenial.Stopped && !ordinaryDenial.JournalPublished &&
            !ordinaryDenial.WorkspaceChanged && approvals == 1,
            "gate acceptance must not replace ordinary batch approval");
        approvals = 0;
        const auto success = Execute(store, workspace, plan, publication, batch, edit, {},
            [&](const auto& evidence) { observe(evidence); return true; });
        if (!success.Completed)
            std::cerr << "Pinned evidence execution failed: " << success.DiagnosticCode
                << ": " << success.Detail << '\n';
        Tests::Require(success.Completed && success.JournalPublished && success.JournalVerified &&
            success.WorkspaceChanged && gateCalls == 4 && approvals == 4 &&
            digest(success.WorkspaceIdentity) == workspaceDigest &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedCrlf &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedCrlf,
            "accepted pinned evidence and ordinary approvals must complete exact journaled edits");
        const auto inspected = store.Inspect(workspace.Path(), JournalDirectory(workspace),
            "execute.bfjournal");
        Tests::Require(inspected.IsComplete() && inspected.Entries.size() == 2 &&
            inspected.Entries[0].State == Infrastructure::Generation::RecoveryJournalEntryState::Proposed &&
            inspected.Entries[1].State == Infrastructure::Generation::RecoveryJournalEntryState::Proposed,
            "native inspection must verify the retained journal and proposed target states");
    }

    void TestSuccessPublishesExactJournalBeforeAnyTargetMutation()
    {
        TemporaryDirectory workspace;
        PrepareSources(workspace, {"A.hpp", "B.hpp"});
        WriteAll(workspace.Path() / "B.hpp", "old\n");
        const auto plan = MakePlan({"A.hpp", "B.hpp"});
        RecoveryJournalStore store;
        bool checkpointSawJournal = false;
        bool checkpointSawOriginalTargets = false;
        bool targetWriteWasDenied = false;
        bool journalWriteWasDenied = false;
        const auto report = Execute(store, workspace, plan,
            [](const auto&) { return true; },
            [](const auto&, const auto&) { return true; },
            [](const auto&, const auto&, const auto&)
            { return Infrastructure::Generation::CollisionDecision::Replace; },
            [&](const auto& publication)
            {
                checkpointSawJournal = publication.Published &&
                    std::filesystem::is_regular_file(publication.JournalPath);
                checkpointSawOriginalTargets =
                    ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                    ReadAll(workspace.Path() / "B.hpp") == "old\n";
                const auto persisted = store.Read(workspace.Path(), JournalDirectory(workspace),
                    "execute.bfjournal");
                Tests::Require(persisted.Succeeded() &&
                    persisted.Record->IntegrityBlake3() == publication.JournalFingerprint &&
                    persisted.Record->Entries().size() == 2 &&
                    persisted.Record->Entries()[0].OriginalBytes() == OriginalCrlf &&
                    persisted.Record->Entries()[0].ProposedBytes() == ProposedCrlf &&
                    persisted.Record->Entries()[1].OriginalBytes() == "old\n" &&
                    persisted.Record->Entries()[1].ProposedBytes() == "new\n",
                    "journal-ready checkpoint should read the exact ordered snapshots");
                HANDLE targetWriter = CreateFileW((workspace.Path() / "A.hpp").c_str(),
                    GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                targetWriteWasDenied = targetWriter == INVALID_HANDLE_VALUE;
                if (targetWriter != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(targetWriter);
                }
                HANDLE journalWriter = CreateFileW(publication.JournalPath.c_str(),
                    GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                journalWriteWasDenied = journalWriter == INVALID_HANDLE_VALUE;
                if (journalWriter != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(journalWriter);
                }
            });
        Tests::Require(report.Completed && report.JournalPublished && report.JournalVerified &&
            report.WorkspaceChanged && report.JournalFingerprint.size() == 64,
            "journal-backed two-file execution should complete with a verified journal: " +
                report.DiagnosticCode + " " + report.Detail);
        Tests::Require(checkpointSawJournal && checkpointSawOriginalTargets &&
            targetWriteWasDenied && journalWriteWasDenied,
            "verified journal must exist while targets remain original and both are pinned before writes");
        Tests::Require(report.Steps.size() == 2 &&
            report.Steps[0].Status == RecoveryJournalExecutionStepStatus::Completed &&
            report.Steps[1].Status == RecoveryJournalExecutionStepStatus::Completed &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedCrlf &&
            ReadAll(workspace.Path() / "B.hpp") == "new\n",
            "successful execution should preserve BOM and each source's line endings");
        const auto persisted = store.Read(workspace.Path(), JournalDirectory(workspace),
            "execute.bfjournal");
        Tests::Require(persisted.Succeeded() &&
            persisted.Record->IntegrityBlake3() == report.JournalFingerprint &&
            persisted.Record->Entries()[0].ProposedBytes() == ReadAll(workspace.Path() / "A.hpp") &&
            persisted.Record->Entries()[1].ProposedBytes() == ReadAll(workspace.Path() / "B.hpp"),
            "retained journal must exactly describe bytes applied to both targets");
    }

    void TestDenialsCollisionAndLimitsNeverWriteTargets()
    {
        RecoveryJournalStore store;
        {
            TemporaryDirectory workspace;
            PrepareSources(workspace, {"A.hpp", "B.hpp"});
            const auto report = Execute(store, workspace, MakePlan({"A.hpp", "B.hpp"}),
                [](const auto&) { return false; });
            Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
                ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf &&
                !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal"),
                "publication denial must not write the journal or targets");
        }
        {
            TemporaryDirectory workspace;
            PrepareSources(workspace, {"A.hpp", "B.hpp"});
            const auto journal = JournalDirectory(workspace) / "execute.bfjournal";
            WriteAll(journal, "existing collision");
            const auto report = Execute(store, workspace, MakePlan({"A.hpp", "B.hpp"}));
            Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
                ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf &&
                ReadAll(journal) == "existing collision",
                "journal collision must preserve the existing record and targets");
        }
        {
            TemporaryDirectory workspace;
            PrepareSources(workspace, {"A.hpp", "B.hpp"});
            auto plan = MakePlan({"A.hpp", "B.hpp"});
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            Infrastructure::Generation::RecoveryJournalInspectionLimits limits;
            limits.MaxFileBytes = 2;
            const auto report = store.ExecuteEditBatchWithJournal(plan, preview,
                workspace.Path(), JournalDirectory(workspace), "execute.bfjournal",
                16u * 1024u * 1024u, [](const auto&) { return true; },
                [](const auto&, const auto&) { return true; },
                [](const auto&, const auto&, const auto&)
                { return Infrastructure::Generation::CollisionDecision::Replace; }, limits);
            Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
                ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf,
                "byte limits must block before journal publication or target writes");
        }
        {
            TemporaryDirectory workspace;
            PrepareSources(workspace, {"A.hpp"});
            std::filesystem::remove_all(JournalDirectory(workspace));
            const auto report = Execute(store, workspace, MakePlan({"A.hpp"}));
            Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
                ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf,
                "unavailable journal destination must fail before target writes");
        }
    }

    void TestBatchAndSecondFileApprovalDenialPrecedePublication()
    {
        RecoveryJournalStore store;
        {
            TemporaryDirectory workspace;
            PrepareSources(workspace, {"A.hpp", "B.hpp"});
            const auto report = Execute(store, workspace, MakePlan({"A.hpp", "B.hpp"}),
                [](const auto&) { return true; },
                [](const auto&, const auto&) { return false; });
            Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
                !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal") &&
                ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf,
                "batch denial must precede publication and all target writes");
        }
        {
            TemporaryDirectory workspace;
            PrepareSources(workspace, {"A.hpp", "B.hpp"});
            auto approvals = 0;
            const auto report = Execute(store, workspace, MakePlan({"A.hpp", "B.hpp"}),
                [](const auto&) { return true; },
                [](const auto&, const auto&) { return true; },
                [&](const auto&, const auto&, const auto&)
                {
                    return ++approvals == 1
                        ? Infrastructure::Generation::CollisionDecision::Replace
                        : Infrastructure::Generation::CollisionDecision::Stop;
                });
            Tests::Require(approvals == 2 && !report.JournalPublished &&
                !report.WorkspaceChanged &&
                !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal") &&
                ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf,
                "declining the second file approval must precede publication and all writes");
        }
    }

    void TestStalePreviewStopsBeforeAnyApprovalOrPublication()
    {
        TemporaryDirectory workspace;
        PrepareSources(workspace, {"A.hpp", "B.hpp"});
        const auto plan = MakePlan({"A.hpp", "B.hpp"});
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        WriteAll(workspace.Path() / "B.hpp", "changed after preview\n");

        RecoveryJournalStore store;
        int approvalCalls = 0;
        const auto report = store.ExecuteEditBatchWithJournal(plan, preview,
            workspace.Path(), JournalDirectory(workspace), "execute.bfjournal",
            16u * 1024u * 1024u,
            [&](const auto&) { ++approvalCalls; return true; },
            [&](const auto&, const auto&) { ++approvalCalls; return true; },
            [&](const auto&, const auto&, const auto&)
            {
                ++approvalCalls;
                return Infrastructure::Generation::CollisionDecision::Replace;
            });
        Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
            approvalCalls == 0 &&
            ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
            ReadAll(workspace.Path() / "B.hpp") == "changed after preview\n" &&
            !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal"),
            "a stale reviewed source must stop before authorization, journal publication, or API writes");
    }

    void TestPartialFailureRetainsJournalAndExplicitRollbackRestores()
    {
        TemporaryDirectory workspace;
        PrepareSources(workspace, {"A.hpp", "B.hpp"});
        const auto plan = MakePlan({"A.hpp", "B.hpp"});
        RecoveryJournalStore store;
        HANDLE reader = INVALID_HANDLE_VALUE;
        const auto report = Execute(store, workspace, plan,
            [](const auto&) { return true; },
            [](const auto&, const auto&) { return true; },
            [](const auto&, const auto&, const auto&)
            { return Infrastructure::Generation::CollisionDecision::Replace; },
            [&](const auto& publication)
            {
                reader = CreateFileW((workspace.Path() / "B.hpp").c_str(),
                    GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
                Tests::Require(reader != INVALID_HANDLE_VALUE,
                    "journal-ready checkpoint should be able to hold a read-only target handle");
                Tests::Require(publication.Published &&
                    ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
                    ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf,
                    "journal should be published before the deliberately blocked replacement");
            });
        if (reader != INVALID_HANDLE_VALUE)
        {
            CloseHandle(reader);
        }
        Tests::Require(report.JournalPublished && !report.Completed && report.Partial &&
            report.WorkspaceChanged && !report.JournalResidualArtifactPossible &&
            report.Steps[0].Status == RecoveryJournalExecutionStepStatus::Completed &&
            report.Steps[1].Status == RecoveryJournalExecutionStepStatus::Failed &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedCrlf &&
            ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf,
            "later sharing failure should leave a retained journal and truthful partial file outcomes");
        const auto inspection = store.Inspect(workspace.Path(), JournalDirectory(workspace),
            "execute.bfjournal");
        Tests::Require(inspection.Status == RecoveryJournalInspectionStatus::Complete &&
            inspection.Entries[0].State == Infrastructure::Generation::RecoveryJournalEntryState::Proposed &&
            inspection.Entries[1].State == Infrastructure::Generation::RecoveryJournalEntryState::Original,
            "Inspect should classify a successful partial batch from its retained journal");
        const auto rollback = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "execute.bfjournal", [](const auto& request)
            { return request.Candidates.size() == 1; },
            [](const auto& request)
            { return request.Candidate.RelativePath == "A.hpp"; });
        Tests::Require(rollback.Status == RecoveryJournalRollbackStatus::Completed &&
            rollback.Entries[0].Status ==
                Infrastructure::Generation::RecoveryJournalRollbackEntryStatus::Restored &&
            rollback.Entries[1].Status ==
                Infrastructure::Generation::RecoveryJournalRollbackEntryStatus::NoOp &&
            ReadAll(workspace.Path() / "A.hpp") == OriginalCrlf &&
            ReadAll(workspace.Path() / "B.hpp") == OriginalCrlf &&
            std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal"),
            "explicit rollback should restore partial edits and preserve the journal");
    }

    void TestNoOpAndUnsafePath()
    {
        RecoveryJournalStore store;
        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "same.hpp", "old\n");
            std::filesystem::create_directories(JournalDirectory(workspace));
            const auto report = Execute(store, workspace,
                MakePlan({"same.hpp"}, "old", "old"));
            Tests::Require(report.Completed && !report.JournalPublished &&
                report.Steps.size() == 1 &&
                report.Steps[0].Status == RecoveryJournalExecutionStepStatus::NoOp &&
                ReadAll(workspace.Path() / "same.hpp") == "old\n" &&
                !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal"),
                "identical snapshots should complete as a no-write no-journal operation");
            const auto plan = MakePlan({"same.hpp"}, "old", "old");
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            WriteAll(workspace.Path() / "same.hpp", "external\n");
            const auto stale = store.ExecuteEditBatchWithJournal(plan, preview,
                workspace.Path(), JournalDirectory(workspace), "execute.bfjournal",
                16u * 1024u * 1024u, {}, {}, {});
            Tests::Require(!stale.Completed && stale.Stopped && !stale.JournalPublished &&
                ReadAll(workspace.Path() / "same.hpp") == "external\n" &&
                !std::filesystem::exists(JournalDirectory(workspace) / "execute.bfjournal"),
                "stale all-no-op preview must not report verified completion");
        }
        {
            TemporaryDirectory container;
            const auto root = container.Path() / "workspace";
            std::filesystem::create_directories(root);
            const auto outside = container.Path() / "outside.hpp";
            WriteAll(root / "safe.hpp", OriginalCrlf);
            WriteAll(outside, "old\n");
            const auto plan = MakePlan({"../outside.hpp"});
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, root);
            const auto report = store.ExecuteEditBatchWithJournal(plan, preview, root,
                root / ".bootstrapforge" / "journals", "execute.bfjournal",
                16u * 1024u * 1024u, [](const auto&) { return true; },
                [](const auto&, const auto&) { return true; },
                [](const auto&, const auto&, const auto&)
                { return Infrastructure::Generation::CollisionDecision::Replace; });
            Tests::Require(!report.JournalPublished && !report.WorkspaceChanged &&
                ReadAll(outside) == "old\n" &&
                ReadAll(root / "safe.hpp") == OriginalCrlf,
                "unsafe relative paths must fail before journal or target writes");
        }
    }
#else
    void TestUnsupportedPlatform()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto plan = MakePlan({"target.hpp"});
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        const auto report = store.ExecuteEditBatchWithJournal(plan, preview,
            workspace.Path(), workspace.Path(), "unsupported.bfjournal", 1024,
            {}, {}, {});
        Tests::Require(report.Stopped && report.DiagnosticCode == "UNSUPPORTED_PLATFORM",
            "non-Windows journal-backed execution must fail closed");
    }
#endif
}

int main()
{
#ifdef _WIN32
    TestPinnedEditEvidenceGate();
    std::cout << "[PASS] Pinned edit evidence gate and mandatory ordinary approvals\n";
    TestSuccessPublishesExactJournalBeforeAnyTargetMutation();
    std::cout << "[PASS] Journal-before-mutation checkpoint and exact successful snapshots\n";
    TestDenialsCollisionAndLimitsNeverWriteTargets();
    std::cout << "[PASS] Publication denial, collision, and limits fail before target writes\n";
    TestBatchAndSecondFileApprovalDenialPrecedePublication();
    std::cout << "[PASS] Batch and per-file approval denial precede publication\n";
    TestStalePreviewStopsBeforeAnyApprovalOrPublication();
    std::cout << "[PASS] Stale preview stops before approval and publication\n";
    TestPartialFailureRetainsJournalAndExplicitRollbackRestores();
    std::cout << "[PASS] Retained journal inspection and explicit partial rollback\n";
    TestNoOpAndUnsafePath();
    std::cout << "[PASS] No-op and unsafe path handling\n";
#else
    TestUnsupportedPlatform();
    std::cout << "[PASS] Unsupported platform fails closed\n";
#endif
    std::cout << "BootstrapForge journal-backed execution tests passed.\n";
    return EXIT_SUCCESS;
}
