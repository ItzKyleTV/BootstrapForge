#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include <atomic>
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

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace
{
    using namespace BootstrapForge;
    using Infrastructure::Generation::RecoveryJournalEntryState;
    using Infrastructure::Generation::RecoveryJournalRollbackStatus;
    using Infrastructure::Generation::RecoveryJournalRollbackEntryStatus;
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
                    ("BootstrapForge-RecoveryJournalRollbackTests-" +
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
                Tests::Require(false, "rollback temporary directory should be created atomically");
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

    constexpr std::string_view OriginalBytes = "\xef\xbb\xbfold\r\n";
    constexpr std::string_view ProposedBytes = "\xef\xbb\xbfnew\r\n";

    void WriteAll(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "rollback fixture should write exact raw bytes");
    }

    std::string ReadAll(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }

    Application::Generation::GenerationPlan MakePlan(
        const std::vector<std::string>& paths)
    {
        Application::Generation::GenerationPlan plan;
        for (const auto& path : paths)
        {
            Application::Generation::GenerationPlanEntry entry;
            entry.Kind = Application::Generation::GenerationEntryKind::EditFile;
            entry.RelativePath = path;
            entry.Edits.push_back({
                Application::Generation::GenerationEditKind::Replace,
                "old", "new", {}});
            plan.AddEntry(std::move(entry));
        }
        return plan;
    }

    std::filesystem::path JournalDirectory(const TemporaryDirectory& workspace)
    {
        return workspace.Path() / ".bootstrapforge" / "journals";
    }

    std::string Publish(
        RecoveryJournalStore& store,
        const TemporaryDirectory& workspace,
        const std::vector<std::string>& paths)
    {
        for (const auto& path : paths)
        {
            WriteAll(workspace.Path() / path, OriginalBytes);
        }
        const auto plan = MakePlan(paths);
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        Tests::Require(preview.WorkspaceValid && !preview.HasConflicts(),
            "rollback fixture preview should be valid");
        std::filesystem::create_directories(JournalDirectory(workspace));
        const auto published = store.Publish(plan, preview, workspace.Path(),
            JournalDirectory(workspace), "rollback.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(published.Published,
            "rollback fixture journal should publish: " + published.Detail);
        for (const auto& path : paths)
        {
            WriteAll(workspace.Path() / path, ProposedBytes);
        }
        return ReadAll(JournalDirectory(workspace) / "rollback.bfjournal");
    }

    RecoveryJournalStore::RollbackAuthorizationHandler ApproveBatch(
        std::size_t expectedCandidates)
    {
        return [expectedCandidates](const auto& request)
        {
            return !request.WorkspaceIdentity.empty() && !request.JournalIdentity.empty() &&
                !request.JournalFingerprint.empty() &&
                request.Candidates.size() == expectedCandidates;
        };
    }

    RecoveryJournalStore::RollbackEntryApprovalHandler ApproveEntries()
    {
        return [](const auto& request)
        {
            return !request.WorkspaceIdentity.empty() && !request.JournalIdentity.empty() &&
                !request.JournalFingerprint.empty() &&
                request.Candidate.ExpectedProposedBlake3.size() == 64 &&
                request.Candidate.RestoreOriginalBlake3.size() == 64;
        };
    }

#ifdef _WIN32
    void TestAllProposedMixedNoOpAndRepeat()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto journalBefore = Publish(store, workspace, {"A.hpp", "B.hpp"});
        const auto first = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(2), ApproveEntries());
        Tests::Require(first.Status == RecoveryJournalRollbackStatus::Completed &&
            first.JournalVerified && first.PersistentlyRestoredPaths.size() == 2,
            "all-proposed rollback should complete with verified journal and targets: " + first.Detail);
        Tests::Require(first.Entries[0].Status == RecoveryJournalRollbackEntryStatus::Restored &&
            first.Entries[1].Status == RecoveryJournalRollbackEntryStatus::Restored &&
            first.Entries[0].MutationConfirmed && first.Entries[1].MutationConfirmed,
            "both proposed entries should report confirmed restoration");
        Tests::Require(ReadAll(workspace.Path() / "A.hpp") == OriginalBytes &&
            ReadAll(workspace.Path() / "B.hpp") == OriginalBytes &&
            ReadAll(JournalDirectory(workspace) / "rollback.bfjournal") == journalBefore,
            "rollback should preserve exact BOM/CRLF bytes and leave the journal untouched");

        const auto repeated = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(0), ApproveEntries());
        Tests::Require(repeated.Status == RecoveryJournalRollbackStatus::Completed &&
            repeated.PersistentlyRestoredPaths.empty() &&
            repeated.Entries[0].Status == RecoveryJournalRollbackEntryStatus::NoOp &&
            repeated.Entries[1].Status == RecoveryJournalRollbackEntryStatus::NoOp,
            "repeated rollback of original files should be a no-write no-op");
    }

    void TestMixedOriginalProposedAndNoOp()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto journalBefore = Publish(store, workspace, {"original.hpp", "proposed.hpp"});
        WriteAll(workspace.Path() / "original.hpp", OriginalBytes);
        const auto result = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(1), ApproveEntries());
        Tests::Require(result.Status == RecoveryJournalRollbackStatus::Completed &&
            result.Entries[0].ObservedState == RecoveryJournalEntryState::Original &&
            result.Entries[0].Status == RecoveryJournalRollbackEntryStatus::NoOp &&
            result.Entries[1].ObservedState == RecoveryJournalEntryState::Proposed &&
            result.Entries[1].Status == RecoveryJournalRollbackEntryStatus::Restored,
            "mixed-state rollback should skip original files and restore proposed files");
        Tests::Require(ReadAll(workspace.Path() / "original.hpp") == OriginalBytes &&
            ReadAll(workspace.Path() / "proposed.hpp") == OriginalBytes &&
            ReadAll(JournalDirectory(workspace) / "rollback.bfjournal") == journalBefore,
            "mixed rollback should preserve exact bytes and journal contents");
    }

    void TestDeclineExceptionAndBlockedBatchDoNotWrite()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto journalBefore = Publish(store, workspace, {"A.hpp", "B.hpp"});
        const auto decline = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(2),
            [count = 0](const auto&) mutable { return ++count == 1; });
        Tests::Require(decline.Status == RecoveryJournalRollbackStatus::Denied &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedBytes,
            "declining the second file approval must stop before all writes");
        const auto batchDenied = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [](const auto&) { return false; }, ApproveEntries());
        Tests::Require(batchDenied.Status == RecoveryJournalRollbackStatus::Denied &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedBytes,
            "declining batch authorization must stop before all writes");
        const auto batchThrown = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [](const auto&) -> bool { throw std::runtime_error("batch callback"); },
            ApproveEntries());
        Tests::Require(batchThrown.Status == RecoveryJournalRollbackStatus::Denied &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedBytes,
            "batch callback exceptions must stop before all writes");
        const auto thrown = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(2),
            [](const auto&) -> bool { throw std::runtime_error("test callback"); });
        Tests::Require(thrown.Status == RecoveryJournalRollbackStatus::Denied &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedBytes,
            "approval callback exceptions must stop before writes");

        WriteAll(workspace.Path() / "B.hpp", "diverged\r\n");
        bool authorizationCalled = false;
        const auto blocked = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [&](const auto&) { authorizationCalled = true; return true; },
            ApproveEntries());
        Tests::Require(blocked.Status == RecoveryJournalRollbackStatus::Blocked &&
            !authorizationCalled && ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            ReadAll(workspace.Path() / "B.hpp") == "diverged\r\n" &&
            ReadAll(JournalDirectory(workspace) / "rollback.bfjournal") == journalBefore,
            "one diverged target must block the entire batch before approval or mutation");

        std::filesystem::remove(workspace.Path() / "B.hpp");
        authorizationCalled = false;
        const auto missing = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [&](const auto&) { authorizationCalled = true; return true; },
            ApproveEntries());
        Tests::Require(missing.Status == RecoveryJournalRollbackStatus::Blocked &&
            !authorizationCalled && ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            !std::filesystem::exists(workspace.Path() / "B.hpp"),
            "missing targets must block the full batch before approval or recreation");
    }

    void TestWrongWorkspaceTamperAndLimits()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto journalBefore = Publish(store, workspace, {"target.hpp"});
        TemporaryDirectory otherWorkspace;
        WriteAll(otherWorkspace.Path() / "target.hpp", ProposedBytes);
        std::filesystem::create_directories(JournalDirectory(otherWorkspace));
        WriteAll(JournalDirectory(otherWorkspace) / "rollback.bfjournal", journalBefore);
        const auto wrongWorkspace = store.Rollback(otherWorkspace.Path(),
            JournalDirectory(otherWorkspace), "rollback.bfjournal",
            ApproveBatch(1), ApproveEntries());
        Tests::Require(wrongWorkspace.Status == RecoveryJournalRollbackStatus::Blocked &&
            ReadAll(otherWorkspace.Path() / "target.hpp") == ProposedBytes,
            "copied journal for a different physical workspace must fail closed");

        auto corrupted = journalBefore;
        corrupted.back() ^= 1;
        WriteAll(JournalDirectory(workspace) / "rollback.bfjournal", corrupted);
        const auto tampered = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(1), ApproveEntries());
        Tests::Require(tampered.Status == RecoveryJournalRollbackStatus::Blocked &&
            ReadAll(workspace.Path() / "target.hpp") == ProposedBytes,
            "tampered journal must fail before target mutation");

        WriteAll(JournalDirectory(workspace) / "rollback.bfjournal", journalBefore);
        Infrastructure::Generation::RecoveryJournalInspectionLimits limits;
        limits.MaxFileBytes = 1;
        const auto limited = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(1), ApproveEntries(), limits);
        Tests::Require(limited.Status == RecoveryJournalRollbackStatus::Blocked &&
            ReadAll(workspace.Path() / "target.hpp") == ProposedBytes,
            "per-file limit must block before any source changes");
    }

    void TestRestoreLimitBlocksBeforeApproval()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const std::string original = "old " + std::string(64, 'x') + "\n";
        WriteAll(workspace.Path() / "A.hpp", original);
        Application::Generation::GenerationPlan plan;
        Application::Generation::GenerationPlanEntry entry;
        entry.Kind = Application::Generation::GenerationEntryKind::EditFile;
        entry.RelativePath = "A.hpp";
        entry.Edits.push_back({
            Application::Generation::GenerationEditKind::Replace, original, "new\n", {}});
        plan.AddEntry(std::move(entry));
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        std::filesystem::create_directories(JournalDirectory(workspace));
        const auto published = store.Publish(plan, preview, workspace.Path(),
            JournalDirectory(workspace), "rollback.bfjournal", [](const auto&) { return true; });
        Tests::Require(published.Published, "shrinking-edit journal should publish: " + published.Detail);
        WriteAll(workspace.Path() / "A.hpp", "new\n");
        bool authorizationCalled = false;
        Infrastructure::Generation::RecoveryJournalInspectionLimits limits;
        limits.MaxFileBytes = 8;
        const auto result = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [&](const auto&) { authorizationCalled = true; return true; },
            ApproveEntries(), limits);
        Tests::Require(result.Status == RecoveryJournalRollbackStatus::Blocked &&
            !authorizationCalled && result.Entries.size() == 1 &&
            result.Entries[0].DiagnosticCode == "ROLLBACK_RESTORE_LIMIT" &&
            ReadAll(workspace.Path() / "A.hpp") == "new\n",
            "oversized original must block restoration before authorization or staging");
    }

    void TestTargetIsPinnedDuringApproval()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto journalBefore = Publish(store, workspace, {"target.hpp"});
        bool writerWasDenied = false;
        bool replacementWasDenied = false;
        const auto result = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(1), [&](const auto&)
            {
                HANDLE writer = CreateFileW((workspace.Path() / "target.hpp").c_str(),
                    GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                writerWasDenied = writer == INVALID_HANDLE_VALUE;
                if (writer != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(writer);
                }
                replacementWasDenied = MoveFileExW(
                    (workspace.Path() / "target.hpp").c_str(),
                    (workspace.Path() / "replacement-attempt.hpp").c_str(),
                    MOVEFILE_REPLACE_EXISTING) == FALSE;
                return writerWasDenied && replacementWasDenied;
            });
        Tests::Require(writerWasDenied && replacementWasDenied &&
            result.Status == RecoveryJournalRollbackStatus::Completed &&
            ReadAll(workspace.Path() / "target.hpp") == OriginalBytes &&
            ReadAll(JournalDirectory(workspace) / "rollback.bfjournal") == journalBefore,
            "target lock should deny ordinary write opens through approval and rollback");
    }

    void TestLaterReplacementFailureReportsPartialWork()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto journalBefore = Publish(store, workspace, {"A.hpp", "B.hpp"});
        HANDLE reader = INVALID_HANDLE_VALUE;
        const auto result = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [&](const auto& request)
            {
                if (request.Candidates.size() != 2)
                {
                    return false;
                }
                reader = CreateFileW((workspace.Path() / "B.hpp").c_str(),
                    GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
                return reader != INVALID_HANDLE_VALUE;
            }, ApproveEntries());
        if (reader != INVALID_HANDLE_VALUE)
        {
            CloseHandle(reader);
        }
        Tests::Require(result.Status == RecoveryJournalRollbackStatus::Partial &&
            result.Entries[0].Status == RecoveryJournalRollbackEntryStatus::Restored &&
            result.Entries[1].Status == RecoveryJournalRollbackEntryStatus::Failed &&
            result.Entries[0].MutationConfirmed &&
            ReadAll(workspace.Path() / "A.hpp") == OriginalBytes &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedBytes &&
            ReadAll(JournalDirectory(workspace) / "rollback.bfjournal") == journalBefore,
            "later replacement sharing failure should preserve truthful partial accounting");
    }

    void TestHardLinkAliasBlocks()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        Publish(store, workspace, {"A.hpp", "B.hpp"});
        std::filesystem::remove(workspace.Path() / "B.hpp");
        Tests::Require(CreateHardLinkW((workspace.Path() / "B.hpp").c_str(),
                (workspace.Path() / "A.hpp").c_str(), nullptr) != FALSE,
            "rollback hard-link fixture should be available on this filesystem");
        const auto result = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", ApproveBatch(2), ApproveEntries());
        Tests::Require(result.Status == RecoveryJournalRollbackStatus::Blocked &&
            ReadAll(workspace.Path() / "A.hpp") == ProposedBytes &&
            ReadAll(workspace.Path() / "B.hpp") == ProposedBytes,
            "physical aliases must block the full batch without writes");
    }

    void TestReparseTraversalBlocks()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        Publish(store, workspace, {"linked/target.hpp"});
        const auto outside = workspace.Path() / "outside";
        WriteAll(outside / "target.hpp", ProposedBytes);
        std::filesystem::remove_all(workspace.Path() / "linked");
        DWORD flags = SYMBOLIC_LINK_FLAG_DIRECTORY;
#ifdef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
        flags |= SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
#endif
        if (!CreateSymbolicLinkW((workspace.Path() / "linked").c_str(),
                outside.c_str(), flags))
        {
            std::cout << "[SKIP] Reparse rollback case unavailable: " << GetLastError() << '\n';
            return;
        }
        bool prompted = false;
        const auto result = store.Rollback(workspace.Path(), JournalDirectory(workspace),
            "rollback.bfjournal", [&](const auto&) { prompted = true; return true; },
            ApproveEntries());
        Tests::Require(result.Status == RecoveryJournalRollbackStatus::Blocked && !prompted &&
            ReadAll(outside / "target.hpp") == ProposedBytes,
            "reparse traversal must block before approval and leave the outside target untouched");
    }
#else
    void TestUnsupportedPlatform()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto result = store.Rollback(workspace.Path(), workspace.Path(),
            "unsupported.bfjournal", {}, {});
        Tests::Require(result.Status == RecoveryJournalRollbackStatus::UnsupportedPlatform,
            "non-Windows rollback must fail closed");
    }
#endif
}

int main()
{
#ifdef _WIN32
    TestAllProposedMixedNoOpAndRepeat();
    std::cout << "[PASS] Proposed restoration, mixed no-op, exact bytes, repeat no-op\n";
    TestMixedOriginalProposedAndNoOp();
    std::cout << "[PASS] Mixed original/proposed state handling\n";
    TestDeclineExceptionAndBlockedBatchDoNotWrite();
    std::cout << "[PASS] Approval refusal, callback exception, blocked batch\n";
    TestWrongWorkspaceTamperAndLimits();
    std::cout << "[PASS] Workspace binding, tamper rejection, limits\n";
    TestRestoreLimitBlocksBeforeApproval();
    std::cout << "[PASS] Original snapshot restore-limit preflight\n";
    TestTargetIsPinnedDuringApproval();
    std::cout << "[PASS] Target write denial during approval\n";
    TestLaterReplacementFailureReportsPartialWork();
    std::cout << "[PASS] Partial completion accounting after later failure\n";
    TestHardLinkAliasBlocks();
    std::cout << "[PASS] Physical alias rejection\n";
    TestReparseTraversalBlocks();
    std::cout << "[PASS] Reparse traversal rejection\n";
#else
    TestUnsupportedPlatform();
    std::cout << "[PASS] Unsupported platform fails closed\n";
#endif
    std::cout << "BootstrapForge recovery journal rollback tests passed.\n";
    return EXIT_SUCCESS;
}
