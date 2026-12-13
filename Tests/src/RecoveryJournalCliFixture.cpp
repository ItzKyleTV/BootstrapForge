#include <BootstrapForge/Application/Generation/GenerationPlan.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <charconv>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <span>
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
    bool WriteBytes(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return output.good();
    }

    BootstrapForge::Application::Generation::GenerationPlan MakePlan()
    {
        using namespace BootstrapForge::Application::Generation;
        GenerationPlan plan;
        for (const auto* path : {"A.hpp", "B.hpp"})
        {
            GenerationPlanEntry entry;
            entry.Kind = GenerationEntryKind::EditFile;
            entry.RelativePath = path;
            entry.Edits.push_back({GenerationEditKind::Replace, "old", "new", {}});
            plan.AddEntry(std::move(entry));
        }
        return plan;
    }

#ifdef _WIN32
    std::string CreationPhysicalId(const std::filesystem::path& path, bool directory)
    {
        HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0) |
                FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return {};
        FILE_ID_INFO info{};
        const BOOL okay = GetFileInformationByHandleEx(handle, FileIdInfo,
            &info, sizeof(info));
        CloseHandle(handle);
        if (!okay) return {};
        constexpr char hex[] = "0123456789abcdef";
        std::string result = "bf-win-fileid-v1:";
        for (int shift = 56; shift >= 0; shift -= 8)
        {
            const auto value = static_cast<unsigned>((info.VolumeSerialNumber >> shift) & 0xff);
            result.push_back(hex[(value >> 4) & 0xf]);
            result.push_back(hex[value & 0xf]);
        }
        result.push_back(':');
        for (const UCHAR byte : info.FileId.Identifier)
        {
            result.push_back(hex[(byte >> 4) & 0xf]);
            result.push_back(hex[byte & 0xf]);
        }
        return result;
    }

    int RunCreationFixture(const std::filesystem::path& requestedWorkspace,
        std::uint64_t operationId, std::string_view scenario)
    {
        namespace Generation = BootstrapForge::Infrastructure::Generation;
        namespace Validation = BootstrapForge::Infrastructure::Validation;
        namespace Filesystem = BootstrapForge::Infrastructure::Filesystem;
        namespace Reconciliation = BootstrapForge::Infrastructure::Reconciliation;
        const auto workspace = std::filesystem::absolute(requestedWorkspace);
        const auto journalDirectory = workspace / ".bootstrapforge" / "journals";
        const auto intentPath = journalDirectory /
            ("create-intent-" + std::to_string(operationId) + ".bfjournal");
        const auto stageRecordPath = journalDirectory /
            ("create-stage-" + std::to_string(operationId) + ".bfjournal");
        const auto stagePath = workspace /
            (".bf-journal-stage-" + std::to_string(operationId) + "-0.tmp");
        const auto targetPath = workspace / "created.bin";
        constexpr char desiredRaw[] = "CREATION_FIXTURE_SECRET\0BINARY";
        const std::string_view desiredBytes(desiredRaw, sizeof(desiredRaw) - 1);

        std::filesystem::create_directories(journalDirectory);
        if (scenario == "empty" || scenario == "corrupt")
        {
            if (scenario == "corrupt")
            {
                std::ofstream output(intentPath, std::ios::binary | std::ios::trunc);
                output << "not a creation record";
                if (!output.good()) return 10;
            }
            return 0;
        }

        nlohmann::json manifest;
        manifest["version"] = 1;
        manifest["resources"] = nlohmann::json::array({nlohmann::json{
            {"id", "cli-create"}, {"path", "/created.bin"},
            {"kind", "file"}, {"content", std::string(desiredBytes.data(), desiredBytes.size())}}});
        manifest["relationships"] = nlohmann::json::array();
        auto desired = Validation::DesiredManifestValidator{}.ValidateBytes(manifest.dump());
        auto snapshot = Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(workspace);
        auto preview = Reconciliation::ReconciliationPreviewBuilder{}.Build(desired, snapshot);
        auto prepared = Generation::ExactFileCreationIntentPreparer{}.Prepare(
            desired, preview, "created.bin");
        const auto directoryId = CreationPhysicalId(journalDirectory, true);
        if (!prepared.Succeeded() || directoryId.empty()) return 11;
        Generation::CreationRecoveryCodec codec;
        auto encodedIntent = codec.PrepareIntent(*prepared.Intent, operationId, directoryId);
        if (!encodedIntent.Succeeded()) return 12;

        const auto write = [](const std::filesystem::path& path,
            std::span<const std::byte> bytes)
        {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            if (!output) return false;
            if (!bytes.empty())
                output.write(reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
            return output.good();
        };
        const auto writeText = [](const std::filesystem::path& path,
            std::string_view bytes)
        {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            return output.good();
        };
        if (scenario != "stage-only" &&
            !write(intentPath, encodedIntent.Record->EncodedBytes())) return 13;
        if (scenario == "intent-only")
        {
            return 0;
        }

        std::string stagedBytes(desiredBytes);
        if (scenario == "mismatch") stagedBytes.front() = 'X';
        if (!writeText(stagePath, stagedBytes)) return 15;
        auto stageHash = BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}
            .Compute(std::as_bytes(std::span(desiredBytes.data(), desiredBytes.size())));
        auto encodedStage = codec.PrepareStageRecord(*encodedIntent.Record,
            {CreationPhysicalId(stagePath, false), desiredBytes.size(), stageHash});
        if (!encodedStage.Succeeded() ||
            !write(stageRecordPath, encodedStage.Record->EncodedBytes())) return 16;
        if (scenario == "stage-only")
        {
            std::error_code ignored;
            std::filesystem::remove(stagePath, ignored);
            return ignored ? 18 : 0;
        }
        if (scenario == "paired-destination" || scenario == "conflict")
        {
            std::error_code error;
            std::filesystem::rename(stagePath, targetPath, error);
            if (error) return 17;
            if (scenario == "conflict" && !writeText(stagePath, desiredBytes)) return 18;
        }
        return 0;
    }
#endif
}

int Run(const std::filesystem::path& requestedWorkspace)
{
    const std::filesystem::path workspace = std::filesystem::absolute(requestedWorkspace);
    const auto journalDirectory = workspace / ".bootstrapforge" / "journals";
    if (!WriteBytes(workspace / "A.hpp", "old\r\n") ||
        !WriteBytes(workspace / "B.hpp", "old\n"))
    {
        std::cerr << "Could not create recovery fixture source files.\n";
        return 3;
    }
    std::filesystem::create_directories(journalDirectory);

    const auto plan = MakePlan();
    BootstrapForge::Infrastructure::Generation::GenerationExecutor executor;
    const auto preview = executor.Preview(plan, workspace);
    BootstrapForge::Infrastructure::Generation::RecoveryJournalStore store;
    const auto publication = store.Publish(plan, preview, workspace,
        journalDirectory, "inspection.bfjournal", [](const auto&) { return true; });
    if (!publication.Published)
    {
        std::cerr << "Could not publish the CLI inspection fixture: "
            << publication.DiagnosticCode << ": " << publication.Detail << '\n';
        return 4;
    }
    if (!WriteBytes(workspace / "A.hpp", "new\r\n"))
    {
        std::cerr << "Could not set the proposed fixture state.\n";
        return 5;
    }
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[])
{
    if (argc == 5 && std::wstring_view(argv[1]) == L"creation")
    {
        const std::wstring operationText(argv[3]);
        std::uint64_t operationId = 0;
        if (operationText.empty()) return 2;
        for (const wchar_t character : operationText)
        {
            if (character < L'0' || character > L'9' ||
                operationId > (UINT64_MAX - static_cast<std::uint64_t>(character - L'0')) / 10)
                return 2;
            operationId = operationId * 10 +
                static_cast<std::uint64_t>(character - L'0');
        }
        const std::wstring_view scenarioWide(argv[4]);
        std::string scenario;
        if (scenarioWide == L"empty") scenario = "empty";
        else if (scenarioWide == L"intent-only") scenario = "intent-only";
        else if (scenarioWide == L"stage-only") scenario = "stage-only";
        else if (scenarioWide == L"paired-stage") scenario = "paired-stage";
        else if (scenarioWide == L"paired-destination") scenario = "paired-destination";
        else if (scenarioWide == L"conflict") scenario = "conflict";
        else if (scenarioWide == L"mismatch") scenario = "mismatch";
        else if (scenarioWide == L"corrupt") scenario = "corrupt";
        else return 2;
        return RunCreationFixture(argv[2], operationId, scenario);
    }
    if (argc != 2)
    {
        std::cerr << "Expected one recovery fixture workspace path.\n";
        return 2;
    }
    return Run(argv[1]);
}
#else
int main(int argc, char* argv[])
{
    if (argc != 2)
    {
        std::cerr << "Expected one recovery fixture workspace path.\n";
        return 2;
    }
    return Run(argv[1]);
}
#endif
