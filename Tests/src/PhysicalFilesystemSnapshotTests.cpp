#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>
#include <Filesystem/PhysicalFilesystemSnapshotTestAccess.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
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
    using namespace Infrastructure::Filesystem;

    class TemporaryWorkspace final
    {
    public:
        TemporaryWorkspace()
        {
            static std::atomic<unsigned long long> sequence{0};
            const auto base = std::filesystem::temp_directory_path();
            for (int attempt = 0; attempt < 100; ++attempt)
            {
                m_path = base / ("BootstrapForge-PhysicalSnapshot-" +
                    std::to_string(sequence.fetch_add(1)) + "-" +
                    std::to_string(std::chrono::steady_clock::now()
                        .time_since_epoch().count()));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) return;
                if (error && error != std::errc::file_exists)
                    throw std::runtime_error("Could not create isolated snapshot fixture: " +
                        error.message());
            }
            throw std::runtime_error("Could not reserve a unique snapshot fixture directory.");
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

    void WriteBytes(const std::filesystem::path& path, std::string_view bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Tests::Require(output.good(), "snapshot test fixture bytes should be written");
    }

    std::string ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }

    PhysicalFilesystemSnapshot Scan(
        const std::filesystem::path& root,
        const PhysicalSnapshotLimits& limits = {})
    {
        return PhysicalFilesystemScanner{}.ScanDetailed(root, limits);
    }

    bool HasEvidence(const PhysicalFilesystemSnapshot& result, std::string_view path)
    {
        for (const auto& item : result.Evidence)
            if (item.RelativePath == path) return true;
        return false;
    }

    bool HasExcludedEvidence(
        const PhysicalFilesystemSnapshot& result,
        std::string_view path,
        PhysicalSnapshotExclusionReason reason)
    {
        for (const auto& item : result.ExcludedEvidence)
            if (item.RelativePath == path && item.Reason == reason) return true;
        return false;
    }

    const PhysicalSnapshotEvidence* FindEvidence(
        const PhysicalFilesystemSnapshot& result,
        std::string_view path)
    {
        for (const auto& item : result.Evidence)
            if (item.RelativePath == path) return &item;
        return nullptr;
    }

    void TestEmptyAndMissingRootsAreDistinct()
    {
        TemporaryWorkspace workspace;
        const auto empty = Scan(workspace.Path());
#ifdef _WIN32
        if (empty.Status != PhysicalSnapshotStatus::Complete)
        {
            std::cerr << "[DIAG] empty status=" << static_cast<int>(empty.Status);
            for (const auto& diagnostic : empty.Diagnostics)
                std::cerr << " code=" << static_cast<int>(diagnostic.Code)
                    << " path=" << diagnostic.RelativePath;
            std::cerr << '\n';
        }
        Tests::Require(empty.Status == PhysicalSnapshotStatus::Complete,
            "an existing empty fixed-volume directory should be complete");
        Tests::Require(empty.Model.Resources().empty() && empty.Evidence.empty(),
            "an empty directory should produce an empty physical model");
        Tests::Require(empty.RelationshipsOutOfScope && empty.Model.Relationships().empty(),
            "relationships must be explicitly outside this snapshot scope");
        Tests::Require(!empty.Root.PhysicalId.empty() && !empty.Root.CanonicalPath.empty(),
            "complete snapshot should carry a verified root identity");
        const auto missing = Scan(workspace.Path() / "missing-root");
        Tests::Require(missing.Status == PhysicalSnapshotStatus::Blocked,
            "a missing root must not masquerade as an empty complete workspace");
#else
        Tests::Require(empty.Status == PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows must fail closed where verified handle traversal is unavailable");
#endif
    }

    void TestExactBytesHashesAndDeterministicOrdering()
    {
        TemporaryWorkspace workspace;
        const std::string binary("\0A\r\n\xffZ", 6);
        WriteBytes(workspace.Path() / "z.bin", "last");
        WriteBytes(workspace.Path() / "nested" / "a.bin", binary);
        const auto beforeA = ReadBytes(workspace.Path() / "z.bin");
        const auto beforeB = ReadBytes(workspace.Path() / "nested" / "a.bin");
        const auto first = Scan(workspace.Path());
#ifdef _WIN32
        if (first.Status != PhysicalSnapshotStatus::Complete)
        {
            std::cerr << "[DIAG] exact-bytes status=" << static_cast<int>(first.Status)
                << " dirs=" << first.Metrics.DirectoriesRevalidated;
            for (const auto& diagnostic : first.Diagnostics)
                std::cerr << " code=" << static_cast<int>(diagnostic.Code)
                    << " path=" << diagnostic.RelativePath;
            std::cerr << '\n';
        }
        Tests::Require(first.Status == PhysicalSnapshotStatus::Complete,
            "ordinary fixed-volume files and directories should scan completely");
        Tests::Require(first.Evidence.size() == 3 && first.Model.Resources().size() == 3,
            "directories and regular files should have one model resource and evidence item each");
        Tests::Require(first.Evidence[0].RelativePath == "nested" &&
            first.Evidence[1].RelativePath == "nested/a.bin" &&
            first.Evidence[2].RelativePath == "z.bin",
            "evidence paths should be deterministically ordered");
        const auto* binaryEvidence = FindEvidence(first, "nested/a.bin");
        Tests::Require(binaryEvidence != nullptr && binaryEvidence->RawBlake3.has_value() &&
            binaryEvidence->RawSizeBytes == binary.size(),
            "file evidence should contain the exact raw size and BLAKE3 digest");
        Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        const auto expected = hasher.Compute(std::as_bytes(
            std::span(binary.data(), binary.size())));
        Tests::Require(binaryEvidence->RawBlake3 == expected,
            "raw BLAKE3 must include NUL and CRLF bytes exactly");
        Tests::Require(!binaryEvidence->PhysicalId.empty(),
            "every included file should have a verified physical identity");
        const auto* directory = FindEvidence(first, "nested");
        Tests::Require(directory != nullptr && !directory->RawBlake3.has_value(),
            "directory evidence must not pretend to have a raw file hash");
        Tests::Require(ReadBytes(workspace.Path() / "z.bin") == beforeA &&
            ReadBytes(workspace.Path() / "nested" / "a.bin") == beforeB,
            "read-only scanning must leave fixture bytes unchanged");

        const auto second = Scan(workspace.Path());
        Tests::Require(second.Status == PhysicalSnapshotStatus::Complete &&
            second.Evidence.size() == first.Evidence.size(),
            "repeat scan should produce the same complete inventory");
        for (std::size_t i = 0; i < first.Evidence.size(); ++i)
        {
            Tests::Require(first.Evidence[i].RelativePath == second.Evidence[i].RelativePath &&
                first.Evidence[i].Kind == second.Evidence[i].Kind &&
                first.Evidence[i].RawSizeBytes == second.Evidence[i].RawSizeBytes &&
                first.Evidence[i].RawBlake3 == second.Evidence[i].RawBlake3 &&
                first.Evidence[i].PhysicalId == second.Evidence[i].PhysicalId,
                "repeat scan evidence should be deterministic for an unchanged workspace");
        }
        const Domain::Models::Resource* binaryResource = nullptr;
        for (const auto& resource : first.Model.Resources())
        {
            if (resource.Path().Value().native() == L"/nested/a.bin")
            {
                binaryResource = &resource;
                break;
            }
        }
        Tests::Require(binaryResource != nullptr && !binaryResource->Id().Value().IsEmpty(),
            "logical resource identity should be populated for the binary file");
        Tests::Require(binaryResource->Id().Value() != expected,
            "logical resource identity must not be reused as the raw content fingerprint");
#else
        Tests::Require(first.Status == PhysicalSnapshotStatus::UnsupportedPlatform,
            "unsupported platforms should never return a complete scan");
#endif
    }

    void TestExplicitExclusionsAndProtectedJournalHardLink()
    {
        TemporaryWorkspace workspace;
        const std::string marker = "snapshot-secret-marker-4197";
        WriteBytes(workspace.Path() / ".git" / "objects" / "pack", marker);
        WriteBytes(workspace.Path() / ".bootstrapforge" / "state.json", "ordinary internal state");
        WriteBytes(workspace.Path() / ".bootstrapforge" / "journals" / "primary.bfjournal", marker);
        WriteBytes(workspace.Path() / ".bf-journal-stage-123-456.tmp", marker);
        WriteBytes(workspace.Path() / "safe.txt", "safe");
#ifdef _WIN32
        const auto journalBytes = ReadBytes(
            workspace.Path() / ".bootstrapforge" / "journals" / "primary.bfjournal");
        std::error_code symlinkError;
        std::filesystem::create_symlink(
            workspace.Path() / ".bootstrapforge" / "journals" / "primary.bfjournal",
            workspace.Path() / "journal-symlink.txt", symlinkError);
        if (symlinkError)
            std::cout << "[SKIP] Protected journal file-symlink case: "
                << symlinkError.message() << '\n';
        const bool symlinkCreated = !symlinkError;
        const auto withExclusions = Scan(workspace.Path());
        if (withExclusions.Status != PhysicalSnapshotStatus::Complete)
        {
            std::cerr << "[DIAG] exclusions status=" << static_cast<int>(withExclusions.Status);
            std::cerr << " dirs=" << withExclusions.Metrics.DirectoriesRevalidated;
            std::cerr << " visited=" << withExclusions.Metrics.EntriesVisited
                << " excluded=" << withExclusions.Metrics.EntriesExcluded
                << " exclusionEvidence=" << withExclusions.ExcludedEvidence.size();
            for (const auto& diagnostic : withExclusions.Diagnostics)
                std::cerr << " code=" << static_cast<int>(diagnostic.Code)
                    << " path=" << diagnostic.RelativePath;
            std::cerr << '\n';
        }
        Tests::Require(withExclusions.Status == PhysicalSnapshotStatus::Complete,
            "known excluded internal and recovery paths should not block the physical scope");
        Tests::Require(HasEvidence(withExclusions, "safe.txt") &&
            !HasEvidence(withExclusions, ".git/objects/pack") &&
            !HasEvidence(withExclusions, ".bootstrapforge/state.json") &&
            !HasEvidence(withExclusions, ".bootstrapforge/journals/primary.bfjournal") &&
            !HasEvidence(withExclusions, ".bf-journal-stage-123-456.tmp"),
            "internal metadata and protected journal artifacts must not be exposed as resources");
        Tests::Require(!HasEvidence(withExclusions, "journal-symlink.txt"),
            "a differently named final symlink must be excluded without following its journal target");
        Tests::Require(HasExcludedEvidence(withExclusions, ".git",
                PhysicalSnapshotExclusionReason::VersionControl) &&
            HasExcludedEvidence(withExclusions, ".bootstrapforge",
                PhysicalSnapshotExclusionReason::InternalMetadata) &&
            (!symlinkCreated || HasExcludedEvidence(withExclusions, "journal-symlink.txt",
                PhysicalSnapshotExclusionReason::ReparsePoint)) &&
            HasExcludedEvidence(withExclusions,
                ".bootstrapforge/journals/primary.bfjournal",
                PhysicalSnapshotExclusionReason::RecoveryArtifact),
            "excluded scope roots should have bounded relative path and kind evidence");
        Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        const auto protectedHash = hasher.Compute(std::as_bytes(
            std::span(marker.data(), marker.size())));
        for (const auto& item : withExclusions.Evidence)
            Tests::Require(item.RawBlake3 != protectedHash,
                "no evidence digest may expose protected journal bytes through an alias");
        for (const auto& resource : withExclusions.Model.Resources())
        {
            if (resource.Content())
                Tests::Require(resource.Content()->Value().find(marker) == std::string::npos,
                    "journal marker must not appear in returned model content");
        }

        const auto alias = workspace.Path() / "journal-alias.txt";
        std::error_code linkError;
        std::filesystem::create_hard_link(
            workspace.Path() / ".BOOTSTRAPFORGE" / "JOURNALS" / "PRIMARY.BFJOURNAL",
            alias, linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Hard-link protected-journal alias case: "
                << linkError.message() << '\n';
        }
        else
        {
            const auto aliased = Scan(workspace.Path());
            Tests::Require(aliased.Status == PhysicalSnapshotStatus::Blocked,
                "a differently named hard link to a protected journal must block the snapshot");
            Tests::Require(!HasEvidence(aliased, "journal-alias.txt"),
                "protected hard-link alias must not be returned as a scanned file");
            for (const auto& resource : aliased.Model.Resources())
            {
                if (resource.Content())
                    Tests::Require(resource.Content()->Value().find(marker) == std::string::npos,
                        "protected journal bytes must not be read through a hard-link alias");
            }
        }
        Tests::Require(ReadBytes(workspace.Path() / ".bootstrapforge" /
                "journals" / "primary.bfjournal") == journalBytes,
            "the snapshot must not modify the persisted journal");
        Tests::Require(Scan(workspace.Path() / ".bootstrapforge").Status ==
                PhysicalSnapshotStatus::Blocked,
            "an explicitly requested protected directory cannot become a new scan root");

        TemporaryWorkspace artifactDirectoryWorkspace;
        const std::string artifactMarker = "directory-artifact-secret-marker";
        const auto nestedArtifact = artifactDirectoryWorkspace.Path() /
            "dir.bfjournal" / "nested" / "snapshot.bin";
        WriteBytes(nestedArtifact, artifactMarker);
        const auto outsideAlias = artifactDirectoryWorkspace.Path() / "snapshot-alias.bin";
        std::error_code descendantLinkError;
        std::filesystem::create_hard_link(nestedArtifact, outsideAlias, descendantLinkError);
        if (descendantLinkError)
        {
            std::cout << "[SKIP] Hard-link under excluded recovery-directory case: "
                << descendantLinkError.message() << '\n';
        }
        else
        {
            const auto descendantAlias = Scan(artifactDirectoryWorkspace.Path());
            Tests::Require(descendantAlias.Status == PhysicalSnapshotStatus::Blocked,
                "a differently named hard link to a file below an excluded recovery directory must block");
            Tests::Require(!HasEvidence(descendantAlias, "snapshot-alias.bin") &&
                HasExcludedEvidence(descendantAlias, "dir.bfjournal",
                    PhysicalSnapshotExclusionReason::RecoveryArtifact),
                "the excluded recovery directory must be recorded and its hard-linked child not read");
        }
#else
        Tests::Require(withExclusions.Status == PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains unavailable");
#endif
    }

    void TestConfiguredScopeExclusions()
    {
        TemporaryWorkspace workspace;
        WriteBytes(workspace.Path() / "generated" / "large.bin",
            std::string(512, 'x'));
        WriteBytes(workspace.Path() / "visible.txt", "ok");

        PhysicalSnapshotLimits scopedLimits;
        scopedLimits.MaxFileBytes = 2;
        scopedLimits.MaxAggregateBytes = 2;
        scopedLimits.ExplicitScopeExclusions = {"generated"};
        Tests::Require(PhysicalFilesystemScanner::AreLimitsValid(scopedLimits),
            "one exact canonical scope exclusion is a valid bounded scan policy");
#ifdef _WIN32
        const auto scoped = Scan(workspace.Path(), scopedLimits);
        Tests::Require(scoped.Status == PhysicalSnapshotStatus::Complete &&
            scoped.ScanPolicyVersion == PhysicalSnapshotExplicitScopePolicyVersion,
            "explicit exclusions use their distinct policy and can skip oversized generated content");
        Tests::Require(HasExcludedEvidence(scoped, "generated",
                PhysicalSnapshotExclusionReason::ConfiguredScope) &&
            !HasEvidence(scoped, "generated/large.bin") &&
            HasEvidence(scoped, "visible.txt") &&
            scoped.Metrics.ScopeExclusionsNotFound == 0,
            "the selected root is recorded while its children remain outside observed evidence");

        auto missingLimits = scopedLimits;
        missingLimits.ExplicitScopeExclusions = {"generated", "not-present"};
        const auto missing = Scan(workspace.Path(), missingLimits);
        Tests::Require(missing.Status == PhysicalSnapshotStatus::Incomplete &&
            missing.Metrics.ScopeExclusionsNotFound == 1 &&
            std::any_of(missing.Diagnostics.begin(), missing.Diagnostics.end(),
                [](const auto& diagnostic)
                {
                    return diagnostic.Code ==
                        PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound &&
                        diagnostic.RelativePath == "not-present";
                }),
            "a path that was absent after a complete traversal cannot yield a complete scoped snapshot");
#else
        Tests::Require(Scan(workspace.Path(), scopedLimits).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains unavailable");
#endif

        auto overlapping = scopedLimits;
        overlapping.ExplicitScopeExclusions = {"generated", "generated/nested"};
        Tests::Require(!PhysicalFilesystemScanner::AreLimitsValid(overlapping),
            "overlapping explicit scope roots are rejected");
        auto protectedStage = scopedLimits;
        protectedStage.ExplicitScopeExclusions = {".bf-journal-stage-123-456.tmp"};
        Tests::Require(!PhysicalFilesystemScanner::AreLimitsValid(protectedStage),
            "journal staging artifacts cannot be hidden by a configured scope exclusion");
    }

    struct FinalValidationWriteAttempt final
    {
        bool Attempted = false;
        bool Denied = false;
        bool Changed = false;
    };

#ifdef _WIN32
    void AttemptChangeAfterReads(
        const std::filesystem::path& root,
        void* opaque)
    {
        auto& attempt = *static_cast<FinalValidationWriteAttempt*>(opaque);
        attempt.Attempted = true;
        const auto target = root / "a.bin";
        HANDLE writer = CreateFileW(target.c_str(), GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (writer == INVALID_HANDLE_VALUE)
        {
            attempt.Denied = GetLastError() == ERROR_SHARING_VIOLATION;
            return;
        }
        LARGE_INTEGER beginning{};
        DWORD written = 0;
        const char changed = 'Z';
        attempt.Changed = SetFilePointerEx(writer, beginning, nullptr, FILE_BEGIN) &&
            WriteFile(writer, &changed, 1, &written, nullptr) && written == 1 &&
            FlushFileBuffers(writer);
        CloseHandle(writer);
    }

    struct PartialReadStop final
    {
        bool Stopped = false;
        std::uint64_t BytesAtStop = 0;
    };

    bool StopAfterFirstReadChunk(
        const std::filesystem::path&,
        std::uint64_t cumulativeBytes,
        void* opaque)
    {
        auto& stop = *static_cast<PartialReadStop*>(opaque);
        if (cumulativeBytes >= 1024 * 1024)
        {
            stop.Stopped = true;
            stop.BytesAtStop = cumulativeBytes;
            return false;
        }
        return true;
    }
#endif

    void TestReadHandlesRemainPinnedThroughFinalValidation()
    {
        TemporaryWorkspace workspace;
        WriteBytes(workspace.Path() / "a.bin", "first file contents");
        WriteBytes(workspace.Path() / "b.bin", "second file contents");
#ifdef _WIN32
        FinalValidationWriteAttempt attempt;
        const Detail::PhysicalSnapshotTestHooks hooks{
            nullptr,
            AttemptChangeAfterReads};
        const auto result = Detail::ScanDetailedWithTestHooks(
            workspace.Path(), {}, hooks, &attempt);
        Tests::Require(attempt.Attempted,
            "test hook should try to change an already-read file before final validation");
        Tests::Require(attempt.Denied || (attempt.Changed &&
                result.Status != PhysicalSnapshotStatus::Complete),
            "scanner must deny the writer while its read handle is pinned or reject a changed snapshot");
        if (attempt.Denied)
            Tests::Require(result.Status == PhysicalSnapshotStatus::Complete,
                "a denied write attempt must leave a stable complete scan");
        else
            Tests::Require(result.Status != PhysicalSnapshotStatus::Complete,
                "a write that slips through must never leave the result Complete");
#else
        Tests::Require(Scan(workspace.Path()).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scan remains unsupported");
#endif
    }

    void TestPartialReadByteMetricsAreExact()
    {
        TemporaryWorkspace workspace;
#ifdef _WIN32
        WriteBytes(workspace.Path() / "large.bin", std::string(1024 * 1024 + 17, 'x'));
        PartialReadStop stop;
        const Detail::PhysicalSnapshotTestHooks hooks{
            StopAfterFirstReadChunk,
            nullptr};
        const auto result = Detail::ScanDetailedWithTestHooks(
            workspace.Path(), {}, hooks, &stop);
        Tests::Require(stop.Stopped && stop.BytesAtStop == 1024 * 1024,
            "test seam should stop deterministically after one successful read chunk");
        Tests::Require(result.Status == PhysicalSnapshotStatus::Incomplete &&
            result.Metrics.BytesRead == 1024 * 1024 &&
            result.Metrics.BytesRetained == 0 && result.Metrics.FilesRead == 0,
            "partial bytes consumed must be counted while incomplete content is not retained");
#else
        Tests::Require(Scan(workspace.Path()).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scan remains unsupported");
#endif
    }

    void TestHardLinkDuplicateAndReadFailureAreNotComplete()
    {
        TemporaryWorkspace workspace;
        WriteBytes(workspace.Path() / "original.bin", "same bytes");
#ifdef _WIN32
        std::error_code linkError;
        std::filesystem::create_hard_link(
            workspace.Path() / "original.bin", workspace.Path() / "alias.bin", linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Ordinary hard-link duplicate case: "
                << linkError.message() << '\n';
        }
        else
        {
            const auto result = Scan(workspace.Path());
            Tests::Require(result.Status == PhysicalSnapshotStatus::Blocked,
                "duplicate physical identities must block an ambiguous snapshot");
        }

        TemporaryWorkspace lockedWorkspace;
        const auto lockedFile = lockedWorkspace.Path() / "busy.bin";
        WriteBytes(lockedFile, "busy");
        HANDLE blocker = CreateFileW(lockedFile.c_str(), GENERIC_WRITE,
            FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        Tests::Require(blocker != INVALID_HANDLE_VALUE,
            "test should acquire a deterministic incompatible writer handle");
        const auto locked = Scan(lockedWorkspace.Path());
        CloseHandle(blocker);
        Tests::Require(locked.Status == PhysicalSnapshotStatus::Incomplete,
            "a file that cannot be safely read must never be omitted from a Complete result");

        TemporaryWorkspace blockedDirectoryWorkspace;
        const auto blockedDirectory = blockedDirectoryWorkspace.Path() / "blocked";
        WriteBytes(blockedDirectory / "child.bin", "data");
        HANDLE directoryBlocker = CreateFileW(blockedDirectory.c_str(), GENERIC_WRITE,
            FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (directoryBlocker == INVALID_HANDLE_VALUE)
        {
            std::cout << "[SKIP] Directory enumeration sharing-conflict case: Windows refused the test handle.\n";
        }
        else
        {
            const auto blockedDirectoryScan = Scan(blockedDirectoryWorkspace.Path());
            CloseHandle(directoryBlocker);
            Tests::Require(blockedDirectoryScan.Status == PhysicalSnapshotStatus::Incomplete,
                "an inaccessible directory must not be silently treated as absent");
        }
#else
        const auto result = Scan(workspace.Path());
        Tests::Require(result.Status == PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains explicitly unsupported");
#endif
    }

    void TestCapsAreEnforcedAtBoundaries()
    {
        TemporaryWorkspace workspace;
        WriteBytes(workspace.Path() / "a.bin", "abc");
        WriteBytes(workspace.Path() / "b.bin", "de");
#ifdef _WIN32
        PhysicalSnapshotLimits exactEntries;
        exactEntries.MaxEntries = 2;
        const auto entriesAtCap = Scan(workspace.Path(), exactEntries);
        Tests::Require(entriesAtCap.Status == PhysicalSnapshotStatus::Complete &&
            entriesAtCap.Metrics.EntriesVisited == 2,
            "entry budget should allow the exact boundary");
        PhysicalSnapshotLimits belowEntries;
        belowEntries.MaxEntries = 1;
        const auto overEntries = Scan(workspace.Path(), belowEntries);
        Tests::Require(overEntries.Status == PhysicalSnapshotStatus::Incomplete &&
            overEntries.Metrics.EntriesVisited == 1,
            "entry budget overflow must produce an incomplete result");

        PhysicalSnapshotLimits exactFile;
        exactFile.MaxFileBytes = 3;
        exactFile.MaxAggregateBytes = 5;
        const auto fileAtCap = Scan(workspace.Path(), exactFile);
        Tests::Require(fileAtCap.Status == PhysicalSnapshotStatus::Complete &&
            fileAtCap.Metrics.BytesRead == 5,
            "per-file and aggregate byte limits should allow exact boundaries");
        PhysicalSnapshotLimits belowFile = exactFile;
        belowFile.MaxFileBytes = 2;
        Tests::Require(Scan(workspace.Path(), belowFile).Status ==
                PhysicalSnapshotStatus::Incomplete,
            "per-file byte overflow must be incomplete, never an omitted complete file");
        PhysicalSnapshotLimits belowAggregate = exactFile;
        belowAggregate.MaxAggregateBytes = 4;
        Tests::Require(Scan(workspace.Path(), belowAggregate).Status ==
                PhysicalSnapshotStatus::Incomplete,
            "aggregate byte overflow must be incomplete");

        TemporaryWorkspace pathWorkspace;
        WriteBytes(pathWorkspace.Path() / "dir" / "a.bin", "x");
        PhysicalSnapshotLimits exactPath;
        exactPath.MaxPathBytes = std::string("dir/a.bin").size();
        const auto pathAtCap = Scan(pathWorkspace.Path(), exactPath);
        if (pathAtCap.Status != PhysicalSnapshotStatus::Complete)
        {
            std::cerr << "[DIAG] path status=" << static_cast<int>(pathAtCap.Status);
            for (const auto& diagnostic : pathAtCap.Diagnostics)
                std::cerr << " code=" << static_cast<int>(diagnostic.Code)
                    << " path=" << diagnostic.RelativePath;
            std::cerr << '\n';
        }
        Tests::Require(pathAtCap.Status == PhysicalSnapshotStatus::Complete,
            "path byte limit should allow the exact normalized UTF-8 boundary");
        PhysicalSnapshotLimits shortPath = exactPath;
        shortPath.MaxPathBytes--;
        Tests::Require(Scan(pathWorkspace.Path(), shortPath).Status ==
                PhysicalSnapshotStatus::Incomplete,
            "path byte overflow must not produce a complete scan");

        PhysicalSnapshotLimits invalid;
        invalid.MaxEntries = 16'385;
        Tests::Require(Scan(workspace.Path(), invalid).Status ==
                PhysicalSnapshotStatus::Blocked,
            "callers must not raise the absolute entry safety cap");

        TemporaryWorkspace excludedOnly;
        std::filesystem::create_directory(excludedOnly.Path() / ".git");
        PhysicalSnapshotLimits excludedAtCap;
        excludedAtCap.MaxEntries = 1;
        const auto excluded = Scan(excludedOnly.Path(), excludedAtCap);
        Tests::Require(excluded.Status == PhysicalSnapshotStatus::Complete &&
            excluded.Metrics.EntriesVisited == 1 &&
            excluded.ExcludedEvidence.size() == 1,
            "excluded entries must count against the same explicit entry cap");

        PhysicalSnapshotLimits noDiagnostics;
        noDiagnostics.MaxDiagnostics = 0;
        noDiagnostics.MaxFileBytes = 1;
        const auto noDiagnosticResult = Scan(workspace.Path(), noDiagnostics);
        Tests::Require(noDiagnosticResult.Status == PhysicalSnapshotStatus::Incomplete &&
            noDiagnosticResult.Diagnostics.empty() &&
            noDiagnosticResult.Metrics.DiagnosticsOmitted > 0,
            "zero diagnostic capacity should omit diagnostics without exceeding the cap");

        TemporaryWorkspace partialOrder;
        WriteBytes(partialOrder.Path() / "c.bin", "c");
        WriteBytes(partialOrder.Path() / "b.bin", "b");
        WriteBytes(partialOrder.Path() / "a.bin", "a");
        PhysicalSnapshotLimits partialLimit;
        partialLimit.MaxAggregateBytes = 2;
        const auto partial = Scan(partialOrder.Path(), partialLimit);
        Tests::Require(partial.Status == PhysicalSnapshotStatus::Incomplete &&
            partial.Model.Resources().size() == 2 && partial.Evidence.size() == 2 &&
            partial.Evidence[0].RelativePath == "a.bin" &&
            partial.Evidence[1].RelativePath == "b.bin" &&
            partial.Model.Resources()[0].Path().Value().native() == L"/a.bin" &&
            partial.Model.Resources()[1].Path().Value().native() == L"/b.bin",
            "partial snapshots should retain deterministic evidence and model ordering");

        TemporaryWorkspace metadataDepth;
        WriteBytes(metadataDepth.Path() / ".bootstrapforge" / "journals" /
            "primary.bfjournal", "snapshot");
        PhysicalSnapshotLimits shallowMetadata;
        shallowMetadata.MaxDepth = 1;
        const auto metadataDepthResult = Scan(metadataDepth.Path(), shallowMetadata);
        Tests::Require(metadataDepthResult.Status == PhysicalSnapshotStatus::Incomplete,
            "protected metadata depth beyond the explicit cap must not be complete");
        PhysicalSnapshotLimits metadataEntryCap;
        metadataEntryCap.MaxEntries = 1;
        const auto metadataCapResult = Scan(metadataDepth.Path(), metadataEntryCap);
        Tests::Require(metadataCapResult.Status == PhysicalSnapshotStatus::Incomplete &&
            metadataCapResult.Metrics.EntriesVisited == 1,
            "protected metadata enumeration beyond the shared entry cap must be incomplete");
#else
        Tests::Require(Scan(workspace.Path()).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains explicitly unsupported");
#endif
    }

    void TestSymlinkIsExcludedWithoutFollowingTarget()
    {
        TemporaryWorkspace workspace;
        TemporaryWorkspace outside;
        const std::string marker = "external-sentinel-that-must-not-be-read";
        WriteBytes(outside.Path() / "secret.txt", marker);
        std::error_code linkError;
        std::filesystem::create_directory_symlink(outside.Path(),
            workspace.Path() / "external-link", linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Directory symlink exclusion case: "
                << linkError.message() << '\n';
            return;
        }
#ifdef _WIN32
        const auto result = Scan(workspace.Path());
        Tests::Require(result.Status == PhysicalSnapshotStatus::Complete,
            "a known excluded reparse point should not make the regular-file scope incomplete");
        Tests::Require(!HasEvidence(result, "external-link/secret.txt"),
            "the scanner must not traverse a directory symlink target");
        for (const auto& resource : result.Model.Resources())
        {
            if (resource.Content())
                Tests::Require(resource.Content()->Value().find(marker) == std::string::npos,
                    "symlink target bytes must not appear in snapshot content");
        }
        Tests::Require(ReadBytes(outside.Path() / "secret.txt") == marker,
            "external symlink sentinel should remain unchanged");
#else
        Tests::Require(Scan(workspace.Path()).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains explicitly unsupported");
#endif
    }

    void TestUnsafeRootAndDepthLimitFailClosed()
    {
        TemporaryWorkspace workspace;
        WriteBytes(workspace.Path() / "one" / "two" / "value.bin", "v");
#ifdef _WIN32
        const auto unsafe = Scan(workspace.Path() / ".." / workspace.Path().filename());
        Tests::Require(unsafe.Status == PhysicalSnapshotStatus::Blocked,
            "a root containing parent traversal must be refused");
        PhysicalSnapshotLimits shallow;
        shallow.MaxDepth = 1;
        const auto depth = Scan(workspace.Path(), shallow);
        Tests::Require(depth.Status == PhysicalSnapshotStatus::Incomplete,
            "a depth-cap hit must never be reported as Complete");

        TemporaryWorkspace outside;
        std::error_code linkError;
        std::filesystem::create_directory_symlink(
            workspace.Path(), outside.Path() / "root-alias", linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Reparse-root refusal case: "
                << linkError.message() << '\n';
        }
        else
        {
            Tests::Require(Scan(outside.Path() / "root-alias").Status ==
                    PhysicalSnapshotStatus::Blocked,
                "a workspace root reached through a reparse alias must be blocked");
        }
#else
        Tests::Require(Scan(workspace.Path()).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains explicitly unsupported");
#endif
    }

    void TestReparseBootstrapForgeScopeIsIncomplete()
    {
        TemporaryWorkspace workspace;
        TemporaryWorkspace protectedTarget;
        WriteBytes(protectedTarget.Path() / "journals" / "primary.bfjournal", "protected");
#ifdef _WIN32
        std::error_code linkError;
        std::filesystem::create_directory_symlink(
            protectedTarget.Path(), workspace.Path() / ".bootstrapforge", linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Reparse protected-scope case: "
                << linkError.message() << '\n';
            return;
        }
        const auto result = Scan(workspace.Path());
        Tests::Require(result.Status == PhysicalSnapshotStatus::Incomplete,
            "a reparse .bootstrapforge directory makes protected journal scope unverifiable");
#else
        Tests::Require(Scan(workspace.Path()).Status ==
                PhysicalSnapshotStatus::UnsupportedPlatform,
            "non-Windows scanner remains explicitly unsupported");
#endif
    }
}

int main()
{
    std::cout << "BootstrapForge physical filesystem snapshot tests\n";
    try
    {
        TestEmptyAndMissingRootsAreDistinct();
        std::cout << "[PASS] EmptyAndMissingRootsAreDistinct\n";
        TestExactBytesHashesAndDeterministicOrdering();
        std::cout << "[PASS] ExactBytesHashesAndDeterministicOrdering\n";
        TestExplicitExclusionsAndProtectedJournalHardLink();
        std::cout << "[PASS] ExplicitExclusionsAndProtectedJournalHardLink\n";
        TestConfiguredScopeExclusions();
        std::cout << "[PASS] ConfiguredScopeExclusions\n";
        TestHardLinkDuplicateAndReadFailureAreNotComplete();
        std::cout << "[PASS] HardLinkDuplicateAndReadFailureAreNotComplete\n";
        TestReadHandlesRemainPinnedThroughFinalValidation();
        std::cout << "[PASS] ReadHandlesRemainPinnedThroughFinalValidation\n";
        TestPartialReadByteMetricsAreExact();
        std::cout << "[PASS] PartialReadByteMetricsAreExact\n";
        TestCapsAreEnforcedAtBoundaries();
        std::cout << "[PASS] CapsAreEnforcedAtBoundaries\n";
        TestSymlinkIsExcludedWithoutFollowingTarget();
        std::cout << "[PASS] SymlinkIsExcludedWithoutFollowingTarget\n";
        TestUnsafeRootAndDepthLimitFailClosed();
        std::cout << "[PASS] UnsafeRootAndDepthLimitFailClosed\n";
        TestReparseBootstrapForgeScopeIsIncomplete();
        std::cout << "[PASS] ReparseBootstrapForgeScopeIsIncomplete\n";
        std::cout << "All physical filesystem snapshot tests passed.\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[FAIL] " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
