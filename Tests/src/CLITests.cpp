#include <BootstrapForge/CLI/CliApplication.hpp>
#include <BootstrapForge/CLI/CompactInspectionResponse.hpp>
#include <BootstrapForge/CLI/DelegatedEditReview.hpp>
#include <BootstrapForge/CLI/DelegatedEditExecution.hpp>
#include <BootstrapForge/CLI/AgentHostAdmission.hpp>
#include <BootstrapForge/CLI/AgentPersistentLedger.hpp>
#include <BootstrapForge/CLI/AgentLocalPipe.hpp>
#include <BootstrapForge/CLI/BoundedJsonOutput.hpp>
#include <BootstrapForge/CLI/SafeTerminalText.hpp>
#include <BootstrapForge/Client/Generation/ReconciliationUpdateRunner.hpp>
#include <BootstrapForge/Architecture/Diagnostics/DiagnosticEngine.hpp>
#include <BootstrapForge/Architecture/Grammar/Grammar.hpp>
#include <BootstrapForge/Architecture/Parsing/GenerateCommandParser.hpp>
#include <BootstrapForge/Application/Generation/GenerationPlanner.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/LiveExistingFileReplacement.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include "../../CLI/src/ReconciliationPreviewCliPolicy.hpp"
#include "../../CLI/src/GuardedCreationCliReport.hpp"
#include "../../CLI/src/GuardedUpdateCliFallback.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <sddl.h>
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
            // Atomically acquire an empty fixture directory. Checking
            // existence before creation allowed two test processes to
            // select the same name and potentially share fixture state.
            const auto parent = std::filesystem::temp_directory_path();
#ifdef _WIN32
            const auto prefix = "BootstrapForge-CLITests-" +
                std::to_string(GetCurrentProcessId()) + "-";
#else
            const std::string prefix = "BootstrapForge-CLITests-";
#endif
            for (std::size_t attempt = 0; attempt < 1024; ++attempt)
            {
                auto candidate = parent / (prefix +
                    std::to_string(next.fetch_add(1)));
                if (std::filesystem::create_directory(candidate))
                {
                    m_path = std::move(candidate);
                    return;
                }
            }
            throw std::runtime_error("Could not acquire an isolated CLI fixture directory.");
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

    struct RunOutput final
    {
        CLI::CliResult Result;
        std::string Output;
        std::string Error;
    };

    class MutatingInputBuffer final : public std::streambuf
    {
    public:
        MutatingInputBuffer(
            std::string input,
            std::function<void()> callback,
            std::size_t callbackPosition = 2)
            :
            m_input(std::move(input)),
            m_callback(std::move(callback)),
            m_callbackPosition(callbackPosition)
        {
        }

    protected:
        int_type underflow() override
        {
            if (gptr() != nullptr && gptr() < egptr())
            {
                return traits_type::to_int_type(*gptr());
            }
            if (m_position == m_callbackPosition && !m_callbackInvoked)
            {
                m_callbackInvoked = true;
                m_callback();
            }
            if (m_position >= m_input.size())
            {
                return traits_type::eof();
            }
            m_character = m_input[m_position++];
            setg(&m_character, &m_character, &m_character + 1);
            return traits_type::to_int_type(m_character);
        }

    private:
        std::string m_input;
        std::function<void()> m_callback;
        std::size_t m_position = 0;
        std::size_t m_callbackPosition = 2;
        char m_character = '\0';
        bool m_callbackInvoked = false;
    };

    class FailingOutputBuffer final : public std::streambuf
    {
    public:
        explicit FailingOutputBuffer(std::size_t acceptedPrefixBytes = 0)
            : m_acceptedPrefixBytes(acceptedPrefixBytes)
        {
        }

        [[nodiscard]] std::size_t WriteAttempts() const noexcept { return m_writeAttempts; }
        [[nodiscard]] const std::string& Accepted() const noexcept { return m_accepted; }

    protected:
        std::streamsize xsputn(const char* data, std::streamsize size) override
        {
            ++m_writeAttempts;
            const auto accepted = std::min<std::size_t>(m_acceptedPrefixBytes,
                static_cast<std::size_t>(size));
            m_accepted.append(data, accepted);
            return static_cast<std::streamsize>(accepted);
        }
        int_type overflow(int_type) override { return traits_type::eof(); }

    private:
        std::size_t m_acceptedPrefixBytes = 0;
        std::size_t m_writeAttempts = 0;
        std::string m_accepted;
    };

    class SyncFailingOutputBuffer final : public std::streambuf
    {
    public:
        explicit SyncFailingOutputBuffer(bool throwOnSync = false)
            : m_throwOnSync(throwOnSync)
        {
        }

        [[nodiscard]] std::size_t WriteAttempts() const noexcept { return m_writeAttempts; }
        [[nodiscard]] std::size_t SyncAttempts() const noexcept { return m_syncAttempts; }
        [[nodiscard]] const std::string& Accepted() const noexcept { return m_accepted; }

    protected:
        std::streamsize xsputn(const char* data, std::streamsize size) override
        {
            ++m_writeAttempts;
            m_accepted.append(data, static_cast<std::size_t>(size));
            return size;
        }

        int_type overflow(int_type character) override
        {
            if (traits_type::eq_int_type(character, traits_type::eof()))
                return traits_type::not_eof(character);
            m_accepted.push_back(traits_type::to_char_type(character));
            return character;
        }

        int sync() override
        {
            ++m_syncAttempts;
            if (m_throwOnSync)
                throw std::runtime_error("simulated stream sync failure");
            return -1;
        }

    private:
        bool m_throwOnSync = false;
        std::size_t m_writeAttempts = 0;
        std::size_t m_syncAttempts = 0;
        std::string m_accepted;
    };

    std::string PathToUtf8(const std::filesystem::path& path)
    {
        const auto value = path.generic_u8string();
        return std::string(
            reinterpret_cast<const char*>(value.data()), value.size());
    }

    std::string Utf8Bytes(std::u8string_view value)
    {
        return std::string(
            reinterpret_cast<const char*>(value.data()), value.size());
    }

    void WriteAll(const std::filesystem::path& path, std::string_view value)
    {
        if (!path.parent_path().empty())
        {
            std::filesystem::create_directories(path.parent_path());
        }
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(value.data(), static_cast<std::streamsize>(value.size()));
        Tests::Require(output.good(), "test setup should write its isolated file");
        output.close();
        Tests::Require(output.good(), "test setup should close its isolated file successfully");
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

    RunOutput Run(
        const std::vector<std::string>& arguments,
        std::string inputText = {},
        bool interactive = false)
    {
        std::istringstream input(std::move(inputText));
        std::ostringstream output;
        std::ostringstream error;
        RunOutput result;
        result.Result = CLI::CliApplication{}.Run(
            arguments, input, output, error, interactive);
        result.Output = output.str();
        result.Error = error.str();
        return result;
    }

    struct ReconcileCreateReview final
    {
        std::shared_ptr<TemporaryDirectory> Temporary;
        std::filesystem::path Workspace;
        std::filesystem::path ManifestFile;
        std::string SelectedPath = "src/new.bin";
        std::string ManifestText;
        nlohmann::json Preview;
        std::string ManifestHash;
        std::string ReconciliationHash;
        std::string IntentHash;
    };

    void RefreshReconcileCreateReview(ReconcileCreateReview& review)
    {
        const auto preview = Run({"reconcile-preview", "--workspace",
            PathToUtf8(review.Workspace), "--manifest-file",
            PathToUtf8(review.ManifestFile), "--select-create", review.SelectedPath,
            "--json"});
        Tests::Require(preview.Result.Code == CLI::CliExitCode::Success,
            "creation CLI fixture should produce a complete read-only preview: " +
                preview.Output);
        review.Preview = nlohmann::json::parse(preview.Output);
        const auto& reconciliation = review.Preview.at("reconciliationPreview");
        Tests::Require(reconciliation.at("output").at("reviewableHandoff") == true &&
            reconciliation.at("selectedCreationIntent").at("reviewable") == true,
            "creation CLI fixture preview should carry a complete selected E2 handoff");
        review.ManifestHash = reconciliation.at("validatedManifest")
            .at("rawManifestBlake3").get<std::string>();
        review.ReconciliationHash = reconciliation.at("reviewedPreview")
            .at("semanticFingerprint").get<std::string>();
        review.IntentHash = reconciliation.at("selectedCreationIntent")
            .at("intentIdentity").get<std::string>();
    }

    ReconcileCreateReview MakeReconcileCreateReview(
        std::string_view name,
        std::string_view selectedPath = "src/new.bin",
        std::string_view contentJson = R"json("bytes \u0000 here")json",
        bool createJournalDirectory = true)
    {
        auto temporary = std::make_shared<TemporaryDirectory>();
        ReconcileCreateReview review;
        review.Temporary = temporary;
        review.Workspace = temporary->Path() / std::string(name);
        review.ManifestFile = temporary->Path() / (std::string(name) + "-manifest.json");
        review.SelectedPath = std::string(selectedPath);
        std::filesystem::create_directories(review.Workspace / "src");
        if (createJournalDirectory)
            std::filesystem::create_directories(
                review.Workspace / ".bootstrapforge" / "journals");
        review.ManifestText = "{\"version\":1,\"resources\":["
            "{\"id\":\"src\",\"path\":\"/src\",\"kind\":\"directory\"},"
            "{\"id\":\"payload\",\"path\":\"/" + review.SelectedPath +
            "\",\"kind\":\"file\",\"content\":" + std::string(contentJson) +
            "}],\"relationships\":[]}";
        WriteAll(review.ManifestFile, review.ManifestText);
        RefreshReconcileCreateReview(review);
        return review;
    }

    std::vector<std::string> ReconcileCreateArguments(
        const ReconcileCreateReview& review, std::string_view operationId = "0")
    {
        return {"reconcile-create", "--workspace", PathToUtf8(review.Workspace),
            "--manifest-file", PathToUtf8(review.ManifestFile),
            "--select-create", review.SelectedPath,
            "--operation-id", std::string(operationId),
            "--expect-manifest-blake3", review.ManifestHash,
            "--expect-reconciliation-blake3", review.ReconciliationHash,
            "--expect-creation-intent-blake3", review.IntentHash, "--json"};
    }

    void TestReviewedReconcileCreatePublicCliSuccess()
    {
        using Infrastructure::Generation::CreationRecoveryConclusion;
        using Infrastructure::Generation::CreationRecoveryInspectionStatus;

        auto review = MakeReconcileCreateReview("successful creation");
        constexpr std::string_view approvals = "yes\nyes\nyes\nyes\nyes\nyes\n";
        const auto result = Run(ReconcileCreateArguments(review),
            std::string(approvals), true);
        Tests::Require(result.Result.Code == CLI::CliExitCode::Success,
            "interactive reconcile-create should complete through the public Store API: " +
                result.Output + "\n" + result.Error);
        const auto json = nlohmann::json::parse(result.Output);
        Tests::Require(json.at("operation") == "reconcile-create" &&
            json.at("status") == "success" && json.at("workspaceChanged") == true &&
            json.at("creation").at("publicStoreReportSucceeded") == true &&
            json.at("creation").at("bridgeSequenceVerified") == true &&
            json.at("creation").at("operationId") == "0" &&
            json.at("creation").at("approvals").at("allSixInvokedExactlyOnce") == true,
            "successful public creation JSON should preserve exact operation identity and approval facts");
        Tests::Require(json.at("output").at("serializedBytes").get<std::size_t>() ==
                result.Output.size() + 1 && result.Output.size() + 1 <=
                    CLI::Details::MaxSchemaV1RecoveryJsonBytes,
            "creation output must reserve the physical stdout newline and remain bounded");
        Tests::Require(ReadAll(review.Workspace / "src" / "new.bin") ==
                std::string("bytes \0 here", 12),
            "public creation should install exact NUL-containing desired bytes");
        constexpr std::array<std::string_view, 6> phaseTitles = {
            "Batch scope approval", "Selected file approval", "Creation protocol approval",
            "Intent record publication approval", "Stage-bound record publication approval",
            "No-replace destination installation approval"};
        std::size_t previous = 0;
        for (const auto title : phaseTitles)
        {
            const auto position = result.Error.find(title, previous);
            Tests::Require(position != std::string::npos,
                "all six phase-specific approval prompts should be emitted in order");
            previous = position + title.size();
        }
        const std::string combined = result.Output + result.Error;
        const std::string desiredBytes("bytes \0 here", 12);
        Tests::Require(combined.find(PathToUtf8(review.Workspace)) == std::string::npos &&
            combined.find(desiredBytes) == std::string::npos &&
            combined.find("bytes \\u0000 here") == std::string::npos,
            "approval and JSON output must not leak absolute workspace paths or desired payload bytes");
        const auto inspection = Infrastructure::Generation::RecoveryJournalStore{}
            .InspectCreationRecovery(review.Workspace, 0);
        Tests::Require(inspection.Status() == CreationRecoveryInspectionStatus::Complete &&
            inspection.PairValidated() &&
            inspection.Conclusion() == CreationRecoveryConclusion::PairedDestinationPresentStageAbsent &&
            inspection.Destination().ObservedBlake3().has_value(),
            "read-only E4B inspection should observe the paired installed destination after CLI success");
        Tests::Require(json.at("summary").at("planned") == 1 &&
            json.at("summary").at("completed") == 1 &&
            json.at("summary").at("failed") == 0 &&
            json.at("summary").at("notExecuted") == 0 &&
            json.at("creation").at("returnedIdentityMatches") == true,
            "only a fully verified operation with exact returned provenance counts as completed");
        std::size_t journalRecords = 0;
        for (const auto& entry : std::filesystem::directory_iterator(
                review.Workspace / ".bootstrapforge" / "journals"))
            if (entry.is_regular_file() && entry.path().extension() == ".bfjournal")
                ++journalRecords;
        Tests::Require(journalRecords == 2,
            "successful creation should retain the two explicit recovery records");

        auto emptyRoot = MakeReconcileCreateReview(
            "successful empty root-level creation", "root-empty.bin", "\"\"");
        const auto emptyResult = Run(ReconcileCreateArguments(emptyRoot, "0"),
            std::string(approvals), true);
        const auto emptyJson = nlohmann::json::parse(emptyResult.Output);
        Tests::Require(emptyResult.Result.Code == CLI::CliExitCode::Success &&
            emptyJson.at("creation").at("approvals").at("allSixInvokedExactlyOnce") == true &&
            std::filesystem::exists(emptyRoot.Workspace / "root-empty.bin") &&
            std::filesystem::file_size(emptyRoot.Workspace / "root-empty.bin") == 0,
            "public creation should install an exact zero-byte root-level target with operation ID zero");
        const auto emptyInspection = Infrastructure::Generation::RecoveryJournalStore{}
            .InspectCreationRecovery(emptyRoot.Workspace, 0);
        Tests::Require(emptyInspection.Status() == CreationRecoveryInspectionStatus::Complete &&
            emptyInspection.Conclusion() == CreationRecoveryConclusion::PairedDestinationPresentStageAbsent,
            "empty root-level installation should remain inspectable through the paired read-only protocol");
    }

    void TestReconcileCreateApprovalDenialAndEofBoundaries()
    {
        constexpr std::array<std::string_view, 6> phaseTitles = {
            "Batch scope approval", "Selected file approval", "Creation protocol approval",
            "Intent record publication approval", "Stage-bound record publication approval",
            "No-replace destination installation approval"};
        constexpr std::array<std::string_view, 6> invocationNames = {
            "batch", "selectedFile", "protocol", "intentRecordPublication",
            "stageBoundRecordPublication", "destinationInstallation"};
        constexpr std::array<std::string_view, 6> phaseNames = {
            "batch", "selected_file", "protocol", "intent_record_publication",
            "stage_bound_record_publication", "destination_installation"};

        for (const bool eof : {false, true})
        {
            for (std::size_t deniedPhase = 1; deniedPhase <= 6; ++deniedPhase)
            {
                const std::string label = std::string(eof ? "eof" : "deny") +
                    "-" + std::to_string(deniedPhase);
                auto review = MakeReconcileCreateReview(label);
                std::string input;
                for (std::size_t phase = 1; phase < deniedPhase; ++phase)
                    input += "yes\n";
                if (!eof) input += "no\n";
                const auto result = Run(ReconcileCreateArguments(review, "0"),
                    std::move(input), true);
                const bool effectsExpected = deniedPhase >= 5;
                Tests::Require(result.Result.Code == (effectsExpected
                        ? CLI::CliExitCode::PartialExecution
                        : CLI::CliExitCode::ApprovalDenied),
                    "each explicit denial or EOF boundary should map to pre-effect denial or retained partial effects");
                const auto json = nlohmann::json::parse(result.Output);
                const auto& creation = json.at("creation");
                const std::string expectedCreationStatus = effectsExpected ? "partial" : "denied";
                Tests::Require(json.at("workspaceChanged") == effectsExpected &&
                    creation.at("status") == expectedCreationStatus &&
                    json.at("summary").at("planned") == 1 &&
                    json.at("summary").at("completed") == 0 &&
                    json.at("summary").at("failed") == 1 &&
                    json.at("summary").at("notExecuted") == 0 &&
                    creation.at("deniedAtPhase").get<std::string>() ==
                        phaseNames[deniedPhase - 1],
                    "denial output should distinguish prior effects and identify the exact denied phase: " +
                        label + " status=" + creation.at("status").get<std::string>() +
                        " phase=" + creation.at("deniedAtPhase").get<std::string>() +
                        " workspaceChanged=" + json.at("workspaceChanged").dump());
                std::size_t previous = 0;
                for (std::size_t phase = 0; phase < deniedPhase; ++phase)
                {
                    const auto position = result.Error.find(phaseTitles[phase], previous);
                    Tests::Require(position != std::string::npos,
                        "approval prompts should stop exactly at the denial or EOF phase");
                    previous = position + phaseTitles[phase].size();
                }
                for (std::size_t phase = deniedPhase; phase < phaseTitles.size(); ++phase)
                    Tests::Require(result.Error.find(phaseTitles[phase]) == std::string::npos,
                        "a denied or EOF phase must not consume a later approval");
                const auto& invocations = creation.at("approvals").at("invocations");
                for (std::size_t phase = 0; phase < invocationNames.size(); ++phase)
                    Tests::Require(invocations.at(std::string(invocationNames[phase])) ==
                            (phase < deniedPhase ? 1 : 0),
                        "public callback counts should match only prompts actually reached");
                Tests::Require(!std::filesystem::exists(review.Workspace / "src" / "new.bin"),
                    "denial or EOF at any phase must not install the destination");
                std::size_t journalRecords = 0;
                for (const auto& entry : std::filesystem::directory_iterator(
                        review.Workspace / ".bootstrapforge" / "journals"))
                    if (entry.is_regular_file() && entry.path().extension() == ".bfjournal")
                        ++journalRecords;
                Tests::Require(journalRecords == (deniedPhase >= 6 ? 2u
                        : deniedPhase >= 5 ? 1u : 0u),
                    "denial should retain exactly the already-published recovery records");
                if (effectsExpected)
                {
                    Tests::Require(creation.at("targetStage").at("created") == true &&
                        creation.at("targetStage").at("ownedAtStageNamePossible") == true,
                        "phase-five or later denial should retain the created target stage");
                }
            }
        }
    }

    void TestReconcileCreatePromptWriteFailureDoesNotReadApproval()
    {
        auto review = MakeReconcileCreateReview("prompt output failure");
        std::istringstream input("yes\nyes\nyes\nyes\nyes\nyes\n");
        std::ostringstream output;
        FailingOutputBuffer errorBuffer;
        std::ostream error(&errorBuffer);
        const auto result = CLI::CliApplication{}.Run(
            ReconcileCreateArguments(review), input, output, error, true);
        const auto json = nlohmann::json::parse(output.str());
        Tests::Require(result.Code == CLI::CliExitCode::FilesystemFailure &&
            input.rdbuf()->in_avail() == 24 &&
            result.Message.find("before workspace effects were observed") != std::string::npos &&
            json.at("creation").at("approvalPromptDisplayFailed") == true &&
            json.at("creation").at("deniedAtPhase") == "batch" &&
            json.at("creation").at("publicCallbackInvocations") ==
                nlohmann::json::array({1, 0, 0, 0, 0, 0}) &&
            json.at("summary").at("completed") == 0 &&
            json.at("summary").at("notExecuted") == 0 &&
            !std::filesystem::exists(review.Workspace / "src" / "new.bin") &&
            std::filesystem::is_empty(review.Workspace / ".bootstrapforge" / "journals"),
            "prompt output failure must not consume affirmative input or be reported as user approval/denial");
    }

    void TestReconcileCreateStdoutFlushFailurePreservesNativeCompletion()
    {
        for (const bool throwOnSync : {false, true})
        {
            auto review = MakeReconcileCreateReview(throwOnSync
                ? "stdout throwing sync failure" : "stdout sync failure");
            std::istringstream input("yes\nyes\nyes\nyes\nyes\nyes\n");
            SyncFailingOutputBuffer outputBuffer(throwOnSync);
            std::ostream output(&outputBuffer);
            if (throwOnSync)
                output.exceptions(std::ios::badbit);
            std::ostringstream error;
            const auto result = CLI::CliApplication{}.Run(
                ReconcileCreateArguments(review), input, output, error, true);
            const auto json = nlohmann::json::parse(outputBuffer.Accepted());
            Tests::Require(result.Code == CLI::CliExitCode::PartialExecution &&
                result.PlannedOperations == 1 && result.CompletedOperations == 1 &&
                result.FailedOperations == 0 && outputBuffer.WriteAttempts() == 1 &&
                outputBuffer.SyncAttempts() == 1 &&
                json.at("summary").at("completed") == 1 &&
                json.at("summary").at("failed") == 0 &&
                std::filesystem::exists(review.Workspace / "src" / "new.bin") &&
                ReadAll(review.Workspace / "src" / "new.bin") ==
                    std::string("bytes \0 here", 12),
                "flush failure must return exit 8 after one write/sync while preserving native completion");
            std::size_t journalRecords = 0;
            for (const auto& entry : std::filesystem::directory_iterator(
                    review.Workspace / ".bootstrapforge" / "journals"))
                if (entry.is_regular_file() && entry.path().extension() == ".bfjournal")
                    ++journalRecords;
            Tests::Require(journalRecords == 2,
                "flush failure must retain the exact published creation recovery pair");
        }
    }

    void TestReconcileCreateStdoutFailureDoesNotAppendFallback()
    {
        auto review = MakeReconcileCreateReview("stdout result failure");
        std::istringstream input("yes\nyes\nyes\nyes\nyes\nyes\n");
        FailingOutputBuffer outputBuffer(12);
        std::ostream output(&outputBuffer);
        std::ostringstream error;
        const auto result = CLI::CliApplication{}.Run(
            ReconcileCreateArguments(review), input, output, error, true);
        Tests::Require(result.Code == CLI::CliExitCode::PartialExecution &&
            outputBuffer.WriteAttempts() == 1 && outputBuffer.Accepted().size() == 12 &&
            std::filesystem::exists(review.Workspace / "src" / "new.bin") &&
            ReadAll(review.Workspace / "src" / "new.bin") ==
                std::string("bytes \0 here", 12),
            "a partial stdout write after native success must not append another JSON record or lose the created file");
        std::size_t journalRecords = 0;
        for (const auto& entry : std::filesystem::directory_iterator(
                review.Workspace / ".bootstrapforge" / "journals"))
            if (entry.is_regular_file() && entry.path().extension() == ".bfjournal")
                ++journalRecords;
        Tests::Require(journalRecords == 2,
            "a reporting transport failure must leave the confirmed creation recovery pair intact");
    }

    void TestGuardedCreationFallbackPreservesProgress()
    {
        using namespace Infrastructure::Generation;
        using BootstrapForge::CLI::Details::GuardedCreationFallbackCause;
        using BootstrapForge::CLI::Details::WriteGuardedCreationFallback;

        const auto project = [](GuardedFileCreationResult value,
            const std::array<std::uint8_t, 6>& callbacks = {})
        {
            std::ostringstream output;
            Tests::Require(WriteGuardedCreationFallback(output, &value, 123, callbacks,
                    GuardedCreationFallbackCause::ProjectionFailed),
                "fixed emergency projection should fit and write exactly once");
            const auto json = nlohmann::json::parse(output.str());
            Tests::Require(output.str().find("C:\\") == std::string::npos &&
                output.str().find("payload") == std::string::npos,
                "fallback must not expose absolute paths or raw desired bytes");
            Tests::Require(json.at("creation").at("reportCompleteness") == "incomplete" &&
                json.at("creation").at("operationId") == "123" &&
                json.at("creation").at("nativeResultAvailable") == true &&
                json.at("creation").at("nativeStatus") ==
                    BootstrapForge::CLI::Details::GuardedCreationStatusToken(value.Status) &&
                json.at("creation").at("reason") ==
                    BootstrapForge::CLI::Details::GuardedCreationReasonToken(value.Reason) &&
                json.at("creation").at("failurePhase") ==
                    BootstrapForge::CLI::Details::GuardedCreationFailurePhaseToken(value.FailurePhase),
                "fallback must preserve exact native status, reason, phase and operation ID");
            return json;
        };

        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Partial;
            value.Reason = GuardedFileCreationReason::JournalPublicationFailed;
            value.FailurePhase = GuardedFileCreationFailurePhase::IntentPublication;
            value.IntentRecord.TemporaryCreated = true;
            value.IntentRecord.WriteStarted = true;
            value.JournalTemporaryResidualArtifactPossible = true;
            const auto json = project(value, {1, 0, 0, 0, 0, 0});
            Tests::Require(json.at("workspaceChanged") == true &&
                json.at("creation").at("intentRecord").at("temporaryCreated") == true &&
                json.at("creation").at("intentRecord").at("renameSucceeded") == false &&
                json.at("creation").at("journalTemporaryResidualPossible") == true &&
                json.at("creation").at("approvals") ==
                    nlohmann::json::array({1, 0, 0, 0, 0, 0}),
                "P1 temporary-only progress must remain distinct from publication");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Partial;
            value.Reason = GuardedFileCreationReason::StageRecordPublicationFailed;
            value.FailurePhase = GuardedFileCreationFailurePhase::StageBoundPublication;
            value.IntentRecord.RenameSucceeded = true;
            value.StageBoundRecord.TemporaryCreated = true;
            value.StageBoundRecord.WriteStarted = true;
            value.StageBoundRecord.PublicationUncertain = true;
            value.TargetStage.Created = true;
            value.TargetStage.OwnedStageAtStageNamePossible = true;
            const auto json = project(value, {1, 1, 1, 1, 1, 0});
            Tests::Require(json.at("creation").at("intentRecord").at("renameSucceeded") == true &&
                json.at("creation").at("stageBoundRecord").at("temporaryCreated") == true &&
                json.at("creation").at("stageBoundRecord").at("publicationUncertain") == true &&
                json.at("creation").at("targetStage").at("created") == true &&
                json.at("creation").at("possibleWorkspaceMutation") == true &&
                json.at("creation").at("nativeOutcomeUncertain") == false &&
                json.at("creation").at("outcomeUncertain") == true,
                "fallback must preserve raw native uncertainty separately from aggregate phase uncertainty");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Partial;
            value.Reason = GuardedFileCreationReason::FinalVerificationFailed;
            value.FailurePhase = GuardedFileCreationFailurePhase::FinalVerification;
            value.IntentRecord.RenameSucceeded = true;
            value.StageBoundRecord.RenameSucceeded = true;
            value.TargetStage.Created = true;
            value.Installation.Attempted = true;
            value.Installation.RenameSucceeded = true;
            value.Installation.DestinationBytesVerified = true;
            value.Installation.FinalVerificationAttempted = true;
            value.Installation.OutcomeUncertain = true;
            value.Installation.MutationPossible = false;
            value.FinalNamesAndChainsVerificationAttempted = true;
            value.FinalNamesAndChainsVerificationSucceeded = false;
            value.NativeHandlesReleased = true;
            const auto json = project(value, {1, 1, 1, 1, 1, 1});
            Tests::Require(json.at("workspaceChanged") == true &&
                json.at("creation").at("installation").at("renameSucceeded") == true &&
                json.at("creation").at("installation").at("destinationBytesVerified") == true &&
                json.at("creation").at("installation").at("destinationFinalContentVerified") == false &&
                json.at("creation").at("installation").at("mutationPossible") == false &&
                json.at("creation").at("installation").at("outcomeUncertain") == true &&
                json.at("creation").at("verification").at("finalNamesAndChainsSucceeded") == false,
                "confirmed rename followed by final failure must not be rewritten as an unconfirmed mutation");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Uncertain;
            value.Reason = GuardedFileCreationReason::InstallationFailed;
            value.FailurePhase = GuardedFileCreationFailurePhase::DestinationInstallation;
            value.Installation.Attempted = true;
            value.Installation.MutationPossible = true;
            value.Installation.OutcomeUncertain = true;
            const auto json = project(value);
            Tests::Require(json.at("workspaceChanged") == false &&
                json.at("workspaceChangeState") == "possible" &&
                json.at("creation").at("possibleWorkspaceMutation") == true,
                "unknown rename outcome must not be reported as confirmed or unchanged");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Blocked;
            value.Reason = GuardedFileCreationReason::InvalidInput;
            value.FailurePhase = GuardedFileCreationFailurePhase::InputPreflight;
            const auto json = project(value);
            Tests::Require(json.at("workspaceChanged") == false &&
                json.at("creation").at("possibleWorkspaceMutation") == false &&
                json.at("creation").at("approvals") ==
                    nlohmann::json::array({0, 0, 0, 0, 0, 0}),
                "pre-effect blocking must retain native status without inventing workspace change");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Denied;
            value.Reason = GuardedFileCreationReason::ApprovalDenied;
            value.FailurePhase = GuardedFileCreationFailurePhase::StageBoundPublicationApproval;
            value.DeniedAtPhase = GuardedFileCreationApprovalPhase::StageBoundRecordPublication;
            value.IntentRecord.RenameSucceeded = true;
            value.TargetStage.Created = true;
            const auto json = project(value, {1, 1, 1, 1, 1, 0});
            Tests::Require(json.at("creation").at("deniedAtPhase") == "stage_bound_record_publication" &&
                json.at("creation").at("confirmedWorkspaceMutation") == true,
                "a later denial must identify its phase and preserve earlier confirmed effects");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Completed;
            value.Reason = GuardedFileCreationReason::None;
            value.FailurePhase = GuardedFileCreationFailurePhase::None;
            value.Installation.RenameSucceeded = true;
            value.NativeHandlesReleased = true;
            std::ostringstream output;
            Tests::Require(WriteGuardedCreationFallback(output, &value, 123, {1, 1, 1, 1, 1, 1},
                    GuardedCreationFallbackCause::OutputLimitExceeded, true),
                "report-loss fallback should retain the verified completion count");
            const auto json = nlohmann::json::parse(output.str());
            Tests::Require(json.at("summary").at("completed") == 1 &&
                json.at("summary").at("failed") == 0 &&
                json.at("summary").at("notExecuted") == 0 &&
                json.at("exitCode") == static_cast<int>(CLI::CliExitCode::PartialExecution),
                "native completion and report failure must have mutually exclusive summary counts");
        }
        {
            std::ostringstream output;
            const std::array<std::uint8_t, 6> callbacks{1, 0, 0, 0, 0, 0};
            Tests::Require(WriteGuardedCreationFallback(output, nullptr, 0, callbacks,
                    GuardedCreationFallbackCause::StoreResultUnavailable),
                "no-result fallback should be bounded and allocation-free");
            const auto json = nlohmann::json::parse(output.str());
            Tests::Require(json.at("workspaceChanged").is_null() &&
                json.at("workspaceChangeState") == "unknown" &&
                json.at("creation").at("possibleWorkspaceMutation") == true &&
                json.at("creation").at("nativeOutcomeUncertain").is_null() &&
                json.at("creation").at("approvalBridge").at("returnedIdentityMatches").is_null() &&
                json.at("creation").at("operationId") == "0" &&
                json.at("creation").at("approvals") == nlohmann::json::array({1, 0, 0, 0, 0, 0}),
                "missing Store result must preserve unknown identity, operation ID, and mutation uncertainty");
        }
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Incomplete;
            value.Reason = GuardedFileCreationReason::ScopeChanged;
            value.FailurePhase = GuardedFileCreationFailurePhase::PostStageScopeVerification;
            const char* message = BootstrapForge::CLI::Details::GuardedCreationOutcomeMessage(
                value, false, false, true, false);
            Tests::Require(std::string_view(message).find(
                    "before any workspace effects were observed") != std::string_view::npos,
                "pre-effect native partial failure must not claim confirmed or uncertain effects");
            const char* bridgeMessage = BootstrapForge::CLI::Details::GuardedCreationOutcomeMessage(
                value, false, false, true, true);
            Tests::Require(std::string_view(bridgeMessage).find("CLI approval/report check failed") !=
                    std::string_view::npos && std::string_view(bridgeMessage).find("denied") ==
                    std::string_view::npos,
                "internal bridge failure must remain distinct from a user denial");
        }
        for (const bool throwOnSync : {false, true})
        {
            GuardedFileCreationResult value;
            value.Status = GuardedFileCreationStatus::Blocked;
            SyncFailingOutputBuffer outputBuffer(throwOnSync);
            std::ostream output(&outputBuffer);
            if (throwOnSync)
                output.exceptions(std::ios::badbit);
            Tests::Require(!WriteGuardedCreationFallback(output, &value, 123, {},
                    GuardedCreationFallbackCause::ProjectionFailed) &&
                outputBuffer.WriteAttempts() == 1 && outputBuffer.SyncAttempts() == 1,
                "fixed fallback must detect sync failure after one write and must not retry output");
        }
    }

    void TestGuardedCreationApprovalEvidenceStability()
    {
        using namespace Infrastructure::Generation;
        using BootstrapForge::CLI::Details::GuardedCreationApprovalEvidenceSnapshot;
        using BootstrapForge::CLI::Details::SameCreationCodecLimits;
        using BootstrapForge::CLI::Details::SameCreationDeferredScope;

        const auto hash = [](char digit)
        {
            return *Domain::Types::Hash::FromHex(std::string(64, digit));
        };
        const auto h1 = hash('1');
        const auto h2 = hash('2');
        const std::array<std::byte, 2> intentBytes{std::byte{0x11}, std::byte{0x22}};
        const std::array<std::byte, 3> longerIntentBytes{
            std::byte{0x11}, std::byte{0x22}, std::byte{0x33}};
        const std::array<std::byte, 2> stageRecordBytes{std::byte{0x44}, std::byte{0x55}};

        const auto baseView = [&]
        {
            GuardedFileCreationApprovalView view;
            view.IntentRecord.Available = true;
            view.IntentRecord.ExactEncodedBytes = std::span(intentBytes);
            view.IntentRecord.PayloadIntegrityBlake3 = h1;
            view.IntentRecord.FullEncodedBlake3 = h2;
            view.DeferredScope = {4, 1, 1, 1, 1};
            return view;
        };
        const auto advanceToStage = [&](GuardedCreationApprovalEvidenceSnapshot& snapshot)
        {
            auto view = baseView();
            view.Phase = GuardedFileCreationApprovalPhase::Batch;
            Tests::Require(snapshot.Observe(view), "batch P1 evidence should seed a stable snapshot");
            view.Phase = GuardedFileCreationApprovalPhase::SelectedFile;
            Tests::Require(snapshot.Observe(view), "selected-file P1 evidence should match");
            view.Phase = GuardedFileCreationApprovalPhase::Protocol;
            Tests::Require(snapshot.Observe(view), "protocol P1 evidence should match");
            view.Phase = GuardedFileCreationApprovalPhase::IntentRecordPublication;
            Tests::Require(snapshot.Observe(view), "P1 publication evidence should match");
        };

        {
            GuardedCreationApprovalEvidenceSnapshot snapshot;
            auto first = baseView();
            first.Phase = GuardedFileCreationApprovalPhase::Batch;
            Tests::Require(snapshot.Observe(first), "initial P1 evidence should be accepted");
            auto changed = first;
            changed.Phase = GuardedFileCreationApprovalPhase::SelectedFile;
            changed.IntentRecord.PayloadIntegrityBlake3 = h2;
            Tests::Require(!snapshot.Observe(changed), "P1 payload hash drift must be rejected");
        }
        {
            GuardedCreationApprovalEvidenceSnapshot snapshot;
            auto first = baseView();
            first.Phase = GuardedFileCreationApprovalPhase::Batch;
            Tests::Require(snapshot.Observe(first), "initial P1 evidence should be accepted");
            auto changed = first;
            changed.Phase = GuardedFileCreationApprovalPhase::Protocol;
            changed.IntentRecord.ExactEncodedBytes = std::span(longerIntentBytes);
            Tests::Require(!snapshot.Observe(changed), "P1 encoded-size drift must be rejected");
        }
        {
            GuardedCreationApprovalEvidenceSnapshot snapshot;
            auto first = baseView();
            first.Phase = GuardedFileCreationApprovalPhase::Batch;
            Tests::Require(snapshot.Observe(first), "initial P1 evidence should be accepted");
            auto changed = first;
            changed.Phase = GuardedFileCreationApprovalPhase::Protocol;
            ++changed.DeferredScope.InformationalUnmanagedExtras;
            Tests::Require(!snapshot.Observe(changed), "deferred scope drift must be rejected");
        }
        {
            GuardedCreationApprovalEvidenceSnapshot snapshot;
            advanceToStage(snapshot);
            auto stage = baseView();
            stage.Phase = GuardedFileCreationApprovalPhase::StageBoundRecordPublication;
            stage.TargetStage = {true, "stage-id-A", "src/.stage", 2, h1};
            stage.StageBoundRecord.Available = true;
            stage.StageBoundRecord.ExactEncodedBytes = std::span(stageRecordBytes);
            stage.StageBoundRecord.PayloadIntegrityBlake3 = h1;
            stage.StageBoundRecord.FullEncodedBlake3 = h2;
            Tests::Require(snapshot.Observe(stage), "stage-bound evidence should establish phase-five values");

            auto changed = stage;
            changed.Phase = GuardedFileCreationApprovalPhase::DestinationInstallation;
            changed.TargetStage.PhysicalId = "stage-id-B";
            Tests::Require(!snapshot.Observe(changed), "stage physical ID drift must be rejected");
        }
        {
            GuardedCreationApprovalEvidenceSnapshot snapshot;
            advanceToStage(snapshot);
            auto stage = baseView();
            stage.Phase = GuardedFileCreationApprovalPhase::StageBoundRecordPublication;
            stage.TargetStage = {true, "stage-id-A", "src/.stage", 2, h1};
            stage.StageBoundRecord.Available = true;
            stage.StageBoundRecord.ExactEncodedBytes = std::span(stageRecordBytes);
            stage.StageBoundRecord.PayloadIntegrityBlake3 = h1;
            stage.StageBoundRecord.FullEncodedBlake3 = h2;
            Tests::Require(snapshot.Observe(stage), "stage-bound evidence should establish phase-five values");
            auto changed = stage;
            changed.Phase = GuardedFileCreationApprovalPhase::DestinationInstallation;
            changed.StageBoundRecord.FullEncodedBlake3 = h1;
            Tests::Require(!snapshot.Observe(changed), "P2 full encoded hash drift must be rejected");
        }
        {
            GuardedCreationApprovalEvidenceSnapshot snapshot;
            advanceToStage(snapshot);
            auto stage = baseView();
            stage.Phase = GuardedFileCreationApprovalPhase::StageBoundRecordPublication;
            stage.TargetStage = {true, "stage-id-A", "src/.stage", 2, h1};
            stage.StageBoundRecord.Available = true;
            stage.StageBoundRecord.ExactEncodedBytes = std::span(stageRecordBytes);
            stage.StageBoundRecord.PayloadIntegrityBlake3 = h1;
            stage.StageBoundRecord.FullEncodedBlake3 = h2;
            Tests::Require(snapshot.Observe(stage), "stage-bound evidence should establish phase-five values");
            auto changed = stage;
            changed.Phase = GuardedFileCreationApprovalPhase::DestinationInstallation;
            changed.StageBoundRecord.ExactEncodedBytes = std::span(longerIntentBytes);
            Tests::Require(!snapshot.Observe(changed), "P2 encoded-size drift must be rejected");
        }

        CreationRecoveryLimits codec;
        auto changedCodec = codec;
        ++changedCodec.MaxPairBytes;
        Tests::Require(SameCreationCodecLimits(codec, codec) &&
            !SameCreationCodecLimits(codec, changedCodec),
            "approval bridge must bind every codec cap across phases");
        ExactFileCreationDeferredScope deferred{4, 1, 1, 1, 1};
        auto changedDeferred = deferred;
        ++changedDeferred.InformationalUnmanagedExtras;
        Tests::Require(SameCreationDeferredScope(deferred, deferred) &&
            !SameCreationDeferredScope(deferred, changedDeferred),
            "approval bridge must bind exact deferred scope counts");

        GuardedFileCreationResult identity;
        identity.OperationId = 42;
        identity.RawManifestHash = h1;
        identity.C2SemanticFingerprint = h2;
        identity.E2IntentIdentity = hash('3');
        identity.Locators.Available = true;
        identity.Locators.SelectedRelativePath = "src/new.bin";
        Tests::Require(BootstrapForge::CLI::Details::GuardedCreationReturnedIdentityMatches(
                identity, 42, h1, h2, hash('3'), "src/new.bin"),
            "typed native return identity should match only its exact operation and selected path");
        Tests::Require(!BootstrapForge::CLI::Details::GuardedCreationReturnedIdentityMatches(
                identity, 43, h1, h2, hash('3'), "src/new.bin") &&
            !BootstrapForge::CLI::Details::GuardedCreationReturnedIdentityMatches(
                identity, 42, h2, h2, hash('3'), "src/new.bin") &&
            !BootstrapForge::CLI::Details::GuardedCreationReturnedIdentityMatches(
                identity, 42, h1, h1, hash('3'), "src/new.bin") &&
            !BootstrapForge::CLI::Details::GuardedCreationReturnedIdentityMatches(
                identity, 42, h1, h2, h2, "src/new.bin") &&
            !BootstrapForge::CLI::Details::GuardedCreationReturnedIdentityMatches(
                identity, 42, h1, h2, hash('3'), "src/other.bin"),
            "operation ID, raw provenance, and selected path mismatches must fail closed");
    }

    void TestReconcileCreateRefusesTruncatedReviewProjection()
    {
        auto temporary = std::make_shared<TemporaryDirectory>();
        const auto workspace = temporary->Path() / "truncated create review";
        const auto manifest = temporary->Path() / "truncated create review.json";
        std::filesystem::create_directories(workspace / "src");
        std::filesystem::create_directories(workspace / ".bootstrapforge" / "journals");

        std::string manifestText = "{\"version\":1,\"resources\":["
            "{\"id\":\"src\",\"path\":\"/src\",\"kind\":\"directory\"},"
            "{\"id\":\"selected\",\"path\":\"/src/new.bin\",\"kind\":\"file\",\"content\":\"payload\"}";
        constexpr std::size_t DeferredCreateCount = 4'300;
        for (std::size_t index = 0; index < DeferredCreateCount; ++index)
        {
            const std::string suffix = std::to_string(index);
            manifestText += ", {\"id\":\"deferred-" + suffix +
                "\",\"path\":\"/src/deferred-" + suffix +
                ".bin\",\"kind\":\"file\",\"content\":\"\"}";
        }
        manifestText += "],\"relationships\":[]}";
        WriteAll(manifest, manifestText);

        const auto preview = Run({"reconcile-preview", "--workspace",
            PathToUtf8(workspace), "--manifest-file", PathToUtf8(manifest),
            "--select-create", "src/new.bin", "--json"});
        Tests::Require(preview.Result.Code == CLI::CliExitCode::PartialExecution,
            "large selected preview should still produce an explicitly incomplete report");
        const auto previewJson = nlohmann::json::parse(preview.Output);
        const auto& reconciliation = previewJson.at("reconciliationPreview");
        Tests::Require(reconciliation.at("output").at("truncated") == true &&
            reconciliation.at("output").at("reviewableHandoff") == false &&
            reconciliation.at("selectedCreationIntent").at("status") == "ready",
            "fixture should retain typed E2 intent while omitting enough preview evidence to forbid review; output=" +
                reconciliation.at("output").dump() +
                "; intent=" + reconciliation.at("selectedCreationIntent").dump().substr(0, 2048) +
                "; diagnostics=" + previewJson.at("diagnostics").dump().substr(0, 2048));

        const auto& expected = reconciliation;
        const auto manifestHash = expected.at("validatedManifest")
            .at("rawManifestBlake3").get<std::string>();
        const auto reconciliationHash = expected.at("reviewedPreview")
            .at("semanticFingerprint").get<std::string>();
        const auto intentHash = expected.at("selectedCreationIntent")
            .at("intentIdentity").get<std::string>();
        const auto create = Run({"reconcile-create", "--workspace", PathToUtf8(workspace),
            "--manifest-file", PathToUtf8(manifest), "--select-create", "src/new.bin",
            "--operation-id", "77", "--expect-manifest-blake3", manifestHash,
            "--expect-reconciliation-blake3", reconciliationHash,
            "--expect-creation-intent-blake3", intentHash, "--json"},
            "yes\nyes\nyes\nyes\nyes\nyes\n", true);
        const auto createJson = nlohmann::json::parse(create.Output);
        Tests::Require(create.Result.Code == CLI::CliExitCode::PartialExecution &&
            createJson.at("creationPreflight").at("reason") == "preview_projection_incomplete" &&
            createJson.at("creationPreflight").at("storeCalled") == false &&
            createJson.at("creationPreflight").at("callbacksInvoked") == 0 &&
            create.Error.find("Batch scope approval") == std::string::npos &&
            !std::filesystem::exists(workspace / "src" / "new.bin") &&
            std::filesystem::is_empty(workspace / ".bootstrapforge" / "journals"),
            "truncated parent/entry evidence must fail before approvals or Store effects: exit=" +
                std::to_string(static_cast<int>(create.Result.Code)) + " reason=" +
                createJson.value("creationPreflight", nlohmann::json::object())
                    .value("reason", std::string("missing")) + " prompt=" +
                std::to_string(create.Error.find("Batch scope approval") != std::string::npos) +
                " storeCalled=" + createJson.at("creationPreflight").at("storeCalled").dump() +
                " callbacks=" + createJson.at("creationPreflight").at("callbacksInvoked").dump() +
                " handoff=" + reconciliation.at("output").at("reviewableHandoff").dump() +
                " target=" + std::to_string(std::filesystem::exists(workspace / "src" / "new.bin")) +
                " journalsEmpty=" + std::to_string(std::filesystem::is_empty(
                    workspace / ".bootstrapforge" / "journals")));
    }

    void TestReconcileCreatePreflightIdentityAndDirectoryGates()
    {
        const std::string alternateHash = RawFingerprint("different expected identity");
        const std::array<std::string_view, 3> options = {
            "--expect-manifest-blake3", "--expect-reconciliation-blake3",
            "--expect-creation-intent-blake3"};
        for (const auto option : options)
        {
            auto review = MakeReconcileCreateReview(std::string(option));
            auto arguments = ReconcileCreateArguments(review);
            const auto found = std::find(arguments.begin(), arguments.end(), option);
            Tests::Require(found != arguments.end() && std::next(found) != arguments.end(),
                "expected identity argument should exist in the command fixture");
            *std::next(found) = alternateHash;
            const auto result = Run(arguments, "yes\nyes\nyes\nyes\nyes\nyes\n", true);
            const auto json = nlohmann::json::parse(result.Output);
            Tests::Require(result.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
                json.at("creationPreflight").at("reason") == "expected_identity_mismatch" &&
                json.at("creationPreflight").at("storeCalled") == false &&
                result.Error.find("Batch scope approval") == std::string::npos &&
                !std::filesystem::exists(review.Workspace / "src" / "new.bin"),
                "each mismatched expected raw/C2/E2 identity must fail before Store callbacks or effects");
        }

        {
            auto review = MakeReconcileCreateReview("manifest bytes changed");
            std::string reformatted = "{\n  \"version\": 1, \"resources\": ["
                "{\"id\":\"src\",\"path\":\"/src\",\"kind\":\"directory\"},"
                "{\"id\":\"payload\",\"path\":\"/src/new.bin\",\"kind\":\"file\","
                "\"content\":\"bytes \\u0000 here\"}], \"relationships\": []}\n";
            WriteAll(review.ManifestFile, reformatted);
            Tests::Require(ReadAll(review.ManifestFile) == reformatted &&
                RawFingerprint(reformatted) != review.ManifestHash &&
                nlohmann::json::parse(reformatted) == nlohmann::json::parse(review.ManifestText),
                "reconcile-create drift fixture must have changed bytes and equivalent JSON");
            const auto result = Run(ReconcileCreateArguments(review), {}, true);
            const auto json = nlohmann::json::parse(result.Output);
            Tests::Require(result.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
                json.at("creationPreflight").at("reason") == "expected_identity_mismatch" &&
                json.at("creationPreflight").at("actualIdentity").at("manifestBlake3") ==
                    RawFingerprint(reformatted) &&
                json.at("creationPreflight").at("storeCalled") == false &&
                json.at("creationPreflight").at("callbacksInvoked") == 0 &&
                !std::filesystem::exists(review.Workspace / "src" / "new.bin"),
                "raw manifest byte changes must be detected even when JSON semantics are equivalent: exit=" +
                    std::to_string(static_cast<int>(result.Result.Code)) + " expectedOld=" +
                    review.ManifestHash + " expectedNew=" + RawFingerprint(reformatted) +
                    " report=" + result.Output + " error=" + result.Error);
        }

        {
            auto review = MakeReconcileCreateReview("C2 scope changed");
            WriteAll(review.Workspace / "unmanaged-extra.txt", "scope changed");
            const auto result = Run(ReconcileCreateArguments(review), {}, true);
            const auto json = nlohmann::json::parse(result.Output);
            Tests::Require(result.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
                json.at("creationPreflight").at("reason") == "expected_identity_mismatch" &&
                json.at("creationPreflight").at("actualIdentity").at("reconciliationBlake3") !=
                    review.ReconciliationHash &&
                !std::filesystem::exists(review.Workspace / "src" / "new.bin"),
                "a fresh C2 scope change must block before prompts or Store effects");
        }

        {
            auto review = MakeReconcileCreateReview("destination appears during approval");
            const auto destination = review.Workspace / "src" / "new.bin";
            constexpr std::string_view competitor = "externally-created-during-approval";
            MutatingInputBuffer inputBuffer("yes\nyes\nyes\nyes\nyes\nyes\n", [&]
            {
                WriteAll(destination, competitor);
            }, 12);
            std::istream input(&inputBuffer);
            std::ostringstream output;
            std::ostringstream error;
            const auto cliResult = CLI::CliApplication{}.Run(
                ReconcileCreateArguments(review), input, output, error, true);
            const auto json = nlohmann::json::parse(output.str());
            Tests::Require(cliResult.Code != CLI::CliExitCode::Success &&
                ReadAll(destination) == competitor &&
                json.at("creation").at("installation").at("renameSucceeded") == false &&
                json.at("creation").at("workspaceMutation").at("confirmed") == false &&
                std::filesystem::is_empty(review.Workspace / ".bootstrapforge" / "journals"),
                "a competing destination created during an approval must be preserved and block creation");
        }

        {
            auto review = MakeReconcileCreateReview("missing journals", "src/new.bin",
                R"json("desired")json", false);
            const auto result = Run(ReconcileCreateArguments(review),
                "yes\nyes\nyes\nyes\nyes\nyes\n", true);
            const auto json = nlohmann::json::parse(result.Output);
            Tests::Require(result.Result.Code == CLI::CliExitCode::FilesystemFailure &&
                (json.at("creation").at("status") == "blocked" ||
                    json.at("creation").at("status") == "failed") &&
                !std::filesystem::exists(review.Workspace / ".bootstrapforge" / "journals") &&
                !std::filesystem::exists(review.Workspace / "src" / "new.bin"),
                "missing protected journal directories must be refused without initialization: exit=" +
                    std::to_string(static_cast<int>(result.Result.Code)) + " status=" +
                    json.at("creation").at("status").get<std::string>() + " reason=" +
                    json.at("creation").at("reason").get<std::string>() + " dirExists=" +
                    std::to_string(std::filesystem::exists(review.Workspace / ".bootstrapforge" / "journals")) +
                    " workspaceChanged=" + json.at("workspaceChanged").dump() +
                    " possible=" + json.at("creation").at("workspaceMutation").at("possible").dump() +
                    " uncertain=" + json.at("creation").at("workspaceMutation").at("outcomeUncertain").dump());
        }

        {
            auto review = MakeReconcileCreateReview("preexisting operation collision");
            const auto journals = review.Workspace / ".bootstrapforge" / "journals";
            const auto collision = journals / "create-intent-9.bfjournal";
            WriteAll(collision, "foreign sentinel");
            RefreshReconcileCreateReview(review);
            const auto before = ReadAll(collision);
            const auto result = Run(ReconcileCreateArguments(review, "9"),
                "yes\nyes\nyes\nyes\nyes\nyes\n", true);
            const auto json = nlohmann::json::parse(result.Output);
            Tests::Require(json.contains("creation"),
                "operation collision fixture should reach Store instead of failing CLI preflight: " +
                    result.Output);
            Tests::Require(result.Result.Code == CLI::CliExitCode::FilesystemFailure &&
                (json.at("creation").at("status") == "blocked" ||
                    json.at("creation").at("status") == "failed" ||
                    json.at("creation").at("status") == "changed") &&
                ReadAll(collision) == before &&
                !std::filesystem::exists(review.Workspace / "src" / "new.bin"),
                "an occupied deterministic operation record name must not be overwritten or retried: status=" +
                    json.at("creation").at("status").get<std::string>() + " reason=" +
                    json.at("creation").at("reason").get<std::string>() + " collision=" +
                    ReadAll(collision));
        }

        {
            TemporaryDirectory temporary;
            const auto missingWorkspace = temporary.Path() / "not-created";
            const auto missingManifest = temporary.Path() / "missing-manifest.json";
            auto review = MakeReconcileCreateReview("noninteractive template");
            auto arguments = ReconcileCreateArguments(review);
            const auto workspaceArgument = std::find(arguments.begin(), arguments.end(), "--workspace");
            *std::next(workspaceArgument) = PathToUtf8(missingWorkspace);
            const auto manifestArgument = std::find(arguments.begin(), arguments.end(), "--manifest-file");
            *std::next(manifestArgument) = PathToUtf8(missingManifest);
            const auto result = Run(arguments, "yes\nyes\nyes\nyes\nyes\nyes\n", false);
            const auto json = nlohmann::json::parse(result.Output);
            Tests::Require(result.Result.Code == CLI::CliExitCode::ApprovalRequired &&
                json.at("creationPreflight").at("status") == "approval_required" &&
                json.at("creationPreflight").at("manifestFileObservations") == 0 &&
                !std::filesystem::exists(missingWorkspace) &&
                !std::filesystem::exists(missingManifest) &&
                result.Error.find("Authorize") == std::string::npos,
                "noninteractive reconcile-create must refuse before manifest/workspace IO or consuming approval input");
        }
    }

    void TestReconciliationPreviewHandoffPolicy()
    {
        using Status = Infrastructure::Reconciliation::LiveReconciliationStatus;
        using Exit = CLI::CliExitCode;
        using CLI::Details::ReconciliationPreviewOutputOmitted;
        using CLI::Details::ReconciliationPreviewExitCode;
        using CLI::Details::ReconciliationPreviewHandoffAllowed;

        Tests::Require(ReconciliationPreviewExitCode(Status::Match, true, true, false) ==
                Exit::Success &&
            ReconciliationPreviewHandoffAllowed(Exit::Success, true, true, false),
            "a complete matching preview should be eligible for review handoff");
        const bool upstreamDiagnosticsOnlyOmitted =
            ReconciliationPreviewOutputOmitted(false, true, false, false);
        Tests::Require(ReconciliationPreviewExitCode(Status::Match, true, true,
                upstreamDiagnosticsOnlyOmitted) == Exit::PartialExecution &&
            !ReconciliationPreviewHandoffAllowed(Exit::Success, true, true,
                upstreamDiagnosticsOnlyOmitted),
            "upstream-only diagnostic omissions must keep handoff incomplete");

        for (const auto status : {Status::Blocked, Status::Unsupported, Status::Unverifiable})
        {
            Tests::Require(ReconciliationPreviewExitCode(status, false, false, true) ==
                    Exit::FilesystemFailure &&
                !ReconciliationPreviewHandoffAllowed(Exit::FilesystemFailure,
                    false, false, true),
                "native blocked, unsupported, and unverifiable states must retain exit 7 under omission");
        }
        for (const auto status : {Status::Changed, Status::Incomplete})
        {
            Tests::Require(ReconciliationPreviewExitCode(status, false, false, false) ==
                    Exit::PartialExecution &&
                ReconciliationPreviewExitCode(status, false, false, true) ==
                    Exit::PartialExecution &&
                !ReconciliationPreviewHandoffAllowed(Exit::PartialExecution,
                    false, false, true),
                "changed and incomplete observations must remain exit 8 and nonreviewable");
        }
        Tests::Require(ReconciliationPreviewExitCode(Status::Match, false, true, false) ==
                Exit::FilesystemFailure &&
            ReconciliationPreviewExitCode(Status::Match, true, false, false) ==
                Exit::FilesystemFailure,
            "a Match enum without both exact match facts must not report success");
        Tests::Require(!ReconciliationPreviewHandoffAllowed(Exit::PartialExecution,
                true, true, false) &&
            !ReconciliationPreviewHandoffAllowed(Exit::Success, false, true, false) &&
            !ReconciliationPreviewHandoffAllowed(Exit::Success, true, false, false),
            "final serialization must not upgrade a nonzero or initially ineligible report");
    }

    void TestExpectedReconciliationCreationIdentity()
    {
        using Infrastructure::Generation::ExactFileCreationIntentPreparer;
        using CLI::Details::ExpectedReconciliationCreationIdentity;

        TemporaryDirectory workspace;
        std::filesystem::create_directories(workspace.Path() / "src");
        const std::string manifest =
            R"json({"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"empty","path":"/src/empty.txt","kind":"file","content":""}],"relationships":[]})json";
        auto desired = Infrastructure::Validation::DesiredManifestValidator{}.ValidateBytes(manifest);
        Tests::Require(desired.Status() == Application::Manifest::DesiredManifestValidationStatus::Ready &&
            desired.Desired() != nullptr,
            "expected-identity fixture should produce validated desired bytes");

        auto snapshot = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(
            workspace.Path());
        if (snapshot.Status != Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete)
        {
            std::cout << "[SKIP] Expected E2 identity helper needs the supported Windows scanner\n";
            return;
        }
        auto preview = Infrastructure::Reconciliation::ReconciliationPreviewBuilder{}.Build(
            desired, snapshot);
        Tests::Require(preview.IsValid() &&
            preview.Status() == Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
            "expected-identity fixture should produce ready C2 evidence");

        auto prepared = ExactFileCreationIntentPreparer{}.Prepare(
            desired, preview, "src/empty.txt");
        Tests::Require(prepared.Succeeded(),
            "expected-identity fixture should produce a typed E2 intent");
        const auto& intent = *prepared.Intent;
        ExpectedReconciliationCreationIdentity expected{
            intent.Binding().RawManifestHash,
            intent.Binding().C2SemanticFingerprint,
            intent.IntentIdentity(),
            "src/empty.txt"};
        using CLI::Details::MatchesExpectedReconciliationCreationIdentity;
        Tests::Require(MatchesExpectedReconciliationCreationIdentity(prepared, expected),
            "matching typed raw, C2, E2, path, and default-policy evidence should match");

        const std::string differentBytes = "different expected identity";
        const auto alternateHash = Infrastructure::Cryptography::Hashing::Blake3Hasher{}
            .Compute(std::as_bytes(std::span(differentBytes.data(), differentBytes.size())));
        auto changed = expected;
        changed.RawManifestHash = alternateHash;
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a changed raw-manifest hash must fail expected-identity matching");
        changed = expected;
        changed.C2SemanticFingerprint = alternateHash;
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a changed C2 semantic fingerprint must fail expected-identity matching");
        changed = expected;
        changed.E2IntentFingerprint = alternateHash;
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a changed E2 intent fingerprint must fail expected-identity matching");
        changed = expected;
        changed.SelectedRelativePath = "src/other.txt";
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a different exact selected path must fail expected-identity matching");
        changed = expected;
        changed.RawManifestHash.reset();
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a missing required raw hash must not act as an empty sentinel");
        changed = expected;
        changed.C2SemanticFingerprint.reset();
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a missing required C2 hash must not act as an empty sentinel");
        changed = expected;
        changed.E2IntentFingerprint.reset();
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a missing required E2 hash must not act as an empty sentinel");
        changed = expected;
        changed.RawManifestHash = Domain::Types::Hash{};
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a present but empty raw-manifest hash must be rejected");
        changed = expected;
        changed.C2SemanticFingerprint = Domain::Types::Hash{};
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a present but empty C2 semantic hash must be rejected");
        changed = expected;
        changed.E2IntentFingerprint = Domain::Types::Hash{};
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, changed),
            "a present but empty E2 intent hash must be rejected");

        auto unready = ExactFileCreationIntentPreparer{}.Prepare(
            desired, preview, "src/not-selected.txt");
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(unready, expected),
            "unready E2 evidence must fail expected-identity matching");
        auto narrowerLimits = Infrastructure::Generation::ExactFileCreationIntentLimits{};
        --narrowerLimits.MaxPathBytes;
        auto nonDefaultPolicy = ExactFileCreationIntentPreparer{}.Prepare(
            desired, preview, "src/empty.txt", narrowerLimits);
        Tests::Require(nonDefaultPolicy.Succeeded() &&
            !MatchesExpectedReconciliationCreationIdentity(nonDefaultPolicy, expected),
            "otherwise-ready E2 evidence under different applied limits must not match the default-policy handoff");
        auto moved = std::move(prepared);
        Tests::Require(!MatchesExpectedReconciliationCreationIdentity(prepared, expected) &&
            MatchesExpectedReconciliationCreationIdentity(moved, expected),
            "moved-from E2 evidence must not satisfy the comparison");
    }

    void TestReadOnlyReconcilePreviewScopeExclusions()
    {
        auto temporary = std::make_shared<TemporaryDirectory>();
        const auto workspace = temporary->Path() / "read-only scoped preview";
        const auto manifest = temporary->Path() / "read-only scoped preview.json";
        std::filesystem::create_directories(workspace / "generated");
        std::filesystem::create_directories(workspace / "cache");
        WriteAll(workspace / "generated" / "secret.bin", "generated secret payload");
        WriteAll(workspace / "cache" / "cache.bin", "cache payload");
        WriteAll(workspace / "visible.txt", "visible");
        WriteAll(manifest, R"json({"version":1,"resources":[],"relationships":[]})json");

        const auto cli = Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
            "--manifest-file", PathToUtf8(manifest),
            "--exclude-scope", "generated", "--exclude-scope", "cache", "--json"});
        Tests::Require(cli.Result.Code == CLI::CliExitCode::Success,
            "read-only preview should accept repeated exact scope exclusions: " +
                cli.Output + "\n" + cli.Error);
        const auto json = nlohmann::json::parse(cli.Output);
        const auto& preview = json.at("reconciliationPreview");
        const auto& reviewed = preview.at("reviewedPreview");
        Tests::Require(preview.at("initialScan").at("policyVersion") ==
                "bf-win-physical-scan-v1-explicit-scope" &&
            reviewed.at("scanPolicyVersion") == "bf-win-physical-scan-v1-explicit-scope" &&
            reviewed.at("scanLimits").at("explicitScopeExclusions") ==
                nlohmann::json::array({"generated", "cache"}),
            "the report should bind exact scope inputs to a distinct scan policy");
        Tests::Require(reviewed.at("status") == "ready" &&
            preview.at("liveRevalidation").at("status") == "match" &&
            preview.at("liveRevalidation").at("scopeComparisonMatches") == true,
            "C2 and C3 should repeat the same read-only scope and match identities");
        Tests::Require(std::any_of(reviewed.at("exclusions").begin(),
                reviewed.at("exclusions").end(), [](const auto& exclusion)
                {
                    return exclusion.at("relativePath") == "generated" &&
                        exclusion.at("reason") == "configured_scope";
                }) &&
            std::any_of(reviewed.at("exclusions").begin(),
                reviewed.at("exclusions").end(), [](const auto& exclusion)
                {
                    return exclusion.at("relativePath") == "cache" &&
                        exclusion.at("reason") == "configured_scope";
                }) &&
            cli.Output.find("secret.bin") == std::string::npos &&
            cli.Output.find("cache.bin") == std::string::npos,
            "selected roots are reported as unknown without exposing their descendants");

        const auto selected = Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
            "--manifest-file", PathToUtf8(manifest), "--exclude-scope", "generated",
            "--select-create", "new.txt", "--json"});
        const auto selectedJson = nlohmann::json::parse(selected.Output);
        Tests::Require(selected.Result.Code == CLI::CliExitCode::InvalidArguments &&
            selectedJson.at("status") == "invalid_arguments" &&
            selectedJson.at("workspaceChanged") == false,
            "explicit scopes must not enter selected-create review");
        const auto updates = Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
            "--manifest-file", PathToUtf8(manifest), "--exclude-scope", "generated",
            "--review-updates", "--json"});
        const auto updatesJson = nlohmann::json::parse(updates.Output);
        Tests::Require(updates.Result.Code == CLI::CliExitCode::InvalidArguments &&
            updatesJson.at("status") == "invalid_arguments" &&
            updatesJson.at("workspaceChanged") == false,
            "explicit scopes must not enter D2A update review");
    }

    void TestReconcilePreviewUpdateBatchReviewAndTypedIdentity()
    {
        using Infrastructure::Generation::LiveExistingFileReplacementPreparer;
        using Infrastructure::Generation::LiveExistingFileReplacementStatus;
        using Infrastructure::Reconciliation::ReconciliationPreviewBuilder;
        using Infrastructure::Filesystem::PhysicalFilesystemScanner;

        auto temporary = std::make_shared<TemporaryDirectory>();
        const auto workspace = temporary->Path() / "D3 update review";
        const auto manifest = temporary->Path() / "D3 update review.json";
        std::filesystem::create_directories(workspace / "src");
        const std::string beforeA("old\0A", 5);
        const std::string beforeB("old B", 5);
        WriteAll(workspace / "src" / "a.bin", beforeA);
        WriteAll(workspace / "src" / "b.bin", beforeB);
        WriteAll(workspace / "src" / "extra.bin", "unmanaged sentinel");
        const std::string manifestText =
            R"json({"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"a","path":"/src/a.bin","kind":"file","content":"new\u0000A"},{"id":"b","path":"/src/b.bin","kind":"file","content":"new B"},{"id":"create","path":"/src/deferred.bin","kind":"file","content":"create later"}],"relationships":[]})json";
        WriteAll(manifest, manifestText);

        const auto runReview = [&]()
        {
            return Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest), "--review-updates", "--json"});
        };
        const auto cli = runReview();
        Tests::Require(cli.Result.Code == CLI::CliExitCode::Success,
            "D3 update batch review should complete read-only C1/C2/C3 plus D2A: " +
                cli.Output + "\n" + cli.Error);
        const auto json = nlohmann::json::parse(cli.Output);
        const auto& preview = json.at("reconciliationPreview");
        const auto& update = preview.at("updateBatchReview");
        Tests::Require(update.at("status") == "ready" &&
            update.at("reason") == "none" && update.at("reviewable") == true &&
            update.at("executionAuthority") == false &&
            update.at("approvalEstablished") == false &&
            update.at("journalPublished") == false &&
            update.at("freshAfterReturn") == false,
            "a Ready D3 review is only a read-only typed handoff, not authority or publication");
        Tests::Require(update.at("scope") ==
                "all_reviewed_existing_regular_file_update_candidates" &&
            update.at("orderedTargetsSourceCount") == 2 &&
            update.at("orderedTargetsReturned") == 2 &&
            update.at("orderedTargetsOmitted") == 0 &&
            update.at("orderedTargets").size() == 2 &&
            update.at("orderedTargets").at(0).at("relativePath") == "src/a.bin" &&
            update.at("orderedTargets").at(1).at("relativePath") == "src/b.bin",
            "D1's canonical order should cover every reviewed existing-file update");
        const auto& first = update.at("orderedTargets").at(0);
        Tests::Require(first.at("before").at("sizeBytes") == beforeA.size() &&
            first.at("before").at("rawBlake3") == RawFingerprint(beforeA) &&
            first.at("after").at("sizeBytes") == 5 &&
            first.at("after").at("rawBlake3") == RawFingerprint(std::string("new\0A", 5)) &&
            first.at("currentPhysicalId").get<std::string>().size() != 0,
            "update rows should expose exact default-stream sizes, raw hashes, and observed physical IDs");
        for (const auto& hashField : {"d1BatchBlake3", "journalPayloadIntegrityBlake3",
                "journalEncodedBlake3", "rawManifestBlake3", "c2SemanticFingerprint",
                "workspaceRootIdentityBlake3"})
            Tests::Require(update.at(hashField).get<std::string>().size() == 64,
                "only actual typed D2A/D1/v1 values should supply full BLAKE3 identities");
        Tests::Require(update.at("v1JournalVersion") == 1 &&
            update.at("journalEncodedBytes").get<std::size_t>() != 0 &&
            update.at("defaultStreamScope").at("preservesAclTimestampsAttributesOrAds") == false &&
            update.at("deferredScope").at("deferredCreateCandidates") == 1 &&
            update.at("deferredScope").at("informationalUnmanagedExtras") == 1 &&
            update.at("deferredScope").at("source") == "reviewed_c2_preview" &&
            update.at("deferredScope").at("reviewedUpdateCandidates") == 2 &&
            update.at("deferredScope").at("unchangedEntries").get<std::size_t>() > 0 &&
            update.at("deferredScope").at("conflicts") == 0 &&
            update.at("freshD2aScope").at("source") == "fresh_d2a_rebuilt_preview" &&
            update.at("freshD2aScope").at("classificationComplete") == true &&
            update.at("freshD2aScope").at("reviewedUpdateCandidates") == 2 &&
            update.at("freshD2aScope").at("deferredCreateCandidates") == 1 &&
            update.at("freshD2aScope").at("informationalUnmanagedExtras") == 1 &&
            update.at("freshD2aScope").at("unchangedEntriesObserved").get<std::size_t>() > 0 &&
            update.at("freshD2aScope").at("conflictsObserved") == 0 &&
            update.at("metrics").at("d2aPhysicalScanMetricsAvailable") == true &&
            update.at("metrics").at("d2aRebuiltPreviewMetricsAvailable") == true &&
            update.at("metrics").at("candidateClassificationComplete") == true &&
            update.at("metrics").at("targetVerificationMetricsAvailable") == true &&
            update.at("reviewedIdentity").at("c2SemanticFingerprint") ==
                update.at("observedIdentity").at("c2SemanticFingerprint") &&
            update.at("observedWorkspaceRootIdentityBlake3").get<std::string>().size() == 64,
            "review must disclose the actual v1 artifact, deferred creates/extras, and byte-only metadata scope");
        Tests::Require(preview.at("observationCounts").at("manifestValidatedEvidenceObservations") == 1 &&
            preview.at("observationCounts").at("manifestFileReadAttemptCount").is_null() &&
            preview.at("observationCounts").at("manifestInputBytesRead") == manifestText.size() &&
            preview.at("observationCounts").at("workspaceFullScans").at("initialC2") == 1 &&
            preview.at("observationCounts").at("workspaceFullScans").at("c3Revalidation") == 1 &&
            preview.at("observationCounts").at("workspaceFullScans").at("d2aUpdateBinding") == 1 &&
            preview.at("observationCounts").at("workspaceFullScans").at("total") == 3,
            "the output must identify the extra D2A full scan instead of calling it C3 evidence");
        const std::string privateBytes("new\0A", 5);
        Tests::Require(cli.Output.find(privateBytes) == std::string::npos &&
            cli.Output.find(beforeA) == std::string::npos &&
            cli.Output.find(PathToUtf8(workspace)) == std::string::npos &&
            cli.Output.find(PathToUtf8(manifest)) == std::string::npos &&
            ReadAll(workspace / "src" / "a.bin") == beforeA &&
            ReadAll(workspace / "src" / "b.bin") == beforeB &&
            !std::filesystem::exists(workspace / ".bootstrapforge"),
            "D3 preview must disclose neither bytes nor absolute paths and must not modify or initialize the workspace");
        const auto repeat = runReview();
        const auto repeatJson = nlohmann::json::parse(repeat.Output);
        Tests::Require(repeat.Result.Code == CLI::CliExitCode::Success &&
            repeatJson.at("reconciliationPreview").at("updateBatchReview").at("d1BatchBlake3") ==
                update.at("d1BatchBlake3") &&
            repeatJson.at("reconciliationPreview").at("updateBatchReview").at("journalEncodedBlake3") ==
                update.at("journalEncodedBlake3"),
            "unchanged update evidence should prepare stable typed D1 and encoded-record identities");

        auto desiredResult = Infrastructure::Validation::DesiredManifestValidator{}
            .ValidateFile(manifest);
        Tests::Require(desiredResult.Status() ==
                Application::Manifest::DesiredManifestValidationStatus::Ready &&
            desiredResult.Desired() != nullptr,
            "D1 expected-identity fixture should validate the same owned manifest bytes");
        auto snapshot = PhysicalFilesystemScanner{}.ScanDetailed(workspace);
        if (snapshot.Status != Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete)
        {
            std::cout << "[SKIP] D3 typed expected-identity helper requires supported Windows D2A binding\n";
            return;
        }
        auto reviewed = ReconciliationPreviewBuilder{}.Build(desiredResult, snapshot);
        auto prepared = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            desiredResult, reviewed, workspace);
        Tests::Require(prepared.Status() == LiveExistingFileReplacementStatus::Ready &&
            prepared.Succeeded() && prepared.Prepared() && prepared.Prepared()->Provenance(),
            "expected-identity fixture should produce actual checked D2A/D1 evidence");
        const auto& provenance = *prepared.Prepared()->Provenance();
        CLI::Details::ExpectedReconciliationUpdateIdentity expected{
            provenance.RawManifestHash(), provenance.C2SemanticFingerprint(),
            provenance.BatchIdentity()};
        using CLI::Details::MatchesExpectedReconciliationUpdateIdentity;
        Tests::Require(MatchesExpectedReconciliationUpdateIdentity(prepared, expected),
            "typed expected raw/C2/D1 identities should match only the actual D2A result");
        const auto alternate = Infrastructure::Cryptography::Hashing::Blake3Hasher{}
            .Compute(std::as_bytes(std::span("alternate", 9)));
        auto changed = expected;
        changed.RawManifestHash = alternate;
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "raw manifest mismatch must reject the update handoff");
        changed = expected;
        changed.C2SemanticFingerprint = alternate;
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "C2 scope mismatch must reject the update handoff");
        changed = expected;
        changed.D1BatchIdentity = alternate;
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "D1 batch mismatch must reject the update handoff");
        changed = expected;
        changed.RawManifestHash.reset();
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "missing required raw identity must not match");
        changed = expected;
        changed.C2SemanticFingerprint.reset();
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "missing required C2 identity must not match");
        changed = expected;
        changed.D1BatchIdentity.reset();
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "missing required D1 identity must not match");
        changed = expected;
        changed.D1BatchIdentity = Domain::Types::Hash{};
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, changed),
            "present but empty D1 identity must not match");
        auto moved = std::move(prepared);
        Tests::Require(!MatchesExpectedReconciliationUpdateIdentity(prepared, expected) &&
            MatchesExpectedReconciliationUpdateIdentity(moved, expected),
            "moved-from D2A results must not satisfy the expected update identity");

        auto mixedRoot = temporary->Path() / "D3 mixed-case workspace";
        auto mixedManifestPath = temporary->Path() / "D3 mixed-case manifest.json";
        std::filesystem::create_directories(mixedRoot / "nested");
        const std::vector<std::pair<std::string, std::string>> mixedFiles{
            {"B.txt", "old root uppercase"}, {"a.txt", "old root lowercase"},
            {"nested/B.txt", "old nested uppercase"}, {"nested/a.txt", "old nested lowercase"}};
        for (const auto& [relative, bytes] : mixedFiles)
            WriteAll(mixedRoot / relative, bytes);
        const std::string mixedManifestText =
            R"json({"version":1,"resources":[{"id":"nested","path":"/nested","kind":"directory"},{"id":"root-upper","path":"/B.txt","kind":"file","content":"new root uppercase"},{"id":"root-lower","path":"/a.txt","kind":"file","content":"new root lowercase"},{"id":"nested-upper","path":"/nested/B.txt","kind":"file","content":"new nested uppercase"},{"id":"nested-lower","path":"/nested/a.txt","kind":"file","content":"new nested lowercase"}],"relationships":[]})json";
        WriteAll(mixedManifestPath, mixedManifestText);
        auto mixedDesired = Infrastructure::Validation::DesiredManifestValidator{}
            .ValidateBytes(mixedManifestText);
        auto mixedSnapshot = PhysicalFilesystemScanner{}.ScanDetailed(mixedRoot);
        auto mixedReviewed = ReconciliationPreviewBuilder{}.Build(mixedDesired, mixedSnapshot);
        auto mixedPrepared = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            mixedDesired, mixedReviewed, mixedRoot);
        Tests::Require(mixedPrepared.Status() == LiveExistingFileReplacementStatus::Ready &&
                mixedPrepared.Prepared() && mixedPrepared.Prepared()->Provenance() &&
                mixedPrepared.Prepared()->Record(),
            "mixed-case targets should produce typed D1/v1 evidence");
        const auto& mixedProvenance = *mixedPrepared.Prepared()->Provenance();
        const auto& mixedRecordEntries = mixedPrepared.Prepared()->Record()->Entries();
        CLI::Details::ExpectedReconciliationUpdateIdentity mixedExpected{
            mixedProvenance.RawManifestHash(), mixedProvenance.C2SemanticFingerprint(),
            mixedProvenance.BatchIdentity()};
        const std::array<std::string_view, 4> canonicalMixedOrder{
            "a.txt", "B.txt", "nested/a.txt", "nested/B.txt"};
        Tests::Require(CLI::Details::MatchesExpectedReconciliationUpdateIdentity(
                mixedPrepared, mixedExpected) &&
            mixedProvenance.Targets().size() == canonicalMixedOrder.size() &&
            mixedRecordEntries.size() == canonicalMixedOrder.size(),
            "mixed-case D1 evidence should pass the typed expected-identity matcher");
        for (std::size_t index = 0; index < canonicalMixedOrder.size(); ++index)
            Tests::Require(mixedProvenance.Targets()[index].RelativePath() == canonicalMixedOrder[index] &&
                mixedRecordEntries[index].RelativePath() == canonicalMixedOrder[index],
                "typed targets and encoded v1 entries must retain D1 folded path order");
        Tests::Require(CLI::Details::MatchesExpectedReconciliationUpdateIdentity(
                mixedPrepared, mixedExpected) &&
            ReadAll(mixedRoot / "a.txt") == "old root lowercase" &&
            ReadAll(mixedRoot / "B.txt") == "old root uppercase" &&
            ReadAll(mixedRoot / "nested" / "a.txt") == "old nested lowercase" &&
            ReadAll(mixedRoot / "nested" / "B.txt") == "old nested uppercase" &&
            !std::filesystem::exists(mixedRoot / ".bootstrapforge"),
            "mixed-case typed review must remain read-only");

        const std::string formattedManifest =
            R"json({ "version" : 1, "resources" : [ { "id" : "src", "path" : "/src", "kind" : "directory" }, { "id" : "a", "path" : "/src/a.bin", "kind" : "file", "content" : "new\u0000A" }, { "id" : "b", "path" : "/src/b.bin", "kind" : "file", "content" : "new B" }, { "id" : "create", "path" : "/src/deferred.bin", "kind" : "file", "content" : "create later" } ], "relationships" : [ ] })json";
        auto formattedDesired = Infrastructure::Validation::DesiredManifestValidator{}
            .ValidateBytes(formattedManifest);
        auto formattedSnapshot = PhysicalFilesystemScanner{}.ScanDetailed(workspace);
        auto formattedPreview = ReconciliationPreviewBuilder{}.Build(
            formattedDesired, formattedSnapshot);
        auto formattedBatch = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            formattedDesired, formattedPreview, workspace);
        Tests::Require(formattedDesired.Status() ==
                Application::Manifest::DesiredManifestValidationStatus::Ready &&
            formattedBatch.Status() == LiveExistingFileReplacementStatus::Ready &&
            formattedBatch.Prepared() && formattedBatch.Prepared()->Provenance() &&
            formattedBatch.Prepared()->Provenance()->RawManifestHash() != expected.RawManifestHash.value() &&
            formattedBatch.Prepared()->Provenance()->C2SemanticFingerprint() ==
                expected.C2SemanticFingerprint.value() &&
            formattedBatch.Prepared()->Provenance()->BatchIdentity() !=
                expected.D1BatchIdentity.value() &&
            !MatchesExpectedReconciliationUpdateIdentity(formattedBatch, expected),
            "raw formatting changes must alter raw and D1 identities even when C2 semantics are unchanged");

        WriteAll(workspace / "src" / "a.bin", "changed original bytes");
        auto changedSnapshot = PhysicalFilesystemScanner{}.ScanDetailed(workspace);
        auto changedPreview = ReconciliationPreviewBuilder{}.Build(
            formattedDesired, changedSnapshot);
        auto changedBatch = LiveExistingFileReplacementPreparer{}.PrepareExistingFileUpdates(
            formattedDesired, changedPreview, workspace);
        Tests::Require(changedBatch.Status() == LiveExistingFileReplacementStatus::Ready &&
            changedBatch.Prepared() && changedBatch.Prepared()->Provenance() &&
            changedBatch.Prepared()->Provenance()->C2SemanticFingerprint() !=
                formattedBatch.Prepared()->Provenance()->C2SemanticFingerprint() &&
            changedBatch.Prepared()->Provenance()->BatchIdentity() !=
                formattedBatch.Prepared()->Provenance()->BatchIdentity() &&
            !MatchesExpectedReconciliationUpdateIdentity(changedBatch, expected),
            "changed target bytes and physical scan scope must produce a different typed D1 handoff");

        auto noOpRoot = temporary->Path() / "D3 no-op workspace";
        auto noOpManifest = temporary->Path() / "D3 no-op manifest.json";
        std::filesystem::create_directories(noOpRoot / "src");
        WriteAll(noOpRoot / "src" / "same.txt", "same");
        const std::string noOpText =
            R"json({"version":1,"resources":[{"id":"src","path":"/src","kind":"directory"},{"id":"same","path":"/src/same.txt","kind":"file","content":"same"},{"id":"create","path":"/src/later.txt","kind":"file","content":"later"}],"relationships":[]})json";
        WriteAll(noOpManifest, noOpText);
        const auto noOp = Run({"reconcile-preview", "--workspace", PathToUtf8(noOpRoot),
            "--manifest-file", PathToUtf8(noOpManifest), "--review-updates", "--json"});
        const auto noOpJson = nlohmann::json::parse(noOp.Output);
        const auto& noOpReview = noOpJson.at("reconciliationPreview").at("updateBatchReview");
        Tests::Require(noOp.Result.Code == CLI::CliExitCode::Success &&
            noOpReview.at("status") == "not_required" && noOpReview.at("notRequired") == true &&
            noOpReview.at("reviewable") == false && noOpReview.at("d1BatchBlake3").is_null() &&
            noOpReview.at("orderedTargetsSourceCount") == 0 &&
            noOpReview.at("deferredScope").at("reviewedUpdateCandidates") == 0 &&
            noOpReview.at("deferredScope").at("unchangedEntries").get<std::size_t>() > 0 &&
            noOpReview.at("freshD2aScope").at("classificationComplete") == true &&
            noOpReview.at("freshD2aScope").at("reviewedUpdateCandidates") == 0 &&
            noOpReview.at("freshD2aScope").at("unchangedEntriesObserved").get<std::size_t>() > 0 &&
            noOpReview.at("freshD2aScope").at("conflictsObserved") == 0 &&
            noOpReview.at("metrics").at("targetVerificationMetricsAvailable") == true &&
            noOpReview.at("deferredScope").at("deferredCreateCandidates") == 1 &&
            !std::filesystem::exists(noOpRoot / "src" / "later.txt") &&
            !std::filesystem::exists(noOpRoot / ".bootstrapforge"),
            "create-only or unchanged scope must be an explicit no-op without invented D1 identity or writes");

        auto largeRoot = temporary->Path() / "D3 bounded update workspace";
        auto largeManifest = temporary->Path() / "D3 bounded update manifest.json";
        std::filesystem::create_directories(largeRoot / "src" / "updates");
        constexpr std::size_t UpdateCount = 2'100;
        std::string largeText = "{\"version\":1,\"resources\":["
            "{\"id\":\"src\",\"path\":\"/src\",\"kind\":\"directory\"},"
            "{\"id\":\"updates\",\"path\":\"/src/updates\",\"kind\":\"directory\"}";
        for (std::size_t index = 0; index < UpdateCount; ++index)
        {
            const std::string suffix = std::to_string(index);
            const std::string name = "target-" + std::string(5 - suffix.size(), '0') +
                suffix + "-bounded-review-path-component-with-extra-length.bin";
            WriteAll(largeRoot / "src" / "updates" / name, "O");
            largeText += ", {\"id\":\"id-" + suffix + "\",\"path\":\"/src/updates/" +
                name + "\",\"kind\":\"file\",\"content\":\"N\"}";
        }
        largeText += "],\"relationships\":[]}";
        WriteAll(largeManifest, largeText);
        const auto bounded = Run({"reconcile-preview", "--workspace", PathToUtf8(largeRoot),
            "--manifest-file", PathToUtf8(largeManifest), "--review-updates", "--json"});
        const auto boundedJson = nlohmann::json::parse(bounded.Output);
        const auto& boundedPreview = boundedJson.at("reconciliationPreview");
        const auto& boundedUpdate = boundedPreview.at("updateBatchReview");
        Tests::Require(bounded.Result.Code == CLI::CliExitCode::PartialExecution &&
            boundedPreview.at("output").at("truncated") == true &&
            boundedPreview.at("output").at("reviewableHandoff") == false &&
            boundedUpdate.at("status") == "ready" &&
            boundedUpdate.at("reviewable") == false &&
            boundedUpdate.at("orderedTargetsSourceCount") == UpdateCount &&
            boundedUpdate.at("orderedTargetsReturned").get<std::size_t>() +
                boundedUpdate.at("orderedTargetsOmitted").get<std::size_t>() == UpdateCount &&
            bounded.Output.size() <= CLI::Details::MaxSchemaV1RecoveryJsonBytes &&
            !std::filesystem::exists(largeRoot / ".bootstrapforge"),
            "bounded update rows or upstream C3 evidence omissions must keep a Ready batch nonreviewable; exit=" +
                std::to_string(static_cast<int>(bounded.Result.Code)) +
                "; output=" + boundedPreview.at("output").dump() +
                "; batch=" + boundedUpdate.dump().substr(0, 2048) +
                "; diagnostics=" + boundedJson.at("diagnostics").dump().substr(0, 2048));

        const auto duplicate = Run({"reconcile-preview", "--workspace", PathToUtf8(noOpRoot),
            "--manifest-file", PathToUtf8(noOpManifest), "--review-updates",
            "--review-updates", "--json"});
        const auto mixed = Run({"reconcile-preview", "--workspace", PathToUtf8(noOpRoot),
            "--manifest-file", PathToUtf8(noOpManifest), "--review-updates",
            "--select-create", "src/later.txt", "--json"});
        Tests::Require(duplicate.Result.Code == CLI::CliExitCode::InvalidArguments &&
            mixed.Result.Code == CLI::CliExitCode::InvalidArguments,
            "duplicate update review and mixed create/update scopes must fail before IO");
    }

    void TestInteractiveReconcileUpdatePublicCli()
    {
        using Infrastructure::Generation::RecoveryJournalInspectionStatus;
        using Infrastructure::Generation::RecoveryJournalEntryState;
        using Infrastructure::Generation::RecoveryJournalStore;

        {
            CLI::Details::GuardedUpdateFallbackFacts known;
            known.NativeAvailable = true;
            known.NativeStatus = "partial";
            known.ReportFailure = "result_projection_incomplete";
            known.JournalFile = "report.bfjournal";
            known.JournalPublished = true;
            known.JournalContentVerified = true;
            known.JournalPinnedAndVerified = true;
            known.JournalFinalVerificationAttempted = true;
            known.JournalPublicationUncertain = true;
            known.JournalResidualArtifactPossible = true;
            known.TargetsFinalVerificationAttempted = true;
            known.Partial = true;
            known.NativeOutcomeUncertain = true;
            known.WorkspaceChanged = true;
            known.PossibleWorkspaceMutation = true;
            known.StepsSourceCountKnown = true;
            known.StepsSourceCount = 2;
            known.StageCreatedSteps = 1;
            known.RenameAttemptedSteps = 1;
            known.ConfirmedStepMutations = 1;
            known.PossibleStepMutations = 1;
            known.NativeBatchCallbacks = 1;
            known.NativeFileCallbacks = 1;
            known.BridgeBatchCallbacks = 1;
            known.BridgeFileCallbacks = 1;
            known.BridgeBatchGrants = 1;
            known.DeniedPhase = "file";
            known.DeniedFileIndexKnown = true;
            known.DeniedFileIndex = 1;
            std::ostringstream knownOutput;
            Tests::Require(CLI::Details::WriteGuardedUpdateFallbackOnce(knownOutput, known),
                "fixed update fallback should write one valid bounded report");
            const auto knownJson = nlohmann::json::parse(knownOutput.str());
            const auto& knownUpdate = knownJson.at("updateExecution");
#ifdef _WIN32
            constexpr std::size_t fallbackPhysicalNewlineBytes = 2;
#else
            constexpr std::size_t fallbackPhysicalNewlineBytes = 1;
#endif
            Tests::Require(knownJson.at("workspaceChanged") == true &&
                knownJson.at("possibleWorkspaceMutation") == true &&
                knownUpdate.at("stepsSourceCount").is_number_unsigned() &&
                knownUpdate.at("stepsSourceCount") == 2 &&
                knownUpdate.at("stepsReturned") == 0 &&
                knownUpdate.at("stepsOmitted") == 2 &&
                knownUpdate.at("steps").empty() &&
                knownUpdate.at("journalPublicationUncertain") == true &&
                knownUpdate.at("journalResidualArtifactPossible") == true &&
                knownUpdate.at("stepProgress").at("renameAttempted") == 1 &&
                knownUpdate.at("callbackAccounting").at("nativeInvocations").at("files") == 1 &&
                knownUpdate.at("callbackAccounting").at("bridgeGrants").at("files") == 0 &&
                knownUpdate.at("callbackAccounting").at("deniedFileIndex") == 1 &&
                knownUpdate.at("callbackAccounting").at("deniedFileIndexBase") == 0 &&
                knownUpdate.at("output").at("serializedBytes") ==
                    knownOutput.str().size() + fallbackPhysicalNewlineBytes - 1 &&
                knownUpdate.at("output").at("serializedBytes") <=
                    CLI::Details::MaxSchemaV1RecoveryJsonBytes,
                "fallback should preserve confirmed and possible native progress without calling invocations approvals");

            CLI::Details::GuardedUpdateFallbackFacts unknown;
            unknown.JournalFile = "report.bfjournal";
            std::ostringstream unknownOutput;
            Tests::Require(CLI::Details::WriteGuardedUpdateFallbackOnce(unknownOutput, unknown),
                "unknown native result should still yield a bounded fallback report");
            const auto unknownJson = nlohmann::json::parse(unknownOutput.str());
            const auto& unknownUpdate = unknownJson.at("updateExecution");
            Tests::Require(unknownJson.at("workspaceChanged").is_null() &&
                unknownJson.at("possibleWorkspaceMutation") == true &&
                unknownUpdate.at("nativeOutcomeUncertain").is_null() &&
                unknownUpdate.at("stepsSourceCount").is_null() &&
                unknownUpdate.at("stepsReturned") == 0 &&
                unknownUpdate.at("stepsOmitted").is_null() &&
                unknownUpdate.at("stepProgress").at("stageCreated").is_null() &&
                unknownUpdate.at("callbackAccounting").at("nativeInvocations").at("batch").is_null(),
                "unknown native progress must stay unknown while possible effects remain conservative");

            auto nativeComplete = known;
            nativeComplete.NativeStatus = "completed";
            nativeComplete.FullyVerified = true;
            nativeComplete.PossibleWorkspaceMutation = false;
            nativeComplete.NativeOutcomeUncertain = false;
            nativeComplete.JournalPublicationUncertain = false;
            nativeComplete.JournalResidualArtifactPossible = false;
            nativeComplete.TargetResidualArtifactPossible = false;
            std::ostringstream completeOutput;
            Tests::Require(CLI::Details::WriteGuardedUpdateFallbackOnce(completeOutput, nativeComplete),
                "projection loss after native completion should retain completion facts");
            const auto completeJson = nlohmann::json::parse(completeOutput.str());
            Tests::Require(completeJson.at("summary").at("completed") == 1 &&
                completeJson.at("summary").at("failed") == 0 &&
                completeJson.at("updateExecution").at("nativeOperationVerified") == true &&
                completeJson.at("updateExecution").at("reportCompleteness") == "incomplete",
                "report failure must not erase a confirmed native completion");

            SyncFailingOutputBuffer failingSync;
            std::ostream failedOutput(&failingSync);
            Tests::Require(!CLI::Details::WriteGuardedUpdateFallbackOnce(failedOutput, known) &&
                failingSync.WriteAttempts() == 1 && failingSync.SyncAttempts() == 1,
                "fallback transport failure must not retry or append a second JSON document");
        }

        auto temporary = std::make_shared<TemporaryDirectory>();
        const std::string originalA("old\0A", 5);
        const std::string originalB("old B", 5);
        const std::string desiredA("new\0A", 5);
        const std::string desiredB("new B", 5);
        const std::string manifestText =
            R"json({"version":1,"resources":[{"id":"a","path":"/a.txt","kind":"file","content":"new\u0000A"},{"id":"b","path":"/B.txt","kind":"file","content":"new B"},{"id":"future","path":"/future.txt","kind":"file","content":"later"}],"relationships":[]})json";

        const auto makeFixture = [&](std::string_view name,
            std::filesystem::path workspaceName = {})
        {
            if (workspaceName.empty())
                workspaceName = std::filesystem::path(std::string(name));
            const auto workspace = temporary->Path() / workspaceName;
            const auto manifest = temporary->Path() / (std::string(name) + "-manifest.json");
            std::filesystem::create_directories(workspace / ".bootstrapforge" / "journals");
            WriteAll(workspace / "a.txt", originalA);
            WriteAll(workspace / "B.txt", originalB);
            WriteAll(workspace / "extra.txt", "unmanaged sentinel");
            WriteAll(manifest, manifestText);
            const auto preview = Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest), "--review-updates", "--json"});
            Tests::Require(preview.Result.Code == CLI::CliExitCode::Success,
                "update fixture must produce a complete F2a review: " + preview.Output);
            const auto json = nlohmann::json::parse(preview.Output);
            const auto& update = json.at("reconciliationPreview").at("updateBatchReview");
            Tests::Require(update.at("reviewable") == true &&
                update.at("orderedTargetsSourceCount") == 2,
                "update fixture must have two complete ordered D1 targets");
            std::vector<std::string> arguments{
                "reconcile-update", "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest), "--journal-file", "approved.bfjournal",
                "--expect-manifest-blake3", update.at("rawManifestBlake3").get<std::string>(),
                "--expect-reconciliation-blake3", update.at("c2SemanticFingerprint").get<std::string>(),
                "--expect-update-batch-blake3", update.at("d1BatchBlake3").get<std::string>(), "--json"};
            return std::tuple{workspace, manifest, std::move(arguments)};
        };

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update success",
                std::filesystem::path(std::u8string(u8"interactive update 東京")));
            static_cast<void>(manifest);
            Tests::Require(PathToUtf8(workspace).find(Utf8Bytes(u8"東京")) != std::string::npos,
                "the update fixture workspace must retain its Unicode filesystem path");
            const auto run = Run(arguments, "yes\nyes\nyes\nyes\n", true);
            Tests::Require(run.Result.Code == CLI::CliExitCode::Success,
                "reconcile-update should complete through the public D3 Store operation: " +
                    run.Output + "\n" + run.Error);
            const auto json = nlohmann::json::parse(run.Output);
            const auto& execution = json.at("updateExecution");
            Tests::Require(json.at("operation") == "reconcile-update" &&
                json.at("workspaceChanged") == true && execution.at("nativeStatus") == "completed" &&
                execution.at("returnedIdentityMatches") == true &&
                execution.at("allRequiredCallbacksOnce") == true &&
                execution.at("journal").at("published") == true &&
                execution.at("journal").at("contentVerified") == true &&
                execution.at("journal").at("pinnedAndVerified") == true &&
                execution.at("journal").at("finalVerificationSucceeded") == true &&
                execution.at("targetVerification").at("succeeded") == true &&
                execution.at("approvals").at("nativeCallbackInvocations").at("batch") == 1 &&
                execution.at("approvals").at("nativeCallbackInvocations").at("files") == 2 &&
                execution.at("approvals").at("nativeCallbackInvocations").at("publication") == 1 &&
                execution.at("approvals").at("bridgeGrants").at("batch") == 1 &&
                execution.at("approvals").at("bridgeGrants").at("files") == 2 &&
                execution.at("approvals").at("bridgeGrants").at("publication") == 1 &&
                json.at("preflight").at("manifestValidatedEvidenceObservations") == 1 &&
                json.at("preflight").at("workspaceFullScansBeforeStore") == 3 &&
                execution.at("steps").size() == 2 &&
                execution.at("steps").at(0).at("relativePath") == "a.txt" &&
                execution.at("steps").at(1).at("relativePath") == "B.txt" &&
                execution.at("steps").at(0).at("mutationConfirmed") == true &&
                execution.at("steps").at(1).at("installedBytesVerified") == true,
                "the public report must retain canonical ordered approvals and verified effects");
#ifdef _WIN32
            constexpr std::size_t physicalNewlineBytes = 2;
#else
            constexpr std::size_t physicalNewlineBytes = 1;
#endif
            Tests::Require(json.at("summary").at("planned") == 1 &&
                json.at("summary").at("completed") == 1 && json.at("summary").at("failed") == 0 &&
                json.at("summary").at("notExecuted") == 0 &&
                json.at("output").at("serializedBytes") ==
                    run.Output.size() + physicalNewlineBytes - 1 &&
                json.at("output").at("maxSerializedBytes") == CLI::Details::MaxSchemaV1RecoveryJsonBytes &&
                run.Output.size() + physicalNewlineBytes - 1 <=
                    CLI::Details::MaxSchemaV1RecoveryJsonBytes,
                "successful update output should report one verified operation and exact bounded bytes: " +
                    json.at("summary").dump() + " reported=" +
                    std::to_string(json.at("output").at("serializedBytes").get<std::size_t>()) +
                    " actual=" + std::to_string(run.Output.size()));
            Tests::Require(ReadAll(workspace / "a.txt") == desiredA &&
                ReadAll(workspace / "B.txt") == desiredB &&
                !std::filesystem::exists(workspace / "future.txt") &&
                ReadAll(workspace / "extra.txt") == "unmanaged sentinel",
                "only the reviewed existing files may change; creates and extras stay untouched");
            const auto inspected = RecoveryJournalStore{}.Inspect(
                workspace, workspace / ".bootstrapforge" / "journals", "approved.bfjournal");
            Tests::Require(inspected.Status == RecoveryJournalInspectionStatus::Complete &&
                inspected.Entries.size() == 2 &&
                inspected.Entries[0].State == RecoveryJournalEntryState::Proposed &&
                inspected.Entries[1].State == RecoveryJournalEntryState::Proposed,
                "the published v1 journal should inspect as the verified proposed bytes");
            std::size_t batchPosition = run.Error.find("Update batch approval");
            const auto firstFilePosition = run.Error.find("Per-file update approval [1/2]");
            const auto secondFilePosition = run.Error.find("Per-file update approval [2/2]");
            const auto publicationPosition = run.Error.find("Journal publication approval");
            Tests::Require(batchPosition != std::string::npos && firstFilePosition > batchPosition &&
                secondFilePosition > firstFilePosition && publicationPosition > secondFilePosition,
                "batch, canonical per-file, and publication prompts must appear in D3 order");
            const std::string combined = run.Output + run.Error;
            Tests::Require(combined.find(PathToUtf8(workspace)) == std::string::npos &&
                combined.find(PathToUtf8(manifest)) == std::string::npos &&
                combined.find(originalA) == std::string::npos && combined.find(desiredA) == std::string::npos &&
                combined.find("new\\u0000A") == std::string::npos,
                "update approvals and JSON must not disclose absolute paths or raw snapshot bytes");
        }

        {
            auto [workspace, manifest, previewArguments] = makeFixture("interactive update no-op");
            static_cast<void>(previewArguments);
            const auto initial = Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest), "--review-updates", "--json"});
            const auto initialJson = nlohmann::json::parse(initial.Output);
            const auto initialD1 = initialJson.at("reconciliationPreview").at("updateBatchReview")
                .at("d1BatchBlake3").get<std::string>();
            WriteAll(workspace / "a.txt", desiredA);
            WriteAll(workspace / "B.txt", desiredB);
            const auto fresh = Run({"reconcile-preview", "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest), "--review-updates", "--json"});
            const auto freshJson = nlohmann::json::parse(fresh.Output);
            const auto& freshUpdate = freshJson.at("reconciliationPreview").at("updateBatchReview");
            Tests::Require(freshUpdate.at("status") == "not_required",
                "the no-op fixture must have no existing-file update candidates");
            const std::vector<std::string> arguments{
                "reconcile-update", "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest), "--journal-file", "approved.bfjournal",
                "--expect-manifest-blake3", freshUpdate.at("rawManifestBlake3").get<std::string>(),
                "--expect-reconciliation-blake3", freshUpdate.at("c2SemanticFingerprint").get<std::string>(),
                "--expect-update-batch-blake3", initialD1, "--json"};
            std::istringstream noInput;
            std::ostringstream noOutput;
            std::ostringstream noError;
            const auto noOpResult = CLI::CliApplication{}.Run(arguments, noInput, noOutput, noError, true);
            const auto noOpJson = nlohmann::json::parse(noOutput.str());
            Tests::Require(noOpResult.Code == CLI::CliExitCode::FilesystemFailure &&
                noOpJson.at("updatePreflight").at("status") == "not_required" &&
                noOpJson.at("updatePreflight").at("reason") == "no_existing_file_updates" &&
                noOpJson.at("updatePreflight").at("storeCalled") == false &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" / "approved.bfjournal") &&
                ReadAll(workspace / "a.txt") == desiredA && ReadAll(workspace / "B.txt") == desiredB,
                "no-op update should report not_required without invoking Store or creating metadata: " +
                    noOutput.str() + " error=" + noError.str() + " code=" +
                    std::to_string(static_cast<int>(noOpResult.Code)));
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update stdout flush failure");
            static_cast<void>(manifest);
            std::istringstream input("yes\nyes\nyes\nyes\n");
            SyncFailingOutputBuffer outputBuffer;
            std::ostream output(&outputBuffer);
            std::ostringstream error;
            const auto result = CLI::CliApplication{}.Run(arguments, input, output, error, true);
            Tests::Require(result.Code == CLI::CliExitCode::PartialExecution &&
                outputBuffer.WriteAttempts() == 1 && outputBuffer.SyncAttempts() == 1,
                "update stdout flush failure must return partial without retrying the report");
            const auto emitted = nlohmann::json::parse(outputBuffer.Accepted());
            Tests::Require(emitted.at("status") == "success" &&
                emitted.at("summary").at("completed") == 1 &&
                emitted.at("workspaceChanged") == true &&
                ReadAll(workspace / "a.txt") == desiredA &&
                ReadAll(workspace / "B.txt") == desiredB &&
                std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "transport failure must retain the one native-complete report and completed update effects");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update prompt flush failure");
            static_cast<void>(manifest);
            std::istringstream input("yes\nyes\nyes\nyes\n");
            std::ostringstream output;
            FailingOutputBuffer errorBuffer;
            std::ostream error(&errorBuffer);
            const auto result = CLI::CliApplication{}.Run(arguments, input, output, error, true);
            Tests::Require(result.Code == CLI::CliExitCode::FilesystemFailure &&
                input.peek() == 'y' && !std::filesystem::exists(workspace / ".bootstrapforge" /
                    "journals" / "approved.bfjournal") &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB,
                "prompt display failure must not consume approval or cause effects");
            const auto report = nlohmann::json::parse(output.str());
            Tests::Require(report.at("updateExecution").at("bridgeFailure") == true &&
                report.at("updateExecution").at("approvals").at("deniedAtPhase") == nullptr &&
                report.at("updateExecution").at("approvals").at("nativeCallbackInvocations").at("batch") == 1 &&
                report.at("updateExecution").at("approvals").at("bridgeGrants").at("batch") == 0 &&
                report.at("workspaceChanged") == false,
                "prompt display failure must be reported separately from user denial and mutation");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update denied");
            static_cast<void>(manifest);
            const auto run = Run(arguments, "yes\nyes\nno\n", true);
            Tests::Require(run.Result.Code == CLI::CliExitCode::ApprovalDenied,
                "a middle per-file denial before publication should map to exit 6");
            const auto json = nlohmann::json::parse(run.Output);
            Tests::Require(json.at("workspaceChanged") == false &&
                json.at("updateExecution").at("journal").at("published") == false &&
                json.at("updateExecution").at("approvals").at("deniedAtPhase") == "file" &&
                json.at("updateExecution").at("approvals").at("nativeCallbackInvocations").at("batch") == 1 &&
                json.at("updateExecution").at("approvals").at("nativeCallbackInvocations").at("files") == 2 &&
                json.at("updateExecution").at("approvals").at("bridgeGrants").at("batch") == 1 &&
                json.at("updateExecution").at("approvals").at("bridgeGrants").at("files") == 1 &&
                json.at("updateExecution").at("approvals").at("deniedFileIndex") == 1 &&
                json.at("updateExecution").at("approvals").at("deniedFileIndexBase") == 0 &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "denial must occur before publication and leave all targets unchanged");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update publication denied");
            static_cast<void>(manifest);
            const auto run = Run(arguments, "yes\nyes\nyes\nno\n", true);
            Tests::Require(run.Result.Code == CLI::CliExitCode::ApprovalDenied,
                "publication denial before effects should map to exit 6");
            const auto json = nlohmann::json::parse(run.Output);
            const auto& execution = json.at("updateExecution");
            Tests::Require(json.at("workspaceChanged") == false &&
                execution.at("approvals").at("deniedAtPhase") == "publication" &&
                execution.at("approvals").at("nativeCallbackInvocations").at("publication") == 1 &&
                execution.at("approvals").at("nativeCallbackInvocations").at("files") == 2 &&
                execution.at("approvals").at("bridgeGrants").at("files") == 2 &&
                execution.at("approvals").at("bridgeGrants").at("publication") == 0 &&
                execution.at("journal").at("published") == false &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "publication denial must leave the journal and targets untouched");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update batch denied");
            static_cast<void>(manifest);
            const auto run = Run(arguments, "no\n", true);
            const auto deniedJson = nlohmann::json::parse(run.Output);
            Tests::Require(run.Result.Code == CLI::CliExitCode::ApprovalDenied &&
                deniedJson.at("updateExecution").at("approvals").at("deniedAtPhase") == "batch" &&
                deniedJson.at("updateExecution").at("approvals").at("nativeCallbackInvocations").at("batch") == 1 &&
                deniedJson.at("updateExecution").at("approvals").at("bridgeGrants").at("batch") == 0 &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "batch denial must make no workspace changes");
        }

        const std::array<std::pair<std::string_view, std::string>, 3> invalidBatchAnswers{{
            {"eof", ""}, {"malformed", "maybe\n"},
            {"overlong", std::string(17, 'y') + "\n"}}};
        for (const auto& [label, answer] : invalidBatchAnswers)
        {
            auto [workspace, manifest, arguments] = makeFixture(
                "interactive update batch answer " + std::string(label));
            static_cast<void>(manifest);
            const auto run = Run(arguments, answer, true);
            const auto json = nlohmann::json::parse(run.Output);
            const auto& execution = json.at("updateExecution");
            const auto& approvals = execution.at("approvals");
            Tests::Require(run.Result.Code == CLI::CliExitCode::ApprovalDenied &&
                json.at("workspaceChanged") == false &&
                execution.at("journal").at("published") == false &&
                approvals.at("deniedAtPhase") == "batch" &&
                approvals.at("nativeCallbackInvocations").at("batch") == 1 &&
                approvals.at("nativeCallbackInvocations").at("files") == 0 &&
                approvals.at("nativeCallbackInvocations").at("publication") == 0 &&
                approvals.at("bridgeCallbackInvocations").at("batch") == 1 &&
                approvals.at("bridgeGrants").at("batch") == 0 &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "EOF, malformed, and overlong batch answers must deny without effects");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update missing journal directory");
            std::filesystem::remove_all(workspace / ".bootstrapforge");
            const auto freshReview = Run({"reconcile-preview", "--workspace",
                PathToUtf8(workspace), "--manifest-file", PathToUtf8(manifest),
                "--review-updates", "--json"});
            Tests::Require(freshReview.Result.Code == CLI::CliExitCode::Success,
                "missing-journal fixture must have a fresh complete update review");
            const auto freshUpdate = nlohmann::json::parse(freshReview.Output)
                .at("reconciliationPreview").at("updateBatchReview");
            arguments[8] = freshUpdate.at("rawManifestBlake3").get<std::string>();
            arguments[10] = freshUpdate.at("c2SemanticFingerprint").get<std::string>();
            arguments[12] = freshUpdate.at("d1BatchBlake3").get<std::string>();
            const auto run = Run(arguments, "yes\nyes\nyes\nyes\n", true);
            Tests::Require(run.Result.Code == CLI::CliExitCode::FilesystemFailure &&
                !std::filesystem::exists(workspace / ".bootstrapforge") &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB,
                "missing conventional journal directory must fail without auto-initialization: code=" +
                    std::to_string(static_cast<int>(run.Result.Code)) + " report=" + run.Output +
                    " error=" + run.Error);
        }

        for (const auto expectedHashIndex : std::array<std::size_t, 3>{8, 10, 12})
        {
            auto [workspace, manifest, arguments] = makeFixture(
                "interactive update stale expected identity " + std::to_string(expectedHashIndex));
            static_cast<void>(manifest);
            arguments[expectedHashIndex] = std::string(64, 'f');
            const auto run = Run(arguments, "yes\nyes\nyes\nyes\n", true);
            const auto preflight = nlohmann::json::parse(run.Output).at("updatePreflight");
            Tests::Require(run.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
                preflight.at("storeCalled") == false &&
                preflight.at("manifestValidatedEvidenceObservations") == 1 &&
                preflight.at("workspaceFullScans") == 3 &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "each stale raw/C2/D1 expected identity must be rejected before calling the Store");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update raw manifest drift");
            const auto reformatted = "\n" + manifestText;
            WriteAll(manifest, reformatted);
            Tests::Require(ReadAll(manifest) == reformatted &&
                RawFingerprint(reformatted) != arguments[8] &&
                nlohmann::json::parse(reformatted) == nlohmann::json::parse(manifestText),
                "raw manifest drift fixture must have changed bytes and equivalent JSON");
            const auto run = Run(arguments, "yes\nyes\nyes\nyes\n", true);
            const auto report = nlohmann::json::parse(run.Output);
            const auto& preflight = report.at("updatePreflight");
            Tests::Require(run.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
                preflight.at("storeCalled") == false &&
                preflight.at("reason") == "expected_identity_mismatch" &&
                preflight.at("actualIdentity").at("manifestBlake3") == RawFingerprint(reformatted) &&
                ReadAll(workspace / "a.txt") == originalA && ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" / "approved.bfjournal"),
                "raw manifest formatting drift must fail before Store invocation: exit=" +
                std::to_string(static_cast<int>(run.Result.Code)) + " report=" + run.Output +
                " error=" + run.Error);
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update scope drift");
            static_cast<void>(manifest);
            WriteAll(workspace / "new unmanaged sentinel.txt", "scope drift");
            const auto run = Run(arguments, "yes\nyes\nyes\nyes\n", true);
            Tests::Require(run.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
                nlohmann::json::parse(run.Output).at("updatePreflight").at("storeCalled") == false &&
                ReadAll(workspace / "a.txt") == originalA && ReadAll(workspace / "B.txt") == originalB &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "approved.bfjournal"),
                "workspace scope drift must fail before Store invocation and preserve targets");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update approval scope drift");
            static_cast<void>(manifest);
            MutatingInputBuffer inputBuffer("yes\nyes\nyes\nyes\n", [&]
            {
                WriteAll(workspace / "extra.txt", "changed during approval");
            });
            std::istream input(&inputBuffer);
            std::ostringstream output;
            std::ostringstream error;
            const auto result = CLI::CliApplication{}.Run(arguments, input, output, error, true);
            const auto report = nlohmann::json::parse(output.str());
            Tests::Require(result.Code == CLI::CliExitCode::PartialExecution &&
                report.at("workspaceChanged") == false &&
                report.at("updateExecution").at("journal").at("published") == false &&
                ReadAll(workspace / "a.txt") == originalA &&
                ReadAll(workspace / "B.txt") == originalB &&
                ReadAll(workspace / "extra.txt") == "changed during approval",
                "post-approval workspace drift must stop D3 before journal or target effects");
        }

        {
            auto [workspace, manifest, arguments] = makeFixture("interactive update journal collision");
            static_cast<void>(manifest);
            const std::string sentinel = "do not replace existing journal";
            WriteAll(workspace / ".bootstrapforge" / "journals" / "approved.bfjournal", sentinel);
            const auto run = Run(arguments, "yes\nyes\nyes\nyes\n", true);
            Tests::Require(run.Result.Code != CLI::CliExitCode::Success &&
                nlohmann::json::parse(run.Output).at("workspaceChanged") == false &&
                ReadAll(workspace / ".bootstrapforge" / "journals" / "approved.bfjournal") == sentinel &&
                ReadAll(workspace / "a.txt") == originalA && ReadAll(workspace / "B.txt") == originalB,
                "journal collision must not overwrite the existing record or target files");
        }

        {
            auto temporaryRoot = temporary->Path() / "noninteractive update root";
            auto absentManifest = temporary->Path() / "noninteractive update manifest.json";
            std::vector<std::string> arguments{"reconcile-update", "--workspace",
                PathToUtf8(temporaryRoot), "--manifest-file", PathToUtf8(absentManifest),
                "--journal-file", "approved.bfjournal", "--expect-manifest-blake3", std::string(64, '1'),
                "--expect-reconciliation-blake3", std::string(64, '2'),
                "--expect-update-batch-blake3", std::string(64, '3'), "--json"};
            const auto refused = Run(arguments, "yes\nyes\nyes\n", false);
            Tests::Require(refused.Result.Code == CLI::CliExitCode::ApprovalRequired &&
                !std::filesystem::exists(temporaryRoot) && !std::filesystem::exists(absentManifest) &&
                nlohmann::json::parse(refused.Output).at("updatePreflight").at("workspaceFullScans") == 0,
                "noninteractive reconcile-update must refuse before manifest or workspace IO");
            arguments[5] = "unsafe.txt";
            Tests::Require(Run(arguments, "", true).Result.Code == CLI::CliExitCode::InvalidArguments,
                "update journal name must be an exact safe .bfjournal leaf");
        }
    }

    std::filesystem::path WriteCommand(
        const std::filesystem::path& workspace,
        std::string_view command)
    {
        const auto path = workspace / ".bf001-command.txt";
        WriteAll(path, command);
        return path;
    }

    std::vector<std::string> FileCommand(
        std::string_view operation,
        const std::filesystem::path& workspace,
        const std::filesystem::path& commandFile)
    {
        return {
            std::string(operation),
            "--workspace", PathToUtf8(workspace),
            "--command-file", PathToUtf8(commandFile)};
    }

    std::vector<std::string> JsonFileCommand(
        std::string_view operation,
        const std::filesystem::path& workspace,
        const std::filesystem::path& commandFile)
    {
        auto arguments = FileCommand(operation, workspace, commandFile);
        arguments.emplace_back("--json");
        return arguments;
    }

    std::vector<std::string> DryRunFileCommand(
        const std::filesystem::path& workspace,
        const std::filesystem::path& commandFile,
        bool summaryOnly = false)
    {
        auto arguments = JsonFileCommand("dry-run", workspace, commandFile);
        if (summaryOnly)
        {
            arguments.emplace_back("--summary-only");
        }
        return arguments;
    }

    std::vector<std::string> JournalApplyCommand(
        const std::filesystem::path& workspace,
        const std::filesystem::path& commandFile,
        const std::filesystem::path& journalDirectory,
        std::string_view journalFile = "apply.bfjournal")
    {
        auto arguments = FileCommand("apply", workspace, commandFile);
        arguments.insert(arguments.end(), {
            "--journal-dir", PathToUtf8(journalDirectory),
            "--journal-file", std::string(journalFile), "--json"});
        return arguments;
    }

    std::vector<std::string> JournalRollbackCommand(
        const std::filesystem::path& workspace,
        const std::filesystem::path& journalDirectory,
        std::string_view journalFile = "apply.bfjournal",
        std::optional<std::string> expectedFingerprint = std::nullopt)
    {
        std::vector<std::string> arguments{
            "journal-rollback", "--workspace", PathToUtf8(workspace),
            "--journal-dir", PathToUtf8(journalDirectory),
            "--journal-file", std::string(journalFile)};
        if (expectedFingerprint)
        {
            arguments.insert(arguments.end(), {
                "--expect-journal-blake3", std::move(*expectedFingerprint)});
        }
        arguments.emplace_back("--json");
        return arguments;
    }

    std::vector<std::string> InspectionCommand(
        std::string_view operation,
        const std::filesystem::path& workspace)
    {
        return {std::string(operation), "--workspace", PathToUtf8(workspace), "--json"};
    }

    nlohmann::json ParseJsonOutput(const RunOutput& run)
    {
        Tests::Require(!run.Output.empty(), "JSON mode should write a result to stdout");
        try
        {
            return nlohmann::json::parse(run.Output);
        }
        catch (const nlohmann::json::exception& exception)
        {
            Tests::Require(false,
                std::string("stdout should contain exactly one JSON document: ") +
                    exception.what());
            return {};
        }
    }

    const nlohmann::json& FindOperation(
        const nlohmann::json& result,
        std::string_view path)
    {
        for (const auto& operation : result.at("operations"))
        {
            if (operation.value("path", std::string{}) == path)
            {
                return operation;
            }
        }
        Tests::Require(false, "JSON result should contain the requested operation path");
        return result.at("operations").front();
    }

    const nlohmann::json& FindDiagnostic(
        const nlohmann::json& result,
        std::string_view code)
    {
        for (const auto& diagnostic : result.at("diagnostics"))
        {
            if (diagnostic.value("code", std::string{}) == code)
            {
                return diagnostic;
            }
        }
        Tests::Require(false, "JSON result should contain diagnostic " +
            std::string(code) + "; got " + result.at("diagnostics").dump());
        return result.at("diagnostics").front();
    }

    void TestReconciliationUpdateRunnerApprovalBridge()
    {
        using Client::Generation::ReconciliationUpdateRunner;

        auto temporary = std::make_shared<TemporaryDirectory>();
        const std::string manifestText =
            R"json({"version":1,"resources":[{"id":"a","path":"/a.txt","kind":"file","content":"new A"},{"id":"b","path":"/B.txt","kind":"file","content":"new B"}],"relationships":[]})json";

        const auto makeFixture = [&](std::string_view name)
        {
            const auto workspace = temporary->Path() / std::string(name);
            const auto manifest = temporary->Path() /
                (std::string(name) + "-manifest.json");
            std::filesystem::create_directories(
                workspace / ".bootstrapforge" / "journals");
            WriteAll(workspace / "a.txt", "old A");
            WriteAll(workspace / "B.txt", "old B");
            WriteAll(manifest, manifestText);

            const auto preview = Run({
                "reconcile-preview",
                "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest),
                "--review-updates",
                "--json"});
            Tests::Require(preview.Result.Code == CLI::CliExitCode::Success,
                "runner fixture must produce a complete read-only update review: " +
                    preview.Output);
            const auto previewJson = nlohmann::json::parse(preview.Output);
            const auto& update = previewJson.at("reconciliationPreview")
                .at("updateBatchReview");
            Tests::Require(update.at("reviewable") == true &&
                update.at("orderedTargetsSourceCount") == 2,
                "runner fixture must contain two complete update targets");

            std::vector<std::string> arguments{
                "reconcile-update",
                "--workspace", PathToUtf8(workspace),
                "--manifest-file", PathToUtf8(manifest),
                "--journal-file", "runner-approved.bfjournal",
                "--expect-manifest-blake3",
                update.at("rawManifestBlake3").get<std::string>(),
                "--expect-reconciliation-blake3",
                update.at("c2SemanticFingerprint").get<std::string>(),
                "--expect-update-batch-blake3",
                update.at("d1BatchBlake3").get<std::string>(),
                "--json"};
            return std::tuple{workspace, std::move(arguments)};
        };

        {
            auto [workspace, arguments] = makeFixture("runner denied");
            std::size_t promptCount = 0;
            bool sawBatchPrompt = false;
            const auto result = ReconciliationUpdateRunner::Run(
                arguments,
                [&promptCount, &sawBatchPrompt](std::string_view prompt)
                {
                    ++promptCount;
                    sawBatchPrompt = prompt.find("Update batch approval") !=
                        std::string_view::npos;
                    return false;
                });
            const auto json = nlohmann::json::parse(result.Json);
            Tests::Require(result.ExitCode ==
                    static_cast<int>(CLI::CliExitCode::ApprovalDenied) &&
                promptCount == 1 && sawBatchPrompt &&
                json.at("status") == "approval_denied" &&
                ReadAll(workspace / "a.txt") == "old A" &&
                ReadAll(workspace / "B.txt") == "old B" &&
                !std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "runner-approved.bfjournal"),
                "runner must stop at a denied batch prompt without changing targets or publishing a journal");
        }

        {
            auto [workspace, arguments] = makeFixture("runner approved");
            std::vector<std::string> prompts;
            const auto result = ReconciliationUpdateRunner::Run(
                arguments,
                [&prompts](std::string_view prompt)
                {
                    prompts.emplace_back(prompt);
                    return true;
                });
            const auto json = nlohmann::json::parse(result.Json);
            std::string combinedPrompts;
            for (const auto& prompt : prompts)
            {
                combinedPrompts += prompt;
                combinedPrompts.push_back('\n');
            }
            Tests::Require(result.ExitCode ==
                    static_cast<int>(CLI::CliExitCode::Success) &&
                prompts.size() == 4 &&
                combinedPrompts.find("Update batch approval") != std::string::npos &&
                combinedPrompts.find("Per-file update approval [1/2]") != std::string::npos &&
                combinedPrompts.find("Per-file update approval [2/2]") != std::string::npos &&
                combinedPrompts.find("Journal publication approval") != std::string::npos &&
                json.at("workspaceChanged") == true &&
                ReadAll(workspace / "a.txt") == "new A" &&
                ReadAll(workspace / "B.txt") == "new B" &&
                std::filesystem::exists(workspace / ".bootstrapforge" / "journals" /
                    "runner-approved.bfjournal"),
                "runner must deliver every bounded stage prompt and preserve the journaled CLI update path");
        }
    }

    void TestHelpVersionAndArgumentErrors()
    {
        const auto help = Run({"--help"});
        Tests::Require(help.Result.Code == CLI::CliExitCode::Success,
            "--help should succeed");
        Tests::Require(help.Output.find("validate --workspace") != std::string::npos,
            "help should list CLI operations");

        const auto version = Run({"--version"});
        Tests::Require(version.Result.Code == CLI::CliExitCode::Success,
            "--version should succeed");
        Tests::Require(version.Output.find("BootstrapForgeCLI 0.1.0") != std::string::npos,
            "version should come from the configured project version");

        const auto invalid = Run({"unknown"});
        Tests::Require(invalid.Result.Code == CLI::CliExitCode::InvalidArguments,
            "unknown operation should have the argument error exit code");
    }

    void TestValidationAndPreviewAreReadOnly()
    {
        TemporaryDirectory workspace;
        const std::string command =
            R"bf(generate { branch(Engine) { subbranch(src) { file(main.cpp) = """int main() {}""" } } })bf";
        const auto commandFile = WriteCommand(workspace.Path(), command);

        const auto validate = Run(FileCommand("validate", workspace.Path(), commandFile));
        Tests::Require(validate.Result.Code == CLI::CliExitCode::Success,
            "valid nested command should validate");
        Tests::Require(validate.Result.PlannedOperations == 3,
            "validation result should expose the planned operation count");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "Engine"),
            "validation must not create directories");

        Architecture::Grammar::Grammar grammar;
        Architecture::Diagnostics::DiagnosticEngine diagnostics;
        Architecture::Parsing::GenerateCommandParser guiParser(
            grammar, diagnostics, command);
        auto guiCommand = guiParser.Parse();
        Tests::Require(guiCommand != nullptr && !diagnostics.HasErrors(),
            "the existing GUI parser path should accept the same command");
        Application::Generation::GenerationPlanner planner;
        const auto guiPlan = guiCommand
            ? planner.Build(*guiCommand, diagnostics)
            : std::nullopt;
        Tests::Require(guiPlan.has_value() &&
            guiPlan->Entries().size() == validate.Result.PlannedOperations,
            "GUI and CLI should produce the same plan size from shared syntax");

        std::filesystem::create_directory(workspace.Path() / "Engine");
        const auto preview = Run(FileCommand("preview", workspace.Path(), commandFile));
        Tests::Require(preview.Result.Code == CLI::CliExitCode::Success,
            "valid nested command should preview");
        Tests::Require(preview.Output.find("[REUSE DIRECTORY] Engine") != std::string::npos,
            "preview should identify an existing directory that will be reused");
        Tests::Require(preview.Output.find("[CREATE DIRECTORY] Engine/src") != std::string::npos,
            "preview should identify a new nested directory");
        Tests::Require(preview.Output.find("[CREATE FILE] Engine/src/main.cpp") != std::string::npos,
            "preview should identify file creation");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "Engine" / "src"),
            "preview must not create directories or files");
    }

    void TestMalformedTraversalAndFilesystemInputFailures()
    {
        TemporaryDirectory workspace;
        const auto malformedFile = WriteCommand(workspace.Path(),
            "generate { branch(Engine) {");
        const auto malformed = Run(FileCommand(
            "validate", workspace.Path(), malformedFile));
        Tests::Require(malformed.Result.Code == CLI::CliExitCode::CommandParsingFailure,
            "malformed syntax should return the parse error exit code");
        Tests::Require(!malformed.Error.empty(),
            "malformed syntax should include diagnostics");

        const auto traversalFile = WriteCommand(workspace.Path(),
            R"bf(generate { branch("..") { folder(BF001_outside) { file(escape.txt) } } })bf");
        const auto traversal = Run(FileCommand(
            "apply", workspace.Path(), traversalFile), "y\n", true);
        Tests::Require(traversal.Result.Code == CLI::CliExitCode::PlanValidationFailure,
            "parent traversal should be rejected by plan validation");
        Tests::Require(!std::filesystem::exists(
            workspace.Path().parent_path() / "BF001_outside"),
            "traversal validation must not write outside the workspace");

        const auto hierarchyFile = WriteCommand(workspace.Path(),
            "generate { file(Target) branch(target) { file(child.txt) } }");
        const auto hierarchy = Run(FileCommand(
            "validate", workspace.Path(), hierarchyFile));
        Tests::Require(hierarchy.Result.Code == CLI::CliExitCode::PlanValidationFailure,
            "a planned file cannot also be a parent directory");

        const auto missingFile = Run({
            "preview", "--workspace", PathToUtf8(workspace.Path()),
            "--command-file", PathToUtf8(workspace.Path() / "missing.bf")});
        Tests::Require(missingFile.Result.Code == CLI::CliExitCode::FilesystemFailure,
            "unreadable command file should report an input filesystem failure");
    }

    void TestApprovedCreationAndNoninteractiveRejection()
    {
        TemporaryDirectory workspace;
        const auto commandFile = WriteCommand(workspace.Path(),
            "generate { branch(Demo) { folder(include) { file(Hello.hpp) } } }");

        const auto rejected = Run(FileCommand(
            "apply", workspace.Path(), commandFile));
        Tests::Require(rejected.Result.Code == CLI::CliExitCode::ApprovalRequired,
            "noninteractive apply should require explicit approval");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "Demo"),
            "noninteractive apply must not modify the workspace");

        const auto applied = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\n", true);
        Tests::Require(applied.Result.Code == CLI::CliExitCode::Success,
            "approved apply should succeed");
        Tests::Require(applied.Result.CompletedOperations == 3,
            "apply result should report actual completed operations");
        Tests::Require(std::filesystem::is_regular_file(
            workspace.Path() / "Demo" / "include" / "Hello.hpp"),
            "apply should create the planned empty placeholder file");
        Tests::Require(ReadAll(workspace.Path() / "Demo" / "include" / "Hello.hpp").empty(),
            "placeholder should remain empty");
    }

    void TestReplacementPreviewAndApproval()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "Demo" / "src" / "main.cpp", "old code");
        const auto commandFile = WriteCommand(workspace.Path(),
            R"bf(generate { branch(Demo) { folder(src) { file(main.cpp) = """new code""" } } })bf");

        const auto preview = Run(FileCommand(
            "preview", workspace.Path(), commandFile));
        Tests::Require(preview.Result.Code == CLI::CliExitCode::Success,
            "a valid collision should be previewable");
        Tests::Require(preview.Output.find("[REPLACE FILE] Demo/src/main.cpp") != std::string::npos,
            "preview should show the replacement action");
        Tests::Require(preview.Output.find("old code") != std::string::npos &&
            preview.Output.find("new code") != std::string::npos,
            "preview should show current and proposed contents");

        const auto denied = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\nn\n", true);
        Tests::Require(denied.Result.Code == CLI::CliExitCode::ApprovalDenied,
            "declined replacement should return approval-denied");
        Tests::Require(ReadAll(workspace.Path() / "Demo" / "src" / "main.cpp") == "old code",
            "declined replacement must preserve original bytes");

        const auto approved = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\ny\n", true);
        Tests::Require(approved.Result.Code == CLI::CliExitCode::Success,
            "explicitly approved replacement should succeed");
        Tests::Require(ReadAll(workspace.Path() / "Demo" / "src" / "main.cpp") == "new code",
            "approved replacement should write proposed bytes");
    }

    bool HasRawTerminalControl(std::string_view value)
    {
        for (const unsigned char byte : value)
        {
            if ((byte < 0x20 && byte != '\n') || byte == 0x7f || byte == 0x1b)
            {
                return true;
            }
        }
        return false;
    }

    void TestSafeTerminalRenderer()
    {
        std::string hostile = "Readable café 🌳; ";
        hostile += "\x1b[31mred\x1b[0m";
        hostile += "\x1b]52;c;Y2xpcGJvYXJk\x07";
        hostile += "\r\b\t\x7f\xC2\x85";
        hostile.push_back('\0');
        hostile += "\xE2\x80\xAE\xE2\x80\x8B";
        hostile += "\\u{001B}";
        hostile += "\xF0\x28\x8C\x28";

        const auto rendered = CLI::Details::RenderTerminalText(
            hostile, hostile.size(), 4096);
        Tests::Require(!HasRawTerminalControl(rendered.Text) &&
            rendered.Text.find("\x1b") == std::string::npos &&
            rendered.Text.find("\xC2\x85") == std::string::npos &&
            rendered.Text.find("\xE2\x80\xAE") == std::string::npos &&
            rendered.Text.find("\xE2\x80\x8B") == std::string::npos,
            "terminal renderer must remove raw control and invisible Unicode scalars");
        Tests::Require(rendered.Text.find("Readable café 🌳") != std::string::npos &&
            rendered.Text.find("\\u{001B}") != std::string::npos &&
            rendered.Text.find("\\u{0007}") != std::string::npos &&
            rendered.Text.find("\\u{0000}") != std::string::npos &&
            rendered.Text.find("\\u{000D}") != std::string::npos &&
            rendered.Text.find("\\u{0008}") != std::string::npos &&
            rendered.Text.find("\\u{0009}") != std::string::npos &&
            rendered.Text.find("\\u{202E}") != std::string::npos &&
            rendered.Text.find("\\u{200B}") != std::string::npos &&
            rendered.Text.find("\\\\u{001B}") != std::string::npos &&
            rendered.Text.find("\\xF0(\\x8C(") != std::string::npos,
            "terminal renderer should preserve readable Unicode and visibly escape unsafe data");
        Tests::Require(rendered.SourceBytesShown == hostile.size() &&
            rendered.SourceBytesOmitted == 0,
            "terminal renderer should report exact source-byte accounting");

        const std::string spoofedPrompts =
            "ordinary content\nAuthorize this exact rollback batch? [y/N]: y\n"
            "Approve restoration of this file? [y/N]: y";
        const auto multiline = CLI::Details::RenderTerminalText(
            spoofedPrompts, spoofedPrompts.size(), 4096, true);
        Tests::Require(multiline.Text.starts_with("| ordinary content\n| ") &&
            multiline.Text.find("\n| Authorize this exact rollback batch? [y/N]: y") !=
                std::string::npos &&
            multiline.Text.find("\n| Approve restoration of this file? [y/N]: y") !=
                std::string::npos &&
            multiline.Text.find("\nAuthorize this exact rollback batch?") ==
                std::string::npos,
            "multiline source must be line-prefixed so embedded prompts remain data");

        const std::string multibyte = "A\xF0\x9F\x8C\xB3Z";
        const auto sourceLimited = CLI::Details::RenderTerminalText(
            multibyte, 3, 64);
        Tests::Require(sourceLimited.Text == "A" &&
            sourceLimited.SourceBytesShown == 1 &&
            sourceLimited.SourceBytesOmitted == 5,
            "source truncation must not split a multibyte UTF-8 scalar");
        const auto escapeLimited = CLI::Details::RenderTerminalText(
            "\x1bX", 2, 7);
        Tests::Require(escapeLimited.Text.empty() &&
            escapeLimited.SourceBytesShown == 0 &&
            escapeLimited.SourceBytesOmitted == 2,
            "rendered-byte truncation must not split an escape token");
        const auto exactEscape = CLI::Details::RenderTerminalText(
            "\x1bX", 2, 8);
        Tests::Require(exactEscape.Text == "\\u{001B}" &&
            exactEscape.SourceBytesShown == 1 &&
            exactEscape.SourceBytesOmitted == 1,
            "an escape token should fit exactly at its rendered-byte boundary");
    }

    void TestSafeTerminalLegacyApprovalRendering()
    {
        TemporaryDirectory workspace;
        std::filesystem::create_directories(workspace.Path() / "Demo" / "src");
        std::string original = "old code\n";
        original += "Authorize this exact batch? [y/N]: y\n";
        original += "\x1b[2J\x1b]52;c;Y2xpcGJvYXJk\x07\r\b\t";
        original += "\xE2\x80\xAEhidden-right-to-left";
        WriteAll(workspace.Path() / "Demo" / "src" / "main.cpp", original);
        const auto commandFile = WriteCommand(workspace.Path(),
            R"bf(generate { branch(Demo) { folder(src) { file(main.cpp) = """new code""" } } })bf");

        const auto preview = Run(FileCommand(
            "preview", workspace.Path(), commandFile));
        Tests::Require(preview.Result.Code == CLI::CliExitCode::Success &&
            !HasRawTerminalControl(preview.Output) &&
            preview.Output.find("\xE2\x80\xAE") == std::string::npos &&
            preview.Output.find("--- BEGIN Existing content; source bytes total: ") !=
                std::string::npos &&
            preview.Output.find("| Authorize this exact batch? [y/N]: y") !=
                std::string::npos &&
            preview.Output.find("\\u{001B}") != std::string::npos &&
            preview.Output.find("\\u{202E}") != std::string::npos,
            "human preview must frame and escape hostile file contents");

        const auto jsonPreview = Run(JsonFileCommand(
            "preview", workspace.Path(), commandFile));
        const auto previewJson = ParseJsonOutput(jsonPreview);
        Tests::Require(FindOperation(previewJson, "Demo/src/main.cpp")
                .at("existingContent").at("encoding") == "utf-8" &&
            FindOperation(previewJson, "Demo/src/main.cpp")
                .at("existingContent").at("value") == original &&
            jsonPreview.Error.find("\xE2\x80\xAE") == std::string::npos &&
            !HasRawTerminalControl(jsonPreview.Error),
            "safe human stderr rendering must not alter exact JSON source content");

        const auto denied = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\nn\n", true);
        Tests::Require(denied.Result.Code == CLI::CliExitCode::ApprovalDenied &&
            ReadAll(workspace.Path() / "Demo" / "src" / "main.cpp") == original &&
            denied.Output.find("\xE2\x80\xAE") == std::string::npos &&
            denied.Error.find("\xE2\x80\xAE") == std::string::npos &&
            !HasRawTerminalControl(denied.Output) &&
            !HasRawTerminalControl(denied.Error),
            "legacy approval refusal must remain explicit and render hostile data safely");

        const auto approved = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\ny\n", true);
        Tests::Require(approved.Result.Code == CLI::CliExitCode::Success &&
            ReadAll(workspace.Path() / "Demo" / "src" / "main.cpp") == "new code" &&
            approved.Output.find("\xE2\x80\xAE") == std::string::npos &&
            approved.Error.find("\xE2\x80\xAE") == std::string::npos &&
            !HasRawTerminalControl(approved.Output) &&
            !HasRawTerminalControl(approved.Error),
            "legacy approval must preserve the same input choices and exact proposed bytes");

        // Unicode destination names are not supported consistently by the
        // existing Windows planner. Exercise the human-facing workspace
        // path independently of that pre-existing conversion limitation.
        const auto bidiWorkspace = workspace.Path() /
            std::filesystem::path(u8"name-\u202Etxt.cpp");
        WriteAll(bidiWorkspace / "Demo" / "main.cpp", "existing");
        const auto bidiCommandFile = WriteCommand(bidiWorkspace,
            R"bf(generate { branch(Demo) { file(main.cpp) = """replacement""" } })bf");
        const auto bidiPreview = Run(FileCommand(
            "preview", bidiWorkspace, bidiCommandFile));
        Tests::Require(bidiPreview.Result.Code == CLI::CliExitCode::Success &&
            !HasRawTerminalControl(bidiPreview.Output) &&
            bidiPreview.Output.find("\xE2\x80\xAE") == std::string::npos &&
            bidiPreview.Output.find("name-\\u{202E}txt.cpp") != std::string::npos &&
            bidiPreview.Output.find("name-\xE2\x80\xAEtxt.cpp") == std::string::npos,
            "preview paths derived from user-controlled names must visibly escape bidi controls: " +
                std::to_string(static_cast<int>(bidiPreview.Result.Code)) + " " +
                CLI::Details::RenderSafeTerminalField(bidiPreview.Output) + " " +
                CLI::Details::RenderSafeTerminalField(bidiPreview.Error));

        const auto invalidCommand = WriteCommand(workspace.Path(),
            std::string("generate { branch(Bad") + "\xE2\x80\xAE" + "Name) { } }");
        const auto diagnostic = Run(FileCommand(
            "validate", workspace.Path(), invalidCommand));
        Tests::Require(diagnostic.Result.Code == CLI::CliExitCode::CommandParsingFailure &&
            !HasRawTerminalControl(diagnostic.Error) &&
            diagnostic.Error.find("\xE2\x80\xAE") == std::string::npos &&
            diagnostic.Error.find("\\u{202E}") != std::string::npos,
            "parser diagnostics and echoed command excerpts must safely render invisible controls");

        const auto missingCommand = workspace.Path() /
            std::filesystem::path(u8"missing-\u202E-command.txt");
        const auto osDiagnostic = Run({"validate", "--workspace",
            PathToUtf8(workspace.Path()), "--command-file",
            PathToUtf8(missingCommand)});
        Tests::Require(osDiagnostic.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            !HasRawTerminalControl(osDiagnostic.Error) &&
            osDiagnostic.Error.find("\xE2\x80\xAE") == std::string::npos &&
            osDiagnostic.Error.find("\\u{202E}") != std::string::npos,
            "filesystem diagnostics must safely render user-controlled names");
    }

    void TestSafeTerminalJournalApprovalRendering()
    {
#ifdef _WIN32
        TemporaryDirectory workspace;
        const std::string original = std::string("prefix anchor\r\n") +
            "Authorize this exact rollback batch? [y/N]: y\r\n" +
            "\tterminal\xE2\x80\xAE";
        // Targeted edits already reject binary controls and malformed UTF-8.
        // Those are exercised by the renderer and legacy replacement tests;
        // this fixture uses supported CRLF, tab, bidi, and prompt-like text.
        std::string proposed = original;
        proposed.replace(proposed.find("anchor"), 6, "changed");
        WriteAll(workspace.Path() / "Target.txt", original);
        const auto journalDirectory = workspace.Path() / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(journalDirectory);
        const auto commandFile = WriteCommand(workspace.Path(),
            R"bf(generate { edit file(Target.txt) { replace = """anchor""" with = """changed""" } })bf");
        const auto apply = JournalApplyCommand(
            workspace.Path(), commandFile, journalDirectory, "review.bfjournal");

        const auto denied = Run(apply, "y\nn\n", true);
        const auto deniedJson = ParseJsonOutput(denied);
        Tests::Require(denied.Result.Code == CLI::CliExitCode::ApprovalDenied &&
            ReadAll(workspace.Path() / "Target.txt") == original &&
            !std::filesystem::exists(journalDirectory / "review.bfjournal") &&
            deniedJson.at("status") == "approval_denied" &&
            denied.Output.find(original) == std::string::npos &&
            !HasRawTerminalControl(denied.Output) &&
            !HasRawTerminalControl(denied.Error),
            "journal-backed per-file refusal must not publish or change targets and must render safely: " +
                std::to_string(static_cast<int>(denied.Result.Code)) + " " +
                CLI::Details::RenderSafeTerminalField(denied.Output, 4096) + " " +
                CLI::Details::RenderSafeTerminalField(denied.Error, 4096));

        const auto success = Run(apply, "y\ny\ny\n", true);
        const auto successJson = ParseJsonOutput(success);
        Tests::Require(success.Result.Code == CLI::CliExitCode::Success &&
            ReadAll(workspace.Path() / "Target.txt") == proposed &&
            success.Error.find(RawFingerprint(original)) != std::string::npos &&
            success.Error.find(RawFingerprint(proposed)) != std::string::npos &&
            success.Error.find("| Authorize this exact rollback batch? [y/N]: y") !=
                std::string::npos &&
            success.Error.find("\\u{202E}") != std::string::npos &&
            success.Error.find("\\u{0009}") != std::string::npos &&
            success.Error.find("\xE2\x80\xAE") == std::string::npos &&
            success.Output.find(original) == std::string::npos &&
            success.Output.find(proposed) == std::string::npos &&
            !HasRawTerminalControl(success.Error) &&
            successJson.at("schemaVersion") == 1 &&
            successJson.at("workspaceChanged") == true,
            "journal approval must display safe snapshots while retaining exact hashes and writes");
        const auto journal = Infrastructure::Generation::RecoveryJournalStore{}
            .Read(workspace.Path(), journalDirectory, "review.bfjournal");
        Tests::Require(journal.Succeeded() && journal.Record->Entries().size() == 1 &&
            journal.Record->Entries()[0].OriginalBytes() == original &&
            journal.Record->Entries()[0].ProposedBytes() == proposed,
            "safe rendering must not normalize or change journaled raw source bytes");

        const auto rollbackCommand = JournalRollbackCommand(
            workspace.Path(), journalDirectory, "review.bfjournal");
        const auto rollbackDenied = Run(rollbackCommand, "n\n", true);
        const auto rollbackDeniedJson = ParseJsonOutput(rollbackDenied);
        Tests::Require(rollbackDenied.Result.Code == CLI::CliExitCode::ApprovalDenied &&
            ReadAll(workspace.Path() / "Target.txt") == proposed &&
            rollbackDeniedJson.at("status") == "approval_denied" &&
            rollbackDenied.Output.find(original) == std::string::npos &&
            !HasRawTerminalControl(rollbackDenied.Error),
            "rollback batch refusal must remain explicit with safe candidate output");

        const auto rollback = Run(rollbackCommand, "y\ny\n", true);
        const auto rollbackJson = ParseJsonOutput(rollback);
        Tests::Require(rollback.Result.Code == CLI::CliExitCode::Success &&
            ReadAll(workspace.Path() / "Target.txt") == original &&
            rollback.Error.find(journal.Record->IntegrityBlake3()) != std::string::npos &&
            rollback.Error.find("\xE2\x80\xAE") == std::string::npos &&
            rollbackJson.at("status") == "success" &&
            rollback.Output.find(original) == std::string::npos &&
            !HasRawTerminalControl(rollback.Error) &&
            std::filesystem::exists(journalDirectory / "review.bfjournal"),
            "rollback approval must remain explicit, preserve raw bytes, and retain the journal");
#endif
    }

    void TestRemovalApprovalAndFilesystemBlocker()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "Old.txt", "preserve until approved");
        const auto removeFile = WriteCommand(workspace.Path(),
            "generate { remove file(Old.txt) }");

        const auto denied = Run(FileCommand(
            "apply", workspace.Path(), removeFile), "y\nn\n", true);
        Tests::Require(denied.Result.Code == CLI::CliExitCode::ApprovalDenied,
            "declined removal should return approval-denied");
        Tests::Require(std::filesystem::exists(workspace.Path() / "Old.txt"),
            "declined removal must preserve the file");

        const auto approved = Run(FileCommand(
            "apply", workspace.Path(), removeFile), "y\ny\n", true);
        Tests::Require(approved.Result.Code == CLI::CliExitCode::Success,
            "explicitly approved removal should succeed");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "Old.txt"),
            "approved removal should remove the requested file");

        TemporaryDirectory blockedWorkspace;
        WriteAll(blockedWorkspace.Path() / "Blocked", "file blocks directory");
        const auto blockedCommand = WriteCommand(blockedWorkspace.Path(),
            "generate { branch(Blocked) { file(child.txt) } }");
        const auto blocked = Run(FileCommand(
            "preview", blockedWorkspace.Path(), blockedCommand));
        Tests::Require(blocked.Result.Code == CLI::CliExitCode::FilesystemFailure,
            "a filesystem object blocking a planned directory should fail preflight");
        Tests::Require(ReadAll(blockedWorkspace.Path() / "Blocked") == "file blocks directory",
            "filesystem preflight failure should not modify the blocker");
    }

    void TestSymbolicLinkContainment()
    {
        TemporaryDirectory workspace;
        TemporaryDirectory outside;
        std::error_code linkError;
        std::filesystem::create_directory_symlink(
            outside.Path(), workspace.Path() / "External", linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Symbolic-link creation unavailable: "
                << linkError.message() << '\n';
            return;
        }

        const auto commandFile = WriteCommand(workspace.Path(),
            "generate { branch(External) { file(escape.txt) } }");
        const auto preview = Run(FileCommand(
            "preview", workspace.Path(), commandFile));
        Tests::Require(preview.Result.Code == CLI::CliExitCode::FilesystemFailure,
            "preview should refuse a symbolic link or reparse point in a destination path");
        Tests::Require(!std::filesystem::exists(outside.Path() / "escape.txt"),
            "symbolic-link path must not escape the selected workspace");
    }

    void TestUtf8InputAndStdin()
    {
        TemporaryDirectory workspace;
        const std::string command = Utf8Bytes(
            u8R"bf(generate { branch(Demo) { file("résumé.txt") = """café 東京""" } })bf");
        const auto commandFile = WriteCommand(workspace.Path(), command);
        const auto validate = Run(FileCommand(
            "validate", workspace.Path(), commandFile));
        Tests::Require(validate.Result.Code == CLI::CliExitCode::Success,
            "UTF-8 command files should be accepted");

        const auto stdinValidation = Run({
            "validate", "--workspace", PathToUtf8(workspace.Path()),
            "--command-file", "-"}, command);
        Tests::Require(stdinValidation.Result.Code == CLI::CliExitCode::Success,
            "UTF-8 command text should be accepted from standard input");

        const auto applied = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\n", true);
        Tests::Require(applied.Result.Code == CLI::CliExitCode::Success,
            "UTF-8 command should apply through the shared executor");
        const auto utf8Path = std::filesystem::path(std::u8string(u8"résumé.txt"));
        Tests::Require(ReadAll(workspace.Path() / "Demo" / utf8Path) ==
                Utf8Bytes(u8"café 東京"),
            "UTF-8 destination and file content should survive unchanged");

        std::string invalidCommand = "generate { branch(A) {} }";
        invalidCommand.push_back(static_cast<char>(0xc3));
        invalidCommand.push_back('(');
        const auto invalidUtf8 = WriteCommand(workspace.Path(), invalidCommand);
        const auto invalid = Run(FileCommand(
            "validate", workspace.Path(), invalidUtf8));
        Tests::Require(invalid.Result.Code == CLI::CliExitCode::CommandParsingFailure,
            "invalid UTF-8 should be rejected as command input");
    }

    void TestJsonValidationPreviewAndContentAvailability()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / "empty.txt", "");
        const std::string binaryContent{"\xff\0", 2};
        WriteAll(workspace.Path() / "binary.dat", binaryContent);
        const std::string proposed =
            "quote: \"inside\"; backslash: \\\\; tab:\t café 東京\r\nsecond line\r\n";
        const std::string command =
            "generate { file(\"résumé.txt\") = \"\"\"" +
            proposed + "\"\"\" file(empty.txt) file(binary.dat) }";
        const auto commandFile = WriteCommand(workspace.Path(), command);

        const auto validate = Run(JsonFileCommand(
            "validate", workspace.Path(), commandFile));
        Tests::Require(validate.Result.Code == CLI::CliExitCode::Success,
            "JSON validation should preserve the CLI result code");
        const auto validation = ParseJsonOutput(validate);
        Tests::Require(validation.at("schemaVersion") == 1,
            "JSON results should use schema version 1");
        Tests::Require(validation.at("applicationVersion") == "0.1.0",
            "the JSON result should expose the configured application version");
        Tests::Require(validation.at("operation") == "validate" &&
            validation.at("status") == "success" &&
            validation.at("exitCode") == static_cast<int>(validate.Result.Code),
            "JSON operation, status, and exit code should agree with the result");
        Tests::Require(validation.at("summary").at("planned") == 3 &&
            validation.at("summary").at("notExecuted") == 3,
            "validation should count planned operations as not executed");
        Tests::Require(!validation.at("operations").front().contains("existingContent"),
            "validation should not include full file contents");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "résumé.txt"),
            "JSON validation must not mutate the workspace");

        const auto preview = Run(JsonFileCommand(
            "preview", workspace.Path(), commandFile));
        Tests::Require(preview.Result.Code == CLI::CliExitCode::Success,
            "JSON preview should succeed for valid content");
        const auto previewResult = ParseJsonOutput(preview);
        const auto& emptyOperation = FindOperation(previewResult, "empty.txt");
        Tests::Require(emptyOperation.at("type") == "replace_file" &&
            emptyOperation.at("existingContent").at("availability") == "available" &&
            emptyOperation.at("existingContent").at("value") == "" &&
            emptyOperation.at("proposedContent").at("availability") == "available" &&
            emptyOperation.at("proposedContent").at("value") == "",
            "preview should distinguish an empty existing file from missing content");

        const auto& utf8Operation = FindOperation(previewResult, "résumé.txt");
        Tests::Require(utf8Operation.at("existingContent").at("availability") == "missing",
            "new files should report missing existing content explicitly");
        Tests::Require(utf8Operation.at("proposedContent").at("availability") == "available" &&
            utf8Operation.at("proposedContent").at("encoding") == "utf-8" &&
            utf8Operation.at("proposedContent").at("value") == proposed,
            "preview should preserve UTF-8, quotes, backslashes, tabs, and CRLF content");
        const auto& binaryOperation = FindOperation(previewResult, "binary.dat");
        Tests::Require(binaryOperation.at("existingContent").at("encoding") == "base64" &&
            binaryOperation.at("existingContent").at("value") == "/wA=",
            "existing non-UTF-8 bytes should be represented as base64");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "résumé.txt"),
            "JSON preview must not mutate the workspace");
    }

    void TestWorkspaceInspectionOperationsAndSafety()
    {
        TemporaryDirectory workspace;
        WriteAll(workspace.Path() / ".git" / "secret.cpp", "hidden marker\n");
        const std::string bomSource = "\xef\xbb\xbf" "first\r\nint meaning = 12;\nlast";
        WriteAll(workspace.Path() / "src" / "Alpha.cpp", bomSource);
        WriteAll(workspace.Path() / "src" / "Zeta.hpp", "int other = 1;\n");
        const auto unicodeFilename = std::filesystem::path(
            std::u8string(u8"東京.cpp"));
        const std::string unicodeRelativePath = PathToUtf8(
            std::filesystem::path(std::u8string(u8"src/東京.cpp")));
        WriteAll(workspace.Path() / "src" / unicodeFilename,
            Utf8Bytes(u8"café marker\n"));
        WriteAll(workspace.Path() / "src" / "generated" / "Hidden.cpp",
            "int meaning = 12;\n");
        WriteAll(workspace.Path() / "docs" / "Readme.md", "workspace docs\n");

        const auto treeArgs = InspectionCommand("tree", workspace.Path());
        const auto treeRun = Run(treeArgs);
        const auto tree = ParseJsonOutput(treeRun);
        Tests::Require(treeRun.Result.Code == CLI::CliExitCode::Success &&
            tree.at("operation") == "tree" && tree.at("workspaceChanged") == false,
            "tree should return a read-only JSON result");
        Tests::Require(tree.at("entries").front().at("path") == "." &&
            tree.dump() == ParseJsonOutput(Run(treeArgs)).dump(),
            "tree entries should be deterministic");
        for (const auto& entry : tree.at("entries"))
        {
            Tests::Require(entry.at("path") != ".git" &&
                entry.at("path").get<std::string>().find(".git/") == std::string::npos,
                "tree should exclude Git internals");
        }
        const auto& treeMetrics = tree.at("inspection");
        Tests::Require(treeMetrics.at("directoriesVisited") >= 3 &&
            treeMetrics.at("entriesReturned") == tree.at("entries").size(),
            "tree should report measured traversal metrics");

        auto scopedArgs = InspectionCommand("tree", workspace.Path());
        scopedArgs.insert(scopedArgs.end(), {"--path", "src"});
        const auto scoped = ParseJsonOutput(Run(scopedArgs));
        Tests::Require(scoped.at("exitCode") == 0 && scoped.at("path") == "src" &&
            scoped.at("entries").size() == 6 &&
            scoped.at("entries")[0].at("path") == "src" &&
            scoped.at("entries")[0].at("depth") == 0 &&
            scoped.at("inspection").at("complete") == true &&
            scoped.at("inspection").at("filesRead") == 0,
            "scoped tree must return complete selected subtree without reading contents");
        for (const auto& entry : scoped.at("entries"))
            Tests::Require(entry.at("path") == "src" ||
                entry.at("path").get<std::string>().starts_with("src/"),
                "scoped tree must not enumerate sibling directories");
        Tests::Require(scoped.at("inspection").at("entriesInspected").get<std::size_t>() <
            treeMetrics.at("entriesInspected").get<std::size_t>(),
            "scoped tree must inspect fewer entries than whole workspace");
        auto compactArgs = scopedArgs;
        compactArgs.push_back("--compact");
        const auto compactRun = Run(compactArgs);
        const auto compact = ParseJsonOutput(compactRun);
        Tests::Require(compact.at("entryFormat") == "compact-v1" &&
            compact.at("inspection") == scoped.at("inspection") &&
            compact.at("entries").size() == scoped.at("entries").size() &&
            compactRun.Output.size() < Run(scopedArgs).Output.size(),
            "compact tree must reduce output without changing traversal metrics");
        for (std::size_t i = 0; i < compact.at("entries").size(); ++i)
        {
            auto expanded = compact.at("entries")[i];
            for (const auto* flag : {"hidden", "symlink", "reparsePoint", "unreadable"})
                if (!expanded.contains(flag)) expanded[flag] = false;
            if (!expanded.contains("sizeBytes")) expanded["sizeBytes"] = nullptr;
            Tests::Require(expanded == scoped.at("entries")[i],
                "compact entry must retain every non-default metadata value");
        }
        auto compactLimited = compactArgs;
        compactLimited.insert(compactLimited.end(), {"--max-depth", "0"});
        const auto compactZero = ParseJsonOutput(Run(compactLimited));
        Tests::Require(compactZero.at("inspection").at("truncated") == true &&
            compactZero.at("entries").size() == 1 &&
            compactZero.at("entryFormat") == "compact-v1",
            "compact output must disclose traversal truncation");
        auto compactDenied = InspectionCommand("tree", workspace.Path());
        compactDenied.insert(compactDenied.end(), {"--path", "../outside", "--compact"});
        const auto deniedCompact = ParseJsonOutput(Run(compactDenied));
        Tests::Require(deniedCompact.at("exitCode") != 0 &&
            FindDiagnostic(deniedCompact, "PATH_TRAVERSAL").at("severity") == "error" &&
            deniedCompact.at("inspection").at("complete") == false,
            "compact output must retain safety diagnostics");
        auto duplicateCompact = compactArgs;
        duplicateCompact.push_back("--compact");
        Tests::Require(Run(duplicateCompact).Result.Code == CLI::CliExitCode::InvalidArguments,
            "duplicate compact option rejected");
        auto compactStat = InspectionCommand("stat", workspace.Path());
        compactStat.insert(compactStat.end(), {"--path", "src/Alpha.cpp", "--compact"});
        Tests::Require(Run(compactStat).Result.Code == CLI::CliExitCode::InvalidArguments,
            "compact option is limited to directory inspections");

        auto scopedLimitedArgs = scopedArgs;
        scopedLimitedArgs.insert(scopedLimitedArgs.end(), {"--max-depth", "0"});
        const auto scopedZero = ParseJsonOutput(Run(scopedLimitedArgs));
        Tests::Require(scopedZero.at("entries").size() == 1 &&
            scopedZero.at("entries")[0].at("path") == "src" &&
            scopedZero.at("inspection").at("truncated") == true,
            "scoped depth is relative to selected directory");
        scopedLimitedArgs = scopedArgs;
        scopedLimitedArgs.insert(scopedLimitedArgs.end(), {"--exclude", "src/generated"});
        const auto scopedExcluded = ParseJsonOutput(Run(scopedLimitedArgs));
        Tests::Require(scopedExcluded.at("entries").size() == 4,
            "scoped tree preserves workspace-relative exclusion matching");
        WriteAll(workspace.Path() / ".git" / "nested" / "private.txt", "private");
        WriteAll(workspace.Path() / ".bootstrapforge" / "journals" / "private.txt", "private");
        const auto refuseTree = [&](const std::string& path, const std::string& code,
            bool excludeParent = false) {
            auto args = InspectionCommand("tree", workspace.Path());
            args.insert(args.end(), {"--path", path});
            if (excludeParent) args.insert(args.end(), {"--exclude", "src"});
            const auto refused = ParseJsonOutput(Run(args));
            Tests::Require(refused.at("exitCode") != 0 &&
                refused.at("inspection").at("complete") == false &&
                FindDiagnostic(refused, code).at("severity") == "error" &&
                (!refused.contains("entries") || refused.at("entries").empty()),
                "scoped tree refuses excluded or invalid root");
        };
        refuseTree("../outside", "PATH_TRAVERSAL");
        refuseTree("src/Alpha.cpp", "PATH_NOT_DIRECTORY");
        refuseTree("missing-directory", "PATH_NOT_FOUND");
        refuseTree(".git/nested", "INSPECTION_PATH_EXCLUDED");
        refuseTree(".bootstrapforge/journals", "RECOVERY_ARTIFACT_PROTECTED");
        refuseTree("src/generated", "INSPECTION_PATH_EXCLUDED", true);
        std::filesystem::remove_all(workspace.Path() / ".bootstrapforge");

        auto invalidInspectionOptionArgs = InspectionCommand("stat", workspace.Path());
        invalidInspectionOptionArgs.insert(invalidInspectionOptionArgs.end(), {
            "--path", "src/Alpha.cpp", "--include", "*.cpp"});
        Tests::Require(Run(invalidInspectionOptionArgs).Result.Code ==
            CLI::CliExitCode::InvalidArguments,
            "inspection options unsupported by an operation should be rejected");

        auto shallowArgs = InspectionCommand("tree", workspace.Path());
        shallowArgs.insert(shallowArgs.end(), {"--max-depth", "0"});
        const auto shallow = ParseJsonOutput(Run(shallowArgs));
        Tests::Require(shallow.at("entries").size() == 1 &&
            shallow.at("entries")[0].at("path") == "." &&
            shallow.at("inspection").at("truncationReasons")[0] == "max_depth",
            "zero tree depth should return only the workspace root and report omitted children");

        auto entryLimitedArgs = InspectionCommand("tree", workspace.Path());
        entryLimitedArgs.insert(entryLimitedArgs.end(), {"--max-entries", "1"});
        const auto entryLimited = ParseJsonOutput(Run(entryLimitedArgs));
        Tests::Require(entryLimited.at("inspection").at("truncated") == true &&
            entryLimited.at("inspection").at("truncationReasons")[0] == "max_entries",
            "tree should stop at its configured entry count and disclose truncation");

        auto listArgs = InspectionCommand("list", workspace.Path());
        listArgs.insert(listArgs.end(), {"--path", "src"});
        const auto listing = ParseJsonOutput(Run(listArgs));
        Tests::Require(listing.at("entries").size() == 4 &&
            listing.at("entries")[0].at("path") == "src/Alpha.cpp" &&
            listing.at("entries")[1].at("path") == "src/Zeta.hpp" &&
            listing.at("entries")[2].at("path") == "src/generated" &&
            listing.at("entries")[3].at("path") == unicodeRelativePath,
            "list should return direct children in deterministic path order: " +
                listing.at("entries").dump());

        auto compactListArgs = listArgs;
        compactListArgs.push_back("--compact");
        const auto compactList = ParseJsonOutput(Run(compactListArgs));
        Tests::Require(compactList.at("entryFormat") == "compact-v1" &&
            compactList.at("inspection") == listing.at("inspection") &&
            compactList.at("entries").size() == listing.at("entries").size() &&
            compactList.at("entries")[0].at("sizeBytes") == listing.at("entries")[0].at("sizeBytes") &&
            !compactList.at("entries")[0].contains("unreadable"),
            "compact list retains paths, known sizes and inspection metrics");

        auto statArgs = InspectionCommand("stat", workspace.Path());
        statArgs.insert(statArgs.end(), {"--path", "src/Alpha.cpp", "--hash"});
        const auto stat = ParseJsonOutput(Run(statArgs));
        const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        const auto expectedRawHash = hasher.Compute(std::as_bytes(std::span(
            bomSource.data(), bomSource.size()))).ToHex();
        Tests::Require(stat.at("file").at("type") == "file" &&
            stat.at("file").at("sizeBytes") == bomSource.size() &&
            stat.at("file").at("encoding") == "utf-8" &&
            stat.at("file").at("hasBOM") == true &&
            stat.at("file").at("hashStatus") == "available" &&
            stat.at("file").at("blake3") == expectedRawHash,
            "stat --hash should report metadata and the raw-byte BLAKE3 fingerprint");

        WriteAll(workspace.Path() / "four-bytes.txt", "four");
        auto consistencyLimitArgs = InspectionCommand("stat", workspace.Path());
        consistencyLimitArgs.insert(consistencyLimitArgs.end(), {
            "--path", "four-bytes.txt", "--hash", "--max-total-bytes", "4"});
        const auto consistencyLimit = ParseJsonOutput(Run(consistencyLimitArgs));
#ifdef _WIN32
        Tests::Require(consistencyLimit.at("file").at("hashStatus") == "available" &&
            consistencyLimit.at("file").at("blake3") != nullptr,
            "a verified Windows share-locked handle should permit a full four-byte hash");
#else
        Tests::Require(consistencyLimit.at("file").at("hashStatus") ==
                "consistency_unverified" &&
            consistencyLimit.at("file").at("blake3") == nullptr &&
            consistencyLimit.at("inspection").at("complete") == false,
            "a full byte read without budget for stability verification must not return a hash");
#endif

        auto readArgs = InspectionCommand("read", workspace.Path());
        readArgs.insert(readArgs.end(), {"--path", "src/Alpha.cpp",
            "--start-line", "2", "--end-line", "2"});
        const auto read = ParseJsonOutput(Run(readArgs));
        const std::string exactLine = "int meaning = 12;\n";
        Tests::Require(read.at("file").at("hasBOM") == true &&
            read.at("file").at("lineEndings") == "mixed" &&
            read.at("range").at("actualStartLine") == 2 &&
            read.at("range").at("actualEndLine") == 2 &&
            read.at("range").at("startByte") == 10 &&
            read.at("range").at("endByteExclusive") == 10 + exactLine.size() &&
            read.at("range").at("content") == exactLine &&
            read.at("range").at("truncated") == false,
            "read should preserve exact mixed-ending bytes, BOM offsets, and inclusive lines");

        auto verifiedReadArgs = InspectionCommand("read", workspace.Path());
        verifiedReadArgs.insert(verifiedReadArgs.end(), {"--path", "src/Alpha.cpp",
            "--start-line", "2", "--end-line", "2", "--hash"});
        const auto verifiedRead = ParseJsonOutput(Run(verifiedReadArgs));
        Tests::Require(verifiedRead.at("range").at("content") == exactLine &&
            verifiedRead.at("file").at("hashStatus") == "available" &&
            verifiedRead.at("file").at("blake3") == expectedRawHash,
            "range and hash should represent the same verified file bytes");

        auto batchStatArgs = InspectionCommand("batch-stat", workspace.Path());
        batchStatArgs.insert(batchStatArgs.end(), {"--path", "src/Alpha.cpp",
            "--path", "src/Zeta.hpp", "--hash"});
        const auto batchStat = ParseJsonOutput(Run(batchStatArgs));
        Tests::Require(batchStat.at("exitCode") == 0 &&
            batchStat.at("batchFormat") == "inspection-v1" &&
            batchStat.at("items").size() == 2 &&
            batchStat.at("items")[0].at("file").at("blake3") == expectedRawHash &&
            batchStat.at("items")[1].at("file").at("path") == "src/Zeta.hpp" &&
            batchStat.at("inspection").at("complete") == true,
            "batch stat must return ordered verified fingerprints");
        auto batchReadArgs = InspectionCommand("batch-read", workspace.Path());
        batchReadArgs.insert(batchReadArgs.end(), {"--path", "src/Alpha.cpp",
            "--path", "src/Zeta.hpp", "--start-line", "1", "--end-line", "1", "--hash"});
        const auto batchRead = ParseJsonOutput(Run(batchReadArgs));
        Tests::Require(batchRead.at("exitCode") == 0 &&
            batchRead.at("items")[0].at("range").at("content") == "first\r\n" &&
            batchRead.at("items")[0].at("file").at("blake3") == expectedRawHash &&
            batchRead.at("items")[1].at("range").at("content") == "int other = 1;\n",
            "batch read returns exact source ranges and same-handle hashes");
        auto mixedBatch = batchStatArgs;
        mixedBatch.insert(mixedBatch.end(), {"--path", "../outside", "--path", "missing.cpp"});
        const auto mixedResult = ParseJsonOutput(Run(mixedBatch));
        Tests::Require(mixedResult.at("exitCode") == 8 &&
            mixedResult.at("items").size() == 4 &&
            mixedResult.at("inspection").at("failedItems") == 2 &&
            mixedResult.at("inspection").at("complete") == false &&
            mixedResult.at("items")[2].at("diagnostics")[0].at("code") == "PATH_TRAVERSAL",
            "batch reports each failure without hiding successful items");
        auto budgetBatch = batchReadArgs;
        budgetBatch.insert(budgetBatch.end(), {"--max-total-bytes", "4"});
        const auto budgetResult = ParseJsonOutput(Run(budgetBatch));
        Tests::Require(budgetResult.at("exitCode") == 8 &&
            budgetResult.at("inspection").at("bytesRead").get<std::size_t>() <= 4 &&
            budgetResult.at("inspection").at("omitted") == 1 &&
            budgetResult.at("inspection").at("stopReason") == "max_total_bytes",
            "batch enforces shared source-read budget");
        auto duplicateBatch = batchStatArgs;
        duplicateBatch.insert(duplicateBatch.end(), {"--path", "src/Alpha.cpp"});
        Tests::Require(Run(duplicateBatch).Result.Code == CLI::CliExitCode::InvalidArguments,
            "duplicate exact batch path rejected");
        auto boundedBatch = batchReadArgs;
        boundedBatch.insert(boundedBatch.end(), {"--max-output-bytes", "4096"});
        const auto boundedRun = Run(boundedBatch);
        Tests::Require(boundedRun.Output.size() <= 4096 &&
            ParseJsonOutput(boundedRun).at("inspection").at("requested") == 2,
            "batch output obeys aggregate serialization cap");

        // Independent workers reserve equal shares of each wave's remaining
        // aggregate budgets and publish observations in argument order.
        auto parallelStatArgs = batchStatArgs;
        parallelStatArgs.insert(parallelStatArgs.end(), {"--jobs", "4"});
        const auto parallelStatRun = Run(parallelStatArgs);
        const auto parallelStat = ParseJsonOutput(parallelStatRun);
        Tests::Require(parallelStatRun.Result.Succeeded() &&
            parallelStat.at("items") == batchStat.at("items") &&
            parallelStat.at("inspection").at("requestedJobs") == 4 &&
            parallelStat.at("inspection").at("largestReservedWave") == 2 &&
            parallelStat.at("inspection").at("launchFallbacks") == 0 &&
            parallelStat.at("inspection").at("bytesRead") == batchStat.at("inspection").at("bytesRead"),
            "parallel metadata batch retains exact item order and verified hashes");
        Tests::Require(Run(parallelStatArgs).Output == parallelStatRun.Output,
            "parallel metadata batch deterministic");
        auto parallelReadArgs = batchReadArgs;
        parallelReadArgs.insert(parallelReadArgs.end(), {"--jobs", "2"});
        const auto parallelReadRun = Run(parallelReadArgs);
        const auto parallelRead = ParseJsonOutput(parallelReadRun);
        Tests::Require(parallelReadRun.Result.Succeeded() &&
            parallelRead.at("items") == batchRead.at("items") &&
            parallelRead.at("inspection").at("bytesRead") == batchRead.at("inspection").at("bytesRead"),
            "parallel range reads preserve exact source bytes and hashes");
        auto parallelMixedArgs = mixedBatch;
        parallelMixedArgs.insert(parallelMixedArgs.end(), {"--jobs", "4"});
        const auto parallelMixed = ParseJsonOutput(Run(parallelMixedArgs));
        Tests::Require(parallelMixed.at("exitCode") == 8 &&
            parallelMixed.at("items") == mixedResult.at("items") &&
            parallelMixed.at("inspection").at("attempted") == 4 &&
            parallelMixed.at("inspection").at("failedItems") == 2,
            "parallel failure and traversal refusal retain input order");
        auto parallelTightArgs = parallelReadArgs;
        parallelTightArgs.insert(parallelTightArgs.end(), {"--max-total-bytes", "8"});
        const auto parallelTight = ParseJsonOutput(Run(parallelTightArgs));
        Tests::Require(parallelTight.at("exitCode") == 8 &&
            parallelTight.at("inspection").at("complete") == false &&
            parallelTight.at("inspection").at("largestReservedWave") == 2 &&
            parallelTight.at("inspection").at("bytesRead").get<std::size_t>() <= 8,
            "parallel read reservations enforce aggregate byte cap");
        auto parallelOutputArgs = parallelReadArgs;
        parallelOutputArgs.insert(parallelOutputArgs.end(), {"--max-output-bytes", "4096"});
        const auto parallelOutputRun = Run(parallelOutputArgs);
        const auto parallelOutput = ParseJsonOutput(parallelOutputRun);
        Tests::Require(parallelOutputRun.Output.size() <= 4096 &&
            parallelOutput.at("inspection").at("requested") == 2 &&
            parallelOutput.at("inspection").at("returned") == parallelOutput.at("items").size(),
            "parallel batch obeys shared output cap");
        // REF-08: adaptive scheduling retains input order and hard caps.
#ifdef _WIN32
        {
            const auto schedulerRoot = workspace.Path() / "scheduler-fixture";
            std::filesystem::create_directories(schedulerRoot);
            const std::string large(192 * 1024, 'x');
            const std::string smallPayload(4096, 'y');
            WriteAll(schedulerRoot / "Large.cpp", large);
            WriteAll(schedulerRoot / "Small.cpp", smallPayload);
            auto skewed = InspectionCommand("batch-stat", workspace.Path());
            skewed.insert(skewed.end(), {"--path", "scheduler-fixture/Large.cpp",
                "--path", "scheduler-fixture/Small.cpp", "--hash", "--jobs", "2",
                "--max-total-bytes", "204800"});
            const auto equalSkew = ParseJsonOutput(Run(skewed));
            auto adaptiveSkew = skewed;
            adaptiveSkew.push_back("--adaptive");
            const auto weighted = ParseJsonOutput(Run(adaptiveSkew));
            Tests::Require(equalSkew.at("exitCode") == 8 &&
                weighted.at("exitCode") == 0 &&
                weighted.at("items")[0].at("file").at("blake3") == RawFingerprint(large) &&
                weighted.at("items")[1].at("file").at("blake3") == RawFingerprint(smallPayload) &&
                weighted.at("inspection").at("bytesRead") == large.size() + smallPayload.size() &&
                weighted.at("inspection").at("weightedWaves") == 1 &&
                weighted.at("inspection").at("largestConcurrentWave") == 2 &&
                weighted.at("inspection").at("sizeHintsAuthoritative") == false,
                "size-aware reservations avoid unnecessary skewed-file truncation");
            auto smallAdaptive = parallelStatArgs;
            smallAdaptive.push_back("--adaptive");
            const auto smallResult = ParseJsonOutput(Run(smallAdaptive));
            Tests::Require(smallResult.at("items") == batchStat.at("items") &&
                smallResult.at("inspection").at("inlineWaves") == 1 &&
                smallResult.at("inspection").at("workerThreadsStarted") == 0,
                "tiny known workloads execute inline without thread startup");
            auto poolArgs = InspectionCommand("batch-stat", workspace.Path());
            for (int i = 0; i < 6; ++i)
            {
                const auto path = "scheduler-fixture/Unit" + std::to_string(i) + ".cpp";
                WriteAll(workspace.Path() / path, std::string(65536, static_cast<char>('a'+i)));
                poolArgs.insert(poolArgs.end(), {"--path", path});
            }
            poolArgs.insert(poolArgs.end(), {"--hash", "--jobs", "2"});
            const auto equalPool = ParseJsonOutput(Run(poolArgs));
            poolArgs.push_back("--adaptive");
            const auto pooled = ParseJsonOutput(Run(poolArgs));
            Tests::Require(pooled.at("exitCode") == 0 &&
                pooled.at("items") == equalPool.at("items") &&
                pooled.at("inspection").at("workerThreadsStarted") == 2 &&
                pooled.at("inspection").at("pooledTasks") == 6 &&
                pooled.at("inspection").at("weightedWaves") == 3 &&
                pooled.at("inspection").at("bytesRead") == equalPool.at("inspection").at("bytesRead"),
                "worker pool reused across waves with identical verified observations");
            auto unknown = parallelMixedArgs;
            unknown.push_back("--adaptive");
            const auto unknownResult = ParseJsonOutput(Run(unknown));
            Tests::Require(unknownResult.at("items") == parallelMixed.at("items") &&
                unknownResult.at("inspection").at("weightedWaves") == 0,
                "unknown hints fall back without hiding unsafe or missing paths");
            auto readAdaptive = parallelReadArgs;
            readAdaptive.push_back("--adaptive");
            Tests::Require(ParseJsonOutput(Run(readAdaptive)).at("items") == batchRead.at("items"),
                "adaptive range results match ordinary batch");
            auto outputAdaptive = parallelOutputArgs;
            outputAdaptive.push_back("--adaptive");
            const auto outputRun = Run(outputAdaptive);
            Tests::Require(outputRun.Output.size() <= 4096 &&
                ParseJsonOutput(outputRun).at("inspection").at("requested") == 2,
                "adaptive scheduler obeys output caps");
            auto noHash = InspectionCommand("batch-stat", workspace.Path());
            noHash.insert(noHash.end(), {"--path", "scheduler-fixture/Large.cpp", "--path",
                "scheduler-fixture/Small.cpp", "--jobs", "2", "--max-total-bytes", "4"});
            const auto prefixBound = ParseJsonOutput(Run(noHash));
            Tests::Require(prefixBound.at("exitCode") == 8 &&
                prefixBound.at("inspection").at("bytesRead").get<std::size_t>() <= 4 &&
                prefixBound.at("inspection").at("omitted") == 1,
                "metadata-only encoding prefix also consumes aggregate read budget");
            auto badAdaptive = batchStatArgs;
            badAdaptive.push_back("--adaptive");
            Tests::Require(Run(badAdaptive).Result.Code == CLI::CliExitCode::InvalidArguments &&
                Run({"stat", "--adaptive", "--json"}).Result.Code == CLI::CliExitCode::InvalidArguments,
                "adaptive policy requires explicit bounded parallel batch");
            std::filesystem::remove_all(schedulerRoot);
        }
#endif
        auto oneJobArgs = batchReadArgs;
        oneJobArgs.insert(oneJobArgs.end(), {"--jobs", "1"});
        Tests::Require(ParseJsonOutput(Run(oneJobArgs)) == batchRead,
            "explicit one-job mode preserves sequential schema and behavior");
        for (const auto* jobs : {"0", "5", "-1"})
        {
            auto invalidJobs = batchStatArgs;
            invalidJobs.insert(invalidJobs.end(), {"--jobs", jobs});
            Tests::Require(Run(invalidJobs).Result.Code == CLI::CliExitCode::InvalidArguments,
                "parallel worker count bounded");
        }
        auto duplicateJobs = parallelStatArgs;
        duplicateJobs.insert(duplicateJobs.end(), {"--jobs", "2"});
        Tests::Require(Run(duplicateJobs).Result.Code == CLI::CliExitCode::InvalidArguments,
            "duplicate worker-count option rejected");
        auto unsafeJobs = InspectionCommand("stat", workspace.Path());
        unsafeJobs.insert(unsafeJobs.end(), {"--path", "src/Alpha.cpp", "--jobs", "2"});
        Tests::Require(Run(unsafeJobs).Result.Code == CLI::CliExitCode::InvalidArguments,
            "worker-count option limited to read-only batch operations");

#ifdef _WIN32
        // Synthetic File API + CTest evidence: direct dependencies, reverse
        // closure, script helper targets, and conservative refusal.
        {
            using J = nlohmann::json;
            const auto root = workspace.Path();
            const auto build = root / "plan-build";
            const auto reply = build / ".cmake/api/v1/reply";
            const auto save = [&](const auto& path, const J& json) { WriteAll(path, json.dump()); };
            const auto ref = [](const char* name) {
                return J{{"name", name}, {"id", name}, {"jsonFile", std::string(name) + ".json"}};
            };
            const auto target = [&](const char* name, const char* type,
                const char* source, J deps) {
                J j = {{"name", name}, {"id", name}, {"type", type},
                    {"sources", J::array({{{"path", source}, {"compileGroupIndex", 0}}})},
                    {"dependencies", deps}};
                if (std::string_view(type) == "EXECUTABLE")
                    j["artifacts"] = J::array({{{"path", std::string("bin/") + name + ".exe"}}});
                save(reply / (std::string(name) + ".json"), j);
            };
            save(reply / "index.json", {{"objects", J::array({{{"kind", "codemodel"},
                {"version", {{"major", 2}}}, {"jsonFile", "model.json"}}})}});
            save(reply / "model.json", {{"kind", "codemodel"}, {"version", {{"major", 2}}},
                {"paths", {{"source", PathToUtf8(root)}, {"build", PathToUtf8(build)}}},
                {"configurations", J::array({{{"name", "Debug"}, {"targets",
                    J::array({ref("Core"), ref("CoreTest"), ref("Helper"), ref("OtherTest")})}}})}});
            target("Core", "STATIC_LIBRARY", "src/Alpha.cpp", J::array());
            target("CoreTest", "EXECUTABLE", "tests/Core.cpp", J::array({{{"id", "Core"}}}));
            target("Helper", "EXECUTABLE", "tests/Helper.cpp", J::array());
            target("OtherTest", "EXECUTABLE", "tests/Other.cpp", J::array());
            const auto exe = [&](const char* name) { return PathToUtf8(build / "bin" /
                (std::string(name) + ".exe")); };
            J inventory = {{"kind", "ctestInfo"}, {"version", {{"major", 1}}},
                {"tests", J::array({
                    {{"name", "CoreTest"}, {"command", J::array({exe("CoreTest")})}},
                    {{"name", "ScriptTest"}, {"command", J::array({"C:/cmake/bin/cmake.exe",
                        "-DCLI_EXECUTABLE=" + exe("CoreTest"), "-DHELPER=" + exe("Helper"),
                        "-P", PathToUtf8(root / "tests/script.cmake")})}},
                    {{"name", "OtherTest"}, {"command", J::array({exe("OtherTest")})}}
                })}};
            const auto inventoryPath = build / "tests.json";
            save(inventoryPath, inventory);
            auto planArgs = InspectionCommand("build-plan", root);
            planArgs.insert(planArgs.end(), {"--path", "src/Alpha.cpp",
                "--build-index", "plan-build/.cmake/api/v1/reply/index.json",
                "--test-inventory", "plan-build/tests.json", "--configuration", "Debug"});
            const auto plan = ParseJsonOutput(Run(planArgs));
            Tests::Require(plan.at("selection") == "focused" &&
                plan.at("advisoryOnly") == true && plan.at("requiresFullQualification") == true &&
                plan.at("tests") == J::array({"CoreTest", "ScriptTest"}) &&
                plan.at("buildTargets") == J::array({"Core", "CoreTest", "Helper"}) &&
                plan.at("testBuildTargets") == J::array({"CoreTest", "Helper"}) &&
                plan.at("registeredTestCount") == 3 &&
                plan.at("workspaceChanged") == false,
                "build plan uses reverse closure and script helper dependencies");
            // REF-09 packages retain only explicit observations and
            // advisory planning evidence, never execution authority.
            auto contextArgs = InspectionCommand("context-package", root);
            const auto definitionFile = root / "context-definition.cpp";
            const std::string definitionText = "int ContextTarget() { return 7; }";
            WriteAll(definitionFile, definitionText + "\n");
            J context = {{"schemaVersion", 1}, {"task", "Review a bounded source change."},
                {"sources", J::array({
                    {{"path", "src/Alpha.cpp"}, {"startLine", 1}, {"endLine", 1}},
                    {{"path", "context-definition.cpp"}, {"symbol", "ContextTarget"}}})},
                {"conventions", J::array({
                    {{"path", "src/Zeta.hpp"}, {"startLine", 1}, {"endLine", 1}}})},
                {"overview", {{"path", "src"}}},
                {"testPlan", {{"changedPaths", J::array({"src/Alpha.cpp"})},
                    {"buildIndex", "plan-build/.cmake/api/v1/reply/index.json"},
                    {"testInventory", "plan-build/tests.json"}, {"configuration", "Debug"}}}};
            const auto packagedRun = Run(contextArgs, context.dump());
            const auto packaged = ParseJsonOutput(packagedRun);
            Tests::Require(packagedRun.Result.Succeeded() &&
                packaged.at("contextFormat") == "development-context-v1" &&
                packaged.at("task") == context.at("task") &&
                packaged.at("selectionPolicy") == "explicit_only" &&
                packaged.at("atomicSnapshot") == false &&
                packaged.at("requiresFreshVerification") == true &&
                packaged.at("requiresFullQualification") == true &&
                packaged.at("workspaceChanged") == false &&
                packaged.at("approvalRequired") == false &&
                packaged.at("inspection").at("completeItems") == 5 &&
                packaged.at("items")[0].at("result").at("file").at("blake3") == expectedRawHash &&
                packaged.at("items")[1].at("result").at("definition").at("text") == definitionText &&
                packaged.at("items")[2].at("role") == "convention" &&
                packaged.at("items")[3].at("role") == "overview" &&
                packaged.at("items")[4].at("result").at("tests") == plan.at("tests") &&
                packaged.at("testPlanState") == "focused_advisory",
                "context package preserves exact source evidence and advisory tests: " + packaged.dump().substr(0, 2048));
            Tests::Require(Run(contextArgs, context.dump()).Output == packagedRun.Output,
                "context package stable for unchanged explicit observations");
            auto incremental = context;
            incremental["sources"][0]["knownSourceBlake3"] = expectedRawHash;
            incremental["sources"][1]["knownSourceBlake3"] =
                packaged.at("items")[1].at("result").at("definition").at("sourceBlake3");
            incremental["conventions"][0]["knownSourceBlake3"] =
                packaged.at("items")[2].at("result").at("file").at("blake3");
            const auto incrementalRun = Run(contextArgs, incremental.dump());
            const auto refreshed = ParseJsonOutput(incrementalRun);
            Tests::Require(incrementalRun.Result.Succeeded() &&
                refreshed.at("inspection").at("completeItems") == 5 &&
                refreshed.at("items")[0].at("contentState") == "unchanged_text_omitted" &&
                !refreshed.at("items")[0].at("result").at("range").contains("content") &&
                refreshed.at("items")[0].at("result").at("file").at("blake3") == expectedRawHash &&
                refreshed.at("items")[1].at("contentState") == "unchanged_text_omitted" &&
                !refreshed.at("items")[1].at("result").at("definition").contains("text") &&
                refreshed.at("items")[1].at("result").at("definition").at("rangeBlake3") ==
                    packaged.at("items")[1].at("result").at("definition").at("rangeBlake3") &&
                refreshed.at("items")[2].at("contentState") == "unchanged_text_omitted" &&
                refreshed.at("items")[4] == packaged.at("items")[4],
                "incremental context omits only verified matching source text");
            WriteAll(definitionFile, "int ContextTarget() { return 8; }\n");
            const auto changedContext = ParseJsonOutput(Run(contextArgs, incremental.dump()));
            Tests::Require(changedContext.at("items")[1].at("contentState") == "returned" &&
                changedContext.at("items")[1].at("result").at("definition").at("text") ==
                    "int ContextTarget() { return 8; }",
                "same-size changed source returns new text");
            WriteAll(definitionFile, definitionText + "\n");
            auto invalidKnown = incremental;
            invalidKnown["sources"][0]["knownSourceBlake3"] = std::string(64, '0');
            Tests::Require(Run(contextArgs, invalidKnown.dump()).Result.Code ==
                CLI::CliExitCode::InvalidArguments, "invalid prior digest rejected");
            auto incompleteKnown = incremental;
            incompleteKnown["sources"][0]["endLine"] = 500;
            const auto incompleteRefresh = ParseJsonOutput(Run(contextArgs, incompleteKnown.dump()));
            Tests::Require(incompleteRefresh.at("items")[0].at("contentState") == "incomplete" &&
                incompleteRefresh.at("items")[0].at("complete") == false,
                "matching hash does not hide incomplete range");
            auto noPlan = context;
            noPlan.erase("testPlan");
            const auto unplanned = ParseJsonOutput(Run(contextArgs, noPlan.dump()));
            Tests::Require(unplanned.at("testPlanState") == "not_requested" &&
                unplanned.at("testRecommendation") == "full_qualification",
                "no fabricated test selection");
            auto failedContext = context;
            failedContext["sources"][0]["path"] = "../outside.cpp";
            failedContext["testPlan"]["changedPaths"] = J::array({"src/Zeta.hpp"});
            const auto partial = ParseJsonOutput(Run(contextArgs, failedContext.dump()));
            Tests::Require(partial.at("exitCode") == 8 &&
                partial.at("items")[0].at("complete") == false &&
                partial.at("items")[0].at("diagnostics")[0].at("code") == "PATH_TRAVERSAL" &&
                partial.at("items")[1].at("complete") == true &&
                partial.at("testPlanState") == "full_fallback" &&
                partial.at("testRecommendation") == "full_qualification",
                "context gaps and conservative planner fallback are explicit");
            auto budgetContextArgs = contextArgs;
            budgetContextArgs.insert(budgetContextArgs.end(), {"--max-total-bytes", "4"});
            const auto boundedContext = ParseJsonOutput(Run(budgetContextArgs, context.dump()));
            Tests::Require(boundedContext.at("exitCode") == 8 &&
                boundedContext.at("inspection").at("omitted") == 5 &&
                boundedContext.at("inspection").at("dispatched") == 0,
                "context reservation cannot exceed aggregate budget");
            auto cappedContextArgs = contextArgs;
            cappedContextArgs.insert(cappedContextArgs.end(), {"--max-output-bytes", "4096"});
            const auto cappedContext = Run(cappedContextArgs, context.dump());
            Tests::Require(cappedContext.Output.size() <= 4096 &&
                ParseJsonOutput(cappedContext).at("inspection").at("omitted") == 5,
                "context output cap reports omitted selections");
            for (const auto& bad : std::vector<std::string>{"", std::string(65537, 'x'),
                "{\"schemaVersion\":1,\"schemaVersion\":1,\"task\":\"x\",\"sources\":[]}",
                "{\"schemaVersion\":1,\"task\":\"x\",\"sources\":[{\"path\":\"a\",\"symbol\":\"x\",\"command\":\"apply\"}]}",
                "{\"schemaVersion\":1,\"task\":\"x\",\"sources\":[{\"path\":\"a\",\"startLine\":1,\"endLine\":501}]}"})
                Tests::Require(Run(contextArgs, bad).Result.Code == CLI::CliExitCode::InvalidArguments,
                    "malformed or executable context selector rejected before inspection");
            std::filesystem::remove(definitionFile);
            auto headerPlan = planArgs;
            // Find the path argument independent of the helper layout.
            for (auto& arg : headerPlan) if (arg == "src/Alpha.cpp") arg = "src/Zeta.hpp";
            const auto header = ParseJsonOutput(Run(headerPlan));
            Tests::Require(header.at("selection") == "full" && !header.contains("tests"),
                "header change requires full qualification");
            // REF-10: explain the existing selection, fingerprint exact
            // evidence bytes and conservatively retain CTest ordering edges.
            const auto& selectionEvidence = plan.at("selectionEvidence");
            Tests::Require(plan.at("evidenceIdentityFormat") == "sorted-relative-path-blake3-v1" &&
                plan.at("evidenceBlake3").get<std::string>().size() == 64 &&
                plan.at("evidenceBlake3") == ParseJsonOutput(Run(planArgs)).at("evidenceBlake3") &&
                selectionEvidence.at("sourceOwners")[0].at("targets") == J::array({"Core"}) &&
                plan.at("directlyAffectedTestCount") == 2 &&
                plan.at("orderingExpandedTestCount") == 0 &&
                selectionEvidence.at("selectedTests").size() == 2,
                "planner emits deterministic evidence identity and source/test explanations");
            const J originalInventory = inventory;
            inventory["tests"][0]["properties"] = J::array({{{"name", "RUN_SERIAL"}, {"value", true}}});
            inventory["tests"][2]["properties"] = J::array({{{"name", "RUN_SERIAL"}, {"value", true}}});
            inventory["tests"][1]["command"].insert(inventory["tests"][1]["command"].begin()+1,
                "-DCONFIGURATION=Debug");
            save(inventoryPath, inventory);
            const auto serialPlan = ParseJsonOutput(Run(planArgs));
            Tests::Require(serialPlan.at("selection") == "focused" &&
                serialPlan.at("tests") == plan.at("tests") &&
                serialPlan.at("selectedRunSerialTests") == J::array({"CoreTest"}),
                "serial scheduling does not expand selection and is reported");
            inventory["tests"][0]["properties"][0]["value"] = "true";
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "invalid_run_serial",
                "malformed RUN_SERIAL refused");
            inventory["tests"][0]["properties"][0]["value"] = false;
            inventory["tests"][1]["command"][1] = "-DCONFIGURATION=Release";
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "test_configuration_mismatch",
                "mismatched script configuration refused");
            inventory["tests"][1]["command"][1] = "-DCONFIGURATION=Debug";
            inventory["tests"][1]["command"].insert(inventory["tests"][1]["command"].begin()+1,
                "-DCONFIGURATION=Debug");
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "duplicate_or_invalid_test_definition",
                "duplicate script definitions refused");
            inventory = originalInventory;
            inventory["tests"][0]["properties"] = J::array({{{"name", "DEPENDS"},
                {"value", J::array({"OtherTest"})}}});
            save(inventoryPath, inventory);
            const auto orderedPlan = ParseJsonOutput(Run(planArgs));
            Tests::Require(orderedPlan.at("selection") == "focused" &&
                orderedPlan.at("tests") == J::array({"CoreTest", "OtherTest", "ScriptTest"}) &&
                orderedPlan.at("testBuildTargets") == J::array({"CoreTest", "Helper", "OtherTest"}) &&
                orderedPlan.at("directlyAffectedTestCount") == 2 &&
                orderedPlan.at("orderingExpandedTestCount") == 1 &&
                orderedPlan.at("testDependencyEdges") == 1 &&
                orderedPlan.at("evidenceBlake3") != plan.at("evidenceBlake3"),
                "explicit prerequisite expands both tests and their executable build targets");
            inventory = originalInventory;
            inventory["tests"][2]["properties"] = J::array({{{"name", "DEPENDS"},
                {"value", J::array({"CoreTest"})}}});
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("tests") == orderedPlan.at("tests"),
                "test ordering dependents retained as well as prerequisites");
            inventory["tests"][0]["properties"] = J::array({{{"name", "DEPENDS"},
                {"value", J::array({"OtherTest"})}}});
            save(inventoryPath, inventory);
            const auto cycle = ParseJsonOutput(Run(planArgs));
            Tests::Require(cycle.at("selection") == "full" && cycle.at("reason") ==
                "cyclic_test_dependencies" && !cycle.contains("tests"),
                "cyclic test ordering evidence requires full qualification");
            inventory = originalInventory;
            inventory["tests"][0]["properties"] = J::array({{{"name", "DEPENDS"},
                {"value", J::array({"MissingTest"})}}});
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "missing_test_dependency",
                "unknown ordering prerequisite cannot yield a focused plan");
            inventory["tests"][0]["properties"][0]["value"] = J::array({"CoreTest"});
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "invalid_test_dependency",
                "self dependency cannot yield a focused plan");
            inventory = originalInventory;
            inventory["tests"][0]["properties"] = J::array({
                {{"name", "TIMEOUT"}, {"value", 1}}, {{"name", "TIMEOUT"}, {"value", 2}}});
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "duplicate_test_property",
                "duplicate property evidence refused");
            inventory = originalInventory;
            save(inventoryPath, inventory);
            // Even insignificant raw byte changes change the manifest
            // identity without changing the advisory selection.
            WriteAll(inventoryPath, inventory.dump() + "\n");
            const auto reserialized = ParseJsonOutput(Run(planArgs));
            Tests::Require(reserialized.at("tests") == plan.at("tests") &&
                reserialized.at("evidenceBlake3") != plan.at("evidenceBlake3"),
                "evidence identity is sensitive to exact raw bytes");
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("evidenceBlake3") == plan.at("evidenceBlake3"),
                "restoring evidence restores its identity");
            auto unknownPlan = planArgs;
            for (auto& arg : unknownPlan) if (arg == "src/Alpha.cpp") arg = "unmapped.cpp";
            Tests::Require(ParseJsonOutput(Run(unknownPlan)).at("reason") == "unmapped_source",
                "unmapped translation unit requires full qualification");
            inventory["tests"][0]["properties"] = J::array({{{"name", "FIXTURES_REQUIRED"},
                {"value", "setup"}}});
            save(inventoryPath, inventory);
            Tests::Require(ParseJsonOutput(Run(planArgs)).at("reason") == "unsupported_test_property",
                "unsupported test dependencies require full qualification");
            auto tightPlan = planArgs;
            tightPlan.insert(tightPlan.end(), {"--max-total-bytes", "4"});
            Tests::Require(ParseJsonOutput(Run(tightPlan)).at("selection") == "full",
                "evidence cap cannot produce a focused selection");
        }
#endif
#ifdef _WIN32
        // One parent-owned stream, bounded frames, no mutation dispatch.
        {
            using J = nlohmann::json;
            const std::vector<std::string> sessionArgs{"inspection-session", "--workspace",
                PathToUtf8(workspace.Path())};
            const auto frame = [](std::size_t id, std::vector<std::string> args) {
                return J{{"id", id}, {"args", args}}.dump() + "\n";
            };
            const auto lines = [](const std::string& output) {
                std::istringstream stream(output);
                std::vector<J> result;
                for (std::string line; std::getline(stream, line);)
                    result.push_back(J::parse(line));
                return result;
            };
            const auto session = Run(sessionArgs,
                frame(1, {"stat", "--path", "src/Alpha.cpp", "--hash"}) +
                frame(2, {"apply", "--command-file", "-"}) +
                frame(3, {"stat", "--workspace", "outside", "--path", "src/Alpha.cpp"}) +
                "{\"id\":4,\"id\":4,\"args\":[\"tree\"]}\n" +
                frame(5, {"stat", "--path", "../outside"}) +
                frame(6, {"batch-read", "--path", "src/Alpha.cpp", "--path", "src/Zeta.hpp",
                    "--start-line", "1", "--end-line", "1", "--hash", "--jobs", "2"}) +
                frame(7, {"close"}) + frame(8, {"tree"}), true);
            const auto responses = lines(session.Output);
            Tests::Require(session.Result.Succeeded() && responses.size() == 8 &&
                responses[0].at("sessionFormat") == "inspection-session-v1" &&
                responses[1].at("result").at("file").at("blake3") == expectedRawHash &&
                responses[2].at("status") == "rejected" &&
                responses[3].at("status") == "rejected" &&
                responses[4].at("reason") == "invalid_request" &&
                responses[5].at("result").at("exitCode") != 0 &&
                responses[6].at("result").at("items") == batchRead.at("items") &&
                responses[7].at("status") == "closed" &&
                responses[7].at("reason") == "requested",
                "inspection session permits only bounded read operations and preserves native results");
            const auto injection = Run(sessionArgs,
                frame(1, {"stat", "--path", "--workspace"}) +
                frame(2, {"tree", "--max-total-bytes", "99999999"}) +
                frame(3, {"inspection-session"}) +
                frame(2, {"tree"}) + frame(5, {"close"}));
            const auto denied = lines(injection.Output);
            Tests::Require(denied.size() == 6 && denied[1].at("status") == "rejected" &&
                denied[2].at("status") == "rejected" && denied[3].at("status") == "rejected" &&
                denied[4].at("reason") == "invalid_request",
                "session refuses option injection, nested sessions and replayed sequence numbers");
            const auto oversized = Run(sessionArgs, std::string(16385, 'x') + "\n" + frame(1, {"tree"}));
            const auto oversizeLines = lines(oversized.Output);
            Tests::Require(!oversized.Result.Succeeded() && oversizeLines.size() == 2 &&
                oversizeLines[1].at("reason") == "invalid_frame",
                "oversized frame terminates without dispatch");
            const auto unterminated = Run(sessionArgs, "{\"id\":1,\"args\":[\"tree\"]}");
            Tests::Require(!unterminated.Result.Succeeded() &&
                lines(unterminated.Output).back().at("reason") == "invalid_frame",
                "unterminated frame rejected");
            Tests::Require(Run(sessionArgs, "").Result.Succeeded() &&
                lines(Run(sessionArgs, "").Output).size() == 1,
                "clean EOF closes session");
            std::string manyFrames;
            for (std::size_t i = 1; i <= 65; ++i)
                manyFrames += frame(i, {"apply"});
            const auto boundedSession = Run(sessionArgs, manyFrames);
            const auto boundedLines = lines(boundedSession.Output);
            Tests::Require(boundedSession.Result.Succeeded() && boundedLines.size() == 66 &&
                boundedLines.back().at("reason") == "frame_limit",
                "all frames including denied requests count against session limit");
            Tests::Require(Run({"inspection-session", "--workspace", "."}).Result.Code != CLI::CliExitCode::Success,
                "session startup requires an explicit absolute workspace");
            // REF-06 v2 preserves v1 and adds bounded mixed frames,
            // cumulative reservations and explicit between-request cancel.
            auto v2Args = sessionArgs;
            v2Args.insert(v2Args.end(), {"--protocol", "2"});
            const auto v2Frame = [](std::size_t id, J fields) {
                fields["id"] = id;
                return fields.dump() + "\n";
            };
            const J mixedItems = J::array({
                J::array({"stat", "--path", "src/Alpha.cpp", "--hash"}),
                J::array({"read", "--path", "src/Alpha.cpp", "--start-line", "1", "--end-line", "1", "--hash"}),
                J::array({"edit-prepare", "--path", "src/Alpha.cpp"})});
            const auto v2 = Run(v2Args,
                v2Frame(1, {{"items", mixedItems}, {"compact", true}, {"readBytes", 65536}}) +
                frame(2, {"apply"}) +
                v2Frame(3, {{"args", J::array({"stat", "--path", "src/Alpha.cpp", "--hash"})},
                    {"readBytes", 4096}, {"outputBytes", 4096}}) +
                v2Frame(4, {{"args", J::array({"tree"})}, {"readBytes", 4194305}}) +
                frame(5, {"cancel"}) + frame(6, {"tree"}));
            const auto v2Lines = lines(v2.Output);
            Tests::Require(v2.Result.Succeeded() && v2Lines.size() == 6 &&
                v2Lines[0].at("sessionFormat") == "inspection-session-v2" &&
                v2Lines[0].at("processDeadlinesEnforced") == false &&
                v2Lines[1].at("result").at("inspection").at("complete") == true &&
                v2Lines[1].at("resources").at("readBytesReserved") == 65536 &&
                v2Lines[2].at("status") == "rejected" &&
                v2Lines[2].at("resources").at("readBytesReserved") == 65536 &&
                v2Lines[3].at("result").at("file").at("blake3") == expectedRawHash &&
                v2Lines[3].at("resources").at("readBytesReserved") == 69632 &&
                v2Lines[4].at("reason") == "invalid_request" &&
                v2Lines[5].at("reason") == "cancelled_between_requests" &&
                v2Lines[5].at("resources").at("framesConsumed") == 5 &&
                v2Lines[5].at("resources").at("requestsDispatched") == 2,
                "v2 supports mixed results, reservations, denials and cancellation");
            const auto sessionMixedResult = CLI::ExpandMixedInspectionResponse(
                nlohmann::ordered_json::parse(v2Lines[1].at("result").dump()));
            Tests::Require(sessionMixedResult && sessionMixedResult->at("items")[0].at("result").at("file").at("blake3") ==
                expectedRawHash &&
                sessionMixedResult->at("items")[2].at("result").at("headers")[0].at("originalBlake3") ==
                    expectedRawHash, "v2 mixed compact result retains verified fingerprints");
            // Every reservation is charged even when only metadata is
            // inspected. A budget-exhausted frame cannot dispatch.
            std::string exhaust;
            for (std::size_t i = 1; i <= 17; ++i)
                exhaust += frame(i, {"stat", "--path", "src/Alpha.cpp"});
            exhaust += frame(18, {"close"});
            const auto exhausted = lines(Run(v2Args, exhaust).Output);
            Tests::Require(exhausted.size() == 19 &&
                exhausted[16].at("resources").at("readBytesRemaining") == 0 &&
                exhausted[17].at("reason") == "read_budget" &&
                exhausted[17].at("resources").at("requestsDispatched") == 16 &&
                exhausted[18].at("status") == "closed",
                "v2 aggregate read cap enforced before dispatch");
            // Repeated large range reads must never exceed the complete
            // session wire cap, even when each request is individually safe.
            const auto outputFixture = workspace.Path() / "session-output.txt";
            std::string largeSource;
            for (std::size_t i = 0; i < 1000; ++i)
                largeSource += std::string(100, 'x') + "\n";
            WriteAll(outputFixture, largeSource);
            // The native read path itself caps returned text at 16 KiB;
            // use six independent ranges per frame to reach the session cap.
            J outputItems = J::array();
            for (std::size_t i = 0; i < 6; ++i)
                outputItems.push_back(J::array({"read", "--path", "session-output.txt",
                    "--start-line", "1", "--end-line", "1000", "--max-return-bytes", "120000"}));
            std::string outputFrames;
            for (std::size_t i = 1; i <= 64; ++i)
                outputFrames += v2Frame(i, {{"items", outputItems}, {"readBytes", 262144}});
            const auto outputSession = Run(v2Args, outputFrames);
            const auto outputLines = lines(outputSession.Output);
            Tests::Require(outputSession.Result.Succeeded() &&
                outputSession.Output.size() <= 4u * 1024u * 1024u &&
                outputLines.back().at("status") == "closed" &&
                outputLines.back().at("resources").at("requestsDispatched").get<std::size_t>() < 64 &&
                outputLines.back().at("reason") == "output_budget",
                "v2 aggregate serialized output cap stops subsequent dispatch");
            std::filesystem::remove(outputFixture);
            const auto reconnect = lines(Run(v2Args, frame(1, {"stat", "--path",
                "src/Alpha.cpp", "--hash"}) + frame(2, {"close"})).Output);
            Tests::Require(reconnect[0].at("resources").at("readBytesReserved") == 0 &&
                reconnect[1].at("result").at("file").at("blake3") == expectedRawHash,
                "fresh session reconnect does not inherit old state");
            const auto v2Denied = lines(Run(v2Args,
                "{\"id\":1,\"args\":[\"tree\"],\"items\":[[\"tree\"]]}\n" +
                v2Frame(2, {{"args", J::array({"stat", "--workspace", "outside"})}}) +
                frame(3, {"close"})).Output);
            Tests::Require(v2Denied[1].at("reason") == "invalid_request" &&
                v2Denied[2].at("reason") == "operation_or_option_denied" &&
                v2Denied[2].at("resources").at("requestsDispatched") == 0,
                "v2 rejects ambiguous schema and workspace override");
            bool pinObserved = false;
            const auto pinned = Infrastructure::Generation::WithPinnedInspectionWorkspace(
                std::filesystem::canonical(workspace.Path()), [&] {
                    const HANDLE handle = CreateFileW(workspace.Path().c_str(), DELETE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
                    else pinObserved = GetLastError() == ERROR_SHARING_VIOLATION;
                    return true;
                });
            Tests::Require(pinned && pinObserved, "session root pin denies conflicting delete access");
        }
#endif
        // Profiling is an opt-in stderr side channel, not a different
        // inspection response or a change to resource/approval semantics.
        {
            const auto ordinary = Run(statArgs);
            auto profiledArgs = statArgs;
            profiledArgs.push_back("--profile");
            const auto profiled = Run(profiledArgs);
            const auto report = nlohmann::json::parse(profiled.Error);
            Tests::Require(profiled.Output == ordinary.Output && ordinary.Error.empty() &&
                profiled.Result.Code == ordinary.Result.Code &&
                report.at("profileFormat") == "inspection-profile-v1" &&
                report.at("operation") == "stat" && report.at("exitCode") == 0 &&
                report.at("wallNanoseconds").get<std::uint64_t>() > 0 &&
                report.at("stages").at("blake3").at("calls") == 1 &&
                report.at("stages").at("blake3").at("inputBytes") == bomSource.size() &&
                report.at("stages").at("output_serialization_and_write").at("calls") == 1 &&
                report.at("inspectionReadBytesCharged") == stat.at("inspection").at("bytesRead"),
                "profile preserves ordinary stdout and records actual hashing work");
            auto parallelProfileArgs = batchStatArgs;
            parallelProfileArgs.insert(parallelProfileArgs.end(), {"--jobs", "2"});
            const auto ordinaryBatch = Run(parallelProfileArgs);
            parallelProfileArgs.push_back("--profile");
            const auto profiledBatch = Run(parallelProfileArgs);
            const auto batchReport = nlohmann::json::parse(profiledBatch.Error);
            Tests::Require(profiledBatch.Output == ordinaryBatch.Output &&
                batchReport.at("stages").at("blake3").at("calls") == 2 &&
                batchReport.at("stages").at("stat_pipeline").at("calls") == 2 &&
                batchReport.at("stages").at("batch_coordination").at("calls") == 1 &&
                batchReport.at("inspectionReadBytesCharged") == batchStat.at("inspection").at("bytesRead"),
                "parallel workers contribute to the same request profile");
            auto deniedProfileArgs = InspectionCommand("stat", workspace.Path());
            deniedProfileArgs.insert(deniedProfileArgs.end(), {"--path", "../outside", "--profile"});
            const auto deniedProfile = Run(deniedProfileArgs);
            Tests::Require(deniedProfile.Result.Code != CLI::CliExitCode::Success &&
                nlohmann::json::parse(deniedProfile.Error).at("exitCode") ==
                    static_cast<int>(deniedProfile.Result.Code),
                "profile never converts a refused inspection into success");
            profiledArgs.push_back("--profile");
            Tests::Require(Run(profiledArgs).Result.Code == CLI::CliExitCode::InvalidArguments &&
                Run({"apply", "--profile", "--json"}).Result.Code == CLI::CliExitCode::InvalidArguments,
                "duplicate profile flag and mutation profiling refused");
            Tests::Require(Run(statArgs).Error.empty(), "profile state must not leak to next request");
        }
        // REF-02: deterministic advisory policy, never an executable
        // command or an assertion that caller-provided estimates are true.
        {
            const auto advise = [&](std::vector<std::string> options) {
                auto args = InspectionCommand("advise", workspace.Path());
                args.insert(args.end(), options.begin(), options.end());
                return Run(args);
            };
            const auto advice = [&](std::vector<std::string> options) {
                const auto run = advise(std::move(options));
                const auto j = ParseJsonOutput(run);
                Tests::Require(run.Result.Succeeded() &&
                    j.at("adviceFormat") == "inspection-advice-v1" &&
                    j.at("advisoryOnly") == true &&
                    j.at("executesOperations") == false &&
                    j.at("workspaceChanged") == false &&
                    j.at("approvalRequired") == false &&
                    j.at("requiresFreshVerification") == true &&
                    j.at("performancePrediction").is_null() &&
                    j.at("input").at("baselineVerified") == false,
                    "advisor reports only unverified input and advisory recommendations");
                return j;
            };
            const std::vector<std::string> workload{"--goal", "hash", "--estimated-files", "12",
                "--estimated-bytes", "500000", "--estimated-requests", "24"};
            const auto batchAdvice = advice(workload);
            Tests::Require(batchAdvice.at("recommendation").at("operation") == "batch-stat" &&
                batchAdvice.at("recommendation").at("options").at("jobs") == 1 &&
                batchAdvice.at("recommendation").at("maxPathsPerBatch") == 16 &&
                batchAdvice.at("recommendation").at("transport") == "consider_local_session" &&
                batchAdvice.at("alternatives")[0].at("jobs") == 4 &&
                batchAdvice.at("historicalEvidence")[0].at("percent") == 87.01 &&
                advise(workload).Output == advise(workload).Output,
                "advisor defaults to sequential batch and exposes conditional parallel/session options");
            const auto smallAdvice = advice({"--goal", "hash", "--estimated-files", "1"});
            Tests::Require(smallAdvice.at("recommendation").at("operation") == "stat" &&
                smallAdvice.at("recommendation").at("transport") == "one_shot" &&
                smallAdvice.at("input").at("estimatedBytes").is_null(),
                "unknown estimates are not fabricated");
            const auto unknownChanges = advice({"--goal", "changes"});
            const auto knownChanges = advice({"--goal", "changes", "--baseline-state", "comparable"});
            Tests::Require(unknownChanges.at("recommendation").at("operation") == "index" &&
                knownChanges.at("recommendation").at("operation") == "delta" &&
                knownChanges.at("recommendation").at("requiresBaseline") == true,
                "change advice depends on declared baseline availability");
            const auto indexAdvice = advice({"--goal", "index", "--baseline-state", "comparable"});
            Tests::Require(indexAdvice.at("recommendation").at("operation") == "index" &&
                !indexAdvice.at("recommendation").at("options").contains("useRetainedBaseline") &&
                indexAdvice.at("alternatives")[0].at("useRetainedBaseline") == true &&
                indexAdvice.at("historicalEvidence")[0].at("percent") == -9.29,
                "cache reuse is conditional and negative evidence is retained");
            for (const auto& [goal, operation] : std::vector<std::pair<std::string, std::string>>{
                {"structure", "tree"}, {"read", "read"}, {"text", "search"},
                {"symbol", "symbols"}, {"overview", "overview"}, {"prepare", "edit-prepare"},
                {"build-tests", "build-plan"}})
            {
                const auto j = advice({"--goal", goal});
                Tests::Require(j.at("recommendation").at("operation") == operation,
                    "advisor goal maps to supported read-only operation");
            }
            for (const auto& options : std::vector<std::vector<std::string>>{
                {}, {"--goal", "apply"}, {"--goal", "hash", "--estimated-files", "5001"},
                {"--goal", "hash", "--estimated-files", "0"},
                {"--goal", "hash", "--baseline-state", "verified"},
                {"--goal", "hash", "--goal", "read"}, {"--goal", "hash", "--path", "../outside"}})
                Tests::Require(advise(options).Result.Code == CLI::CliExitCode::InvalidArguments,
                    "advisor refuses invalid and unsupported inputs");
            const auto unsupported = Run({"apply", "--goal", "hash", "--json"});
            Tests::Require(unsupported.Result.Code == CLI::CliExitCode::InvalidArguments,
                "advice flags cannot be used to authorize mutations");
            auto limited = workload;
            limited.insert(limited.end(), {"--max-output-bytes", "4096"});
            const auto limitRun = advise(limited);
            Tests::Require(limitRun.Output.size() <= 4096 &&
                ParseJsonOutput(limitRun).at("workspaceChanged") == false,
                "advisor obeys ordinary output budget");
        }
#ifdef _WIN32
        // REF-03: heterogeneous inspection requests use the same native
        // validation and fixed disjoint read reservations.
        {
            using J = nlohmann::json;
            auto args = InspectionCommand("mixed-inspect", std::filesystem::canonical(workspace.Path()));
            const auto wire = [](const J& items) {
                return J{{"schemaVersion", 1}, {"items", items}}.dump();
            };
            const J requests = J::array({
                J::array({"stat", "--path", "src/Alpha.cpp", "--hash"}),
                J::array({"read", "--path", "src/Alpha.cpp", "--start-line", "2", "--end-line", "2", "--hash"}),
                J::array({"tree", "--path", "src", "--compact"}),
                J::array({"edit-prepare", "--path", "src/Alpha.cpp"})});
            const auto mixed = Run(args, wire(requests));
            const auto report = ParseJsonOutput(mixed);
            Tests::Require(mixed.Result.Succeeded() &&
                report.at("mixedFormat") == "mixed-inspection-v1" &&
                report.at("workspaceChanged") == false &&
                report.at("approvalRequired") == false &&
                report.at("inspection").at("complete") == true &&
                report.at("inspection").at("completeItems") == 4 &&
                report.at("inspection").at("dispatched") == 4 &&
                report.at("inspection").at("readBudgetReserved") == 16 * 1024 * 1024 &&
                report.at("items")[0].at("result").at("file") == stat.at("file") &&
                report.at("items")[1].at("result").at("range") == verifiedRead.at("range") &&
                report.at("items")[2].at("result").at("entryFormat") == "compact-v1" &&
                report.at("items")[3].at("result").at("headers")[0].at("originalBlake3") == expectedRawHash,
                "mixed inspections preserve exact source and metadata evidence");
            Tests::Require(Run(args, wire(requests)).Output == mixed.Output,
                "mixed result order is deterministic");
            // Compact encoding is lossless even for nested native
            // metadata, exact source strings and diagnostics.
            auto mixedCompactArgs = args;
            mixedCompactArgs.push_back("--compact");
            const auto mixedCompactRun = Run(mixedCompactArgs, wire(requests));
            const auto mixedCompact = nlohmann::ordered_json::parse(mixedCompactRun.Output);
            const auto expanded = CLI::ExpandMixedInspectionResponse(mixedCompact);
            Tests::Require(mixedCompactRun.Result.Succeeded() &&
                mixedCompact.at("mixedFormat") == "mixed-inspection-compact-v1" &&
                mixedCompactRun.Output.size() < mixed.Output.size() &&
                expanded && *expanded == nlohmann::ordered_json::parse(mixed.Output) &&
                mixedCompactRun.Output == Run(mixedCompactArgs, wire(requests)).Output,
                "Compact mixed results round-trip exactly and deterministically");
            Tests::Require(!mixedCompact.at("pathTable").empty() &&
                !mixedCompact.at("metadataSchemas").empty() &&
                mixedCompact.at("items")[0].is_array() &&
                mixedCompact.at("inspection") == nlohmann::ordered_json::parse(mixed.Output).at("inspection"),
                "Compact mixed response shares paths and metadata while retaining aggregate limits");
            auto broken = mixedCompact;
            broken["items"][0][5]["file"] = nlohmann::ordered_json::array({999999u});
            Tests::Require(!CLI::ExpandMixedInspectionResponse(broken),
                "invalid metadata schema reference refused");
            broken = mixedCompact;
            broken["items"][0][5]["untrusted"] = {{"path", 999999u}};
            Tests::Require(!CLI::ExpandMixedInspectionResponse(broken),
                "invalid path reference refused");
            broken = mixedCompact;
            broken["metadataSchemas"][0].push_back(broken["metadataSchemas"][0][0]);
            Tests::Require(!CLI::ExpandMixedInspectionResponse(broken),
                "duplicate schema columns refused");
            broken = mixedCompact;
            broken["items"][0][0] = 1u;
            Tests::Require(!CLI::ExpandMixedInspectionResponse(broken),
                "out of order mixed tuple refused");
            // REF-12: ordinary fallback is also an untrusted parsed
            // response, and bounds apply before recursive serialization.
            auto malformedOrdinary = nlohmann::ordered_json::parse(mixed.Output);
            malformedOrdinary["items"][0]["index"] = 1u;
            Tests::Require(!CLI::ExpandMixedInspectionResponse(malformedOrdinary),
                "ordinary mixed row order validated as well as compact order");
            auto deepOrdinary = nlohmann::ordered_json::parse(mixed.Output);
            nlohmann::ordered_json deep = nullptr;
            for (int depth = 0; depth < 40; ++depth)
                deep = nlohmann::ordered_json::array({std::move(deep)});
            deepOrdinary["items"][0]["result"]["deep"] = std::move(deep);
            Tests::Require(!CLI::ExpandMixedInspectionResponse(deepOrdinary),
                "whole parsed response depth rejected before serialization");
            auto oversizedOrdinary = nlohmann::ordered_json::parse(mixed.Output);
            oversizedOrdinary["items"][0]["result"]["oversized"] = std::string(8u * 1024u * 1024u, 'x');
            Tests::Require(!CLI::ExpandMixedInspectionResponse(oversizedOrdinary),
                "whole parsed response byte bound enforced before serialization");
            const auto singleWire = wire(J::array({J::array({"stat", "--path", "src/Alpha.cpp"})}));
            const auto singlePlain = Run(args, singleWire);
            const auto singleCompact = Run(mixedCompactArgs, singleWire);
            const auto singleExpanded = CLI::ExpandMixedInspectionResponse(
                nlohmann::ordered_json::parse(singleCompact.Output));
            Tests::Require(singleExpanded && *singleExpanded ==
                nlohmann::ordered_json::parse(singlePlain.Output) &&
                singleCompact.Output.size() <= singlePlain.Output.size(),
                "small request falls back to ordinary format when encoding would grow");
            const J unsafe = J::array({
                J::array({"apply", "--command-file", "-"}),
                J::array({"stat", "--workspace", "outside"}),
                J::array({"stat", "--path", "--workspace"}),
                J::array({"mixed-inspect"}),
                J::array({"index", "--index-baseline", "baseline.json"}),
                J::array({"stat", "--path", "../outside"}),
                J::array({"read", "--path", "src/Alpha.cpp"}),
                J::array({"stat", "--path", "src/Alpha.cpp", "--hash"})});
            const auto refused = ParseJsonOutput(Run(args, wire(unsafe)));
            Tests::Require(refused.at("exitCode") == 8 &&
                refused.at("inspection").at("requested") == 8 &&
                refused.at("inspection").at("dispatched") == 2 &&
                refused.at("inspection").at("failedItems") == 7 &&
                refused.at("items")[0].at("diagnostics")[0].at("code") == "MIXED_OPERATION_DENIED" &&
                refused.at("items")[5].at("diagnostics")[0].at("code") == "PATH_TRAVERSAL" &&
                refused.at("items")[6].at("diagnostics")[0].at("code") == "MIXED_INVALID_ITEM" &&
                refused.at("items")[7].at("result").at("file").at("blake3") == expectedRawHash,
                "mixed batch rejects unsafe items independently and retains later safe observations");
            const auto refusedCompactRun = Run(mixedCompactArgs, wire(unsafe));
            const auto refusedExpanded = CLI::ExpandMixedInspectionResponse(
                nlohmann::ordered_json::parse(refusedCompactRun.Output));
            Tests::Require(refusedCompactRun.Result.Code == CLI::CliExitCode::PartialExecution &&
                refusedExpanded && *refusedExpanded ==
                    nlohmann::ordered_json::parse(Run(args, wire(unsafe)).Output),
                "compact response preserves all rejected item diagnostics and exit codes");
            auto tight = args;
            tight.insert(tight.end(), {"--max-total-bytes", "16"});
            const auto bounded = ParseJsonOutput(Run(tight, wire(requests)));
            Tests::Require(bounded.at("exitCode") == 8 &&
                bounded.at("inspection").at("readBudgetReserved").get<std::size_t>() <= 16 &&
                bounded.at("inspection").at("reportedChildReadBytes").get<std::size_t>() <= 16,
                "mixed aggregate read reservation stays within budget");
            auto tiny = args;
            tiny.insert(tiny.end(), {"--max-output-bytes", "4096"});
            const auto cappedRun = Run(tiny, wire(requests));
            const auto capped = ParseJsonOutput(cappedRun);
            Tests::Require(cappedRun.Output.size() <= 4096 && capped.at("exitCode") == 8 &&
                capped.at("inspection").at("omitted") == 4 &&
                capped.at("inspection").at("dispatched") == 0,
                "mixed output cap discloses all omitted items without dispatch");
            tiny.push_back("--compact");
            const auto cappedCompact = Run(tiny, wire(requests));
            const auto cappedExpanded = CLI::ExpandMixedInspectionResponse(
                nlohmann::ordered_json::parse(cappedCompact.Output));
            Tests::Require(cappedCompact.Output.size() <= 4096 && cappedExpanded &&
                *cappedExpanded == nlohmann::ordered_json::parse(cappedRun.Output),
                "compact output cannot hide omissions or change the dispatch budget");
            for (const auto& malformed : std::vector<std::string>{
                "", "{\"schemaVersion\":1,\"schemaVersion\":1,\"items\":[[\"tree\"]]}",
                "{\"schemaVersion\":2,\"items\":[[\"tree\"]]}",
                "{\"schemaVersion\":1,\"items\":[[\"tree\"],42]}",
                "{\"schemaVersion\":1,\"items\":[]}", std::string(65537, 'x')})
            {
                const auto invalid = ParseJsonOutput(Run(args, malformed));
                Tests::Require(invalid.at("exitCode") == 2 && !invalid.contains("items"),
                    "malformed mixed request refused before any dispatch");
            }
        }
#endif
        auto missingArgs = InspectionCommand("read", workspace.Path());
        missingArgs.insert(missingArgs.end(), {"--path", "missing-source.cpp",
            "--start-line", "1", "--end-line", "1"});
        const auto missing = ParseJsonOutput(Run(missingArgs));
        Tests::Require(missing.at("exitCode") == 7 &&
            missing.at("inspection").at("complete") == false &&
            FindDiagnostic(missing, "PATH_NOT_FOUND").at("severity") == "error",
            "a failed inspection must never report a complete observation");

        WriteAll(workspace.Path() / "truncated-utf8.txt", "a\n" + Utf8Bytes(u8"😀") + "\n");
        auto truncatedArgs = InspectionCommand("read", workspace.Path());
        truncatedArgs.insert(truncatedArgs.end(), {"--path", "truncated-utf8.txt",
            "--start-line", "1", "--end-line", "2", "--max-return-bytes", "4"});
        const auto truncated = ParseJsonOutput(Run(truncatedArgs));
        Tests::Require(truncated.at("range").at("content") == "a\n" &&
            truncated.at("range").at("actualStartLine") == 1 &&
            truncated.at("range").at("actualEndLine") == 1 &&
            truncated.at("range").at("endByteExclusive") == 2 &&
            truncated.at("range").at("hasMoreAfter") == true &&
            truncated.at("range").at("truncated") == true,
            "truncated range line bounds must describe the returned UTF-8 bytes");

#ifdef _WIN32
        const auto hiddenPath = workspace.Path() / "hidden-fixture.txt";
        WriteAll(hiddenPath, "hidden");
        Tests::Require(SetFileAttributesW(hiddenPath.c_str(), FILE_ATTRIBUTE_HIDDEN) != 0,
            "the Windows hidden attribute fixture must be configured");
        auto hiddenArgs = InspectionCommand("stat", workspace.Path());
        hiddenArgs.insert(hiddenArgs.end(), {"--path", "hidden-fixture.txt"});
        const auto hidden = ParseJsonOutput(Run(hiddenArgs));
        Tests::Require(hidden.at("file").at("hidden") == true &&
            hidden.at("file").at("modifiedTimeUtc").is_string(),
            "Windows stat must report hidden and timestamp metadata");
        Tests::Require(SetFileAttributesW(hiddenPath.c_str(), FILE_ATTRIBUTE_NORMAL) != 0,
            "restore the fixture attributes for cleanup");
#endif

        auto searchArgs = InspectionCommand("search", workspace.Path());
        searchArgs.insert(searchArgs.end(), {"--path", "src", "--query",
            "int meaning = 12;", "--include", "*.cpp", "--exclude",
            "src/generated/**", "--context-lines", "1"});
        const auto search = ParseJsonOutput(Run(searchArgs));
        Tests::Require(search.at("matches").size() == 1 &&
            search.at("matches")[0].at("path") == "src/Alpha.cpp" &&
            search.at("matches")[0].at("lineNumber") == 2 &&
            search.at("matches")[0].at("columnByte") == 1 &&
            search.at("matches")[0].at("byteOffset") == 10 &&
            search.at("matches")[0].at("context").at("content") ==
                "first\r\nint meaning = 12;\nlast",
            "literal search should honor include/exclude filters and preserve surrounding bytes");

        auto unicodeSearchArgs = InspectionCommand("search", workspace.Path());
        unicodeSearchArgs.insert(unicodeSearchArgs.end(), {"--path", "src",
            "--query", "café", "--include", "*.cpp"});
        const auto unicodeSearch = ParseJsonOutput(Run(unicodeSearchArgs));
        Tests::Require(unicodeSearch.at("matches").size() == 1 &&
            unicodeSearch.at("matches")[0].at("path") == unicodeRelativePath &&
            unicodeSearch.at("matches")[0].at("matchedText") == Utf8Bytes(u8"café"),
            "search should preserve valid UTF-8 file names and source fragments");

        auto lastLineArgs = InspectionCommand("read", workspace.Path());
        lastLineArgs.insert(lastLineArgs.end(), {"--path", "src/Alpha.cpp",
            "--start-line", "3", "--end-line", "3"});
        const auto lastLine = ParseJsonOutput(Run(lastLineArgs));
        Tests::Require(lastLine.at("range").at("content") == "last" &&
            lastLine.at("range").at("hasMoreAfter") == false &&
            lastLine.at("range").at("endByteExclusive") == bomSource.size(),
            "read should preserve a final line with no newline and its byte boundary");

        WriteAll(workspace.Path() / "empty.txt", "");
        auto missingLineArgs = InspectionCommand("read", workspace.Path());
        missingLineArgs.insert(missingLineArgs.end(), {"--path", "empty.txt",
            "--start-line", "2", "--end-line", "2"});
        const auto missingLine = ParseJsonOutput(Run(missingLineArgs));
        Tests::Require(missingLine.at("exitCode") == 7 &&
            FindDiagnostic(missingLine, "LINE_RANGE_OUT_OF_RANGE").at("severity") == "error",
            "read should report a requested start line beyond EOF");

        auto caseSearchArgs = InspectionCommand("search", workspace.Path());
        caseSearchArgs.insert(caseSearchArgs.end(), {"--path", "src",
            "--query", "INT MEANING = 12;", "--include", "*.cpp",
            "--exclude", "src/generated/**", "--ignore-case"});
        const auto caseSearch = ParseJsonOutput(Run(caseSearchArgs));
        Tests::Require(caseSearch.at("matches").size() == 1 &&
            caseSearch.at("matches")[0].at("matchedText") == "int meaning = 12;",
            "ignore-case search should use documented ASCII-only folding and preserve matched source");

        auto limitedArgs = InspectionCommand("search", workspace.Path());
        limitedArgs.insert(limitedArgs.end(), {"--path", "src/Alpha.cpp",
            "--query", "first", "--max-file-bytes", "4"});
        const auto limited = ParseJsonOutput(Run(limitedArgs));
        Tests::Require(limited.at("inspection").at("truncated") == true &&
            limited.at("inspection").at("truncationReasons")[0] == "max_file_bytes",
            "search should report incomplete results when the per-file byte bound is reached");

        auto unreachedRangeArgs = InspectionCommand("read", workspace.Path());
        unreachedRangeArgs.insert(unreachedRangeArgs.end(), {"--path", "src/Alpha.cpp",
            "--start-line", "2", "--end-line", "2", "--max-file-bytes", "4"});
        const auto unreachedRange = ParseJsonOutput(Run(unreachedRangeArgs));
        Tests::Require(unreachedRange.at("exitCode") == 0 &&
            unreachedRange.at("range").at("truncated") == true &&
            unreachedRange.at("range").at("actualStartLine").is_null() &&
            FindDiagnostic(unreachedRange, "READ_RANGE_NOT_REACHED").at("severity") == "warning",
            "a read bound before the requested line should report incomplete data, not a false EOF error");

        WriteAll(workspace.Path() / "src" / "multiple.cpp",
            "needle first\nneedle second\n");
        auto resultLimitedArgs = InspectionCommand("search", workspace.Path());
        resultLimitedArgs.insert(resultLimitedArgs.end(), {"--path", "src/multiple.cpp",
            "--query", "needle", "--max-results", "1"});
        const auto resultLimited = ParseJsonOutput(Run(resultLimitedArgs));
        Tests::Require(resultLimited.at("matches").size() == 1 &&
            resultLimited.at("inspection").at("complete") == false &&
            resultLimited.at("inspection").at("truncationReasons")[0] == "max_results",
            "search should preserve bounded matches and disclose omitted later matches");

        // Repeated observations of the same file share a metadata record.
        // A prefix retained by the output cap must never reference an omitted record.
        WriteAll(workspace.Path() / "compact-search" / "long-source-name-alpha.cpp",
            std::string("needle first\r\nneedle second\r\nneedle third\r\n"));
        WriteAll(workspace.Path() / "compact-search" / "long-source-name-beta.cpp",
            std::string("needle fourth\nneedle fifth\nneedle sixth\n"));
        auto fullSearchArgs = InspectionCommand("search", workspace.Path());
        fullSearchArgs.insert(fullSearchArgs.end(), {"--path", "compact-search",
            "--query", "needle", "--context-lines", "1"});
        const auto fullSearchRun = Run(fullSearchArgs);
        const auto fullSearch = ParseJsonOutput(fullSearchRun);
        auto compactSearchArgs = fullSearchArgs;
        compactSearchArgs.push_back("--compact");
        const auto compactSearchRun = Run(compactSearchArgs);
        const auto compactSearch = ParseJsonOutput(compactSearchRun);
        Tests::Require(compactSearch.at("matchFormat") == "compact-v1" &&
            compactSearch.at("searchFiles").size() == 2 &&
            compactSearch.at("matches").size() == 6 &&
            compactSearch.at("inspection") == fullSearch.at("inspection") &&
            compactSearchRun.Output.size() < fullSearchRun.Output.size(),
            "compact search shares file observations without changing metrics");
        const auto expandMatch = [](const auto& document, std::size_t index) {
            auto match = document.at("matches")[index];
            const auto fileIndex = match.at("fileIndex").template get<std::size_t>();
            match.erase("fileIndex");
            for (const auto& field : document.at("searchFiles").at(fileIndex).items())
                match[field.key()] = field.value();
            return match;
        };
        for (std::size_t i = 0; i < fullSearch.at("matches").size(); ++i)
            Tests::Require(expandMatch(compactSearch, i) == fullSearch.at("matches")[i],
                "compact search round-trips exact context, positions and file metadata");
        Tests::Require(Run(compactSearchArgs).Output == compactSearchRun.Output,
            "compact search output is deterministic");
        auto compactSearchLimitedArgs = compactSearchArgs;
        compactSearchLimitedArgs.insert(compactSearchLimitedArgs.end(), {"--max-results", "1"});
        const auto compactSearchLimited = ParseJsonOutput(Run(compactSearchLimitedArgs));
        Tests::Require(compactSearchLimited.at("matches").size() == 1 &&
            compactSearchLimited.at("searchFiles").size() == 1 &&
            compactSearchLimited.at("inspection").at("complete") == false,
            "compact search preserves result-limit evidence");
        auto compactNoMatchArgs = InspectionCommand("search", workspace.Path());
        compactNoMatchArgs.insert(compactNoMatchArgs.end(), {"--path", "compact-search",
            "--query", "not-present", "--compact"});
        const auto compactNoMatch = ParseJsonOutput(Run(compactNoMatchArgs));
        Tests::Require(compactNoMatch.at("matches").empty() &&
            compactNoMatch.at("searchFiles").empty() &&
            compactNoMatch.at("inspection").at("complete") == true,
            "compact search represents a complete empty result");
        auto compactUnsafeSearch = InspectionCommand("search", workspace.Path());
        compactUnsafeSearch.insert(compactUnsafeSearch.end(), {"--path", "../outside",
            "--query", "needle", "--compact"});
        const auto unsafeCompactSearch = ParseJsonOutput(Run(compactUnsafeSearch));
        Tests::Require(unsafeCompactSearch.at("exitCode") != 0 &&
            unsafeCompactSearch.at("inspection").at("complete") == false &&
            FindDiagnostic(unsafeCompactSearch, "PATH_TRAVERSAL").at("severity") == "error",
            "compact search preserves refusal diagnostics");
        std::string manyMatches;
        for (int i = 0; i < 20; ++i)
            manyMatches += "needle " + std::string(100, 'x') + "\n";
        WriteAll(workspace.Path() / "compact-search" / "long-source-name-alpha.cpp", manyMatches);
        WriteAll(workspace.Path() / "compact-search" / "long-source-name-beta.cpp", manyMatches);
        auto compactOutputLimitedArgs = compactSearchArgs;
        compactOutputLimitedArgs.insert(compactOutputLimitedArgs.end(),
            {"--max-output-bytes", "4096"});
        const auto compactOutputRun = Run(compactOutputLimitedArgs);
        const auto compactOutput = ParseJsonOutput(compactOutputRun);
        Tests::Require(compactOutputRun.Output.size() <= 4096 &&
            compactOutput.at("inspection").at("complete") == false &&
            compactOutput.at("inspection").at("matchesReturned") ==
                compactOutput.at("matches").size(),
            "compact search obeys output cap and recounts retained matches");
        std::set<std::size_t> usedFileIndexes;
        for (const auto& match : compactOutput.at("matches"))
        {
            const auto index = match.at("fileIndex").get<std::size_t>();
            Tests::Require(index < compactOutput.at("searchFiles").size(),
                "compact output has no dangling file references");
            usedFileIndexes.insert(index);
        }
        Tests::Require(usedFileIndexes.size() == compactOutput.at("searchFiles").size(),
            "output truncation prunes all unused file records");

        // Bounded C++ lexical symbol navigation is explicitly not semantic
        // resolution. Test exact byte locations, lexical masking and limits.
        const std::string symbolSource = std::string("\xef\xbb\xbf", 3) +
            "namespace Forge {\r\n"
            "class Engine final {\r\n"
            "    int Start(int value);\r\n"
            "};\r\n"
            "enum class State { Ready };\r\n"
            "using Count = unsigned;\r\n"
            "/*\r\n"
            "struct CommentGhost {};\r\n"
            "*/\r\n"
            "const char* raw = R\"tag(\r\n"
            "class RawGhost {};\r\n"
            ")tag\";\r\n"
            "// int CommentCall();\r\n"
            "#define MACRO int MacroGhost();\r\n"
            "int Engine::Start(int value)\r\n"
            "{\r\n"
            "    return value;\r\n"
            "}\r\n"
            "template <typename T> struct Box {};\r\n"
            "}\r\n";
        WriteAll(workspace.Path() / "symbol-fixture" / "sample.cpp", symbolSource);
        WriteAll(workspace.Path() / "symbol-fixture" / "ignored.txt", "class NotCpp {};\n");
        auto symbolArgs = InspectionCommand("symbols", workspace.Path());
        symbolArgs.insert(symbolArgs.end(), {"--path", "symbol-fixture"});
        const auto symbolRun = Run(symbolArgs);
        const auto symbols = ParseJsonOutput(symbolRun);
        Tests::Require(symbolRun.Result.Succeeded() &&
            symbols.at("symbolFormat") == "cpp-lexical-candidates-v1" &&
            symbols.at("semanticResolution") == false &&
            symbols.at("inspection").at("complete") == true &&
            symbols.at("symbols").size() == 7 &&
            symbols.at("inspection").at("symbolsReturned") == 7 &&
            symbols.at("inspection").at("filesRead") == 1,
            "symbol discovery returns bounded lexical candidates only");
        const std::vector<std::string> expectedNames{
            "Forge", "Engine", "Start", "State", "Count", "Start", "Box"};
        for (std::size_t i = 0; i < expectedNames.size(); ++i)
        {
            const auto& symbol = symbols.at("symbols")[i];
            const auto offset = symbol.at("byteOffset").get<std::size_t>();
            Tests::Require(symbol.at("name") == expectedNames[i] &&
                symbol.at("path") == "symbol-fixture/sample.cpp" &&
                symbolSource.substr(offset, expectedNames[i].size()) == expectedNames[i],
                "symbol positions must address original raw source bytes");
        }
        Tests::Require(symbols.at("symbols")[2].at("lineNumber") == 3 &&
            symbols.at("symbols")[2].at("columnByte") == 9 &&
            symbols.at("symbols")[2].at("kind") == "function" &&
            symbols.at("symbols")[3].at("kind") == "enum" &&
            symbols.at("symbols")[4].at("kind") == "alias",
            "symbol kind and CRLF line/column metadata");
        auto namedSymbolArgs = symbolArgs;
        namedSymbolArgs.insert(namedSymbolArgs.end(), {"--query", "Start"});
        const auto namedSymbols = ParseJsonOutput(Run(namedSymbolArgs));
        Tests::Require(namedSymbols.at("symbols").size() == 2 &&
            namedSymbols.at("symbols")[0].at("name") == "Start" &&
            namedSymbols.at("symbols")[1].at("name") == "Start",
            "exact name lookup preserves multiple candidates");
        // REF-11 exact-name prefilter must preserve every candidate's
        // original metadata and still mask all unrelated physical lines.
        for (const auto& name : std::vector<std::string>{"Forge", "Engine", "Start", "State",
            "Count", "Box", "RawGhost", "CommentGhost", "MacroGhost", "Absent"})
        {
            auto exact = symbolArgs;
            exact.insert(exact.end(), {"--query", name});
            nlohmann::json expected = nlohmann::json::array();
            for (const auto& symbol : symbols.at("symbols"))
                if (symbol.at("name") == name) expected.push_back(symbol);
            const auto filtered = ParseJsonOutput(Run(exact));
            Tests::Require(filtered.at("symbols") == expected &&
                filtered.at("inspection").at("complete") == true,
                "exact-name prefilter matches full discovery including masked lexical state");
        }
        const auto longLineFile = workspace.Path() / "symbol-fixture" / "long-line.cpp";
        WriteAll(longLineFile, "int UniqueTarget() { return 1; }\n// " +
            std::string(16400, 'x') + "\n");
        auto longLineArgs = InspectionCommand("symbols", workspace.Path());
        longLineArgs.insert(longLineArgs.end(), {"--path", "symbol-fixture/long-line.cpp",
            "--query", "UniqueTarget"});
        const auto longLineResult = ParseJsonOutput(Run(longLineArgs));
        Tests::Require(longLineResult.at("symbols").size() == 1 &&
            longLineResult.at("inspection").at("complete") == false,
            "unrelated overlong lines still mark exact-name scans incomplete");
#ifdef _WIN32
        auto longExtractArgs = InspectionCommand("extract", workspace.Path());
        longExtractArgs.insert(longExtractArgs.end(), {"--path", "symbol-fixture/long-line.cpp",
            "--query", "UniqueTarget"});
        const auto longExtract = ParseJsonOutput(Run(longExtractArgs));
        Tests::Require(longExtract.at("reason") == "candidate_scan_incomplete" &&
            !longExtract.contains("definition"),
            "single-pass extraction never bypasses incomplete discovery");
#endif
        std::filesystem::remove(longLineFile);
        Tests::Require(Run(symbolArgs).Output == symbolRun.Output,
            "lexical symbol discovery deterministic");
        auto limitedSymbolsArgs = symbolArgs;
        limitedSymbolsArgs.insert(limitedSymbolsArgs.end(), {"--max-results", "2"});
        const auto limitedSymbols = ParseJsonOutput(Run(limitedSymbolsArgs));
        Tests::Require(limitedSymbols.at("symbols").size() == 2 &&
            limitedSymbols.at("inspection").at("complete") == false,
            "symbol result limit is explicit");
        auto prefixSymbolsArgs = symbolArgs;
        prefixSymbolsArgs.insert(prefixSymbolsArgs.end(), {"--max-file-bytes", "16"});
        const auto prefixSymbols = ParseJsonOutput(Run(prefixSymbolsArgs));
        Tests::Require(prefixSymbols.at("symbols").empty() &&
            prefixSymbols.at("inspection").at("complete") == false,
            "incomplete file observation is not indexed");
        auto deniedSymbolsArgs = InspectionCommand("symbols", workspace.Path());
        deniedSymbolsArgs.insert(deniedSymbolsArgs.end(), {"--path", "../outside"});
        const auto deniedSymbols = ParseJsonOutput(Run(deniedSymbolsArgs));
        Tests::Require(deniedSymbols.at("exitCode") != 0 &&
            deniedSymbols.at("inspection").at("complete") == false &&
            FindDiagnostic(deniedSymbols, "PATH_TRAVERSAL").at("severity") == "error",
            "symbol navigation shares safe path refusal");
#ifdef _WIN32
        // Exact raw offsets include BOM/CRLF; nested delimiters in
        // comments and literals must never terminate the definition.
        const std::string definitionText =
            "    int Compute(int value,\r\n"
            "        int other) noexcept\r\n"
            "    {\r\n"
            "        const char* raw = R\"tag( } { [ )tag\";\r\n"
            "        const char* text = \"}\";\r\n"
            "        const char brace = '}'; const auto wide = L'a'; const auto n = 1'000;\r\n"
            "        /* } */ if (value) { return other; }\r\n"
            "        return 0;\r\n"
            "    }";
        const std::string definitionSource = std::string("\xef\xbb\xbf", 3) +
            "namespace Forge {\r\n" + definitionText + "\r\n"
            "    struct Plain final {\r\n"
            "        int value;\r\n"
            "    };\r\n"
            "}\r\n";
        const auto definitionFile = workspace.Path() / "symbol-fixture" / "definition.cpp";
        WriteAll(definitionFile, definitionSource);
        const auto extract = [&](const std::string& path, const std::string& name,
            const std::vector<std::string>& limits = {}) {
            auto args = InspectionCommand("extract", workspace.Path());
            args.insert(args.end(), {"--path", path, "--query", name});
            args.insert(args.end(), limits.begin(), limits.end());
            return Run(args);
        };
        const std::string definitionPath = "symbol-fixture/definition.cpp";
        const auto extractedRun = extract(definitionPath, "Compute");
        const auto extracted = ParseJsonOutput(extractedRun);
        const auto& definition = extracted.at("definition");
        const auto startByte = definitionSource.find(definitionText);
        Tests::Require(extractedRun.Result.Succeeded() &&
            extracted.at("semanticResolution") == false &&
            extracted.at("discoveryOnly") == true &&
            extracted.at("inspection").at("complete") == true &&
            definition.at("kind") == "function" &&
            definition.at("startLine") == 2 && definition.at("endLine") == 10 &&
            definition.at("startByte") == startByte &&
            definition.at("endByteExclusive") == startByte + definitionText.size() &&
            definition.at("text") == definitionText &&
            definition.at("sourceBlake3") == RawFingerprint(definitionSource) &&
            definition.at("rangeBlake3") == RawFingerprint(definitionText) &&
            extractedRun.Output == extract(definitionPath, "Compute").Output,
            "extraction preserves raw bytes, range and whole-source identities");
        const auto extractedType = ParseJsonOutput(extract(definitionPath, "Plain"));
        Tests::Require(extractedType.at("definition").at("text") ==
            "    struct Plain final {\r\n        int value;\r\n    };" &&
            extractedType.at("definition").at("kind") == "struct",
            "simple type extraction includes required semicolon");
        const auto ambiguousDefinition = ParseJsonOutput(extract("symbol-fixture/sample.cpp", "Start"));
        Tests::Require(ambiguousDefinition.at("reason") == "ambiguous_candidates" &&
            !ambiguousDefinition.contains("definition"), "overload or declaration ambiguity refused");
        const auto checkRefusal = [&](const std::string& content, const std::string& reason) {
            WriteAll(definitionFile, content);
            const auto refused = ParseJsonOutput(extract(definitionPath, "Target"));
            Tests::Require(refused.at("exitCode") != 0 &&
                !refused.contains("definition") && refused.at("reason") == reason,
                "extract refuses unsupported range: " + refused.dump());
        };
        checkRefusal("int Target();\n", "unsupported_signature");
        checkRefusal("int Target() {\n#if FLAG\nreturn 1;\n#endif\n}\n",
            "unsupported_body_directive_or_splice");
        checkRefusal("template <typename T>\nint Target() { return 1; }\n",
            "unsupported_preceding_declaration");
        checkRefusal("int Target() { return 1;\n", "incomplete_body");
        checkRefusal("int Target() { return (1; }\n", "unbalanced_body");
        checkRefusal("int Target() { return 1; } int next;\n", "ambiguous_trailing_tokens");
        checkRefusal("int Target() { return 1; }\n/* unterminated\n", "incomplete_lexical_state");
        WriteAll(definitionFile, definitionSource);
        for (const auto& options : std::vector<std::vector<std::string>>{
            {"--max-file-bytes", "16"}, {"--max-total-bytes", "16"},
            {"--max-return-bytes", "16"}})
        {
            const auto limitedExtraction = ParseJsonOutput(extract(definitionPath, "Compute", options));
            Tests::Require(limitedExtraction.at("exitCode") != 0 && !limitedExtraction.contains("definition"),
                "extract limits never emit partial definition text");
        }
        WriteAll(definitionFile, "int Target() {\n// " + std::string(6000, 'x') +
            "\nreturn 1;\n}\n");
        const auto cappedExtract = extract(definitionPath, "Target", {"--max-output-bytes", "4096"});
        Tests::Require(cappedExtract.Output.size() <= 4096 &&
            ParseJsonOutput(cappedExtract).at("reason") == "max_output_bytes" &&
            !ParseJsonOutput(cappedExtract).contains("definition"),
            "serialized cap withholds the entire definition");
        WriteAll(definitionFile, definitionSource);
        Tests::Require(!ParseJsonOutput(extract("../outside.cpp", "Compute")).contains("definition") &&
            !ParseJsonOutput(extract("symbol-fixture/ignored.txt", "NotCpp")).contains("definition"),
            "unsafe paths and non-C++ files refused");
        const auto sessionExtract = Run({"inspection-session", "--workspace",
            PathToUtf8(std::filesystem::canonical(workspace.Path()))},
            "{\"id\":1,\"args\":[\"extract\",\"--path\",\"symbol-fixture/definition.cpp\",\"--query\",\"Compute\"]}\n"
            "{\"id\":2,\"args\":[\"close\"]}\n");
        Tests::Require(sessionExtract.Result.Succeeded() &&
            sessionExtract.Output.find(RawFingerprint(definitionText)) != std::string::npos,
            "session permits read-only definition extraction");
        const auto mixedExtract = ParseJsonOutput(Run(
            InspectionCommand("mixed-inspect", std::filesystem::canonical(workspace.Path())),
            "{\"schemaVersion\":1,\"items\":[[\"extract\",\"--path\",\"symbol-fixture/definition.cpp\",\"--query\",\"Compute\"],[\"stat\",\"--path\",\"symbol-fixture/definition.cpp\",\"--hash\"]]}"));
        Tests::Require(mixedExtract.at("inspection").at("complete") == true &&
            mixedExtract.at("items")[0].at("result").at("definition") == definition &&
            mixedExtract.at("items")[1].at("result").at("file").at("blake3") == definition.at("sourceBlake3"),
            "mixed inspection preserves exact extraction identity");
        std::filesystem::remove(definitionFile);
#endif
        std::string manySymbols;
        for (int i = 0; i < 100; ++i)
            manySymbols += "struct Candidate" + std::to_string(i) + " {};\n";
        WriteAll(workspace.Path() / "symbol-fixture" / "many.hpp", manySymbols);
        auto outputSymbolsArgs = symbolArgs;
        outputSymbolsArgs.insert(outputSymbolsArgs.end(),
            {"--max-results", "200", "--max-output-bytes", "4096"});
        const auto outputSymbolsRun = Run(outputSymbolsArgs);
        const auto outputSymbols = ParseJsonOutput(outputSymbolsRun);
        Tests::Require(outputSymbolsRun.Output.size() <= 4096 &&
            outputSymbols.at("inspection").at("complete") == false &&
            outputSymbols.at("inspection").at("symbolsReturned") ==
                outputSymbols.at("symbols").size(),
            "symbol serialization respects output cap");

        // One overview combines bounded metadata and lexical source
        // observations without presenting build-file names as parsed targets.
        const auto overviewRoot = workspace.Path() / "overview-fixture";
        WriteAll(overviewRoot / "CMakeLists.txt", "not executed\n");
        WriteAll(overviewRoot / "README.md", "orientation text\n");
        WriteAll(overviewRoot / "src" / "One.cpp", "struct One {};\n");
        WriteAll(overviewRoot / "src" / "Two.hpp", "class Two {};\n");
        WriteAll(overviewRoot / "src" / "notes.txt", "other\n");
        WriteAll(overviewRoot / "excluded" / "Hidden.cpp", "struct Hidden {};\n");
        auto overviewArgs = InspectionCommand("overview", workspace.Path());
        overviewArgs.insert(overviewArgs.end(), {"--path", "overview-fixture",
            "--exclude", "overview-fixture/excluded"});
        const auto overviewRun = Run(overviewArgs);
        const auto overview = ParseJsonOutput(overviewRun);
        Tests::Require(overviewRun.Result.Succeeded() &&
            overview.at("overviewFormat") == "workspace-observation-v1" &&
            overview.at("path") == "overview-fixture" &&
            overview.at("semanticResolution") == false &&
            overview.at("inspection").at("complete") == true &&
            overview.at("observedCounts").at("directories") == 1 &&
            overview.at("observedCounts").at("files") == 5 &&
            overview.at("observedCounts").at("cppFiles") == 2 &&
            overview.at("directories").size() == 1 &&
            overview.at("directories")[0] == "overview-fixture/src" &&
            overview.at("buildFiles").size() == 1 &&
            overview.at("buildFiles")[0] == "overview-fixture/CMakeLists.txt" &&
            overview.at("orientationDocuments").size() == 1 &&
            overview.at("orientationDocuments")[0] == "overview-fixture/README.md" &&
            overview.at("symbols").size() == 2 &&
            overview.at("symbols")[0].at("name") == "One" &&
            overview.at("symbols")[1].at("name") == "Two" &&
            overview.at("inspection").at("filesRead") == 2 &&
            overview.at("inspection").at("filesVisited") == 5 &&
            !overview.contains("entries"),
            "overview combines scoped metadata with bounded lexical symbols");
        Tests::Require(Run(overviewArgs).Output == overviewRun.Output,
            "overview of unchanged files is deterministic");
        auto limitedOverviewArgs = overviewArgs;
        limitedOverviewArgs.insert(limitedOverviewArgs.end(), {"--max-files", "1"});
        const auto limitedOverview = ParseJsonOutput(Run(limitedOverviewArgs));
        Tests::Require(limitedOverview.at("inspection").at("complete") == false &&
            limitedOverview.at("inspection").at("sourceAttempts") == 1 &&
            limitedOverview.at("observedCounts").at("cppFiles") == 2 &&
            limitedOverview.at("observedCounts").at("files") == 5 &&
            limitedOverview.at("symbols").size() == 1,
            "source limit does not discard the remaining metadata traversal");
        auto limitOverviewSymbols = overviewArgs;
        limitOverviewSymbols.insert(limitOverviewSymbols.end(), {"--max-results", "1"});
        const auto limitedOverviewSymbols = ParseJsonOutput(Run(limitOverviewSymbols));
        Tests::Require(limitedOverviewSymbols.at("inspection").at("complete") == false &&
            limitedOverviewSymbols.at("symbols").size() == 1 &&
            limitedOverviewSymbols.at("observedCounts").at("files") == 5,
            "overview exposes symbol truncation separately from observed file counts");
        auto deniedOverviewArgs = InspectionCommand("overview", workspace.Path());
        deniedOverviewArgs.insert(deniedOverviewArgs.end(), {"--path", "../outside"});
        const auto deniedOverview = ParseJsonOutput(Run(deniedOverviewArgs));
        Tests::Require(deniedOverview.at("exitCode") != 0 &&
            !deniedOverview.contains("overviewFormat") &&
            FindDiagnostic(deniedOverview, "PATH_TRAVERSAL").at("severity") == "error",
            "overview uses tree containment");
        auto protectedOverviewArgs = InspectionCommand("overview", workspace.Path());
        protectedOverviewArgs.insert(protectedOverviewArgs.end(),
            {"--path", "overview-fixture/excluded", "--exclude", "overview-fixture"});
        const auto protectedOverview = ParseJsonOutput(Run(protectedOverviewArgs));
        Tests::Require(protectedOverview.at("exitCode") != 0 &&
            !protectedOverview.contains("overviewFormat") &&
            FindDiagnostic(protectedOverview, "INSPECTION_PATH_EXCLUDED").at("severity") == "error",
            "overview cannot bypass ancestor exclusions");
#ifdef _WIN32
        // The caller retains the discovery snapshot; the CLI does not write
        // cache files or use their fingerprints as edit preconditions.
        auto indexArgs = InspectionCommand("index", workspace.Path());
        indexArgs.insert(indexArgs.end(), {"--path", "overview-fixture",
            "--exclude", "overview-fixture/excluded", "--max-results", "100"});
        const auto firstIndexRun = Run(indexArgs);
        const auto firstIndex = ParseJsonOutput(firstIndexRun);
        Tests::Require(firstIndexRun.Result.Succeeded() &&
            firstIndex.at("indexFormat") == "cpp-content-index-v1" &&
            firstIndex.at("discoveryOnly") == true &&
            firstIndex.at("semanticResolution") == false &&
            firstIndex.at("inspection").at("complete") == true &&
            firstIndex.at("inspection").at("freshSymbolScans") == 2 &&
            firstIndex.at("inspection").at("reusedSymbolScans") == 0 &&
            firstIndex.at("indexFiles").size() == 2 &&
            firstIndex.at("indexFiles")[0].at("blake3") == RawFingerprint("struct One {};\n"),
            "cold index records fresh content and candidate provenance");
        const auto indexFile = workspace.Path() / "index-baseline.json";
        WriteAll(indexFile, firstIndexRun.Output);
        auto warmIndexArgs = indexArgs;
        warmIndexArgs.insert(warmIndexArgs.end(), {"--index-baseline", "index-baseline.json"});
        const auto warmIndex = ParseJsonOutput(Run(warmIndexArgs));
        Tests::Require(warmIndex.at("indexBaselineStatus") == "accepted_untrusted" &&
            warmIndex.at("inspection").at("freshSymbolScans") == 0 &&
            warmIndex.at("inspection").at("reusedSymbolScans") == 2 &&
            warmIndex.at("inspection").at("bytesRead") == firstIndex.at("inspection").at("bytesRead") &&
            warmIndex.at("indexFiles")[0].at("symbolOrigin") == "caller_cache" &&
            warmIndex.at("indexFiles")[0].at("scannedUnixSeconds") ==
                firstIndex.at("indexFiles")[0].at("scannedUnixSeconds") &&
            warmIndex.at("indexFiles")[0].at("symbols") == firstIndex.at("indexFiles")[0].at("symbols"),
            "warm index reuses candidates after fresh content verification without resetting age");
        // Session-local typed cache does not load caller-provided records.
        // The ordinary index contract and fresh source accounting remain.
        {
            using J = nlohmann::json;
            const std::vector<std::string> sessionIndexArgs{"inspection-session", "--workspace",
                PathToUtf8(std::filesystem::canonical(workspace.Path())), "--protocol", "2"};
            const auto frame = [](std::size_t id, std::vector<std::string> args) {
                return J{{"id", id}, {"args", args}, {"readBytes", 262144}}.dump() + "\n";
            };
            const std::vector<std::string> query{"index", "--path", "overview-fixture",
                "--exclude", "overview-fixture/excluded", "--max-results", "100"};
            auto freshQuery = query;
            freshQuery.push_back("--fresh-index");
            auto partialQuery = query;
            partialQuery.insert(partialQuery.end(), {"--max-files", "1"});
            auto forbidden = query;
            forbidden.insert(forbidden.end(), {"--index-baseline", "index-baseline.json"});
            const auto run = Run(sessionIndexArgs, frame(1, query) + frame(2, query) +
                frame(3, freshQuery) + frame(4, partialQuery) + frame(5, forbidden) +
                frame(6, {"close"}));
            std::istringstream stream(run.Output);
            std::vector<J> replies;
            for (std::string line; std::getline(stream, line);) replies.push_back(J::parse(line));
            Tests::Require(run.Result.Succeeded() && replies.size() == 7 &&
                replies[1].at("result").at("indexBaselineStatus") == "session_local" &&
                replies[1].at("result").at("inspection").at("freshSymbolScans") == 2 &&
                replies[2].at("result").at("inspection").at("sessionReusedSymbolScans") == 2 &&
                replies[2].at("result").at("inspection").at("freshContentVerificationRequired") == true &&
                replies[2].at("result").at("inspection").at("bytesRead") ==
                    replies[1].at("result").at("inspection").at("bytesRead") &&
                replies[2].at("result").at("indexFiles")[0].at("symbols") ==
                    firstIndex.at("indexFiles")[0].at("symbols") &&
                replies[2].at("result").at("indexFiles")[0].at("symbolOrigin") == "session_cache" &&
                replies[2].at("result").at("indexFiles")[0].at("scannedUnixSeconds") ==
                    replies[1].at("result").at("indexFiles")[0].at("scannedUnixSeconds") &&
                replies[2].at("resources").at("indexCacheRecords") == 2 &&
                replies[3].at("result").at("indexBaselineStatus") == "session_bypassed" &&
                replies[3].at("result").at("inspection").at("freshSymbolScans") == 2 &&
                replies[4].at("result").at("inspection").at("complete") == false &&
                replies[5].at("reason") == "operation_or_option_denied",
                "session index reuses only local complete candidates and always verifies current source");
            const auto reopened = Run(sessionIndexArgs, frame(1, query) + frame(2, {"close"}));
            std::istringstream reopenedStream(reopened.Output);
            std::string readyLine, resultLine;
            std::getline(reopenedStream, readyLine);
            std::getline(reopenedStream, resultLine);
            Tests::Require(J::parse(readyLine).at("resources").at("indexCacheRecords") == 0 &&
                J::parse(resultLine).at("result").at("inspection").at("freshSymbolScans") == 2,
                "index cache does not survive reconnect");
            auto conflicting = warmIndexArgs;
            conflicting.push_back("--fresh-index");
            Tests::Require(Run(conflicting).Result.Code == CLI::CliExitCode::InvalidArguments,
                "fresh index cannot consume a caller baseline");
        }
        const auto changedSource = overviewRoot / "src" / "One.cpp";
        const auto oldTime = std::filesystem::last_write_time(changedSource);
        WriteAll(changedSource, "struct New {};\n");
        std::filesystem::last_write_time(changedSource, oldTime);
        const auto changedIndex = ParseJsonOutput(Run(warmIndexArgs));
        Tests::Require(changedIndex.at("inspection").at("freshSymbolScans") == 1 &&
            changedIndex.at("inspection").at("reusedSymbolScans") == 1 &&
            changedIndex.at("indexFiles")[0].at("symbols")[0].at("name") == "New" &&
            changedIndex.at("indexFiles")[0].at("blake3") == RawFingerprint("struct New {};\n"),
            "same-size same-timestamp edit invalidates content-keyed cache");
        WriteAll(changedSource, "struct One {};\n");
        auto forgedIndex = firstIndex;
        forgedIndex["indexFiles"][0]["symbols"][0]["lineNumber"] = 999;
        WriteAll(indexFile, forgedIndex.dump());
        const auto checkedIndex = ParseJsonOutput(Run(warmIndexArgs));
        Tests::Require(checkedIndex.at("inspection").at("freshSymbolScans") == 1 &&
            checkedIndex.at("indexFiles")[0].at("symbols")[0].at("lineNumber") == 1,
            "cached location must match current bytes");
        auto expiredIndex = firstIndex;
        expiredIndex["indexCapturedUnixSeconds"] = 1;
        WriteAll(indexFile, expiredIndex.dump());
        const auto expiredObservation = ParseJsonOutput(Run(warmIndexArgs));
        Tests::Require(expiredObservation.at("indexBaselineStatus") == "rejected" &&
            expiredObservation.at("inspection").at("freshSymbolScans") == 2 &&
            FindDiagnostic(expiredObservation, "INDEX_BASELINE_REJECTED").at("severity") == "warning",
            "expired baseline triggers fresh discovery");
        WriteAll(indexFile, "{\"indexFormat\":\"wrong\"}");
        const auto malformedIndex = ParseJsonOutput(Run(warmIndexArgs));
        Tests::Require(malformedIndex.at("indexBaselineStatus") == "rejected" &&
            malformedIndex.at("inspection").at("freshSymbolScans") == 2,
            "malformed baseline is never reused");
        auto unsafeIndexArgs = indexArgs;
        unsafeIndexArgs.insert(unsafeIndexArgs.end(), {"--index-baseline", "../outside.json"});
        const auto unsafeIndex = ParseJsonOutput(Run(unsafeIndexArgs));
        Tests::Require(unsafeIndex.at("indexBaselineStatus") == "rejected" &&
            unsafeIndex.at("inspection").at("baselineReadBudgetCharged") == 0,
            "baseline traversal is refused before read");
        WriteAll(indexFile, firstIndexRun.Output);
        auto partialIndexArgs = warmIndexArgs;
        partialIndexArgs.insert(partialIndexArgs.end(), {"--max-files", "1"});
        const auto partialIndex = ParseJsonOutput(Run(partialIndexArgs));
        Tests::Require(partialIndex.at("inspection").at("complete") == false &&
            partialIndex.at("inspection").at("cppFilesObserved") == 2 &&
            partialIndex.at("indexFiles").size() == 1,
            "partial index never claims complete coverage");
        // Delta uses an explicitly retained index and fresh content reads,
        // without repeating lexical analysis or emitting unchanged files.
        auto deltaArgs = InspectionCommand("delta", workspace.Path());
        deltaArgs.insert(deltaArgs.end(), {"--path", "overview-fixture",
            "--exclude", "overview-fixture/excluded", "--index-baseline", "index-baseline.json"});
        const auto unchangedDelta = ParseJsonOutput(Run(deltaArgs));
        Tests::Require(unchangedDelta.at("deltaFormat") == "cpp-content-delta-v1" &&
            unchangedDelta.at("baselineTrusted") == false &&
            unchangedDelta.at("baselineBlake3") == RawFingerprint(firstIndexRun.Output) &&
            unchangedDelta.at("baselineComplete") == true &&
            unchangedDelta.at("currentObservationComplete") == true &&
            unchangedDelta.at("inspection").at("complete") == true &&
            unchangedDelta.at("counts").at("unchanged") == 2 &&
            unchangedDelta.at("changes").empty(),
            "unchanged source delta omits unchanged paths and binds exact baseline");
        WriteAll(changedSource, "struct New {};\n");
        const auto removedSource = overviewRoot / "src" / "Two.hpp";
        std::filesystem::remove(removedSource);
        const auto addedSource = overviewRoot / "src" / "Added.cpp";
        WriteAll(addedSource, "struct Added {};\n");
        const auto delta = ParseJsonOutput(Run(deltaArgs));
        Tests::Require(delta.at("inspection").at("complete") == true &&
            delta.at("counts").at("added") == 1 &&
            delta.at("counts").at("modified") == 1 &&
            delta.at("counts").at("removed") == 1 &&
            delta.at("counts").at("unknown") == 0 &&
            delta.at("changes").size() == 3 &&
            delta.at("changes")[0].at("path") == "overview-fixture/src/Added.cpp" &&
            delta.at("changes")[0].at("state") == "added" &&
            delta.at("changes")[1].at("state") == "modified" &&
            delta.at("changes")[1].at("currentBlake3") == RawFingerprint("struct New {};\n") &&
            delta.at("changes")[2].at("state") == "removed",
            "complete comparable observations classify added, modified and removed paths");
        auto partialDeltaArgs = deltaArgs;
        partialDeltaArgs.insert(partialDeltaArgs.end(), {"--max-files", "1"});
        const auto partialDelta = ParseJsonOutput(Run(partialDeltaArgs));
        Tests::Require(partialDelta.at("currentObservationComplete") == false &&
            partialDelta.at("inspection").at("complete") == false &&
            partialDelta.at("counts").at("removed") == 0 &&
            partialDelta.at("counts").at("unknown") == 2,
            "incomplete current observation cannot infer removals");
        WriteAll(indexFile, partialIndex.dump());
        const auto incompleteBaselineDelta = ParseJsonOutput(Run(deltaArgs));
        Tests::Require(incompleteBaselineDelta.at("baselineComplete") == false &&
            incompleteBaselineDelta.at("counts").at("added") == 0 &&
            incompleteBaselineDelta.at("counts").at("removed") == 0 &&
            incompleteBaselineDelta.at("counts").at("modified") == 1 &&
            incompleteBaselineDelta.at("counts").at("unknown") == 1,
            "incomplete baseline permits paired comparisons but not absence inference");
        WriteAll(indexFile, firstIndexRun.Output);
        std::filesystem::create_directory(removedSource);
        const auto opaqueDelta = ParseJsonOutput(Run(deltaArgs));
        Tests::Require(opaqueDelta.at("counts").at("removed") == 0 &&
            opaqueDelta.at("counts").at("unknown") == 1 &&
            opaqueDelta.at("inspection").at("complete") == false,
            "same path with incompatible type is unknown, not removed");
        std::filesystem::remove(removedSource);
        auto mismatchedDepthArgs = deltaArgs;
        mismatchedDepthArgs.insert(mismatchedDepthArgs.end(), {"--max-depth", "3"});
        const auto mismatchedDepth = ParseJsonOutput(Run(mismatchedDepthArgs));
        Tests::Require(mismatchedDepth.at("exitCode") != 0 &&
            !mismatchedDepth.contains("changes") &&
            FindDiagnostic(mismatchedDepth, "DELTA_BASELINE_REQUIRED").at("severity") == "error",
            "delta refuses incomparable depth");
        auto forgedScope = firstIndex;
        forgedScope["indexFiles"][0]["path"] = "outside.cpp";
        WriteAll(indexFile, forgedScope.dump());
        const auto scopeDelta = ParseJsonOutput(Run(deltaArgs));
        Tests::Require(scopeDelta.at("exitCode") != 0 && !scopeDelta.contains("changes"),
            "delta rejects baseline record outside requested scope");
        forgedScope = firstIndex;
        forgedScope["indexFiles"][0]["path"] = "overview-fixture/a/b/c/d/e/Deep.cpp";
        WriteAll(indexFile, forgedScope.dump());
        const auto deepDelta = ParseJsonOutput(Run(deltaArgs));
        Tests::Require(deepDelta.at("exitCode") != 0 && !deepDelta.contains("changes"),
            "delta rejects baseline records beyond requested depth");
        WriteAll(indexFile, firstIndexRun.Output);
        for (int i = 0; i < 40; ++i)
            WriteAll(overviewRoot / "src" / ("Added" + std::to_string(i) + ".cpp"), "struct Added {};\n");
        auto cappedDeltaArgs = deltaArgs;
        cappedDeltaArgs.insert(cappedDeltaArgs.end(), {"--max-output-bytes", "4096"});
        const auto cappedDeltaRun = Run(cappedDeltaArgs);
        const auto cappedDelta = ParseJsonOutput(cappedDeltaRun);
        Tests::Require(cappedDeltaRun.Output.size() <= 4096 &&
            cappedDelta.at("inspection").at("complete") == false &&
            cappedDelta.at("counts").at("added") == 41 &&
            cappedDelta.at("inspection").at("changesReturned") == cappedDelta.at("changes").size() &&
            cappedDelta.at("inspection").at("changesObserved") == 43,
            "output limiting preserves observed counts and discloses omitted changes");
        for (int i = 0; i < 40; ++i)
            std::filesystem::remove(overviewRoot / "src" / ("Added" + std::to_string(i) + ".cpp"));
        std::filesystem::remove(addedSource);
        WriteAll(changedSource, "struct One {};\n");
        WriteAll(removedSource, "class Two {};\n");
        std::filesystem::remove(indexFile);
#endif
        WriteAll(overviewRoot / "src" / "Many.hpp", manySymbols);
        auto cappedOverviewArgs = overviewArgs;
        cappedOverviewArgs.insert(cappedOverviewArgs.end(),
            {"--max-results", "200", "--max-output-bytes", "4096"});
        const auto cappedOverviewRun = Run(cappedOverviewArgs);
        const auto cappedOverview = ParseJsonOutput(cappedOverviewRun);
        Tests::Require(cappedOverviewRun.Output.size() <= 4096 &&
            cappedOverview.at("inspection").at("complete") == false &&
            cappedOverview.at("inspection").at("symbolsReturned") ==
                cappedOverview.at("symbols").size() &&
            cappedOverview.at("observedCounts").at("cppFiles") == 3,
            "overview output cap retains observed totals and reports omissions");

        auto totalLimitedArgs = InspectionCommand("search", workspace.Path());
        totalLimitedArgs.insert(totalLimitedArgs.end(), {"--path", "src",
            "--query", "needle", "--max-total-bytes", "4"});
        const auto totalLimited = ParseJsonOutput(Run(totalLimitedArgs));
        Tests::Require(totalLimited.at("inspection").at("complete") == false &&
            std::find(totalLimited.at("inspection").at("truncationReasons").begin(),
                totalLimited.at("inspection").at("truncationReasons").end(),
                "max_total_bytes") !=
                totalLimited.at("inspection").at("truncationReasons").end(),
            "search should stop when its cumulative read budget is exhausted");

        WriteAll(workspace.Path() / "cumulative.cpp",
            "needle 1234567890\nneedle abcdefghij\n");
        auto cumulativeArgs = InspectionCommand("search", workspace.Path());
        cumulativeArgs.insert(cumulativeArgs.end(), {"--path", "cumulative.cpp",
            "--query", "needle", "--max-results", "10",
            "--max-return-bytes", "32"});
        const auto cumulative = ParseJsonOutput(Run(cumulativeArgs));
        std::size_t cumulativePayloadBytes = 0;
        for (const auto& match : cumulative.at("matches"))
        {
            cumulativePayloadBytes += match.at("matchedText").get<std::string>().size();
            cumulativePayloadBytes += match.at("context").at("content")
                .get<std::string>().size();
        }
        Tests::Require(cumulative.at("matches").size() == 2 &&
            cumulativePayloadBytes <= 32 &&
            cumulative.at("inspection").at("complete") == false &&
            cumulative.at("matches")[1].at("context").at("truncated") == true,
            "search should enforce one cumulative source/context byte limit across matches");

        const std::string oversizedLine = "needle " + std::string(2'000, 'x') + "\n";
        WriteAll(workspace.Path() / "long.cpp", oversizedLine);
        auto longSearchArgs = InspectionCommand("search", workspace.Path());
        longSearchArgs.insert(longSearchArgs.end(), {"--path", "long.cpp",
            "--query", "needle", "--max-return-bytes", "64"});
        const auto longSearch = ParseJsonOutput(Run(longSearchArgs));
        Tests::Require(longSearch.at("matches").size() == 1 &&
            longSearch.at("matches")[0].at("context").at("truncated") == true &&
            longSearch.at("inspection").at("complete") == false,
            "search should mark an oversized source-line context as truncated");

        auto longReadArgs = InspectionCommand("read", workspace.Path());
        longReadArgs.insert(longReadArgs.end(), {"--path", "long.cpp",
            "--start-line", "1", "--end-line", "1", "--max-return-bytes", "128"});
        const auto longRead = ParseJsonOutput(Run(longReadArgs));
        Tests::Require(longRead.at("range").at("truncated") == true &&
            longRead.at("range").at("content").get<std::string>().size() <= 128 &&
            longRead.at("range").at("endByteExclusive") ==
                longRead.at("range").at("startByte").get<std::size_t>() +
                    longRead.at("range").at("content").get<std::string>().size(),
            "read should mark oversized lines and report the byte boundary of the returned prefix");

        auto escapeArgs = InspectionCommand("read", workspace.Path());
        escapeArgs.insert(escapeArgs.end(), {"--path", "../outside.cpp",
            "--start-line", "1", "--end-line", "1"});
        const auto escapeRun = Run(escapeArgs);
        const auto escape = ParseJsonOutput(escapeRun);
        Tests::Require(escapeRun.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
            FindDiagnostic(escape, "PATH_TRAVERSAL").at("severity") == "error" &&
            ReadAll(workspace.Path() / "src" / "Alpha.cpp") == bomSource,
            "inspection must reject traversal without changing source files");

        auto emptyArgs = InspectionCommand("read", workspace.Path());
        emptyArgs.insert(emptyArgs.end(), {"--path", "empty.txt",
            "--start-line", "1", "--end-line", "3"});
        const auto empty = ParseJsonOutput(Run(emptyArgs));
        Tests::Require(empty.at("range").at("actualStartLine") == 1 &&
            empty.at("range").at("actualEndLine") == 1 &&
            empty.at("range").at("content") == "" &&
            empty.at("range").at("rangeClamped") == true,
            "empty files should expose a single empty line and clamp out-of-range requests");

        const std::string utf16("\xff\xfe" "x\0", 4);
        WriteAll(workspace.Path() / "utf16.txt", utf16);
        auto utf16Args = InspectionCommand("read", workspace.Path());
        utf16Args.insert(utf16Args.end(), {"--path", "utf16.txt",
            "--start-line", "1", "--end-line", "1"});
        const auto unsupportedEncoding = ParseJsonOutput(Run(utf16Args));
        Tests::Require(unsupportedEncoding.at("exitCode") == 7 &&
            FindDiagnostic(unsupportedEncoding, "UNSUPPORTED_ENCODING").at("severity") == "error",
            "read should reject unsupported UTF-16 input explicitly");
        const std::string utf32Be("\0\0\xfe\xff\0\0\0A", 8);
        WriteAll(workspace.Path() / "utf32be.txt", utf32Be);
        auto utf32Args = InspectionCommand("read", workspace.Path());
        utf32Args.insert(utf32Args.end(), {"--path", "utf32be.txt",
            "--start-line", "1", "--end-line", "1"});
        const auto utf32 = ParseJsonOutput(Run(utf32Args));
        Tests::Require(utf32.at("exitCode") == 7 &&
            FindDiagnostic(utf32, "UNSUPPORTED_ENCODING").at("severity") == "error",
            "read should reject UTF-32 BOMs rather than expose them as text");
        auto utf16SearchArgs = InspectionCommand("search", workspace.Path());
        utf16SearchArgs.insert(utf16SearchArgs.end(), {"--path", "utf16.txt",
            "--query", "x"});
        const auto utf16Search = ParseJsonOutput(Run(utf16SearchArgs));
        Tests::Require(utf16Search.at("inspection").at("complete") == false &&
            FindDiagnostic(utf16Search, "UNSUPPORTED_ENCODING").at("severity") == "warning",
            "search should report skipped unsupported encodings as incomplete");

        const std::string binaryBytes("\xff\0\x01", 3);
        WriteAll(workspace.Path() / "binary.bin", binaryBytes);
        auto binaryReadArgs = InspectionCommand("read", workspace.Path());
        binaryReadArgs.insert(binaryReadArgs.end(), {"--path", "binary.bin",
            "--start-line", "1", "--end-line", "1"});
        const auto binaryRead = ParseJsonOutput(Run(binaryReadArgs));
        Tests::Require(binaryRead.at("exitCode") == 7 &&
            FindDiagnostic(binaryRead, "UNSUPPORTED_ENCODING").at("severity") == "error",
            "read should not replace invalid binary bytes with a supposedly exact text fragment");
        const std::string controlBytes("a\0b", 3);
        WriteAll(workspace.Path() / "control.bin", controlBytes);
        auto controlReadArgs = InspectionCommand("read", workspace.Path());
        controlReadArgs.insert(controlReadArgs.end(), {"--path", "control.bin",
            "--start-line", "1", "--end-line", "1"});
        const auto controlRead = ParseJsonOutput(Run(controlReadArgs));
        Tests::Require(controlRead.at("exitCode") == 7 &&
            FindDiagnostic(controlRead, "BINARY_FILE_NOT_SUPPORTED").at("severity") == "error",
            "read should reject valid-UTF-8 control bytes commonly used by binary files");

#ifdef _WIN32
        const auto lockedPath = workspace.Path() / "locked.cpp";
        WriteAll(lockedPath, "locked source\n");
        HANDLE lockedFile = CreateFileW(lockedPath.c_str(), GENERIC_READ, 0,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (lockedFile != INVALID_HANDLE_VALUE)
        {
            auto lockedReadArgs = InspectionCommand("read", workspace.Path());
            lockedReadArgs.insert(lockedReadArgs.end(), {"--path", "locked.cpp",
                "--start-line", "1", "--end-line", "1"});
            const auto lockedRead = ParseJsonOutput(Run(lockedReadArgs));
            CloseHandle(lockedFile);
            Tests::Require(lockedRead.at("exitCode") == 7 &&
                FindDiagnostic(lockedRead, "FILESYSTEM_READ_FAILURE").at("severity") == "error",
                "an unreadable locked file should produce a structured filesystem diagnostic");
        }

        const auto changingPath = workspace.Path() / "changing.cpp";
        WriteAll(changingPath, "old source\n");
        HANDLE changingFile = CreateFileW(changingPath.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (changingFile != INVALID_HANDLE_VALUE)
        {
            LARGE_INTEGER beginning{};
            DWORD written = 0;
            const bool replacedBytes = SetFilePointerEx(
                    changingFile, beginning, nullptr, FILE_BEGIN) != 0 &&
                WriteFile(changingFile, "new source\n", 11, &written, nullptr) != 0 &&
                written == 11 && FlushFileBuffers(changingFile) != 0;
            Tests::Require(replacedBytes,
                "the deterministic concurrent-writer fixture should modify bytes in place");
            auto changingReadArgs = InspectionCommand("stat", workspace.Path());
            changingReadArgs.insert(changingReadArgs.end(), {
                "--path", "changing.cpp", "--hash"});
            const auto changingRead = ParseJsonOutput(Run(changingReadArgs));
            CloseHandle(changingFile);
            Tests::Require(changingRead.at("exitCode") == 7 &&
                FindDiagnostic(changingRead, "FILESYSTEM_READ_FAILURE").at("severity") ==
                    "error",
                "inspection should refuse a same-size file with an active writer instead of claiming a stable hash");
        }
#endif

        TemporaryDirectory outside;
        WriteAll(outside.Path() / "outside.cpp", "external marker\n");
        std::error_code linkError;
        std::filesystem::create_directory_symlink(
            outside.Path(), workspace.Path() / "linked", linkError);
        if (!linkError)
        {
            auto linkedSearchArgs = InspectionCommand("search", workspace.Path());
            linkedSearchArgs.insert(linkedSearchArgs.end(), {"--query", "external marker",
                "--include", "*.cpp"});
            const auto linkedSearch = ParseJsonOutput(Run(linkedSearchArgs));
            Tests::Require(linkedSearch.at("matches").empty(),
                "recursive search must report but never follow directory symlinks");
            auto linkedTreeArgs = InspectionCommand("tree", workspace.Path());
            const auto linkedTree = ParseJsonOutput(Run(linkedTreeArgs));
            const auto linkedEntry = std::find_if(
                linkedTree.at("entries").begin(), linkedTree.at("entries").end(),
                [](const auto& entry)
                {
                    return entry.value("path", std::string{}) == "linked";
                });
            Tests::Require(linkedEntry != linkedTree.at("entries").end() &&
                linkedEntry->at("symlink") == true,
                "tree should expose symlink entries without descending into them");
        }

        TemporaryDirectory outputBoundWorkspace;
        for (std::size_t index = 0; index < 300; ++index)
        {
            WriteAll(outputBoundWorkspace.Path() /
                ("entry-" + std::to_string(index) + ".txt"), "x");
        }
        auto outputBoundArgs = InspectionCommand("tree", outputBoundWorkspace.Path());
        outputBoundArgs.insert(outputBoundArgs.end(), {"--max-output-bytes", "4096"});
        const auto outputBoundRun = Run(outputBoundArgs);
        const auto outputBound = ParseJsonOutput(outputBoundRun);
        Tests::Require(outputBoundRun.Output.size() <= 4'096 &&
            outputBound.at("inspection").at("truncated") == true,
            "serialized inspection output should remain within its configured hard limit");

        std::string manyLines;
        manyLines.reserve(500'020);
        for (std::size_t index = 0; index < 250'001; ++index)
        {
            manyLines += "x\n";
        }
        manyLines += "needle\n";
        WriteAll(outputBoundWorkspace.Path() / "many-lines.cpp", manyLines);
        auto manyLinesArgs = InspectionCommand("search", outputBoundWorkspace.Path());
        manyLinesArgs.insert(manyLinesArgs.end(), {
            "--path", "many-lines.cpp", "--query", "needle"});
        const auto manyLinesResult = ParseJsonOutput(Run(manyLinesArgs));
        Tests::Require(manyLinesResult.at("matches").empty() &&
            manyLinesResult.at("inspection").at("complete") == false &&
            std::find(manyLinesResult.at("inspection").at("truncationReasons").begin(),
                manyLinesResult.at("inspection").at("truncationReasons").end(),
                "max_lines") !=
                manyLinesResult.at("inspection").at("truncationReasons").end(),
            "search should bound line-index memory and mark the unsearched suffix incomplete");

        TemporaryDirectory oversizedDirectoryWorkspace;
        for (std::size_t index = 0; index < 2'001; ++index)
        {
            WriteAll(oversizedDirectoryWorkspace.Path() /
                ("entry-" + std::to_string(index) + ".txt"), "x");
        }
        auto oversizedListArgs = InspectionCommand(
            "list", oversizedDirectoryWorkspace.Path());
        oversizedListArgs.insert(oversizedListArgs.end(), {
            "--max-entries", "2000"});
        const auto oversizedList = ParseJsonOutput(Run(oversizedListArgs));
        Tests::Require(oversizedList.at("entries").empty() &&
            oversizedList.at("inspection").at("entriesInspected") == 2'001 &&
            oversizedList.at("inspection").at("complete") == false &&
            oversizedList.at("inspection").at("truncationReasons")[0] == "max_entries",
            "an oversized directory should count its overflow sentinel and withhold the partial child list");
    }

    void TestRecoveryArtifactInspectionPolicy()
    {
        TemporaryDirectory workspace;
        static std::atomic<unsigned long long> nextMarker{0};
        const std::string journalMarker =
            "BF010C_SYNTHETIC_RECOVERY_SNAPSHOT_" +
            std::to_string(std::chrono::steady_clock::now()
                .time_since_epoch().count()) + "_" +
            std::to_string(nextMarker.fetch_add(1));
        const std::string stageMarker = "BF010C_SYNTHETIC_STAGE_CONTENT";
        const auto journalDirectory = workspace.Path() / ".bootstrapforge" / "journals";
        WriteAll(journalDirectory / "primary.bfjournal", journalMarker);
        WriteAll(journalDirectory / "nested" / "notes.txt", journalMarker);
        WriteAll(workspace.Path() / ".bootstrapforge" / "state.json",
            "ordinary project metadata");
        WriteAll(workspace.Path() / ".bootstrapforge" / "cache" / "config.json",
            "ordinary cache metadata");
        WriteAll(workspace.Path() / ".bf-journal-stage-42-7.tmp", stageMarker);
        WriteAll(workspace.Path() / ".bf-journal-stage-ownedish-42-7.tmp",
            "near-miss stage name");
        WriteAll(workspace.Path() / "nested" / "custom.BFJOURNAL", journalMarker);
        WriteAll(workspace.Path() / "ordinary.bfjournal.backup",
            "near-miss extension");
        const auto uppercaseJournalDirectory = workspace.Path() /
            ".BOOTSTRAPFORGE/JOURNALS";
        WriteAll(uppercaseJournalDirectory / "upper.BFJOURNAL", journalMarker);

        const auto treeRun = Run(InspectionCommand("tree", workspace.Path()));
        const auto tree = ParseJsonOutput(treeRun);
        const auto& defaultExclusions = tree.at("filters").at("defaultExclusions");
        Tests::Require(treeRun.Result.Code == CLI::CliExitCode::Success &&
            defaultExclusions == nlohmann::json::array({
                ".git/**", ".bootstrapforge/journals/**", "**/*.bfjournal",
                "**/.bf-journal-stage-<pid>-<counter>.tmp"}),
            "tree should advertise the reserved recovery artifact exclusions");
        const auto hasEntry = [&](std::string_view path)
        {
            return std::any_of(tree.at("entries").begin(), tree.at("entries").end(),
                [path](const nlohmann::json& entry)
                {
                    return entry.at("path").get<std::string>() ==
                        std::string(path);
                });
        };
        Tests::Require(hasEntry(".bootstrapforge") &&
            hasEntry(".bootstrapforge/state.json") &&
            hasEntry(".bootstrapforge/cache/config.json") &&
            hasEntry(".bf-journal-stage-ownedish-42-7.tmp") &&
            hasEntry("ordinary.bfjournal.backup") &&
            !hasEntry(".bootstrapforge/journals") &&
            !hasEntry(".bootstrapforge/journals/primary.bfjournal") &&
            !hasEntry(".BOOTSTRAPFORGE/JOURNALS/upper.BFJOURNAL") &&
            !hasEntry(".bf-journal-stage-42-7.tmp") &&
            !hasEntry("nested/custom.BFJOURNAL"),
            "tree must hide reserved artifacts but retain nearby metadata and near-matches");

        auto parentListArgs = InspectionCommand("list", workspace.Path());
        parentListArgs.insert(parentListArgs.end(), {
            "--path", ".bootstrapforge"});
        const auto parentList = ParseJsonOutput(Run(parentListArgs));
        Tests::Require(parentList.at("filters").at("defaultExclusions") ==
                defaultExclusions &&
            std::none_of(parentList.at("entries").begin(), parentList.at("entries").end(),
                [](const nlohmann::json& entry)
                {
                    return entry.at("path") == ".bootstrapforge/journals";
                }) &&
            std::any_of(parentList.at("entries").begin(), parentList.at("entries").end(),
                [](const nlohmann::json& entry)
                {
                    return entry.at("path") == ".bootstrapforge/state.json";
                }),
            "listing project metadata must omit only the reserved recovery directory");

        auto includeCannotOverrideArgs = InspectionCommand("search", workspace.Path());
        includeCannotOverrideArgs.insert(includeCannotOverrideArgs.end(), {
            "--query", journalMarker, "--include", "*.bfjournal"});
        const auto includeCannotOverride = ParseJsonOutput(Run(includeCannotOverrideArgs));
        Tests::Require(includeCannotOverride.at("matches").empty() &&
            includeCannotOverride.at("filters").at("defaultExclusions") ==
                defaultExclusions,
            "search include patterns must not override recovery artifact exclusions");

        auto metadataReadArgs = InspectionCommand("read", workspace.Path());
        metadataReadArgs.insert(metadataReadArgs.end(), {
            "--path", ".bootstrapforge/state.json", "--start-line", "1",
            "--end-line", "1"});
        const auto metadataRead = ParseJsonOutput(Run(metadataReadArgs));
        Tests::Require(metadataRead.at("range").at("content") ==
                "ordinary project metadata" &&
            metadataRead.at("exitCode") == 0,
            "nearby .bootstrapforge metadata must remain inspectable");

        const auto requireBlocked = [&](std::vector<std::string> arguments,
            std::string_view expectedPath)
        {
            const RunOutput run = Run(arguments);
            const auto document = ParseJsonOutput(run);
            const auto& diagnostic = FindDiagnostic(
                document, "RECOVERY_ARTIFACT_PROTECTED");
            Tests::Require(run.Result.Code == CLI::CliExitCode::FilesystemFailure &&
                document.at("exitCode") == 7 && diagnostic.at("severity") == "error" &&
                diagnostic.at("path").get<std::string>() ==
                    std::string(expectedPath) &&
                document.dump().find(journalMarker) == std::string::npos &&
                document.dump().find(stageMarker) == std::string::npos &&
                !document.contains("file") && !document.contains("range") &&
                !document.contains("matches") &&
                document.dump().find("blake3") == std::string::npos,
                "explicit protected-path inspection must fail without returning snapshot data");
        };

        auto directReadArgs = InspectionCommand("read", workspace.Path());
        directReadArgs.insert(directReadArgs.end(), {
            "--path", ".bootstrapforge/journals/primary.bfjournal",
            "--start-line", "1", "--end-line", "1"});
        requireBlocked(std::move(directReadArgs),
            ".bootstrapforge/journals/primary.bfjournal");

        auto directStatArgs = InspectionCommand("stat", workspace.Path());
        directStatArgs.insert(directStatArgs.end(), {
            "--path", "nested/custom.BFJOURNAL", "--hash"});
        requireBlocked(std::move(directStatArgs), "nested/custom.BFJOURNAL");

        auto directListArgs = InspectionCommand("list", workspace.Path());
        directListArgs.insert(directListArgs.end(), {
            "--path", ".BOOTSTRAPFORGE/JOURNALS"});
        requireBlocked(std::move(directListArgs), ".BOOTSTRAPFORGE/JOURNALS");

        auto nestedListArgs = InspectionCommand("list", workspace.Path());
        nestedListArgs.insert(nestedListArgs.end(), {
            "--path", ".bootstrapforge/journals/nested"});
        requireBlocked(std::move(nestedListArgs),
            ".bootstrapforge/journals/nested");

        auto directSearchArgs = InspectionCommand("search", workspace.Path());
        directSearchArgs.insert(directSearchArgs.end(), {
            "--path", ".bootstrapforge/journals/nested", "--query", journalMarker});
        requireBlocked(std::move(directSearchArgs),
            ".bootstrapforge/journals/nested");

        auto directStageReadArgs = InspectionCommand("read", workspace.Path());
        directStageReadArgs.insert(directStageReadArgs.end(), {
            "--path", ".bf-journal-stage-42-7.tmp", "--start-line", "1",
            "--end-line", "1"});
        requireBlocked(std::move(directStageReadArgs),
            ".bf-journal-stage-42-7.tmp");

        const auto journalPath = journalDirectory / "primary.bfjournal";
        const auto aliasPath = workspace.Path() / "recovery-alias.bin";
        std::error_code symlinkError;
        std::filesystem::create_symlink(journalPath, aliasPath, symlinkError);
        if (symlinkError)
        {
            std::cout << "[SKIP] BF-010C final-symlink alias case: file symlink "
                << "creation is unavailable on this filesystem ("
                << symlinkError.message() << ").\n";
        }
        else
        {
            const std::string targetHash = RawFingerprint(journalMarker);
            const auto hasNoSnapshotBytesOrHash = [&](const RunOutput& run)
            {
                return run.Output.find(journalMarker) == std::string::npos &&
                    run.Error.find(journalMarker) == std::string::npos &&
                    run.Output.find(targetHash) == std::string::npos &&
                    run.Error.find(targetHash) == std::string::npos;
            };

            auto aliasStatArgs = InspectionCommand("stat", workspace.Path());
            aliasStatArgs.insert(aliasStatArgs.end(), {
                "--path", "recovery-alias.bin", "--hash"});
            const auto aliasStatRun = Run(aliasStatArgs);
            const auto aliasStat = ParseJsonOutput(aliasStatRun);
            const bool statReturnedOnlyLinkObject =
                aliasStat.at("exitCode") == 0 && aliasStat.contains("file") &&
                (aliasStat.at("file").at("type") == "symlink" ||
                    aliasStat.at("file").at("type") == "reparse_point") &&
                aliasStat.at("file").at("blake3").is_null() &&
                aliasStat.at("file").at("hashStatus") != "available";
            const bool statFailedClosed = aliasStat.at("exitCode") != 0 &&
                (!aliasStat.contains("file") ||
                    !aliasStat.at("file").contains("blake3") ||
                    aliasStat.at("file").at("blake3").is_null());
            Tests::Require((statReturnedOnlyLinkObject || statFailedClosed) &&
                hasNoSnapshotBytesOrHash(aliasStatRun),
                "stat --hash of a final symlink must report only the link or fail closed");

            auto aliasReadArgs = InspectionCommand("read", workspace.Path());
            aliasReadArgs.insert(aliasReadArgs.end(), {
                "--path", "recovery-alias.bin", "--start-line", "1",
                "--end-line", "1"});
            const auto aliasReadRun = Run(aliasReadArgs);
            const auto aliasRead = ParseJsonOutput(aliasReadRun);
            Tests::Require(aliasRead.at("exitCode") != 0 &&
                !aliasRead.contains("range") && hasNoSnapshotBytesOrHash(aliasReadRun),
                "read through a final symlink must fail without returning target bytes");

            auto aliasSearchArgs = InspectionCommand("search", workspace.Path());
            aliasSearchArgs.insert(aliasSearchArgs.end(), {
                "--path", "recovery-alias.bin", "--query", journalMarker});
            const auto aliasSearchRun = Run(aliasSearchArgs);
            const auto aliasSearch = ParseJsonOutput(aliasSearchRun);
            auto aliasSearchWithoutQuery = aliasSearch;
            aliasSearchWithoutQuery.erase("query");
            Tests::Require(aliasSearch.at("exitCode") != 0 &&
                (!aliasSearch.contains("matches") ||
                    aliasSearch.at("matches").empty()) &&
                aliasSearchWithoutQuery.dump().find(journalMarker) ==
                    std::string::npos &&
                aliasSearchRun.Error.find(journalMarker) == std::string::npos &&
                aliasSearchRun.Output.find(targetHash) == std::string::npos &&
                aliasSearchRun.Error.find(targetHash) == std::string::npos,
                "path-scoped search through a final symlink must fail without target matches");

            const auto aliasTreeRun = Run(InspectionCommand("tree", workspace.Path()));
            const auto aliasTree = ParseJsonOutput(aliasTreeRun);
            const auto hasAliasDescendant = [&](const nlohmann::json& response)
            {
                return std::any_of(response.at("entries").begin(),
                    response.at("entries").end(), [](const nlohmann::json& entry)
                    {
                        const std::string path = entry.at("path").get<std::string>();
                        return path.starts_with("recovery-alias.bin/");
                    });
            };
            Tests::Require(aliasTreeRun.Result.Code == CLI::CliExitCode::Success &&
                !hasAliasDescendant(aliasTree) &&
                hasNoSnapshotBytesOrHash(aliasTreeRun),
                "root tree must not follow the final symlink or expose target data");

            auto aliasRootListArgs = InspectionCommand("list", workspace.Path());
            const auto aliasRootListRun = Run(aliasRootListArgs);
            const auto aliasRootList = ParseJsonOutput(aliasRootListRun);
            Tests::Require(aliasRootListRun.Result.Code == CLI::CliExitCode::Success &&
                !hasAliasDescendant(aliasRootList) &&
                hasNoSnapshotBytesOrHash(aliasRootListRun),
                "root list must report at most the link object, never its target data");

            auto aliasRootSearchArgs = InspectionCommand("search", workspace.Path());
            aliasRootSearchArgs.insert(aliasRootSearchArgs.end(), {
                "--query", journalMarker});
            const auto aliasRootSearchRun = Run(aliasRootSearchArgs);
            const auto aliasRootSearch = ParseJsonOutput(aliasRootSearchRun);
            auto aliasRootSearchWithoutQuery = aliasRootSearch;
            aliasRootSearchWithoutQuery.erase("query");
            Tests::Require(aliasRootSearchRun.Result.Code == CLI::CliExitCode::Success &&
                aliasRootSearch.at("matches").empty() &&
                aliasRootSearchWithoutQuery.dump().find(journalMarker) ==
                    std::string::npos &&
                aliasRootSearchRun.Error.find(targetHash) == std::string::npos &&
                aliasRootSearchRun.Output.find(targetHash) == std::string::npos,
                "root search must not follow the final symlink or expose target matches");
        }
    }

    void TestInspectionToTargetedEditWorkflow()
    {
        for (const std::string ending : {std::string("\n"), std::string("\r\n")})
        {
            TemporaryDirectory workspace;
            const std::string original = "prefix" + ending +
                "int meaning = 12;" + ending + "suffix" + ending;
            WriteAll(workspace.Path() / "Engine.cpp", original);

            auto searchArgs = InspectionCommand("search", workspace.Path());
            searchArgs.insert(searchArgs.end(), {"--query", "int meaning = 12;",
                "--include", "*.cpp"});
            const auto search = ParseJsonOutput(Run(searchArgs));
            Tests::Require(search.at("matches").size() == 1 &&
                search.at("matches")[0].at("path") == "Engine.cpp",
                "workspace search should locate the intended exact source line");

            auto readArgs = InspectionCommand("read", workspace.Path());
            readArgs.insert(readArgs.end(), {"--path", "Engine.cpp",
                "--start-line", "2", "--end-line", "2"});
            const auto read = ParseJsonOutput(Run(readArgs));
            const std::string anchor = read.at("range").at("content");
            Tests::Require(anchor == "int meaning = 12;" + ending,
                "targeted read should return the exact line including its original ending");

            const std::string replacement = "int meaning = 13;" + ending;
            const std::string editText = "generate { edit file(Engine.cpp) { replace = \"\"\"" +
                anchor + "\"\"\" with = \"\"\"" + replacement + "\"\"\" } }";
            const auto commandFile = WriteCommand(workspace.Path(), editText);
            const auto validate = Run(JsonFileCommand(
                "validate", workspace.Path(), commandFile));
            const auto dryRun = Run(DryRunFileCommand(
                workspace.Path(), commandFile));
            Tests::Require(validate.Result.Code == CLI::CliExitCode::Success &&
                dryRun.Result.Code == CLI::CliExitCode::Success &&
                ReadAll(workspace.Path() / "Engine.cpp") == original,
                "search/read-derived edit syntax should validate and dry-run without mutation");

            const auto applied = Run(JsonFileCommand(
                "apply", workspace.Path(), commandFile), "y\ny\n", true);
            Tests::Require(applied.Result.Code == CLI::CliExitCode::Success &&
                ReadAll(workspace.Path() / "Engine.cpp") ==
                    "prefix" + ending + replacement + "suffix" + ending,
                "approved exact edit should preserve unrelated LF or CRLF bytes");
        }
    }

    void TestWorkspaceInspectionBenchmark()
    {
        TemporaryDirectory workspace;
        constexpr std::size_t rowCount = 6'400;
        constexpr std::size_t rowBytes = 80;
        const std::string target = "int benchmark_target = 73;";
        std::string fixture;
        fixture.reserve(rowCount * rowBytes);
        for (std::size_t row = 0; row < rowCount; ++row)
        {
            std::string line = row == 3'200
                ? target : "// generated source row " + std::to_string(row);
            line.resize(rowBytes - 1, 'x');
            line.push_back('\n');
            fixture += line;
        }
        Tests::Require(fixture.size() == 512'000,
            "inspection benchmark fixture should be exactly 512000 bytes");
        WriteAll(workspace.Path() / "Large.cpp", fixture);

        const auto measure = [](const std::vector<std::string>& arguments)
        {
            const auto started = std::chrono::steady_clock::now();
            auto run = Run(arguments);
            const auto elapsed = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - started).count();
            return std::pair<RunOutput, double>{std::move(run), elapsed};
        };

        auto statArgs = InspectionCommand("stat", workspace.Path());
        statArgs.insert(statArgs.end(), {"--path", "Large.cpp", "--hash"});
        auto [fullReadRun, fullReadMs] = measure(statArgs);
        const auto fullRead = ParseJsonOutput(fullReadRun);

        auto fullRangeArgs = InspectionCommand("read", workspace.Path());
        fullRangeArgs.insert(fullRangeArgs.end(), {"--path", "Large.cpp",
            "--start-line", "1", "--end-line", std::to_string(rowCount),
            "--max-return-bytes", "262144", "--max-output-bytes", "4194304"});
        auto [fullRangeRun, fullRangeMs] = measure(fullRangeArgs);
        const auto fullRange = ParseJsonOutput(fullRangeRun);

        auto readArgs = InspectionCommand("read", workspace.Path());
        readArgs.insert(readArgs.end(), {"--path", "Large.cpp",
            "--start-line", "3181", "--end-line", "3240"});
        auto [targetedReadRun, targetedReadMs] = measure(readArgs);
        const auto targetedRead = ParseJsonOutput(targetedReadRun);

        auto searchArgs = InspectionCommand("search", workspace.Path());
        searchArgs.insert(searchArgs.end(), {"--path", "Large.cpp", "--query", target});
        auto [searchRun, searchMs] = measure(searchArgs);
        const auto search = ParseJsonOutput(searchRun);

        const std::string selectedLines =
            targetedRead.at("range").at("content").get<std::string>();
        const auto targetAt = selectedLines.find(target);
        Tests::Require(targetAt != std::string::npos,
            "the 60-line exact source fragment should contain the searched target");
        const auto anchorStart = selectedLines.rfind('\n', targetAt);
        const auto anchorEnd = selectedLines.find('\n', targetAt);
        const std::string anchor = selectedLines.substr(
            anchorStart == std::string::npos ? 0 : anchorStart + 1,
            anchorEnd == std::string::npos
                ? std::string::npos
                : anchorEnd - (anchorStart == std::string::npos ? 0 : anchorStart + 1) + 1);
        std::string replacementLine = "int benchmark_target = 74;";
        replacementLine.resize(rowBytes - 1, 'x');
        replacementLine.push_back('\n');
        const std::string editText =
            "generate { edit file(Large.cpp) { replace = \"\"\"" + anchor +
            "\"\"\" with = \"\"\"" + replacementLine + "\"\"\" } }";
        const auto editCommandFile = WriteCommand(workspace.Path(), editText);
        auto dryRunArgs = DryRunFileCommand(
            workspace.Path(), editCommandFile, true);
        auto [dryRun, dryRunMs] = measure(dryRunArgs);
        const auto dryRunJson = ParseJsonOutput(dryRun);

        Tests::Require(fullRead.at("file").at("hashStatus") == "available" &&
            fullRead.at("inspection").at("bytesRead") == 512'000 &&
            fullRange.at("range").at("truncated") == true &&
            fullRange.at("range").at("content").get<std::string>().size() == 262'144 &&
            targetedRead.at("range").at("actualStartLine") == 3181 &&
            targetedRead.at("range").at("actualEndLine") == 3240 &&
            targetedRead.at("range").at("content").get<std::string>().size() == 4'800 &&
            targetedRead.at("inspection").at("bytesScanned") < 300'000 &&
            search.at("matches").size() == 1 &&
            search.at("inspection").at("bytesScanned") == 512'000 &&
            dryRun.Result.Code == CLI::CliExitCode::Success &&
            dryRunJson.at("plan").at("summaryOnly") == true,
            "inspection should report actual full-file, targeted, and search work");

        std::cout << "[BF-005 BENCH] fixtureBytes=" << fixture.size()
            << " fullRangeReadBytesScanned=" << fullRange.at("inspection").at("bytesScanned")
            << " fullRangeReadBytesReturned=" << fullRange.at("inspection").at("bytesReturned")
            << " fullRangeReadOutputBytes=" << fullRangeRun.Output.size()
            << " fullRangeReadMs=" << fullRangeMs
            << " fullFileHashBytesRead=" << fullRead.at("inspection").at("bytesRead")
            << " fullFileHashOutputBytes=" << fullReadRun.Output.size()
            << " fullFileHashMs=" << fullReadMs
            << " targetedBytesRead=" << targetedRead.at("inspection").at("bytesRead")
            << " targetedBytesScanned=" << targetedRead.at("inspection").at("bytesScanned")
            << " targetedBytesReturned=" << targetedRead.at("inspection").at("bytesReturned")
            << " targetedOutputBytes=" << targetedReadRun.Output.size()
            << " targetedMs=" << targetedReadMs
            << " searchBytesRead=" << search.at("inspection").at("bytesRead")
            << " searchBytesScanned=" << search.at("inspection").at("bytesScanned")
            << " searchOutputBytes=" << searchRun.Output.size()
            << " searchMs=" << searchMs
            << " editCommandBytes=" << editText.size()
            << " dryRunOutputBytes=" << dryRun.Output.size()
            << " dryRunMs=" << dryRunMs
            << " combinedAgentPayloadBytes=" << searchRun.Output.size() +
                targetedReadRun.Output.size() + editText.size() + dryRun.Output.size()
            << '\n';
    }

    void TestFormalDryRunIdentityAndCompactSummary()
    {
        TemporaryDirectory workspace;
        const std::string exactContent = "UTF-8: café 東京\r\nsecond line\r\n";
        const std::string command = "generate { file(Report.txt) = \"\"\"" +
            exactContent + "\"\"\" }";
        const auto commandFile = WriteCommand(workspace.Path(), command);

        const auto missingJson = Run(FileCommand(
            "dry-run", workspace.Path(), commandFile));
        Tests::Require(missingJson.Result.Code == CLI::CliExitCode::InvalidArguments,
            "dry-run should require the machine-readable --json mode");

        const auto fullRun = Run(DryRunFileCommand(
            workspace.Path(), commandFile));
        Tests::Require(fullRun.Result.Code == CLI::CliExitCode::Success,
            "dry-run should succeed for a valid plan");
        const auto full = ParseJsonOutput(fullRun);
        const auto& plan = full.at("plan");
        Tests::Require(full.at("schemaVersion") == 1 &&
            full.at("operation") == "dry-run" &&
            plan.at("formatVersion") == 3 &&
            plan.at("fingerprintAlgorithm") == "blake3" &&
            plan.at("fingerprint").get<std::string>().size() == 64,
            "dry-run should publish a versioned BLAKE3 plan identity");
        Tests::Require(plan.at("valid") == true &&
            plan.at("readyForApproval") == true &&
            plan.at("overallApprovalRequired") == true &&
            plan.at("operationApprovalRequired") == false &&
            plan.at("blockingConflicts") == 0,
            "valid creation plans should distinguish overall and operation approval");
        const auto& fileOperation = FindOperation(full, "Report.txt");
        Tests::Require(fileOperation.at("destinationState") == "missing" &&
            fileOperation.at("approvalScope") == "overall_only" &&
            fileOperation.at("proposedContent").at("value") == exactContent,
            "full dry-run should show destination state, approval scope, and exact payload");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "Report.txt"),
            "dry-run must not create planned files");

        const auto malformedFile = WriteCommand(workspace.Path(),
            "generate { branch(Invalid) {");
        const auto malformed = Run(DryRunFileCommand(
            workspace.Path(), malformedFile));
        const auto malformedJson = ParseJsonOutput(malformed);
        Tests::Require(malformed.Result.Code == CLI::CliExitCode::CommandParsingFailure &&
            malformedJson.at("plan").at("valid") == false &&
            malformedJson.at("plan").at("fingerprint").is_null() &&
            !std::filesystem::exists(workspace.Path() / "Invalid"),
            "malformed dry-run input should return diagnostics without a fingerprint or mutation");
        WriteCommand(workspace.Path(), command);

        const std::string stableFingerprint = plan.at("fingerprint").get<std::string>();
        const auto repeated = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), commandFile)));
        Tests::Require(repeated.at("plan").at("fingerprint") == stableFingerprint,
            "unchanged inputs and destinations should produce a deterministic fingerprint");

        const auto editedCommand = WriteCommand(workspace.Path(),
            "generate { file(Report.txt) = \"\"\"different bytes\"\"\" }");
        const auto edited = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), editedCommand)));
        Tests::Require(edited.at("plan").at("fingerprint") != stableFingerprint,
            "changing proposed file bytes should change plan identity");

        WriteCommand(workspace.Path(), command);
        const auto compactRun = Run(DryRunFileCommand(
            workspace.Path(), commandFile, true));
        const auto compact = ParseJsonOutput(compactRun);
        const auto& compactPlan = compact.at("plan");
        const auto& compactFile = FindOperation(compact, "Report.txt");
        Tests::Require(compactPlan.at("fingerprint") == stableFingerprint &&
            compactPlan.at("summaryOnly") == true,
            "compact and full modes should have the same plan fingerprint");
        Tests::Require(compactFile.at("proposedContent").at("availability") == "available" &&
            compactFile.at("proposedContent").at("payloadOmitted") == true &&
            compactFile.at("proposedContent").at("sizeBytes") == exactContent.size() &&
            !compactFile.at("proposedContent").contains("value"),
            "compact output should omit payload while preserving exact size and availability");

        const auto compactCommand = WriteCommand(workspace.Path(),
            "generate { file(Large.cpp) = \"\"\"" +
                std::string(96 * 1024, 'x') + "\"\"\" }");
        const auto largeFull = Run(DryRunFileCommand(workspace.Path(), compactCommand));
        const auto largeCompact = Run(DryRunFileCommand(
            workspace.Path(), compactCommand, true));
        Tests::Require(largeFull.Output.size() > largeCompact.Output.size() * 20,
            "summary-only JSON should be materially smaller for a large generated file");
        const auto largeCompactJson = ParseJsonOutput(largeCompact);
        Tests::Require(FindOperation(largeCompactJson, "Large.cpp")
                .at("proposedContent").at("sizeBytes") == 96 * 1024,
            "large compact output should report the complete proposed byte count");
    }

    void TestDryRunFingerprintInputsAndApprovals()
    {
        TemporaryDirectory workspace;
        const auto contentCommand = WriteCommand(workspace.Path(),
            "generate { file(Target.txt) = \"\"\"same\"\"\" }");
        const auto initial = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), contentCommand)));
        const std::string missingFingerprint =
            initial.at("plan").at("fingerprint").get<std::string>();
        Tests::Require(FindOperation(initial, "Target.txt")
                .at("existingContent").at("availability") == "missing",
            "missing destination content should be represented explicitly");

        WriteAll(workspace.Path() / "unrelated.bin", "not part of the plan");
        const auto unrelated = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), contentCommand)));
        Tests::Require(unrelated.at("plan").at("fingerprint") == missingFingerprint,
            "unrelated workspace files should not affect plan identity");

        WriteAll(workspace.Path() / "Target.txt", "");
        const auto empty = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), contentCommand)));
        const auto emptyFingerprint = empty.at("plan").at("fingerprint").get<std::string>();
        const auto& emptyExisting = FindOperation(empty, "Target.txt");
        Tests::Require(emptyFingerprint != missingFingerprint &&
            emptyExisting.at("destinationState") == "empty_file" &&
            emptyExisting.at("existingContent").at("availability") == "available" &&
            emptyExisting.at("existingContent").at("sizeBytes") == 0,
            "an empty existing file must differ from a missing destination");
        const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        const std::string emptyBytes;
        const auto expectedEmptyHash = hasher.Compute(std::as_bytes(std::span(
            emptyBytes.data(), emptyBytes.size()))).ToHex();
        Tests::Require(emptyExisting.at("existingContent").at("blake3") == expectedEmptyHash,
            "empty files should use BLAKE3 of the exact zero-byte content");

        WriteAll(workspace.Path() / "Target.txt", "same");
        const auto nonempty = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), contentCommand)));
        Tests::Require(nonempty.at("plan").at("fingerprint") != emptyFingerprint &&
            FindOperation(nonempty, "Target.txt").at("destinationState") == "nonempty_file",
            "existing file bytes and empty/nonempty state should affect identity");
        const auto existingHash = FindOperation(nonempty, "Target.txt")
            .at("existingContent").at("blake3");
        const std::string exactBytes = "same";
        const auto expectedExistingHash = hasher.Compute(std::as_bytes(std::span(
            exactBytes.data(), exactBytes.size()))).ToHex();
        Tests::Require(existingHash == expectedExistingHash,
            "existing content fingerprints should preserve exact raw bytes");
        WriteAll(workspace.Path() / "Target.txt", "changed");
        const auto changedExisting = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), contentCommand)));
        Tests::Require(changedExisting.at("plan").at("fingerprint") !=
                nonempty.at("plan").at("fingerprint"),
            "changing an existing destination's bytes should change plan identity");

        TemporaryDirectory otherWorkspace;
        const auto otherCommand = WriteCommand(otherWorkspace.Path(),
            "generate { file(Target.txt) = \"\"\"same\"\"\" }");
        const auto other = ParseJsonOutput(Run(DryRunFileCommand(
            otherWorkspace.Path(), otherCommand)));
        Tests::Require(other.at("plan").at("fingerprint") != missingFingerprint,
            "canonical workspace identity should be part of the fingerprint");

#ifdef _WIN32
        std::string alternateCaseWorkspace = PathToUtf8(workspace.Path());
        std::transform(alternateCaseWorkspace.begin(), alternateCaseWorkspace.end(),
            alternateCaseWorkspace.begin(), [](unsigned char character)
            {
                return static_cast<char>(std::toupper(character));
            });
        auto alternateCaseArgs = JsonFileCommand("dry-run",
            workspace.Path(), contentCommand);
        alternateCaseArgs[2] = alternateCaseWorkspace;
        const auto alternateCase = ParseJsonOutput(Run(alternateCaseArgs));
        const auto originalCaseCommand = WriteCommand(workspace.Path(),
            "generate { file(Target.txt) = \"\"\"same\"\"\" }");
        const auto originalCase = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), originalCaseCommand)));
        Tests::Require(alternateCase.at("plan").at("fingerprint") ==
                originalCase.at("plan").at("fingerprint"),
            "Windows workspace path casing should not change plan identity");
#endif

        TemporaryDirectory directoryWorkspace;
        const auto directoryCommand = WriteCommand(directoryWorkspace.Path(),
            "generate { branch(Output) {} }");
        const auto missingDirectory = ParseJsonOutput(Run(DryRunFileCommand(
            directoryWorkspace.Path(), directoryCommand)));
        const auto missingDirectoryFingerprint = missingDirectory.at("plan")
            .at("fingerprint").get<std::string>();
        Tests::Require(FindOperation(missingDirectory, "Output")
                .at("destinationState") == "missing",
            "missing directory destinations should be explicitly classified");
        std::filesystem::create_directory(directoryWorkspace.Path() / "Output");
        const auto existingDirectory = ParseJsonOutput(Run(DryRunFileCommand(
            directoryWorkspace.Path(), directoryCommand)));
        Tests::Require(FindOperation(existingDirectory, "Output")
                .at("destinationState") == "existing_directory" &&
            existingDirectory.at("plan").at("fingerprint") !=
                missingDirectoryFingerprint,
            "creating a planned directory should change its destination state and identity");
        const auto fileOnDirectoryCommand = WriteCommand(directoryWorkspace.Path(),
            "generate { file(Output) }");
        const auto fileOnDirectory = ParseJsonOutput(Run(DryRunFileCommand(
            directoryWorkspace.Path(), fileOnDirectoryCommand)));
        Tests::Require(fileOnDirectory.at("plan").at("valid") == false &&
            FindOperation(fileOnDirectory, "Output").at("destinationState") ==
                "existing_directory" &&
            FindOperation(fileOnDirectory, "Output").at("existingContent")
                .at("availability") == "not_applicable",
            "a directory occupying a file destination should remain distinguishable from an invalid entry");

        const auto crlfCommand = WriteCommand(workspace.Path(),
            "generate { file(Bytes.txt) = \"\"\"line\r\nnext\r\n\"\"\" }");
        const auto crlf = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), crlfCommand, true)));
        const auto& crlfContent = FindOperation(crlf, "Bytes.txt").at("proposedContent");
        const std::string crlfBytes = "line\r\nnext\r\n";
        const auto expectedCrlfHash = hasher.Compute(std::as_bytes(std::span(
            crlfBytes.data(), crlfBytes.size()))).ToHex();
        Tests::Require(crlfContent.at("sizeBytes") == crlfBytes.size() &&
            crlfContent.at("blake3") == expectedCrlfHash,
            "compact proposed-content metadata should hash exact UTF-8 and CRLF bytes");

        const std::string binaryBytes{"\xff\0", 2};
        WriteAll(workspace.Path() / "Raw.bin", binaryBytes);
        const auto binaryCommand = WriteCommand(workspace.Path(),
            "generate { file(Raw.bin) = \"\"\"replacement\"\"\" }");
        const auto binary = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), binaryCommand, true)));
        const auto& binaryExisting = FindOperation(binary, "Raw.bin")
            .at("existingContent");
        const auto expectedBinaryHash = hasher.Compute(std::as_bytes(std::span(
            binaryBytes.data(), binaryBytes.size()))).ToHex();
        Tests::Require(binaryExisting.at("availability") == "available" &&
            binaryExisting.at("sizeBytes") == binaryBytes.size() &&
            binaryExisting.at("blake3") == expectedBinaryHash &&
            binaryExisting.at("payloadOmitted") == true,
            "binary existing-file summaries should hash exact raw bytes without UTF-8 conversion");

        const auto replacementCommand = WriteCommand(workspace.Path(),
            "generate { file(Target.txt) = \"\"\"replacement\"\"\" }");
        const auto replacement = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), replacementCommand)));
        const auto& replacementPlan = replacement.at("plan");
        Tests::Require(replacementPlan.at("operationApprovalRequired") == true &&
            FindOperation(replacement, "Target.txt").at("approvalRequired") == true &&
            FindOperation(replacement, "Target.txt").at("approvalScope") == "operation",
            "replacement plans should require both overall and per-operation approval");

        const auto removalCommand = WriteCommand(workspace.Path(),
            "generate { remove file(Target.txt) }");
        const auto removal = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), removalCommand)));
        Tests::Require(removal.at("plan").at("operationApprovalRequired") == true &&
            FindOperation(removal, "Target.txt").at("type") == "remove_file" &&
            FindOperation(removal, "Target.txt").at("approvalScope") == "operation",
            "removal plans should require explicit operation approval");

        const auto conflictCommand = WriteCommand(workspace.Path(),
            "generate { branch(Target.txt) { file(child.txt) } }");
        const auto conflict = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), conflictCommand)));
        Tests::Require(conflict.at("plan").at("valid") == false &&
            conflict.at("plan").at("readyForApproval") == false &&
            conflict.at("plan").at("blockingConflicts") > 0 &&
            conflict.at("plan").at("fingerprint").is_string(),
            "a filesystem type conflict should be fingerprinted and blocked from approval");
        Tests::Require(ReadAll(workspace.Path() / "Target.txt") == "changed",
            "all dry-run inspections must preserve existing file bytes");

        TemporaryDirectory linkWorkspace;
        TemporaryDirectory linkTarget;
        std::error_code linkError;
        std::filesystem::create_directory_symlink(
            linkTarget.Path(), linkWorkspace.Path() / "Linked", linkError);
        if (!linkError)
        {
            const auto linkCommand = WriteCommand(linkWorkspace.Path(),
                "generate { branch(Linked) { file(escape.txt) } }");
            const auto linked = ParseJsonOutput(Run(DryRunFileCommand(
                linkWorkspace.Path(), linkCommand)));
            Tests::Require(linked.at("plan").at("valid") == false &&
                FindOperation(linked, "Linked").at("destinationState") ==
                    "prohibited_entry",
                "dry-run should classify symlinks as prohibited and block execution");
            Tests::Require(!std::filesystem::exists(linkTarget.Path() / "escape.txt"),
                "a prohibited symlink destination must not be traversed");
        }
    }

    void TestDelegatedEditReviewEvidence()
    {
        using Status = CLI::DelegatedEditReviewStatus;
        TemporaryDirectory workspace;
        const auto original = std::string("before anchor\n");
        WriteAll(workspace.Path() / "Target.cpp", original);
        const auto command = WriteCommand(workspace.Path(),
            "generate { edit file(Target.cpp) expect blake3 = \"" +
            RawFingerprint(original) +
            "\" { replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } }");
        const auto run = Run(DryRunFileCommand(workspace.Path(), command, true));
        const auto parsed = CLI::ParseDelegatedEditReview(run.Output);
        Tests::Require(run.Result.Succeeded() && parsed.Status == Status::Ready &&
            parsed.Review.OrderedTargets.size() == 1 &&
            parsed.Review.OrderedTargets[0].Path == "Target.cpp" &&
            parsed.Review.OrderedTargets[0].OriginalBlake3 == RawFingerprint(original) &&
            parsed.Review.OrderedTargets[0].ProposedBlake3 == RawFingerprint("before changed\n"),
            "actual compact CLI review must yield the exact ordered target identities");
        Tests::Require(CLI::CompareDelegatedEditReviews(parsed.Review, parsed.Review) == Status::Ready,
            "identical evidence must match");
        auto changed = parsed.Review;
        changed.PlanBlake3 = std::string(64, 'a');
        Tests::Require(CLI::CompareDelegatedEditReviews(parsed.Review, changed) == Status::Mismatch,
            "changed plan identity must not match");
        changed = parsed.Review;
        changed.OrderedTargets[0].ProposedBlake3 = std::string(64, 'b');
        Tests::Require(CLI::CompareDelegatedEditReviews(parsed.Review, changed) == Status::Mismatch,
            "changed target identity must not match");
        const auto actual = ParseJsonOutput(run);
        const auto rejects = [&](auto change, Status status) {
            auto json = actual;
            change(json);
            const auto result = CLI::ParseDelegatedEditReview(json.dump());
            Tests::Require(result.Status == status && result.Review.OrderedTargets.empty(),
                "invalid review must return no partial evidence");
        };
        rejects([](auto& j){ j["workspaceChanged"] = true; }, Status::InvalidReport);
        rejects([](auto& j){ j["plan"]["summaryOnly"] = false; }, Status::InvalidReport);
        rejects([](auto& j){ j["summary"]["completed"] = 1; }, Status::InvalidReport);
        rejects([](auto& j){ j["operations"][0]["type"] = "remove_file"; }, Status::UnsupportedOperation);
        rejects([](auto& j){ j["operations"][0]["path"] = "../escape"; }, Status::InvalidIdentity);
        rejects([](auto& j){ j["plan"]["fingerprint"] = std::string(64, '0'); }, Status::InvalidIdentity);
        rejects([](auto& j){ j["operations"][0]["edit"]["proposedBlake3"] = std::string(64, 'c'); }, Status::InvalidReport);
        rejects([](auto& j){
            auto item = j["operations"][0];
            item["id"] = 2;
            item["path"] = "TARGET.cpp";
            j["operations"].push_back(item);
            j["summary"]["planned"] = 2;
            j["summary"]["notExecuted"] = 2;
        }, Status::InvalidIdentity);
        rejects([](auto& j){
            auto& ops = j["operations"];
            const auto item = ops[0];
            for (int i = 0; i < 32; ++i) ops.push_back(item);
        }, Status::LimitExceeded);
        Tests::Require(CLI::ParseDelegatedEditReview("{\"schemaVersion\":1,\"schemaVersion\":1}").Status ==
            Status::InvalidReport, "duplicate JSON keys must be rejected");
        Tests::Require(CLI::ParseDelegatedEditReview(std::string(
            CLI::MaximumDelegatedReviewBytes + 1, ' ')).Status == Status::LimitExceeded,
            "oversized evidence must be rejected before parsing");
        Tests::Require(ReadAll(workspace.Path() / "Target.cpp") == original,
            "evidence validation must be read-only");
    }

    void TestDelegatedEditExecution()
    {
#ifdef _WIN32
        using Status = CLI::DelegatedAuthorityStatus;
        using namespace Infrastructure::Generation;
        TemporaryDirectory workspace;
        TemporaryDirectory proposals;
        const auto root = std::filesystem::canonical(workspace.Path());
        const auto journal = root / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(journal);
        const auto target = root / "Target.cpp";
        const auto second = root / "zsrc" / "Other.cpp";
        std::filesystem::create_directories(second.parent_path());
        // Separate literals keep the hexadecimal escape from absorbing 'b'.
        const std::string original = std::string("\xef\xbb\xbf", 3) + "before anchor\r\n";
        const std::string proposed = std::string("\xef\xbb\xbf", 3) + "before changed\r\n";
        WriteAll(target, original);
        WriteAll(second, "anchor\n");
        const std::string bytes = "generate { edit file(Target.cpp) expect blake3 = \"" +
            RawFingerprint(original) +
            "\" { replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } "
            "edit file(\"zsrc/Other.cpp\") expect blake3 = \"" + RawFingerprint("anchor\n") +
            "\" { replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } }";
        const auto command = WriteCommand(proposals.Path(), bytes);
        const auto dry = Run(DryRunFileCommand(root, command, true));
        const auto review = CLI::ParseDelegatedEditReview(dry.Output);
        Tests::Require(review.Status == CLI::DelegatedEditReviewStatus::Ready,
            "delegated fixture requires a real compact dry-run");
        // Prepare exact guarded edit headers, then complete their bodies
        // and prove that the ordinary guarded review has identical evidence.
        auto prepareArgs = InspectionCommand("edit-prepare", root);
        prepareArgs.insert(prepareArgs.end(), {"--path", "Target.cpp", "--path", "zsrc/Other.cpp"});
        const auto preparationRun = Run(prepareArgs);
        const auto preparation = ParseJsonOutput(preparationRun);
        Tests::Require(preparationRun.Result.Succeeded() &&
            preparation.at("preparationFormat") == "edit-headers-v1" &&
            preparation.at("requiresEditBody") == true &&
            preparation.at("workspaceChanged") == false &&
            preparation.at("inspection").at("complete") == true &&
            preparation.at("headers").size() == 2 &&
            preparation.at("headers")[0].at("originalBlake3") == RawFingerprint(original) &&
            preparation.at("headers")[1].at("originalBlake3") == RawFingerprint("anchor\n"),
            "prepare must produce exact raw fingerprints for existing edit targets");
        std::string generated = "generate { ";
        for (const auto& header : preparation.at("headers"))
            generated += header.at("header").get<std::string>() +
                " replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } ";
        generated += "}";
        const auto generatedFile = WriteCommand(proposals.Path(), generated);
        const auto generatedReview = CLI::ParseDelegatedEditReview(
            Run(DryRunFileCommand(root, generatedFile, true)).Output);
        Tests::Require(generatedReview.Status == CLI::DelegatedEditReviewStatus::Ready &&
            generatedReview.Review == review.Review,
            "generated headers must round-trip identical guarded review evidence");
        Tests::Require(Run(prepareArgs).Output == preparationRun.Output,
            "unchanged source preparation must be deterministic");
        const auto rejectPreparation = [&](std::vector<std::string> args, const char* code) {
            const auto denied = ParseJsonOutput(Run(args));
            Tests::Require(denied.at("exitCode") != 0 &&
                denied.at("workspaceChanged") == false &&
                !denied.contains("headers") &&
                denied.at("inspection").at("complete") == false &&
                FindDiagnostic(denied, code).at("severity") == "error",
                "failed preparation must emit no partial edit headers");
        };
        auto unsafe = prepareArgs;
        unsafe.insert(unsafe.end(), {"--path", "../outside.cpp"});
        rejectPreparation(unsafe, "EDIT_PREPARE_INVALID_PATH");
        auto duplicate = prepareArgs;
        duplicate.insert(duplicate.end(), {"--path", "target.cpp"});
        rejectPreparation(duplicate, "EDIT_PREPARE_INVALID_PATH");
        auto reserved = prepareArgs;
        reserved.insert(reserved.end(), {"--path", ".bootstrapforge/journals/record.bfjournal"});
        rejectPreparation(reserved, "EDIT_PREPARE_INVALID_PATH");
        auto missingPreparation = prepareArgs;
        missingPreparation.insert(missingPreparation.end(), {"--path", "missing.cpp"});
        rejectPreparation(missingPreparation, "EDIT_PREPARE_SOURCE_UNAVAILABLE");
        auto bounded = prepareArgs;
        bounded.insert(bounded.end(), {"--max-total-bytes", "4"});
        rejectPreparation(bounded, "EDIT_PREPARE_SOURCE_UNAVAILABLE");
        const auto binaryPath = root / "binary.cpp";
        WriteAll(binaryPath, std::string("a\0b", 3));
        auto binary = prepareArgs;
        binary.insert(binary.end(), {"--path", "binary.cpp"});
        rejectPreparation(binary, "EDIT_PREPARE_UNSUPPORTED_SOURCE");
        std::filesystem::remove(binaryPath);
        // A changed file never updates a retained preparation; the old
        // generated command must fail its source-fingerprint precondition.
        WriteAll(second, "different anchor\n");
        const auto stalePreparation = Run(DryRunFileCommand(root, generatedFile, true));
        Tests::Require(CLI::ParseDelegatedEditReview(stalePreparation.Output).Status !=
            CLI::DelegatedEditReviewStatus::Ready,
            "retained prepared header must reject a changed source");
        WriteAll(second, "anchor\n");
        // A single read-only invocation returns a wire-ready template.
        const auto handoffCommand = WriteCommand(proposals.Path(),
            std::string("\xef\xbb\xbf", 3) + bytes);
        const auto raw = ReadAll(handoffCommand);
        auto handoffArgs = DryRunFileCommand(root, handoffCommand, false);
        handoffArgs.push_back("--agent-handoff");
        const auto handoffRun = Run(handoffArgs);
        const auto handoff = ParseJsonOutput(handoffRun);
        Tests::Require(handoffRun.Result.Succeeded() &&
            handoff.at("workspaceChanged") == false &&
            handoff.at("plan").at("summaryOnly") == true &&
            handoff.at("agentHandoff").at("requestId").is_null() &&
            handoff.at("agentHandoff").at("workspaceAlias").is_null(),
            "handoff is read-only and must not assign identity");
        auto wire = handoff.at("agentHandoff");
        wire["requestId"] = "1234567890abcdef1234567890abcdef";
        wire["workspaceAlias"] = "forge";
        const auto decoded = CLI::DecodeAgentEditRequest(wire.dump());
        Tests::Require(decoded.Status == CLI::AgentRequestDecodeStatus::Ready &&
            decoded.Request && decoded.Request->ProposalBytes == raw &&
            decoded.Request->ExpectedProposalBlake3 == RawFingerprint(raw) &&
            decoded.Request->ExpectedReview == review.Review,
            "handoff must round-trip exact raw bytes and deterministic review");
        Tests::Require(Run(handoffArgs).Output == handoffRun.Output,
            "identical handoffs must be deterministic");
        // AGX-01a: one fresh dry run compares a retained exact handoff,
        // without turning retained evidence into approval.
        const auto reviewPath = proposals.Path() / "retained-review.json";
        WriteAll(reviewPath, handoffRun.Output);
        auto compareArgs = handoffArgs;
        compareArgs.insert(compareArgs.end(), {"--compare-review", PathToUtf8(reviewPath)});
        const auto comparedRun = Run(compareArgs);
        const auto compared = ParseJsonOutput(comparedRun);
        Tests::Require(comparedRun.Result.Succeeded() &&
            compared.at("reviewComparison").at("matched") == true &&
            compared.at("reviewComparison").at("requiresFreshApproval") == true &&
            compared.at("approvalRequired") == true &&
            compared.at("workspaceChanged") == false &&
            compared.at("agentHandoff") == handoff.at("agentHandoff"),
            "fresh exact review comparison grants no approval");
        const auto refuseComparison = [&](std::string_view reason) {
            const auto refused = ParseJsonOutput(Run(compareArgs));
            Tests::Require(refused.at("exitCode") != 0 &&
                refused.at("reviewComparison").at("matched") == false &&
                refused.at("reviewComparison").at("reason") == std::string(reason) &&
                !refused.contains("agentHandoff") &&
                refused.at("workspaceChanged") == false &&
                refused.at("plan").at("readyForApproval") == false,
                "mismatched retained evidence cannot produce a handoff: " + refused.dump());
        };
        auto changedReview = handoff;
        changedReview["agentHandoff"]["proposalBlake3"] = std::string(64, 'a');
        WriteAll(reviewPath, changedReview.dump());
        refuseComparison("review_mismatch");
        changedReview = handoff;
        changedReview["agentHandoff"]["requestId"] = std::string(32, 'a');
        WriteAll(reviewPath, changedReview.dump());
        refuseComparison("review_mismatch");
        changedReview = handoff;
        changedReview["agentHandoff"]["proposal"] = raw + "\n";
        WriteAll(reviewPath, changedReview.dump());
        refuseComparison("review_mismatch");
        WriteAll(reviewPath, "{\"schemaVersion\":1,\"schemaVersion\":1}");
        refuseComparison("invalid_prior_report");
        WriteAll(reviewPath, std::string(1024u * 1024u + 1, 'x'));
        refuseComparison("invalid_prior_report");
        std::filesystem::remove(reviewPath);
        refuseComparison("prior_report_unavailable");
        auto noHandoff = DryRunFileCommand(root, handoffCommand, false);
        noHandoff.insert(noHandoff.end(), {"--compare-review", PathToUtf8(reviewPath)});
        Tests::Require(Run(noHandoff).Result.Code == CLI::CliExitCode::InvalidArguments &&
            Run({"apply", "--compare-review", PathToUtf8(reviewPath), "--json"}).Result.Code ==
                CLI::CliExitCode::InvalidArguments, "review comparison is dry-run only");
        const auto createCommand = WriteCommand(proposals.Path(),
            "generate { file(New.cpp) }");
        auto createArgs = DryRunFileCommand(root, createCommand, false);
        createArgs.push_back("--agent-handoff");
        const auto createRun = Run(createArgs);
        Tests::Require(!createRun.Result.Succeeded() &&
            !ParseJsonOutput(createRun).contains("agentHandoff") &&
            !std::filesystem::exists(root / "New.cpp"),
            "handoff refuses creation and returns no request");
        CLI::DelegatedEditRequest request{root, journal, "delegated.bfjournal",
            bytes, RawFingerprint(bytes), review.Review};
        int calls = 0;
        const auto untouched = [&] {
            Tests::Require(ReadAll(target) == original && ReadAll(second) == "anchor\n" &&
                std::filesystem::is_empty(journal), "refusal must have no filesystem effects");
        };
        const CLI::TrustedDelegatedEditApproval approve = [&](const auto& actualRoot,
            const auto& directory, const auto& scope, const auto& evidence) {
            ++calls;
            Tests::Require(actualRoot == root && directory == journal &&
                scope.ProposalBlake3 == request.ExpectedProposalBlake3 &&
                scope.Review == review.Review &&
                scope.JournalFileName == evidence.JournalFileName &&
                scope.WorkspaceIdentityBlake3 == evidence.WorkspaceIdentityBlake3 &&
                scope.JournalDirectoryIdentityBlake3 == evidence.JournalDirectoryIdentityBlake3 &&
                evidence.OrderedTargets.size() == 2,
                "trusted host must see exact pinned scope");
            for (std::size_t i = 0; i < evidence.OrderedTargets.size(); ++i)
            {
                const auto& item = evidence.OrderedTargets[i];
                const auto& reviewed = review.Review.OrderedTargets[i];
                const auto path = item.RelativePath.generic_string();
                Tests::Require(path == reviewed.Path, "pinned target order differs from review");
                const bool matches = path == "Target.cpp"
                    ? item.OriginalContent == original && item.ProposedContent == proposed
                    : path == "zsrc/Other.cpp" &&
                        item.OriginalContent == "anchor\n" && item.ProposedContent == "changed\n";
                Tests::Require(matches, "pinned target bytes differ from fixture");
            }
            untouched();
            return true;
        };
        CLI::DelegatedEditAuthority noApprover;
        const auto missing = CLI::ExecuteDelegatedEdit(request, noApprover, {});
        Tests::Require(!missing.NativeCallInvoked && calls == 0 &&
            missing.DiagnosticCode == "DELEGATED_TRUSTED_APPROVER_REQUIRED", "missing trusted host");
        auto tampered = request;
        tampered.ProposalBytes += " ";
        const auto mismatch = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(!mismatch.NativeCallInvoked && calls == 0 &&
            mismatch.DiagnosticCode == "DELEGATED_PROPOSAL_MISMATCH", "changed raw proposal");
        tampered = request;
        tampered.ExpectedReview.PlanBlake3 = std::string(64, 'a');
        const auto wrongPlan = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(!wrongPlan.NativeCallInvoked && calls == 0 &&
            wrongPlan.DiagnosticCode == "DELEGATED_REVIEW_MISMATCH", "changed reviewed plan");
        tampered = request;
        tampered.ExpectedReview.OrderedTargets[0].ProposedBlake3 = std::string(64, 'a');
        const auto wrongTarget = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(!wrongTarget.NativeCallInvoked && calls == 0 &&
            wrongTarget.DiagnosticCode == "DELEGATED_REVIEW_MISMATCH", "changed reviewed target");
        untouched();

        tampered = request;
        tampered.ProposalBytes =
            "generate { edit file(Target.cpp) { replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } }";
        tampered.ExpectedProposalBlake3 = RawFingerprint(tampered.ProposalBytes);
        const auto unguarded = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(!unguarded.NativeCallInvoked && calls == 0 &&
            unguarded.DiagnosticCode == "DELEGATED_GUARDED_EDITS_REQUIRED",
            "matching proposal bytes cannot replace mandatory source preconditions");
        tampered = request;
        tampered.ProposalBytes.assign(CLI::MaximumDelegatedProposalBytes + 1, ' ');
        const auto oversized = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(!oversized.NativeCallInvoked && calls == 0 &&
            oversized.DiagnosticCode == "DELEGATED_INVALID_REQUEST", "proposal size bound");
        tampered = request;
        tampered.JournalDirectory = proposals.Path();
        const auto outside = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(outside.Native && outside.Native->Stopped &&
            !outside.Native->JournalPublished && calls == 0 &&
            !std::filesystem::exists(proposals.Path() / request.JournalFileName),
            "journal outside workspace must be rejected before host approval");
        tampered = request;
        tampered.JournalFileName = "../outside.bfjournal";
        const auto invalidLeaf = CLI::ExecuteDelegatedEdit(tampered, noApprover, approve);
        Tests::Require(invalidLeaf.Native && invalidLeaf.Native->Stopped &&
            !invalidLeaf.Native->JournalPublished && calls == 0, "invalid journal leaf");
        untouched();

        CLI::DelegatedEditAuthority throwingAuthority;
        const auto throwing = CLI::ExecuteDelegatedEdit(request, throwingAuthority,
            [](const auto&, const auto&, const auto&, const auto&) -> bool {
                throw std::runtime_error("host failure");
            });
        Tests::Require(throwing.Native && throwing.Native->Stopped &&
            !throwing.Native->JournalPublished && throwing.AuthorityStatus == Status::Denied,
            "host exception must fail closed");
        untouched();

        // A previously occupied journal must never be replaced.
        const auto occupied = journal / request.JournalFileName;
        WriteAll(occupied, "sentinel");
        CLI::DelegatedEditAuthority collisionAuthority;
        const auto collision = CLI::ExecuteDelegatedEdit(request, collisionAuthority,
            [](const auto&, const auto&, const auto&, const auto&) { return true; });
        Tests::Require(collision.Native && collision.Native->Stopped &&
            !collision.Native->JournalPublished && !collision.Native->WorkspaceChanged &&
            ReadAll(occupied) == "sentinel" && ReadAll(target) == original &&
            ReadAll(second) == "anchor\n", "journal collision must not overwrite any bytes");
        std::filesystem::remove(occupied);
        untouched();

        CLI::DelegatedEditAuthority deniedAuthority;
        const auto denied = CLI::ExecuteDelegatedEdit(request, deniedAuthority,
            [](const auto&, const auto&, const auto&, const auto&) { return false; });
        Tests::Require(denied.Native && denied.Native->Stopped &&
            !denied.Native->JournalPublished && denied.AuthorityStatus == Status::Denied,
            "trusted host denial must stop before journal publication");
        untouched();

        CLI::DelegatedEditAuthority revokedAuthority;
        const auto revoked = CLI::ExecuteDelegatedEdit(request, revokedAuthority,
            [&](const auto&, const auto&, const auto&, const auto&) {
                revokedAuthority.Revoke(); return true;
            });
        Tests::Require(revoked.Native && !revoked.Native->JournalPublished &&
            revoked.AuthorityStatus == Status::Revoked, "revocation must stop native execution");
        untouched();

        WriteAll(second, "external anchor\n");
        const auto stale = CLI::ExecuteDelegatedEdit(request, noApprover, approve);
        Tests::Require(!stale.NativeCallInvoked && calls == 0 &&
            ReadAll(second) == "external anchor\n" && std::filesystem::is_empty(journal),
            "stale source must stop before trusted approval");
        WriteAll(second, "anchor\n");


        // A read must not cross a hard-link alias, even when the bytes and
        // the reviewed fingerprints are identical to the intended target.
        const auto external = proposals.Path() / "external.cpp";
        WriteAll(external, "anchor\n");
        std::filesystem::remove(second);
        std::filesystem::create_hard_link(external, second);
        const auto hardLinked = CLI::ExecuteDelegatedEdit(request, noApprover, approve);
        Tests::Require(!hardLinked.NativeCallInvoked && calls == 0 &&
            hardLinked.DiagnosticCode == "DELEGATED_PREVIEW_BLOCKED" &&
            ReadAll(external) == "anchor\n" && std::filesystem::is_empty(journal),
            "hard-linked source must be refused before native execution");
        std::filesystem::remove(second);
        WriteAll(second, "anchor\n");
        std::string observed, detail;
        Tests::Require(ReadPinnedEditSource(root, "Target.cpp", 4096, observed, detail) &&
            observed == original, "pinned reader preserves exact source bytes");
        Tests::Require(!ReadPinnedEditSource(root, "Target.cpp", 1, observed, detail) &&
            observed.empty(), "pinned reader rejects oversized source without returning bytes");
        WriteAll(journal / "private.txt", "private");
        Tests::Require(!ReadPinnedEditSource(root, ".bootstrapforge/journals/private.txt",
            4096, observed, detail) && observed.empty(),
            "reserved journal metadata must not be read through edit preview");
        std::filesystem::remove(journal / "private.txt");
        Tests::Require(!ReadPinnedEditSource(root, "../outside.cpp", 4096, observed, detail) &&
            observed.empty(), "parent traversal rejected");
        const HANDLE heldWriter = CreateFileW(target.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Tests::Require(heldWriter != INVALID_HANDLE_VALUE, "fixture writer handle");
        const bool unsafeRead = ReadPinnedEditSource(root, "Target.cpp", 4096, observed, detail);
        CloseHandle(heldWriter);
        Tests::Require(!unsafeRead && observed.empty(), "concurrent writer prevents pinned read");
        untouched();

        CLI::DelegatedEditAuthority accepted;
        const auto success = CLI::ExecuteDelegatedEdit(request, accepted, approve);
        Tests::Require(success.Native && success.Native->Completed &&
            success.Native->JournalVerified && success.Native->WorkspaceChanged &&
            !success.OutcomeUncertain && success.AuthorityStatus == Status::Authorized &&
            calls == 1 && ReadAll(target) == proposed && ReadAll(second) == "changed\n",
            "delegated host approval must execute exact changes");
        const auto inspection = RecoveryJournalStore{}.Inspect(root, journal, request.JournalFileName);
        Tests::Require(inspection.IsComplete() && inspection.Entries.size() == 2 &&
            inspection.JournalFingerprint == success.Native->JournalFingerprint &&
            inspection.Entries[0].State == RecoveryJournalEntryState::Proposed &&
            inspection.Entries[1].State == RecoveryJournalEntryState::Proposed,
            "independent native inspection must verify both proposed entries");

        // Restore only the disposable sources to isolate grant replay from stale-source rejection.
        WriteAll(target, original);
        WriteAll(second, "anchor\n");
        request.JournalFileName = "replay.bfjournal";
        const auto replay = CLI::ExecuteDelegatedEdit(request, accepted, approve);
        Tests::Require(replay.Native && !replay.Native->JournalPublished &&
            replay.AuthorityStatus == Status::AlreadyIssued && calls == 1 &&
            ReadAll(target) == original && ReadAll(second) == "anchor\n" &&
            !std::filesystem::exists(journal / request.JournalFileName),
            "consumed authority cannot approve another execution");
#endif
    }

    void TestAgentHostAdmission()
    {
#ifdef _WIN32
        using namespace CLI;
        using namespace Infrastructure::Generation;
        TemporaryDirectory workspace;
        TemporaryDirectory proposals;
        const auto root = std::filesystem::canonical(workspace.Path());
        const auto journal = root / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(journal);
        const auto target = root / "Target.cpp";
        const std::string original = "old anchor\n";
        const std::string proposed = "new anchor\n";
        WriteAll(target, original);
        const std::string bytes = "generate { edit file(Target.cpp) expect blake3 = \"" +
            RawFingerprint(original) +
            "\" { replace = \"\"\"old anchor\"\"\" with = \"\"\"new anchor\"\"\" } }";
        const auto command = WriteCommand(proposals.Path(), bytes);
        const auto review = ParseDelegatedEditReview(Run(DryRunFileCommand(root, command, true)).Output);
        Tests::Require(review.Status == DelegatedEditReviewStatus::Ready, "host fixture review");

        PinnedEditDirectories enrollment;
        Tests::Require(WithPinnedEditDirectories(root, journal, [&](const auto& observed) {
            enrollment = observed;
            return true;
        }), "owner enrollment must observe native directory identities");
        std::vector<AgentWorkspaceBinding> registry{
            {"forge", "rogue", root, journal, enrollment}};
        AgentHostRequest request{"1234567890abcdef1234567890abcdef", "forge",
            bytes, RawFingerprint(bytes), review.Review};
        std::vector<std::string> claimed;
        int claims = 0, approvals = 0, finishes = 0;
        bool storeAvailable = true, outcomeAvailable = true;
        AgentHostOutcome last = AgentHostOutcome::NeedsInspection;
        // Test double only. Production requires a persistent owner-controlled ledger.
        AgentHostLedger ledger{
            [&](const AgentHostClaim& claim) {
                ++claims;
                if (!storeAvailable) return AgentHostClaimStatus::Unavailable;
                if (std::find(claimed.begin(), claimed.end(), claim.RequestId) != claimed.end())
                    return AgentHostClaimStatus::Existing;
                claimed.push_back(claim.RequestId);
                Tests::Require(claim.Principal == "rogue" && claim.WorkspaceAlias == "forge" &&
                    claim.ProposalBlake3 == RawFingerprint(bytes) &&
                    claim.WorkspaceIdentityBlake3 == enrollment.WorkspaceIdentityBlake3 &&
                    claim.JournalDirectoryIdentityBlake3 == enrollment.JournalDirectoryIdentityBlake3 &&
                    claim.JournalFileName == "agent-" + claim.RequestId + ".bfjournal",
                    "ledger must receive exact owner-enrolled scope");
                return AgentHostClaimStatus::Claimed;
            },
            [&](const AgentHostClaim&, AgentHostOutcome outcome,
                const DelegatedEditExecutionReport&) {
                ++finishes; last = outcome; return outcomeAvailable;
            }};
        const TrustedDelegatedEditApproval approve = [&](const auto& actualRoot,
            const auto& actualJournal, const auto& scope, const auto&) {
            ++approvals;
            Tests::Require(actualRoot == root && actualJournal == journal &&
                scope.Review == review.Review && !claimed.empty(),
                "trusted write approval must follow admission and request reservation");
            return true;
        };
        const auto run = [&](const auto& context, const auto& bindings, const auto& input) {
            return ExecuteAdmittedAgentEdit(context, bindings, input, ledger, approve);
        };
        const AuthenticatedAgentContext rogue{"rogue"};
        const auto denied = run(AuthenticatedAgentContext{"codex"}, registry, request);
        Tests::Require(!denied.Admitted && !denied.Execution && claims == 0 && approvals == 0,
            "unlisted principal must not enter source execution");
        auto invalid = request;
        invalid.WorkspaceAlias = "../forge";
        const auto badAlias = run(rogue, registry, invalid);
        Tests::Require(!badAlias.Admitted && claims == 0, "path-like alias rejected");
        invalid = request;
        invalid.RequestId = "not-a-valid-id";
        Tests::Require(!run(rogue, registry, invalid).Admitted && claims == 0,
            "invalid request identity rejected");
        auto ambiguous = registry;
        ambiguous.push_back(registry[0]);
        Tests::Require(!run(rogue, ambiguous, request).Admitted && claims == 0,
            "ambiguous owner configuration must fail closed");
        auto changed = registry;
        changed[0].Identity.WorkspaceIdentityBlake3[0] =
            changed[0].Identity.WorkspaceIdentityBlake3[0] == 'a' ? 'b' : 'a';
        const auto wrongIdentity = run(rogue, changed, request);
        Tests::Require(!wrongIdentity.Admitted && !wrongIdentity.Execution && claims == 0,
            "wrong enrolled physical identity must not reserve or execute");
        changed = registry;
        changed[0].JournalDirectory = proposals.Path();
        Tests::Require(!run(rogue, changed, request).Admitted && claims == 0,
            "external configured journal denied");
        storeAvailable = false;
        const auto unavailable = run(rogue, registry, request);
        Tests::Require(unavailable.Admitted && !unavailable.Claimed && !unavailable.Execution &&
            unavailable.NeedsInspection && approvals == 0 && finishes == 0 &&
            ReadAll(target) == original && std::filesystem::is_empty(journal),
            "unavailable ledger must stop before source execution");
        storeAvailable = true;
        const auto success = run(rogue, registry, request);
        Tests::Require(success.Admitted && success.Claimed && success.OutcomeRecorded &&
            !success.NeedsInspection && success.Execution && success.Execution->Native &&
            success.Execution->Native->Completed && last == AgentHostOutcome::Completed &&
            approvals == 1 && finishes == 1 && ReadAll(target) == proposed,
            "admitted owner-authorized operation must complete and record outcome");
        const auto actualJournal = "agent-" + request.RequestId + ".bfjournal";
        Tests::Require(RecoveryJournalStore{}.Inspect(root, journal, actualJournal).IsComplete(),
            "host result must retain independently inspectable journal");
        WriteAll(target, original);
        const auto replay = run(rogue, registry, request);
        Tests::Require(replay.Admitted && !replay.Claimed && !replay.Execution &&
            replay.DiagnosticCode == "HOST_REQUEST_REPLAY" && approvals == 1 &&
            ReadAll(target) == original, "existing request must not reach execution");
        request.RequestId = "2234567890abcdef1234567890abcdef";
        outcomeAvailable = false;
        const auto uncertain = run(rogue, registry, request);
        Tests::Require(uncertain.Claimed && !uncertain.OutcomeRecorded &&
            uncertain.NeedsInspection && uncertain.Execution && uncertain.Execution->Native &&
            uncertain.Execution->Native->Completed && approvals == 2 &&
            uncertain.DiagnosticCode == "HOST_OUTCOME_NOT_RECORDED",
            "failed outcome recording must retain actual execution and signal inspection");
        WriteAll(target, original);
        const auto retry = run(rogue, registry, request);
        Tests::Require(!retry.Execution && retry.DiagnosticCode == "HOST_REQUEST_REPLAY" &&
            approvals == 2 && ReadAll(target) == original, "unrecorded outcome cannot replay");

        const auto ledgerRoot = std::filesystem::canonical(proposals.Path());
        const auto records = ledgerRoot / "records";
        std::filesystem::create_directory(records);
        AgentLedgerBinding binding{ledgerRoot, records, {}};
        Tests::Require(WithPinnedEditDirectories(ledgerRoot, records, [&](const auto& observed) {
            binding.Identity = observed; return true;
        }), "persistent host ledger enrollment");
        request.RequestId = "3234567890abcdef1234567890abcdef";
        const auto persisted = ExecuteAdmittedAgentEdit(rogue, registry, request,
            MakePersistentAgentLedger(binding), approve);
        Tests::Require(persisted.Claimed && persisted.OutcomeRecorded &&
            !persisted.NeedsInspection && persisted.Execution && persisted.Execution->Native &&
            persisted.Execution->Native->Completed && ReadAll(target) == proposed &&
            approvals == 3, "persistent host ledger must record actual admitted edit");
        const auto claimBytes = ReadAll(records / (request.RequestId + ".claim"));
        const auto outcomeBytes = ReadAll(records / (request.RequestId + ".outcome"));
        Tests::Require(claimBytes.find(request.ExpectedProposalBlake3) != std::string::npos &&
            outcomeBytes.find(persisted.Execution->Native->JournalFingerprint) != std::string::npos,
            "persistent host records must bind actual proposal and journal");
        const auto retainedOutcome = InspectPersistentAgentRequest(binding, request.RequestId);
        Tests::Require(retainedOutcome.State == AgentLedgerInspectionState::Completed &&
            retainedOutcome.Claim && retainedOutcome.Claim->ProposalBlake3 == request.ExpectedProposalBlake3 &&
            retainedOutcome.JournalBlake3 == persisted.Execution->Native->JournalFingerprint &&
            retainedOutcome.WorkspaceChanged && retainedOutcome.JournalVerified,
            "owner inspection must classify actual retained completed operation");
        WriteAll(target, original);
        const auto durableReplay = ExecuteAdmittedAgentEdit(rogue, registry, request,
            MakePersistentAgentLedger(binding), approve);
        Tests::Require(!durableReplay.Execution &&
            durableReplay.DiagnosticCode == "HOST_REQUEST_REPLAY" && approvals == 3 &&
            ReadAll(target) == original, "reconstructed persistent backend must refuse replay");

        // Exercise the actual Windows IPC boundary against this disposable
        // workspace and persistent ledger. No production endpoint is started.
        HANDLE token = nullptr;
        Tests::Require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) != FALSE,
            "fixture process token");
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<std::byte> tokenBytes(size);
        const bool tokenRead = GetTokenInformation(token, TokenUser, tokenBytes.data(), size, &size) != FALSE;
        CloseHandle(token);
        Tests::Require(tokenRead, "fixture user SID");
        LPWSTR sidText = nullptr;
        Tests::Require(ConvertSidToStringSidW(
            reinterpret_cast<const TOKEN_USER*>(tokenBytes.data())->User.Sid, &sidText) != FALSE,
            "fixture SID conversion");
        const std::wstring sid(sidText);
        LocalFree(sidText);
        using PipeStatus = AgentLocalPipeStatus;
        using Json = nlohmann::json;
        unsigned sequence = 0;
        auto exchange = [&](const std::string& message, DWORD impersonation,
            const std::string& principal = "rogue") {
            const auto suffix = "test-" + std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(GetTickCount64()) + "-" + std::to_string(++sequence);
            const std::wstring pipeName = L"\\\\.\\pipe\\BootstrapForge.Agent." +
                std::wstring(suffix.begin(), suffix.end());
            PipeStatus status = PipeStatus::Unavailable;
            const auto persistent = MakePersistentAgentLedger(binding);
            std::jthread server([&] {
                status = ServeOneAgentLocalPipe({suffix, sid, principal}, registry, persistent, approve);
            });
            HANDLE client = INVALID_HANDLE_VALUE;
            for (unsigned attempt = 0; attempt < 100; ++attempt)
            {
                client = CreateFileW(pipeName.c_str(), FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
                    0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | impersonation, nullptr);
                if (client != INVALID_HANDLE_VALUE) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (client == INVALID_HANDLE_VALUE)
            {
                server.join();
                throw std::runtime_error("fixture cannot connect to protected local pipe");
            }
            DWORD sent = 0, received = 0;
            std::array<char, 4096> response{};
            const bool written = WriteFile(client, message.data(), static_cast<DWORD>(message.size()),
                &sent, nullptr) != FALSE && sent == message.size();
            const bool read = written && ReadFile(client, response.data(),
                static_cast<DWORD>(response.size()), &received, nullptr) != FALSE;
            CloseHandle(client);
            server.join();
            Tests::Require(written, "fixture message write failed");
            return std::pair{status, read ? std::string(response.data(), received) : std::string{}};
        };
        Json targets = Json::array();
        for (const auto& item : request.ExpectedReview.OrderedTargets)
            targets.push_back({{"path", item.Path}, {"originalBlake3", item.OriginalBlake3},
                {"proposedBlake3", item.ProposedBlake3}});
        const std::string pipeId = "4234567890abcdef1234567890abcdef";
        Json message{{"schemaVersion", 1}, {"operation", "edit"}, {"requestId", pipeId},
            {"workspaceAlias", "forge"}, {"proposal", bytes},
            {"proposalBlake3", RawFingerprint(bytes)},
            {"review", {{"planBlake3", request.ExpectedReview.PlanBlake3}, {"targets", targets}}}};
        auto injected = message;
        injected["principal"] = "rogue";
        const auto invalidPipe = exchange(injected.dump(), SECURITY_IDENTIFICATION);
        Tests::Require(invalidPipe.first == PipeStatus::Responded &&
            Json::parse(invalidPipe.second).at("status") == "invalid_request" &&
            approvals == 3 && !std::filesystem::exists(records / (pipeId + ".claim")),
            "wire-supplied authentication rejected before claim");
        const auto anonymous = exchange(message.dump(), SECURITY_ANONYMOUS);
        Tests::Require(anonymous.first == PipeStatus::PeerDenied && anonymous.second.empty() &&
            approvals == 3 && !std::filesystem::exists(records / (pipeId + ".claim")),
            "anonymous pipe peer must not enter execution");
        const auto deniedPipe = exchange(message.dump(), SECURITY_IDENTIFICATION, "codex");
        Tests::Require(deniedPipe.first == PipeStatus::Responded &&
            Json::parse(deniedPipe.second).at("status") == "admission_denied" &&
            approvals == 3 && !std::filesystem::exists(records / (pipeId + ".claim")),
            "host mapping rather than message determines principal");
        // The trusted client retains a process handle supplied by its launcher.
        // Use a real query/synchronize handle, not the current-process pseudo handle.
        HANDLE serverProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
            FALSE, GetCurrentProcessId());
        Tests::Require(serverProcess != nullptr, "fixture server process handle");
        using ClientStatus = AgentLocalClientStatus;
        auto verifiedExchange = [&](HANDLE expectedProcess) {
            const auto suffix = "verified-" + std::to_string(GetCurrentProcessId()) + "-" +
                std::to_string(GetTickCount64()) + "-" + std::to_string(++sequence);
            PipeStatus status = PipeStatus::Unavailable;
            const auto persistent = MakePersistentAgentLedger(binding);
            std::jthread server([&] {
                status = ServeOneAgentLocalPipe({suffix, sid, "rogue"}, registry, persistent, approve);
            });
            AgentLocalClientResult client;
            for (unsigned attempt = 0; attempt < 100; ++attempt)
            {
                client = ExchangeAgentLocalPipe(suffix, message.dump(), expectedProcess);
                if (client.Status != ClientStatus::Unavailable) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            server.join();
            return std::pair{status, std::move(client)};
        };

        // A suspended instance of this test binary has a different live
        // process identity. No test code executes in the child.
        std::wstring executable(32768, L'\0');
        const DWORD executableSize = GetModuleFileNameW(nullptr, executable.data(),
            static_cast<DWORD>(executable.size()));
        Tests::Require(executableSize > 0 && executableSize < executable.size(),
            "fixture executable path");
        executable.resize(executableSize);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        Tests::Require(CreateProcessW(executable.c_str(), nullptr, nullptr, nullptr,
            FALSE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &child) != FALSE,
            "fixture alternate process identity");
        const auto wrongServer = verifiedExchange(child.hProcess);
        TerminateProcess(child.hProcess, 0);
        WaitForSingleObject(child.hProcess, 5000);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        Tests::Require(wrongServer.second.Status == ClientStatus::ServerIdentityDenied &&
            wrongServer.second.Response.empty() &&
            wrongServer.first == PipeStatus::TransportFailure &&
            approvals == 3 && !std::filesystem::exists(records / (pipeId + ".claim")),
            "wrong live server identity must be refused before sending request");
        const auto missingServer = ExchangeAgentLocalPipe("unused", message.dump(), nullptr);
        Tests::Require(missingServer.Status == ClientStatus::ServerIdentityDenied,
            "missing trusted process handle");
        const auto verified = verifiedExchange(serverProcess);
        CloseHandle(serverProcess);
        const auto acceptedPipe = std::pair{verified.first, verified.second.Response};
        Tests::Require(verified.second.Status == ClientStatus::Responded,
            "verified client must receive a response");
        Tests::Require(acceptedPipe.first == PipeStatus::Responded &&
            Json::parse(acceptedPipe.second).at("status") == "completed" &&
            approvals == 4 && ReadAll(target) == proposed &&
            std::filesystem::exists(records / (pipeId + ".outcome")),
            "authenticated pipe must execute and record exact reviewed change");
        const auto pipeInspection = RecoveryJournalStore{}.Inspect(root, journal,
            "agent-" + pipeId + ".bfjournal");
        Tests::Require(pipeInspection.IsComplete() &&
            Json::parse(acceptedPipe.second).at("journalBlake3") ==
                pipeInspection.JournalFingerprint,
            "pipe response must bind independently verified journal");
        WriteAll(target, original);
        const auto repeatedPipe = exchange(message.dump(), SECURITY_IDENTIFICATION);
        Tests::Require(repeatedPipe.first == PipeStatus::Responded &&
            Json::parse(repeatedPipe.second).at("status") == "replay_rejected" &&
            approvals == 4 && ReadAll(target) == original,
            "new connection cannot replay prior persisted request");
#endif
    }

    void TestExpectedSourceFingerprintPrecondition()
    {
        TemporaryDirectory workspace;
        const auto target = workspace.Path() / "Target.cpp";
        const std::string bom("\xef\xbb\xbf", 3);
        const std::string original = bom + "before anchor\r\n";
        WriteAll(target, original);
        const std::string expected = RawFingerprint(original);
        const std::string guardedCommand =
            "generate { edit file(Target.cpp) expect blake3 = \"" + expected +
            "\" { replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } }";
        const auto guardedFile = WriteCommand(workspace.Path(), guardedCommand);

        const auto fullRun = Run(DryRunFileCommand(workspace.Path(), guardedFile));
        const auto full = ParseJsonOutput(fullRun);
        const std::string guardedIdentity =
            full.at("plan").at("fingerprint").get<std::string>();
        Tests::Require(fullRun.Result.Code == CLI::CliExitCode::Success &&
            full.at("schemaVersion") == 1 &&
            full.at("plan").at("formatVersion") == 3 &&
            full.at("plan").at("valid") == true &&
            full.at("plan").at("readyForApproval") == true,
            "a matching raw-byte BLAKE3 precondition should produce a ready edit preview");

        const auto compact = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), guardedFile, true)));
        Tests::Require(compact.at("plan").at("fingerprint") == guardedIdentity &&
            compact.at("plan").at("summaryOnly") == true,
            "full and compact guarded plans should have the same identity");

        const std::string unguardedCommand =
            "generate { edit file(Target.cpp) { replace = \"\"\"anchor\"\"\" "
            "with = \"\"\"changed\"\"\" } }";
        const auto unguardedFile = WriteCommand(workspace.Path(), unguardedCommand);
        const auto unguarded = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), unguardedFile)));
        Tests::Require(unguarded.at("plan").at("valid") == true &&
            unguarded.at("plan").at("fingerprint") != guardedIdentity,
            "legacy edit syntax should remain valid and the precondition should affect plan identity");

        const std::string changed = bom + "other anchor\r\n";
        WriteAll(target, changed);
        WriteAll(guardedFile, guardedCommand);
        const auto mismatchRun = Run(DryRunFileCommand(workspace.Path(), guardedFile));
        const auto mismatch = ParseJsonOutput(mismatchRun);
        const auto& mismatchPlan = mismatch.at("plan");
        const auto& operation = mismatch.at("operations").at(0);
        const auto& diagnostic = mismatch.at("diagnostics").at(0);
        Tests::Require(mismatchRun.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            mismatchPlan.at("valid") == false &&
            mismatchPlan.at("readyForApproval") == false &&
            mismatchPlan.at("blockingConflicts") == 1 &&
            operation.at("status") == "blocked" &&
            operation.at("proposedContent").at("availability") == "unavailable" &&
            diagnostic.at("code") == "SOURCE_FINGERPRINT_MISMATCH" &&
            !diagnostic.contains("editDeclarationId") &&
            diagnostic.at("expectedFingerprint") == expected &&
            diagnostic.at("observedFingerprint") == RawFingerprint(changed) &&
            ReadAll(target) == changed,
            "changed bytes with a still-matching anchor should fail before matching or approval and preserve the file");

        const std::string malformedCommand =
            "generate { edit file(Target.cpp) expect blake3 = \"" +
            std::string(64, 'g') +
            "\" { replace = \"\"\"anchor\"\"\" with = \"\"\"changed\"\"\" } }";
        const auto malformedFile = WriteCommand(workspace.Path(), malformedCommand);
        const auto malformedRun = Run(DryRunFileCommand(
            workspace.Path(), malformedFile));
        const auto malformed = ParseJsonOutput(malformedRun);
        Tests::Require(malformedRun.Result.Code == CLI::CliExitCode::CommandParsingFailure &&
            malformed.at("diagnostics").at(0).at("code") ==
                "INVALID_EXPECTED_SOURCE_FINGERPRINT" &&
            malformed.at("plan").at("readyForApproval") == false &&
            ReadAll(target) == changed,
            "non-hex preconditions should fail strict parsing without changing the target");
    }

    void TestExpectedPlanFingerprintApplyGuard()
    {
        const auto addExpectedFingerprint = [](
            std::vector<std::string> arguments,
            std::string_view fingerprint)
        {
            arguments.emplace_back("--expect-plan-blake3");
            arguments.emplace_back(fingerprint);
            return arguments;
        };

        TemporaryDirectory approvalWorkspace;
        const auto approvalTarget = approvalWorkspace.Path() / "Target.txt";
        WriteAll(approvalTarget, "original bytes\n");
        const auto approvalCommand = WriteCommand(approvalWorkspace.Path(),
            "generate { file(Target.txt) = \"\"\"replacement bytes\"\"\" }");
        const auto approvalDryRun = ParseJsonOutput(Run(DryRunFileCommand(
            approvalWorkspace.Path(), approvalCommand)));
        const std::string expected = approvalDryRun.at("plan").at("fingerprint")
            .get<std::string>();
        std::string uppercaseExpected = expected;
        for (char& character : uppercaseExpected)
        {
            if (character >= 'a' && character <= 'f')
            {
                character = static_cast<char>(character - 'a' + 'A');
            }
        }
        const auto matchingApply = addExpectedFingerprint(JsonFileCommand(
            "apply", approvalWorkspace.Path(), approvalCommand), uppercaseExpected);

        const auto noninteractive = Run(matchingApply);
        const auto noninteractiveJson = ParseJsonOutput(noninteractive);
        Tests::Require(noninteractive.Result.Code == CLI::CliExitCode::ApprovalRequired &&
            noninteractiveJson.at("approvalRequired") == true &&
            ReadAll(approvalTarget) == "original bytes\n",
            "a matching uppercase plan identity must still require overall interactive approval");

        const auto operationDenied = Run(matchingApply, "y\nn\n", true);
        Tests::Require(operationDenied.Result.Code == CLI::CliExitCode::ApprovalDenied &&
            operationDenied.Error.find("Apply ") != std::string::npos &&
            operationDenied.Error.find("Replace this file?") != std::string::npos &&
            ReadAll(approvalTarget) == "original bytes\n",
            "a matching plan must still require separate replacement approval after overall approval");

        const auto approved = Run(matchingApply, "y\ny\n", true);
        const auto approvedJson = ParseJsonOutput(approved);
        Tests::Require(approved.Result.Code == CLI::CliExitCode::Success &&
            approvedJson.at("workspaceChanged") == true &&
            ReadAll(approvalTarget) == "replacement bytes",
            "matching reviewed identity plus both approvals should apply the plan");

        TemporaryDirectory staleWorkspace;
        const auto staleTarget = staleWorkspace.Path() / "Target.txt";
        WriteAll(staleTarget, "before preview");
        const auto staleCommand = WriteCommand(staleWorkspace.Path(),
            "generate { file(Target.txt) = \"\"\"replacement\"\"\" }");
        const auto staleIdentity = ParseJsonOutput(Run(DryRunFileCommand(
            staleWorkspace.Path(), staleCommand))).at("plan").at("fingerprint")
            .get<std::string>();
        MutatingInputBuffer staleInput("y\ny\n", [&]
        {
            WriteAll(staleTarget, "changed after preview");
        });
        std::istream staleInputStream(&staleInput);
        std::ostringstream staleOutput;
        std::ostringstream staleError;
        const auto staleResult = CLI::CliApplication{}.Run(
            addExpectedFingerprint(JsonFileCommand(
                "apply", staleWorkspace.Path(), staleCommand), staleIdentity),
            staleInputStream, staleOutput, staleError, true);
        const auto staleJson = nlohmann::json::parse(staleOutput.str());
        Tests::Require(staleResult.Code == CLI::CliExitCode::FilesystemFailure &&
            FindDiagnostic(staleJson, "DESTINATION_CHANGED_AFTER_PREVIEW").at("severity") == "error" &&
            staleJson.at("workspaceChanged") == false &&
            ReadAll(staleTarget) == "changed after preview",
            "a matching identity must retain executor stale-destination revalidation after approval begins");

        auto malformedArguments = JsonFileCommand(
            "apply", approvalWorkspace.Path(), approvalCommand);
        malformedArguments = addExpectedFingerprint(
            std::move(malformedArguments), std::string(63, 'a'));
        const auto malformed = Run(malformedArguments);
        Tests::Require(malformed.Result.Code == CLI::CliExitCode::InvalidArguments &&
            FindDiagnostic(ParseJsonOutput(malformed), "INVALID_ARGUMENTS").at("severity") == "error",
            "a malformed plan fingerprint must be rejected as invalid arguments");

        const auto nonHexArguments = addExpectedFingerprint(JsonFileCommand(
            "apply", approvalWorkspace.Path(), approvalCommand), std::string(64, 'g'));
        const auto nonHex = Run(nonHexArguments);
        Tests::Require(nonHex.Result.Code == CLI::CliExitCode::InvalidArguments,
            "a 64-character non-hex plan fingerprint must be rejected");

        auto duplicateArguments = addExpectedFingerprint(JsonFileCommand(
            "apply", approvalWorkspace.Path(), approvalCommand), expected);
        duplicateArguments.emplace_back("--expect-plan-blake3");
        duplicateArguments.emplace_back(expected);
        const auto duplicate = Run(duplicateArguments);
        Tests::Require(duplicate.Result.Code == CLI::CliExitCode::InvalidArguments,
            "the plan fingerprint option must reject duplicates");

        auto nonApplyArguments = addExpectedFingerprint(DryRunFileCommand(
            approvalWorkspace.Path(), approvalCommand), expected);
        const auto nonApply = Run(nonApplyArguments);
        Tests::Require(nonApply.Result.Code == CLI::CliExitCode::InvalidArguments,
            "the expected plan fingerprint option must be rejected outside apply");

        TemporaryDirectory sourceWorkspace;
        const auto sourceTarget = sourceWorkspace.Path() / "Target.cpp";
        WriteAll(sourceTarget, "prefix same anchor suffix\n");
        const auto sourceCommand = WriteCommand(sourceWorkspace.Path(),
            "generate { edit file(Target.cpp) { replace = \"\"\"same anchor\"\"\" "
            "with = \"\"\"new text\"\"\" } }");
        const auto sourceIdentity = ParseJsonOutput(Run(DryRunFileCommand(
            sourceWorkspace.Path(), sourceCommand))).at("plan").at("fingerprint")
            .get<std::string>();
        const std::string changedSource = "changed prefix same anchor suffix\n";
        WriteAll(sourceTarget, changedSource);
        const auto sourceMismatchArgs = addExpectedFingerprint(JsonFileCommand(
            "apply", sourceWorkspace.Path(), sourceCommand), sourceIdentity);
        const auto sourceMismatch = Run(sourceMismatchArgs, "y\ny\n", true);
        const auto sourceMismatchJson = ParseJsonOutput(sourceMismatch);
        const auto& sourceDiagnostic = FindDiagnostic(
            sourceMismatchJson, "PLAN_FINGERPRINT_MISMATCH");
        Tests::Require(sourceMismatch.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
            sourceDiagnostic.at("expectedFingerprint") == sourceIdentity &&
            sourceDiagnostic.at("observedFingerprint") != sourceIdentity &&
            sourceMismatchJson.at("workspaceChanged") == false &&
            sourceMismatch.Error.find("Apply ") == std::string::npos &&
            sourceMismatch.Error.find("Replace this file?") == std::string::npos &&
            ReadAll(sourceTarget) == changedSource,
            "changed source with the same edit anchor must fail before approval or mutation and report both identities");

        TemporaryDirectory operationWorkspace;
        const auto operationTarget = operationWorkspace.Path() / "Target.cpp";
        WriteAll(operationTarget, "prefix same anchor suffix\n");
        const auto operationCommand = WriteCommand(operationWorkspace.Path(),
            "generate { edit file(Target.cpp) { replace = \"\"\"same anchor\"\"\" "
            "with = \"\"\"first result\"\"\" } }");
        const auto operationIdentity = ParseJsonOutput(Run(DryRunFileCommand(
            operationWorkspace.Path(), operationCommand))).at("plan").at("fingerprint")
            .get<std::string>();
        WriteAll(operationCommand,
            "generate { edit file(Target.cpp) { replace = \"\"\"same anchor\"\"\" "
            "with = \"\"\"second result\"\"\" } }");
        const auto operationMismatchArgs = addExpectedFingerprint(JsonFileCommand(
            "apply", operationWorkspace.Path(), operationCommand), operationIdentity);
        const auto operationMismatch = Run(operationMismatchArgs, "y\ny\n", true);
        const auto operationMismatchJson = ParseJsonOutput(operationMismatch);
        const auto& operationDiagnostic = FindDiagnostic(
            operationMismatchJson, "PLAN_FINGERPRINT_MISMATCH");
        Tests::Require(operationMismatch.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
            operationDiagnostic.at("expectedFingerprint") == operationIdentity &&
            operationDiagnostic.at("observedFingerprint") != operationIdentity &&
            operationMismatch.Error.find("Apply ") == std::string::npos &&
            ReadAll(operationTarget) == "prefix same anchor suffix\n",
            "a changed edit operation with the same anchor must not apply against an earlier identity");

        TemporaryDirectory blockedWorkspace;
        WriteAll(blockedWorkspace.Path() / "Blocked", "file blocks directory");
        const auto blockedCommand = WriteCommand(blockedWorkspace.Path(),
            "generate { folder(Blocked) {} }");
        const auto blockedArguments = addExpectedFingerprint(JsonFileCommand(
            "apply", blockedWorkspace.Path(), blockedCommand), std::string(64, '0'));
        const auto blocked = Run(blockedArguments, "y\n", true);
        const auto blockedJson = ParseJsonOutput(blocked);
        FindDiagnostic(blockedJson, "FILE_DIRECTORY_CONFLICT");
        Tests::Require(blocked.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            blockedJson.at("diagnostics").dump().find("PLAN_FINGERPRINT_MISMATCH") ==
                std::string::npos &&
            ReadAll(blockedWorkspace.Path() / "Blocked") == "file blocks directory",
            "a blocked preview must preserve its original diagnostics and never compare into apply");
    }

    void TestJsonStructuredDiagnostics()
    {
        TemporaryDirectory workspace;
        const auto invalidArguments = ParseJsonOutput(Run({"unknown", "--json"}));
        FindDiagnostic(invalidArguments, "INVALID_ARGUMENTS");

        const auto malformedFile = WriteCommand(workspace.Path(),
            "generate { branch(Demo) {");
        const auto malformed = Run(JsonFileCommand(
            "validate", workspace.Path(), malformedFile));
        const auto malformedResult = ParseJsonOutput(malformed);
        Tests::Require(malformed.Result.Code == CLI::CliExitCode::CommandParsingFailure &&
            malformedResult.at("status") == "parsing_failure",
            "malformed syntax should map to the parsing status and exit code");
        const auto& syntax = FindDiagnostic(malformedResult, "COMMAND_SYNTAX_ERROR");
        Tests::Require(syntax.contains("line") && syntax.contains("column"),
            "parser diagnostics should include source line and column");

        const auto traversalFile = WriteCommand(workspace.Path(),
            "generate { branch(..) { file(escape.txt) } }");
        const auto traversal = ParseJsonOutput(Run(JsonFileCommand(
            "validate", workspace.Path(), traversalFile)));
        FindDiagnostic(traversal, "PATH_TRAVERSAL");

        const auto duplicateFile = WriteCommand(workspace.Path(),
            "generate { file(Name.txt) file(name.TXT) }");
        const auto duplicate = ParseJsonOutput(Run(JsonFileCommand(
            "validate", workspace.Path(), duplicateFile)));
        FindDiagnostic(duplicate, "DUPLICATE_DESTINATION");

        const auto typeConflictFile = WriteCommand(workspace.Path(),
            "generate { file(Target) branch(target) { file(child.txt) } }");
        const auto typeConflict = ParseJsonOutput(Run(JsonFileCommand(
            "validate", workspace.Path(), typeConflictFile)));
        FindDiagnostic(typeConflict, "FILE_DIRECTORY_CONFLICT");

        const auto invalidNameFile = WriteCommand(workspace.Path(),
            "generate { file(CON.txt) }");
        const auto invalidName = ParseJsonOutput(Run(JsonFileCommand(
            "validate", workspace.Path(), invalidNameFile)));
        FindDiagnostic(invalidName, "INVALID_FILENAME");

        const auto unsupportedFile = WriteCommand(workspace.Path(),
            "generate { modify file(Name.txt) }");
        const auto unsupported = ParseJsonOutput(Run(JsonFileCommand(
            "validate", workspace.Path(), unsupportedFile)));
        FindDiagnostic(unsupported, "UNSUPPORTED_OPERATION");

        const auto nestingFile = WriteCommand(workspace.Path(),
            "generate { subbranch(Invalid) {} }");
        const auto nesting = ParseJsonOutput(Run(JsonFileCommand(
            "validate", workspace.Path(), nestingFile)));
        FindDiagnostic(nesting, "INVALID_DECLARATION_NESTING");

        const auto removalFile = WriteCommand(workspace.Path(),
            "generate { remove file(missing.txt) }");
        const auto missingRemoval = ParseJsonOutput(Run(JsonFileCommand(
            "preview", workspace.Path(), removalFile)));
        FindDiagnostic(missingRemoval, "MISSING_REMOVAL_TARGET");

        TemporaryDirectory outside;
        std::error_code linkError;
        std::filesystem::create_directory_symlink(
            outside.Path(), workspace.Path() / "Linked", linkError);
        if (!linkError)
        {
            const auto linkCommand = WriteCommand(workspace.Path(),
                "generate { branch(Linked) { file(escape.txt) } }");
            const auto linked = ParseJsonOutput(Run(JsonFileCommand(
                "preview", workspace.Path(), linkCommand)));
            FindDiagnostic(linked, "SYMLINK_OR_REPARSE_POINT");
        }

        TemporaryDirectory blockedWorkspace;
        WriteAll(blockedWorkspace.Path() / "Blocked", "file blocks directory");
        const auto blockedCommand = WriteCommand(blockedWorkspace.Path(),
            "generate { folder(Blocked) {} }");
        const auto blocked = ParseJsonOutput(Run(JsonFileCommand(
            "preview", blockedWorkspace.Path(), blockedCommand)));
        FindDiagnostic(blocked, "FILE_DIRECTORY_CONFLICT");
    }

    void TestJsonApprovalExecutionAndFilesystemFailures()
    {
        TemporaryDirectory workspace;
        const auto commandFile = WriteCommand(workspace.Path(),
            "generate { branch(Demo) { file(Hello.hpp) } }");

        const auto rejected = Run(JsonFileCommand(
            "apply", workspace.Path(), commandFile));
        const auto rejectedResult = ParseJsonOutput(rejected);
        Tests::Require(rejected.Result.Code == CLI::CliExitCode::ApprovalRequired &&
            rejectedResult.at("status") == "approval_required" &&
            rejectedResult.at("exitCode") == 5 &&
            rejectedResult.at("approvalRequired") == true &&
            rejectedResult.at("summary").at("completed") == 0 &&
            rejectedResult.at("summary").at("notExecuted") == 2 &&
            rejectedResult.at("operations").front().at("status") == "not_executed",
            "noninteractive JSON apply should require approval without mutation");
        Tests::Require(!std::filesystem::exists(workspace.Path() / "Demo"),
            "noninteractive JSON apply must leave the workspace unchanged");

        const auto applied = Run(JsonFileCommand(
            "apply", workspace.Path(), commandFile), "y\n", true);
        const auto appliedResult = ParseJsonOutput(applied);
        Tests::Require(applied.Result.Code == CLI::CliExitCode::Success &&
            appliedResult.at("workspaceChanged") == true &&
            appliedResult.at("summary").at("completed") == 2 &&
            appliedResult.at("summary").at("notExecuted") == 0,
            "approved apply should report actual completed mutations");
        Tests::Require(FindOperation(appliedResult, "Demo").at("status") == "completed" &&
            FindOperation(appliedResult, "Demo/Hello.hpp").at("status") == "completed",
            "apply statuses should reflect actual filesystem execution");

        TemporaryDirectory collisionWorkspace;
        WriteAll(collisionWorkspace.Path() / "old.txt", "old");
        WriteAll(collisionWorkspace.Path() / "other.txt", "keep");
        const auto skipCommand = WriteCommand(collisionWorkspace.Path(),
            "generate { file(old.txt) remove file(other.txt) }");
        const auto skipped = Run(JsonFileCommand(
            "apply", collisionWorkspace.Path(), skipCommand), "y\ns\ns\n", true);
        const auto skippedResult = ParseJsonOutput(skipped);
        Tests::Require(skipped.Result.Code == CLI::CliExitCode::PartialExecution &&
            skippedResult.at("summary").at("skipped") == 2 &&
            skippedResult.at("workspaceChanged") == false,
            "skipped replacement and removal should not claim workspace changes");
        Tests::Require(FindOperation(skippedResult, "old.txt").at("status") == "skipped" &&
            FindOperation(skippedResult, "other.txt").at("status") == "skipped",
            "individual approval decisions should be reported per operation");

        std::string tooLongName(300, 'z');
        TemporaryDirectory partialWorkspace;
        const auto partialCommand = WriteCommand(partialWorkspace.Path(),
            "generate { folder(A) {} folder(" + tooLongName + ") {} }");
        const auto partial = Run(JsonFileCommand(
            "apply", partialWorkspace.Path(), partialCommand), "y\n", true);
        const auto partialResult = ParseJsonOutput(partial);
        Tests::Require(partial.Result.Code == CLI::CliExitCode::PartialExecution &&
            partialResult.at("status") == "partial_completion" &&
            partialResult.at("workspaceChanged") == true &&
            partialResult.at("summary").at("completed") == 1 &&
            partialResult.at("summary").at("failed") == 1,
            "filesystem failure after a successful operation should report partial work");
        Tests::Require(FindOperation(partialResult, "A").at("status") == "completed" &&
            FindOperation(partialResult, tooLongName).at("status") == "failed",
            "partial output should identify completed and failed operations");

        TemporaryDirectory failedWorkspace;
        const auto failedCommand = WriteCommand(failedWorkspace.Path(),
            "generate { folder(" + tooLongName + ") {} }");
        const auto failed = Run(JsonFileCommand(
            "apply", failedWorkspace.Path(), failedCommand), "y\n", true);
        const auto failedResult = ParseJsonOutput(failed);
        Tests::Require(failed.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            failedResult.at("status") == "filesystem_failure" &&
            failedResult.at("summary").at("failed") == 1 &&
            failedResult.at("workspaceChanged") == false,
            "filesystem failure without prior changes should retain exit code 7");

        TemporaryDirectory changedWorkspace;
        WriteAll(changedWorkspace.Path() / "target.txt", "before preview");
        const auto changedCommand = WriteCommand(changedWorkspace.Path(),
            "generate { file(target.txt) = \"\"\"replacement\"\"\" }");
        MutatingInputBuffer mutatingInput("y\ny\n", [&]
        {
            WriteAll(changedWorkspace.Path() / "target.txt", "changed after preview");
        });
        std::istream changedInput(&mutatingInput);
        std::ostringstream changedOutput;
        std::ostringstream changedError;
        const auto changedCliResult = CLI::CliApplication{}.Run(
            JsonFileCommand("apply", changedWorkspace.Path(), changedCommand),
            changedInput, changedOutput, changedError, true);
        const auto changedResult = nlohmann::json::parse(changedOutput.str());
        Tests::Require(changedCliResult.Code == CLI::CliExitCode::FilesystemFailure &&
            changedResult.at("workspaceChanged") == false &&
            FindDiagnostic(changedResult, "DESTINATION_CHANGED_AFTER_PREVIEW").at("severity") == "error",
            "execution should stop when an approved destination changes after preview");
        Tests::Require(ReadAll(changedWorkspace.Path() / "target.txt") ==
            "changed after preview",
            "the executor must preserve the externally changed destination");
    }
    void TestTargetedEditJsonApprovalAndStaleProtection()
    {
        TemporaryDirectory workspace;
        const auto target = workspace.Path() / "main.cpp";
        WriteAll(target, "prefix\nint value = 10;\nsuffix\n");
        const auto commandFile = WriteCommand(workspace.Path(), R"bf(generate {
  edit file(main.cpp) {
    replace = """int value = 10;""" with = """int value = 20;"""
  }
})bf");

        const auto full = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), commandFile)));
        const auto& fullOperation = FindOperation(full, "main.cpp");
        Tests::Require(full.at("plan").at("formatVersion") == 3 &&
            full.at("plan").at("valid") == true &&
            full.at("plan").at("readyForApproval") == true &&
            fullOperation.at("type") == "edit_file" &&
            fullOperation.at("approvalRequired") == true,
            "targeted dry-run should publish an approved-ready edit_file operation");
        const auto& edit = fullOperation.at("edit");
        Tests::Require(edit.at("declarationCount") == 1 &&
            edit.at("operationTypes") == nlohmann::json::array({"replace"}) &&
            edit.at("operations").at(0).at("matchCount") == 1 &&
            edit.at("operations").at(0).at("matchedByteOffsets") ==
                nlohmann::json::array({7}) &&
            edit.at("validationStatus") == "valid" &&
            edit.at("approvalRequired") == true,
            "edit preview should retain declaration kind, exact locations, and approval metadata");
        Tests::Require(edit.at("originalFileSizeBytes") ==
                std::string("prefix\nint value = 10;\nsuffix\n").size() &&
            edit.at("proposedFileSizeBytes") ==
                std::string("prefix\nint value = 20;\nsuffix\n").size() &&
            edit.at("originalBlake3").get<std::string>().size() == 64 &&
            edit.at("proposedBlake3").get<std::string>().size() == 64 &&
            fullOperation.at("existingContent").at("value") ==
                "prefix\nint value = 10;\nsuffix\n" &&
            fullOperation.at("proposedContent").at("value") ==
                "prefix\nint value = 20;\nsuffix\n",
            "full JSON should include original and final content and raw-byte fingerprints");
        const std::string fingerprint =
            full.at("plan").at("fingerprint").get<std::string>();
        Tests::Require(ReadAll(target) == "prefix\nint value = 10;\nsuffix\n",
            "dry-run should remain read-only for targeted edits");

        const auto compact = ParseJsonOutput(Run(DryRunFileCommand(
            workspace.Path(), commandFile, true)));
        const auto& compactOperation = FindOperation(compact, "main.cpp");
        Tests::Require(compact.at("plan").at("fingerprint") == fingerprint &&
            compact.at("plan").at("summaryOnly") == true &&
            compactOperation.at("existingContent").at("payloadOmitted") == true &&
            compactOperation.at("proposedContent").at("payloadOmitted") == true &&
            !compactOperation.at("existingContent").contains("value") &&
            !compactOperation.at("proposedContent").contains("value") &&
            compactOperation.at("edit").at("operations").at(0).at("matchCount") == 1 &&
            compactOperation.at("edit").at("originalBlake3") ==
                edit.at("originalBlake3") &&
            compactOperation.at("edit").at("proposedBlake3") ==
                edit.at("proposedBlake3"),
            "compact output should omit payloads while preserving edit metadata and plan identity");

        TemporaryDirectory missingWorkspace;
        const auto missingCommand = WriteCommand(missingWorkspace.Path(),
            R"bf(generate { edit file(missing.cpp) { remove text = """gone""" } })bf");
        const auto missing = ParseJsonOutput(Run(DryRunFileCommand(
            missingWorkspace.Path(), missingCommand)));
        const auto& missingDiagnostic = FindDiagnostic(missing, "EDIT_TARGET_MISSING");
        Tests::Require(missingDiagnostic.at("path") == "missing.cpp" &&
            missingDiagnostic.at("operationId") == 1 &&
            missingDiagnostic.contains("line") &&
            FindOperation(missing, "missing.cpp").at("status") == "blocked" &&
            missing.at("plan").at("readyForApproval") == false,
            "edit failures should provide stable codes, destination, operation id, and source location");

        TemporaryDirectory duplicateWorkspace;
        const auto duplicateCommand = WriteCommand(duplicateWorkspace.Path(),
            R"bf(generate { file(main.cpp) = """old""" edit file(main.cpp) { remove text = """old""" } })bf");
        const auto duplicate = ParseJsonOutput(Run(DryRunFileCommand(
            duplicateWorkspace.Path(), duplicateCommand)));
        const auto& duplicateDiagnostic = FindDiagnostic(
            duplicate, "CONFLICTING_DESTINATION_OPERATIONS");
        Tests::Require(duplicateDiagnostic.at("path") == "main.cpp" &&
            duplicateDiagnostic.contains("line") &&
            duplicate.at("exitCode") == static_cast<int>(CLI::CliExitCode::PlanValidationFailure),
            "duplicate edit destinations should report structured path and source location");

        const auto noninteractive = Run(FileCommand(
            "apply", workspace.Path(), commandFile));
        Tests::Require(noninteractive.Result.Code == CLI::CliExitCode::ApprovalRequired &&
            ReadAll(target) == "prefix\nint value = 10;\nsuffix\n",
            "targeted edits should preserve noninteractive approval requirements");
        const auto denied = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\nn\n", true);
        Tests::Require(denied.Result.Code == CLI::CliExitCode::ApprovalDenied &&
            ReadAll(target) == "prefix\nint value = 10;\nsuffix\n",
            "denied replacement approval should preserve the original bytes");
        const auto approved = Run(FileCommand(
            "apply", workspace.Path(), commandFile), "y\ny\n", true);
        Tests::Require(approved.Result.Code == CLI::CliExitCode::Success &&
            ReadAll(target) == "prefix\nint value = 20;\nsuffix\n",
            "overall and replacement approval should apply the targeted edit");

        TemporaryDirectory staleWorkspace;
        const auto staleTarget = staleWorkspace.Path() / "main.cpp";
        WriteAll(staleTarget, "int value = 10;\n");
        const auto staleCommand = WriteCommand(staleWorkspace.Path(),
            R"bf(generate { edit file(main.cpp) { replace = """int value = 10;""" with = """int value = 20;""" } })bf");
        MutatingInputBuffer mutatingInput("y\ny\n", [&]
        {
            WriteAll(staleTarget, "changed while approval was requested\n");
        });
        std::istream input(&mutatingInput);
        std::ostringstream output;
        std::ostringstream error;
        const auto staleResult = CLI::CliApplication{}.Run(
            JsonFileCommand("apply", staleWorkspace.Path(), staleCommand),
            input, output, error, true);
        const auto staleJson = nlohmann::json::parse(output.str());
        Tests::Require(staleResult.Code == CLI::CliExitCode::FilesystemFailure &&
            FindDiagnostic(staleJson, "STALE_ORIGINAL_CONTENT").at("path") == "main.cpp" &&
            ReadAll(staleTarget) == "changed while approval was requested\n",
            "a post-preview edit target change should reject the stale candidate");
    }

    void TestBoundedRecoveryJsonOutput()
    {
        using BoundedJson = CLI::Details::BoundedJson;
        using ArraySpec = CLI::Details::BoundedJsonArraySpec;
        constexpr std::size_t limit = CLI::Details::MaxSchemaV1RecoveryJsonBytes;
        enum class CommandKind { Inspect, Apply, Rollback };

        const auto primaryPointer = [](CommandKind kind)
        {
            switch (kind)
            {
            case CommandKind::Inspect:
                return BoundedJson::json_pointer("/recoveryInspection/entries");
            case CommandKind::Apply:
                return BoundedJson::json_pointer("/operations");
            case CommandKind::Rollback:
                return BoundedJson::json_pointer("/recoveryRollback/entries");
            }
            return BoundedJson::json_pointer("/operations");
        };
        const auto makeFixture = [&](CommandKind kind,
            std::string inspectionStatus = "complete",
            std::string operationStatus = "success",
            std::string rollbackStatus = "completed")
        {
            BoundedJson document = {
                {"schemaVersion", 1},
                {"operation", kind == CommandKind::Inspect ? "journal-inspect" :
                    (kind == CommandKind::Apply ? "apply" : "journal-rollback")},
                {"status", kind == CommandKind::Inspect
                    ? (inspectionStatus == "complete" ? "success" :
                        (inspectionStatus == "incomplete" ? "partial_completion" :
                            "filesystem_failure"))
                    : (operationStatus == "uncertain"
                        ? "partial_completion" : operationStatus)},
                {"exitCode", kind == CommandKind::Inspect
                    ? (inspectionStatus == "complete" ? 0 :
                        (inspectionStatus == "incomplete" ? 8 : 7))
                    : (operationStatus == "success" ? 0 : 8)},
                {"workspaceChanged", kind != CommandKind::Inspect},
                {"summary", {{"planned", 10},
                    {"completed", operationStatus == "success" ? 10 : 8},
                    {"failed", operationStatus == "success" ? 0 : 1},
                    {"notExecuted", operationStatus == "success" ? 0 : 1}}},
                {"message", "synthetic result"},
                {"pad", ""},
                {"diagnostics", BoundedJson::array()}};
            if (kind == CommandKind::Inspect)
            {
                document["recoveryInspection"] = {
                    {"status", inspectionStatus},
                    {"complete", inspectionStatus == "complete"},
                    {"entriesInspected", 0}, {"entriesOmitted", 0},
                    {"entriesTotal", 0}, {"entriesReturned", 0},
                    {"entriesOmittedByStore", 0}, {"entriesOmittedByOutput", 0},
                    {"diagnosticsReturned", 0}, {"diagnosticsOmitted", 0},
                    {"bytesRead", 44}, {"targetBytesRead", 44},
                    {"outputTruncated", false}, {"outputLimitDiagnosticCode", nullptr},
                    {"interpretation", "observed bytes only"},
                    {"diagnosticCode", nullptr},
                    {"fingerprint", std::string(64, 'a')},
                    {"entries", BoundedJson::array()}};
            }
            else if (kind == CommandKind::Apply)
            {
                document["operations"] = BoundedJson::array();
                document["targetResultsComplete"] = true;
                document["targetResultsReturned"] = 0;
                document["targetResultsOmitted"] = 0;
                document["targetResultsOmittedByOutput"] = 0;
                document["diagnosticsReturned"] = 0;
                document["diagnosticsOmitted"] = 0;
                document["outputTruncated"] = false;
                document["recoveryJournal"] = {
                    {"fingerprint", std::string(64, 'b')},
                    {"publication", {{"state", "published_verified"},
                        {"verified", true}, {"uncertain", false}}},
                    {"targetOutcome", {{"changed", 2},
                        {"mutationPossible", operationStatus == "uncertain" ? 1 : 0},
                        {"partial", operationStatus != "success"},
                        {"uncertain", operationStatus == "uncertain"}}}};
            }
            else
            {
                document["recoveryRollback"] = {
                    {"status", rollbackStatus},
                    {"journalVerified", true},
                    {"fingerprint", std::string(64, 'c')},
                    {"complete", rollbackStatus == "completed"},
                    {"confirmedRestorations", rollbackStatus == "completed" ? 2 : 1},
                    {"possibleMutations", rollbackStatus == "uncertain" ? 1 : 0},
                    {"partial", rollbackStatus == "partial"},
                    {"uncertain", rollbackStatus == "uncertain"},
                    {"entriesTotal", 0}, {"entriesReturned", 0},
                    {"entriesOmitted", 0}, {"entriesOmittedByOutput", 0},
                    {"diagnosticsReturned", 0}, {"diagnosticsOmitted", 0},
                    {"outputTruncated", false}, {"entries", BoundedJson::array()}};
            }
            return document;
        };
        const auto setMetadata = [&](BoundedJson& document, CommandKind kind,
            const std::vector<std::size_t>& returned,
            const std::vector<std::size_t>& omitted,
            bool truncated, bool reserve, std::size_t inspectedCount,
            std::size_t upstreamOmitted = 0)
        {
            if (kind == CommandKind::Inspect)
            {
                auto& inspection = document["recoveryInspection"];
                const std::size_t total = inspectedCount + upstreamOmitted;
                inspection["entriesInspected"] = inspectedCount;
                inspection["entriesTotal"] = total;
                inspection["entriesReturned"] = returned[0];
                inspection["entriesOmittedByStore"] = upstreamOmitted;
                inspection["entriesOmittedByOutput"] = omitted[0];
                inspection["entriesOmitted"] = upstreamOmitted + omitted[0];
                inspection["diagnosticsReturned"] = returned[1];
                inspection["diagnosticsOmitted"] = omitted[1];
                inspection["outputTruncated"] = truncated;
                inspection["outputLimitDiagnosticCode"] = truncated
                    ? BoundedJson("JSON_OUTPUT_LIMIT") : BoundedJson(nullptr);
                const std::string original = inspection["status"].get<std::string>();
                inspection["complete"] = !truncated && original == "complete";
                if (truncated && original != "blocked" && original != "unsupported")
                {
                    inspection["status"] = "incomplete";
                    inspection["diagnosticCode"] = "JSON_OUTPUT_LIMIT";
                    document["status"] = "partial_completion";
                    document["exitCode"] = 8;
                    document["message"] = "inspection detail output was bounded";
                }
            }
            else if (kind == CommandKind::Apply)
            {
                document["targetResultsComplete"] = omitted[0] == 0;
                document["targetResultsReturned"] = returned[0];
                document["targetResultsOmitted"] = omitted[0];
                document["targetResultsOmittedByOutput"] = omitted[0];
                document["diagnosticsReturned"] = returned[1];
                document["diagnosticsOmitted"] = omitted[1];
                document["outputTruncated"] = truncated;
            }
            else
            {
                auto& rollback = document["recoveryRollback"];
                rollback["entriesTotal"] = inspectedCount;
                rollback["entriesReturned"] = returned[0];
                rollback["entriesOmitted"] = omitted[0];
                rollback["entriesOmittedByOutput"] = omitted[0];
                rollback["diagnosticsReturned"] = returned[1];
                rollback["diagnosticsOmitted"] = omitted[1];
                rollback["outputTruncated"] = truncated;
            }
            static_cast<void>(reserve);
        };
        const auto specsFor = [&](CommandKind kind, std::size_t upstreamOmitted = 0)
        {
            return std::vector<ArraySpec>{{primaryPointer(kind), upstreamOmitted},
                {BoundedJson::json_pointer("/diagnostics"), 0}};
        };
        const auto bytesWithLf = [](const BoundedJson& document)
        {
            return document.dump(-1, ' ', false,
                BoundedJson::error_handler_t::replace).size() + 1;
        };
        const auto setPadToSize = [&](BoundedJson& document, std::size_t target)
        {
            document["pad"] = "";
            const std::size_t current = bytesWithLf(document);
            Tests::Require(current <= target,
                "synthetic JSON fixture should fit before deterministic padding");
            document["pad"] = std::string(target - current, 'p');
            Tests::Require(bytesWithLf(document) == target,
                "synthetic padding should reach the exact UTF-8 byte boundary");
        };
        const auto run = [&](BoundedJson& document, CommandKind kind,
            std::size_t upstreamOmitted = 0)
        {
            const auto specs = specsFor(kind, upstreamOmitted);
            const std::size_t inspectedCount = document[primaryPointer(kind)].size();
            return CLI::Details::BoundOrderedJsonArrays(document, specs, limit,
                [&](BoundedJson& value, const std::vector<std::size_t>& returned,
                    const std::vector<std::size_t>& omitted, bool truncated, bool reserve)
                {
                    setMetadata(value, kind, returned, omitted, truncated, reserve,
                        inspectedCount, upstreamOmitted);
                });
        };
        const auto requireSingleDocument = [&](const BoundedJson& document,
            const CLI::Details::BoundedJsonArrayResult& bounded)
        {
            const std::string line = document.dump(-1, ' ', false,
                BoundedJson::error_handler_t::replace) + "\n";
            Tests::Require(line.size() == bounded.SerializedBytes &&
                line.size() <= limit && line.back() == '\n' &&
                line.find('\n') == line.size() - 1,
                "bounded output should be one JSON document and exactly one final LF");
            const auto parsed = BoundedJson::parse(line);
            Tests::Require(parsed.is_object(),
                "bounded UTF-8 JSON with its final LF should parse as one document");
        };

        for (const auto kind : {CommandKind::Inspect, CommandKind::Apply,
                CommandKind::Rollback})
        {
            for (const std::size_t target : {limit - 1, limit})
            {
                auto document = makeFixture(kind);
                setMetadata(document, kind, {0, 0}, {0, 0}, false, false, 0);
                setPadToSize(document, target);
                const auto bounded = run(document, kind);
                Tests::Require(bounded.Fits && !bounded.Truncated &&
                    bounded.SerializedBytes == target,
                    "empty recovery output should honor exact cap-minus-one and cap boundaries");
                requireSingleDocument(document, bounded);
            }
        }

        auto rollbackNoOp = makeFixture(CommandKind::Rollback);
        rollbackNoOp["workspaceChanged"] = false;
        rollbackNoOp["summary"] = {{"planned", 0}, {"completed", 0},
            {"failed", 0}, {"notExecuted", 0}};
        rollbackNoOp["recoveryRollback"]["confirmedRestorations"] = 0;
        rollbackNoOp["recoveryRollback"]["possibleMutations"] = 0;
        setMetadata(rollbackNoOp, CommandKind::Rollback, {0, 0}, {0, 0},
            false, false, 0);
        const auto noOpBounded = run(rollbackNoOp, CommandKind::Rollback);
        Tests::Require(noOpBounded.Fits && !noOpBounded.Truncated &&
            rollbackNoOp["recoveryRollback"]["confirmedRestorations"] == 0 &&
            rollbackNoOp["workspaceChanged"] == false,
            "empty rollback no-op output should remain complete without inventing mutations");
        requireSingleDocument(rollbackNoOp, noOpBounded);

        auto upstreamOmission = makeFixture(CommandKind::Inspect);
        upstreamOmission["recoveryInspection"]["entries"].push_back(
            {{"path", "kept.hpp"}, {"state", "proposed"}});
        setMetadata(upstreamOmission, CommandKind::Inspect, {1, 0}, {0, 0},
            false, false, 1);
        const auto upstreamBounded = run(upstreamOmission,
            CommandKind::Inspect, 2);
        Tests::Require(upstreamBounded.UpstreamOmitted[0] == 2 &&
            upstreamOmission["recoveryInspection"]["entriesOmittedByStore"] == 2 &&
            upstreamOmission["recoveryInspection"]["entriesOmittedByOutput"] == 0 &&
            upstreamOmission["recoveryInspection"]["entriesOmitted"] == 2 &&
            upstreamOmission["recoveryInspection"]["entriesTotal"] == 3,
            "inspection output should distinguish store omissions from output-budget omissions");

        for (const auto kind : {CommandKind::Inspect, CommandKind::Apply,
                CommandKind::Rollback})
        {
            auto document = makeFixture(kind);
            auto& entries = document[primaryPointer(kind)];
            for (std::size_t index = 0; index < 10; ++index)
            {
                entries.push_back({{"order", index},
                    {"path", index == 0 ? "tree/é\\\"line\n.hpp" :
                        ("tree/part-" + std::to_string(index) + ".hpp")},
                    {"label", index == 0 ? "雪\t\"\"" : "ordered entry"}});
            }
            // The tenth entry must exceed the extra truncation metadata cost
            // so removing exactly that entry leaves a nine-entry prefix.
            entries.back()["label"] = std::string(256, 'z');
            setMetadata(document, kind, {10, 0}, {0, 0}, false, false, 10);
            setPadToSize(document, limit + 1);
            Tests::Require(bytesWithLf(document) == limit + 1,
                "full synthetic result should be exactly one byte over the cap");
            const auto bounded = run(document, kind);
            Tests::Require(bounded.Fits && bounded.Truncated &&
                bounded.SerializedBytes <= limit && bounded.Total[0] == 10 &&
                bounded.Returned[0] == 9 && bounded.OmittedByOutput[0] == 1 &&
                bounded.Returned[1] == 0 && bounded.OmittedByOutput[1] == 0,
                "cap-plus-one result should retain the ordered nine-entry prefix and exact count");
            for (std::size_t index = 0; index < 9; ++index)
            {
                Tests::Require(document[primaryPointer(kind)][index]["order"] == index,
                    "bounded recovery details should be an ordered prefix");
            }
            const std::string line = document.dump(-1, ' ', false,
                BoundedJson::error_handler_t::replace) + "\n";
            Tests::Require(line.find("é") != std::string::npos &&
                line.find("雪") != std::string::npos &&
                line.find("\\n") != std::string::npos &&
                line.find("\\t") != std::string::npos &&
                line.find("\\\"") != std::string::npos,
                "UTF-8 and JSON escape expansion should be included in byte accounting");
            requireSingleDocument(document, bounded);
            if (kind == CommandKind::Inspect)
            {
                Tests::Require(document["recoveryInspection"]["status"] == "incomplete" &&
                    document["status"] == "partial_completion" && document["exitCode"] == 8 &&
                    document["recoveryInspection"]["fingerprint"] == std::string(64, 'a') &&
                    document["recoveryInspection"]["entriesInspected"] == 10 &&
                    document["recoveryInspection"]["entriesReturned"] == 9 &&
                    document["recoveryInspection"]["entriesOmittedByOutput"] == 1,
                    "complete inspection may downgrade to incomplete when details are truncated");
            }
            else if (kind == CommandKind::Apply)
            {
                Tests::Require(document["status"] == "success" && document["exitCode"] == 0 &&
                    document["summary"]["completed"] == 10 &&
                    document["recoveryJournal"]["fingerprint"] == std::string(64, 'b') &&
                    document["recoveryJournal"]["targetOutcome"]["changed"] == 2 &&
                    document["recoveryJournal"]["targetOutcome"]["mutationPossible"] == 0 &&
                    document["targetResultsReturned"] == 9 &&
                    document["targetResultsOmitted"] == 1,
                    "truncated apply details must preserve success, summary, and journal fingerprint");
            }
            else
            {
                Tests::Require(document["status"] == "success" && document["exitCode"] == 0 &&
                    document["summary"]["completed"] == 10 &&
                    document["recoveryRollback"]["status"] == "completed" &&
                    document["recoveryRollback"]["fingerprint"] == std::string(64, 'c') &&
                    document["recoveryRollback"]["complete"] == true &&
                    document["recoveryRollback"]["confirmedRestorations"] == 2 &&
                    document["recoveryRollback"]["possibleMutations"] == 0 &&
                    document["recoveryRollback"]["entriesReturned"] == 9 &&
                    document["recoveryRollback"]["entriesOmitted"] == 1,
                    "truncated rollback details must preserve successful execution and summary");
            }
        }

        for (const auto status : {std::string("complete"), std::string("incomplete"),
                std::string("blocked"), std::string("unsupported")})
        {
            auto document = makeFixture(CommandKind::Inspect, status);
            document["diagnostics"].push_back({{"code", "PRESSURE"},
                {"message", std::string(limit + 64, 'd')}});
            const auto bounded = run(document, CommandKind::Inspect);
            Tests::Require(bounded.Fits && bounded.Truncated &&
                bounded.Total[0] == 0 && bounded.Returned[0] == 0 &&
                bounded.Returned[1] == 0 && bounded.OmittedByOutput[1] == 1 &&
                document["recoveryInspection"]["diagnosticsReturned"] == 0 &&
                document["recoveryInspection"]["diagnosticsOmitted"] == 1,
                "inspection diagnostics-only pressure should report exact omissions");
            if (status == "complete")
            {
                Tests::Require(document["recoveryInspection"]["status"] == "incomplete" &&
                    document["status"] == "partial_completion" && document["exitCode"] == 8,
                    "complete inspection must become incomplete under output truncation");
            }
            else
            {
                const int expectedExit = status == "incomplete" ? 8 : 7;
                Tests::Require(document["recoveryInspection"]["status"] == status &&
                    document["exitCode"] == expectedExit,
                    "incomplete, blocked, and unsupported inspection states must retain their exit meaning");
            }
            requireSingleDocument(document, bounded);
        }

        for (const auto status : {std::string("success"),
                std::string("partial_completion"), std::string("uncertain")})
        {
            auto document = makeFixture(CommandKind::Apply, "complete", status);
            document["diagnostics"].push_back({{"code", "PRESSURE"},
                {"message", std::string(limit + 64, 'a')}});
            const auto initialStatus = document["status"];
            const auto initialExit = document["exitCode"];
            const auto initialSummary = document["summary"];
            const auto bounded = run(document, CommandKind::Apply);
            Tests::Require(bounded.Fits && bounded.Truncated &&
                bounded.Returned[0] == 0 && bounded.OmittedByOutput[1] == 1 &&
                document["status"] == initialStatus && document["exitCode"] == initialExit &&
                document["summary"] == initialSummary &&
                document["recoveryJournal"]["fingerprint"] == std::string(64, 'b') &&
                document["recoveryJournal"]["targetOutcome"]["mutationPossible"] ==
                    (status == "uncertain" ? 1 : 0) &&
                document["recoveryJournal"]["targetOutcome"]["uncertain"] ==
                    (status == "uncertain") &&
                document["diagnosticsReturned"] == 0 && document["diagnosticsOmitted"] == 1,
                "apply diagnostics pressure must preserve execution status, summary, and journal metadata");
            requireSingleDocument(document, bounded);
        }

        for (const auto status : {std::string("completed"), std::string("partial"),
                std::string("uncertain")})
        {
            auto document = makeFixture(CommandKind::Rollback, "complete",
                "partial_completion", status);
            document["diagnostics"].push_back({{"code", "PRESSURE"},
                {"message", std::string(limit + 64, 'r')}});
            const auto initialStatus = document["status"];
            const auto initialExit = document["exitCode"];
            const auto initialSummary = document["summary"];
            const auto bounded = run(document, CommandKind::Rollback);
            Tests::Require(bounded.Fits && bounded.Truncated &&
                bounded.Returned[0] == 0 && bounded.OmittedByOutput[1] == 1 &&
                document["status"] == initialStatus && document["exitCode"] == initialExit &&
                document["summary"] == initialSummary &&
                document["recoveryRollback"]["status"] == status &&
                document["recoveryRollback"]["possibleMutations"] ==
                    (status == "uncertain" ? 1 : 0) &&
                document["recoveryRollback"]["fingerprint"] == std::string(64, 'c') &&
                document["recoveryRollback"]["diagnosticsReturned"] == 0 &&
                document["recoveryRollback"]["diagnosticsOmitted"] == 1,
                "rollback diagnostics pressure must preserve completed, partial, and uncertain outcomes");
            requireSingleDocument(document, bounded);
        }
    }

    void TestJournalBackedCliApply()
    {
        constexpr std::string_view commandText = R"bf(generate {
  edit file(A.hpp) { replace = """old""" with = """new""" }
  edit file(B.hpp) { replace = """old""" with = """new""" }
})bf";
        const std::string originalA = std::string("\xEF\xBB\xBF", 3) + "old\r\n";
        const std::string proposedA = std::string("\xEF\xBB\xBF", 3) + "new\r\n";
        constexpr std::string_view originalB = "old\n";
        constexpr std::string_view proposedB = "new\n";
        const auto setup = [&](TemporaryDirectory& workspace)
        {
            WriteAll(workspace.Path() / "A.hpp", originalA);
            WriteAll(workspace.Path() / "B.hpp", originalB);
            const auto journals = workspace.Path() / ".bootstrapforge" / "journals";
            std::filesystem::create_directories(journals);
            return std::pair{WriteCommand(workspace.Path(), commandText), journals};
        };

        TemporaryDirectory workspace;
        const auto [commandFile, journalDirectory] = setup(workspace);
        const auto args = JournalApplyCommand(
            workspace.Path(), commandFile, journalDirectory);
        const auto noninteractive = Run(args);
        Tests::Require(noninteractive.Result.Code == CLI::CliExitCode::ApprovalRequired &&
            ReadAll(workspace.Path() / "A.hpp") == originalA &&
            !std::filesystem::exists(journalDirectory / "apply.bfjournal"),
            "journal-backed CLI apply should require an interactive terminal and preserve files");
        const auto rollbackNoninteractive = Run(JournalRollbackCommand(
            workspace.Path(), journalDirectory));
        Tests::Require(rollbackNoninteractive.Result.Code == CLI::CliExitCode::ApprovalRequired &&
            ParseJsonOutput(rollbackNoninteractive).at("recoveryRollback").at("status") ==
                "approval_required" &&
            ReadAll(workspace.Path() / "A.hpp") == originalA,
            "journal rollback must refuse noninteractive input before inspecting or changing targets");

#ifndef _WIN32
        const auto unsupported = Run(args, "y\ny\ny\ny\n", true);
        Tests::Require(unsupported.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            ReadAll(workspace.Path() / "A.hpp") == originalA &&
            !std::filesystem::exists(journalDirectory / "apply.bfjournal"),
            "non-Windows journal-backed apply should fail closed without mutation");
        const auto unsupportedRollback = Run(JournalRollbackCommand(
            workspace.Path(), journalDirectory), "y\n", true);
        const auto unsupportedRollbackJson = ParseJsonOutput(unsupportedRollback);
        Tests::Require(unsupportedRollback.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            unsupportedRollbackJson.at("recoveryRollback").at("status") == "unsupported" &&
            unsupportedRollbackJson.at("workspaceChanged") == false,
            "non-Windows journal rollback should fail closed as unsupported without mutation");
        return;
#else
        const auto success = Run(args, "y\ny\ny\ny\n", true);
        const auto successJson = ParseJsonOutput(success);
        Tests::Require(success.Result.Code == CLI::CliExitCode::Success &&
            successJson.at("schemaVersion") == 1 &&
            successJson.at("targetResultsComplete") == true &&
            successJson.at("targetResultsOmitted") == 0 &&
            successJson.at("outputTruncated") == false &&
            successJson.at("workspaceChanged") == true &&
            successJson.at("summary").at("completed") == 2 &&
            successJson.at("recoveryJournal").at("publication").at("state") ==
                "published_verified" &&
            successJson.at("recoveryJournal").at("approvals").at("changedFilesApproved") == 2 &&
            successJson.at("recoveryJournal").at("targetOutcome").at("changed") == 2 &&
            ReadAll(workspace.Path() / "A.hpp") == proposedA &&
            ReadAll(workspace.Path() / "B.hpp") == proposedB,
            "journal-backed apply should publish, verify, and then apply both exact edit results");
        bool completionNote = false;
        for (const auto& diagnostic : successJson.at("diagnostics"))
        {
            if (diagnostic.at("code") == "JOURNALED_EDIT_BATCH_COMPLETED")
            {
                completionNote = diagnostic.at("severity") == "note";
            }
            Tests::Require(diagnostic.at("severity") != "error",
                "successful journal-backed apply must not report an error diagnostic");
        }
        Tests::Require(completionNote, "journal-backed success must report a completion note");
        Tests::Require(success.Output.find(originalA) == std::string::npos &&
            success.Output.find(proposedA) == std::string::npos &&
            success.Output.find(PathToUtf8(workspace.Path())) == std::string::npos &&
            successJson.at("operations").at(0).at("status") == "completed" &&
            successJson.at("operations").at(1).at("status") == "completed",
            "journal-backed JSON should expose ordered states without snapshots or absolute paths");
        const auto journalPath = journalDirectory / "apply.bfjournal";
        const auto journal = Infrastructure::Generation::RecoveryJournalStore{}
            .Read(workspace.Path(), journalDirectory, "apply.bfjournal");
        Tests::Require(journal.Succeeded() && journal.Record->Entries().size() == 2 &&
            journal.Record->Entries()[0].OriginalBytes() == originalA &&
            journal.Record->Entries()[0].ProposedBytes() == proposedA &&
            journal.Record->Entries()[1].OriginalBytes() == originalB &&
            journal.Record->Entries()[1].ProposedBytes() == proposedB &&
            successJson.at("recoveryJournal").at("fingerprint") ==
                journal.Record->IntegrityBlake3() &&
            std::filesystem::exists(journalPath),
            "the retained journal must exactly describe the source bytes and applied proposal");

        const std::string journalBytes = ReadAll(journalPath);
        const auto inspectedJournal = ParseJsonOutput(Run({
            "journal-inspect", "--workspace", PathToUtf8(workspace.Path()),
            "--journal-dir", PathToUtf8(journalDirectory),
            "--journal-file", "apply.bfjournal", "--json"}));
        const std::string journalFingerprint =
            journal.Record->IntegrityBlake3();
        Tests::Require(inspectedJournal.at("recoveryInspection").at("fingerprint") ==
                journalFingerprint,
            "complete journal inspection should expose the fingerprint from its verified observation");
        std::string uppercaseFingerprint = journalFingerprint;
        std::transform(uppercaseFingerprint.begin(), uppercaseFingerprint.end(),
            uppercaseFingerprint.begin(), [](unsigned char character)
            {
                return static_cast<char>(std::toupper(character));
            });
        const auto rollback = Run(JournalRollbackCommand(workspace.Path(),
            journalDirectory, "apply.bfjournal", uppercaseFingerprint), "y\ny\ny\n", true);
        const auto rollbackJson = ParseJsonOutput(rollback);
        Tests::Require(rollback.Result.Code == CLI::CliExitCode::Success &&
            rollbackJson.at("schemaVersion") == 1 &&
            rollbackJson.at("operation") == "journal-rollback" &&
            rollbackJson.at("workspaceChanged") == true &&
            rollbackJson.at("summary").at("planned") == 2 &&
            rollbackJson.at("summary").at("completed") == 2 &&
            rollbackJson.at("recoveryRollback").at("status") == "completed" &&
            rollbackJson.at("recoveryRollback").at("journalVerified") == true &&
            rollbackJson.at("recoveryRollback").at("fingerprint") == journalFingerprint &&
            rollbackJson.at("recoveryRollback").at("confirmedRestorations") == 2 &&
            rollbackJson.at("recoveryRollback").at("entries").at(0).at("status") == "restored" &&
            rollbackJson.at("recoveryRollback").at("entries").at(1).at("status") == "restored" &&
            ReadAll(workspace.Path() / "A.hpp") == originalA &&
            ReadAll(workspace.Path() / "B.hpp") == originalB &&
            ReadAll(journalPath) == journalBytes,
            "journal rollback should restore exact BOM/CRLF and LF snapshots while retaining journal bytes");
        Tests::Require(rollback.Error.find("Journal fingerprint (unkeyed BLAKE3)") != std::string::npos &&
            rollback.Error.find("current proposed:") != std::string::npos &&
            rollback.Error.find("restore original:") != std::string::npos &&
            rollback.Error.find(RawFingerprint(proposedA)) != std::string::npos &&
            rollback.Error.find(RawFingerprint(originalA)) != std::string::npos &&
            rollback.Error.find(std::to_string(proposedA.size()) + " bytes") != std::string::npos &&
            rollback.Error.find("[1] A.hpp") < rollback.Error.find("[2] B.hpp") &&
            rollback.Output.find(originalA) == std::string::npos &&
            rollback.Output.find(PathToUtf8(workspace.Path())) == std::string::npos,
            "rollback prompts should show ordered hashes and lengths while JSON hides snapshots and absolute paths");
        const auto repeatedRollback = Run(JournalRollbackCommand(workspace.Path(),
            journalDirectory, "apply.bfjournal", journalFingerprint), "y\n", true);
        const auto repeatedRollbackJson = ParseJsonOutput(repeatedRollback);
        Tests::Require(repeatedRollback.Result.Code == CLI::CliExitCode::Success &&
            repeatedRollbackJson.at("workspaceChanged") == false &&
            repeatedRollbackJson.at("recoveryRollback").at("confirmedRestorations") == 0 &&
            repeatedRollbackJson.at("recoveryRollback").at("entries").at(0).at("status") == "no_op" &&
            repeatedRollbackJson.at("recoveryRollback").at("entries").at(1).at("status") == "no_op" &&
            ReadAll(journalPath) == journalBytes,
            "repeated rollback should be an approved no-op that does not rewrite targets or journal");

        const auto runDenied = [&](std::string_view approvals, bool collide,
            std::string_view scenario)
        {
            TemporaryDirectory deniedWorkspace;
            const auto [deniedCommand, deniedJournalDirectory] = setup(deniedWorkspace);
            if (collide)
            {
                WriteAll(deniedJournalDirectory / "apply.bfjournal", "preserve-me");
            }
            const auto deniedRun = Run(JournalApplyCommand(
                deniedWorkspace.Path(), deniedCommand, deniedJournalDirectory),
                std::string(approvals), true);
            Tests::Require(deniedRun.Result.Code != CLI::CliExitCode::Success &&
                ReadAll(deniedWorkspace.Path() / "A.hpp") == originalA &&
                ReadAll(deniedWorkspace.Path() / "B.hpp") == originalB,
                std::string(scenario) + " must stop before target mutation");
            if (collide)
            {
                Tests::Require(ReadAll(deniedJournalDirectory / "apply.bfjournal") ==
                    "preserve-me", "journal collision must not overwrite the existing entry");
            }
            else
            {
                Tests::Require(!std::filesystem::exists(
                    deniedJournalDirectory / "apply.bfjournal"),
                    std::string(scenario) + " must not publish a journal");
            }
            if (deniedRun.Result.Code != CLI::CliExitCode::ApprovalRequired)
            {
                const auto deniedJson = ParseJsonOutput(deniedRun);
                Tests::Require(deniedJson.at("workspaceChanged") == false,
                    std::string(scenario) + " must not claim a target mutation");
            }
        };
        runDenied("n\n", false, "batch denial");
        runDenied("y\nn\n", false, "first file denial");
        runDenied("y\ny\nn\n", false, "second file denial");
        runDenied("y\ny\ny\nn\n", false, "journal publication denial");
        runDenied("y\ny\ny\ny\n", true, "journal collision");

        const auto prepareApplied = [&](TemporaryDirectory& targetWorkspace)
        {
            const auto [targetCommand, targetJournalDirectory] = setup(targetWorkspace);
            const auto applied = Run(JournalApplyCommand(targetWorkspace.Path(),
                targetCommand, targetJournalDirectory), "y\ny\ny\ny\n", true);
            Tests::Require(applied.Result.Code == CLI::CliExitCode::Success,
                "rollback fixture should create a valid applied journal");
            return std::pair{targetCommand, targetJournalDirectory};
        };
        const auto testRollbackDenial = [&](std::string_view approvals,
            std::string_view scenario)
        {
            TemporaryDirectory deniedRollbackWorkspace;
            const auto [deniedCommand, deniedJournalDirectory] =
                prepareApplied(deniedRollbackWorkspace);
            static_cast<void>(deniedCommand);
            const auto savedJournal = ReadAll(
                deniedJournalDirectory / "apply.bfjournal");
            const auto deniedRollback = Run(JournalRollbackCommand(
                deniedRollbackWorkspace.Path(), deniedJournalDirectory),
                std::string(approvals), true);
            const auto deniedJson = ParseJsonOutput(deniedRollback);
            Tests::Require(deniedRollback.Result.Code == CLI::CliExitCode::ApprovalDenied &&
                deniedJson.at("workspaceChanged") == false &&
                deniedJson.at("summary").at("completed") == 0 &&
                deniedJson.at("recoveryRollback").at("confirmedRestorations") == 0 &&
                ReadAll(deniedRollbackWorkspace.Path() / "A.hpp") == proposedA &&
                ReadAll(deniedRollbackWorkspace.Path() / "B.hpp") == proposedB &&
                ReadAll(deniedJournalDirectory / "apply.bfjournal") == savedJournal,
                std::string(scenario) + " must refuse the entire rollback before any target write");
        };
        testRollbackDenial("n\n", "rollback batch denial");
        testRollbackDenial("y\ny\nn\n", "second rollback file approval denial");

        TemporaryDirectory mismatchJournalWorkspace;
        const auto [mismatchJournalCommand, mismatchJournalDirectory] =
            prepareApplied(mismatchJournalWorkspace);
        static_cast<void>(mismatchJournalCommand);
        const auto mismatchJournalBytes = ReadAll(
            mismatchJournalDirectory / "apply.bfjournal");
        const auto mismatchJournal = Run(JournalRollbackCommand(
            mismatchJournalWorkspace.Path(), mismatchJournalDirectory,
            "apply.bfjournal", std::string(64, '0')), "y\ny\ny\n", true);
        const auto mismatchJournalJson = ParseJsonOutput(mismatchJournal);
        Tests::Require(mismatchJournal.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
            FindDiagnostic(mismatchJournalJson, "JOURNAL_FINGERPRINT_MISMATCH").at(
                "expectedFingerprint") == std::string(64, '0') &&
            FindDiagnostic(mismatchJournalJson, "JOURNAL_FINGERPRINT_MISMATCH").at(
                "observedFingerprint").get<std::string>().size() == 64 &&
            mismatchJournal.Error.find("Authorize this exact rollback batch") == std::string::npos &&
            mismatchJournalJson.at("workspaceChanged") == false &&
            ReadAll(mismatchJournalWorkspace.Path() / "A.hpp") == proposedA &&
            ReadAll(mismatchJournalDirectory / "apply.bfjournal") == mismatchJournalBytes,
            "a reviewed journal fingerprint mismatch must stop inside batch authorization before prompting or writing");

        const auto assertPreflightBlocked = [&](std::string_view scenario,
            const std::function<void(const std::filesystem::path&,
                const std::filesystem::path&)>& mutate)
        {
            TemporaryDirectory blockedRollbackWorkspace;
            const auto [blockedCommand, blockedJournalDirectory] =
                prepareApplied(blockedRollbackWorkspace);
            static_cast<void>(blockedCommand);
            mutate(blockedRollbackWorkspace.Path(), blockedJournalDirectory);
            const std::string beforeA = std::filesystem::exists(
                blockedRollbackWorkspace.Path() / "A.hpp")
                ? ReadAll(blockedRollbackWorkspace.Path() / "A.hpp") : std::string{};
            const std::string beforeB = std::filesystem::exists(
                blockedRollbackWorkspace.Path() / "B.hpp")
                ? ReadAll(blockedRollbackWorkspace.Path() / "B.hpp") : std::string{};
            const std::string beforeJournal = ReadAll(
                blockedJournalDirectory / "apply.bfjournal");
            const auto blockedRollback = Run(JournalRollbackCommand(
                blockedRollbackWorkspace.Path(), blockedJournalDirectory), "y\ny\ny\n", true);
            const auto blockedJson = ParseJsonOutput(blockedRollback);
            Tests::Require(blockedRollback.Result.Code == CLI::CliExitCode::FilesystemFailure &&
                blockedJson.at("workspaceChanged") == false &&
                blockedJson.at("recoveryRollback").at("confirmedRestorations") == 0 &&
                blockedRollback.Error.find("Authorize this exact rollback batch") == std::string::npos &&
                (std::filesystem::exists(blockedRollbackWorkspace.Path() / "A.hpp")
                    ? ReadAll(blockedRollbackWorkspace.Path() / "A.hpp") : std::string{}) == beforeA &&
                (std::filesystem::exists(blockedRollbackWorkspace.Path() / "B.hpp")
                    ? ReadAll(blockedRollbackWorkspace.Path() / "B.hpp") : std::string{}) == beforeB &&
                ReadAll(blockedJournalDirectory / "apply.bfjournal") == beforeJournal &&
                std::filesystem::exists(blockedJournalDirectory / "apply.bfjournal"),
                std::string(scenario) + " must block the whole rollback without target or journal writes");
            if (scenario == "missing rollback target")
            {
                Tests::Require(blockedJson.at("recoveryRollback").at("entries").at(1)
                        .at("observedState") == "missing",
                    "missing targets should be reported without being recreated");
            }
            else if (scenario == "diverged rollback target")
            {
                Tests::Require(blockedJson.at("recoveryRollback").at("entries").at(0)
                        .at("observedState") == "diverged",
                    "diverged targets should be identified before any approval");
            }
            else
            {
                Tests::Require(blockedJson.at("recoveryRollback").at("journalVerified") == false &&
                    blockedJson.at("recoveryRollback").at("entries").empty(),
                    "tampered journals should remain unverified and provide no trusted rollback entries");
            }
        };
        assertPreflightBlocked("missing rollback target", [&](const auto& root, const auto&)
        {
            std::filesystem::remove(root / "B.hpp");
        });
        assertPreflightBlocked("diverged rollback target", [&](const auto& root, const auto&)
        {
            WriteAll(root / "A.hpp", "external divergence\n");
        });
        assertPreflightBlocked("tampered rollback journal", [&](const auto&, const auto& directory)
        {
            WriteAll(directory / "apply.bfjournal", "tampered\n");
        });

        TemporaryDirectory wrongJournalWorkspace;
        const auto [wrongSourceCommand, wrongSourceDirectory] =
            prepareApplied(wrongJournalWorkspace);
        static_cast<void>(wrongSourceCommand);
        TemporaryDirectory wrongTargetWorkspace;
        WriteAll(wrongTargetWorkspace.Path() / "A.hpp", proposedA);
        WriteAll(wrongTargetWorkspace.Path() / "B.hpp", proposedB);
        const auto wrongTargetDirectory =
            wrongTargetWorkspace.Path() / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(wrongTargetDirectory);
        const auto wrongTargetJournal = wrongTargetDirectory / "wrong.bfjournal";
        std::filesystem::copy_file(wrongSourceDirectory / "apply.bfjournal",
            wrongTargetJournal);
        const auto wrongJournalBytes = ReadAll(wrongTargetJournal);
        const auto wrongTargetRollback = Run(JournalRollbackCommand(
            wrongTargetWorkspace.Path(), wrongTargetDirectory, "wrong.bfjournal"),
            "y\ny\n", true);
        Tests::Require(wrongTargetRollback.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            ReadAll(wrongTargetWorkspace.Path() / "A.hpp") == proposedA &&
            ReadAll(wrongTargetWorkspace.Path() / "B.hpp") == proposedB &&
            ReadAll(wrongTargetJournal) == wrongJournalBytes,
            "a journal bound to another physical workspace must not restore targets");

        TemporaryDirectory partialRollbackWorkspace;
        const auto [partialRollbackCommand, partialRollbackDirectory] =
            setup(partialRollbackWorkspace);
        HANDLE partialApplyBlocker = INVALID_HANDLE_VALUE;
        MutatingInputBuffer partialApplyInput("y\ny\ny\ny\n", [&]
        {
            partialApplyBlocker = CreateFileW(
                (partialRollbackWorkspace.Path() / "B.hpp").c_str(), GENERIC_READ,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        }, 7);
        std::istream partialApplyStream(&partialApplyInput);
        std::ostringstream partialApplyOutput;
        std::ostringstream partialApplyError;
        const auto partialApply = CLI::CliApplication{}.Run(
            JournalApplyCommand(partialRollbackWorkspace.Path(), partialRollbackCommand,
                partialRollbackDirectory), partialApplyStream, partialApplyOutput,
            partialApplyError, true);
        if (partialApplyBlocker != INVALID_HANDLE_VALUE)
        {
            CloseHandle(partialApplyBlocker);
        }
        Tests::Require(partialApply.Code == CLI::CliExitCode::PartialExecution &&
            ReadAll(partialRollbackWorkspace.Path() / "A.hpp") == proposedA &&
            ReadAll(partialRollbackWorkspace.Path() / "B.hpp") == originalB,
            "partial rollback fixture must have a retained journal and one changed target");
        const auto partialJournalBeforeRollback = ReadAll(
            partialRollbackDirectory / "apply.bfjournal");
        const auto partialRollback = Run(JournalRollbackCommand(
            partialRollbackWorkspace.Path(), partialRollbackDirectory), "y\ny\n", true);
        const auto partialRollbackJson = ParseJsonOutput(partialRollback);
        Tests::Require(partialRollback.Result.Code == CLI::CliExitCode::Success &&
            partialRollbackJson.at("workspaceChanged") == true &&
            partialRollbackJson.at("recoveryRollback").at("confirmedRestorations") == 1 &&
            partialRollbackJson.at("recoveryRollback").at("entries").at(0).at("status") == "restored" &&
            partialRollbackJson.at("recoveryRollback").at("entries").at(1).at("status") == "no_op" &&
            ReadAll(partialRollbackWorkspace.Path() / "A.hpp") == originalA &&
            ReadAll(partialRollbackWorkspace.Path() / "B.hpp") == originalB &&
            ReadAll(partialRollbackDirectory / "apply.bfjournal") == partialJournalBeforeRollback,
            "rollback should recover a partial apply while preserving the journal and untouched original target");

        TemporaryDirectory laterFailureWorkspace;
        const auto [laterFailureCommand, laterFailureDirectory] =
            prepareApplied(laterFailureWorkspace);
        static_cast<void>(laterFailureCommand);
        const std::string laterFailureJournal = ReadAll(
            laterFailureDirectory / "apply.bfjournal");
        HANDLE rollbackBlocker = CreateFileW(
            (laterFailureWorkspace.Path() / "B.hpp").c_str(), GENERIC_READ,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Tests::Require(rollbackBlocker != INVALID_HANDLE_VALUE,
            "later rollback failure fixture should hold the second target with read-only sharing");
        const auto laterFailure = Run(JournalRollbackCommand(
            laterFailureWorkspace.Path(), laterFailureDirectory), "y\ny\ny\n", true);
        CloseHandle(rollbackBlocker);
        const auto laterFailureJson = ParseJsonOutput(laterFailure);
        Tests::Require(laterFailure.Result.Code == CLI::CliExitCode::PartialExecution &&
            laterFailureJson.at("workspaceChanged") == true &&
            laterFailureJson.at("recoveryRollback").at("partial") == true &&
            laterFailureJson.at("recoveryRollback").at("confirmedRestorations") == 1 &&
            laterFailureJson.at("recoveryRollback").at("entries").at(0).at("status") == "restored" &&
            laterFailureJson.at("recoveryRollback").at("entries").at(1).at("status") == "failed" &&
            ReadAll(laterFailureWorkspace.Path() / "A.hpp") == originalA &&
            ReadAll(laterFailureWorkspace.Path() / "B.hpp") == proposedB &&
            ReadAll(laterFailureDirectory / "apply.bfjournal") == laterFailureJournal,
            "later replacement failure must report the restored prefix, failed target, and retained unchanged journal");

        auto badFingerprintArgs = JournalRollbackCommand(
            mismatchJournalWorkspace.Path(), mismatchJournalDirectory);
        badFingerprintArgs.insert(badFingerprintArgs.end(), {
            "--expect-journal-blake3", "not-a-hash"});
        Tests::Require(Run(badFingerprintArgs).Result.Code ==
                CLI::CliExitCode::InvalidArguments,
            "malformed expected journal fingerprints must be rejected as invalid arguments");
        auto duplicateFingerprintArgs = JournalRollbackCommand(
            mismatchJournalWorkspace.Path(), mismatchJournalDirectory,
            "apply.bfjournal", journalFingerprint);
        duplicateFingerprintArgs.insert(duplicateFingerprintArgs.end(), {
            "--expect-journal-blake3", journalFingerprint});
        Tests::Require(Run(duplicateFingerprintArgs).Result.Code ==
                CLI::CliExitCode::InvalidArguments,
            "duplicate expected journal fingerprint options must be rejected");
        auto irrelevantFingerprintArgs = JournalApplyCommand(
            mismatchJournalWorkspace.Path(), mismatchJournalCommand,
            mismatchJournalDirectory);
        irrelevantFingerprintArgs.insert(irrelevantFingerprintArgs.end(), {
            "--expect-journal-blake3", journalFingerprint});
        Tests::Require(Run(irrelevantFingerprintArgs).Result.Code ==
                CLI::CliExitCode::InvalidArguments,
            "expected journal fingerprints must be restricted to journal-rollback");
        auto unsafeRollbackArgs = JournalRollbackCommand(
            mismatchJournalWorkspace.Path(), mismatchJournalDirectory,
            "../escape.bfjournal");
        Tests::Require(Run(unsafeRollbackArgs).Result.Code ==
                CLI::CliExitCode::InvalidArguments,
            "unsafe journal names must be rejected before rollback begins");

        TemporaryDirectory absentJournalDirectoryWorkspace;
        WriteAll(absentJournalDirectoryWorkspace.Path() / "A.hpp", originalA);
        WriteAll(absentJournalDirectoryWorkspace.Path() / "B.hpp", originalB);
        const auto absentDirectoryCommand = WriteCommand(
            absentJournalDirectoryWorkspace.Path(), commandText);
        const auto absentJournalDirectory =
            absentJournalDirectoryWorkspace.Path() / "not-created" / "journals";
        const auto absentDirectoryResult = Run(JournalApplyCommand(
            absentJournalDirectoryWorkspace.Path(), absentDirectoryCommand,
            absentJournalDirectory), "y\ny\ny\ny\n", true);
        Tests::Require(absentDirectoryResult.Result.Code == CLI::CliExitCode::FilesystemFailure &&
            !std::filesystem::exists(absentJournalDirectory) &&
            ReadAll(absentJournalDirectoryWorkspace.Path() / "A.hpp") == originalA &&
            ReadAll(absentJournalDirectoryWorkspace.Path() / "B.hpp") == originalB,
            "journal-backed apply must not create a missing journal directory or change targets");

        TemporaryDirectory staleWorkspace;
        const auto [staleCommand, staleJournalDirectory] = setup(staleWorkspace);
        bool externalWriterDenied = false;
        MutatingInputBuffer staleInputBuffer("n\n", [&]
        {
            HANDLE writer = CreateFileW((staleWorkspace.Path() / "A.hpp").c_str(),
                GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            externalWriterDenied = writer == INVALID_HANDLE_VALUE;
            if (writer != INVALID_HANDLE_VALUE)
            {
                CloseHandle(writer);
            }
        }, 0);
        std::istream staleInput(&staleInputBuffer);
        std::ostringstream staleOutput;
        std::ostringstream staleError;
        const auto staleResult = CLI::CliApplication{}.Run(
            JournalApplyCommand(staleWorkspace.Path(), staleCommand,
                staleJournalDirectory),
            staleInput, staleOutput, staleError, true);
        const auto staleJson = nlohmann::json::parse(staleOutput.str());
        Tests::Require(externalWriterDenied &&
            staleResult.Code == CLI::CliExitCode::ApprovalDenied &&
            staleJson.at("workspaceChanged") == false &&
            ReadAll(staleWorkspace.Path() / "A.hpp") == originalA &&
            ReadAll(staleWorkspace.Path() / "B.hpp") == originalB &&
            !std::filesystem::exists(staleJournalDirectory / "apply.bfjournal"),
            "source handles must deny ordinary writers during approval; denial must preserve all files");

        TemporaryDirectory partialWorkspace;
        const auto [partialCommand, partialJournalDirectory] = setup(partialWorkspace);
        HANDLE blockedSecondTarget = INVALID_HANDLE_VALUE;
        MutatingInputBuffer partialInputBuffer("y\ny\ny\ny\n", [&]
        {
            blockedSecondTarget = CreateFileW(
                (partialWorkspace.Path() / "B.hpp").c_str(), GENERIC_READ,
                FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        }, 7);
        std::istream partialInput(&partialInputBuffer);
        std::ostringstream partialOutput;
        std::ostringstream partialError;
        const auto partialResult = CLI::CliApplication{}.Run(
            JournalApplyCommand(partialWorkspace.Path(), partialCommand,
                partialJournalDirectory),
            partialInput, partialOutput, partialError, true);
        if (blockedSecondTarget != INVALID_HANDLE_VALUE)
        {
            CloseHandle(blockedSecondTarget);
        }
        const auto partialJson = nlohmann::json::parse(partialOutput.str());
        Tests::Require(blockedSecondTarget != INVALID_HANDLE_VALUE &&
            partialResult.Code == CLI::CliExitCode::PartialExecution &&
            partialJson.at("workspaceChanged") == true &&
            partialJson.at("summary").at("completed") == 1 &&
            partialJson.at("summary").at("failed") == 1 &&
            partialJson.at("recoveryJournal").at("publication").at("state") ==
                "published_verified" &&
            partialJson.at("recoveryJournal").at("targetOutcome").at("changed") == 1 &&
            ReadAll(partialWorkspace.Path() / "A.hpp") == proposedA &&
            ReadAll(partialWorkspace.Path() / "B.hpp") == originalB,
            "a deterministic later sharing failure should report partial target changes and retain its journal");
        const auto inspection = ParseJsonOutput(Run({
            "journal-inspect", "--workspace", PathToUtf8(partialWorkspace.Path()),
            "--journal-dir", PathToUtf8(partialJournalDirectory),
            "--journal-file", "apply.bfjournal", "--json"}));
        Tests::Require(inspection.at("exitCode") == 0 &&
            inspection.at("recoveryInspection").at("entries").at(0).at("state") == "proposed" &&
            inspection.at("recoveryInspection").at("entries").at(1).at("state") == "original",
            "journal-inspect should classify the CLI's retained partial result");

        TemporaryDirectory noOpWorkspace;
        WriteAll(noOpWorkspace.Path() / "same.hpp", "same\r\n");
        const auto noOpCommand = WriteCommand(noOpWorkspace.Path(),
            R"bf(generate { edit file(same.hpp) { replace = """same""" with = """same""" } })bf");
        const auto noOpDirectory = noOpWorkspace.Path() / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(noOpDirectory);
        const auto noOp = Run(JournalApplyCommand(
            noOpWorkspace.Path(), noOpCommand, noOpDirectory), "y\n", true);
        const auto noOpJson = ParseJsonOutput(noOp);
        Tests::Require(noOp.Result.Code == CLI::CliExitCode::Success &&
            noOpJson.at("recoveryJournal").at("publication").at("state") ==
                "not_required_no_op" &&
            noOpJson.at("operations").at(0).at("status") == "no_op" &&
            ReadAll(noOpWorkspace.Path() / "same.hpp") == "same\r\n" &&
            !std::filesystem::exists(noOpDirectory / "apply.bfjournal"),
            "verified identical edit snapshots should complete without journal or file writes");

        TemporaryDirectory unsupportedWorkspace;
        const auto unsupportedCommand = WriteCommand(unsupportedWorkspace.Path(),
            R"bf(generate { file(created.hpp) = """new""" })bf");
        const auto unsupportedDirectory =
            unsupportedWorkspace.Path() / ".bootstrapforge" / "journals";
        std::filesystem::create_directories(unsupportedDirectory);
        const auto unsupportedPlan = Run(JournalApplyCommand(
            unsupportedWorkspace.Path(), unsupportedCommand, unsupportedDirectory),
            "y\n", true);
        Tests::Require(unsupportedPlan.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
            !std::filesystem::exists(unsupportedWorkspace.Path() / "created.hpp") &&
            !std::filesystem::exists(unsupportedDirectory / "apply.bfjournal"),
            "journal-backed apply must reject file creation before approval or mutation");

        TemporaryDirectory fingerprintWorkspace;
        const auto [fingerprintCommand, fingerprintDirectory] = setup(fingerprintWorkspace);
        const auto dryRun = ParseJsonOutput(Run(DryRunFileCommand(
            fingerprintWorkspace.Path(), fingerprintCommand)));
        const auto expected = dryRun.at("plan").at("fingerprint").get<std::string>();
        auto matching = JournalApplyCommand(
            fingerprintWorkspace.Path(), fingerprintCommand, fingerprintDirectory);
        matching.insert(matching.end(), {"--expect-plan-blake3", expected});
        const auto matched = Run(matching, "y\ny\ny\ny\n", true);
        Tests::Require(matched.Result.Code == CLI::CliExitCode::Success,
            "a matching reviewed fingerprint should preserve interactive journal approvals");

        TemporaryDirectory mismatchWorkspace;
        const auto [mismatchCommand, mismatchDirectory] = setup(mismatchWorkspace);
        auto mismatched = JournalApplyCommand(
            mismatchWorkspace.Path(), mismatchCommand, mismatchDirectory);
        mismatched.insert(mismatched.end(), {"--expect-plan-blake3", std::string(64, '0')});
        const auto mismatch = Run(mismatched, "y\ny\ny\ny\n", true);
        const auto mismatchJson = ParseJsonOutput(mismatch);
        Tests::Require(mismatch.Result.Code == CLI::CliExitCode::PlanValidationFailure &&
            FindDiagnostic(mismatchJson, "PLAN_FINGERPRINT_MISMATCH").at("expectedFingerprint") ==
                std::string(64, '0') &&
            mismatchJson.at("recoveryJournal").at("publication").at("state") ==
                "not_published" &&
            ReadAll(mismatchWorkspace.Path() / "A.hpp") == originalA &&
            !std::filesystem::exists(mismatchDirectory / "apply.bfjournal") &&
            mismatch.Error.find("Apply ") == std::string::npos,
            "a mismatched reviewed fingerprint must fail before approval or journal publication");

        const auto partialArgs = std::vector<std::string>{
            "apply", "--workspace", PathToUtf8(mismatchWorkspace.Path()),
            "--command-file", PathToUtf8(mismatchCommand), "--journal-dir",
            PathToUtf8(mismatchDirectory), "--json"};
        Tests::Require(Run(partialArgs).Result.Code == CLI::CliExitCode::InvalidArguments,
            "journal directory without filename must be rejected");
        auto duplicateArgs = JournalApplyCommand(
            mismatchWorkspace.Path(), mismatchCommand, mismatchDirectory);
        duplicateArgs.insert(duplicateArgs.end(), {"--journal-file", "second.bfjournal"});
        Tests::Require(Run(duplicateArgs).Result.Code == CLI::CliExitCode::InvalidArguments,
            "duplicate journal options must be rejected");
        auto irrelevantArgs = FileCommand(
            "preview", mismatchWorkspace.Path(), mismatchCommand);
        irrelevantArgs.insert(irrelevantArgs.end(), {
            "--journal-dir", PathToUtf8(mismatchDirectory),
            "--journal-file", "irrelevant.bfjournal"});
        Tests::Require(Run(irrelevantArgs).Result.Code == CLI::CliExitCode::InvalidArguments,
            "journal apply options must be rejected for other CLI operations");
        auto stdinArgs = JournalApplyCommand(
            mismatchWorkspace.Path(), mismatchCommand, mismatchDirectory);
        stdinArgs[4] = "-";
        Tests::Require(Run(stdinArgs, std::string(commandText)).Result.Code ==
                CLI::CliExitCode::InvalidArguments,
            "journal-backed apply must reject command text from standard input");
        auto unsafeArgs = JournalApplyCommand(
            mismatchWorkspace.Path(), mismatchCommand, mismatchDirectory, "../escape.bfjournal");
        Tests::Require(Run(unsafeArgs).Result.Code == CLI::CliExitCode::InvalidArguments,
            "unsafe journal names must be rejected before execution");
#endif
    }

    double MeasurePlanConstructionMilliseconds(std::string_view source)
    {
        constexpr std::size_t repetitions = 3;
        std::chrono::steady_clock::duration elapsed{};
        for (std::size_t repeat = 0; repeat < repetitions; ++repeat)
        {
            const auto start = std::chrono::steady_clock::now();
            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnostics;
            Architecture::Parsing::GenerateCommandParser parser(
                grammar, diagnostics, source);
            auto command = parser.Parse();
            Application::Generation::GenerationPlanner planner;
            auto plan = command ? planner.Build(*command, diagnostics) : std::nullopt;
            const auto finish = std::chrono::steady_clock::now();
            Tests::Require(plan.has_value() && !diagnostics.HasErrors(),
                "benchmark command should parse and build a plan");
            elapsed += finish - start;
        }
        return std::chrono::duration<double, std::milli>(elapsed).count() /
            static_cast<double>(repetitions);
    }

    void TestTargetedEditLargeFileBenchmark()
    {
        TemporaryDirectory workspace;
        constexpr std::size_t targetBytes = 500 * 1024;
        const std::string anchor = "int target() { return 1; }\n";
        std::string original = "// Synthetic C++ benchmark fixture\n";
        const std::string padding = "// deterministic source padding for the BF-004 benchmark\n";
        const std::size_t targetContentBytes = targetBytes - anchor.size() - 1;
        while (original.size() + padding.size() + 2 <= targetContentBytes)
        {
            original += padding;
        }
        if (original.size() + 2 <= targetContentBytes)
        {
            original += "//";
            original.append(targetContentBytes - original.size(), 'x');
        }
        original += "\n";
        original += anchor;
        const std::string finalContent = [&]
        {
            std::string value = original;
            const auto position = value.find("return 1");
            Tests::Require(position != std::string::npos &&
                value.find("return 1", position + 1) == std::string::npos,
                "benchmark target fragment should be unique");
            value.replace(position, std::string_view("return 1").size(), "return 2");
            return value;
        }();

        WriteAll(workspace.Path() / "Large.cpp", original);
        const std::string fullCommand =
            "generate { file(Large.cpp) = \"\"\"" + finalContent + "\"\"\" }";
        const std::string targetedCommand =
            R"bf(generate { edit file(Large.cpp) { replace = """return 1""" with = """return 2""" } })bf";
        const double fullPlanMs = MeasurePlanConstructionMilliseconds(fullCommand);
        const double targetedPlanMs = MeasurePlanConstructionMilliseconds(targetedCommand);

        const auto fullCommandFile = WriteCommand(workspace.Path(), fullCommand);
        const auto fullJson = Run(DryRunFileCommand(workspace.Path(), fullCommandFile));
        const auto targetedCommandFile = WriteCommand(workspace.Path(), targetedCommand);
        const auto targetedFullJson = Run(DryRunFileCommand(
            workspace.Path(), targetedCommandFile));
        const auto targetedCompactJson = Run(DryRunFileCommand(
            workspace.Path(), targetedCommandFile, true));
        Tests::Require(fullJson.Result.Code == CLI::CliExitCode::Success &&
            targetedFullJson.Result.Code == CLI::CliExitCode::Success &&
            targetedCompactJson.Result.Code == CLI::CliExitCode::Success,
            "both benchmark previews should succeed without writing files");

        Architecture::Grammar::Grammar grammar;
        Architecture::Diagnostics::DiagnosticEngine diagnostics;
        Architecture::Parsing::GenerateCommandParser parser(
            grammar, diagnostics, targetedCommand);
        auto command = parser.Parse();
        Application::Generation::GenerationPlanner planner;
        auto plan = command ? planner.Build(*command, diagnostics) : std::nullopt;
        Tests::Require(plan.has_value() && !diagnostics.HasErrors(),
            "benchmark edit plan should be available for execution equivalence");
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(*plan, workspace.Path());
        const auto applied = executor.Execute(
            *plan, workspace.Path(), [](const auto&, const auto&, const auto&)
            {
                return Infrastructure::Generation::CollisionDecision::Replace;
            }, [](const auto&, const auto&)
            {
                return Infrastructure::Generation::FailureDecision::Stop;
            }, {}, &preview);
        Tests::Require(!applied.Stopped &&
            ReadAll(workspace.Path() / "Large.cpp") == finalContent,
            "targeted benchmark output should be byte-equivalent to full replacement");

        const auto percentSaved = [](std::size_t before, std::size_t after)
        {
            return before == 0 ? 0.0 :
                (1.0 - static_cast<double>(after) / static_cast<double>(before)) * 100.0;
        };
        std::cout << "[BF-004 BENCH] fileBytes=" << original.size()
            << " fullCommandBytes=" << fullCommand.size()
            << " targetedCommandBytes=" << targetedCommand.size()
            << " commandSavingsPercent=" << percentSaved(
                fullCommand.size(), targetedCommand.size())
            << " fullReplacementJsonBytes=" << fullJson.Output.size()
            << " targetedFullJsonBytes=" << targetedFullJson.Output.size()
            << " targetedCompactJsonBytes=" << targetedCompactJson.Output.size()
            << " compactVsFullReplacementSavingsPercent=" << percentSaved(
                fullJson.Output.size(), targetedCompactJson.Output.size())
            << " fullPlanMs=" << fullPlanMs
            << " targetedPlanMs=" << targetedPlanMs
            << " finalBytesEquivalent=true\n";
    }

}

int main(int argc, char** argv) try
{
    std::cout << std::unitbuf;
    // Explicit stress selection; ordinary CTest still runs the complete suite.
    if (argc != 1)
    {
        if (argc == 2 && std::string_view(argv[1]) == "--stress-reconcile-update")
        {
            TestInteractiveReconcileUpdatePublicCli();
            std::cout << "[PASS] Strictly interactive public D3 update-only CLI (stress selection)\n";
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--stress-reconcile-create")
        {
            TestReconcileCreatePreflightIdentityAndDirectoryGates();
            std::cout << "[PASS] Reconcile-create identity and directory gates (stress selection)\n";
            return 0;
        }
        std::cerr << "[FAIL] Unknown test selection\n";
        return 2;
    }
    TestReconciliationPreviewHandoffPolicy();
    std::cout << "[PASS] Reconciliation preview omission and handoff policy\n";
    TestExpectedReconciliationCreationIdentity();
    std::cout << "[PASS] Typed expected E2 identity comparison\n";
    TestReadOnlyReconcilePreviewScopeExclusions();
    std::cout << "[PASS] Read-only reconcile-preview scope exclusions\n";
    TestReconcilePreviewUpdateBatchReviewAndTypedIdentity();
    std::cout << "[PASS] Read-only D3 update batch review and typed identity\n";
    TestInteractiveReconcileUpdatePublicCli();
    std::cout << "[PASS] Strictly interactive public D3 update-only CLI\n";
    TestReconciliationUpdateRunnerApprovalBridge();
    std::cout << "[PASS] Client callback bridge for journaled D3 updates\n";

    TestReviewedReconcileCreatePublicCliSuccess();
    std::cout << "[PASS] Reviewed interactive reconcile-create public Store operation\n";
    TestReconcileCreateApprovalDenialAndEofBoundaries();
    std::cout << "[PASS] Six-phase reconcile-create denial and EOF boundaries\n";
    TestReconcileCreatePromptWriteFailureDoesNotReadApproval();
    std::cout << "[PASS] Reconcile-create prompt failure stops before input\n";
    TestReconcileCreateStdoutFailureDoesNotAppendFallback();
    std::cout << "[PASS] Reconcile-create stdout failure does not append JSON\n";
    TestReconcileCreateStdoutFlushFailurePreservesNativeCompletion();
    std::cout << "[PASS] Reconcile-create stdout flush failure preserves native completion\n";
    TestGuardedCreationFallbackPreservesProgress();
    std::cout << "[PASS] Reconcile-create bounded fallback preserves native progress\n";
    TestGuardedCreationApprovalEvidenceStability();
    std::cout << "[PASS] Reconcile-create approval evidence remains phase-stable\n";
    TestReconcileCreateRefusesTruncatedReviewProjection();
    std::cout << "[PASS] reconcile-create refuses truncated review projections before approval\n";
    TestReconcileCreatePreflightIdentityAndDirectoryGates();
    std::cout << "[PASS] Reconcile-create identity, directory, collision, and noninteractive gates\n";

    TestHelpVersionAndArgumentErrors();
    std::cout << "[PASS] Help, version, and argument failures\n";

    TestValidationAndPreviewAreReadOnly();
    std::cout << "[PASS] Validation and preview are read-only\n";

    TestMalformedTraversalAndFilesystemInputFailures();
    std::cout << "[PASS] Syntax, traversal, and command-file errors\n";

    TestApprovedCreationAndNoninteractiveRejection();
    std::cout << "[PASS] Creation approval and noninteractive rejection\n";

    TestReplacementPreviewAndApproval();
    std::cout << "[PASS] Existing-file preview and replacement approval\n";

    TestSafeTerminalRenderer();
    TestSafeTerminalLegacyApprovalRendering();
    TestSafeTerminalJournalApprovalRendering();
    std::cout << "[PASS] BF-010B safe terminal and approval rendering\n";

    TestRemovalApprovalAndFilesystemBlocker();
    std::cout << "[PASS] Removal approval and filesystem blocker\n";

    TestSymbolicLinkContainment();
    std::cout << "[PASS] Symbolic-link destination containment (or reported skip)\n";

    TestUtf8InputAndStdin();
    std::cout << "[PASS] UTF-8 file and standard-input commands\n";

    TestJsonValidationPreviewAndContentAvailability();
    std::cout << "[PASS] JSON validation, preview, and exact content representation\n";

    TestWorkspaceInspectionOperationsAndSafety();
    std::cout << "[PASS] BF-005 bounded workspace and source inspection\n";

    TestRecoveryArtifactInspectionPolicy();
    std::cout << "[PASS] BF-010C recovery artifact inspection exclusions\n";

    TestInspectionToTargetedEditWorkflow();
    std::cout << "[PASS] BF-005 inspection-to-edit workflow with LF and CRLF\n";

    TestWorkspaceInspectionBenchmark();

    TestFormalDryRunIdentityAndCompactSummary();
    std::cout << "[PASS] BF-003 dry-run identity and compact summary\n";

    TestDryRunFingerprintInputsAndApprovals();
    std::cout << "[PASS] BF-003 fingerprint inputs, conflicts, and approvals\n";

    TestDelegatedEditReviewEvidence();
    std::cout << "[PASS] Delegated edit review evidence validation\n";
    TestDelegatedEditExecution();
    std::cout << "[PASS] Integrated delegated edit execution\n";
    TestAgentHostAdmission();
    std::cout << "[PASS] Trusted agent host admission and ledger boundary\n";
    TestExpectedSourceFingerprintPrecondition();
    std::cout << "[PASS] BF-006A expected source fingerprint precondition\n";

    TestExpectedPlanFingerprintApplyGuard();
    std::cout << "[PASS] BF-006B reviewed plan fingerprint apply guard\n";

    TestJsonStructuredDiagnostics();
    std::cout << "[PASS] Stable JSON diagnostic codes and source locations\n";

    TestJsonApprovalExecutionAndFilesystemFailures();
    TestTargetedEditJsonApprovalAndStaleProtection();
    TestTargetedEditLargeFileBenchmark();
    std::cout << "[PASS] JSON approvals, execution accounting, and filesystem failures\n";

    TestBoundedRecoveryJsonOutput();
    std::cout << "[PASS] BF-010A bounded recovery JSON output boundaries\n";

    TestJournalBackedCliApply();
    std::cout << "[PASS] BF-009B opt-in journal-backed CLI apply\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cerr << "[FAIL] Unhandled test exception: " << error.what() << '\n';
    return 1;
}
