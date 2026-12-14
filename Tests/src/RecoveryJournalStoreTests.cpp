#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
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

    class TemporaryDirectory final
    {
    public:
        TemporaryDirectory()
        {
            static std::atomic<unsigned long long> next{0};
            do
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("BootstrapForge-RecoveryJournalStoreTests-" +
                        std::to_string(next.fetch_add(1)));
            } while (std::filesystem::exists(m_path));
            std::filesystem::create_directories(m_path);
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
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "store fixture should write its source file");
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

    Infrastructure::Generation::GenerationPreviewReport MakePreview(
        const Application::Generation::GenerationPlan& plan,
        const std::filesystem::path& root)
    {
        Infrastructure::Generation::GenerationExecutor executor;
        return executor.Preview(plan, root);
    }

    std::size_t CountEntries(const std::filesystem::path& directory)
    {
        return static_cast<std::size_t>(std::distance(
            std::filesystem::directory_iterator(directory),
            std::filesystem::directory_iterator{}));
    }

#ifdef _WIN32
    void TestPublicationReadCollisionAndDenial()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "A.hpp", "// old A\r\n");
        WriteAll(workspace.Path() / "B.hpp", "// old B\n");
        const auto journalDirectory = workspace.Path() / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(journalDirectory);
        const auto plan = MakePlan({"A.hpp", "B.hpp"});
        const auto preview = MakePreview(plan, workspace.Path());
        Tests::Require(preview.WorkspaceValid && !preview.HasConflicts(),
            "publisher test preview should be valid");

        const auto originalA = ReadAll(workspace.Path() / "A.hpp");
        const auto originalB = ReadAll(workspace.Path() / "B.hpp");
        Infrastructure::Generation::RecoveryJournalStore store;
        bool authorizationCalled = false;
        const auto published = store.Publish(
            plan, preview, workspace.Path(), journalDirectory, "batch.bfjournal",
            [&](const auto& record)
            {
                authorizationCalled = true;
                return record.WorkspaceIdentity().starts_with("bf-win-workspace-v1|") &&
                    record.Entries().size() == 2;
            });
        Tests::Require(published.Published && !published.PublicationUncertain &&
            !published.ResidualArtifactPossible && authorizationCalled,
            "store should publish an explicitly authorized, physically bound journal: " +
                published.DiagnosticCode + " " + published.Detail);
        Tests::Require(ReadAll(workspace.Path() / "A.hpp") == originalA &&
            ReadAll(workspace.Path() / "B.hpp") == originalB,
            "journal publication must not modify edit targets");

        const auto read = store.Read(workspace.Path(), journalDirectory, "batch.bfjournal");
        Tests::Require(read.Succeeded() && read.Record->Entries().size() == 2 &&
            read.Record->Entries()[0].OriginalBytes() == originalA &&
            read.Record->Entries()[0].ProposedBytes() == "// new A\r\n" &&
            read.Record->Entries()[1].OriginalBytes() == originalB &&
            read.Record->Entries()[1].ProposedBytes() == "// new B\n" &&
            read.Record->WorkspaceIdentity() == published.WorkspaceIdentity,
            "published bytes should read back as the same workspace-bound record");

        TemporaryDirectory otherWorkspace;
        const auto otherJournalDirectory = otherWorkspace.Path() / "journals";
        std::filesystem::create_directories(otherJournalDirectory);
        std::filesystem::copy_file(journalDirectory / "batch.bfjournal",
            otherJournalDirectory / "batch.bfjournal");
        const auto wrongWorkspace = store.Read(
            otherWorkspace.Path(), otherJournalDirectory, "batch.bfjournal");
        Tests::Require(!wrongWorkspace.Succeeded() &&
            wrongWorkspace.Error == Infrastructure::Generation::RecoveryJournalStoreError::JournalIdentityMismatch,
            "a journal copied into another valid workspace must fail its derived identity check");

        const auto journalBytes = ReadAll(journalDirectory / "batch.bfjournal");
        bool collisionApprovalCalled = false;
        const auto collision = store.Publish(
            plan, preview, workspace.Path(), journalDirectory, "batch.bfjournal",
            [&](const auto&) { collisionApprovalCalled = true; return true; });
        Tests::Require(!collision.Published && !collisionApprovalCalled &&
            collision.Error == Infrastructure::Generation::RecoveryJournalStoreError::JournalCollision &&
            ReadAll(journalDirectory / "batch.bfjournal") == journalBytes,
            "existing journal collision must fail without approval or overwrite");

        bool deniedCallbackCalled = false;
        const auto denied = store.Publish(
            plan, preview, workspace.Path(), journalDirectory, "denied.bfjournal",
            [&](const auto&) { deniedCallbackCalled = true; return false; });
        Tests::Require(!denied.Published && deniedCallbackCalled &&
            denied.Error == Infrastructure::Generation::RecoveryJournalStoreError::PublicationDenied &&
            CountEntries(journalDirectory) == 1,
            "publication denial must occur before staging and leave no journal artifact");

        bool capCallbackCalled = false;
        auto smallLimits = Infrastructure::Generation::RecoveryJournalLimits{};
        smallLimits.MaxEncodedBytes = 96;
        const auto capped = store.Publish(
            plan, preview, workspace.Path(), journalDirectory, "capped.bfjournal",
            [&](const auto&) { capCallbackCalled = true; return true; }, smallLimits);
        Tests::Require(!capped.Published && !capCallbackCalled &&
            capped.Error == Infrastructure::Generation::RecoveryJournalStoreError::CodecFailure &&
            CountEntries(journalDirectory) == 1,
            "encoded-byte limits should fail before authorization or staging");

        Tests::Require(ReadAll(workspace.Path() / "A.hpp") == originalA &&
            ReadAll(workspace.Path() / "B.hpp") == originalB,
            "denial, collision, and cap failures must leave target bytes unchanged");
    }

    void TestPathWorkspaceAndReparseRejection()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "A.hpp", "// old\n");
        const auto journalDirectory = workspace.Path() / "journals";
        std::filesystem::create_directories(journalDirectory);
        const auto plan = MakePlan({"A.hpp"});
        const auto preview = MakePreview(plan, workspace.Path());
        Infrastructure::Generation::RecoveryJournalStore store;

        const auto invalidName = store.Publish(
            plan, preview, workspace.Path(), journalDirectory, "../escape.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(!invalidName.Published &&
            invalidName.Error == Infrastructure::Generation::RecoveryJournalStoreError::InvalidPath,
            "journal filenames cannot escape the designated directory");
        const auto deviceName = store.Publish(
            plan, preview, workspace.Path(), journalDirectory, "CONIN$.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(!deviceName.Published &&
            deviceName.Error == Infrastructure::Generation::RecoveryJournalStoreError::InvalidPath,
            "reserved Windows device names must be rejected for journal files");

        TemporaryDirectory otherWorkspace;
        const auto wrongWorkspaceRead = store.Read(
            otherWorkspace.Path(), journalDirectory, "batch.bfjournal");
        Tests::Require(!wrongWorkspaceRead.Succeeded() &&
            wrongWorkspaceRead.Error == Infrastructure::Generation::RecoveryJournalStoreError::JournalDirectoryUntrusted,
            "journal directory outside the selected workspace must fail closed");

        const auto missingRoot = workspace.Path() / "does-not-exist";
        const auto invalidRoot = store.Publish(
            plan, preview, missingRoot, journalDirectory, "invalid.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(!invalidRoot.Published &&
            invalidRoot.Error == Infrastructure::Generation::RecoveryJournalStoreError::WorkspaceIdentityUnavailable,
            "missing workspace roots cannot receive a persistent journal");

        const auto linkDirectory = workspace.Path() / "journal-link";
        DWORD linkFlags = SYMBOLIC_LINK_FLAG_DIRECTORY;
#ifdef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
        linkFlags |= SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
#endif
        if (CreateSymbolicLinkW(linkDirectory.c_str(), journalDirectory.c_str(), linkFlags))
        {
            const auto linked = store.Publish(
                plan, preview, workspace.Path(), linkDirectory, "linked.bfjournal",
                [](const auto&) { return true; });
            Tests::Require(!linked.Published &&
                linked.Error == Infrastructure::Generation::RecoveryJournalStoreError::JournalDirectoryUntrusted,
                "journal paths traversing a reparse point must be rejected");
        }
        else
        {
            std::cout << "[SKIP] Reparse-point integration case unavailable: "
                << GetLastError() << '\n';
        }
    }

    void TestPhysicalHardlinkAliasAndTamper()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "A.hpp", "// old\n");
        const auto journalDirectory = workspace.Path() / "journals";
        std::filesystem::create_directories(journalDirectory);
        Tests::Require(CreateHardLinkW(
                (workspace.Path() / "alias.hpp").c_str(),
                (workspace.Path() / "A.hpp").c_str(), nullptr) != FALSE,
            "test filesystem should create a deterministic hard-link alias");

        const auto aliasPlan = MakePlan({"A.hpp", "alias.hpp"});
        const auto aliasPreview = MakePreview(aliasPlan, workspace.Path());
        Tests::Require(aliasPreview.WorkspaceValid && !aliasPreview.HasConflicts(),
            "hard-link alias preview should be syntactically valid");
        Infrastructure::Generation::RecoveryJournalStore store;
        const auto alias = store.Publish(
            aliasPlan, aliasPreview, workspace.Path(), journalDirectory, "alias.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(!alias.Published &&
            (alias.Error == Infrastructure::Generation::RecoveryJournalStoreError::TargetIdentityUnavailable ||
                alias.Error == Infrastructure::Generation::RecoveryJournalStoreError::DuplicatePhysicalDestination) &&
            CountEntries(journalDirectory) == 0,
            "hard-link aliases must be rejected before a journal is staged");

        std::filesystem::remove(workspace.Path() / "alias.hpp");
        const auto simplePlan = MakePlan({"A.hpp"});
        const auto simplePreview = MakePreview(simplePlan, workspace.Path());
        const auto published = store.Publish(
            simplePlan, simplePreview, workspace.Path(), journalDirectory, "tamper.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(published.Published,
            "single-file journal should publish before tamper verification");
        WriteAll(journalDirectory / "tamper.bfjournal", "modified journal bytes");
        const auto read = store.Read(workspace.Path(), journalDirectory, "tamper.bfjournal");
        Tests::Require(!read.Succeeded() &&
            read.Error == Infrastructure::Generation::RecoveryJournalStoreError::CodecFailure &&
            ReadAll(workspace.Path() / "A.hpp") == "// old\n" &&
            !std::filesystem::exists(workspace.Path() / "alias.hpp"),
            "tampered journals must fail integrity validation without changing targets");
    }

    void TestShortNameAliasRejectedWhenAvailable()
    {
        TemporaryDirectory workspace;
        constexpr std::string_view longName = "LongJournalAliasTargetForTest.hpp";
        WriteAll(workspace.Path() / std::string(longName), "// old\n");
        const auto longPath = (workspace.Path() / std::string(longName)).wstring();
        const DWORD required = GetShortPathNameW(longPath.c_str(), nullptr, 0);
        if (required == 0 || required > 32768)
        {
            std::cout << "[SKIP] Short-name alias case unavailable: " << GetLastError() << '\n';
            return;
        }
        std::wstring shortBuffer(static_cast<std::size_t>(required), L'\0');
        const DWORD written = GetShortPathNameW(
            longPath.c_str(), shortBuffer.data(), required);
        if (written == 0 || written >= required)
        {
            std::cout << "[SKIP] Short-name alias case unavailable: " << GetLastError() << '\n';
            return;
        }
        shortBuffer.resize(written);
        const std::wstring shortLeaf = std::filesystem::path(shortBuffer).filename().native();
        if (shortLeaf == std::filesystem::path(longPath).filename().native())
        {
            std::cout << "[SKIP] Filesystem does not provide an alternate short name.\n";
            return;
        }
        std::string shortLeafAscii;
        for (const wchar_t character : shortLeaf)
        {
            if (character < 0x20 || character > 0x7e)
            {
                std::cout << "[SKIP] Short-name alias is outside printable ASCII.\n";
                return;
            }
            shortLeafAscii.push_back(static_cast<char>(character));
        }

        const auto longPlan = MakePlan({std::string(longName)});
        auto preview = MakePreview(longPlan, workspace.Path());
        auto shortPlan = MakePlan({shortLeafAscii});
        preview.Entries[0].RelativePath = shortLeafAscii;
        const auto journalDirectory = workspace.Path() / "journals";
        std::filesystem::create_directories(journalDirectory);
        Infrastructure::Generation::RecoveryJournalStore store;
        const auto result = store.Publish(
            shortPlan, preview, workspace.Path(), journalDirectory, "short-alias.bfjournal",
            [](const auto&) { return true; });
        Tests::Require(!result.Published &&
            result.Error == Infrastructure::Generation::RecoveryJournalStoreError::TargetIdentityUnavailable &&
            CountEntries(journalDirectory) == 0,
            "a short-name alias must not be accepted as a second canonical destination path");
    }
#else
    void TestUnsupportedPlatformFailsClosed()
    {
        TemporaryDirectory workspace;
        Infrastructure::Generation::RecoveryJournalStore store;
        Application::Generation::GenerationPlan plan;
        Infrastructure::Generation::GenerationPreviewReport preview;
        const auto publish = store.Publish(plan, preview, workspace.Path(),
            workspace.Path(), "unsupported.bfjournal", [](const auto&) { return true; });
        const auto read = store.Read(workspace.Path(), workspace.Path(), "unsupported.bfjournal");
        Tests::Require(!publish.Published &&
            publish.Error == Infrastructure::Generation::RecoveryJournalStoreError::UnsupportedPlatform &&
            !read.Succeeded() &&
            read.Error == Infrastructure::Generation::RecoveryJournalStoreError::UnsupportedPlatform,
            "unsupported platforms must fail closed without filesystem publication");
    }
#endif
}

int main()
{
#ifdef _WIN32
    TestPublicationReadCollisionAndDenial();
    std::cout << "[PASS] Verified publication, bounded read, no-overwrite collision, and denial\n";
    TestPathWorkspaceAndReparseRejection();
    std::cout << "[PASS] Journal path, workspace identity, and reparse-point rejection\n";
    TestPhysicalHardlinkAliasAndTamper();
    std::cout << "[PASS] Physical hard-link alias rejection and tamper detection\n";
    TestShortNameAliasRejectedWhenAvailable();
#else
    TestUnsupportedPlatformFailsClosed();
    std::cout << "[PASS] Non-Windows persistent store fails closed\n";
#endif
    std::cout << "BootstrapForge recovery journal store tests passed.\n";
    return EXIT_SUCCESS;
}
