#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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
    using Infrastructure::Generation::RecoveryJournalEntryReason;
    using Infrastructure::Generation::RecoveryJournalEntryState;
    using Infrastructure::Generation::RecoveryJournalInspectionStatus;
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
                    ("BootstrapForge-RecoveryJournalInspectionTests-" +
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
                Tests::Require(false,
                    "inspection temporary directory should be created atomically");
            }
        }

        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }

        [[nodiscard]] const std::filesystem::path& Path() const noexcept
        {
            return m_path;
        }

    private:
        std::filesystem::path m_path;
    };

    void WriteAll(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "inspection fixture should write exact bytes");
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

    void Publish(
        RecoveryJournalStore& store,
        const TemporaryDirectory& workspace,
        const Application::Generation::GenerationPlan& plan,
        std::string_view name = "inspection.bfjournal")
    {
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        Tests::Require(preview.WorkspaceValid && !preview.HasConflicts(),
            "inspection fixture preview should be valid");
        std::filesystem::create_directories(JournalDirectory(workspace));
        const auto result = store.Publish(plan, preview, workspace.Path(),
            JournalDirectory(workspace), name, [](const auto&) { return true; });
        Tests::Require(result.Published,
            "inspection fixture journal should publish: " + result.Detail);
    }

    void RequireState(
        const Infrastructure::Generation::RecoveryJournalInspectionResult& result,
        std::size_t index,
        RecoveryJournalEntryState state,
        std::string_view message)
    {
        Tests::Require(index < result.Entries.size() &&
            result.Entries[index].State == state, std::string(message));
    }

#ifdef _WIN32
    void TestAllOriginalThenAllProposedAndReadOnly()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "A.hpp", "old A\n");
        WriteAll(workspace.Path() / "B.hpp", "old B\n");
        const auto plan = MakePlan({"A.hpp", "B.hpp"});
        RecoveryJournalStore store;
        Publish(store, workspace, plan);
        const auto journalPath = JournalDirectory(workspace) / "inspection.bfjournal";
        const auto journalBefore = ReadAll(journalPath);

        const auto original = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "inspection.bfjournal");
        Tests::Require(original.Status == RecoveryJournalInspectionStatus::Complete &&
            original.Entries.size() == 2 && original.BytesRead == 12,
            "all-original inspection should complete within its byte budget");
        RequireState(original, 0, RecoveryJournalEntryState::Original,
            "first target should match its original snapshot");
        RequireState(original, 1, RecoveryJournalEntryState::Original,
            "second target should match its original snapshot");
        Tests::Require(ReadAll(workspace.Path() / "A.hpp") == "old A\n" &&
            ReadAll(workspace.Path() / "B.hpp") == "old B\n" &&
            ReadAll(journalPath) == journalBefore,
            "inspection must not change source or journal bytes");

        WriteAll(workspace.Path() / "A.hpp", "new A\n");
        WriteAll(workspace.Path() / "B.hpp", "new B\n");
        const auto proposed = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "inspection.bfjournal");
        Tests::Require(proposed.Status == RecoveryJournalInspectionStatus::Complete &&
            proposed.Entries.size() == 2,
            "all-proposed inspection should complete");
        RequireState(proposed, 0, RecoveryJournalEntryState::Proposed,
            "first target should match its proposed snapshot");
        RequireState(proposed, 1, RecoveryJournalEntryState::Proposed,
            "second target should match its proposed snapshot");
        Tests::Require(ReadAll(workspace.Path() / "A.hpp") == "new A\n" &&
            ReadAll(workspace.Path() / "B.hpp") == "new B\n" &&
            ReadAll(journalPath) == journalBefore,
            "proposed-state inspection must remain read only");
    }

    void TestMixedDivergedAndMissing()
    {
        TemporaryDirectory workspace;
        const std::vector<std::string> paths{
            "original.hpp", "proposed.hpp", "same-length.hpp",
            "different-length.hpp", "missing-leaf.hpp", "nested/missing-ancestor.hpp"};
        for (const auto& path : paths)
        {
            WriteAll(workspace.Path() / path, "old\n");
        }
        auto plan = MakePlan(paths);
        RecoveryJournalStore store;
        Publish(store, workspace, plan);
        const auto journalPath = JournalDirectory(workspace) / "inspection.bfjournal";
        const auto journalBefore = ReadAll(journalPath);

        WriteAll(workspace.Path() / "proposed.hpp", "new\n");
        WriteAll(workspace.Path() / "same-length.hpp", "bad\n");
        WriteAll(workspace.Path() / "different-length.hpp", "larger\n");
        std::filesystem::remove(workspace.Path() / "missing-leaf.hpp");
        std::filesystem::remove_all(workspace.Path() / "nested");
        const auto targetsBefore = std::vector<std::string>{
            ReadAll(workspace.Path() / "original.hpp"),
            ReadAll(workspace.Path() / "proposed.hpp"),
            ReadAll(workspace.Path() / "same-length.hpp"),
            ReadAll(workspace.Path() / "different-length.hpp")};

        const auto result = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "inspection.bfjournal");
        Tests::Require(result.Status == RecoveryJournalInspectionStatus::Complete &&
            result.Entries.size() == paths.size(),
            "mixed, diverged, and missing targets should be fully classified");
        RequireState(result, 0, RecoveryJournalEntryState::Original,
            "original entry should classify independently");
        RequireState(result, 1, RecoveryJournalEntryState::Proposed,
            "proposed entry should classify independently");
        RequireState(result, 2, RecoveryJournalEntryState::Diverged,
            "same-length unrelated content should diverge");
        Tests::Require(result.Entries[2].Reason == RecoveryJournalEntryReason::ContentMismatch,
            "same-length divergence should be identified as content mismatch");
        RequireState(result, 3, RecoveryJournalEntryState::Diverged,
            "different-length content should diverge without requiring a large read");
        Tests::Require(result.Entries[3].Reason == RecoveryJournalEntryReason::DefiniteSizeMismatch,
            "different-length divergence should be identified as definite size mismatch");
        RequireState(result, 4, RecoveryJournalEntryState::Missing,
            "missing file leaf should be distinguished from unreadable");
        Tests::Require(result.Entries[4].Reason == RecoveryJournalEntryReason::MissingLeaf,
            "missing leaf should have an explicit reason");
        RequireState(result, 5, RecoveryJournalEntryState::Missing,
            "missing ancestor should be distinguished from missing leaf");
        Tests::Require(result.Entries[5].Reason == RecoveryJournalEntryReason::MissingAncestor,
            "missing ancestor should have an explicit reason");
        Tests::Require(ReadAll(workspace.Path() / "original.hpp") == targetsBefore[0] &&
            ReadAll(workspace.Path() / "proposed.hpp") == targetsBefore[1] &&
            ReadAll(workspace.Path() / "same-length.hpp") == targetsBefore[2] &&
            ReadAll(workspace.Path() / "different-length.hpp") == targetsBefore[3] &&
            !std::filesystem::exists(workspace.Path() / "missing-leaf.hpp") &&
            !std::filesystem::exists(workspace.Path() / "nested") &&
            ReadAll(journalPath) == journalBefore,
            "mixed-state inspection must not mutate workspace or journal files");
    }

    void TestIdenticalSnapshotsAndLimits()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "same.hpp", "old\n");
        WriteAll(workspace.Path() / "other.hpp", "old\n");
        RecoveryJournalStore store;
        Publish(store, workspace, MakePlan({"same.hpp"}, "old", "old"),
            "unchanged.bfjournal");
        const auto unchanged = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "unchanged.bfjournal");
        Tests::Require(unchanged.Status == RecoveryJournalInspectionStatus::Complete,
            "identical snapshots should still be inspectable");
        RequireState(unchanged, 0, RecoveryJournalEntryState::Unchanged,
            "equal original and proposed bytes should classify as unchanged");

        Publish(store, workspace, MakePlan({"same.hpp", "other.hpp"}),
            "limits.bfjournal");
        const auto journalPath = JournalDirectory(workspace) / "limits.bfjournal";
        const auto journalBefore = ReadAll(journalPath);
        const auto firstBefore = ReadAll(workspace.Path() / "same.hpp");
        const auto secondBefore = ReadAll(workspace.Path() / "other.hpp");

        auto perFileLimits = Infrastructure::Generation::RecoveryJournalInspectionLimits{};
        perFileLimits.MaxFileBytes = 2;
        const auto perFile = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "limits.bfjournal", perFileLimits);
        Tests::Require(perFile.Status == RecoveryJournalInspectionStatus::Incomplete &&
            perFile.Entries[0].Reason == RecoveryJournalEntryReason::PerFileByteLimit,
            "possible snapshot matches over the per-file cap must be incomplete");

        auto aggregateLimits = Infrastructure::Generation::RecoveryJournalInspectionLimits{};
        aggregateLimits.MaxAggregateBytes = 5;
        const auto aggregate = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "limits.bfjournal", aggregateLimits);
        Tests::Require(aggregate.Status == RecoveryJournalInspectionStatus::Incomplete &&
            aggregate.BytesRead == 4 &&
            aggregate.Entries[1].Reason == RecoveryJournalEntryReason::AggregateByteLimit,
            "aggregate budget should stop before reading the next matching-size target");

        auto entryLimits = Infrastructure::Generation::RecoveryJournalInspectionLimits{};
        entryLimits.MaxEntries = 1;
        const auto entries = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "limits.bfjournal", entryLimits);
        Tests::Require(entries.Status == RecoveryJournalInspectionStatus::Incomplete &&
            entries.Entries.size() == 1 && entries.EntriesOmitted == 1,
            "entry limits should bound emitted observations and report omitted entries");
        Tests::Require(ReadAll(workspace.Path() / "same.hpp") == firstBefore &&
            ReadAll(workspace.Path() / "other.hpp") == secondBefore &&
            ReadAll(journalPath) == journalBefore,
            "budget-limited inspection must not change workspace or journal bytes");
    }

    void TestWrongWorkspaceTamperAndTypeConflict()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "target.hpp", "old\n");
        RecoveryJournalStore store;
        Publish(store, workspace, MakePlan({"target.hpp"}));
        const auto journalPath = JournalDirectory(workspace) / "inspection.bfjournal";

        TemporaryDirectory otherWorkspace;
        const auto otherJournalDirectory = otherWorkspace.Path() / "journals";
        std::filesystem::create_directories(otherJournalDirectory);
        std::filesystem::copy_file(journalPath,
            otherJournalDirectory / "inspection.bfjournal");
        const auto wrongWorkspace = store.Inspect(otherWorkspace.Path(),
            otherJournalDirectory, "inspection.bfjournal");
        Tests::Require(wrongWorkspace.Status == RecoveryJournalInspectionStatus::Blocked &&
            wrongWorkspace.Entries.empty(),
            "a journal copied to another workspace must not be inspected");
        Tests::Require(ReadAll(workspace.Path() / "target.hpp") == "old\n",
            "wrong-workspace rejection must leave target bytes unchanged");

        const auto journalBeforeTamper = ReadAll(journalPath);
        WriteAll(journalPath, "corrupted journal");
        const auto tampered = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "inspection.bfjournal");
        Tests::Require(tampered.Status == RecoveryJournalInspectionStatus::Blocked &&
            tampered.Entries.empty(),
            "tampered journal must fail before target state classification");
        Tests::Require(ReadAll(workspace.Path() / "target.hpp") == "old\n" &&
            ReadAll(journalPath) != journalBeforeTamper,
            "tamper rejection must not alter target bytes");

        WriteAll(journalPath, journalBeforeTamper);
        std::filesystem::remove(workspace.Path() / "target.hpp");
        std::filesystem::create_directory(workspace.Path() / "target.hpp");
        const auto conflict = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "inspection.bfjournal");
        Tests::Require(conflict.Status == RecoveryJournalInspectionStatus::Blocked &&
            conflict.Entries.size() == 1 &&
            conflict.Entries[0].State == RecoveryJournalEntryState::Unverifiable &&
            conflict.Entries[0].Reason == RecoveryJournalEntryReason::DirectoryConflict,
            "a directory at a file destination must be unsafe, not missing");
        Tests::Require(std::filesystem::is_directory(workspace.Path() / "target.hpp") &&
            ReadAll(journalPath) == journalBeforeTamper,
            "type-conflict inspection must not mutate the directory or journal");
    }

    void TestReparseAndDuplicatePhysicalDestinations()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "A.hpp", "old\n");
        WriteAll(workspace.Path() / "B.hpp", "old\n");
        RecoveryJournalStore store;
        Publish(store, workspace, MakePlan({"A.hpp", "B.hpp"}));
        const auto journalPath = JournalDirectory(workspace) / "inspection.bfjournal";
        const auto journalBefore = ReadAll(journalPath);

        const auto aPath = workspace.Path() / "A.hpp";
        const auto bPath = workspace.Path() / "B.hpp";
        std::filesystem::remove(bPath);
        Tests::Require(CreateHardLinkW(bPath.c_str(), aPath.c_str(), nullptr) != FALSE,
            "test filesystem should create a deterministic hard-link alias");
        const auto beforeInspectionA = ReadAll(aPath);
        const auto beforeInspectionB = ReadAll(bPath);
        const auto duplicate = store.Inspect(workspace.Path(),
            JournalDirectory(workspace), "inspection.bfjournal");
        Tests::Require(duplicate.Status == RecoveryJournalInspectionStatus::Blocked &&
            duplicate.Entries.size() == 2 &&
            duplicate.Entries[0].State == RecoveryJournalEntryState::Unverifiable &&
            duplicate.Entries[1].State == RecoveryJournalEntryState::Unverifiable &&
            duplicate.Entries[0].Reason == RecoveryJournalEntryReason::DuplicatePhysicalDestination &&
            duplicate.Entries[1].Reason == RecoveryJournalEntryReason::DuplicatePhysicalDestination,
            "two entries resolving to one physical file must both fail closed");
        Tests::Require(ReadAll(aPath) == beforeInspectionA &&
            ReadAll(bPath) == beforeInspectionB && ReadAll(journalPath) == journalBefore,
            "duplicate-identity inspection must not mutate targets or journal");

        TemporaryDirectory reparseWorkspace;
        const auto inside = reparseWorkspace.Path() / "linked" / "target.hpp";
        WriteAll(inside, "old\n");
        Publish(store, reparseWorkspace, MakePlan({"linked/target.hpp"}));
        const auto outside = reparseWorkspace.Path() / "outside";
        WriteAll(outside / "target.hpp", "old\n");
        std::filesystem::remove_all(reparseWorkspace.Path() / "linked");
        DWORD flags = SYMBOLIC_LINK_FLAG_DIRECTORY;
#ifdef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
        flags |= SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
#endif
        if (CreateSymbolicLinkW((reparseWorkspace.Path() / "linked").c_str(),
                outside.c_str(), flags))
        {
            const auto reparse = store.Inspect(reparseWorkspace.Path(),
                JournalDirectory(reparseWorkspace), "inspection.bfjournal");
            Tests::Require(reparse.Status == RecoveryJournalInspectionStatus::Blocked &&
                reparse.Entries.size() == 1 &&
                reparse.Entries[0].State == RecoveryJournalEntryState::Unverifiable,
                "reparse traversal must be reported as unverifiable, never missing");
            Tests::Require(ReadAll(outside / "target.hpp") == "old\n",
                "reparse rejection must not modify the linked target");
        }
        else
        {
            std::cout << "[SKIP] Reparse inspection case unavailable: "
                << GetLastError() << '\n';
        }
    }
#else
    void TestUnsupportedPlatform()
    {
        TemporaryDirectory workspace;
        RecoveryJournalStore store;
        const auto result = store.Inspect(workspace.Path(), workspace.Path(),
            "unsupported.bfjournal");
        Tests::Require(result.Status == RecoveryJournalInspectionStatus::UnsupportedPlatform,
            "non-Windows recovery inspection must fail closed");
    }
#endif
}

int main()
{
#ifdef _WIN32
    TestAllOriginalThenAllProposedAndReadOnly();
    std::cout << "[PASS] Original/proposed classifications and read-only behavior\n";
    TestMixedDivergedAndMissing();
    std::cout << "[PASS] Mixed, diverged, and missing states\n";
    TestIdenticalSnapshotsAndLimits();
    std::cout << "[PASS] Identical snapshots and observation budgets\n";
    TestWrongWorkspaceTamperAndTypeConflict();
    std::cout << "[PASS] Journal provenance, tamper, and type-conflict rejection\n";
    TestReparseAndDuplicatePhysicalDestinations();
    std::cout << "[PASS] Reparse and duplicate physical destination rejection\n";
#else
    TestUnsupportedPlatform();
    std::cout << "[PASS] Unsupported platform fails closed\n";
#endif
    std::cout << "BootstrapForge recovery journal inspection tests passed.\n";
    return EXIT_SUCCESS;
}
