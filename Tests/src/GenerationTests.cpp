#include <BootstrapForge/Architecture/AST/GenerationNodes.hpp>
#include <BootstrapForge/Architecture/Diagnostics/DiagnosticEngine.hpp>
#include <BootstrapForge/Architecture/Grammar/Grammar.hpp>
#include <BootstrapForge/Architecture/Parsing/GenerateCommandParser.hpp>
#include <BootstrapForge/Application/Generation/GenerationPlan.hpp>
#include <BootstrapForge/Application/Generation/GenerationPlanner.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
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
                    ("BootstrapForge-GenerationTests-" +
                        std::to_string(next.fetch_add(1)));
            } while (std::filesystem::exists(m_path));
            std::filesystem::create_directories(m_path);
        }

        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }

        const std::filesystem::path& Path() const noexcept
        {
            return m_path;
        }

    private:

        std::filesystem::path m_path;
    };

    bool BuildPlan(
        std::string_view source,
        Application::Generation::GenerationPlan& output,
        std::string& error)
    {
        Architecture::Grammar::Grammar grammar;
        Architecture::Diagnostics::DiagnosticEngine diagnostics;
        Architecture::Parsing::GenerateCommandParser parser(
            grammar, diagnostics, source);
        auto command = parser.Parse();
        if (!command || diagnostics.HasErrors())
        {
            if (!diagnostics.Diagnostics().Diagnostics().empty())
            {
                error = diagnostics.Diagnostics().Diagnostics().front().Message();
            }
            else
            {
                error = "command parse failed";
            }
            return false;
        }

        Application::Generation::GenerationPlanner planner;
        auto plan = planner.Build(*command, diagnostics);
        if (!plan || diagnostics.HasErrors())
        {
            if (!diagnostics.Diagnostics().Diagnostics().empty())
            {
                error = diagnostics.Diagnostics().Diagnostics().front().Message();
            }
            else
            {
                error = "plan validation failed";
            }
            return false;
        }

        output = std::move(*plan);
        error.clear();
        return true;
    }

    std::string ReadAll(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(
            std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }

    std::string RawFingerprint(std::string_view content)
    {
        const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(
            content.data(), content.size()))).ToHex();
    }

    void WriteAll(
        const std::filesystem::path& path,
        const std::string& value)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(value.data(), static_cast<std::streamsize>(value.size()));
        BootstrapForge::Tests::Require(
            output.good(), "test setup should write its temporary file");
    }

    void TestNestedCommandAndContent()
    {
        const std::string source = R"(generate {
  branch(Engine) {
    subbranch(include) {
      subbranch(BootstrapForge) {
        subbranch(Engine) {
          folder(Differ) {
            file(ArchitectureDiffer.hpp)
          }
        }
      }
    }
    subbranch(src) {
      folder(Differ) {
        file(ArchitectureDiffer.cpp) = """
int answer() {
    return 42;
}
"""
      }
    }
  }
  branch(Game) {}
  branch(Empty) {}
})";

        Architecture::Grammar::Grammar grammar;
        Architecture::Diagnostics::DiagnosticEngine diagnostics;
        Architecture::Parsing::GenerateCommandParser parser(
            grammar, diagnostics, source);
        auto command = parser.Parse();
        BootstrapForge::Tests::Require(
            command != nullptr && !diagnostics.HasErrors(),
            "nested generate command should parse");
        BootstrapForge::Tests::Require(
            command->Children().size() == 3,
            "one command should retain multiple top-level branches");

        const auto* branch = dynamic_cast<const Architecture::AST::BranchNode*>(
            command->Children()[0].get());
        BootstrapForge::Tests::Require(branch != nullptr, "root child should remain a Branch node");
        const auto* firstSubbranch = dynamic_cast<const Architecture::AST::SubbranchNode*>(
            branch->Children()[0].get());
        BootstrapForge::Tests::Require(
            firstSubbranch != nullptr && firstSubbranch->Name() == "include",
            "keyword names should be accepted and node types preserved");

        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(
            BuildPlan(source, plan, error), "valid nested plan should build: " + error);

        bool foundHeader = false;
        bool foundSource = false;
        bool foundEmptyBranch = false;
        for (const auto& entry : plan.Entries())
        {
            const auto path = entry.RelativePath.generic_string();
            if (path == "Engine/include/BootstrapForge/Engine/Differ/ArchitectureDiffer.hpp")
            {
                foundHeader = entry.Kind == Application::Generation::GenerationEntryKind::File &&
                    entry.Content == std::optional<std::string>("");
            }
            if (path == "Engine/src/Differ/ArchitectureDiffer.cpp")
            {
                foundSource = entry.Content.has_value() &&
                    entry.Content->find("return 42;") != std::string::npos;
            }
            if (path == "Empty")
            {
                foundEmptyBranch = entry.Kind == Application::Generation::GenerationEntryKind::Directory;
            }
        }

        BootstrapForge::Tests::Require(foundHeader, "dotted filename and empty placeholder should be planned");
        BootstrapForge::Tests::Require(foundSource, "multiline code should be retained in the plan");
        BootstrapForge::Tests::Require(foundEmptyBranch, "empty containers should create a directory plan entry");
    }

    void TestMalformedAndFileChildrenRejected()
    {
        for (const std::string source : {
            "generate { branch(A) { file(x.cpp) { folder(Nope) {} } } }",
            "generate { subbranch(A) {} }",
            "generate { branch(A) { subbranch(B) { branch(C) {} } } }",
            "generate { branch(A) { file(A.cpp) = \"not raw\" } }"})
        {
            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnostics;
            Architecture::Parsing::GenerateCommandParser parser(
                grammar, diagnostics, source);
            auto command = parser.Parse();
            BootstrapForge::Tests::Require(
                command == nullptr && diagnostics.HasErrors(),
                "malformed or structurally invalid input must be rejected before planning");
        }
    }

    void TestTraversalAndCaseInsensitiveDuplicatesRejected()
    {
        for (const std::string source : {
            "generate { branch(\"..\") {} }",
            "generate { branch(Engine) { file(Thing.cpp) {} folder(thing.cpp) {} } }",
            "generate { branch(Engine) {} branch(engine) {} }"})
        {
            Application::Generation::GenerationPlan plan;
            std::string error;
            BootstrapForge::Tests::Require(
                !BuildPlan(source, plan, error) && !error.empty(),
                "traversal and case-insensitive collisions should fail preflight");
        }
    }

    void TestGuardedNestedEditPaths()
    {
        using namespace Application::Generation;
        const std::string hash(64, 'a');
        const std::string guard = " expect blake3 = \"" + hash + "\"";
        const std::string edit = " { replace = \"\"\"old\"\"\" with = \"\"\"new\"\"\" } ";
        const auto command = [&](const std::string& path, bool guarded = true) {
            return "edit file(\"" + path + "\")" + (guarded ? guard : "") + edit;
        };
        GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { " + command("CLI/src/A.cpp") + command("Tests/src/B.cpp") + "}",
            plan, error) && plan.Entries().size() == 2 &&
            plan.Entries()[0].Kind == GenerationEntryKind::EditFile &&
            plan.Entries()[0].RelativePath.generic_string() == "CLI/src/A.cpp" &&
            plan.Entries()[0].ExpectedSourceFingerprint == hash &&
            plan.Entries()[1].RelativePath.generic_string() == "Tests/src/B.cpp",
            "guarded root-relative nested edits must emit only existing-file operations");
        for (const std::string path : {"../outside.cpp", "src/../outside.cpp", "/src/A.cpp",
            "src//A.cpp", "src/./A.cpp", "src/A.cpp/", "C:/A.cpp", "src/CON.cpp",
            "src/COM0.cpp", "src/A.cpp:stream", "src/ A.cpp", "src/A.cpp.",
            ".git/config", ".bootstrapforge/journals/A.cpp", "src/record.bfjournal",
            "src/.bf-journal-stage-1-2.tmp"})
            BootstrapForge::Tests::Require(!BuildPlan("generate { " + command(path) + "}",
                plan, error), "unsafe guarded nested path rejected: " + path);
        for (const auto& source : {
            "generate { " + command("src/A.cpp", false) + "}",
            std::string("generate { file(\"src/A.cpp\") {} }"),
            std::string("generate { remove file(\"src/A.cpp\") }"),
            "generate { folder(src) { " + command("nested/A.cpp") + "} }",
            "generate { " + command("src/A.cpp") + command("SRC/a.cpp") + "}",
            "generate { file(src) {} " + command("src/A.cpp") + "}",
            "generate { " + command("src/A.cpp") + "file(src) {} }"})
            BootstrapForge::Tests::Require(!BuildPlan(source, plan, error),
                "nested path privilege must not bypass existing operation or conflict rules");
    }

    void TestDeterministicPlan()
    {
        Application::Generation::GenerationPlan first;
        Application::Generation::GenerationPlan second;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(Z) {} branch(A) { folder(B) { file(z.cpp) file(a.cpp) } } }",
            first, error), "first plan should build");
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(A) { folder(B) { file(a.cpp) file(z.cpp) } } branch(Z) {} }",
            second, error), "second plan should build");
        BootstrapForge::Tests::Require(
            first.Entries().size() == second.Entries().size(),
            "equivalent trees should have the same operation count");
        for (std::size_t index = 0; index < first.Entries().size(); ++index)
        {
            BootstrapForge::Tests::Require(
                first.Entries()[index].RelativePath == second.Entries()[index].RelativePath &&
                    first.Entries()[index].Kind == second.Entries()[index].Kind,
                "equivalent trees should produce a deterministic sorted plan");
        }
    }

    void TestUnquotedSpacedNameIsPreserved()
    {
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(
            BuildPlan("generate { branch(My Branch) {} }", plan, error),
            "unquoted names containing spaces should parse");
        BootstrapForge::Tests::Require(
            plan.Entries().size() == 1 &&
                plan.Entries().front().RelativePath.generic_string() == "My Branch",
            "unquoted name characters and spacing should be preserved");

        Application::Generation::GenerationPlan keywordNames;
        BootstrapForge::Tests::Require(
            BuildPlan("generate { branch(edit) { folder(with) { file(content) } } }",
                keywordNames, error) &&
                keywordNames.Entries().back().RelativePath.generic_string() ==
                    "edit/with/content",
            "new edit keywords should remain valid names in existing declarations");
    }

    void TestUnderscoresAndMarkdownEscapeDiagnostic()
    {
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(
            BuildPlan(
                "generate { branch(.github) { folder(PULL_REQUEST_TEMPLATE) { file(feature_request.md) } } }",
                plan,
                error),
            "literal underscores should parse and plan: " + error);
        bool foundExpectedFile = false;
        for (const auto& entry : plan.Entries())
        {
            if (entry.RelativePath.generic_string() ==
                ".github/PULL_REQUEST_TEMPLATE/feature_request.md")
            {
                foundExpectedFile = true;
                break;
            }
        }
        BootstrapForge::Tests::Require(
            foundExpectedFile,
            "literal underscores should be preserved in generated paths");

        const std::string escapedSource =
            R"(generate { branch(.github) { folder(PULL\_REQUEST_TEMPLATE) {} } })";
        Architecture::Grammar::Grammar grammar;
        Architecture::Diagnostics::DiagnosticEngine diagnostics;
        Architecture::Parsing::GenerateCommandParser parser(
            grammar,
            diagnostics,
            escapedSource);
        const auto command = parser.Parse();
        BootstrapForge::Tests::Require(
            command == nullptr && diagnostics.HasErrors(),
            "Markdown-escaped underscores should be rejected before generation");
        BootstrapForge::Tests::Require(
            diagnostics.Diagnostics().Diagnostics().front().Message().find(
                "Write underscores literally") != std::string::npos,
            "escaped underscore diagnostics should explain the correction");
    }

    void TestDirectRootPathAndFileGeneration()
    {
        Application::Generation::GenerationPlan pathPlan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { folder(src) { folder(Engine) {} } }",
            pathPlan, error), "direct workspace-relative path should build");
        BootstrapForge::Tests::Require(
            pathPlan.Entries().size() == 2 &&
                pathPlan.Entries()[0].RelativePath.generic_string() == "src" &&
                pathPlan.Entries()[1].RelativePath.generic_string() == "src/Engine",
            "path mode should not add a synthetic branch directory");

        Application::Generation::GenerationPlan filePlan;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { file(CMakeLists.txt) = \"\"\"project(Example)\"\"\" }",
            filePlan, error), "a file directly in the workspace root should build");
        BootstrapForge::Tests::Require(
            filePlan.Entries().size() == 1 &&
                filePlan.Entries()[0].RelativePath.generic_string() == "CMakeLists.txt" &&
                filePlan.Entries()[0].Content == "project(Example)",
            "root file plan should preserve the path and content");

        TemporaryDirectory workspace;
        Infrastructure::Generation::GenerationExecutor executor;
        const auto pathReport = executor.Execute(
            pathPlan,
            workspace.Path(),
            {},
            [](const auto&, const std::string&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            });
        BootstrapForge::Tests::Require(
            !pathReport.Stopped &&
                std::filesystem::is_directory(workspace.Path() / "src" / "Engine"),
            "path plan should create the exact workspace-relative directory");

        const auto fileReport = executor.Execute(
            filePlan,
            workspace.Path(),
            {},
            [](const auto&, const std::string&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            });
        BootstrapForge::Tests::Require(
            !fileReport.Stopped &&
                ReadAll(workspace.Path() / "CMakeLists.txt") == "project(Example)",
            "file plan should create a file at the workspace root with exact content");

        Application::Generation::GenerationPlan emptyFilePlan;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { file(placeholder.hpp) }",
            emptyFilePlan, error), "empty placeholder file command should build");
        const auto emptyFileReport = executor.Execute(
            emptyFilePlan,
            workspace.Path(),
            {},
            [](const auto&, const std::string&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            });
        BootstrapForge::Tests::Require(
            !emptyFileReport.Stopped &&
                std::filesystem::exists(workspace.Path() / "placeholder.hpp") &&
                std::filesystem::file_size(workspace.Path() / "placeholder.hpp") == 0,
            "a file without contents should become an empty placeholder at the root");

        Application::Generation::GenerationPlan collisionPlan;
        BootstrapForge::Tests::Require(!BuildPlan(
            "generate { file(src) folder(src) {} }",
            collisionPlan, error),
            "a root file and directory cannot claim the same destination");
    }

    void TestCreateReuseAndPlaceholderContent()
    {
        TemporaryDirectory workspace;
        std::filesystem::create_directories(workspace.Path() / "ENGINE");

        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(Engine) { folder(src) { file(main.cpp) = \"\"\"int main() {}\"\"\" } } }",
            plan, error), "create plan should build");

        Infrastructure::Generation::GenerationExecutor executor;
        int failureCalls = 0;
        const auto report = executor.Execute(
            plan,
            workspace.Path(),
            [](const auto&, const auto&, const auto&)
            {
                return Infrastructure::Generation::CollisionDecision::Stop;
            },
            [&failureCalls](const auto&, const std::string&)
            {
                ++failureCalls;
                return Infrastructure::Generation::FailureDecision::Stop;
            });

        BootstrapForge::Tests::Require(!report.Stopped, "safe generation should complete");
        BootstrapForge::Tests::Require(failureCalls == 0, "no failure should require a decision");
        BootstrapForge::Tests::Require(
            std::filesystem::is_directory(workspace.Path() / "ENGINE" / "src"),
            "existing case-insensitive directories should be reused");
        BootstrapForge::Tests::Require(
            ReadAll(workspace.Path() / "ENGINE" / "src" / "main.cpp") == "int main() {}",
            "file content should be written exactly");
    }

    void TestCollisionPreviewSkipAndReplace()
    {
        TemporaryDirectory workspace;
        const auto existing = workspace.Path() / "ENGINE" / "SRC" / "main.cpp";
        WriteAll(existing, "old contents");

        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(engine) { subbranch(src) { file(MAIN.cpp) = \"\"\"new contents\"\"\" } } }",
            plan, error), "collision plan should build");

        Infrastructure::Generation::GenerationExecutor executor;
        bool previewed = false;
        auto skipped = executor.Execute(
            plan,
            workspace.Path(),
            [&previewed](const auto&, const std::string& oldValue, const std::string& newValue)
            {
                previewed = oldValue == "old contents" && newValue == "new contents";
                return Infrastructure::Generation::CollisionDecision::Skip;
            },
            [](const auto&, const std::string&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            });
        BootstrapForge::Tests::Require(previewed, "collision handler should receive both versions");
        BootstrapForge::Tests::Require(ReadAll(existing) == "old contents", "skip must preserve file bytes");

        {
            TemporaryDirectory freshWorkspace;
            WriteAll(
                freshWorkspace.Path() / "Existing" / "a.txt",
                "existing version");
            Application::Generation::GenerationPlan stopPlan;
            BootstrapForge::Tests::Require(BuildPlan(
                "generate { branch(Existing) { file(a.txt) = \"\"\"new version\"\"\" } branch(Later) {} }",
                stopPlan, error), "stop plan should build");
            const auto stopped = executor.Execute(
                stopPlan,
                freshWorkspace.Path(),
                [](const auto&, const std::string&, const std::string&)
                {
                    return Infrastructure::Generation::CollisionDecision::Stop;
                },
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                });
            BootstrapForge::Tests::Require(stopped.Stopped, "declining a collision should freeze the command");
            BootstrapForge::Tests::Require(
                !std::filesystem::exists(freshWorkspace.Path() / "Later"),
                "all collisions should be previewed before filesystem changes");
            BootstrapForge::Tests::Require(
                ReadAll(freshWorkspace.Path() / "Existing" / "a.txt") == "existing version",
                "declining should leave the colliding file unchanged");
        }

        auto replaced = executor.Execute(
            plan,
            workspace.Path(),
            [](const auto&, const std::string&, const std::string&)
            {
                return Infrastructure::Generation::CollisionDecision::Replace;
            },
            [](const auto&, const std::string&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            });
        BootstrapForge::Tests::Require(!replaced.Stopped, "confirmed replacement should complete");
        BootstrapForge::Tests::Require(ReadAll(existing) == "new contents", "confirmed change should replace exact case-insensitive collision");
    }

    void TestFailureRetrySkipAndStop()
    {
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(Blocked) {} branch(Survivor) {} }",
            plan, error), "failure plan should build");

        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "blocked", "blocking file");
            Infrastructure::Generation::GenerationExecutor executor;
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [](const auto&, const std::string& cause)
                {
                    BootstrapForge::Tests::Require(!cause.empty(), "skip decision should show failure cause");
                    return Infrastructure::Generation::FailureDecision::Skip;
                });
            BootstrapForge::Tests::Require(!report.Stopped, "skip should allow later operations to continue");
            BootstrapForge::Tests::Require(
                std::filesystem::is_directory(workspace.Path() / "Survivor"),
                "skip should continue with later plan entries");
            BootstrapForge::Tests::Require(
                !report.Steps.empty() && report.Steps.front().Skipped,
                "skipped failure should be recorded in the report");
        }

        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "blocked", "blocking file");
            Infrastructure::Generation::GenerationExecutor executor;
            int attempts = 0;
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [&attempts, &workspace](const auto&, const std::string& cause)
                {
                    BootstrapForge::Tests::Require(!cause.empty(), "failure should expose its cause");
                    if (++attempts == 1)
                    {
                        std::filesystem::remove(workspace.Path() / "blocked");
                        return Infrastructure::Generation::FailureDecision::Retry;
                    }
                    return Infrastructure::Generation::FailureDecision::Stop;
                });
            BootstrapForge::Tests::Require(!report.Stopped, "retry after fixing cause should continue");
            BootstrapForge::Tests::Require(std::filesystem::is_directory(workspace.Path() / "Blocked"), "retry should apply failed directory");
            BootstrapForge::Tests::Require(std::filesystem::is_directory(workspace.Path() / "Survivor"), "later operations should run after retry");
        }

        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "blocked", "blocking file");
            Infrastructure::Generation::GenerationExecutor executor;
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                });
            BootstrapForge::Tests::Require(report.Stopped, "stop decision should freeze remaining work");
            BootstrapForge::Tests::Require(!std::filesystem::exists(workspace.Path() / "Survivor"), "stop must not run later operations");
        }
    }

    void TestAddAndRemoveFileCommands()
    {
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(Engine) { subbranch(src) { "
            "add file(New.cpp) = \"\"\"int added = 1;\"\"\" "
            "remove file(Old.cpp) } } }",
            plan, error), "add/remove command should build: " + error);

        bool foundAdded = false;
        bool foundRemoved = false;
        for (const auto& entry : plan.Entries())
        {
            if (entry.RelativePath.generic_string() == "Engine/src/New.cpp")
            {
                foundAdded = entry.Kind ==
                        Application::Generation::GenerationEntryKind::File &&
                    entry.Content == std::optional<std::string>("int added = 1;");
            }
            if (entry.RelativePath.generic_string() == "Engine/src/Old.cpp")
            {
                foundRemoved = entry.Kind ==
                    Application::Generation::GenerationEntryKind::RemoveFile;
            }
        }
        BootstrapForge::Tests::Require(foundAdded, "add file should preserve the exact destination and content");
        BootstrapForge::Tests::Require(foundRemoved, "remove file should remain a distinct plan action");

        Application::Generation::GenerationPlan editable;
        editable.AddEntry({
            Application::Generation::GenerationEntryKind::File,
            "first.txt",
            std::string{},
            {}});
        editable.AddEntry({
            Application::Generation::GenerationEntryKind::File,
            "second.txt",
            std::string{},
            {}});
        BootstrapForge::Tests::Require(
            editable.RemoveEntry(0) && editable.Entries().size() == 1 &&
                editable.Entries().front().RelativePath == "second.txt",
            "preview edits should be able to remove a selected file operation from the plan");
        BootstrapForge::Tests::Require(
            !editable.RemoveEntry(1),
            "removing an out-of-range plan row should be rejected");
    }

    void TestRemoveFilePreviewConfirmationAndStaleProtection()
    {
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(
            "generate { branch(Data) { folder(Reports) { "
            "remove file(Old.txt) } } branch(Later) {} }",
            plan, error), "removal plan should build: " + error);

        Infrastructure::Generation::GenerationExecutor executor;
        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Data" / "Reports" / "Old.txt";
            WriteAll(target, "review these contents");
            bool previewed = false;
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                },
                [&previewed](const auto& path, const std::string& contents)
                {
                    previewed = path.generic_string() == "Data/Reports/Old.txt" &&
                        contents == "review these contents";
                    return Infrastructure::Generation::RemovalDecision::Delete;
                });
            BootstrapForge::Tests::Require(previewed, "removal confirmation must receive the existing path and contents");
            BootstrapForge::Tests::Require(!report.Stopped, "confirmed removal should complete");
            BootstrapForge::Tests::Require(!std::filesystem::exists(target), "confirmed removal should delete only the selected file");
            BootstrapForge::Tests::Require(
                std::filesystem::is_directory(workspace.Path() / "Later"),
                "later planned operations should proceed after a confirmed removal");
        }

        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Data" / "Reports" / "Old.txt";
            WriteAll(target, "keep me");
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                },
                [](const auto&, const std::string& contents)
                {
                    BootstrapForge::Tests::Require(contents == "keep me", "skip preview should receive current bytes");
                    return Infrastructure::Generation::RemovalDecision::Skip;
                });
            BootstrapForge::Tests::Require(!report.Stopped, "keeping a file should skip its removal and continue");
            BootstrapForge::Tests::Require(ReadAll(target) == "keep me", "declined removal must preserve existing content");
            BootstrapForge::Tests::Require(
                std::filesystem::is_directory(workspace.Path() / "Later"),
                "a skipped removal should not block later operations");
        }

        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Data" / "Reports" / "Old.txt";
            WriteAll(target, "stop before applying");
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                },
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::RemovalDecision::Stop;
                });
            BootstrapForge::Tests::Require(report.Stopped, "declining a removal should freeze the plan");
            BootstrapForge::Tests::Require(ReadAll(target) == "stop before applying", "declining must leave the target unchanged");
            BootstrapForge::Tests::Require(
                !std::filesystem::exists(workspace.Path() / "Later"),
                "declining during removal preflight should prevent all planned changes");
        }

        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan stalePlan;
            BootstrapForge::Tests::Require(BuildPlan(
                "generate { remove file(AOld.txt) branch(ZLater) {} }",
                stalePlan, error), "root stale-removal plan should build");
            const auto staleTarget = workspace.Path() / "AOld.txt";
            WriteAll(staleTarget, "before preview");
            const auto report = executor.Execute(
                stalePlan,
                workspace.Path(),
                {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                },
                [&staleTarget](const auto&, const std::string&)
                {
                    WriteAll(staleTarget, "changed after preview");
                    return Infrastructure::Generation::RemovalDecision::Delete;
                });
            BootstrapForge::Tests::Require(report.Stopped, "a changed file should freeze removal after preview");
            BootstrapForge::Tests::Require(
                ReadAll(staleTarget) == "changed after preview",
                "stale approval must not delete newly changed file contents");
            BootstrapForge::Tests::Require(
                !std::filesystem::exists(workspace.Path() / "ZLater"),
                "stale removal approval should stop later filesystem actions");
        }

        {
            TemporaryDirectory workspace;
            const auto report = executor.Execute(
                plan,
                workspace.Path(),
                {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                },
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::RemovalDecision::Delete;
                });
            BootstrapForge::Tests::Require(report.Stopped, "a missing removal target should stop before changing the workspace");
            BootstrapForge::Tests::Require(
                std::any_of(report.Steps.cbegin(), report.Steps.cend(), [](const auto& step)
                {
                    return step.RelativePath.generic_string() ==
                            "Data/Reports/Old.txt" && !step.Succeeded && !step.Skipped &&
                            step.Detail.find("does not exist") != std::string::npos;
                }),
                "a missing target should be visibly reported as a failure");
            BootstrapForge::Tests::Require(
                std::filesystem::is_empty(workspace.Path()),
                "missing-target preflight must not create context directories or other paths");
        }
    }
    void TestTargetedEditOperationCompositionAndApproval()
    {
        TemporaryDirectory workspace;
        const auto target = workspace.Path() / "Main.cpp";
        WriteAll(target, "alpha end");
        const std::string source = R"bf(generate {
  edit file(Main.cpp) {
    replace = """alpha""" with = """beta"""
    insert before = """beta""" content = """<"""
    insert after = """beta""" content = """>"""
    remove text = """<beta>"""
  }
})bf";
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(
            BuildPlan(source, plan, error),
            "all four edit forms should parse and plan: " + error);
        BootstrapForge::Tests::Require(plan.Entries().size() == 1 &&
            plan.Entries().front().Kind ==
                Application::Generation::GenerationEntryKind::EditFile &&
            plan.Entries().front().Edits.size() == 4,
            "an edit block should remain one logical edit_file operation");

        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        BootstrapForge::Tests::Require(preview.Entries.size() == 1 &&
            preview.Entries.front().Action ==
                Infrastructure::Generation::GenerationPreviewAction::EditFileAction &&
            preview.Entries.front().ProposedContent ==
                std::optional<std::string>(" end"),
            "declarations should apply sequentially to an in-memory candidate");
        BootstrapForge::Tests::Require(
            preview.Entries.front().EditMatches.size() == 4 &&
                preview.Entries.front().EditMatches[0].MatchedByteOffsets ==
                    std::vector<std::size_t>{0} &&
                preview.Entries.front().EditMatches[2].MatchedByteOffsets ==
                    std::vector<std::size_t>{1} &&
                preview.Entries.front().EditMatches[3].MatchedByteOffsets ==
                    std::vector<std::size_t>{0},
            "preview should report byte offsets against each preceding candidate");
        BootstrapForge::Tests::Require(ReadAll(target) == "alpha end",
            "preview should leave the source file unchanged");

        bool replacementApproved = false;
        const auto applied = executor.Execute(
            plan,
            workspace.Path(),
            [&replacementApproved](const auto&, const std::string& original,
                const std::string& proposed)
            {
                replacementApproved = original == "alpha end" && proposed == " end";
                return Infrastructure::Generation::CollisionDecision::Replace;
            },
            [](const auto&, const std::string&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            },
            {},
            &preview);
        BootstrapForge::Tests::Require(replacementApproved && !applied.Stopped &&
            ReadAll(target) == " end",
            "explicit replacement approval should apply the complete candidate");
    }

    void TestTargetedEditRejectionsAndRollback()
    {
        const auto runPreview = [](std::string_view initial,
            std::string_view declaration, std::string_view code)
        {
            TemporaryDirectory workspace;
            if (!initial.empty())
            {
                WriteAll(workspace.Path() / "Target.cpp", std::string(initial));
            }
            const std::string source = "generate { edit file(Target.cpp) { " +
                std::string(declaration) + " } }";
            Application::Generation::GenerationPlan plan;
            std::string error;
            BootstrapForge::Tests::Require(BuildPlan(source, plan, error),
                "rejection case should produce a syntactic plan: " + error);
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            BootstrapForge::Tests::Require(preview.Entries.size() == 1 &&
                preview.Entries.front().Action ==
                    Infrastructure::Generation::GenerationPreviewAction::Conflict &&
                preview.Entries.front().DiagnosticCode == code,
                "edit preview should return the expected deterministic rejection code");
            BootstrapForge::Tests::Require(!preview.Entries.front().ProposedContent,
                "a failed edit block must not expose a partial candidate");
            return preview.Entries.front();
        };

        const auto noMatch = runPreview("original",
            R"bf(replace = """absent""" with = """new""")bf",
            "NO_MATCHING_FRAGMENT");
        BootstrapForge::Tests::Require(noMatch.EditMatches.front().MatchCount == 0,
            "zero-match diagnostics should retain a zero count");

        const auto ambiguous = runPreview("x x",
            R"bf(replace = """x""" with = """y""")bf",
            "AMBIGUOUS_MATCHING_FRAGMENT");
        BootstrapForge::Tests::Require(ambiguous.EditMatches.front().MatchCount == 2 &&
            ambiguous.EditMatches.front().MatchedByteOffsets ==
                std::vector<std::size_t>{0, 2},
            "ambiguous matches should report actual counts and locations");

        const auto empty = runPreview("anything",
            R"bf(replace = """""" with = """new""")bf",
            "EMPTY_SEARCH_FRAGMENT");
        BootstrapForge::Tests::Require(empty.EditMatches.front().MatchCount == 0,
            "an empty anchor should be rejected before searching");

        const auto missing = runPreview("",
            R"bf(remove text = """unused""")bf",
            "EDIT_TARGET_MISSING");
        BootstrapForge::Tests::Require(missing.DestinationState ==
            Infrastructure::Generation::GenerationDestinationState::Missing,
            "a missing edit target should have an explicit missing state");

        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Target.cpp";
            WriteAll(target, std::string("a\0b", 3));
            Application::Generation::GenerationPlan plan;
            std::string error;
            BootstrapForge::Tests::Require(BuildPlan(
                R"bf(generate { edit file(Target.cpp) { replace = """a""" with = """x""" } })bf",
                plan, error), "binary rejection plan should parse");
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            BootstrapForge::Tests::Require(preview.Entries.front().DiagnosticCode ==
                "BINARY_FILE_NOT_SUPPORTED" && ReadAll(target) == std::string("a\0b", 3),
                "binary target files should be rejected without changing bytes");
        }

        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Target.cpp";
            WriteAll(target, std::string("\xff\xfe", 2) + std::string(12, '\0'));
            Application::Generation::GenerationPlan plan;
            std::string error;
            BootstrapForge::Tests::Require(BuildPlan(
                R"bf(generate { edit file(Target.cpp) { remove text = """x""" } })bf",
                plan, error), "encoding rejection plan should parse");
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            BootstrapForge::Tests::Require(preview.Entries.front().DiagnosticCode ==
                "UNSUPPORTED_FILE_ENCODING",
                "UTF-16 input should be rejected as an unsupported encoding");
        }

#if defined(_WIN32)
        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Target.cpp";
            WriteAll(target, "before");
            Application::Generation::GenerationPlan plan;
            std::string error;
            BootstrapForge::Tests::Require(BuildPlan(
                R"bf(generate { edit file(Target.cpp) { replace = """before""" with = """after""" } })bf",
                plan, error), "unreadable-target plan should parse");
            HANDLE lock = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            BootstrapForge::Tests::Require(lock != INVALID_HANDLE_VALUE,
                "test should acquire an exclusive handle to simulate an unreadable file");
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            const bool rejectedUnreadable = preview.Entries.size() == 1 &&
                preview.Entries.front().Action ==
                    Infrastructure::Generation::GenerationPreviewAction::Conflict &&
                preview.Entries.front().DiagnosticCode == "EDIT_TARGET_UNREADABLE" &&
                preview.Entries.front().DestinationState ==
                    Infrastructure::Generation::GenerationDestinationState::Unreadable;
            CloseHandle(lock);
            BootstrapForge::Tests::Require(rejectedUnreadable &&
                ReadAll(target) == "before",
                "an unreadable edit target should be rejected without changing bytes");
        }
#endif

        {
            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnostics;
            Architecture::Parsing::GenerateCommandParser parser(
                grammar, diagnostics,
                R"bf(generate { edit file(A.cpp) { replace = """x""" } })bf");
            const auto command = parser.Parse();
            BootstrapForge::Tests::Require(!command &&
                diagnostics.Diagnostics().Diagnostics().front().Code() ==
                    "INVALID_EDIT_DECLARATION",
                "incomplete editing grammar should have a structured parser diagnostic");
        }

        {
            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnostics;
            Architecture::Parsing::GenerateCommandParser parser(
                grammar, diagnostics,
                R"bf(generate { file(A.cpp) edit file(A.cpp) { remove text = """x""" } })bf");
            const auto command = parser.Parse();
            Application::Generation::GenerationPlanner planner;
            const auto plan = command ? planner.Build(*command, diagnostics) : std::nullopt;
            BootstrapForge::Tests::Require(!plan &&
                diagnostics.Diagnostics().Diagnostics().back().Code() ==
                    "CONFLICTING_DESTINATION_OPERATIONS" &&
                diagnostics.Diagnostics().Diagnostics().back().Path() ==
                    std::optional<std::string>("A.cpp"),
                "separate operations targeting the same destination should be rejected");
        }

        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "Target.cpp", "keep me");
            const std::string source = R"bf(generate {
  folder(NewFolder) {}
  edit file(Target.cpp) { replace = """missing""" with = """changed""" }
})bf";
            Application::Generation::GenerationPlan plan;
            std::string error;
            BootstrapForge::Tests::Require(BuildPlan(source, plan, error),
                "rollback plan should build: " + error);
            Infrastructure::Generation::GenerationExecutor executor;
            const auto preview = executor.Preview(plan, workspace.Path());
            const auto report = executor.Execute(
                plan, workspace.Path(), {},
                [](const auto&, const std::string&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                }, {}, &preview);
            BootstrapForge::Tests::Require(report.Stopped &&
                !std::filesystem::exists(workspace.Path() / "NewFolder") &&
                ReadAll(workspace.Path() / "Target.cpp") == "keep me",
                "a failed declaration must not publish a candidate or create earlier paths");
        }
    }

    void TestTargetedEditBytePreservationAndLineEndings()
    {
        TemporaryDirectory workspace;
        const auto target = workspace.Path() / "Gravity.cpp";
        const std::string bom = "\xef\xbb\xbf";
        const std::string original = bom +
            "// header stays\r\nconstexpr double G = 6.67e-11;\r\n// no final newline";
        WriteAll(target, original);
        const std::string oldSnippet = "constexpr double G = 6.67e-11;\r\n";
        const std::string newSnippet = "constexpr double G = 6.67430e-11;\r\n";
        const std::string source = "generate { edit file(Gravity.cpp) { replace = \"\"\"" +
            oldSnippet + "\"\"\" with = \"\"\"" + newSnippet + "\"\"\" } }";
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(source, plan, error),
            "CRLF edit should parse: " + error);
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        BootstrapForge::Tests::Require(preview.Entries.front().Action ==
            Infrastructure::Generation::GenerationPreviewAction::EditFileAction,
            "an exact CRLF snippet should match a CRLF destination");
        const auto applied = executor.Execute(
            plan, workspace.Path(), [](const auto&, const auto&, const auto&)
            {
                return Infrastructure::Generation::CollisionDecision::Replace;
            }, [](const auto&, const auto&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            }, {}, &preview);
        const std::string expected = bom +
            "// header stays\r\nconstexpr double G = 6.67430e-11;\r\n// no final newline";
        BootstrapForge::Tests::Require(!applied.Stopped && ReadAll(target) == expected,
            "editing should preserve the UTF-8 BOM, CRLF, surrounding bytes, and final-newline state");

        TemporaryDirectory lfWorkspace;
        const auto lfTarget = lfWorkspace.Path() / "NoFinalNewline.cpp";
        WriteAll(lfTarget, "before\nvalue = 1;\nafter");
        Application::Generation::GenerationPlan lfPlan;
        BootstrapForge::Tests::Require(BuildPlan(
            R"bf(generate { edit file(NoFinalNewline.cpp) { replace = """value = 1;""" with = """value = 2;""" } })bf",
            lfPlan, error), "LF plan should parse");
        const auto lfPreview = executor.Preview(lfPlan, lfWorkspace.Path());
        const auto lfApplied = executor.Execute(
            lfPlan, lfWorkspace.Path(), [](const auto&, const auto&, const auto&)
            {
                return Infrastructure::Generation::CollisionDecision::Replace;
            }, [](const auto&, const auto&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            }, {}, &lfPreview);
        BootstrapForge::Tests::Require(!lfApplied.Stopped &&
            ReadAll(lfTarget) == "before\nvalue = 2;\nafter",
            "LF files should retain all untouched bytes and no final newline");

        TemporaryDirectory mismatchWorkspace;
        WriteAll(mismatchWorkspace.Path() / "Target.cpp", "before\r\nanchor\r\nafter");
        const std::string lfSearch = "\nanchor\n";
        const std::string mismatchCommand =
            "generate { edit file(Target.cpp) { replace = \"\"\"" + lfSearch +
            "\"\"\" with = \"\"\"new\"\"\" } }";
        Application::Generation::GenerationPlan mismatchPlan;
        BootstrapForge::Tests::Require(BuildPlan(mismatchCommand, mismatchPlan, error),
            "line-ending mismatch plan should parse");
        const auto mismatch = executor.Preview(mismatchPlan, mismatchWorkspace.Path());
        BootstrapForge::Tests::Require(mismatch.Entries.front().DiagnosticCode ==
            "NO_MATCHING_FRAGMENT" &&
            ReadAll(mismatchWorkspace.Path() / "Target.cpp") == "before\r\nanchor\r\nafter",
            "LF snippets must not silently normalize CRLF destination bytes");
    }

    void TestTargetedEditStaleOriginalProtection()
    {
        const std::string source =
            R"bf(generate { edit file(Target.cpp) { replace = """before""" with = """after""" } })bf";
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(source, plan, error),
            "stale edit plan should build: " + error);
        Infrastructure::Generation::GenerationExecutor executor;

        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Target.cpp";
            WriteAll(target, "before");
            const auto preview = executor.Preview(plan, workspace.Path());
            WriteAll(target, "changed before execution");
            bool approvalRequested = false;
            const auto report = executor.Execute(
                plan, workspace.Path(), [&approvalRequested](const auto&, const auto&, const auto&)
                {
                    approvalRequested = true;
                    return Infrastructure::Generation::CollisionDecision::Replace;
                }, [](const auto&, const auto&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                }, {}, &preview);
            BootstrapForge::Tests::Require(report.Stopped && !approvalRequested &&
                report.Steps.front().DiagnosticCode == "STALE_ORIGINAL_CONTENT" &&
                ReadAll(target) == "changed before execution",
                "changed original bytes should be rejected before replacement approval");
        }

        {
            TemporaryDirectory workspace;
            const auto target = workspace.Path() / "Target.cpp";
            WriteAll(target, "before");
            const auto preview = executor.Preview(plan, workspace.Path());
            const auto report = executor.Execute(
                plan, workspace.Path(), [&target](const auto&, const auto&, const auto&)
                {
                    WriteAll(target, "changed during approval");
                    return Infrastructure::Generation::CollisionDecision::Replace;
                }, [](const auto&, const auto&)
                {
                    return Infrastructure::Generation::FailureDecision::Stop;
                }, {}, &preview);
            BootstrapForge::Tests::Require(report.Stopped &&
                report.Steps.front().DiagnosticCode == "STALE_ORIGINAL_CONTENT" &&
                ReadAll(target) == "changed during approval",
                "changes after approval should be caught before writing");
        }
    }

    void TestReadOnlyEditBatchPreparation()
    {
        TemporaryDirectory workspace;
        const std::string bom("\xef\xbb\xbf", 3);
        const std::string originalA = bom + "before A\r\nanchor A\r\n";
        const std::string proposedA = bom + "before A\r\nupdated A\r\n";
        const std::string originalB = "before B\nanchor B\n";
        const std::string proposedB = "before B\nupdated B\n";
        WriteAll(workspace.Path() / "A.hpp", originalA);
        WriteAll(workspace.Path() / "B.cpp", originalB);

        const std::string command =
            "generate { edit file(A.hpp) expect blake3 = \"" +
            RawFingerprint(originalA) +
            "\" { replace = \"\"\"anchor A\"\"\" with = \"\"\"updated A\"\"\" } "
            "edit file(B.cpp) { replace = \"\"\"anchor B\"\"\" with = \"\"\"updated B\"\"\" } }";
        Application::Generation::GenerationPlan plan;
        std::string error;
        BootstrapForge::Tests::Require(BuildPlan(command, plan, error),
            "multi-file edit batch should parse and plan: " + error);

        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, workspace.Path());
        BootstrapForge::Tests::Require(preview.WorkspaceValid &&
            !preview.HasConflicts() && preview.Entries.size() == 2,
            "multi-file edit fixture should produce a valid conflict-free preview");

        const std::size_t retainedBytes = originalA.size() + proposedA.size() +
            originalB.size() + proposedB.size();
        const auto preparation = executor.PrepareEditBatch(
            plan, preview, retainedBytes);
        BootstrapForge::Tests::Require(preparation.Ready && !preparation.Failure &&
            preparation.Files.size() == 2 &&
            preparation.RetainedSnapshotBytes == retainedBytes &&
            preparation.SnapshotByteLimit == retainedBytes,
            "preparation should return a ready ordered batch within its exact retained-byte budget");
        BootstrapForge::Tests::Require(
            preparation.Files[0].RelativePath == plan.Entries()[0].RelativePath &&
            preparation.Files[0].OriginalContent == originalA &&
            preparation.Files[0].ProposedContent == proposedA &&
            preparation.Files[0].OriginalBlake3 == RawFingerprint(originalA) &&
            preparation.Files[0].ProposedBlake3 == RawFingerprint(proposedA) &&
            preparation.Files[1].RelativePath == plan.Entries()[1].RelativePath &&
            preparation.Files[1].OriginalContent == originalB &&
            preparation.Files[1].ProposedContent == proposedB &&
            preparation.Files[1].OriginalBlake3 == RawFingerprint(originalB) &&
            preparation.Files[1].ProposedBlake3 == RawFingerprint(proposedB),
            "snapshots and fingerprints should preserve raw BOM, LF, and CRLF bytes in plan order");

        const auto repeated = executor.PrepareEditBatch(plan, preview, retainedBytes);
        BootstrapForge::Tests::Require(repeated.Ready &&
            repeated.Files.size() == preparation.Files.size() &&
            repeated.Files[0].RelativePath == preparation.Files[0].RelativePath &&
            repeated.Files[0].OriginalBlake3 == preparation.Files[0].OriginalBlake3 &&
            repeated.Files[1].RelativePath == preparation.Files[1].RelativePath &&
            repeated.Files[1].ProposedBlake3 == preparation.Files[1].ProposedBlake3,
            "repeated preparation from the same plan and preview should be deterministic");

        const auto limited = executor.PrepareEditBatch(
            plan, preview, retainedBytes - 1);
        BootstrapForge::Tests::Require(!limited.Ready && limited.Failure &&
            limited.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::SnapshotByteLimitExceeded &&
            limited.Files.empty() && limited.RetainedSnapshotBytes == 0,
            "an insufficient snapshot budget should fail before retaining any file bytes");

        auto countMismatch = preview;
        countMismatch.Entries.pop_back();
        const auto countFailure = executor.PrepareEditBatch(
            plan, countMismatch, retainedBytes);
        BootstrapForge::Tests::Require(!countFailure.Ready && countFailure.Failure &&
            countFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::EntryCountMismatch,
            "plan and preview entry count mismatch should fail closed");

        auto pathMismatch = preview;
        pathMismatch.Entries[0].RelativePath = "other.hpp";
        const auto pathFailure = executor.PrepareEditBatch(
            plan, pathMismatch, retainedBytes);
        BootstrapForge::Tests::Require(!pathFailure.Ready && pathFailure.Failure &&
            pathFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::EntryPathMismatch,
            "plan and preview path correspondence should be checked at each ordered index");

        auto actionMismatch = preview;
        actionMismatch.Entries[0].Action =
            Infrastructure::Generation::GenerationPreviewAction::ReplaceFileAction;
        const auto actionFailure = executor.PrepareEditBatch(
            plan, actionMismatch, retainedBytes);
        BootstrapForge::Tests::Require(!actionFailure.Ready && actionFailure.Failure &&
            actionFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::EntryActionMismatch,
            "a preview action inconsistent with a targeted edit should fail closed");

        auto sourceMismatch = preview;
        sourceMismatch.Entries[0].ObservedSourceFingerprint = std::string(64, '0');
        const auto sourceFailure = executor.PrepareEditBatch(
            plan, sourceMismatch, retainedBytes);
        BootstrapForge::Tests::Require(!sourceFailure.Ready && sourceFailure.Failure &&
            sourceFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::SourcePreconditionMismatch,
            "source precondition observations must agree with the plan and original raw bytes");

        // Same paths, operation kinds and source hash, but different edit content.
        auto changedEditEntries = plan.Entries();
        changedEditEntries[0].Edits[0].Content = "different A";
        Application::Generation::GenerationPlan changedEditPlan(
            std::move(changedEditEntries));
        const auto changedEditFailure = executor.PrepareEditBatch(
            changedEditPlan, preview, retainedBytes);
        BootstrapForge::Tests::Require(!changedEditFailure.Ready &&
            changedEditFailure.Failure && changedEditFailure.Files.empty() &&
            changedEditFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::EditContentMismatch,
            "a preview from different edit declarations must not prepare a batch");

        auto forgedPreview = preview;
        forgedPreview.Entries[1].ProposedContent = std::string(proposedB.size(), 'x');
        const auto forgedFailure = executor.PrepareEditBatch(
            plan, forgedPreview, retainedBytes);
        BootstrapForge::Tests::Require(!forgedFailure.Ready &&
            forgedFailure.Failure && forgedFailure.Files.empty() &&
            forgedFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::EditContentMismatch,
            "altered proposed bytes must not prepare a batch");

        // A valid preview can have small final snapshots but a large
        // intermediate candidate; replay must stop before allocating it.
        auto expandingEntries = plan.Entries();
        auto expansion = expandingEntries[0].Edits[0];
        expansion.Content = std::string(retainedBytes + 1, 'z');
        auto contraction = expansion;
        contraction.Search = expansion.Content;
        contraction.Content = expandingEntries[0].Edits[0].Content;
        expandingEntries[0].Edits = {expansion, contraction};
        Application::Generation::GenerationPlan expandingPlan(
            std::move(expandingEntries));
        const auto expandingPreview = executor.Preview(
            expandingPlan, workspace.Path());
        BootstrapForge::Tests::Require(!expandingPreview.HasConflicts() &&
            expandingPreview.Entries[0].ProposedContent ==
                preview.Entries[0].ProposedContent,
            "intermediate-expansion fixture should produce the same final bytes");
        const auto expansionFailure = executor.PrepareEditBatch(
            expandingPlan, expandingPreview, retainedBytes);
        BootstrapForge::Tests::Require(!expansionFailure.Ready &&
            expansionFailure.Failure && expansionFailure.Files.empty() &&
            expansionFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::SnapshotByteLimitExceeded,
            "replay must bound intermediate edit candidate bytes");

        auto duplicateEntries = plan.Entries();
        duplicateEntries[1].RelativePath = duplicateEntries[0].RelativePath;
        Application::Generation::GenerationPlan duplicatePlan(
            std::move(duplicateEntries));
        auto duplicatePreview = preview;
        duplicatePreview.Entries[1].RelativePath =
            duplicatePreview.Entries[0].RelativePath;
        const auto duplicateFailure = executor.PrepareEditBatch(
            duplicatePlan, duplicatePreview, retainedBytes);
        BootstrapForge::Tests::Require(!duplicateFailure.Ready && duplicateFailure.Failure &&
            duplicateFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::DuplicateDestination,
            "case-insensitive normalized duplicate destinations should be rejected");

        auto badPreconditionEntries = plan.Entries();
        badPreconditionEntries[0].ExpectedSourceFingerprint = std::string(64, '0');
        Application::Generation::GenerationPlan badPreconditionPlan(
            std::move(badPreconditionEntries));
        const auto blockedPreview = executor.Preview(
            badPreconditionPlan, workspace.Path());
        const auto blockedFailure = executor.PrepareEditBatch(
            badPreconditionPlan, blockedPreview, retainedBytes);
        BootstrapForge::Tests::Require(!blockedFailure.Ready && blockedFailure.Failure &&
            blockedFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::BlockedPreview,
            "a source-precondition-mismatched preview must never produce prepared snapshots");

        Application::Generation::GenerationPlan unsupportedPlan;
        unsupportedPlan.AddEntry({
            Application::Generation::GenerationEntryKind::File,
            "New.txt", std::string("new"), {}, {}, {}});
        const auto unsupportedPreview = executor.Preview(
            unsupportedPlan, workspace.Path());
        const auto unsupportedFailure = executor.PrepareEditBatch(
            unsupportedPlan, unsupportedPreview, retainedBytes);
        BootstrapForge::Tests::Require(!unsupportedFailure.Ready && unsupportedFailure.Failure &&
            unsupportedFailure.Failure->Code ==
                Infrastructure::Generation::GenerationEditPreparationErrorCode::UnsupportedOperation,
            "file creation must remain outside the edit-only preparation scope");

        BootstrapForge::Tests::Require(
            ReadAll(workspace.Path() / "A.hpp") == originalA &&
            ReadAll(workspace.Path() / "B.cpp") == originalB &&
            !std::filesystem::exists(workspace.Path() / "New.txt"),
            "preparation success and every tested failure path must leave the workspace unchanged");
    }

    void TestCoordinatedEditBatchExecution()
    {
        const std::string bom("\xef\xbb\xbf", 3);
        const std::string originalA = bom + "before A\r\nanchor A\r\n";
        const std::string proposedA = bom + "before A\r\nupdated A\r\n";
        const std::string originalB = "before B\nanchor B\n";
        const std::string proposedB = "before B\nupdated B\n";
        const std::size_t snapshotLimit = originalA.size() + proposedA.size() +
            originalB.size() + proposedB.size();

        Infrastructure::Generation::GenerationExecutor executor;
        const auto makeBatch = [&](const std::filesystem::path& root,
            Application::Generation::GenerationPlan& plan,
            Infrastructure::Generation::GenerationPreviewReport& preview)
        {
            WriteAll(root / "A.hpp", originalA);
            WriteAll(root / "B.cpp", originalB);
            const std::string command =
                "generate { edit file(A.hpp) expect blake3 = \"" +
                RawFingerprint(originalA) +
                "\" { replace = \"\"\"anchor A\"\"\" with = \"\"\"updated A\"\"\" } "
                "edit file(B.cpp) { replace = \"\"\"anchor B\"\"\" with = \"\"\"updated B\"\"\" } }";
            std::string error;
            BootstrapForge::Tests::Require(BuildPlan(command, plan, error),
                "coordinated batch fixture should parse and plan: " + error);
            preview = executor.Preview(plan, root);
            BootstrapForge::Tests::Require(preview.WorkspaceValid &&
                !preview.HasConflicts() && preview.Entries.size() == 2,
                "coordinated batch fixture should produce a valid preview");
        };

        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "outside.txt", "untouched");
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            std::size_t approvedFiles = 0;
            const auto report = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [&](const auto& root, const auto& files)
                {
                    return root == std::filesystem::canonical(workspace.Path()) &&
                        files.size() == 2;
                },
                [&](const auto&, const auto&, const auto&)
                {
                    ++approvedFiles;
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            BootstrapForge::Tests::Require(report.Completed && !report.Stopped &&
                !report.Partial && report.WorkspaceChanged && approvedFiles == 2 &&
                report.Steps.size() == 2 &&
                report.Steps[0].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::Completed &&
                report.Steps[1].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::Completed &&
                report.Steps[0].Changed && report.Steps[1].Changed,
                "explicitly approved two-file batch should complete and report both mutations");
            BootstrapForge::Tests::Require(
                ReadAll(workspace.Path() / "A.hpp") == proposedA &&
                ReadAll(workspace.Path() / "B.cpp") == proposedB &&
                ReadAll(workspace.Path() / "outside.txt") == "untouched",
                "successful batch should preserve BOM/LF/CRLF bytes and leave outside paths unchanged");
        }

        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            WriteAll(workspace.Path() / "B.cpp", "external source change before approval");
            bool approvalCalled = false;
            const auto staleBeforeApproval = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [&](const auto&, const auto&) { approvalCalled = true; return true; },
                [&](const auto&, const auto&, const auto&)
                {
                    approvalCalled = true;
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            BootstrapForge::Tests::Require(staleBeforeApproval.Stopped &&
                !staleBeforeApproval.WorkspaceChanged && !approvalCalled &&
                staleBeforeApproval.Steps[1].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::Failed &&
                staleBeforeApproval.Steps[1].DiagnosticCode == "STALE_ORIGINAL_CONTENT" &&
                ReadAll(workspace.Path() / "A.hpp") == originalA,
                "a source stale before execution must fail before prompting or writing any batch file");
        }

        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            std::size_t approvalCount = 0;
            const auto report = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [](const auto&, const auto&) { return true; },
                [&](const auto&, const auto&, const auto&)
                {
                    return ++approvalCount == 1
                        ? Infrastructure::Generation::CollisionDecision::Replace
                        : Infrastructure::Generation::CollisionDecision::Stop;
                });
            BootstrapForge::Tests::Require(report.Stopped && !report.Completed &&
                !report.WorkspaceChanged && !report.Partial && approvalCount == 2 &&
                report.Steps[0].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::NotExecuted &&
                report.Steps[1].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::NotExecuted &&
                report.Steps[1].DiagnosticCode == "APPROVAL_DENIED" &&
                ReadAll(workspace.Path() / "A.hpp") == originalA &&
                ReadAll(workspace.Path() / "B.cpp") == originalB,
                "refusing the second file approval must stop the batch before every write");
        }

        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            const auto missingApproval = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit, {}, {});
            BootstrapForge::Tests::Require(missingApproval.Stopped &&
                missingApproval.DiagnosticCode == "APPROVAL_REQUIRED" &&
                !missingApproval.WorkspaceChanged &&
                missingApproval.Steps[0].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::NotExecuted &&
                ReadAll(workspace.Path() / "A.hpp") == originalA &&
                ReadAll(workspace.Path() / "B.cpp") == originalB,
                "missing batch or per-file approval callbacks must never auto-approve");
        }

        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            bool fileApprovalCalled = false;
            const auto batchDenied = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [](const auto&, const auto&) { return false; },
                [&](const auto&, const auto&, const auto&)
                {
                    fileApprovalCalled = true;
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            BootstrapForge::Tests::Require(batchDenied.Stopped &&
                batchDenied.DiagnosticCode == "BATCH_APPROVAL_DENIED" &&
                !fileApprovalCalled && !batchDenied.WorkspaceChanged &&
                ReadAll(workspace.Path() / "A.hpp") == originalA &&
                ReadAll(workspace.Path() / "B.cpp") == originalB,
                "batch authorization denial must stop before per-file approval and writes");
        }

        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            std::size_t approvalCount = 0;
            const auto report = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [](const auto&, const auto&) { return true; },
                [&](const auto&, const auto&, const auto&)
                {
                    if (++approvalCount == 1)
                    {
                        WriteAll(workspace.Path() / "B.cpp", "external source change");
                    }
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            BootstrapForge::Tests::Require(report.Stopped && !report.WorkspaceChanged &&
                approvalCount == 2 &&
                report.Steps[0].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::NotExecuted &&
                report.Steps[1].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::Failed &&
                report.Steps[1].DiagnosticCode == "STALE_ORIGINAL_CONTENT" &&
                ReadAll(workspace.Path() / "A.hpp") == originalA &&
                ReadAll(workspace.Path() / "B.cpp") == "external source change",
                "a source changed during approval must be caught before the batch begins writing");
        }

        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "outside.txt", "untouched");
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            auto forgedPreview = preview;
            forgedPreview.Entries[1].ProposedContent = std::string(proposedB.size(), 'x');
            bool approvalCalled = false;
            const auto report = executor.ExecuteEditBatch(
                plan, forgedPreview, workspace.Path(), snapshotLimit,
                [&](const auto&, const auto&) { approvalCalled = true; return true; },
                [&](const auto&, const auto&, const auto&)
                {
                    approvalCalled = true;
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            BootstrapForge::Tests::Require(report.Stopped && !report.WorkspaceChanged &&
                report.PreparationFailure && !approvalCalled &&
                report.PreparationFailure->Code ==
                    Infrastructure::Generation::GenerationEditPreparationErrorCode::EditContentMismatch &&
                ReadAll(workspace.Path() / "A.hpp") == originalA &&
                ReadAll(workspace.Path() / "B.cpp") == originalB &&
                ReadAll(workspace.Path() / "outside.txt") == "untouched",
                "altered preview bytes must fail internal preparation before approval or mutation");
        }

        // Exercise nested existing destinations and a vanished parent while
        // the owner is reviewing the batch, without timing-dependent races.
        for (const bool removeParent : {false, true})
        {
            TemporaryDirectory workspace;
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            const auto parent = workspace.Path() / "nested";
            std::filesystem::create_directory(parent);
            std::filesystem::rename(workspace.Path() / "B.cpp", parent / "B.cpp");
            auto entries = plan.Entries();
            entries[1].RelativePath = std::filesystem::path("nested") / "B.cpp";
            plan = Application::Generation::GenerationPlan(std::move(entries));
            preview = executor.Preview(plan, workspace.Path());
            BootstrapForge::Tests::Require(!preview.HasConflicts(),
                "nested existing-file fixture should be valid");
            const auto report = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [](const auto&, const auto&) { return true; },
                [&](const auto& relative, const auto&, const auto&)
                {
                    if (removeParent && relative.filename() == "B.cpp")
                    {
                        std::filesystem::remove(parent / "B.cpp");
                        std::filesystem::remove(parent);
                    }
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            if (removeParent)
            {
                BootstrapForge::Tests::Require(report.Stopped &&
                    !report.WorkspaceChanged && !report.Partial &&
                    report.Steps[1].DiagnosticCode == "STALE_ORIGINAL_CONTENT" &&
                    !std::filesystem::exists(parent) &&
                    ReadAll(workspace.Path() / "A.hpp") == originalA,
                    "a vanished parent must not be recreated by an existing-only batch");
            }
            else
            {
                BootstrapForge::Tests::Require(report.Completed &&
                    report.WorkspaceChanged && report.Steps[0].Changed &&
                    report.Steps[1].Changed &&
                    ReadAll(parent / "B.cpp") == proposedB &&
                    ReadAll(workspace.Path() / "A.hpp") == proposedA,
                    "nested existing files should be replaced without creating directories");
            }
        }

#ifdef _WIN32
        {
            TemporaryDirectory workspace;
            WriteAll(workspace.Path() / "outside.txt", "untouched");
            Application::Generation::GenerationPlan plan;
            Infrastructure::Generation::GenerationPreviewReport preview;
            makeBatch(workspace.Path(), plan, preview);
            const auto lockedPath = workspace.Path() / "B.cpp";
            HANDLE noDeleteShare = CreateFileW(
                lockedPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            BootstrapForge::Tests::Require(noDeleteShare != INVALID_HANDLE_VALUE,
                "test should acquire a deterministic replacement-blocking file handle");
            const auto report = executor.ExecuteEditBatch(
                plan, preview, workspace.Path(), snapshotLimit,
                [](const auto&, const auto&) { return true; },
                [](const auto&, const auto&, const auto&)
                {
                    return Infrastructure::Generation::CollisionDecision::Replace;
                });
            CloseHandle(noDeleteShare);
            bool stagingArtifact = false;
            for (const auto& item : std::filesystem::directory_iterator(workspace.Path()))
            {
                if (item.path().filename().string().find(".bootstrapforge-") != std::string::npos)
                {
                    stagingArtifact = true;
                }
            }
            BootstrapForge::Tests::Require(!stagingArtifact && !report.Steps[1].Changed,
                "a failed replacement with successful cleanup must not leave or report a residual mutation");
            BootstrapForge::Tests::Require(report.Stopped && !report.Completed &&
                report.WorkspaceChanged && report.Partial &&
                report.Steps[0].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::Completed &&
                report.Steps[0].Changed &&
                report.Steps[1].Status == Infrastructure::Generation::GenerationEditBatchStepStatus::Failed &&
                report.Steps[1].DiagnosticCode == "FILESYSTEM_WRITE_FAILURE" &&
                ReadAll(workspace.Path() / "A.hpp") == proposedA &&
                ReadAll(workspace.Path() / "B.cpp") == originalB &&
                ReadAll(workspace.Path() / "outside.txt") == "untouched",
                "a later guarded replacement failure should report actual partial completion without touching other paths");
        }
#endif
    }

}

int main()
{
    using BootstrapForge::Tests::Require;

    TestNestedCommandAndContent();
    std::cout << "[PASS] Nested command, siblings, empty containers, and code content\n";

    TestMalformedAndFileChildrenRejected();
    std::cout << "[PASS] Malformed input and file-child rejection\n";

    TestTraversalAndCaseInsensitiveDuplicatesRejected();
    TestGuardedNestedEditPaths();
    std::cout << "[PASS] Guarded root-relative nested edit paths\n";
    std::cout << "[PASS] Traversal and case-insensitive duplicate rejection\n";

    TestDeterministicPlan();
    std::cout << "[PASS] Deterministic plan order\n";

    TestUnquotedSpacedNameIsPreserved();
    std::cout << "[PASS] Unquoted names preserve spaces\n";

    TestUnderscoresAndMarkdownEscapeDiagnostic();
    std::cout << "[PASS] Literal underscores and Markdown escape diagnostic\n";

    TestDirectRootPathAndFileGeneration();
    std::cout << "[PASS] Workspace-root paths and files\n";

    TestCreateReuseAndPlaceholderContent();
    std::cout << "[PASS] Directory reuse and file content creation\n";

    TestCollisionPreviewSkipAndReplace();
    std::cout << "[PASS] Collision preview, skip, and replacement\n";

    TestFailureRetrySkipAndStop();
    std::cout << "[PASS] Failure cause, retry, and stop behavior\n";
    TestAddAndRemoveFileCommands();
    std::cout << "[PASS] Add/remove commands and preview plan editing\n";
    TestRemoveFilePreviewConfirmationAndStaleProtection();
    TestTargetedEditOperationCompositionAndApproval();
    TestTargetedEditRejectionsAndRollback();
    TestTargetedEditBytePreservationAndLineEndings();
    TestTargetedEditStaleOriginalProtection();
    TestReadOnlyEditBatchPreparation();
    std::cout << "[PASS] Read-only targeted-edit batch preparation\n";
    TestCoordinatedEditBatchExecution();
    std::cout << "[PASS] Coordinated guarded multi-file edit execution\n";
    std::cout << "[PASS] Removal preview, confirmation, skip, and stale protection\n";
    std::cout << "All BootstrapForge generation tests passed.\n";
    return EXIT_SUCCESS;
}
