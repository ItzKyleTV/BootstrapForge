#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>
#include "../../Infrastructure/src/Generation/CreationRecoveryCodecInternal.hpp"
#include "../../Infrastructure/src/Generation/CreationRecoveryInspectionTestAccess.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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
    using namespace Infrastructure::Generation;

    class TemporaryWorkspace final
    {
    public:
        explicit TemporaryWorkspace(std::optional<std::uint64_t> operationOverride = {})
        {
            static std::atomic<unsigned long long> next{0};
            for (unsigned attempt = 0; attempt < 100; ++attempt)
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("BootstrapForge-CreationRecoveryInspection-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                        "-" + std::to_string(next.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) break;
                if (attempt == 99)
                    Tests::Require(false, "isolated creation inspection workspace should be created");
            }
            m_journals = m_path / ".bootstrapforge" / "journals";
            std::filesystem::create_directories(m_journals);
            if (operationOverride)
                m_operationId = *operationOverride;
            else
            {
                static std::atomic<std::uint64_t> operation{830'000};
                m_operationId = operation.fetch_add(1);
            }
        }

        ~TemporaryWorkspace()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }

        [[nodiscard]] const std::filesystem::path& Path() const noexcept { return m_path; }
        [[nodiscard]] const std::filesystem::path& Journals() const noexcept { return m_journals; }
        [[nodiscard]] std::uint64_t OperationId() const noexcept { return m_operationId; }
        void SetRelativePath(std::filesystem::path path) { m_relativePath = std::move(path); }
        [[nodiscard]] std::filesystem::path IntentPath() const
        { return m_journals / ("create-intent-" + std::to_string(m_operationId) + ".bfjournal"); }
        [[nodiscard]] std::filesystem::path StageRecordPath() const
        { return m_journals / ("create-stage-" + std::to_string(m_operationId) + ".bfjournal"); }
        [[nodiscard]] std::filesystem::path StagePath() const
        { return TargetPath().parent_path() / (".bf-journal-stage-" + std::to_string(m_operationId) + "-0.tmp"); }
        [[nodiscard]] std::filesystem::path TargetPath() const { return m_path / m_relativePath; }

    private:
        std::filesystem::path m_path;
        std::filesystem::path m_journals;
        std::filesystem::path m_relativePath = "new.bin";
        std::uint64_t m_operationId = 0;
    };

    void WriteBytes(const std::filesystem::path& path, std::span<const std::byte> bytes)
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        Tests::Require(static_cast<bool>(output), "isolated fixture file should open for writing");
        if (!bytes.empty())
            output.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "isolated fixture file should retain exact bytes");
    }

    void WriteText(const std::filesystem::path& path, std::string_view bytes)
    {
        WriteBytes(path, std::as_bytes(std::span(bytes.data(), bytes.size())));
    }

    std::vector<std::byte> ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        Tests::Require(static_cast<bool>(input), "fixture record should be readable");
        std::vector<char> raw(std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>{});
        std::vector<std::byte> bytes(raw.size());
        for (std::size_t index = 0; index < raw.size(); ++index)
            bytes[index] = static_cast<std::byte>(static_cast<unsigned char>(raw[index]));
        return bytes;
    }

#ifdef _WIN32
    std::string PhysicalId(const std::filesystem::path& path, bool directory)
    {
        HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0) |
                FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        Tests::Require(handle != INVALID_HANDLE_VALUE, "fixture physical identity should open");
        FILE_ID_INFO info{};
        const BOOL okay = GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof(info));
        CloseHandle(handle);
        Tests::Require(okay != FALSE, "fixture physical identity should be available");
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
#endif

    std::string ManifestFor(std::string_view desired, std::string_view relativePath = "new.bin")
    {
        nlohmann::json manifest;
        manifest["version"] = 1;
        manifest["resources"] = nlohmann::json::array({
            nlohmann::json{{"id", "new-file"}, {"path", "/" + std::string(relativePath)},
                {"kind", "file"}, {"content", std::string(desired)}}});
        manifest["relationships"] = nlohmann::json::array();
        return manifest.dump();
    }

#ifdef _WIN32
    struct Fixture final
    {
        TemporaryWorkspace Workspace;
        std::string DesiredBytes;
        std::vector<std::byte> IntentBytes;
        std::vector<std::byte> StageRecordBytes;
        CreationRecoveryCodec Codec;

        explicit Fixture(std::string desired, std::string relativePath = "new.bin",
            std::optional<std::uint64_t> operationOverride = {})
            : Workspace(operationOverride), DesiredBytes(std::move(desired))
        {
            Workspace.SetRelativePath(std::filesystem::path(relativePath));
            std::filesystem::create_directories(Workspace.TargetPath().parent_path());
            auto validatedDesired = Infrastructure::Validation::DesiredManifestValidator{}.ValidateBytes(
                ManifestFor(DesiredBytes, relativePath));
            Tests::Require(validatedDesired.Status() ==
                Application::Manifest::DesiredManifestValidationStatus::Ready,
                "creation recovery inspection manifest should validate");
            auto snapshot = Infrastructure::Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(
                Workspace.Path());
            Tests::Require(snapshot.Status == Infrastructure::Filesystem::PhysicalSnapshotStatus::Complete,
                "creation recovery inspection workspace scan should complete");
            auto preview = Infrastructure::Reconciliation::ReconciliationPreviewBuilder{}.Build(
                validatedDesired, snapshot);
            Tests::Require(preview.Status() ==
                Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready,
                "creation recovery inspection preview should be ready");
            auto prepared = ExactFileCreationIntentPreparer{}.Prepare(
                validatedDesired, preview, relativePath);
            Tests::Require(prepared.Succeeded(),
                "creation recovery inspection intent should be ready");
            auto encoded = Codec.PrepareIntent(*prepared.Intent, Workspace.OperationId(),
                PhysicalId(Workspace.Journals(), true));
            Tests::Require(encoded.Succeeded(),
                "creation recovery intent codec should encode the isolated intent");
            IntentBytes.assign(encoded.Record->EncodedBytes().begin(),
                encoded.Record->EncodedBytes().end());
        }

        void WriteIntent() const { WriteBytes(Workspace.IntentPath(), IntentBytes); }

        void CreateUnpairedStageObject(std::string_view bytes) const
        {
            WriteText(Workspace.StagePath(), bytes);
        }

        void CreateStageAndRecord()
        {
            WriteText(Workspace.StagePath(), DesiredBytes);
            const auto decoded = Codec.DecodeIntent(IntentBytes);
            Tests::Require(decoded.Succeeded(), "fixture intent should decode before stage encoding");
            const auto hash = Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(DesiredBytes.data(), DesiredBytes.size())));
            const auto stage = Codec.PrepareStageRecord(*decoded.Record,
                {PhysicalId(Workspace.StagePath(), false), DesiredBytes.size(), hash});
            Tests::Require(stage.Succeeded(), "fixture stage record should encode");
            StageRecordBytes.assign(stage.Record->EncodedBytes().begin(),
                stage.Record->EncodedBytes().end());
            WriteBytes(Workspace.StageRecordPath(), StageRecordBytes);
        }

        void WriteStageRecordOnly()
        {
            CreateStageAndRecord();
            std::error_code ignored;
            std::filesystem::remove(Workspace.StagePath(), ignored);
            Tests::Require(!ignored, "stage-only fixture should remove its stage object");
        }

        void InstallStage()
        {
            std::filesystem::rename(Workspace.StagePath(), Workspace.TargetPath());
        }
    };

    CreationRecoveryInspectionResult Inspect(const Fixture& fixture,
        const CreationRecoveryInspectionLimits& limits = {})
    {
        return RecoveryJournalStore{}.InspectCreationRecovery(
            fixture.Workspace.Path(), fixture.Workspace.OperationId(), limits);
    }

    struct BoundaryCreate final
    {
        std::filesystem::path RelativePath;
        std::string Bytes;
        bool Created = false;
    };

    void CreateFileAtFinalVerificationBoundary(
        const std::filesystem::path& workspaceRoot, void* opaque) noexcept
    {
        auto* create = static_cast<BoundaryCreate*>(opaque);
        if (create == nullptr) return;
        const auto fullPath = workspaceRoot / create->RelativePath;
        HANDLE file = CreateFileW(fullPath.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        create->Created = WriteFile(file, create->Bytes.data(),
            static_cast<DWORD>(create->Bytes.size()), &written, nullptr) != FALSE &&
            written == create->Bytes.size();
        CloseHandle(file);
    }

    struct PinnedWriterAttempt final
    {
        std::filesystem::path RelativePath;
        bool DeniedBySharing = false;
    };

    void AttemptWritableOpenAtFinalVerificationBoundary(
        const std::filesystem::path& workspaceRoot, void* opaque) noexcept
    {
        auto* attempt = static_cast<PinnedWriterAttempt*>(opaque);
        if (attempt == nullptr) return;
        const auto fullPath = workspaceRoot / attempt->RelativePath;
        HANDLE file = CreateFileW(fullPath.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
        {
            attempt->DeniedBySharing = GetLastError() == ERROR_SHARING_VIOLATION;
            return;
        }
        CloseHandle(file);
    }

    void TestFinalDirectoryRevalidationKeepsEvidenceStableAndHonorsExactCaps()
    {
        Fixture fixture("directory evidence");
        fixture.WriteIntent();
        CreationRecoveryInspectionLimits baselineLimits;
        // This keeps DirectoryEvidence's initial capacity at eight. The
        // root-level intent produces six distinct retained name observations;
        // final checks must reuse them without appending/reallocating.
        baselineLimits.Codec.MaxParents = 0;
        const auto baseline = Inspect(fixture, baselineLimits);
        Tests::Require(baseline.Status() == CreationRecoveryInspectionStatus::Complete &&
            baseline.FinalVerificationPassed() &&
            baseline.Metrics().DirectoryQueryCalls >= 12,
            "root-level final revalidation should revisit the bounded initial directory evidence set");

        auto exactLimits = baselineLimits;
        exactLimits.MaxDirectoryQueryCalls = baseline.Metrics().DirectoryQueryCalls;
        exactLimits.MaxMetadataBytes = baseline.Metrics().MetadataTextBytesReserved;
        exactLimits.MaxStreamMetadataQueryBytes =
            baseline.Metrics().StreamMetadataBytesReserved;
        const auto exact = Inspect(fixture, exactLimits);
        Tests::Require(exact.Status() == CreationRecoveryInspectionStatus::Complete &&
            exact.FinalVerificationPassed() &&
            exact.Metrics().DirectoryQueryCalls == exactLimits.MaxDirectoryQueryCalls &&
            exact.Metrics().MetadataTextBytesReserved == exactLimits.MaxMetadataBytes &&
            exact.Metrics().StreamMetadataBytesReserved ==
                exactLimits.MaxStreamMetadataQueryBytes &&
            exact.Metrics().StreamMetadataBytesObserved <=
                exact.Metrics().StreamMetadataBytesReserved,
            "exact directory, retained-text, and separate stream-query budgets should complete");

        auto shortDirectory = exactLimits;
        --shortDirectory.MaxDirectoryQueryCalls;
        const auto directoryLimited = Inspect(fixture, shortDirectory);
        Tests::Require(directoryLimited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            !directoryLimited.FinalVerificationPassed() &&
            directoryLimited.Metrics().DirectoryQueryCalls <=
                shortDirectory.MaxDirectoryQueryCalls,
            "one-under directory query cap must stop final revalidation without claiming completion");

        auto shortText = exactLimits;
        --shortText.MaxMetadataBytes;
        const auto textLimited = Inspect(fixture, shortText);
        Tests::Require(textLimited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            textLimited.Metrics().MetadataTextBytesReserved <= shortText.MaxMetadataBytes,
            "one-under retained-text cap must fail before exceeding the text budget");

        auto shortStream = exactLimits;
        --shortStream.MaxStreamMetadataQueryBytes;
        const auto streamLimited = Inspect(fixture, shortStream);
        Tests::Require(streamLimited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            streamLimited.Metrics().StreamMetadataBytesReserved <=
                shortStream.MaxStreamMetadataQueryBytes &&
            !streamLimited.FinalVerificationPassed(),
            "one-under stream query reservation must fail separately from retained text");
    }

    void TestFinalRevalidationDetectsCompetingLeafAndRecord()
    {
        Fixture objectRace("recorded target bytes");
        objectRace.WriteIntent();
        BoundaryCreate createObject{"new.bin", "concurrent target"};
        Detail::CreationRecoveryInspectionTestHooks objectHooks{
            &CreateFileAtFinalVerificationBoundary};
        const auto objectResult = Detail::CreationRecoveryInspectionTestAccess::Inspect(
            RecoveryJournalStore{}, objectRace.Workspace.Path(),
            objectRace.Workspace.OperationId(), {}, objectHooks, &createObject);
        Tests::Require(createObject.Created &&
            objectResult.Status() == CreationRecoveryInspectionStatus::Blocked &&
            objectResult.Reason() == CreationRecoveryInspectionReason::FinalVerificationFailed &&
            objectResult.Conclusion() == CreationRecoveryConclusion::ObservationBlocked &&
            !objectResult.FinalVerificationPassed() &&
            std::filesystem::exists(objectRace.Workspace.TargetPath()),
            "a competing absent-target creation must invalidate the observation before return");

        Fixture recordRace("record appearance");
        BoundaryCreate createRecord{
            std::filesystem::path(".bootstrapforge") / "journals" /
                recordRace.Workspace.IntentPath().filename(),
            "appeared during inspection"};
        Detail::CreationRecoveryInspectionTestHooks recordHooks{
            &CreateFileAtFinalVerificationBoundary};
        const auto recordResult = Detail::CreationRecoveryInspectionTestAccess::Inspect(
            RecoveryJournalStore{}, recordRace.Workspace.Path(),
            recordRace.Workspace.OperationId(), {}, recordHooks, &createRecord);
        Tests::Require(createRecord.Created &&
            recordResult.Status() == CreationRecoveryInspectionStatus::Blocked &&
            recordResult.Reason() == CreationRecoveryInspectionReason::FinalVerificationFailed &&
            recordResult.Conclusion() == CreationRecoveryConclusion::ObservationBlocked &&
            !recordResult.FinalVerificationPassed() &&
            recordResult.IntentRecord().State() == CreationRecoveryRecordState::Absent,
            "a newly appearing derived record must be detected without opening or trusting it");
    }

    void TestPinnedRecordWriterRefusalAndRelease()
    {
        Fixture fixture("pinned record");
        fixture.WriteIntent();
        PinnedWriterAttempt attempt{
            std::filesystem::path(".bootstrapforge") / "journals" /
                fixture.Workspace.IntentPath().filename()};
        Detail::CreationRecoveryInspectionTestHooks hooks{
            &AttemptWritableOpenAtFinalVerificationBoundary};
        const auto result = Detail::CreationRecoveryInspectionTestAccess::Inspect(
            RecoveryJournalStore{}, fixture.Workspace.Path(),
            fixture.Workspace.OperationId(), {}, hooks, &attempt);
        Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Complete &&
            result.FinalVerificationPassed() && attempt.DeniedBySharing,
            "the pinned read-only record handle should refuse a concurrent writable open");

        HANDLE released = CreateFileW(fixture.Workspace.IntentPath().c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Tests::Require(released != INVALID_HANDLE_VALUE,
            "all inspector record pins should be released before the result returns");
        CloseHandle(released);
    }

    void TestNoRecordsAndIntentOnly()
    {
        Fixture empty(std::string("\0", 1));
        auto none = Inspect(empty);
        Tests::Require(none.Status() == CreationRecoveryInspectionStatus::Complete &&
            none.FinalVerificationPassed() &&
            none.Conclusion() == CreationRecoveryConclusion::NoRecordEvidence &&
            none.IntentRecord().State() == CreationRecoveryRecordState::Absent &&
            none.StageRecord().State() == CreationRecoveryRecordState::Absent &&
            none.Destination().State() == CreationRecoveryObjectState::NotObserved,
            "no record evidence must not infer or inspect a target (status=" +
            std::to_string(static_cast<int>(none.Status())) + ", conclusion=" +
            std::to_string(static_cast<int>(none.Conclusion())) + ", reason=" +
            std::to_string(static_cast<int>(none.Reason())) + ", final=" +
            std::to_string(none.FinalVerificationPassed()) + ", diagnostic=" + none.Diagnostic() + ")");

        empty.WriteIntent();
        const auto before = ReadBytes(empty.Workspace.IntentPath());
        auto intentOnly = Inspect(empty);
        Tests::Require(intentOnly.Status() == CreationRecoveryInspectionStatus::Complete &&
            intentOnly.FinalVerificationPassed() &&
            intentOnly.Conclusion() == CreationRecoveryConclusion::IntentOnlyNoObjectsObserved &&
            intentOnly.IntentRecord().State() == CreationRecoveryRecordState::Valid &&
            intentOnly.StageRecord().State() == CreationRecoveryRecordState::Absent &&
            intentOnly.PairValidated() == false &&
            intentOnly.Destination().State() == CreationRecoveryObjectState::Absent &&
            intentOnly.StageLeaf().State() == CreationRecoveryObjectState::Absent,
            "a valid intent with no current objects should be classified without ownership claims");
        Tests::Require(intentOnly.IntentRecord().RelativeLocator() ==
                ".bootstrapforge/journals/create-intent-" +
                    std::to_string(empty.Workspace.OperationId()) + ".bfjournal" &&
            intentOnly.Diagnostic().find(empty.Workspace.Path().string()) == std::string::npos &&
            intentOnly.Diagnostic().find(empty.DesiredBytes) == std::string::npos,
            "the summary should use a safe relative locator without absolute paths or snapshots");
        Tests::Require(ReadBytes(empty.Workspace.IntentPath()) == before &&
            !std::filesystem::exists(empty.Workspace.TargetPath()) &&
            !std::filesystem::exists(empty.Workspace.StagePath()),
            "inspection must leave source and recovery artifacts unchanged");

        Fixture zeroId("zero operation identifier", "new.bin", std::uint64_t{0});
        zeroId.WriteIntent();
        const auto zeroResult = Inspect(zeroId);
        Tests::Require(zeroResult.Status() == CreationRecoveryInspectionStatus::Complete &&
            zeroResult.OperationId() == 0 &&
            zeroResult.IntentRecord().State() == CreationRecoveryRecordState::Valid &&
            zeroResult.IntentRecord().RelativeLocator() ==
                ".bootstrapforge/journals/create-intent-0.bfjournal",
            "zero is a valid uint64 operation identifier consistently accepted by codec and inspector");
    }

    void TestStageOnlyIsUnpairedAndDoesNotTraverseTarget()
    {
        Fixture fixture("stage bytes");
        fixture.WriteStageRecordOnly();
        const auto result = Inspect(fixture);
        Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Complete &&
            result.FinalVerificationPassed() &&
            result.Conclusion() == CreationRecoveryConclusion::StageRecordUnpaired &&
            result.IntentRecord().State() == CreationRecoveryRecordState::Absent &&
            result.StageRecord().State() == CreationRecoveryRecordState::Valid &&
            result.Destination().State() == CreationRecoveryObjectState::NotObserved &&
            result.StageLeaf().State() == CreationRecoveryObjectState::NotObserved,
            "a standalone stage record must remain unpaired evidence without target traversal");
        Tests::Require(!std::filesystem::exists(fixture.Workspace.TargetPath()) &&
            !std::filesystem::exists(fixture.Workspace.StagePath()),
            "unpaired stage inspection must not create target objects");
    }

    void TestPairedStageAndInstalledStates()
    {
        Fixture stageFixture(std::string("\0binary", 7));
        stageFixture.WriteIntent();
        stageFixture.CreateStageAndRecord();
        const auto stageBefore = ReadBytes(stageFixture.Workspace.StageRecordPath());
        auto staged = Inspect(stageFixture);
        Tests::Require(staged.Status() == CreationRecoveryInspectionStatus::Complete &&
            staged.FinalVerificationPassed() && staged.PairValidated() &&
            staged.Conclusion() == CreationRecoveryConclusion::PairedStagePresentDestinationAbsent &&
            staged.StageLeaf().State() ==
                CreationRecoveryObjectState::MatchesPairedStageIdentityAndBytes &&
            staged.Destination().State() == CreationRecoveryObjectState::Absent,
            "paired stage fixture should report a matching staged object and absent destination");
        Tests::Require(ReadBytes(stageFixture.Workspace.StageRecordPath()) == stageBefore,
            "paired stage inspection must not alter encoded records");

        Fixture installedFixture("installed bytes");
        installedFixture.WriteIntent();
        installedFixture.CreateStageAndRecord();
        installedFixture.InstallStage();
        auto installed = Inspect(installedFixture);
        Tests::Require(installed.Status() == CreationRecoveryInspectionStatus::Complete &&
            installed.FinalVerificationPassed() && installed.PairValidated() &&
            installed.Conclusion() == CreationRecoveryConclusion::PairedDestinationPresentStageAbsent &&
            installed.Destination().State() ==
                CreationRecoveryObjectState::MatchesPairedStageIdentityAndBytes &&
            installed.StageLeaf().State() == CreationRecoveryObjectState::Absent,
            "renamed stage fixture should report the same physical file at the destination");
        Tests::Require(std::filesystem::exists(installedFixture.Workspace.TargetPath()) &&
            !std::filesystem::exists(installedFixture.Workspace.StagePath()),
            "inspection must not change the installed fixture state");

        Fixture bothAbsent("no objects");
        bothAbsent.WriteIntent();
        bothAbsent.CreateStageAndRecord();
        std::filesystem::remove(bothAbsent.Workspace.StagePath());
        const auto ambiguous = Inspect(bothAbsent);
        Tests::Require(ambiguous.Status() == CreationRecoveryInspectionStatus::Complete &&
            ambiguous.PairValidated() &&
            ambiguous.Conclusion() == CreationRecoveryConclusion::BothObjectsAbsentAmbiguous,
            "a valid record pair with neither object present is ambiguous, not proof of rollback");
    }

    void TestIntentOnlyContentAndConflicts()
    {
        Fixture exact("same bytes");
        exact.WriteIntent();
        WriteText(exact.Workspace.TargetPath(), exact.DesiredBytes);
        auto unpaired = Inspect(exact);
        Tests::Require(unpaired.Status() == CreationRecoveryInspectionStatus::Complete &&
            unpaired.Conclusion() == CreationRecoveryConclusion::DestinationPresentWithoutStageBinding &&
            unpaired.Destination().State() == CreationRecoveryObjectState::ContentMatchesUnpaired,
            "matching content without phase-two identity must remain unpaired");

        Fixture diverged("12345678");
        diverged.WriteIntent();
        WriteText(diverged.Workspace.TargetPath(), "abcdefgh");
        auto different = Inspect(diverged);
        Tests::Require(different.Status() == CreationRecoveryInspectionStatus::Complete &&
            different.Destination().State() == CreationRecoveryObjectState::DifferentBytes &&
            different.Destination().ObservedBlake3().has_value(),
            "same-sized divergent bytes should have a bounded observed hash");

        Fixture differentSizeStage("recorded-bytes");
        differentSizeStage.WriteIntent();
        differentSizeStage.CreateUnpairedStageObject("x");
        const auto differentSizeStageResult = Inspect(differentSizeStage);
        Tests::Require(differentSizeStageResult.Status() == CreationRecoveryInspectionStatus::Complete &&
            differentSizeStageResult.Destination().State() == CreationRecoveryObjectState::Absent &&
            differentSizeStageResult.StageLeaf().State() == CreationRecoveryObjectState::DifferentBytes &&
            differentSizeStageResult.Conclusion() == CreationRecoveryConclusion::ObjectOrRecordMismatch,
            "a different-sized unpaired stage with absent destination is a mismatch, not a both-present conflict");

        Fixture sameSizeStage("12345678");
        sameSizeStage.WriteIntent();
        sameSizeStage.CreateUnpairedStageObject("abcdefgh");
        const auto sameSizeStageResult = Inspect(sameSizeStage);
        Tests::Require(sameSizeStageResult.Status() == CreationRecoveryInspectionStatus::Complete &&
            sameSizeStageResult.Destination().State() == CreationRecoveryObjectState::Absent &&
            sameSizeStageResult.StageLeaf().State() == CreationRecoveryObjectState::DifferentBytes &&
            sameSizeStageResult.StageLeaf().ObservedBlake3().has_value() &&
            sameSizeStageResult.Conclusion() == CreationRecoveryConclusion::ObjectOrRecordMismatch,
            "a same-sized divergent unpaired stage with absent destination is a mismatch without ownership claims");

        Fixture both("two objects");
        both.WriteIntent();
        both.CreateStageAndRecord();
        WriteText(both.Workspace.TargetPath(), both.DesiredBytes);
        auto conflict = Inspect(both);
        Tests::Require(conflict.Status() == CreationRecoveryInspectionStatus::Complete &&
            conflict.Conclusion() == CreationRecoveryConclusion::BothObjectsPresentConflict &&
            conflict.Destination().State() == CreationRecoveryObjectState::ContentMatchesDifferentIdentity &&
            conflict.StageLeaf().State() ==
                CreationRecoveryObjectState::MatchesPairedStageIdentityAndBytes,
            "both present objects must be reported as conflict even when one matches the pair");

        Fixture sameIdDifferentBytes("original");
        sameIdDifferentBytes.WriteIntent();
        sameIdDifferentBytes.CreateStageAndRecord();
        WriteText(sameIdDifferentBytes.Workspace.StagePath(), "modified");
        const auto altered = Inspect(sameIdDifferentBytes);
        Tests::Require(altered.Status() == CreationRecoveryInspectionStatus::Complete &&
            altered.PairValidated() &&
            altered.StageLeaf().State() == CreationRecoveryObjectState::IdentityMatchesButBytesDiffer &&
            altered.Conclusion() == CreationRecoveryConclusion::ObjectOrRecordMismatch,
            "same stage identity with changed bytes must be distinguished from a content match");

        Fixture binaryObserved("valid desired");
        binaryObserved.WriteIntent();
        std::string arbitraryBytes("\0\xff", 2);
        arbitraryBytes.append(binaryObserved.DesiredBytes.size() - arbitraryBytes.size(), 'x');
        Detail::CreationRecoveryIntentProjection observedIntent;
        CreationRecoveryError projectionError{};
        Tests::Require(Detail::ProjectCreationIntent(binaryObserved.IntentBytes, {},
                observedIntent, projectionError) &&
            observedIntent.DesiredSize == arbitraryBytes.size(),
            "binary observation fixture should use the exact recorded byte length");
        WriteText(binaryObserved.Workspace.TargetPath(), arbitraryBytes);
        const auto arbitrary = Inspect(binaryObserved);
        Tests::Require(arbitrary.Status() == CreationRecoveryInspectionStatus::Complete &&
            arbitrary.Destination().State() == CreationRecoveryObjectState::DifferentBytes &&
            arbitrary.Destination().ObservedBytes() == arbitraryBytes.size() &&
            arbitrary.Destination().ObservedBlake3().has_value(),
            "native observations must hash arbitrary target bytes without exposing them (status=" +
            std::to_string(static_cast<int>(arbitrary.Status())) + ", reason=" +
            std::to_string(static_cast<int>(arbitrary.Reason())) + ", object=" +
            std::to_string(static_cast<int>(arbitrary.Destination().State())) + ", diagnostic=" +
            arbitrary.Diagnostic() + ", observedBytes=" +
            (arbitrary.Destination().ObservedBytes().has_value()
                ? std::to_string(*arbitrary.Destination().ObservedBytes()) : "none") +
            ", expectedBytes=" + std::to_string(binaryObserved.DesiredBytes.size()) +
            ", read=" + std::to_string(arbitrary.Metrics().ObjectBytesRead) + ")");
    }

    void TestNestedParentReplacementAndUnpairedStage()
    {
        Fixture nested("nested desired", "nested/new.bin");
        nested.WriteIntent();
        const auto moved = nested.Workspace.Path() / "nested-old";
        std::filesystem::rename(nested.Workspace.TargetPath().parent_path(), moved);
        std::filesystem::create_directory(nested.Workspace.TargetPath().parent_path());
        const auto replaced = Inspect(nested);
        Tests::Require(replaced.Status() == CreationRecoveryInspectionStatus::Blocked &&
            replaced.Reason() == CreationRecoveryInspectionReason::WrongParentChain &&
            replaced.Destination().State() == CreationRecoveryObjectState::Unverifiable &&
            replaced.Destination().Reason() == CreationRecoveryInspectionReason::WrongParentChain,
            "a replacement parent with the same path must not satisfy recorded parent identity (status=" +
            std::to_string(static_cast<int>(replaced.Status())) + ", reason=" +
            std::to_string(static_cast<int>(replaced.Reason())) + ", object=" +
            std::to_string(static_cast<int>(replaced.Destination().State())) + ", diagnostic=" +
            replaced.Diagnostic() + ")");

        Fixture unpaired("unpaired stage");
        unpaired.WriteIntent();
        WriteText(unpaired.Workspace.StagePath(), unpaired.DesiredBytes);
        const auto stage = Inspect(unpaired);
        Tests::Require(stage.Status() == CreationRecoveryInspectionStatus::Complete &&
            stage.Conclusion() == CreationRecoveryConclusion::IntentOnlyStageUnpaired &&
            stage.StageLeaf().State() == CreationRecoveryObjectState::ContentMatchesUnpaired &&
            stage.Destination().State() == CreationRecoveryObjectState::Absent,
            "an intent-only stage object is content evidence, not paired ownership proof");
    }

    void TestHardLinkAndReparseObjectsFailClosed()
    {
        Fixture hardlink("hard link bytes");
        hardlink.WriteIntent();
        WriteText(hardlink.Workspace.TargetPath(), hardlink.DesiredBytes);
        const auto alias = hardlink.Workspace.Path() / "unrelated-alias.bin";
        if (!CreateHardLinkW(alias.c_str(), hardlink.Workspace.TargetPath().c_str(), nullptr))
        {
            std::cout << "SKIP: filesystem could not create a hard-link alias fixture.\n";
        }
        else
        {
            const auto result = Inspect(hardlink);
            Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Blocked &&
                result.Destination().State() == CreationRecoveryObjectState::Unverifiable &&
                result.Destination().ObservedBlake3() == std::nullopt,
                "hard-linked destination must be refused before content is read");
        }

        Fixture outside("outside sentinel");
        WriteText(outside.Workspace.TargetPath(), outside.DesiredBytes);
        Fixture link("desired target");
        link.WriteIntent();
        std::error_code linkError;
        std::filesystem::create_symlink(outside.Workspace.TargetPath(),
            link.Workspace.TargetPath(), linkError);
        if (linkError)
        {
            std::cout << "SKIP: filesystem policy does not permit a final file symlink fixture.\n";
        }
        else
        {
            const auto result = Inspect(link);
            Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Blocked &&
                result.Destination().State() == CreationRecoveryObjectState::Unverifiable &&
                result.Destination().ObservedBlake3() == std::nullopt &&
                result.Diagnostic().find(outside.DesiredBytes) == std::string::npos,
                "final symlink must be refused without reading or exposing its target");
        }
    }

    void TestAlternateDataStreamIsRefused()
    {
        Fixture fixture("default stream");
        fixture.WriteIntent();
        WriteText(fixture.Workspace.TargetPath(), fixture.DesiredBytes);
        const std::wstring streamPath =
            fixture.Workspace.TargetPath().native() + L":codex-inspection-test";
        HANDLE stream = CreateFileW(streamPath.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (stream == INVALID_HANDLE_VALUE)
        {
            std::cout << "SKIP: filesystem does not support creating an alternate data stream fixture.\n";
            return;
        }
        constexpr char marker[] = "synthetic-stream-marker";
        DWORD written = 0;
        const BOOL wrote = WriteFile(stream, marker, sizeof(marker) - 1, &written, nullptr);
        CloseHandle(stream);
        Tests::Require(wrote != FALSE && written == sizeof(marker) - 1,
            "isolated ADS fixture should be written completely");
        const auto result = Inspect(fixture);
        Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Blocked &&
            result.Reason() == CreationRecoveryInspectionReason::UnsupportedTypeOrStream &&
            result.Destination().State() == CreationRecoveryObjectState::Unverifiable &&
            result.Diagnostic().find(marker) == std::string::npos,
            "named data streams must be refused without exposing their contents");
    }

    void TestMissingConventionalDirectoryIsNotNoEvidence()
    {
        TemporaryWorkspace workspace;
        std::filesystem::remove_all(workspace.Journals());
        const auto result = RecoveryJournalStore{}.InspectCreationRecovery(
            workspace.Path(), workspace.OperationId());
        Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Blocked &&
            result.Reason() == CreationRecoveryInspectionReason::JournalDirectoryUnavailable &&
            result.Conclusion() == CreationRecoveryConclusion::ObservationBlocked,
            "missing journal directory must not be misreported as no operation evidence");
        Tests::Require(!std::filesystem::exists(workspace.Journals()),
            "inspection must not recreate the missing conventional journal directory");
    }

    void TestVersionOneReplacementRecordIsNotCreationIntent()
    {
        Fixture fixture("new destination");
        const auto source = fixture.Workspace.Path() / "legacy-source.txt";
        WriteText(source, "old contents");
        Application::Generation::GenerationPlan plan;
        Application::Generation::GenerationPlanEntry entry;
        entry.Kind = Application::Generation::GenerationEntryKind::EditFile;
        entry.RelativePath = "legacy-source.txt";
        entry.Edits.push_back({Application::Generation::GenerationEditKind::Replace,
            "old", "new", {}});
        plan.AddEntry(std::move(entry));
        Infrastructure::Generation::GenerationExecutor executor;
        const auto preview = executor.Preview(plan, fixture.Workspace.Path());
        Tests::Require(preview.WorkspaceValid && !preview.HasConflicts(),
            "legacy-format separation fixture should have a safe isolated preview");
        const auto prepared = Infrastructure::Generation::RecoveryJournalCodec::PrepareRecord(
            plan, preview, "workspace://synthetic-v1-fixture");
        Tests::Require(prepared.Succeeded(), "legacy replacement record should encode");
        const auto encoded = Infrastructure::Generation::RecoveryJournalCodec::Encode(
            *prepared.Record);
        Tests::Require(encoded.Succeeded(), "legacy v1 replacement bytes should encode");
        WriteBytes(fixture.Workspace.IntentPath(), encoded.Bytes);
        const auto before = ReadBytes(fixture.Workspace.IntentPath());
        const auto result = Inspect(fixture);
        Tests::Require(result.Status() == CreationRecoveryInspectionStatus::Blocked &&
            result.IntentRecord().State() == CreationRecoveryRecordState::Invalid &&
            result.Destination().State() == CreationRecoveryObjectState::NotObserved &&
            ReadBytes(fixture.Workspace.IntentPath()) == before,
            "a valid v1 replacement record must not be interpreted as creation evidence");
    }

    void TestWrongWorkspaceAndBoundedRecordReads()
    {
        Fixture source("valid bytes");
        source.WriteIntent();
        TemporaryWorkspace other;
        std::filesystem::copy_file(source.Workspace.IntentPath(), other.IntentPath());
        auto wrong = RecoveryJournalStore{}.InspectCreationRecovery(
            other.Path(), other.OperationId());
        Tests::Require(wrong.Status() == CreationRecoveryInspectionStatus::Blocked &&
            wrong.IntentRecord().State() == CreationRecoveryRecordState::Invalid &&
            wrong.Reason() == CreationRecoveryInspectionReason::WrongWorkspace &&
            wrong.Destination().State() == CreationRecoveryObjectState::NotObserved,
            "a valid record copied to another workspace must not authorize target traversal");

        CreationRecoveryInspectionLimits exact;
        exact.MaxAggregateRecordReadBytes = source.IntentBytes.size() * 2;
        auto complete = Inspect(source, exact);
        Tests::Require(complete.Status() == CreationRecoveryInspectionStatus::Complete &&
            complete.Metrics().RecordBytesReserved == source.IntentBytes.size() * 2 &&
            complete.Metrics().RecordBytesRead == source.IntentBytes.size() * 2,
            "exact initial-plus-final record byte budget should succeed");

        CreationRecoveryInspectionLimits shortBudget;
        shortBudget.MaxAggregateRecordReadBytes = source.IntentBytes.size() * 2 - 1;
        auto limited = Inspect(source, shortBudget);
        Tests::Require(limited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            limited.Metrics().RecordBytesRead == 0 && !limited.FinalVerificationPassed(),
            "cap-minus-one record budget must fail before reading record contents");

        CreationRecoveryInspectionLimits shortCodecBudget;
        shortCodecBudget.MaxCodecValidationInputBytes = source.IntentBytes.size() - 1;
        auto codecLimited = Inspect(source, shortCodecBudget);
        Tests::Require(codecLimited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            codecLimited.Metrics().RecordBytesRead == 0 &&
            codecLimited.Metrics().CodecValidationInputBytesReserved == 0,
            "codec work cap-minus-one must fail before reading record contents");

        CreationRecoveryInspectionLimits oneDirectoryQuery;
        oneDirectoryQuery.MaxDirectoryQueryCalls = 1;
        const auto queryLimited = Inspect(source, oneDirectoryQuery);
        Tests::Require(queryLimited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            queryLimited.Metrics().DirectoryQueryCalls == 1 &&
            queryLimited.Metrics().RecordBytesRead == 0,
            "directory-query cap must stop before record bytes are read");
    }

    void TestObjectBudgetAndTamperRemainReadOnly()
    {
        Fixture fixture("object bytes");
        fixture.WriteIntent();
        WriteText(fixture.Workspace.TargetPath(), fixture.DesiredBytes);
        CreationRecoveryInspectionLimits exact;
        exact.MaxAggregateObjectReadBytes = fixture.DesiredBytes.size() * 2;
        auto complete = Inspect(fixture, exact);
        Tests::Require(complete.Status() == CreationRecoveryInspectionStatus::Complete &&
            complete.Metrics().ObjectBytesReserved == fixture.DesiredBytes.size() * 2 &&
            complete.Metrics().ObjectBytesRead == fixture.DesiredBytes.size() * 2,
            "exact initial-plus-final object byte budget should succeed");
        CreationRecoveryInspectionLimits shortBudget;
        shortBudget.MaxAggregateObjectReadBytes = fixture.DesiredBytes.size() * 2 - 1;
        auto limited = Inspect(fixture, shortBudget);
        Tests::Require(limited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            limited.Metrics().ObjectBytesRead == 0 && !limited.FinalVerificationPassed(),
            "cap-minus-one object budget must fail before content reads");

        CreationRecoveryInspectionLimits shortPerObject;
        shortPerObject.MaxObjectBytes = fixture.DesiredBytes.size() - 1;
        auto perObjectLimited = Inspect(fixture, shortPerObject);
        Tests::Require(perObjectLimited.Status() == CreationRecoveryInspectionStatus::Incomplete &&
            perObjectLimited.Metrics().ObjectBytesRead == 0 &&
            perObjectLimited.Destination().State() == CreationRecoveryObjectState::Unverifiable,
            "per-object cap-minus-one must preserve observed size without claiming content state");

        const auto before = ReadBytes(fixture.Workspace.IntentPath());
        auto corrupt = before;
        corrupt.back() ^= std::byte{0x80};
        WriteBytes(fixture.Workspace.IntentPath(), corrupt);
        const auto corruptedSnapshot = ReadBytes(fixture.Workspace.IntentPath());
        const auto invalid = Inspect(fixture);
        Tests::Require(invalid.Status() == CreationRecoveryInspectionStatus::Blocked &&
            invalid.IntentRecord().State() == CreationRecoveryRecordState::Invalid &&
            invalid.Destination().State() == CreationRecoveryObjectState::NotObserved &&
            ReadBytes(fixture.Workspace.IntentPath()) == corruptedSnapshot &&
            ReadBytes(fixture.Workspace.TargetPath()) ==
                std::vector<std::byte>(std::as_bytes(std::span(
                    fixture.DesiredBytes.data(), fixture.DesiredBytes.size())).begin(),
                    std::as_bytes(std::span(fixture.DesiredBytes.data(),
                        fixture.DesiredBytes.size())).end()),
            "corrupt intent must block traversal and remain unchanged");
    }
#endif
}

int main()
{
#ifndef _WIN32
    std::cout << "SKIP: native creation recovery inspection requires Windows handle APIs.\n";
    return 0;
#else
    const std::array tests{
        std::pair{"no records and intent only", &TestNoRecordsAndIntentOnly},
        std::pair{"stable final directory evidence and exact caps", &TestFinalDirectoryRevalidationKeepsEvidenceStableAndHonorsExactCaps},
        std::pair{"final revalidation detects appearing leaves and records", &TestFinalRevalidationDetectsCompetingLeafAndRecord},
        std::pair{"pinned record writer refusal and release", &TestPinnedRecordWriterRefusalAndRelease},
        std::pair{"stage only remains unpaired", &TestStageOnlyIsUnpairedAndDoesNotTraverseTarget},
        std::pair{"paired stage and installed states", &TestPairedStageAndInstalledStates},
        std::pair{"intent only content and conflicts", &TestIntentOnlyContentAndConflicts},
        std::pair{"nested parent replacement and unpaired stage", &TestNestedParentReplacementAndUnpairedStage},
        std::pair{"hard-link and reparse objects", &TestHardLinkAndReparseObjectsFailClosed},
        std::pair{"alternate data streams", &TestAlternateDataStreamIsRefused},
        std::pair{"missing conventional directory", &TestMissingConventionalDirectoryIsNotNoEvidence},
        std::pair{"v1 replacement separation", &TestVersionOneReplacementRecordIsNotCreationIntent},
        std::pair{"wrong workspace and bounded record reads", &TestWrongWorkspaceAndBoundedRecordReads},
        std::pair{"object budget and tamper", &TestObjectBudgetAndTamperRemainReadOnly}};
    for (const auto& [name, test] : tests)
    {
        try
        {
            test();
            std::cout << "PASS: " << name << '\n';
        }
        catch (const std::exception& error)
        {
            std::cerr << "FAIL: " << name << ": " << error.what() << '\n';
            return 1;
        }
    }
    std::cout << "PASS: 14 creation recovery inspection groups\n";
    return 0;
#endif
}
