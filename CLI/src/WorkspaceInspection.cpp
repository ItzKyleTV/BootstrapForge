#include "WorkspaceInspection.hpp"
#include "CppSymbolCandidates.hpp"
#include "BuildSelection.hpp"
#include "InspectionProfile.hpp"
#include "SessionSymbolCache.hpp"
#include "BatchWorkerPool.hpp"
#include "OperationAdvice.hpp"
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>

#include <BootstrapForge\Infrastructure\Cryptography\Hashing\Blake3Hasher.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <future>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#else
#include <sys/stat.h>
#endif

namespace BootstrapForge::CLI::Details
{
    namespace
    {
        using Json = nlohmann::ordered_json;
        using Infrastructure::Cryptography::Hashing::Blake3Hasher;

        constexpr std::size_t DiagnosticLimit = 100;
        constexpr std::size_t DirectorySortHardLimit = 5'000;
        constexpr std::size_t SearchLineRecordHardLimit = 250'000;
        constexpr std::size_t ReadChunkSize = 4 * 1024;
#ifdef _WIN32
        constexpr bool StableReadHandleHeld = true;
#else
        constexpr bool StableReadHandleHeld = false;
#endif

        std::filesystem::path PathFromUtf8(std::string_view value);

#ifdef _WIN32
        struct NativeFileIdentity final
        {
            DWORD VolumeSerial = 0;
            DWORD FileIndexHigh = 0;
            DWORD FileIndexLow = 0;

            [[nodiscard]]
            bool operator==(const NativeFileIdentity&) const noexcept = default;
        };

        struct NativeFileInfo final
        {
            NativeFileIdentity Identity;
            DWORD Attributes = 0;
            std::uint64_t Size = 0;
            FILETIME LastWriteTime{};
            DWORD ReparseTag = 0;
        };

        class NativeHandle final
        {
        public:
            explicit NativeHandle(HANDLE value) noexcept : m_value(value) {}
            ~NativeHandle()
            {
                if (m_value != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(m_value);
                }
            }

            NativeHandle(const NativeHandle&) = delete;
            NativeHandle& operator=(const NativeHandle&) = delete;

            [[nodiscard]]
            HANDLE Get() const noexcept { return m_value; }

        private:
            HANDLE m_value = INVALID_HANDLE_VALUE;
        };

        using NativeHandlePtr = std::shared_ptr<NativeHandle>;

        // Read and seek only the handle whose identity and containment were verified.
        // A fresh input resets the synchronous handle cursor for each read/hash pass.
        class NativeInput final
        {
        public:
            explicit NativeInput(const NativeHandlePtr& handle) : m_handle(handle)
            {
                if (m_handle)
                {
                    seekg(0, std::ios::beg);
                }
                else
                {
                    m_bad = true;
                }
            }

            explicit operator bool() const noexcept { return !m_bad && !m_eof; }
            bool bad() const noexcept { return m_bad; }
            bool eof() const noexcept { return m_eof; }
            std::streamsize gcount() const noexcept { return m_count; }

            void clear() noexcept { m_bad = false; m_eof = false; }

            void seekg(std::streamoff offset, std::ios::seekdir direction)
            {
                LARGE_INTEGER position{};
                position.QuadPart = offset;
                if (!m_handle || direction != std::ios::beg ||
                    !SetFilePointerEx(m_handle->Get(), position, nullptr, FILE_BEGIN))
                {
                    m_bad = true;
                }
            }

            void read(char* destination, std::streamsize amount)
            {
                m_count = 0;
                if (!m_handle || m_bad || amount < 0 ||
                    static_cast<std::uint64_t>(amount) > MAXDWORD)
                {
                    m_bad = true;
                    return;
                }
                DWORD count = 0;
                if (!ReadFile(m_handle->Get(), destination,
                        static_cast<DWORD>(amount), &count, nullptr))
                {
                    m_bad = true;
                    return;
                }
                m_count = count;
                m_eof = count < static_cast<DWORD>(amount);
            }

        private:
            NativeHandlePtr m_handle;
            std::streamsize m_count = 0;
            bool m_bad = false;
            bool m_eof = false;
        };

        struct NativeOpenResult final
        {
            NativeHandlePtr Handle;
            NativeFileInfo Info;
            std::wstring FinalPath;
            DWORD Error = ERROR_SUCCESS;
        };

        std::wstring NormalizeWindowsPath(std::wstring value)
        {
            std::replace(value.begin(), value.end(), L'/', L'\\');
            while (value.size() > 4 && value.back() == L'\\')
            {
                value.pop_back();
            }
            return value;
        }

        std::wstring FinalPathForHandle(HANDLE handle)
        {
            const DWORD needed = GetFinalPathNameByHandleW(
                handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            if (needed == 0 || needed > 32 * 1024)
            {
                return {};
            }
            std::wstring path(static_cast<std::size_t>(needed), L'\0');
            const DWORD written = GetFinalPathNameByHandleW(
                handle, path.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            if (written == 0 || written >= needed)
            {
                return {};
            }
            path.resize(written);
            return NormalizeWindowsPath(std::move(path));
        }

        bool QueryNativeFileInfo(HANDLE handle, NativeFileInfo& output)
        {
            BY_HANDLE_FILE_INFORMATION basic{};
            if (!GetFileInformationByHandle(handle, &basic))
            {
                return false;
            }
            output.Identity = {
                basic.dwVolumeSerialNumber,
                basic.nFileIndexHigh,
                basic.nFileIndexLow};
            output.Attributes = basic.dwFileAttributes;
            output.Size = (static_cast<std::uint64_t>(basic.nFileSizeHigh) << 32) |
                basic.nFileSizeLow;
            output.LastWriteTime = basic.ftLastWriteTime;

            FILE_ATTRIBUTE_TAG_INFO tagInfo{};
            if (GetFileInformationByHandleEx(
                    handle, FileAttributeTagInfo, &tagInfo, sizeof(tagInfo)))
            {
                output.ReparseTag = tagInfo.ReparseTag;
            }
            return true;
        }

        bool IsPathWithin(
            std::wstring_view root,
            std::wstring_view candidate)
        {
            const std::wstring normalizedRoot = NormalizeWindowsPath(std::wstring(root));
            const std::wstring normalizedCandidate =
                NormalizeWindowsPath(std::wstring(candidate));
            if (normalizedRoot.empty() || normalizedCandidate.empty())
            {
                return false;
            }
            if (CompareStringOrdinal(
                    normalizedRoot.data(), static_cast<int>(normalizedRoot.size()),
                    normalizedCandidate.data(), static_cast<int>(normalizedCandidate.size()),
                    TRUE) == CSTR_EQUAL)
            {
                return true;
            }
            if (normalizedCandidate.size() <= normalizedRoot.size() ||
                CompareStringOrdinal(
                    normalizedRoot.data(), static_cast<int>(normalizedRoot.size()),
                    normalizedCandidate.data(), static_cast<int>(normalizedRoot.size()),
                    TRUE) != CSTR_EQUAL)
            {
                return false;
            }
            return normalizedRoot.back() == L'\\' ||
                normalizedCandidate[normalizedRoot.size()] == L'\\';
        }

        NativeOpenResult OpenNativePath(
            const std::filesystem::path& path,
            std::wstring_view rootFinalPath,
            std::string_view relative,
            bool allowFinalReparse,
            const std::optional<NativeFileIdentity>& expectedIdentity = std::nullopt,
            DWORD shareMode = FILE_SHARE_READ)
        {
            NativeOpenResult output;
            const HANDLE rawHandle = CreateFileW(
                path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES,
                shareMode, nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (rawHandle == INVALID_HANDLE_VALUE)
            {
                output.Error = GetLastError();
                return output;
            }
            output.Handle = std::make_shared<NativeHandle>(rawHandle);
            if (!QueryNativeFileInfo(rawHandle, output.Info))
            {
                output.Error = GetLastError();
                output.Handle.reset();
                return output;
            }
            if (expectedIdentity && output.Info.Identity != *expectedIdentity)
            {
                output.Error = ERROR_FILE_INVALID;
                output.Handle.reset();
                return output;
            }
            if (!allowFinalReparse &&
                (output.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            {
                output.Error = ERROR_REPARSE_TAG_INVALID;
                output.Handle.reset();
                return output;
            }
            output.FinalPath = FinalPathForHandle(rawHandle);
            if (output.FinalPath.empty())
            {
                output.Error = GetLastError();
                output.Handle.reset();
                return output;
            }
            static_cast<void>(relative);
            if (!IsPathWithin(rootFinalPath, output.FinalPath))
            {
                output.Error = ERROR_ACCESS_DENIED;
                output.Handle.reset();
            }
            return output;
        }

        NativeOpenResult OpenNativeRoot(const std::filesystem::path& path)
        {
            NativeOpenResult output;
            const HANDLE rawHandle = CreateFileW(
                path.c_str(), GENERIC_READ | FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (rawHandle == INVALID_HANDLE_VALUE)
            {
                output.Error = GetLastError();
                return output;
            }
            output.Handle = std::make_shared<NativeHandle>(rawHandle);
            if (!QueryNativeFileInfo(rawHandle, output.Info))
            {
                output.Error = GetLastError();
                output.Handle.reset();
                return output;
            }
            if ((output.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                (output.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            {
                output.Error = ERROR_ACCESS_DENIED;
                output.Handle.reset();
                return output;
            }
            output.FinalPath = FinalPathForHandle(rawHandle);
            if (output.FinalPath.empty())
            {
                output.Error = GetLastError();
                output.Handle.reset();
            }
            return output;
        }

        std::string NativeErrorMessage(DWORD error)
        {
            return std::error_code(static_cast<int>(error),
                std::system_category()).message();
        }

        bool NativeSnapshotUnchanged(
            const NativeHandlePtr& handle,
            const NativeFileInfo& original)
        {
            NativeFileInfo current;
            return handle && QueryNativeFileInfo(handle->Get(), current) &&
                current.Identity == original.Identity &&
                current.Size == original.Size &&
                CompareFileTime(&current.LastWriteTime, &original.LastWriteTime) == 0;
        }

        std::string NativeTypeName(
            const NativeFileInfo& info,
            bool& symlink,
            bool& reparse)
        {
            reparse = (info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            symlink = reparse && info.ReparseTag == IO_REPARSE_TAG_SYMLINK;
            if (symlink)
            {
                return "symlink";
            }
            if (reparse)
            {
                return "reparse_point";
            }
            if ((info.Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                return "directory";
            }
            if ((info.Attributes & FILE_ATTRIBUTE_NORMAL) != 0 ||
                (info.Attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                return "file";
            }
            return "other";
        }
#else
        struct PathSnapshot final
        {
            std::uint64_t Device = 0;
            std::uint64_t Inode = 0;
            std::uint64_t Size = 0;
            std::int64_t ModifiedSeconds = 0;
            std::int64_t ModifiedNanoseconds = 0;
            std::int64_t ChangedSeconds = 0;
            std::int64_t ChangedNanoseconds = 0;
            bool Valid = false;
        };

        PathSnapshot CapturePathSnapshot(const std::filesystem::path& path)
        {
            struct stat value{};
            if (::stat(path.c_str(), &value) != 0)
            {
                return {};
            }
            PathSnapshot snapshot;
            snapshot.Device = static_cast<std::uint64_t>(value.st_dev);
            snapshot.Inode = static_cast<std::uint64_t>(value.st_ino);
            snapshot.Size = value.st_size < 0
                ? 0 : static_cast<std::uint64_t>(value.st_size);
            snapshot.ModifiedSeconds = static_cast<std::int64_t>(value.st_mtime);
            snapshot.ChangedSeconds = static_cast<std::int64_t>(value.st_ctime);
#if defined(__APPLE__)
            snapshot.ModifiedNanoseconds = value.st_mtimespec.tv_nsec;
            snapshot.ChangedNanoseconds = value.st_ctimespec.tv_nsec;
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || \
    defined(__OpenBSD__)
            snapshot.ModifiedNanoseconds = value.st_mtim.tv_nsec;
            snapshot.ChangedNanoseconds = value.st_ctim.tv_nsec;
#endif
            snapshot.Valid = true;
            return snapshot;
        }

        bool SamePathSnapshot(
            const PathSnapshot& left,
            const PathSnapshot& right) noexcept
        {
            return left.Valid && right.Valid && left.Device == right.Device &&
                left.Inode == right.Inode && left.Size == right.Size &&
                left.ModifiedSeconds == right.ModifiedSeconds &&
                left.ModifiedNanoseconds == right.ModifiedNanoseconds &&
                left.ChangedSeconds == right.ChangedSeconds &&
                left.ChangedNanoseconds == right.ChangedNanoseconds;
        }

        bool IsExpectedCanonicalPath(
            const std::filesystem::path& root,
            const std::filesystem::path& fullPath,
            const std::filesystem::path& relativePath)
        {
            std::error_code error;
            const auto canonical = std::filesystem::canonical(fullPath, error);
            if (error)
            {
                return false;
            }
            const auto expected = (root / relativePath).lexically_normal();
            return canonical.lexically_normal() == expected;
        }
#endif

#ifndef _WIN32
        bool VerifyReadPrefix(
            const std::filesystem::path& path,
            std::string_view expected,
            std::size_t& totalBytesRead,
            std::size_t totalLimit)
        {
            if (expected.size() > totalLimit -
                std::min(totalBytesRead, totalLimit))
            {
                return false;
            }
            std::ifstream input(path, std::ios::binary);
            if (!input)
            {
                return false;
            }
            std::string actual(expected.size(), '\0');
            if (!actual.empty())
            {
                input.read(actual.data(), static_cast<std::streamsize>(actual.size()));
            }
            const std::size_t got = static_cast<std::size_t>(input.gcount());
            totalBytesRead += got;
            return got == expected.size() && !input.bad() && actual == expected;
        }
#endif

        std::filesystem::path PathFromUtf8(std::string_view value)
        {
            const auto* begin = reinterpret_cast<const char8_t*>(value.data());
            return std::filesystem::path(std::u8string(begin, value.size()));
        }

        std::string PathToUtf8(const std::filesystem::path& path)
        {
            const auto value = path.generic_u8string();
            return std::string(
                reinterpret_cast<const char*>(value.data()), value.size());
        }

        bool IsValidUtf8(std::string_view value) noexcept
        {
            std::size_t offset = 0;
            while (offset < value.size())
            {
                const auto first = static_cast<unsigned char>(value[offset]);
                if (first <= 0x7f)
                {
                    ++offset;
                    continue;
                }

                std::size_t continuationCount = 0;
                std::uint32_t codePoint = 0;
                if (first >= 0xc2 && first <= 0xdf)
                {
                    continuationCount = 1;
                    codePoint = first & 0x1f;
                }
                else if (first >= 0xe0 && first <= 0xef)
                {
                    continuationCount = 2;
                    codePoint = first & 0x0f;
                }
                else if (first >= 0xf0 && first <= 0xf4)
                {
                    continuationCount = 3;
                    codePoint = first & 0x07;
                }
                else
                {
                    return false;
                }

                if (value.size() - offset <= continuationCount)
                {
                    return false;
                }
                for (std::size_t index = 1; index <= continuationCount; ++index)
                {
                    const auto next = static_cast<unsigned char>(value[offset + index]);
                    if ((next & 0xc0) != 0x80)
                    {
                        return false;
                    }
                    codePoint = (codePoint << 6) | (next & 0x3f);
                }
                if ((continuationCount == 1 && codePoint < 0x80) ||
                    (continuationCount == 2 && codePoint < 0x800) ||
                    (continuationCount == 3 && codePoint < 0x10000) ||
                    codePoint > 0x10ffff ||
                    (codePoint >= 0xd800 && codePoint <= 0xdfff))
                {
                    return false;
                }
                offset += continuationCount + 1;
            }
            return true;
        }

        bool IsUtf8Text(std::string_view value) noexcept
        {
            if (!IsValidUtf8(value))
            {
                return false;
            }
            return std::none_of(value.begin(), value.end(), [](char character)
            {
                const auto byte = static_cast<unsigned char>(character);
                return (byte < 0x20 && byte != '\t' && byte != '\r' && byte != '\n') ||
                    byte == 0x7f;
            });
        }

        std::size_t Utf8ValidPrefixLength(
            std::string_view value,
            bool& malformed) noexcept
        {
            malformed = false;
            std::size_t offset = 0;
            while (offset < value.size())
            {
                const auto first = static_cast<unsigned char>(value[offset]);
                if (first <= 0x7f)
                {
                    ++offset;
                    continue;
                }
                const std::size_t continuationCount = first >= 0xc2 && first <= 0xdf
                    ? 1 : (first >= 0xe0 && first <= 0xef
                        ? 2 : (first >= 0xf0 && first <= 0xf4 ? 3 : 0));
                if (continuationCount == 0)
                {
                    malformed = true;
                    return offset;
                }
                const std::size_t available = value.size() - offset - 1;
                const std::size_t toCheck = std::min(available, continuationCount);
                std::uint32_t codePoint = first &
                    (continuationCount == 1 ? 0x1fU :
                        (continuationCount == 2 ? 0x0fU : 0x07U));
                for (std::size_t index = 1; index <= toCheck; ++index)
                {
                    const auto next = static_cast<unsigned char>(value[offset + index]);
                    if ((next & 0xc0) != 0x80 ||
                        (index == 1 &&
                            ((first == 0xe0 && next < 0xa0) ||
                             (first == 0xed && next >= 0xa0) ||
                             (first == 0xf0 && next < 0x90) ||
                             (first == 0xf4 && next >= 0x90))))
                    {
                        malformed = true;
                        return offset;
                    }
                    codePoint = (codePoint << 6) | (next & 0x3f);
                }
                if (available < continuationCount)
                {
                    return offset;
                }
                if ((continuationCount == 2 && codePoint < 0x800) ||
                    (continuationCount == 3 && codePoint < 0x10000) ||
                    (codePoint >= 0xd800 && codePoint <= 0xdfff) ||
                    codePoint > 0x10ffff)
                {
                    malformed = true;
                    return offset;
                }
                offset += continuationCount + 1;
            }
            return offset;
        }

        std::string LowerAscii(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(),
                [](unsigned char character)
                {
                    return character >= 'A' && character <= 'Z'
                        ? static_cast<char>(character + ('a' - 'A'))
                        : static_cast<char>(character);
                });
            return value;
        }

        bool IsDecimalDigits(std::string_view value) noexcept
        {
            return !value.empty() && std::all_of(value.begin(), value.end(),
                [](unsigned char character)
                {
                    return character >= '0' && character <= '9';
                });
        }

        bool IsOwnedJournalStageName(std::string_view lowercaseName) noexcept
        {
            constexpr std::string_view prefix = ".bf-journal-stage-";
            constexpr std::string_view suffix = ".tmp";
            if (!lowercaseName.starts_with(prefix) ||
                !lowercaseName.ends_with(suffix) ||
                lowercaseName.size() <= prefix.size() + suffix.size())
            {
                return false;
            }
            const std::string_view identity = lowercaseName.substr(
                prefix.size(), lowercaseName.size() - prefix.size() - suffix.size());
            const std::size_t separator = identity.find('-');
            return separator != std::string_view::npos &&
                identity.find('-', separator + 1) == std::string_view::npos &&
                IsDecimalDigits(identity.substr(0, separator)) &&
                IsDecimalDigits(identity.substr(separator + 1));
        }

        bool IsReservedRecoveryArtifactComponent(std::string_view component)
        {
            const std::string lowercase = LowerAscii(std::string(component));
            constexpr std::string_view journalSuffix = ".bfjournal";
            return (lowercase.size() >= journalSuffix.size() &&
                    lowercase.ends_with(journalSuffix)) ||
                IsOwnedJournalStageName(lowercase);
        }

        bool IsReservedRecoveryPath(const std::filesystem::path& relative)
        {
            const std::filesystem::path normalized = relative.lexically_normal();
            std::string previousComponent;
            for (const auto& component : normalized)
            {
                const std::string lowercase = LowerAscii(PathToUtf8(component));
                if (previousComponent == ".bootstrapforge" &&
                    lowercase == "journals")
                {
                    return true;
                }
                if (IsReservedRecoveryArtifactComponent(lowercase))
                {
                    return true;
                }
                previousComponent = lowercase;
            }
            return false;
        }

        bool IsSafeRelativePathSyntax(std::string_view requested)
        {
            if (requested.empty() || requested.size() > 32 * 1024 ||
                !IsValidUtf8(requested) || requested.front() == '/' ||
                requested.front() == '\\' ||
                requested.find('\\') != std::string_view::npos ||
                requested.find(':') != std::string_view::npos)
            {
                return false;
            }
            const std::filesystem::path relative = PathFromUtf8(requested);
            if (relative.is_absolute() || relative.has_root_name() ||
                relative.has_root_directory())
            {
                return false;
            }
            return std::none_of(relative.begin(), relative.end(),
                [](const std::filesystem::path& component)
                {
                    return component == "..";
                });
        }

        Json DefaultExclusions()
        {
            return Json::array({
                ".git/**",
                ".bootstrapforge/journals/**",
                "**/*.bfjournal",
                "**/.bf-journal-stage-<pid>-<counter>.tmp"});
        }

        bool GlobMatch(
            std::string_view pattern,
            std::string_view text)
        {
            const std::string loweredPattern = LowerAscii(std::string(pattern));
            const std::string loweredText = LowerAscii(std::string(text));
            std::size_t patternIndex = 0;
            std::size_t textIndex = 0;
            std::size_t starIndex = std::string::npos;
            std::size_t retryTextIndex = 0;
            while (textIndex < loweredText.size())
            {
                if (patternIndex < loweredPattern.size() &&
                    (loweredPattern[patternIndex] == '?' ||
                        loweredPattern[patternIndex] == loweredText[textIndex]))
                {
                    ++patternIndex;
                    ++textIndex;
                }
                else if (patternIndex < loweredPattern.size() &&
                    loweredPattern[patternIndex] == '*')
                {
                    starIndex = patternIndex++;
                    retryTextIndex = textIndex;
                }
                else if (starIndex != std::string::npos)
                {
                    patternIndex = starIndex + 1;
                    textIndex = ++retryTextIndex;
                }
                else
                {
                    return false;
                }
            }
            while (patternIndex < loweredPattern.size() &&
                loweredPattern[patternIndex] == '*')
            {
                ++patternIndex;
            }
            return patternIndex == loweredPattern.size();
        }

        bool MatchesAny(
            const std::vector<std::string>& patterns,
            const std::string& relative,
            const std::string& filename)
        {
            return std::any_of(patterns.begin(), patterns.end(),
                [&relative, &filename](const std::string& pattern)
                {
                    return GlobMatch(pattern, relative) ||
                        GlobMatch(pattern, filename);
                });
        }

#ifndef _WIN32
        bool IsHidden(const std::filesystem::path& path)
        {
            const std::string name = PathToUtf8(path.filename());
            if (!name.empty() && name.front() == '.')
            {
                return true;
            }
#ifdef _WIN32
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
#else
            return false;
#endif
        }

        bool IsReparsePoint(
            const std::filesystem::path& path,
            const std::filesystem::file_status& status,
            std::error_code& error)
        {
            static_cast<void>(path);
            static_cast<void>(error);
            return std::filesystem::is_symlink(status);
        }

        bool IsNotFound(const std::error_code& error)
        {
            return error == std::errc::no_such_file_or_directory ||
                error == std::errc::not_a_directory;
        }
#endif

        enum class Resolution
        {
            Found,
            Missing,
            Unsafe,
            Prohibited,
            InvalidParent,
            Unreadable
        };

        struct ResolvedPath final
        {
            Resolution Result = Resolution::Unreadable;
            std::filesystem::path FullPath;
            std::filesystem::file_status Status;
            std::error_code Error;
#ifdef _WIN32
            std::wstring FinalPath;
            NativeFileInfo NativeInfo;
            NativeHandlePtr Handle;
            std::vector<NativeHandlePtr> AncestorHandles;
#endif
        };

#ifndef _WIN32
        ResolvedPath ResolvePath(
            const std::filesystem::path& root,
            std::string_view requested,
            bool allowFinalLink = true)
        {
            ResolvedPath output;
            if (requested.empty() || requested.size() > 32 * 1024 ||
                !IsValidUtf8(requested) || requested.front() == '/' ||
                requested.front() == '\\' ||
                requested.find('\\') != std::string_view::npos ||
                requested.find(':') != std::string_view::npos)
            {
                output.Result = Resolution::Unsafe;
                return output;
            }

            const auto relative = PathFromUtf8(requested);
            if (relative.is_absolute() || relative.has_root_name() ||
                relative.has_root_directory())
            {
                output.Result = Resolution::Unsafe;
                return output;
            }

            std::vector<std::filesystem::path> components;
            for (const auto& component : relative)
            {
                if (component == "..")
                {
                    output.Result = Resolution::Unsafe;
                    return output;
                }
                if (component != "." && !component.empty())
                {
                    components.push_back(component);
                }
            }

            output.FullPath = root;
            if (components.empty())
            {
                output.Status = std::filesystem::file_status(
                    std::filesystem::file_type::directory);
                output.Result = Resolution::Found;
                return output;
            }

            for (std::size_t index = 0; index < components.size(); ++index)
            {
                output.FullPath /= components[index];
                std::error_code error;
                const auto status = std::filesystem::symlink_status(
                    output.FullPath, error);
                if (error || status.type() == std::filesystem::file_type::not_found)
                {
                    output.Error = error;
                    output.Result = IsNotFound(error)
                        ? Resolution::Missing : Resolution::Unreadable;
                    return output;
                }

                const bool final = index + 1 == components.size();
                const bool reparse = IsReparsePoint(output.FullPath, status, error);
                if (error)
                {
                    output.Error = error;
                    output.Result = Resolution::Unreadable;
                    return output;
                }
                if (reparse && (!final || !allowFinalLink))
                {
                    output.Status = status;
                    output.Result = Resolution::Prohibited;
                    return output;
                }
                if (!final && !std::filesystem::is_directory(status))
                {
                    output.Status = status;
                    output.Result = Resolution::InvalidParent;
                    return output;
                }
                output.Status = status;
            }
            output.Result = Resolution::Found;
            return output;
        }
#endif

#ifdef _WIN32
        ResolvedPath ResolvePathWithHandles(
            const std::filesystem::path& root,
            std::string_view requested,
            bool allowFinalLink,
            const NativeHandlePtr& rootHandle,
            const NativeFileInfo& rootInfo,
            std::wstring_view rootFinalPath)
        {
            ResolvedPath output;
            if (requested.empty() || requested.size() > 32 * 1024 ||
                !IsValidUtf8(requested) || requested.front() == '/' ||
                requested.front() == '\\' ||
                requested.find('\\') != std::string_view::npos ||
                requested.find(':') != std::string_view::npos)
            {
                output.Result = Resolution::Unsafe;
                return output;
            }

            const auto relative = PathFromUtf8(requested);
            if (relative.is_absolute() || relative.has_root_name() ||
                relative.has_root_directory())
            {
                output.Result = Resolution::Unsafe;
                return output;
            }

            output.AncestorHandles.push_back(rootHandle);
            std::vector<std::filesystem::path> components;
            for (const auto& component : relative)
            {
                if (component == "..")
                {
                    output.Result = Resolution::Unsafe;
                    return output;
                }
                if (component != "." && !component.empty())
                {
                    components.push_back(component);
                }
            }
            if (components.empty())
            {
                output.FullPath = root;
                output.FinalPath = std::wstring(rootFinalPath);
                output.NativeInfo = rootInfo;
                output.Handle = rootHandle;
                output.Status = std::filesystem::file_status(
                    std::filesystem::file_type::directory);
                output.Result = Resolution::Found;
                return output;
            }

            std::filesystem::path current = root;
            std::filesystem::path relativePrefix;
            for (std::size_t index = 0; index < components.size(); ++index)
            {
                current /= components[index];
                relativePrefix /= components[index];
                const bool final = index + 1 == components.size();
                auto opened = OpenNativePath(
                    current, rootFinalPath, PathToUtf8(relativePrefix),
                    final && allowFinalLink, std::nullopt, FILE_SHARE_READ);
                if (!opened.Handle)
                {
                    output.Error = std::error_code(
                        static_cast<int>(opened.Error), std::system_category());
                    if (opened.Error == ERROR_REPARSE_TAG_INVALID)
                    {
                        output.Result = Resolution::Prohibited;
                    }
                    else if (opened.Error == ERROR_FILE_NOT_FOUND ||
                        opened.Error == ERROR_PATH_NOT_FOUND)
                    {
                        output.Result = Resolution::Missing;
                    }
                    else if (opened.Error == ERROR_DIRECTORY)
                    {
                        output.Result = Resolution::InvalidParent;
                    }
                    else
                    {
                        output.Result = Resolution::Unreadable;
                    }
                    return output;
                }
                const bool directory =
                    (opened.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                if (!final && (!directory ||
                    (opened.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0))
                {
                    output.Status = std::filesystem::file_status(
                        directory ? std::filesystem::file_type::directory
                                   : std::filesystem::file_type::regular);
                    output.Result = Resolution::InvalidParent;
                    return output;
                }
                output.Status = std::filesystem::file_status(
                    (opened.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0
                        ? std::filesystem::file_type::symlink
                        : (directory ? std::filesystem::file_type::directory
                                     : std::filesystem::file_type::regular));
                if (final)
                {
                    output.FinalPath = std::move(opened.FinalPath);
                    output.NativeInfo = opened.Info;
                    output.Handle = std::move(opened.Handle);
                }
                else
                {
                    output.AncestorHandles.push_back(std::move(opened.Handle));
                }
            }
            output.FullPath = current;
            output.Result = Resolution::Found;
            return output;
        }
#endif

#ifndef _WIN32
        std::string TypeName(
            const std::filesystem::path& path,
            const std::filesystem::file_status& status,
            bool& symlink,
            bool& reparse,
            std::error_code& error)
        {
            symlink = std::filesystem::is_symlink(status);
            reparse = IsReparsePoint(path, status, error);
            if (error)
            {
                return "unreadable";
            }
            if (symlink)
            {
                return "symlink";
            }
            if (reparse)
            {
                return "reparse_point";
            }
            if (std::filesystem::is_directory(status))
            {
                return "directory";
            }
            if (std::filesystem::is_regular_file(status))
            {
                return "file";
            }
            return status.type() == std::filesystem::file_type::not_found
                ? "missing" : "other";
        }
#endif

        std::string LineEndingName(
            std::size_t crlf,
            std::size_t lf,
            std::size_t cr)
        {
            const unsigned int kinds =
                static_cast<unsigned int>(crlf != 0) +
                static_cast<unsigned int>(lf != 0) +
                static_cast<unsigned int>(cr != 0);
            if (kinds > 1)
            {
                return "mixed";
            }
            if (crlf != 0) return "crlf";
            if (lf != 0) return "lf";
            if (cr != 0) return "cr";
            return "none";
        }

        struct LineSlice final
        {
            std::size_t Start = 0;
            std::size_t TextEnd = 0;
            std::size_t End = 0;
        };

        std::vector<LineSlice> SplitLines(
            std::string_view bytes,
            std::size_t initialOffset,
            std::size_t& crlf,
            std::size_t& lf,
            std::size_t& cr,
            bool completeFile,
            std::size_t maximumRecords,
            bool& limitExceeded)
        {
            std::vector<LineSlice> lines;
            limitExceeded = false;
            const auto appendLine = [&](LineSlice line)
            {
                if (lines.size() >= maximumRecords)
                {
                    limitExceeded = true;
                    return false;
                }
                lines.push_back(line);
                return true;
            };
            std::size_t start = initialOffset;
            std::size_t index = initialOffset;
            while (index < bytes.size())
            {
                if (bytes[index] == '\r')
                {
                    const std::size_t textEnd = index;
                    if (index + 1 < bytes.size() && bytes[index + 1] == '\n')
                    {
                        if (!appendLine({start, textEnd, index + 2}))
                        {
                            return lines;
                        }
                        ++crlf;
                        index += 2;
                    }
                    else
                    {
                        if (!appendLine({start, textEnd, index + 1}))
                        {
                            return lines;
                        }
                        ++cr;
                        ++index;
                    }
                    start = index;
                }
                else if (bytes[index] == '\n')
                {
                    if (!appendLine({start, index, index + 1}))
                    {
                        return lines;
                    }
                    ++lf;
                    ++index;
                    start = index;
                }
                else
                {
                    ++index;
                }
            }
            if (start < bytes.size() || lines.empty() ||
                (completeFile && start == bytes.size()))
            {
                static_cast<void>(appendLine(
                    {start, bytes.size(), bytes.size()}));
            }
            return lines;
        }

        std::string ByteFingerprint(std::string_view bytes)
        {
            ProfileScope profile(ProfileStage::Hashing, bytes.size());
            const Blake3Hasher hasher;
            return hasher.Compute(std::as_bytes(std::span(
                bytes.data(), bytes.size()))).ToHex();
        }

#ifndef _WIN32
        std::string FormatTimestamp(std::filesystem::file_time_type value)
        {
            const auto systemTime = std::chrono::time_point_cast<
                std::chrono::system_clock::duration>(
                    value - std::filesystem::file_time_type::clock::now() +
                    std::chrono::system_clock::now());
            const std::time_t timestamp = std::chrono::system_clock::to_time_t(systemTime);
            std::tm utc{};
#ifdef _WIN32
            if (gmtime_s(&utc, &timestamp) != 0)
            {
                return {};
            }
#else
            if (gmtime_r(&timestamp, &utc) == nullptr)
            {
                return {};
            }
#endif
            std::ostringstream output;
            output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
            return output.str();
        }

#endif

        struct BoundedRead final
        {
            std::string Bytes;
            bool Complete = false;
            bool Opened = false;
            std::string Error;
        };

        template <typename Source>
        auto OpenInspectionInput(const Source& source)
        {
#ifdef _WIN32
            return NativeInput(source.Handle);
#else
            return std::ifstream(source.FullPath, std::ios::binary);
#endif
        }

        template <typename Input>
        BoundedRead ReadBounded(
            Input input,
            std::size_t limit,
            std::size_t& totalBytesRead,
            std::size_t totalLimit,
            std::optional<std::uintmax_t> expectedSize = std::nullopt,
            bool stableHandleHeld = false)
        {
            ProfileScope profile(ProfileStage::BoundedRead);
            profile.TrackBytes(totalBytesRead);
            BoundedRead result;
            if (!input)
            {
                result.Error = "Could not open the file for reading.";
                return result;
            }
            result.Opened = true;
            const std::size_t available = totalBytesRead < totalLimit
                ? totalLimit - totalBytesRead : 0;
            const std::size_t cap = std::min(limit, available);
            result.Bytes.reserve(std::min<std::size_t>(cap, 64 * 1024));
            std::array<char, 32 * 1024> buffer{};
            while (result.Bytes.size() < cap)
            {
                const std::size_t amount = std::min(
                    buffer.size(), cap - result.Bytes.size());
                input.read(buffer.data(), static_cast<std::streamsize>(amount));
                const auto got = static_cast<std::size_t>(input.gcount());
                if (got != 0)
                {
                    result.Bytes.append(buffer.data(), got);
                    totalBytesRead += got;
                }
                if (got < amount)
                {
                    if (input.bad())
                    {
                        result.Error = "A filesystem read error occurred.";
                    }
                    result.Complete = input.eof() && result.Error.empty() &&
                        (!expectedSize || result.Bytes.size() == *expectedSize);
                    return result;
                }
            }
            if (expectedSize && result.Bytes.size() == *expectedSize)
            {
                if (stableHandleHeld)
                {
                    result.Complete = true;
                }
                else if (totalBytesRead < totalLimit)
                {
                    char extra = 0;
                    input.read(&extra, 1);
                    const auto got = static_cast<std::size_t>(input.gcount());
                    totalBytesRead += got;
                    if (got != 0)
                    {
                        result.Error = "The file expanded while it was being read.";
                    }
                    else
                    {
                        result.Complete = input.eof() && !input.bad();
                    }
                }
            }
            return result;
        }

        std::string StripBom(std::string_view bytes, std::size_t& bomBytes,
            bool& utf16Bom)
        {
            bomBytes = 0;
            utf16Bom = false;
            if (bytes.starts_with("\xef\xbb\xbf"))
            {
                bomBytes = 3;
            }
            else if (bytes.starts_with("\xff\xfe") ||
                bytes.starts_with("\xfe\xff") ||
                bytes.starts_with(std::string_view("\0\0\xfe\xff", 4)))
            {
                utf16Bom = true;
            }
            return std::string(bytes.substr(bomBytes));
        }

        class Inspector final
        {
        public:
            Inspector(
                const WorkspaceInspectionRequest& request,
                const std::filesystem::path& root)
                :
                m_request(request),
                m_root(root),
                m_contentLimit(std::min(request.MaxReturnBytes,
                    std::max<std::size_t>(256, request.MaxOutputBytes / 8)))
            {
#ifdef _WIN32
                const auto openedRoot = OpenNativeRoot(root);
                if (openedRoot.Handle)
                {
                    m_rootHandle = openedRoot.Handle;
                    m_rootInfo = openedRoot.Info;
                    m_rootFinalPath = openedRoot.FinalPath;
                    m_rootReady = true;
                }
#endif
            }

            WorkspaceInspectionResult Run()
            {
#ifdef _WIN32
                if (!m_rootReady)
                {
                    Fail(7, "WORKSPACE_UNAVAILABLE",
                        "The workspace root could not be opened as a stable directory.");
                    Finalize();
                    return std::move(m_result);
                }
#endif
                const bool hasExplicitPathOperation =
                    m_request.Operation == "list" || m_request.Operation == "stat" ||
                    m_request.Operation == "read" || m_request.Operation == "search" ||
                    m_request.Operation == "symbols";
                if (hasExplicitPathOperation &&
                    IsSafeRelativePathSyntax(PathToUtf8(m_request.RelativePath)) &&
                    IsReservedRecoveryPath(m_request.RelativePath))
                {
                    Fail(7, "RECOVERY_ARTIFACT_PROTECTED",
                        "Workspace inspection omits reserved BootstrapForge recovery journal artifacts.",
                        PathToUtf8(m_request.RelativePath));
                    Finalize();
                    return std::move(m_result);
                }
                if (m_request.Operation == "tree") Tree();
                else if (m_request.Operation == "overview")
                {
                    Tree();
                    if (m_result.Fields.contains("entries")) MakeOverview();
                }
                else if (m_request.Operation == "index")
                {
                    InitializeIndex();
                    if (!m_request.ExpectedPersistentIndex.empty() &&
                        m_indexBaselineStatus != "persistent_untrusted")
                        Fail(4, "PERSISTENT_INDEX_REQUIRED", "The selected persistent index or its context did not match.");
                    else
                    {
                        Tree();
                        if (m_result.Fields.contains("entries")) MakeIndex();
                    }
                }
                else if (m_request.Operation == "delta")
                {
                    InitializeIndex();
                    if (m_indexBaselineStatus != "accepted_untrusted")
                        Fail(4, "DELTA_BASELINE_REQUIRED",
                            "A comparable retained index observation is required.");
                    else
                    {
                        Tree();
                        if (m_result.Fields.contains("entries")) MakeDelta();
                    }
                }
                else if (m_request.Operation == "list") List();
                else if (m_request.Operation == "stat") Stat();
                else if (m_request.Operation == "read") Read();
                else if (m_request.Operation == "search" || m_request.Operation == "symbols") Search();
                else Fail(2, "INVALID_ARGUMENTS", "Unknown inspection operation.");
                Finalize();
                return std::move(m_result);
            }

            // Scheduling hint only: no source bytes read and no authority
            // carried into the independently validated worker observation.
            std::optional<std::size_t> EstimateBatchRead() const
            {
#ifdef _WIN32
                if (!m_rootReady) return std::nullopt;
                const auto resolved = ResolveRequested(m_request.RelativePath);
                if (resolved.Result != Resolution::Found ||
                    IsProtectedResolvedPath(resolved, m_request.RelativePath))
                    return std::nullopt;
                bool symlink = false, reparse = false;
                if (NativeTypeName(resolved.NativeInfo, symlink, reparse) != "file")
                    return std::nullopt;
                const auto size = static_cast<std::size_t>(std::min<std::uintmax_t>(
                    resolved.NativeInfo.Size, m_request.MaxTotalBytes));
                if (m_request.Operation == "stat")
                    return m_request.Hash ? std::max<std::size_t>(4, size) : 4;
                const auto scan = std::max<std::size_t>(4, std::min(size, m_request.MaxFileBytes));
                return std::min(m_request.MaxTotalBytes,
                    scan + (m_request.Hash ? size : 0) + 4);
#else
                return std::nullopt;
#endif
            }

        private:
            struct Entry final
            {
                std::filesystem::path FullPath;
                std::filesystem::path RelativePath;
#ifdef _WIN32
                NativeFileIdentity Identity;
                std::vector<NativeHandlePtr> AncestorHandles;
                NativeHandlePtr Handle;
                NativeFileInfo Info;
                bool HasIdentity = false;
#endif
            };

            ResolvedPath ResolveRequested(
                std::string_view requested,
                bool allowFinalLink = true) const
            {
                ProfileScope profile(ProfileStage::PathResolution);
#ifdef _WIN32
                return ResolvePathWithHandles(m_root, requested, allowFinalLink,
                    m_rootHandle, m_rootInfo, m_rootFinalPath);
#else
                return ResolvePath(m_root, requested, allowFinalLink);
#endif
            }

            bool IsProtectedResolvedPath(
                const ResolvedPath& resolved,
                std::string_view requested) const
            {
                if (IsSafeRelativePathSyntax(requested) &&
                    IsReservedRecoveryPath(PathFromUtf8(requested)))
                {
                    return true;
                }
#ifdef _WIN32
                if (resolved.Result != Resolution::Found ||
                    resolved.FinalPath.empty())
                {
                    return false;
                }
                const std::wstring rootPath = NormalizeWindowsPath(m_rootFinalPath);
                const std::wstring finalPath = NormalizeWindowsPath(resolved.FinalPath);
                if (rootPath.empty() || !IsPathWithin(rootPath, finalPath) ||
                    finalPath == rootPath || rootPath.size() >= finalPath.size())
                {
                    return false;
                }
                std::size_t relativeOffset = rootPath.size();
                if (rootPath.back() != L'\\' &&
                    relativeOffset < finalPath.size() &&
                    finalPath[relativeOffset] == L'\\')
                {
                    ++relativeOffset;
                }
                return IsReservedRecoveryPath(std::filesystem::path(
                    finalPath.substr(relativeOffset)));
#else
                static_cast<void>(resolved);
                return false;
#endif
            }

            bool RejectProtectedResolvedPath(
                const ResolvedPath& resolved,
                std::string_view requested)
            {
                if (!IsProtectedResolvedPath(resolved, requested))
                {
                    return false;
                }
                Fail(7, "RECOVERY_ARTIFACT_PROTECTED",
                    "Workspace inspection omits reserved BootstrapForge recovery journal artifacts.",
                    std::string(requested));
                return true;
            }

            Entry EntryForResolved(
                const ResolvedPath& resolved,
                std::string_view relative) const
            {
                Entry entry;
                entry.FullPath = resolved.FullPath;
                entry.RelativePath = PathFromUtf8(relative);
#ifdef _WIN32
                entry.Handle = resolved.Handle;
                entry.Info = resolved.NativeInfo;
                entry.Identity = resolved.NativeInfo.Identity;
                entry.HasIdentity = true;
                entry.AncestorHandles = resolved.AncestorHandles;
#endif
                return entry;
            }

            Json EntryJson(Entry& entry)
            {
                Json item = {
                    {"path", PathToUtf8(entry.RelativePath)},
                    {"hidden", false},
                    {"symlink", false},
                    {"reparsePoint", false},
                    {"sizeBytes", nullptr},
                    {"unreadable", false}};
#ifdef _WIN32
                auto opened = OpenNativePath(
                    entry.FullPath, m_rootFinalPath,
                    PathToUtf8(entry.RelativePath), true,
                    entry.HasIdentity
                        ? std::optional<NativeFileIdentity>(entry.Identity)
                        : std::nullopt,
                    (entry.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                        ? FILE_SHARE_READ | FILE_SHARE_WRITE
                        : FILE_SHARE_READ);
                if (!opened.Handle)
                {
                    const bool changed = opened.Error == ERROR_FILE_INVALID;
                    item["type"] = "unreadable";
                    item["unreadable"] = true;
                    AddDiagnostic(changed
                            ? "FILESYSTEM_CHANGED_DURING_INSPECTION"
                            : "FILESYSTEM_ACCESS_FAILURE",
                        "warning",
                        changed
                            ? "The directory entry changed after it was enumerated."
                            : "Could not safely open the directory entry: " +
                                NativeErrorMessage(opened.Error),
                        PathToUtf8(entry.RelativePath));
                    Truncate(changed ? "file_changed_during_inspection"
                                     : "unreadable_entry");
                    return item;
                }
                entry.Handle = std::move(opened.Handle);
                entry.Info = opened.Info;
                const bool reparse =
                    (entry.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
                const bool symlink = reparse &&
                    entry.Info.ReparseTag == IO_REPARSE_TAG_SYMLINK;
                const bool directory =
                    (entry.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                item["type"] = symlink ? "symlink" : (reparse
                    ? "reparse_point" : (directory ? "directory" : "file"));
                item["hidden"] =
                    (!PathToUtf8(entry.FullPath.filename()).empty() &&
                        PathToUtf8(entry.FullPath.filename()).front() == '.') ||
                    (entry.Info.Attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
                item["symlink"] = symlink;
                item["reparsePoint"] = reparse;
                if (!reparse && !directory)
                {
                    ++m_filesVisited;
                    item["sizeBytes"] = entry.Info.Size;
                }
                return item;
#else
                std::error_code error;
                const auto status = std::filesystem::symlink_status(
                    entry.FullPath, error);
                if (error)
                {
                    item["type"] = "unreadable";
                    item["unreadable"] = true;
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not inspect directory entry: " + error.message(),
                        PathToUtf8(entry.RelativePath));
                    Truncate("unreadable_entry");
                    return item;
                }

                bool symlink = false;
                bool reparse = false;
                const std::string type = TypeName(
                    entry.FullPath, status, symlink, reparse, error);
                item["type"] = type;
                item["symlink"] = symlink;
                item["reparsePoint"] = reparse;
                const bool followsNormalPath =
                    type == "directory" || type == "file";
                const auto originalSnapshot = followsNormalPath
                    ? CapturePathSnapshot(entry.FullPath) : PathSnapshot{};
                if (followsNormalPath && (!originalSnapshot.Valid ||
                    !IsExpectedCanonicalPath(
                        m_root, entry.FullPath, entry.RelativePath)))
                {
                    item["type"] = "unreadable";
                    item["unreadable"] = true;
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The entry no longer resolves to its expected workspace location.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("file_changed_during_inspection");
                    return item;
                }
                if (error)
                {
                    item["unreadable"] = true;
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not inspect entry attributes: " + error.message(),
                        PathToUtf8(entry.RelativePath));
                    Truncate("unreadable_entry");
                }
                else if (type == "file")
                {
                    ++m_filesVisited;
                    const auto size = std::filesystem::file_size(
                        entry.FullPath, error);
                    if (!error)
                    {
                        item["sizeBytes"] = size;
                    }
                    else
                    {
                        item["unreadable"] = true;
                        AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                            "Could not read file size: " + error.message(),
                            PathToUtf8(entry.RelativePath));
                        Truncate("unreadable_entry");
                    }
                }
                if (followsNormalPath && !SamePathSnapshot(
                        originalSnapshot, CapturePathSnapshot(entry.FullPath)))
                {
                    item["type"] = "unreadable";
                    item["unreadable"] = true;
                    item["sizeBytes"] = nullptr;
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The entry identity or size changed during inspection.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("file_changed_during_inspection");
                }
                return item;
#endif
            }

            bool IsExcluded(const std::filesystem::path& relative) const
            {
                const std::string path = PathToUtf8(relative);
                const std::string filename = PathToUtf8(relative.filename());
                if (LowerAscii(filename) == ".git" ||
                    IsReservedRecoveryPath(relative))
                {
                    return true;
                }
                return MatchesAny(m_request.ExcludePatterns, path, filename);
            }

            bool IsIncluded(const std::filesystem::path& path) const
            {
                if (m_request.IncludePatterns.empty())
                {
                    return true;
                }
                const std::string filename = PathToUtf8(path.filename());
                return std::any_of(m_request.IncludePatterns.begin(),
                    m_request.IncludePatterns.end(),
                    [&filename](const std::string& pattern)
                    {
                        return GlobMatch(pattern, filename);
                    });
            }

            bool SortedChildren(
                const Entry& directory,
                std::vector<Entry>& entries)
            {
                ++m_directoriesVisited;
                const std::size_t remaining = m_request.MaxEntries > m_entriesInspected
                    ? m_request.MaxEntries - m_entriesInspected : 0;
                if (remaining == 0)
                {
                    Truncate("max_entries");
                    m_stopped = true;
                    return false;
                }
#ifdef _WIN32
                if (!directory.Handle)
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "A directory could not be enumerated through its verified handle.",
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }
                auto enumeration = OpenNativePath(
                    directory.FullPath, m_rootFinalPath,
                    PathToUtf8(directory.RelativePath), false,
                    directory.HasIdentity
                        ? std::optional<NativeFileIdentity>(directory.Identity)
                        : std::nullopt,
                    FILE_SHARE_READ);
                if (!enumeration.Handle ||
                    (enumeration.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
                {
                    const bool changed = enumeration.Error == ERROR_FILE_INVALID;
                    AddDiagnostic(changed
                            ? "FILESYSTEM_CHANGED_DURING_INSPECTION"
                            : "FILESYSTEM_ACCESS_FAILURE",
                        "warning",
                        changed
                            ? "The directory identity changed before enumeration."
                            : "Could not lock the directory for enumeration: " +
                                NativeErrorMessage(enumeration.Error),
                        PathToUtf8(directory.RelativePath));
                    Truncate(changed ? "file_changed_during_inspection"
                                     : "unreadable_directory");
                    return false;
                }

                alignas(FILE_ID_BOTH_DIR_INFO)
                    std::array<std::byte, 64 * 1024> buffer{};
                bool restart = true;
                for (;;)
                {
                    const auto informationClass = restart
                        ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo;
                    restart = false;
                    if (!GetFileInformationByHandleEx(
                            enumeration.Handle->Get(), informationClass,
                            buffer.data(), static_cast<DWORD>(buffer.size())))
                    {
                        const DWORD error = GetLastError();
                        if (error == ERROR_NO_MORE_FILES)
                        {
                            break;
                        }
                        AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                            "Could not enumerate the verified directory handle: " +
                                NativeErrorMessage(error),
                            PathToUtf8(directory.RelativePath));
                        Truncate("unreadable_directory");
                        entries.clear();
                        return false;
                    }

                    auto* information = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(
                        buffer.data());
                    for (;;)
                    {
                        const std::wstring name(
                            information->FileName,
                            information->FileNameLength / sizeof(wchar_t));
                        if (name != L"." && name != L"..")
                        {
                            if (entries.size() >= remaining ||
                                entries.size() >= DirectorySortHardLimit)
                            {
                                ++m_entriesInspected;
                                Truncate(entries.size() >= DirectorySortHardLimit
                                    ? "directory_sort_limit" : "max_entries");
                                entries.clear();
                                m_stopped = true;
                                return false;
                            }
                            const std::filesystem::path full =
                                directory.FullPath / std::filesystem::path(name);
                            Entry child;
                            child.FullPath = full;
                            child.RelativePath = full.lexically_relative(m_root);
                            const std::size_t pathBytes =
                                PathToUtf8(child.RelativePath).size();
                            if (pathBytes > m_request.MaxOutputBytes -
                                std::min(m_entryPathBytesCollected,
                                    m_request.MaxOutputBytes))
                            {
                                ++m_entriesInspected;
                                Truncate("max_output_bytes");
                                entries.clear();
                                m_stopped = true;
                                return false;
                            }
                            m_entryPathBytesCollected += pathBytes;
                            child.Identity.VolumeSerial =
                                directory.Info.Identity.VolumeSerial;
                            const auto fileId = static_cast<std::uint64_t>(
                                information->FileId.QuadPart);
                            child.Identity.FileIndexHigh =
                                static_cast<DWORD>(fileId >> 32);
                            child.Identity.FileIndexLow =
                                static_cast<DWORD>(fileId & 0xffffffffU);
                            child.Info.Identity = child.Identity;
                            child.Info.Attributes = information->FileAttributes;
                            child.Info.Size = information->EndOfFile.QuadPart < 0
                                ? 0 : static_cast<std::uint64_t>(
                                    information->EndOfFile.QuadPart);
                            child.Info.LastWriteTime.dwLowDateTime =
                                information->LastWriteTime.LowPart;
                            child.Info.LastWriteTime.dwHighDateTime =
                                static_cast<DWORD>(information->LastWriteTime.HighPart);
                            child.HasIdentity = true;
                            child.AncestorHandles = directory.AncestorHandles;
                            child.AncestorHandles.push_back(enumeration.Handle);
                            entries.push_back(std::move(child));
                            ++m_entriesInspected;
                        }
                        if (information->NextEntryOffset == 0)
                        {
                            break;
                        }
                        information = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(
                            reinterpret_cast<std::byte*>(information) +
                            information->NextEntryOffset);
                    }
                }
                std::sort(entries.begin(), entries.end(),
                    [](const Entry& left, const Entry& right)
                    {
                        return PathToUtf8(left.RelativePath) <
                            PathToUtf8(right.RelativePath);
                    });
                return true;
#else
                const auto& directoryPath = directory.FullPath;
                const auto directorySnapshot = CapturePathSnapshot(directoryPath);
                if (!directorySnapshot.Valid ||
                    !IsExpectedCanonicalPath(
                        m_root, directoryPath, directory.RelativePath))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The directory path no longer resolves to its expected workspace location.",
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }
                std::error_code error;
                std::filesystem::directory_iterator iterator(directoryPath, error);
                if (error)
                {
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not enumerate directory: " + error.message(),
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }

                const std::filesystem::directory_iterator end;
                while (iterator != end)
                {
                    if (entries.size() >= remaining ||
                        entries.size() >= DirectorySortHardLimit)
                    {
                        ++m_entriesInspected;
                        Truncate(entries.size() >= DirectorySortHardLimit
                            ? "directory_sort_limit" : "max_entries");
                        entries.clear();
                        m_stopped = true;
                        return false;
                    }
                    const auto full = iterator->path();
                    Entry child{full, full.lexically_relative(m_root)};
                    const std::size_t pathBytes =
                        PathToUtf8(child.RelativePath).size();
                    if (pathBytes > m_request.MaxOutputBytes -
                        std::min(m_entryPathBytesCollected, m_request.MaxOutputBytes))
                    {
                        ++m_entriesInspected;
                        Truncate("max_output_bytes");
                        entries.clear();
                        m_stopped = true;
                        return false;
                    }
                    m_entryPathBytesCollected += pathBytes;
                    entries.push_back(std::move(child));
                    ++m_entriesInspected;
                    iterator.increment(error);
                    if (error)
                    {
                        AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                            "Directory enumeration stopped: " + error.message(),
                            PathToUtf8(directory.RelativePath));
                        Truncate("unreadable_directory");
                        entries.clear();
                        return false;
                    }
                }
                const auto finalDirectorySnapshot =
                    CapturePathSnapshot(directoryPath);
                if (!SamePathSnapshot(directorySnapshot, finalDirectorySnapshot) ||
                    !IsExpectedCanonicalPath(
                        m_root, directoryPath, directory.RelativePath))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The directory identity or contents changed during enumeration.",
                        PathToUtf8(directory.RelativePath));
                    Truncate("file_changed_during_inspection");
                    entries.clear();
                    return false;
                }
                std::sort(entries.begin(), entries.end(),
                    [](const Entry& left, const Entry& right)
                    {
                        return PathToUtf8(left.RelativePath) <
                            PathToUtf8(right.RelativePath);
                    });
                return true;
#endif
            }

            void Tree()
            {
                ProfileScope profile(ProfileStage::Traversal);
                if (m_request.RelativePath != ".")
                {
                    const auto& requested = m_request.RelativePath;
                    if (!IsSafeRelativePathSyntax(requested))
                    {
                        Fail(4, "PATH_TRAVERSAL", "The requested path is not workspace-relative.", requested);
                        return;
                    }
                    const auto relative = PathFromUtf8(requested).lexically_normal();
                    // Apply exclusions to every ancestor, not just the
                    // selected directory, so scoping cannot bypass pruning.
                    const auto excluded = [&](const std::filesystem::path& path)
                    {
                        std::filesystem::path prefix;
                        for (const auto& part : path)
                        {
                            if (part.empty() || part == ".") continue;
                            prefix /= part;
                            if (IsExcluded(prefix)) return true;
                        }
                        return false;
                    };
                    if (IsReservedRecoveryPath(relative))
                    {
                        Fail(7, "RECOVERY_ARTIFACT_PROTECTED",
                            "Workspace inspection omits reserved BootstrapForge recovery journal artifacts.", requested);
                        return;
                    }
                    if (excluded(relative))
                    {
                        Fail(4, "INSPECTION_PATH_EXCLUDED", "The requested tree is excluded.", requested);
                        return;
                    }
                    const auto resolved = ResolveRequested(requested, false);
                    if (RejectProtectedResolvedPath(resolved, requested) ||
                        !RequireDirectory(resolved, requested))
                        return;
#ifdef _WIN32
                    const auto rootPath = NormalizeWindowsPath(m_rootFinalPath);
                    const auto finalPath = NormalizeWindowsPath(resolved.FinalPath);
                    if (rootPath.empty() || !IsPathWithin(rootPath, finalPath))
                    {
                        Fail(4, "PATH_TRAVERSAL", "The resolved tree is outside the workspace.", requested);
                        return;
                    }
                    if (finalPath != rootPath)
                    {
                        auto offset = rootPath.size();
                        if (rootPath.back() != L'\\' && offset < finalPath.size() &&
                            finalPath[offset] == L'\\') ++offset;
                        if (excluded(std::filesystem::path(finalPath.substr(offset))))
                        {
                            Fail(4, "INSPECTION_PATH_EXCLUDED", "The resolved tree is excluded.", requested);
                            return;
                        }
                    }
#endif
                    const auto canonicalRelative = resolved.FullPath.lexically_relative(m_root);
                    auto directory = EntryForResolved(resolved, PathToUtf8(canonicalRelative));
                    Json rootItem = EntryJson(directory);
                    if (rootItem.at("type") != "directory")
                    {
                        Fail(7, "FILESYSTEM_ACCESS_FAILURE", "The requested tree changed during inspection.", requested);
                        return;
                    }
                    rootItem["depth"] = 0;
                    Json scoped = Json::array();
                    scoped.push_back(std::move(rootItem));
                    WalkTree(directory, 0, scoped);
                    m_result.Fields["path"] = PathToUtf8(canonicalRelative);
                    m_result.Fields["entries"] = std::move(scoped);
                    m_result.Fields["filters"] = {
                        {"defaultExclusions", DefaultExclusions()},
                        {"exclude", m_request.ExcludePatterns}};
                    return;
                }
                Json entries = Json::array();
                entries.push_back({
                    {"path", "."}, {"type", "directory"}, {"depth", 0},
                    {"hidden", false}, {"symlink", false},
                    {"reparsePoint", false}, {"sizeBytes", nullptr},
                    {"unreadable", false}});
#ifdef _WIN32
                Entry rootDirectory;
                rootDirectory.FullPath = m_root;
                rootDirectory.RelativePath = ".";
                rootDirectory.Handle = m_rootHandle;
                rootDirectory.Info = m_rootInfo;
                rootDirectory.Identity = m_rootInfo.Identity;
                rootDirectory.HasIdentity = true;
                WalkTree(rootDirectory, 0, entries);
#else
                Entry rootDirectory{m_root, "."};
                WalkTree(rootDirectory, 0, entries);
#endif
                m_result.Fields["entries"] = std::move(entries);
                m_result.Fields["filters"] = {
                    {"defaultExclusions", DefaultExclusions()},
                    {"exclude", m_request.ExcludePatterns}};
            }

            void WalkTree(
                const Entry& directory,
                std::size_t depth,
                Json& output)
            {
                if (depth >= m_request.MaxDepth)
                {
                    static_cast<void>(DirectoryHasChild(directory));
                    return;
                }
                std::vector<Entry> children;
                if (!SortedChildren(directory, children))
                {
                    return;
                }
                for (auto& child : children)
                {
                    if (IsExcluded(child.RelativePath))
                    {
                        ++m_filteredEntries;
                        continue;
                    }
                    Json item = EntryJson(child);
                    item["depth"] = depth + 1;
                    const std::string type = item.at("type").get<std::string>();
                    output.push_back(std::move(item));
                    if ((m_request.Operation == "overview" || m_request.Operation == "index" ||
                        m_request.Operation == "delta") && type == "file" && IsCppSource(child.RelativePath))
                    {
                        ++m_overviewCppFiles;
                        if (!m_overviewScanStopped)
                        {
                            if (m_overviewSourceAttempts >= m_request.MaxFiles ||
                                m_bytesRead >= m_request.MaxTotalBytes)
                            {
                                Truncate(m_overviewSourceAttempts >= m_request.MaxFiles
                                    ? "max_files" : "max_total_bytes");
                                m_overviewScanStopped = true;
                            }
                            else
                            {
                                ++m_overviewSourceAttempts;
                                SearchFile(child, m_overviewSymbols);
                            }
                        }
                    }
                    if (type == "directory")
                    {
                        if (depth + 1 >= m_request.MaxDepth)
                        {
                            if (DirectoryHasChild(child))
                            {
                                Truncate("max_depth");
                            }
                        }
                        else
                        {
                            WalkTree(child, depth + 1, output);
                        }
                    }
                    if (m_stopped)
                    {
                        return;
                    }
                }
            }

            bool DirectoryHasChild(const Entry& directory)
            {
                if (m_entriesInspected >= m_request.MaxEntries)
                {
                    Truncate("max_entries");
                    m_stopped = true;
                    return false;
                }
#ifdef _WIN32
                if (!directory.Handle)
                {
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not inspect an unverified directory handle.",
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }
                auto enumeration = OpenNativePath(
                    directory.FullPath, m_rootFinalPath,
                    PathToUtf8(directory.RelativePath), false,
                    directory.HasIdentity
                        ? std::optional<NativeFileIdentity>(directory.Identity)
                        : std::nullopt,
                    FILE_SHARE_READ);
                if (!enumeration.Handle)
                {
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not lock the directory to inspect its contents: " +
                            NativeErrorMessage(enumeration.Error),
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }
                alignas(FILE_ID_BOTH_DIR_INFO)
                    std::array<std::byte, 4 * 1024> buffer{};
                bool restart = true;
                for (;;)
                {
                    if (!GetFileInformationByHandleEx(enumeration.Handle->Get(),
                            restart ? FileIdBothDirectoryRestartInfo
                                    : FileIdBothDirectoryInfo,
                            buffer.data(), static_cast<DWORD>(buffer.size())))
                    {
                        const DWORD error = GetLastError();
                        if (error == ERROR_NO_MORE_FILES)
                        {
                            return false;
                        }
                        AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                            "Could not inspect directory contents: " +
                                NativeErrorMessage(error),
                            PathToUtf8(directory.RelativePath));
                        Truncate("unreadable_directory");
                        return false;
                    }
                    restart = false;
                    auto* information = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(
                        buffer.data());
                    for (;;)
                    {
                        const std::wstring name(information->FileName,
                            information->FileNameLength / sizeof(wchar_t));
                        if (name != L"." && name != L"..")
                        {
                            ++m_entriesInspected;
                            if (m_entriesInspected > m_request.MaxEntries)
                            {
                                Truncate("max_entries");
                                m_stopped = true;
                            }
                            else
                            {
                                Truncate("max_depth");
                            }
                            return true;
                        }
                        if (information->NextEntryOffset == 0)
                        {
                            break;
                        }
                        information = reinterpret_cast<FILE_ID_BOTH_DIR_INFO*>(
                            reinterpret_cast<std::byte*>(information) +
                            information->NextEntryOffset);
                    }
                }
#else
                const auto before = CapturePathSnapshot(directory.FullPath);
                if (!before.Valid || !IsExpectedCanonicalPath(
                        m_root, directory.FullPath, directory.RelativePath))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The directory path no longer resolves inside its expected workspace location.",
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }
                std::error_code error;
                std::filesystem::directory_iterator iterator(directory.FullPath, error);
                if (error)
                {
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not inspect directory contents: " + error.message(),
                        PathToUtf8(directory.RelativePath));
                    Truncate("unreadable_directory");
                    return false;
                }
                if (iterator != std::filesystem::directory_iterator{})
                {
                    ++m_entriesInspected;
                    const auto after = CapturePathSnapshot(directory.FullPath);
                    if (!SamePathSnapshot(before, after) ||
                        !IsExpectedCanonicalPath(
                            m_root, directory.FullPath, directory.RelativePath))
                    {
                        AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                            "The directory identity or contents changed during inspection.",
                            PathToUtf8(directory.RelativePath));
                        Truncate("file_changed_during_inspection");
                        return false;
                    }
                    if (m_entriesInspected > m_request.MaxEntries)
                    {
                        Truncate("max_entries");
                        m_stopped = true;
                    }
                    else
                    {
                        Truncate("max_depth");
                    }
                    return true;
                }
                const auto after = CapturePathSnapshot(directory.FullPath);
                if (!SamePathSnapshot(before, after) ||
                    !IsExpectedCanonicalPath(
                        m_root, directory.FullPath, directory.RelativePath))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The directory identity or contents changed during inspection.",
                        PathToUtf8(directory.RelativePath));
                    Truncate("file_changed_during_inspection");
                    return false;
                }
                return false;
#endif
            }

            void List()
            {
                ProfileScope profile(ProfileStage::Traversal);
                const auto resolved = ResolveRequested(m_request.RelativePath);
                if (RejectProtectedResolvedPath(resolved,
                        PathToUtf8(m_request.RelativePath)))
                {
                    return;
                }
                if (!RequireDirectory(resolved, m_request.RelativePath))
                {
                    return;
                }
                Json entries = Json::array();
                std::vector<Entry> children;
                auto directory = EntryForResolved(resolved, m_request.RelativePath);
                if (SortedChildren(directory, children))
                {
                    for (auto& child : children)
                    {
                        if (IsExcluded(child.RelativePath))
                        {
                            ++m_filteredEntries;
                            continue;
                        }
                        entries.push_back(EntryJson(child));
                    }
                }
                m_result.Fields["path"] = m_request.RelativePath;
                m_result.Fields["entries"] = std::move(entries);
                m_result.Fields["filters"] = {
                    {"defaultExclusions", DefaultExclusions()},
                    {"exclude", m_request.ExcludePatterns}};
            }

            bool RequireDirectory(
                const ResolvedPath& resolved,
                std::string_view requested)
            {
                switch (resolved.Result)
                {
                case Resolution::Found:
                    if (std::filesystem::is_directory(resolved.Status))
                    {
                        return true;
                    }
                    Fail(7, "PATH_NOT_DIRECTORY", "The requested path is not a directory.",
                        std::string(requested));
                    return false;
                case Resolution::Missing:
                    Fail(7, "PATH_NOT_FOUND", "The requested path does not exist.",
                        std::string(requested));
                    return false;
                case Resolution::Unsafe:
                    Fail(4, "PATH_TRAVERSAL", "The requested path is not workspace-relative.",
                        std::string(requested));
                    return false;
                case Resolution::Prohibited:
                    Fail(4, "SYMLINK_OR_REPARSE_POINT",
                        "The requested path traverses a symbolic link or reparse point.",
                        std::string(requested));
                    return false;
                case Resolution::InvalidParent:
                    Fail(7, "PATH_NOT_DIRECTORY",
                        "A parent component of the requested path is not a directory.",
                        std::string(requested));
                    return false;
                case Resolution::Unreadable:
                    Fail(7, "FILESYSTEM_ACCESS_FAILURE",
                        "The requested path could not be inspected: " + resolved.Error.message(),
                        std::string(requested));
                    return false;
                }
                return false;
            }

            void Stat()
            {
                ProfileScope profile(ProfileStage::StatPipeline);
                const auto resolved = ResolveRequested(m_request.RelativePath);
                if (RejectProtectedResolvedPath(resolved,
                        PathToUtf8(m_request.RelativePath)))
                {
                    return;
                }
                if (!RequireFound(resolved, m_request.RelativePath))
                {
                    return;
                }

                bool symlink = false;
                bool reparse = false;
                std::error_code error;
#ifdef _WIN32
                const std::string type = NativeTypeName(
                    resolved.NativeInfo, symlink, reparse);
#else
                const std::string type = TypeName(
                    resolved.FullPath, resolved.Status, symlink, reparse, error);
#endif
                Json file = {
                    {"path", m_request.RelativePath},
                    {"type", type},
                    {"sizeBytes", nullptr},
#ifdef _WIN32
                    {"hidden", (resolved.NativeInfo.Attributes & FILE_ATTRIBUTE_HIDDEN) != 0 ||
                        PathToUtf8(resolved.FullPath.filename()).starts_with(".")},
#else
                    {"hidden", IsHidden(resolved.FullPath)},
#endif
                    {"symlink", symlink},
                    {"reparsePoint", reparse},
                    {"modifiedTimeUtc", nullptr},
                    {"encoding", "not_inspected"},
                    {"hasBOM", nullptr},
                    {"blake3", nullptr},
                    {"hashStatus", m_request.Hash ? "not_available" : "not_requested"}};
                if (error)
                {
                    Fail(7, "FILESYSTEM_ACCESS_FAILURE",
                        "Could not inspect the requested entry: " + error.message(),
                        m_request.RelativePath);
                    return;
                }
                std::optional<std::uintmax_t> originalSize;
#ifndef _WIN32
                PathSnapshot originalSnapshot;
#endif
                if (type == "file")
                {
                    ++m_filesVisited;
#ifdef _WIN32
                    const std::uintmax_t size = resolved.NativeInfo.Size;
#else
                    originalSnapshot = CapturePathSnapshot(resolved.FullPath);
                    if (!originalSnapshot.Valid || !IsExpectedCanonicalPath(
                            m_root, resolved.FullPath,
                            PathFromUtf8(m_request.RelativePath)))
                    {
                        Fail(7, "FILESYSTEM_ACCESS_FAILURE",
                            "Could not capture the file identity before inspection.",
                            m_request.RelativePath);
                        return;
                    }
                    const auto size = std::filesystem::file_size(
                        resolved.FullPath, error);
                    if (error)
                    {
                        Fail(7, "FILESYSTEM_ACCESS_FAILURE",
                            "Could not read file size: " + error.message(),
                            m_request.RelativePath);
                        return;
                    }
#endif
                    originalSize = size;
                    file["sizeBytes"] = size;
                    if (m_request.Hash)
                    {
                        if (size > m_request.MaxHashBytes)
                        {
                            file["hashStatus"] = "limit_exceeded";
                            Truncate("max_hash_bytes");
                        }
                        else
                        {
                            auto read = ReadBounded(OpenInspectionInput(resolved),
                                m_request.MaxHashBytes, m_bytesRead,
                                m_request.MaxTotalBytes, size,
                                StableReadHandleHeld);
                            if (!read.Opened || !read.Error.empty())
                            {
                                Fail(7, "FILESYSTEM_READ_FAILURE",
                                    read.Error.empty() ? "Could not open file." : read.Error,
                                    m_request.RelativePath);
                                return;
                            }
                            ++m_filesRead;
                            if (read.Complete)
                            {
#ifndef _WIN32
                                const std::size_t remainingVerificationBytes =
                                    m_request.MaxTotalBytes > m_bytesRead
                                        ? m_request.MaxTotalBytes - m_bytesRead : 0;
                                if (read.Bytes.size() > remainingVerificationBytes)
                                {
                                    file["hashStatus"] = "consistency_unverified";
                                    Truncate("max_total_bytes");
                                }
                                else if (!VerifyReadPrefix(resolved.FullPath,
                                        read.Bytes, m_bytesRead,
                                        m_request.MaxTotalBytes))
                                {
                                    file["hashStatus"] = "changed_during_inspection";
                                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION",
                                        "warning",
                                        "The raw bytes changed or became unavailable during hash verification.",
                                        m_request.RelativePath);
                                    Truncate("file_changed_during_inspection");
                                }
#endif
                                if (file["hashStatus"] != "consistency_unverified" &&
                                    file["hashStatus"] != "changed_during_inspection")
                                {
                                std::size_t bomBytes = 0;
                                bool utf16Bom = false;
                                static_cast<void>(StripBom(read.Bytes, bomBytes, utf16Bom));
                                file["hasBOM"] = bomBytes != 0 || utf16Bom;
                                file["encoding"] = utf16Bom
                                    ? "unsupported_utf16_or_utf32"
                                    : (IsUtf8Text(std::string_view(read.Bytes).substr(bomBytes))
                                        ? "utf-8" : "binary");
                                file["blake3"] = ByteFingerprint(read.Bytes);
                                file["hashStatus"] = "available";
                                m_bytesScanned += read.Bytes.size();
                                }
                            }
                            else
                            {
                                const bool bytesReadButNotVerifiable =
                                    read.Bytes.size() == size &&
                                    m_bytesRead >= m_request.MaxTotalBytes;
                                file["hashStatus"] = bytesReadButNotVerifiable
                                    ? "consistency_unverified" : "limit_exceeded";
                                Truncate(bytesReadButNotVerifiable
                                    ? "consistency_unverified"
                                    : (m_bytesRead >= m_request.MaxTotalBytes
                                        ? "max_total_bytes" : "max_hash_bytes"));
                            }
                        }
                    }
                    else
                    {
                        auto input = OpenInspectionInput(resolved);
                        if (!input)
                        {
                            AddDiagnostic("FILESYSTEM_READ_FAILURE", "warning",
                                "Could not inspect file encoding.", m_request.RelativePath);
                            Truncate("unreadable_file");
                        }
                        else
                        {
                            std::array<char, 4> prefix{};
                            input.read(prefix.data(), 4);
                            const auto prefixLength = static_cast<std::size_t>(
                                input.gcount());
                            const std::string_view first(prefix.data(), prefixLength);
                            const bool utf8Bom = first.starts_with("\xef\xbb\xbf");
                            const bool utf16Bom = first.starts_with("\xff\xfe") ||
                                first.starts_with("\xfe\xff") ||
                                first.starts_with(std::string_view("\0\0\xfe\xff", 4));
                            file["hasBOM"] = utf8Bom || utf16Bom;
                            file["encoding"] = utf16Bom
                        ? "unsupported_utf16_or_utf32" : "not_inspected";
                            m_bytesRead += prefixLength;
#ifndef _WIN32
                            const std::size_t remainingVerificationBytes =
                                m_request.MaxTotalBytes > m_bytesRead
                                    ? m_request.MaxTotalBytes - m_bytesRead : 0;
                            if (prefixLength > remainingVerificationBytes)
                            {
                                file["hasBOM"] = nullptr;
                                file["encoding"] = "not_inspected";
                                Truncate("consistency_unverified");
                            }
                            else if (!VerifyReadPrefix(resolved.FullPath, first,
                                    m_bytesRead, m_request.MaxTotalBytes))
                            {
                                file["hasBOM"] = nullptr;
                                file["encoding"] = "not_inspected";
                                AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION",
                                    "warning",
                                    "The bytes used to inspect the file prefix changed or became unavailable.",
                                    m_request.RelativePath);
                                Truncate("file_changed_during_inspection");
                            }
#endif
                            ++m_filesRead;
                        }
                    }
                }
                if (originalSize)
                {
#ifdef _WIN32
                    const bool unchanged = NativeSnapshotUnchanged(
                        resolved.Handle, resolved.NativeInfo);
                    if (!unchanged)
                    {
                        AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                            "The opened file identity, size, or write state changed during inspection.",
                            m_request.RelativePath);
                        Truncate("file_changed_during_inspection");
                        if (m_request.Hash)
                        {
                            file["blake3"] = nullptr;
                            file["hashStatus"] = "changed_during_inspection";
                        }
                    }
#else
                    const auto finalSnapshot = CapturePathSnapshot(resolved.FullPath);
                    const auto sizeAfterInspection = std::filesystem::file_size(
                        resolved.FullPath, error);
                    if (error || sizeAfterInspection != *originalSize ||
                        !SamePathSnapshot(originalSnapshot, finalSnapshot) ||
                        !IsExpectedCanonicalPath(m_root, resolved.FullPath,
                            PathFromUtf8(m_request.RelativePath)))
                    {
                        AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                            error || !finalSnapshot.Valid
                                ? "The file could not be rechecked after inspection."
                                : "The file identity, size, or change state changed during inspection.",
                            m_request.RelativePath);
                        Truncate("file_changed_during_inspection");
                        if (m_request.Hash)
                        {
                            file["blake3"] = nullptr;
                            file["hashStatus"] = "changed_during_inspection";
                        }
                    }
#endif
                }
                // last_write_time follows a symbolic link on common platforms.
                // Leave it unset for reparse entries rather than inspecting a
                // target outside the workspace.
                if (!reparse)
                {
#ifdef _WIN32
                    SYSTEMTIME utc{};
                    if (FileTimeToSystemTime(&resolved.NativeInfo.LastWriteTime, &utc))
                    {
                        std::tm value{};
                        value.tm_year = static_cast<int>(utc.wYear) - 1900;
                        value.tm_mon = static_cast<int>(utc.wMonth) - 1;
                        value.tm_mday = utc.wDay;
                        value.tm_hour = utc.wHour;
                        value.tm_min = utc.wMinute;
                        value.tm_sec = utc.wSecond;
                        std::ostringstream timestamp;
                        timestamp << std::put_time(&value, "%Y-%m-%dT%H:%M:%SZ");
                        file["modifiedTimeUtc"] = timestamp.str();
                    }
#else
                    std::error_code timeError;
                    const auto modified = std::filesystem::last_write_time(
                        resolved.FullPath, timeError);
                    if (!timeError)
                    {
                        file["modifiedTimeUtc"] = FormatTimestamp(modified);
                    }
#endif
                }
                m_result.Fields["file"] = std::move(file);
            }

            bool RequireFound(
                const ResolvedPath& resolved,
                std::string_view requested)
            {
                switch (resolved.Result)
                {
                case Resolution::Found:
                    return true;
                case Resolution::Missing:
                    Fail(7, "PATH_NOT_FOUND", "The requested path does not exist.",
                        std::string(requested));
                    return false;
                case Resolution::Unsafe:
                    Fail(4, "PATH_TRAVERSAL", "The requested path is not workspace-relative.",
                        std::string(requested));
                    return false;
                case Resolution::Prohibited:
                    Fail(4, "SYMLINK_OR_REPARSE_POINT",
                        "The requested path traverses a symbolic link or reparse point.",
                        std::string(requested));
                    return false;
                case Resolution::InvalidParent:
                    Fail(7, "PATH_NOT_DIRECTORY",
                        "A parent component of the requested path is not a directory.",
                        std::string(requested));
                    return false;
                case Resolution::Unreadable:
                    Fail(7, (std::filesystem::is_regular_file(resolved.Status) ||
                            m_request.Operation == "read" ||
                            m_request.Operation == "search" ||
                            (m_request.Operation == "stat" && m_request.Hash))
                            ? "FILESYSTEM_READ_FAILURE" : "FILESYSTEM_ACCESS_FAILURE",
                        "The requested path could not be inspected: " + resolved.Error.message(),
                        std::string(requested));
                    return false;
                }
                return false;
            }

            void Read()
            {
                ProfileScope profile(ProfileStage::RangePipeline);
                profile.TrackBytes(m_bytesRead);
                const auto resolved = ResolveRequested(m_request.RelativePath,
                    false);
                if (RejectProtectedResolvedPath(resolved,
                        PathToUtf8(m_request.RelativePath)))
                {
                    return;
                }
                if (!RequireFound(resolved, m_request.RelativePath))
                {
                    return;
                }
                bool symlink = false;
                bool reparse = false;
                std::error_code error;
#ifdef _WIN32
                const std::string type = NativeTypeName(
                    resolved.NativeInfo, symlink, reparse);
#else
                const auto type = TypeName(
                    resolved.FullPath, resolved.Status, symlink, reparse, error);
#endif
                if (error || type != "file")
                {
                    Fail(7, "NOT_A_REGULAR_FILE",
                        error ? "Could not inspect file type: " + error.message()
                              : "The requested path is not a regular file.",
                        m_request.RelativePath);
                    return;
                }

#ifdef _WIN32
                const std::uintmax_t fileSize = resolved.NativeInfo.Size;
#else
                const auto fileSize = std::filesystem::file_size(
                    resolved.FullPath, error);
                if (error)
                {
                    Fail(7, "FILESYSTEM_ACCESS_FAILURE",
                        "Could not read file size: " + error.message(),
                        m_request.RelativePath);
                    return;
                }
#endif

#ifndef _WIN32
                const PathSnapshot originalSnapshot =
                    CapturePathSnapshot(resolved.FullPath);
                if (!originalSnapshot.Valid || originalSnapshot.Size != fileSize ||
                    !IsExpectedCanonicalPath(m_root, resolved.FullPath,
                        PathFromUtf8(m_request.RelativePath)))
                {
                    Fail(7, "FILESYSTEM_ACCESS_FAILURE",
                        "Could not capture a consistent file identity before reading.",
                        m_request.RelativePath);
                    return;
                }
#endif

                auto input = OpenInspectionInput(resolved);
                if (!input)
                {
                    Fail(7, "FILESYSTEM_READ_FAILURE", "Could not open file.",
                        m_request.RelativePath);
                    return;
                }
                ++m_filesRead;

                std::array<char, 4> prefix{};
                input.read(prefix.data(), 4);
                const std::size_t prefixLength =
                    static_cast<std::size_t>(input.gcount());
                m_bytesRead += prefixLength;
                std::size_t bomBytes = 0;
                bool utf16Bom = false;
                static_cast<void>(StripBom(
                    std::string_view(prefix.data(), prefixLength), bomBytes, utf16Bom));
                if (utf16Bom)
                {
                    Fail(7, "UNSUPPORTED_ENCODING",
                        "UTF-16 and UTF-32 input are not supported by targeted source reading.",
                        m_request.RelativePath);
                    return;
                }
                input.clear();
                input.seekg(static_cast<std::streamoff>(bomBytes), std::ios::beg);
                if (!input)
                {
                    Fail(7, "FILESYSTEM_READ_FAILURE", "Could not seek to source content.",
                        m_request.RelativePath);
                    return;
                }
                std::size_t sourceOffset = bomBytes;
                std::size_t lineNumber = 1;
                std::size_t lineStart = bomBytes;
                bool pendingCarriageReturn = false;
                std::size_t crlf = 0;
                std::size_t lf = 0;
                std::size_t cr = 0;
                std::string returned;
                std::size_t rangeStart = 0;
                std::size_t rangeEnd = 0;
                std::size_t actualStart = 0;
                std::size_t actualEnd = 0;
                bool foundStart = false;
                bool foundEnd = false;
                bool returnTruncated = false;
                bool observationVerified = true;
                std::size_t bytesScanned = 0;
                std::string scannedBytes;
                const std::size_t scanLimit = std::min(
                    m_request.MaxFileBytes, m_request.MaxTotalBytes) -
                    std::min(prefixLength, std::min(
                        m_request.MaxFileBytes, m_request.MaxTotalBytes));
                const auto appendCurrent = [&](char value)
                {
                    if (lineNumber >= m_request.StartLine &&
                        lineNumber <= m_request.EndLine)
                    {
                        if (!foundStart)
                        {
                            foundStart = true;
                            actualStart = lineNumber;
                            rangeStart = lineStart;
                        }
                        if (returned.size() < m_contentLimit)
                        {
                            returned.push_back(value);
                            rangeEnd = sourceOffset;
                        }
                        else
                        {
                            returnTruncated = true;
                        }
                    }
                };
                const auto completeLine = [&](std::size_t nextLineStart)
                {
                    if (lineNumber >= m_request.StartLine &&
                        lineNumber <= m_request.EndLine && foundStart)
                    {
                        actualEnd = lineNumber;
                    }
                    ++lineNumber;
                    lineStart = nextLineStart;
                    if (lineNumber > m_request.EndLine)
                    {
                        foundEnd = true;
                    }
                };

                std::array<char, ReadChunkSize> buffer{};
                bool stop = false;
                while (!stop && bytesScanned < scanLimit && input)
                {
                    const std::size_t amount = std::min(
                        buffer.size(), scanLimit - bytesScanned);
                    input.read(buffer.data(), static_cast<std::streamsize>(amount));
                    const std::size_t got =
                        static_cast<std::size_t>(input.gcount());
                    if (got == 0)
                    {
                        break;
                    }
                    m_bytesRead += got;
                    for (std::size_t index = 0; index < got; ++index)
                    {
                        const char value = buffer[index];
                        ++bytesScanned;
                        ++sourceOffset;
                        scannedBytes.push_back(value);
                        if (pendingCarriageReturn)
                        {
                            pendingCarriageReturn = false;
                            if (value == '\n')
                            {
                                appendCurrent(value);
                                ++crlf;
                                completeLine(sourceOffset);
                                if (foundEnd || returnTruncated)
                                {
                                    stop = true;
                                    break;
                                }
                                continue;
                            }
                            ++cr;
                            completeLine(sourceOffset - 1);
                            if (foundEnd || returnTruncated)
                            {
                                stop = true;
                                --sourceOffset;
                                --bytesScanned;
                                scannedBytes.pop_back();
                                break;
                            }
                        }

                        if (value == '\r')
                        {
                            appendCurrent(value);
                            pendingCarriageReturn = true;
                        }
                        else if (value == '\n')
                        {
                            appendCurrent(value);
                            ++lf;
                            completeLine(sourceOffset);
                            if (foundEnd || returnTruncated)
                            {
                                stop = true;
                                break;
                            }
                        }
                        else
                        {
                            appendCurrent(value);
                        }
                    }
                    if (got < amount)
                    {
                        break;
                    }
                }

                if (input.bad())
                {
                    AddDiagnostic("FILESYSTEM_READ_FAILURE", "warning",
                        "A filesystem read error interrupted the requested line range.",
                        m_request.RelativePath);
                    Truncate("unreadable_file");
                }

                std::string observationBytes(prefix.data(), bomBytes);
                observationBytes += scannedBytes;
#ifndef _WIN32
                if (observationBytes.size() <= m_request.MaxTotalBytes -
                    std::min(m_bytesRead, m_request.MaxTotalBytes))
                {
                    if (!VerifyReadPrefix(resolved.FullPath, observationBytes,
                            m_bytesRead, m_request.MaxTotalBytes))
                    {
                        AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                            "The bytes used to locate the requested range changed or became unavailable.",
                            m_request.RelativePath);
                        Truncate("file_changed_during_inspection");
                        observationVerified = false;
                    }
                }
                else
                {
                    Truncate("consistency_unverified");
                    observationVerified = false;
                }
#endif
#ifdef _WIN32
                if (!NativeSnapshotUnchanged(resolved.Handle, resolved.NativeInfo))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The opened file identity, size, or write state changed during range inspection.",
                        m_request.RelativePath);
                    Truncate("file_changed_during_inspection");
                    observationVerified = false;
                }
#else
                const auto rangeSnapshot = CapturePathSnapshot(resolved.FullPath);
                if (!SamePathSnapshot(originalSnapshot, rangeSnapshot) ||
                    !IsExpectedCanonicalPath(m_root, resolved.FullPath,
                        PathFromUtf8(m_request.RelativePath)))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The file identity, size, or change state changed during range inspection.",
                        m_request.RelativePath);
                    Truncate("file_changed_during_inspection");
                    observationVerified = false;
                }
#endif

                const bool reachedEof = input.eof() || sourceOffset >= fileSize;
                if (!stop && pendingCarriageReturn && reachedEof)
                {
                    ++cr;
                    completeLine(sourceOffset);
                }
                if (!stop && reachedEof)
                {
                    if (lineNumber >= m_request.StartLine &&
                        lineNumber <= m_request.EndLine)
                    {
                        if (!foundStart)
                        {
                            foundStart = true;
                            actualStart = lineNumber;
                            rangeStart = lineStart;
                        }
                        actualEnd = lineNumber;
                        rangeEnd = sourceOffset;
                    }
                    if (lineNumber >= m_request.StartLine)
                    {
                        foundEnd = true;
                    }
                }
                if (!foundStart)
                {
                    if (!reachedEof)
                    {
                        const std::string reason =
                            m_bytesRead >= m_request.MaxTotalBytes
                                ? "max_total_bytes" : "max_file_bytes";
                        Truncate(reason);
                        AddDiagnostic("READ_RANGE_NOT_REACHED", "warning",
                            "The byte budget ended before the requested start line was reached.",
                            m_request.RelativePath);
                        m_bytesScanned += bytesScanned + prefixLength;
                        m_result.Fields["file"] = {
                            {"path", m_request.RelativePath},
                            {"sizeBytes", fileSize},
                            {"encoding", "utf-8"},
                            {"hasBOM", bomBytes != 0},
                            {"lineEndings", LineEndingName(crlf, lf, cr)},
                            {"lineEndingScope", "scanned_prefix"},
                            {"blake3", nullptr},
                            {"hashStatus", m_request.Hash
                                ? "not_attempted_range_unreached" : "not_requested"}};
                        m_result.Fields["range"] = {
                            {"requestedStartLine", m_request.StartLine},
                            {"requestedEndLine", m_request.EndLine},
                            {"actualStartLine", nullptr},
                            {"actualEndLine", nullptr},
                            {"startByte", nullptr},
                            {"endByteExclusive", nullptr},
                            {"content", ""},
                            {"hasMoreBefore", m_request.StartLine > 1},
                            {"hasMoreAfter", true},
                            {"rangeClamped", false},
                            {"truncated", true}};
                    }
                    else
                    {
                        Fail(7, "LINE_RANGE_OUT_OF_RANGE",
                            "The requested start line is beyond the end of the file.",
                            m_request.RelativePath);
                    }
                    return;
                }

                if (!reachedEof && !foundEnd &&
                    lineNumber >= m_request.StartLine &&
                    lineNumber <= m_request.EndLine && foundStart)
                {
                    actualEnd = std::max(actualEnd, lineNumber);
                }

                // The bytes retained for the requested range are the exact original
                // bytes; if a configured bound split a UTF-8 sequence, drop only the
                // incomplete final code point and expose the truncation explicitly.
                bool malformedUtf8 = false;
                const std::size_t validPrefix = Utf8ValidPrefixLength(
                    returned, malformedUtf8);
                if (validPrefix != returned.size())
                {
                    if (malformedUtf8 || !returnTruncated)
                    {
                        Fail(7, "UNSUPPORTED_ENCODING",
                            "The requested source range contains invalid UTF-8 bytes.",
                            m_request.RelativePath);
                        return;
                    }
                    returned.resize(validPrefix);
                    rangeEnd = rangeStart + returned.size();
                    returnTruncated = true;
                }
                if (!IsUtf8Text(returned))
                {
                    Fail(7, "BINARY_FILE_NOT_SUPPORTED",
                        "The requested source range contains binary control bytes.",
                        m_request.RelativePath);
                    return;
                }

                if (returnTruncated || !foundEnd ||
                    (!reachedEof && bytesScanned >= scanLimit))
                {
                    Truncate(returnTruncated ? "max_return_bytes" :
                        (m_bytesRead >= m_request.MaxTotalBytes
                            ? "max_total_bytes" : "max_file_bytes"));
                }
                m_bytesScanned += bytesScanned + prefixLength;
                const bool hasMoreAfter = rangeEnd < fileSize || returnTruncated;
                const bool hasMoreBefore = actualStart > 1;
                Json file = {
                    {"path", m_request.RelativePath},
                    {"sizeBytes", fileSize},
                    {"encoding", "utf-8"},
                    {"hasBOM", bomBytes != 0},
                    {"lineEndings", LineEndingName(crlf, lf, cr)},
                    {"lineEndingScope", reachedEof ? "entire_file" : "scanned_prefix"},
                    {"blake3", nullptr},
                    {"hashStatus", m_request.Hash ? "not_available" : "not_requested"}};
                if (m_request.Hash)
                {
                    if (fileSize > m_request.MaxHashBytes ||
                        fileSize > m_request.MaxTotalBytes -
                            std::min(m_bytesRead, m_request.MaxTotalBytes))
                    {
                        file["hashStatus"] = "limit_exceeded";
                        Truncate(fileSize > m_request.MaxHashBytes
                            ? "max_hash_bytes" : "max_total_bytes");
                    }
                    else
                    {
                        auto whole = ReadBounded(OpenInspectionInput(resolved),
                            m_request.MaxHashBytes, m_bytesRead,
                            m_request.MaxTotalBytes, fileSize,
                            StableReadHandleHeld);
                        if (whole.Opened && whole.Error.empty() && whole.Complete)
                        {
                            bool consistent = whole.Bytes.size() >=
                                observationBytes.size() &&
                                std::string_view(whole.Bytes).substr(
                                    0, observationBytes.size()) == observationBytes;
#ifndef _WIN32
                            if (consistent)
                            {
                                const std::size_t remainingVerificationBytes =
                                    m_request.MaxTotalBytes > m_bytesRead
                                        ? m_request.MaxTotalBytes - m_bytesRead : 0;
                                if (whole.Bytes.size() > remainingVerificationBytes)
                                {
                                    file["hashStatus"] = "consistency_unverified";
                                    Truncate("max_total_bytes");
                                    consistent = false;
                                }
                                else if (!VerifyReadPrefix(resolved.FullPath,
                                        whole.Bytes, m_bytesRead,
                                        m_request.MaxTotalBytes))
                                {
                                    consistent = false;
                                }
                            }
                            const auto hashSnapshot = CapturePathSnapshot(
                                resolved.FullPath);
                            if (!SamePathSnapshot(originalSnapshot, hashSnapshot) ||
                                !IsExpectedCanonicalPath(m_root, resolved.FullPath,
                                    PathFromUtf8(m_request.RelativePath)))
                            {
                                consistent = false;
                            }
#endif
                            if (consistent)
                            {
                                ++m_filesRead;
                                file["blake3"] = ByteFingerprint(whole.Bytes);
                                file["hashStatus"] = "available";
                                m_bytesScanned += whole.Bytes.size();
                            }
                            else if (file["hashStatus"] != "consistency_unverified")
                            {
                                file["hashStatus"] = "changed_during_inspection";
                                AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION",
                                    "warning",
                                    "The range and raw-byte hash could not be verified as the same file observation.",
                                    m_request.RelativePath);
                                Truncate("file_changed_during_inspection");
                            }
                        }
                        else
                        {
                            if (!whole.Error.empty())
                            {
                                file["hashStatus"] = "changed_during_inspection";
                                AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION",
                                    "warning",
                                    whole.Error,
                                    m_request.RelativePath);
                                Truncate("file_changed_during_inspection");
                            }
                            else
                            {
                                const bool bytesReadButNotVerifiable =
                                    whole.Bytes.size() == fileSize &&
                                    m_bytesRead >= m_request.MaxTotalBytes;
                                file["hashStatus"] = bytesReadButNotVerifiable
                                    ? "consistency_unverified" : "limit_exceeded";
                                Truncate(bytesReadButNotVerifiable
                                    ? "consistency_unverified" : "max_total_bytes");
                            }
                        }
                    }
                }

#ifdef _WIN32
                if (!NativeSnapshotUnchanged(resolved.Handle, resolved.NativeInfo))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The opened file identity, size, or write state changed during inspection.",
                        m_request.RelativePath);
                    Truncate("file_changed_during_inspection");
                    if (m_request.Hash)
                    {
                        file["blake3"] = nullptr;
                        file["hashStatus"] = "changed_during_inspection";
                    }
                }
#else
                std::error_code finalSizeError;
                const auto finalSize = std::filesystem::file_size(
                    resolved.FullPath, finalSizeError);
                const auto finalSnapshot = CapturePathSnapshot(resolved.FullPath);
                if (finalSizeError || finalSize != fileSize ||
                    !SamePathSnapshot(originalSnapshot, finalSnapshot) ||
                    !IsExpectedCanonicalPath(m_root, resolved.FullPath,
                        PathFromUtf8(m_request.RelativePath)))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        finalSizeError
                            ? "The file could not be rechecked after inspection."
                            : "The file size changed during inspection.",
                        m_request.RelativePath);
                    Truncate("file_changed_during_inspection");
                    if (m_request.Hash)
                    {
                        file["blake3"] = nullptr;
                        file["hashStatus"] = "changed_during_inspection";
                    }
                }
#endif

                m_result.Fields["file"] = std::move(file);
                m_result.Fields["range"] = {
                    {"requestedStartLine", m_request.StartLine},
                    {"requestedEndLine", m_request.EndLine},
                    {"actualStartLine", actualStart},
                    {"actualEndLine", actualEnd},
                    {"startByte", rangeStart},
                    {"endByteExclusive", rangeEnd},
                    {"content", returned},
                    {"hasMoreBefore", hasMoreBefore},
                    {"hasMoreAfter", hasMoreAfter},
                    {"rangeClamped", reachedEof && actualEnd < m_request.EndLine},
                    {"truncated", returnTruncated || !foundEnd ||
                        !observationVerified}};
                if (m_request.EndLine > actualEnd && reachedEof)
                {
                    m_result.Fields["range"]["rangeClamped"] = true;
                }
                if (returned.find("\"\"\"") != std::string::npos)
                {
                    m_result.Fields["range"]["editingDelimiterLimitation"] =
                        "The selected source contains a triple-quote delimiter that the current exact-edit grammar cannot represent.";
                }
            }

            void Search()
            {
                ProfileScope profile(ProfileStage::Traversal);
                const auto resolved = ResolveRequested(m_request.RelativePath,
                    false);
                if (RejectProtectedResolvedPath(resolved,
                        PathToUtf8(m_request.RelativePath)))
                {
                    return;
                }
                if (!RequireFound(resolved, m_request.RelativePath))
                {
                    return;
                }
                bool symlink = false;
                bool reparse = false;
                std::error_code error;
#ifdef _WIN32
                const std::string type = NativeTypeName(
                    resolved.NativeInfo, symlink, reparse);
#else
                const auto type = TypeName(
                    resolved.FullPath, resolved.Status, symlink, reparse, error);
#endif
                if (error || (type != "file" && type != "directory"))
                {
                    Fail(7, "SEARCH_PATH_INVALID",
                        error ? "Could not inspect the search path: " + error.message()
                              : "Search path must be a regular file or directory.",
                        m_request.RelativePath);
                    return;
                }

                Json matches = Json::array();
                if (type == "file")
                {
                    auto file = EntryForResolved(resolved,
                        PathToUtf8(resolved.FullPath.lexically_relative(m_root)));
                    SearchFile(file, matches);
                }
                else
                {
                    auto directory = EntryForResolved(resolved,
                        PathToUtf8(resolved.FullPath.lexically_relative(m_root)));
                    WalkSearch(directory, 0, matches);
                }
                if (m_request.Operation == "symbols")
                {
                    m_result.Fields["symbolFormat"] = "cpp-lexical-candidates-v1";
                    m_result.Fields["semanticResolution"] = false;
                    m_result.Fields["symbols"] = std::move(matches);
                }
                else m_result.Fields["matches"] = std::move(matches);
                m_result.Fields["query"] = m_request.Query;
                m_result.Fields["filters"] = {
                    {"include", m_request.IncludePatterns},
                    {"exclude", m_request.ExcludePatterns},
                    {"defaultExclusions", DefaultExclusions()},
                    {"ignoreCase", m_request.IgnoreCase},
                    {"caseFolding", "ASCII-only; non-ASCII UTF-8 bytes compare exactly"}};
            }

            void WalkSearch(
                const Entry& directory,
                std::size_t depth,
                Json& matches)
            {
                std::vector<Entry> children;
                if (!SortedChildren(directory, children))
                {
                    return;
                }
                for (auto& child : children)
                {
                    if (IsExcluded(child.RelativePath))
                    {
                        ++m_filteredEntries;
                        continue;
                    }
#ifdef _WIN32
                    auto opened = OpenNativePath(child.FullPath, m_rootFinalPath,
                        PathToUtf8(child.RelativePath), true, child.Identity);
                    if (!opened.Handle)
                    {
                        const bool changed = opened.Error == ERROR_FILE_INVALID;
                        AddDiagnostic(changed
                                ? "FILESYSTEM_CHANGED_DURING_INSPECTION"
                                : "FILESYSTEM_ACCESS_FAILURE",
                            "warning",
                            changed
                                ? "The search entry changed after directory enumeration."
                                : "Could not safely open search entry: " +
                                    NativeErrorMessage(opened.Error),
                            PathToUtf8(child.RelativePath));
                        Truncate(changed ? "file_changed_during_inspection"
                                         : "unreadable_entry");
                        continue;
                    }
                    child.Handle = std::move(opened.Handle);
                    child.Info = opened.Info;
                    const bool isReparse =
                        (child.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
                    const std::string type = isReparse ? "reparse_point" :
                        ((child.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                            ? "directory" : "file");
#else
                    std::error_code error;
                    const auto status = std::filesystem::symlink_status(
                        child.FullPath, error);
                    if (error)
                    {
                        AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                            "Could not inspect search entry: " + error.message(),
                            PathToUtf8(child.RelativePath));
                        Truncate("unreadable_entry");
                        continue;
                    }
                    bool isLink = false;
                    bool isReparse = false;
                    const auto type = TypeName(
                        child.FullPath, status, isLink, isReparse, error);
                    if (error)
                    {
                        Truncate("unreadable_entry");
                        continue;
                    }
#endif
                    if (type == "directory")
                    {
                        if (depth + 1 >= m_request.MaxDepth)
                        {
                            if (DirectoryHasChild(child))
                            {
                                Truncate("max_depth");
                            }
                        }
                        else
                        {
                            WalkSearch(child, depth + 1, matches);
                        }
                    }
                    else if (type == "file" && IsIncluded(child.RelativePath))
                    {
                        if (m_filesVisited >= m_request.MaxFiles)
                        {
                            Truncate("max_files");
                            m_stopped = true;
                            return;
                        }
                        SearchFile(child, matches);
                        if (m_stopped)
                        {
                            return;
                        }
                    }
                    if (m_stopped)
                    {
                        return;
                    }
                }
            }

            static bool IsCppSource(const std::filesystem::path& path)
            {
                const auto ext = LowerAscii(PathToUtf8(path.extension()));
                return ext == ".cpp" || ext == ".hpp" || ext == ".cc" ||
                    ext == ".cxx" || ext == ".h" || ext == ".hxx" ||
                    ext == ".hh" || ext == ".ipp" || ext == ".inl" || ext == ".ixx";
            }

            void SearchFile(Entry& entry, Json& matches)
            {
                ProfileScope profile(ProfileStage::SourcePipeline);
                if (IsExcluded(entry.RelativePath) || !IsIncluded(entry.RelativePath))
                {
                    ++m_filteredEntries;
                    return;
                }
                if ((m_request.Operation == "symbols" || m_request.Operation == "overview" ||
                    m_request.Operation == "index" || m_request.Operation == "delta") &&
                    !IsCppSource(entry.RelativePath))
                {
                    ++m_filteredEntries;
                    return;
                }
                if (m_request.Operation != "overview" && m_request.Operation != "index" &&
                    m_request.Operation != "delta") ++m_filesVisited;
                std::error_code error;
#ifdef _WIN32
                if (!entry.Handle)
                {
                    auto opened = OpenNativePath(entry.FullPath, m_rootFinalPath,
                        PathToUtf8(entry.RelativePath), false,
                        entry.HasIdentity
                            ? std::optional<NativeFileIdentity>(entry.Identity)
                            : std::nullopt);
                    if (!opened.Handle)
                    {
                        const bool changed = opened.Error == ERROR_FILE_INVALID;
                        AddDiagnostic(changed
                                ? "FILESYSTEM_CHANGED_DURING_INSPECTION"
                                : "FILESYSTEM_READ_FAILURE",
                            "warning",
                            changed
                                ? "The search file changed before it could be read."
                                : "Could not safely open the search file: " +
                                    NativeErrorMessage(opened.Error),
                            PathToUtf8(entry.RelativePath));
                        Truncate(changed ? "file_changed_during_inspection"
                                         : "unreadable_file");
                        return;
                    }
                    entry.Handle = std::move(opened.Handle);
                    entry.Info = opened.Info;
                }
                if ((entry.Info.Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
                    (entry.Info.Attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The search file is no longer a regular file.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("file_changed_during_inspection");
                    return;
                }
                const std::uintmax_t fileSize = entry.Info.Size;
#else
                const auto fileSize = std::filesystem::file_size(entry.FullPath, error);
                if (error)
                {
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not read search file size: " + error.message(),
                        PathToUtf8(entry.RelativePath));
                    Truncate("unreadable_file");
                    return;
                }
                const PathSnapshot originalSnapshot =
                    CapturePathSnapshot(entry.FullPath);
                if (!originalSnapshot.Valid || originalSnapshot.Size != fileSize ||
                    !IsExpectedCanonicalPath(
                        m_root, entry.FullPath, entry.RelativePath))
                {
                    AddDiagnostic("FILESYSTEM_ACCESS_FAILURE", "warning",
                        "Could not capture a consistent search-file identity.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("unreadable_file");
                    return;
                }
#endif
                const auto remaining = m_request.MaxTotalBytes > m_bytesRead
                    ? m_request.MaxTotalBytes - m_bytesRead : 0;
                const auto readLimit = std::min(m_request.MaxFileBytes, remaining);
                auto read = ReadBounded(OpenInspectionInput(entry), readLimit,
                    m_bytesRead, m_request.MaxTotalBytes, fileSize,
                    StableReadHandleHeld);
                if (!read.Opened || !read.Error.empty())
                {
                    AddDiagnostic("FILESYSTEM_READ_FAILURE", "warning",
                        read.Error.empty() ? "Could not open search file." : read.Error,
                        PathToUtf8(entry.RelativePath));
                    Truncate("unreadable_file");
                    return;
                }
                ++m_filesRead;
                m_bytesScanned += read.Bytes.size();
                bool observationVerified = true;
#ifdef _WIN32
                if (!NativeSnapshotUnchanged(entry.Handle, entry.Info))
                {
                    AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                        "The opened search file identity, size, or write state changed during inspection.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("file_changed_during_inspection");
                    observationVerified = false;
                }
#else
                observationVerified = false;
                bool verificationUnavailable = false;
                if (read.Complete)
                {
                    const std::size_t remainingVerificationBytes =
                        m_request.MaxTotalBytes > m_bytesRead
                            ? m_request.MaxTotalBytes - m_bytesRead : 0;
                    if (read.Bytes.size() > remainingVerificationBytes)
                    {
                        Truncate("consistency_unverified");
                        verificationUnavailable = true;
                    }
                    else if (VerifyReadPrefix(entry.FullPath, read.Bytes,
                            m_bytesRead, m_request.MaxTotalBytes))
                    {
                        const auto finalSnapshot =
                            CapturePathSnapshot(entry.FullPath);
                        observationVerified =
                            SamePathSnapshot(originalSnapshot, finalSnapshot) &&
                            IsExpectedCanonicalPath(
                                m_root, entry.FullPath, entry.RelativePath);
                    }
                    if (!observationVerified && !verificationUnavailable)
                    {
                        AddDiagnostic("FILESYSTEM_CHANGED_DURING_INSPECTION", "warning",
                            "The search file bytes or identity changed, or could not be rechecked.",
                            PathToUtf8(entry.RelativePath));
                        Truncate("file_changed_during_inspection");
                    }
                }
#endif
                if (!read.Complete || fileSize > read.Bytes.size())
                {
                    Truncate(m_bytesRead >= m_request.MaxTotalBytes
                        ? "max_total_bytes" : "max_file_bytes");
                }
                std::size_t bomBytes = 0;
                bool utf16Bom = false;
                static_cast<void>(StripBom(read.Bytes, bomBytes, utf16Bom));
                if (utf16Bom)
                {
                    AddDiagnostic("UNSUPPORTED_ENCODING", "warning",
                        "UTF-16 or UTF-32 source was skipped during literal search.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("unsupported_encoding");
                    return;
                }
                const std::string_view source(read.Bytes.data() + bomBytes,
                    read.Bytes.size() - bomBytes);
                if (!IsUtf8Text(source))
                {
                    AddDiagnostic("BINARY_FILE_SKIPPED", "warning",
                        "Binary or non-UTF-8 content was skipped during source search.",
                        PathToUtf8(entry.RelativePath));
                    Truncate("unsupported_encoding");
                    ++m_filteredEntries;
                    return;
                }

                if (m_request.Operation == "delta")
                {
                    if (read.Complete && observationVerified && fileSize == read.Bytes.size())
                        m_deltaCurrent.emplace(PathToUtf8(entry.RelativePath),
                            ByteFingerprint(read.Bytes));
                    return;
                }
                if (m_request.Operation == "index")
                {
                    if (read.Complete && observationVerified && fileSize == read.Bytes.size())
                        IndexSource(entry, read.Bytes, source, bomBytes);
                    return;
                }
                if (m_request.Operation == "symbols" || m_request.Operation == "overview")
                {
                    // Never offer candidates from an incomplete or unstable
                    // source observation, even when a prefix was readable.
                    if (!read.Complete || !observationVerified || fileSize != read.Bytes.size())
                        return;
                    const auto remainingResults = m_request.MaxResults -
                        std::min(m_matchesObserved, m_request.MaxResults);
                    const auto discovered = [&] {
                        ProfileScope profile(ProfileStage::Lexical, source.size());
                        return DiscoverCppSymbols(source, remainingResults, m_request.Query);
                    }();
                    for (const auto& symbol : discovered.Candidates)
                    {
                        matches.push_back({{"path", PathToUtf8(entry.RelativePath)},
                            {"name", symbol.Name}, {"kind", symbol.Kind},
                            {"lineNumber", symbol.Line}, {"columnByte", symbol.ColumnByte},
                            {"byteOffset", bomBytes + symbol.ByteOffset}});
                        ++m_matchesObserved;
                    }
                    if (discovered.Limited)
                    {
                        Truncate("symbol_scan_limit");
                        if (m_matchesObserved >= m_request.MaxResults)
                        {
                            if (m_request.Operation == "overview") m_overviewScanStopped = true;
                            else m_stopped = true;
                        }
                    }
                    return;
                }
                std::size_t crlf = 0;
                std::size_t lf = 0;
                std::size_t cr = 0;
                bool lineLimitExceeded = false;
                const auto lines = SplitLines(
                    read.Bytes, bomBytes, crlf, lf, cr, read.Complete,
                    SearchLineRecordHardLimit, lineLimitExceeded);
                if (lineLimitExceeded)
                {
                    Truncate("max_lines");
                }
                const std::string comparableQuery = m_request.IgnoreCase
                    ? LowerAscii(m_request.Query) : m_request.Query;
                const std::string lineEnding = LineEndingName(crlf, lf, cr);
                for (std::size_t lineIndex = 0; lineIndex < lines.size(); ++lineIndex)
                {
                    const auto& line = lines[lineIndex];
                    const bool lineTruncated = !read.Complete &&
                        lineIndex + 1 == lines.size() &&
                        line.TextEnd == line.End && line.End == read.Bytes.size();
                    const std::string_view lineText(read.Bytes.data() + line.Start,
                        line.TextEnd - line.Start);
                    const std::string comparableLine = m_request.IgnoreCase
                        ? LowerAscii(std::string(lineText)) : std::string(lineText);
                    std::size_t searchAt = 0;
                    while (searchAt <= comparableLine.size())
                    {
                        const std::size_t matchAt = comparableLine.find(
                            comparableQuery, searchAt);
                        if (matchAt == std::string::npos)
                        {
                            break;
                        }
                        if (m_matchesObserved >= m_request.MaxResults)
                        {
                            Truncate("max_results");
                            m_stopped = true;
                            return;
                        }
                        ++m_matchesObserved;
                        const std::size_t remainingReturnBytes =
                            m_request.MaxReturnBytes > m_bytesReturned
                                ? m_request.MaxReturnBytes - m_bytesReturned : 0;
                        if (m_request.Query.size() > remainingReturnBytes)
                        {
                            Truncate("max_return_bytes");
                            m_stopped = true;
                            return;
                        }
                        const std::size_t contextFirst = lineIndex > m_request.ContextLines
                            ? lineIndex - m_request.ContextLines : 0;
                        const std::size_t contextLast = std::min(
                            lines.size() - 1, lineIndex + m_request.ContextLines);
                        const std::size_t contextStart = lines[contextFirst].Start;
                        const std::size_t contextEnd = lines[contextLast].End;
                        const std::string_view fullContext(
                            read.Bytes.data() + contextStart,
                            contextEnd - contextStart);
                        const std::size_t contextBudget = std::min(
                            m_contentLimit,
                            remainingReturnBytes - m_request.Query.size());
                        const bool omittedFollowingContext =
                            (lineLimitExceeded || !read.Complete) &&
                            m_request.ContextLines != 0 &&
                            contextLast + 1 == lines.size() &&
                            lineIndex + m_request.ContextLines >= lines.size();
                        const bool returnLimitTruncated =
                            fullContext.size() > contextBudget;
                        bool contextTruncated = returnLimitTruncated ||
                            omittedFollowingContext;
                        std::size_t contextLength = contextTruncated
                            ? std::min(fullContext.size(), contextBudget)
                            : fullContext.size();
                        if (returnLimitTruncated)
                        {
                            bool malformed = false;
                            contextLength = Utf8ValidPrefixLength(
                                fullContext.substr(0, contextLength), malformed);
                            Truncate("max_return_bytes");
                        }
                        std::string context(fullContext.substr(0, contextLength));
                        matches.push_back({
                            {"path", PathToUtf8(entry.RelativePath)},
                            {"lineNumber", lineIndex + 1},
                            {"columnByte", matchAt + 1},
                            {"byteOffset", line.Start + matchAt},
                            {"matchedText", std::string(lineText.substr(
                                matchAt, m_request.Query.size()))},
                            {"context", {
                                {"startLine", contextFirst + 1},
                                {"endLine", contextLast + 1},
                                {"startByte", contextStart},
                                {"endByteExclusive", contextStart + context.size()},
                                {"content", std::move(context)},
                                {"truncated", contextTruncated || lineTruncated}}},
                            {"lineTruncated", lineTruncated},
                            {"encoding", "utf-8"},
                            {"lineEndings", lineEnding},
                            {"lineEndingScope", read.Complete && !lineLimitExceeded
                                ? "entire_file" : "scanned_prefix"},
                            {"fileTruncated", !read.Complete ||
                                !observationVerified || lineLimitExceeded}});
                        m_bytesReturned += m_request.Query.size() + contextLength;
                        searchAt = matchAt + std::max<std::size_t>(1,
                            comparableQuery.size());
                    }
                }
            }

            void Fail(
                int exitCode,
                std::string code,
                std::string message,
                std::optional<std::string> path = std::nullopt)
            {
                if (m_result.ExitCode == 0)
                {
                    m_result.ExitCode = exitCode;
                    m_result.Message = message;
                }
                Truncate("inspection_failed");
                AddDiagnostic(std::move(code), "error", std::move(message),
                    std::move(path));
            }

            void AddDiagnostic(
                std::string code,
                std::string severity,
                std::string message,
                std::optional<std::string> path = std::nullopt)
            {
                if (m_result.Diagnostics.size() >= DiagnosticLimit)
                {
                    m_diagnosticsTruncated = true;
                    return;
                }
                Json diagnostic = {
                    {"code", std::move(code)},
                    {"severity", std::move(severity)},
                    {"message", std::move(message)}};
                if (path)
                {
                    diagnostic["path"] = std::move(*path);
                }
                m_result.Diagnostics.push_back(std::move(diagnostic));
            }

            void Truncate(std::string reason)
            {
                m_truncated = true;
                m_truncationReasons.insert(std::move(reason));
            }

            void RecountReturnedBytes()
            {
                m_bytesReturned = 0;
                if (m_result.Fields.contains("range") &&
                    m_result.Fields["range"].contains("content"))
                {
                    m_bytesReturned += m_result.Fields["range"]["content"]
                        .get<std::string>().size();
                }
                if (m_result.Fields.contains("matches"))
                {
                    for (const auto& match : m_result.Fields["matches"])
                    {
                        m_bytesReturned += match["matchedText"].get<std::string>().size();
                        m_bytesReturned += match["context"]["content"]
                            .get<std::string>().size();
                    }
                }
            }

            std::size_t SerializedEnvelopeBytes() const
            {
#ifndef BOOTSTRAPFORGE_CLI_VERSION
#define BOOTSTRAPFORGE_CLI_VERSION "0.0.0"
#endif
                std::string status = "success";
                switch (m_result.ExitCode)
                {
                case 2: status = "invalid_arguments"; break;
                case 3: status = "parsing_failure"; break;
                case 4: status = "plan_validation_failure"; break;
                case 5: status = "approval_required"; break;
                case 6: status = "approval_denied"; break;
                case 7: status = "filesystem_failure"; break;
                case 8: status = "partial_completion"; break;
                case 70: status = "internal_failure"; break;
                default: break;
                }
                Json document = {
                    {"schemaVersion", 1},
                    {"application", "BootstrapForge"},
                    {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                    {"operation", m_request.Operation},
                    {"status", status},
                    {"exitCode", m_result.ExitCode},
                    {"workspaceChanged", false},
                    {"approvalRequired", false},
                    {"summary", {
                        {"planned", 0}, {"completed", 0}, {"skipped", 0},
                        {"failed", 0}, {"notExecuted", 0}}},
                    {"operations", Json::array()},
                    {"diagnostics", m_result.Diagnostics}};
                for (auto field = m_result.Fields.begin();
                    field != m_result.Fields.end(); ++field)
                {
                    document[field.key()] = field.value();
                }
                if (!m_result.Message.empty())
                {
                    document["message"] = m_result.Message;
                }
                return document.dump(-1, ' ', false,
                    Json::error_handler_t::replace).size() + 1;
            }

            // For a truncated range, the line bounds describe the retained bytes,
            // not the extra source scanned to establish a line or UTF-8 boundary.
            void NormalizeTruncatedRange()
            {
                if (!m_result.Fields.contains("range"))
                {
                    return;
                }
                auto& range = m_result.Fields["range"];
                if (!range["truncated"].get<bool>() || range["startByte"].is_null() ||
                    range["actualStartLine"].is_null())
                {
                    return;
                }
                const auto& content = range["content"].get_ref<const std::string&>();
                const auto end = range["startByte"].get<std::size_t>() + content.size();
                if (end < range["endByteExclusive"].get<std::size_t>())
                {
                    range["hasMoreAfter"] = true;
                }
                range["endByteExclusive"] = end;
                if (content.empty())
                {
                    range["actualStartLine"] = nullptr;
                    range["actualEndLine"] = nullptr;
                    return;
                }
                std::size_t line = range["actualStartLine"].get<std::size_t>();
                for (std::size_t index = 0; index < content.size(); ++index)
                {
                    if (content[index] == '\r' || content[index] == '\n')
                    {
                        if (content[index] == '\r' && index + 1 < content.size() &&
                            content[index + 1] == '\n')
                        {
                            ++index;
                        }
                        if (index + 1 < content.size())
                        {
                            ++line;
                        }
                    }
                }
                range["actualEndLine"] = line;
            }

            void InitializeIndex()
            {
                ProfileScope profile(ProfileStage::BaselineLoad);
                m_indexNow = std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                std::string identity = PathToUtf8(m_root);
#ifdef _WIN32
                identity += "|" + std::to_string(m_rootInfo.Identity.VolumeSerial) +
                    "|" + std::to_string(m_rootInfo.Identity.FileIndexHigh) +
                    "|" + std::to_string(m_rootInfo.Identity.FileIndexLow);
#endif
                m_indexWorkspace = ByteFingerprint(identity);
                if (m_request.IndexBaseline.empty())
                {
                    if (m_request.Operation == "index" && ActiveSessionSymbolCache)
                        m_indexBaselineStatus = m_request.FreshIndex ? "session_bypassed" : "session_local";
                    return;
                }
                m_indexBaselineStatus = "rejected";
                const auto reject = [&] {
                    m_indexCache.clear();
                    m_persistentRows.clear();
                    m_persistentContext = nullptr;
                    m_deltaBaselineComplete = false;
                    AddDiagnostic("INDEX_BASELINE_REJECTED", "warning",
                        "Baseline unavailable, malformed, expired or outside the selected scope.");
                };
                const auto& path = m_request.IndexBaseline;
                if (!IsSafeRelativePathSyntax(path) || IsReservedRecoveryPath(path))
                {
                    reject(); return;
                }
                std::filesystem::path prefix;
                for (const auto& part : PathFromUtf8(path))
                {
                    prefix /= part;
                    if (IsExcluded(prefix)) { reject(); return; }
                }
                std::string bytes, detail;
                const bool persistent = !m_request.ExpectedPersistentIndex.empty();
                const std::size_t baselineLimit = persistent ?
                    std::min<std::size_t>(1024u * 1024u, m_request.MaxTotalBytes) : 4u * 1024u * 1024u;
                if (!Infrastructure::Generation::ReadPinnedEditSource(m_root, PathFromUtf8(path),
                    baselineLimit, bytes, detail))
                {
                    m_indexBaselineBudgetCharged = baselineLimit;
                    if (persistent) m_bytesRead += baselineLimit;
                    reject(); return;
                }
                m_indexBaselineBudgetCharged = bytes.size();
                if (persistent) m_bytesRead += bytes.size();
                try
                {
                    struct Invalid {};
                    std::vector<std::set<std::string>> keys;
                    const auto baseline = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
                        if (depth > 12) throw Invalid{};
                        if (event == Json::parse_event_t::object_start) keys.emplace_back();
                        else if (event == Json::parse_event_t::object_end) keys.pop_back();
                        else if (event == Json::parse_event_t::key &&
                            !keys.back().insert(value.get<std::string>()).second) throw Invalid{};
                        return true;
                    });
                    if (persistent)
                    {
#ifdef BF_PERSISTENT_SCANNER_ID
                        if (ByteFingerprint(bytes) != m_request.ExpectedPersistentIndex ||
                            baseline.dump() != bytes || baseline.size() != 11 ||
                            baseline.at("format") != "persistent-source-index-v1" ||
                            baseline.at("workspace") != LowerAscii(PathToUtf8(m_root)) ||
                            baseline.at("scanner") != "cpp-lexical-candidates-v1:" BF_PERSISTENT_SCANNER_ID ||
                            baseline.at("symbolResolution") != false ||
                            baseline.at("captureFreshnessVerified") != false ||
                            baseline.at("coverageVerified") != false ||
                            baseline.at("requiresFullQualification") != true ||
                            !baseline.at("files").is_array() || baseline.at("files").size() > 128 ||
                            !baseline.at("units").is_array() || baseline.at("units").size() > 128)
                            throw Invalid{};
                        const auto hex = [](const std::string& v) {
                            return v.size()==64 && v.find_first_not_of("0123456789abcdef")==std::string::npos &&
                                v.find_first_not_of('0')!=std::string::npos;
                        };
                        if (!hex(baseline.at("captureBlake3").get<std::string>())) throw Invalid{};
                        const auto& context = baseline.at("context");
                        if (!context.is_object() || context.size()!=8 ||
                            (context.at("configuration")!="Release" && context.at("configuration")!="Debug") ||
                            !context.at("target").is_string() || !context.at("compilerPathDeclaration").is_string() ||
                            !context.at("compilerVersionDeclaration").is_string()) throw Invalid{};
                        // Recheck the declared context files; this does not
                        // authenticate a compiler invocation or prove coverage.
                        for (const auto pair : {std::pair{"inventory","inventoryBlake3"},
                            std::pair{"project","projectBlake3"}})
                        {
                            const auto relative=context.at(pair.first).get<std::string>();
                            const auto expected=context.at(pair.second).get<std::string>();
                            if (!hex(expected) || !IsSafeRelativePathSyntax(relative) ||
                                IsReservedRecoveryPath(relative) || LowerAscii(relative)==LowerAscii(path))
                                throw Invalid{};
                            std::string observed, why;
                            const auto cap=std::min<std::size_t>(1024u*1024u,
                                m_request.MaxTotalBytes-std::min(m_bytesRead,m_request.MaxTotalBytes));
                            if (!cap || !Infrastructure::Generation::ReadPinnedEditSource(m_root,PathFromUtf8(relative),cap,observed,why))
                            { m_bytesRead+=cap;m_indexBaselineBudgetCharged+=cap;throw Invalid{}; }
                            m_bytesRead+=observed.size();m_indexBaselineBudgetCharged+=observed.size();
                            if (ByteFingerprint(observed)!=expected) throw Invalid{};
                        }
                        std::size_t candidates=0;
                        for (const auto& row : baseline.at("files"))
                        {
                            const auto relative=row.at("path").get<std::string>();
                            const auto& symbols=row.at("symbols");
                            if (row.size()!=5 || !IsSafeRelativePathSyntax(relative) ||
                                relative!=LowerAscii(relative) || relative!=PathToUtf8(PathFromUtf8(relative).lexically_normal()) ||
                                IsReservedRecoveryPath(relative) || !IsCppSource(PathFromUtf8(relative)) ||
                                !hex(row.at("blake3").get<std::string>()) || !row.at("bytes").is_number_unsigned() ||
                                row.at("bytes").get<std::size_t>()>1024u*1024u ||
                                !row.at("limited").is_boolean() || !symbols.is_array() || symbols.size()>256 ||
                                candidates+symbols.size()>4096 ||
                                !m_persistentRows.emplace(relative,row).second) throw Invalid{};
                            candidates+=symbols.size();
                            for(const auto& symbol:symbols)
                                if(symbol.size()!=5||!symbol.at("name").is_string()||!symbol.at("kind").is_string()||
                                    !symbol.at("line").is_number_unsigned()||!symbol.at("byteOffset").is_number_unsigned()||
                                    !symbol.at("columnByte").is_number_unsigned()) throw Invalid{};
                        }
                        m_persistentContext=context;
                        m_indexBaselineStatus="persistent_untrusted";
                        return;
#else
                        throw Invalid{};
#endif
                    }
                    const auto stamp = baseline.at("indexCapturedUnixSeconds").get<std::int64_t>();
                    if (baseline.at("operation") != "index" ||
                        baseline.at("indexFormat") != "cpp-content-index-v1" ||
                        baseline.at("indexWorkspaceKey") != m_indexWorkspace ||
                        baseline.at("indexScope") != m_request.RelativePath ||
                        baseline.at("indexExclusions") != Json(m_request.ExcludePatterns) ||
                        stamp <= 0 || stamp > m_indexNow || m_indexNow - stamp > 86400 ||
                        !baseline.at("indexFiles").is_array() || baseline.at("indexFiles").size() > 5000)
                        throw Invalid{};
                    if (m_request.Operation == "delta")
                    {
                        if (!baseline.at("indexMaxDepth").is_number_unsigned() ||
                            baseline.at("indexMaxDepth") != m_request.MaxDepth ||
                            baseline.at("exitCode") != 0 ||
                            !baseline.at("inspection").at("complete").is_boolean())
                            throw Invalid{};
                        const auto& metrics = baseline.at("inspection");
                        m_deltaBaselineComplete = metrics.at("complete") == true &&
                            metrics.at("truncated") == false &&
                            metrics.at("cppFilesObserved") == baseline.at("indexFiles").size() &&
                            metrics.at("indexFilesReturned") == baseline.at("indexFiles").size();
                    }
                    std::set<std::string> foldedPaths;
                    std::size_t candidates = 0;
                    for (const auto& record : baseline.at("indexFiles"))
                    {
                        const auto file = record.at("path").get<std::string>();
                        const auto digest = record.at("blake3").get<std::string>();
                        const auto time = record.at("scannedUnixSeconds").get<std::int64_t>();
                        const auto& symbols = record.at("symbols");
                        if (!IsSafeRelativePathSyntax(file) || file.size() > 1024 ||
                            digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos ||
                            time <= 0 || time > stamp || !symbols.is_array() || symbols.size() > 256 ||
                            !record.at("symbolComplete").is_boolean() ||
                            !record.at("sizeBytes").is_number_unsigned() ||
                            candidates + symbols.size() > 1000)
                            throw Invalid{};
                        if (m_request.Operation == "delta")
                        {
                            const auto relative = PathFromUtf8(file);
                            const auto normalized = PathToUtf8(relative.lexically_normal());
                            const auto scope = PathToUtf8(PathFromUtf8(m_request.RelativePath).lexically_normal());
                            if (normalized != file || !IsCppSource(relative) ||
                                (scope != "." && !file.starts_with(scope + "/")) ||
                                !foldedPaths.insert(LowerAscii(file)).second)
                                throw Invalid{};
                            const auto suffix = std::string_view(file).substr(
                                scope == "." ? 0 : scope.size() + 1);
                            if (1 + static_cast<std::size_t>(std::count(suffix.begin(), suffix.end(), '/')) >
                                m_request.MaxDepth)
                                throw Invalid{};
                            if (record.at("symbolComplete") != true)
                                m_deltaBaselineComplete = false;
                            std::filesystem::path parent;
                            for (const auto& part : relative)
                            {
                                parent /= part;
                                if (IsExcluded(parent)) throw Invalid{};
                            }
                        }
                        candidates += symbols.size();
                        if (!m_indexCache.emplace(file, record).second) throw Invalid{};
                    }
                    m_indexBaselineStatus = "accepted_untrusted";
                    m_deltaBaselineDigest = ByteFingerprint(bytes);
                    m_deltaBaselineStamp = stamp;
                }
                catch (...) { reject(); }
            }

            // Cache contents are discovery hints, not proof of parser
            // coverage. Check every returned candidate's raw name and exact
            // location against fresh bytes before reusing a record.
            bool CachedSymbolsMatch(const Json& symbols, std::string_view bytes,
                std::size_t bom) const
            {
                ProfileScope profile(ProfileStage::CacheValidation, bytes.size());
                try
                {
                    std::size_t cursor = bom, line = 1, lineStart = bom;
                    for (const auto& item : symbols)
                    {
                        if (!item.is_object() || item.size() != 5) return false;
                        const auto name = item.at("name").get<std::string>();
                        const auto kind = item.at("kind").get<std::string>();
                        if (name.empty() || name.size() > 16384 ||
                            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789") != std::string::npos ||
                            (name.front() >= '0' && name.front() <= '9') ||
                            (kind != "class" && kind != "struct" && kind != "union" &&
                                kind != "enum" && kind != "namespace" && kind != "alias" && kind != "function"))
                            return false;
                        for (const auto* key : {"byteOffset", "lineNumber", "columnByte"})
                            if (!item.at(key).is_number_unsigned()) return false;
                        const auto offset = item.at("byteOffset").get<std::size_t>();
                        if (offset < cursor || offset > bytes.size() ||
                            name.size() > bytes.size() - offset || bytes.substr(offset, name.size()) != name)
                            return false;
                        while (cursor < offset)
                        {
                            const char c = bytes[cursor++];
                            if (c == '\r')
                            {
                                if (cursor < offset && bytes[cursor] == '\n') ++cursor;
                                ++line; lineStart = cursor;
                            }
                            else if (c == '\n') { ++line; lineStart = cursor; }
                        }
                        if (item.at("lineNumber") != line ||
                            item.at("columnByte") != offset - lineStart + 1) return false;
                        cursor += name.size();
                    }
                    return true;
                }
                catch (...) { return false; }
            }

            void IndexSource(const Entry& entry, std::string_view bytes,
                std::string_view source, std::size_t bom)
            {
                const auto path = PathToUtf8(entry.RelativePath);
                const auto digest = ByteFingerprint(bytes);
                const auto remaining = m_request.MaxResults -
                    std::min(m_matchesObserved, m_request.MaxResults);
                const auto limit = std::min<std::size_t>(256, remaining);
                Json symbols = Json::array();
                bool complete = false, reused = false, sessionReused = false;
                auto scanned = m_indexNow;
                const bool persistent = m_indexBaselineStatus == "persistent_untrusted";
                auto* cache = (m_request.IndexBaseline.empty() || persistent) && !m_request.FreshIndex
                    ? ActiveSessionSymbolCache : nullptr;
                const auto cacheKey = cache ? m_indexWorkspace + "|" +
                    (persistent ? m_request.ExpectedPersistentIndex + "|" : std::string{}) + path : std::string{};
                bool persistentReused=false;
                const auto appendCandidates = [&](const auto& candidates) {
                    for (const auto& symbol : candidates)
                        symbols.push_back({{"name", symbol.Name}, {"kind", symbol.Kind},
                            {"lineNumber", symbol.Line}, {"columnByte", symbol.ColumnByte},
                            {"byteOffset", bom + symbol.ByteOffset}});
                };
                if (cache)
                {
                    if (const auto* record = cache->Find(cacheKey, digest, bytes.size(), limit))
                    {
                        appendCandidates(record->Symbols);
                        scanned = record->ScannedUnixSeconds;
                        complete = true;
                        reused = sessionReused = true;
                    }
                    else cache->Erase(cacheKey);
                }
                // Caller-supplied rows never enter the process-generated
                // cache. Fresh bytes, digest and raw candidate anchors are
                // checked on every reuse. Limited or invalid rows rescan.
                if (!reused && persistent)
                {
                    const auto it=m_persistentRows.find(LowerAscii(path));
                    if(it!=m_persistentRows.end())
                    {
                        const auto& row=it->second;
                        if(row.at("limited")==false && row.at("blake3")==digest &&
                            row.at("bytes")==bytes.size() && row.at("symbols").size()<=limit)
                        {
                            Json imported=Json::array();bool valid=true;
                            for(const auto& symbol:row.at("symbols"))
                            {
                                const auto offset=symbol.at("byteOffset").get<std::size_t>();
                                if(offset>source.size()){valid=false;break;}
                                imported.push_back({{"name",symbol.at("name")},{"kind",symbol.at("kind")},
                                    {"lineNumber",symbol.at("line")},{"columnByte",symbol.at("columnByte")},
                                    {"byteOffset",bom+offset}});
                            }
                            if(valid && CachedSymbolsMatch(imported,bytes,bom))
                            {symbols=std::move(imported);complete=true;reused=persistentReused=true;}
                        }
                    }
                }
                const auto old = m_indexCache.find(path);
                if (!reused && old != m_indexCache.end())
                {
                    const auto& record = old->second;
                    const auto time = record.at("scannedUnixSeconds").get<std::int64_t>();
                    if (record.at("symbolComplete") == true && record.at("blake3") == digest &&
                        record.at("sizeBytes") == bytes.size() && m_indexNow - time <= 86400 &&
                        record.at("symbols").size() <= limit &&
                        CachedSymbolsMatch(record.at("symbols"), bytes, bom))
                    {
                        symbols = record.at("symbols");
                        scanned = time;
                        complete = true; reused = true;
                    }
                }
                if (reused)
                {
                    ++m_indexReused;
                    if (sessionReused) ++m_indexSessionReused;
                    if (persistentReused) ++m_indexPersistentReused;
                }
                else
                {
                    ++m_indexScanned;
                    const auto scan = [&] {
                        ProfileScope profile(ProfileStage::Lexical, source.size());
                        return DiscoverCppSymbols(source, limit, {});
                    }();
                    complete = !scan.Limited;
                    appendCandidates(scan.Candidates);
                    if (cache && complete)
                    {
                        try { cache->Store(cacheKey, digest, bytes.size(), scanned, scan.Candidates); }
                        catch (...) {} // cache is optional, never evidence of authority
                    }
                }
                m_matchesObserved += symbols.size();
                m_indexRecords.push_back({{"path", path}, {"blake3", digest}, {"sizeBytes", bytes.size()},
                    {"scannedUnixSeconds", scanned}, {"symbolComplete", complete},
                    {"symbolOrigin", sessionReused ? "session_cache" :
                        (persistentReused ? "persistent_untrusted" : (reused ? "caller_cache" : "fresh_lexical_scan"))},
                    {"symbols", std::move(symbols)}});
                if (!complete) Truncate("symbol_scan_limit");
                if (m_matchesObserved >= m_request.MaxResults)
                {
                    // Conservatively report a limit even if the last file
                    // happened to consume the exact remaining result budget.
                    Truncate("max_results");
                    m_overviewScanStopped = true;
                }
            }

            void MakeIndex()
            {
                ProfileScope profile(ProfileStage::Assembly);
                m_result.Fields.erase("entries");
                m_result.Fields["indexFormat"] = "cpp-content-index-v1";
                m_result.Fields["indexWorkspaceKey"] = m_indexWorkspace;
                m_result.Fields["indexScope"] = m_request.RelativePath;
                m_result.Fields["indexMaxDepth"] = m_request.MaxDepth;
                m_result.Fields["indexExclusions"] = m_request.ExcludePatterns;
                m_result.Fields["indexCapturedUnixSeconds"] = m_indexNow;
                m_result.Fields["indexBaselineStatus"] = m_indexBaselineStatus;
                m_result.Fields["semanticResolution"] = false;
                m_result.Fields["discoveryOnly"] = true;
                if(m_indexBaselineStatus=="persistent_untrusted")
                {
                    m_result.Fields["persistentIndexBlake3"]=m_request.ExpectedPersistentIndex;
                    m_result.Fields["persistentIndexContext"]=m_persistentContext;
                    m_result.Fields["persistentCandidatesAuthenticated"]=false;
                    m_result.Fields["persistentCoverageVerified"]=false;
                }
                m_result.Fields["indexFiles"] = std::move(m_indexRecords);
            }

            void MakeDelta()
            {
                ProfileScope profile(ProfileStage::Assembly);
                // Compare paths only inside the same explicitly retained
                // scope. A missing observation is not a removed file.
                const auto& entries = m_result.Fields.at("entries");
                std::set<std::string> seenPaths;
                std::vector<std::string> opaquePrefixes;
                for (const auto& entry : entries)
                {
                    const auto path = entry.at("path").get<std::string>();
                    seenPaths.insert(LowerAscii(path));
                    const auto type = entry.at("type").get<std::string>();
                    if (type == "reparse_point" || type == "symlink" || type == "unreadable")
                        opaquePrefixes.push_back(LowerAscii(path) + "/");
                }
                const bool currentComplete = !m_truncated &&
                    m_deltaCurrent.size() == m_overviewCppFiles;
                Json changes = Json::array();
                std::size_t added = 0, modified = 0, removed = 0, unchanged = 0, unknown = 0;
                for (const auto& [path, digest] : m_deltaCurrent)
                {
                    const auto before = m_indexCache.find(path);
                    if (before == m_indexCache.end())
                    {
                        if (m_deltaBaselineComplete)
                        {
                            ++added;
                            changes.push_back({{"path", path}, {"state", "added"},
                                {"currentBlake3", digest}});
                        }
                        else
                        {
                            ++unknown;
                            changes.push_back({{"path", path}, {"state", "unknown"},
                                {"reason", "baseline_incomplete"}, {"currentBlake3", digest}});
                        }
                    }
                    else if (before->second.at("blake3") == digest) ++unchanged;
                    else
                    {
                        ++modified;
                        changes.push_back({{"path", path}, {"state", "modified"},
                            {"baselineBlake3", before->second.at("blake3")}, {"currentBlake3", digest}});
                    }
                }
                for (const auto& [path, before] : m_indexCache)
                {
                    if (m_deltaCurrent.contains(path)) continue;
                    const auto folded = LowerAscii(path);
                    const bool opaque = seenPaths.contains(folded) ||
                        std::any_of(opaquePrefixes.begin(), opaquePrefixes.end(),
                            [&](const auto& prefix) { return folded.starts_with(prefix); });
                    if (m_deltaBaselineComplete && currentComplete && !opaque)
                    {
                        ++removed;
                        changes.push_back({{"path", path}, {"state", "removed"},
                            {"baselineBlake3", before.at("blake3")}});
                    }
                    else
                    {
                        ++unknown;
                        changes.push_back({{"path", path}, {"state", "unknown"},
                            {"reason", opaque ? "present_or_opaque" : "incomplete_observation"},
                            {"baselineBlake3", before.at("blake3")}});
                    }
                }
                // Include newly encountered but unread regular source paths.
                // No baseline counterpart is necessary to disclose unknowns.
                for (const auto& entry : entries)
                {
                    if (entry.at("type") != "file") continue;
                    const auto path = entry.at("path").get<std::string>();
                    if (!IsCppSource(PathFromUtf8(path)) || m_deltaCurrent.contains(path) ||
                        m_indexCache.contains(path)) continue;
                    ++unknown;
                    changes.push_back({{"path", path}, {"state", "unknown"},
                        {"reason", "source_not_verified"}});
                }
                std::sort(changes.begin(), changes.end(), [](const Json& left, const Json& right) {
                    return left.at("path").get_ref<const std::string&>() <
                        right.at("path").get_ref<const std::string&>();
                });
                m_result.Fields.erase("entries");
                m_result.Fields["deltaFormat"] = "cpp-content-delta-v1";
                m_result.Fields["scope"] = m_request.RelativePath;
                m_result.Fields["baselineBlake3"] = m_deltaBaselineDigest;
                m_result.Fields["baselineCapturedUnixSeconds"] = m_deltaBaselineStamp;
                m_result.Fields["baselineTrusted"] = false;
                m_result.Fields["baselineComplete"] = m_deltaBaselineComplete;
                m_result.Fields["currentObservationComplete"] = currentComplete;
                m_result.Fields["discoveryOnly"] = true;
                m_result.Fields["counts"] = {{"added", added}, {"modified", modified},
                    {"removed", removed}, {"unchanged", unchanged}, {"unknown", unknown}};
                m_result.Fields["changes"] = std::move(changes);
                if (!m_deltaBaselineComplete || !currentComplete || unknown)
                    Truncate("delta_incomplete");
            }

            void MakeOverview()
            {
                ProfileScope profile(ProfileStage::Assembly);
                auto& entries = m_result.Fields.at("entries");
                Json directories = Json::array(), buildFiles = Json::array(), documents = Json::array();
                std::size_t files = 0, dirs = 0, other = 0, buildCount = 0, documentCount = 0;
                for (const auto& entry : entries)
                {
                    if (entry.at("depth") == 0) continue;
                    const auto path = entry.at("path").get<std::string>();
                    const auto type = entry.at("type").get<std::string>();
                    if (type == "directory")
                    {
                        ++dirs;
                        if (entry.at("depth") == 1) directories.push_back(path);
                        continue;
                    }
                    if (type != "file" || entry.value("unreadable", false))
                    {
                        ++other;
                        continue;
                    }
                    ++files;
                    const auto filename = LowerAscii(PathToUtf8(PathFromUtf8(path).filename()));
                    if (filename == "cmakelists.txt" || filename == "cmakepresets.json" ||
                        filename == "cmakeuserpresets.json" || filename == "makefile" ||
                        filename == "meson.build" || filename.ends_with(".sln") ||
                        filename.ends_with(".vcxproj") || filename == "cargo.toml" ||
                        filename == "package.json" || filename == "pyproject.toml")
                    {
                        ++buildCount;
                        buildFiles.push_back(path);
                    }
                    if (filename == "readme" || filename.starts_with("readme.") ||
                        filename == "agents.md" || filename == "contributing.md")
                    {
                        ++documentCount;
                        documents.push_back(path);
                    }
                }
                // ordered_json object growth can invalidate references to
                // existing fields. Copy the selected root before adding fields.
                const auto selectedRoot = entries.at(0).at("path").get<std::string>();
                m_result.Fields["overviewFormat"] = "workspace-observation-v1";
                m_result.Fields["path"] = selectedRoot;
                m_result.Fields["semanticResolution"] = false;
                m_result.Fields["observedCounts"] = {{"directories", dirs}, {"files", files},
                    {"otherEntries", other}, {"cppFiles", m_overviewCppFiles},
                    {"buildFiles", buildCount}, {"orientationDocuments", documentCount}};
                m_result.Fields["directories"] = std::move(directories);
                m_result.Fields["buildFiles"] = std::move(buildFiles);
                m_result.Fields["orientationDocuments"] = std::move(documents);
                m_result.Fields["symbols"] = std::move(m_overviewSymbols);
                m_result.Fields.erase("entries");
            }

            void CompactSearchMatches()
            {
                // A table entry represents exact file-level observation
                // metadata, not just a path; different observations must
                // never be merged merely because their paths agree.
                Json files = Json::array();
                std::map<std::string, std::size_t> indexes;
                for (auto& match : m_result.Fields.at("matches"))
                {
                    Json file = Json::object();
                    for (const auto* key : {"path", "encoding", "lineEndings",
                        "lineEndingScope", "fileTruncated"})
                    {
                        file[key] = std::move(match.at(key));
                        match.erase(key);
                    }
                    const auto key = file.dump(-1, ' ', false, Json::error_handler_t::replace);
                    const auto [position, inserted] = indexes.emplace(key, files.size());
                    if (inserted) files.push_back(std::move(file));
                    match["fileIndex"] = position->second;
                }
                m_result.Fields["matchFormat"] = "compact-v1";
                m_result.Fields["searchFiles"] = std::move(files);
            }

            void PruneCompactSearchFiles()
            {
                if (!m_result.Fields.contains("searchFiles")) return;
                // Matches are removed only from the end. First-use indexes
                // therefore remain stable, and unused records form a suffix.
                std::size_t keep = 0;
                for (const auto& match : m_result.Fields.at("matches"))
                    keep = std::max(keep, match.at("fileIndex").get<std::size_t>() + 1);
                auto& files = m_result.Fields.at("searchFiles");
                files.erase(files.begin() + static_cast<Json::difference_type>(keep), files.end());
            }

            void Finalize()
            {
                ProfileScope profile(ProfileStage::Assembly);
                if (m_request.Compact && m_result.Fields.contains("matches"))
                    CompactSearchMatches();
                // Compact is a lossless projection for ordinary metadata:
                // false flags and unavailable sizes are implicit. Positive
                // safety flags, path, type, depth and known sizes survive.
                // Project before output budgeting, not after truncation.
                if (m_request.Compact && m_result.Fields.contains("entries"))
                {
                    m_result.Fields["entryFormat"] = "compact-v1";
                    for (auto& entry : m_result.Fields["entries"])
                    {
                        for (const auto* flag : {"hidden", "symlink", "reparsePoint", "unreadable"})
                            if (entry.contains(flag) && entry.at(flag) == false)
                                entry.erase(flag);
                        if (entry.contains("sizeBytes") && entry.at("sizeBytes").is_null())
                            entry.erase("sizeBytes");
                    }
                }
                NormalizeTruncatedRange();
                RecountReturnedBytes();
                while (true)
                {
                    Json metrics = {
                        {"directoriesVisited", m_directoriesVisited},
                        {"entriesInspected", m_entriesInspected},
                        {"entriesReturned", m_result.Fields.contains("entries")
                            ? m_result.Fields["entries"].size() : 0},
                        {"filesVisited", m_filesVisited},
                        {"filesRead", m_filesRead},
                        {"bytesRead", m_bytesRead},
                        {"bytesScanned", m_bytesScanned == 0
                            ? m_bytesRead : m_bytesScanned},
                        {"bytesReturned", m_bytesReturned},
                        {"matchesObserved", m_matchesObserved},
                        {"matchesReturned", m_result.Fields.contains("matches")
                            ? m_result.Fields["matches"].size() : 0},
                        {"filteredEntries", m_filteredEntries},
                        {"truncated", m_truncated},
                        {"complete", !m_truncated},
                        {"truncationReasons", std::vector<std::string>(
                            m_truncationReasons.begin(), m_truncationReasons.end())}};
                    if (m_request.Operation == "symbols" || m_request.Operation == "overview")
                    {
                        metrics["symbolsObserved"] = m_matchesObserved;
                        metrics["symbolsReturned"] = m_result.Fields.contains("symbols")
                            ? m_result.Fields["symbols"].size() : 0;
                        metrics["matchesObserved"] = 0;
                    }
                    if (m_request.Operation == "index")
                    {
                        metrics["cppFilesObserved"] = m_overviewCppFiles;
                        metrics["sourceAttempts"] = m_overviewSourceAttempts;
                        metrics["freshSymbolScans"] = m_indexScanned;
                        metrics["reusedSymbolScans"] = m_indexReused;
                        if (m_indexBaselineStatus == "session_local" ||
                            m_indexBaselineStatus == "session_bypassed" ||
                            m_indexBaselineStatus == "persistent_untrusted")
                        {
                            metrics["sessionReusedSymbolScans"] = m_indexSessionReused;
                            metrics["freshContentVerificationRequired"] = true;
                            if(m_indexBaselineStatus=="persistent_untrusted")
                                metrics["persistentReusedSymbolScans"]=m_indexPersistentReused;
                        }
                        metrics["baselineReadBudgetCharged"] = m_indexBaselineBudgetCharged;
                        metrics["indexFilesReturned"] = m_result.Fields.contains("indexFiles")
                            ? m_result.Fields["indexFiles"].size() : 0;
                        std::size_t returned = 0;
                        if (m_result.Fields.contains("indexFiles"))
                            for (const auto& record : m_result.Fields["indexFiles"])
                                returned += record.at("symbols").size();
                        metrics["symbolsObserved"] = m_matchesObserved;
                        metrics["symbolsReturned"] = returned;
                        metrics["matchesObserved"] = 0;
                    }
                    if (m_request.Operation == "delta")
                    {
                        metrics["sourceAttempts"] = m_overviewSourceAttempts;
                        metrics["baselineReadBudgetCharged"] = m_indexBaselineBudgetCharged;
                        metrics["currentVerifiedFiles"] = m_deltaCurrent.size();
                        metrics["changesReturned"] = m_result.Fields.contains("changes")
                            ? m_result.Fields["changes"].size() : 0;
                        if (m_result.Fields.contains("counts"))
                        {
                            const auto& counts = m_result.Fields.at("counts");
                            metrics["changesObserved"] = counts.at("added").get<std::size_t>() +
                                counts.at("modified").get<std::size_t>() +
                                counts.at("removed").get<std::size_t>() +
                                counts.at("unknown").get<std::size_t>();
                        }
                    }
                    if (m_request.Operation == "overview")
                    {
                        metrics["sourceAttempts"] = m_overviewSourceAttempts;
                        for (const auto* key : {"directories", "buildFiles", "orientationDocuments"})
                            metrics[std::string(key) + "Returned"] = m_result.Fields.contains(key)
                                ? m_result.Fields[key].size() : 0;
                    }
                    if (m_diagnosticsTruncated)
                    {
                        metrics["diagnosticsTruncated"] = true;
                    }
                    m_result.Fields["inspection"] = std::move(metrics);
                    const std::size_t size = SerializedEnvelopeBytes();
                    if (size <= m_request.MaxOutputBytes)
                    {
                        break;
                    }
                    Truncate("max_output_bytes");
                    Json* array = nullptr;
                    if (m_result.Fields.contains("matches") &&
                        !m_result.Fields["matches"].empty())
                    {
                        array = &m_result.Fields["matches"];
                        Truncate("max_output_bytes");
                    }
                    else if (m_result.Fields.contains("symbols") &&
                        !m_result.Fields["symbols"].empty())
                    {
                        array = &m_result.Fields["symbols"];
                    }
                    else if (m_result.Fields.contains("entries") &&
                        !m_result.Fields["entries"].empty())
                    {
                        array = &m_result.Fields["entries"];
                    }
                    if (array == nullptr && m_result.Fields.contains("changes") &&
                        !m_result.Fields["changes"].empty())
                        array = &m_result.Fields["changes"];
                    if (array == nullptr && m_result.Fields.contains("indexFiles") &&
                        !m_result.Fields["indexFiles"].empty())
                        array = &m_result.Fields["indexFiles"];
                    if (array == nullptr && m_request.Operation == "overview")
                    {
                        for (const auto* key : {"orientationDocuments", "buildFiles", "directories"})
                            if (m_result.Fields.contains(key) && !m_result.Fields[key].empty())
                            {
                                array = &m_result.Fields[key];
                                break;
                            }
                    }
                    if (array != nullptr)
                    {
                        const std::size_t removeCount = std::max<std::size_t>(
                            1, array->size() / 2);
                        array->erase(array->end() -
                                static_cast<Json::difference_type>(removeCount),
                            array->end());
                        PruneCompactSearchFiles();
                        RecountReturnedBytes();
                        continue;
                    }

                    if (m_result.Fields.contains("range") &&
                        m_result.Fields["range"].contains("content"))
                    {
                        auto& range = m_result.Fields["range"];
                        std::string& content = range["content"].get_ref<std::string&>();
                        if (!content.empty())
                        {
                            const std::size_t targetLength = content.size() / 2;
                            bool malformed = false;
                            const std::size_t validLength = Utf8ValidPrefixLength(
                                std::string_view(content).substr(0, targetLength),
                                malformed);
                            content.resize(validLength);
                            range["hasMoreAfter"] = true;
                            range["truncated"] = true;
                            NormalizeTruncatedRange();
                            RecountReturnedBytes();
                            continue;
                        }
                    }

                    if (!m_result.Diagnostics.empty())
                    {
                        m_result.Diagnostics.erase(m_result.Diagnostics.end() - 1);
                        m_diagnosticsTruncated = true;
                        continue;
                    }

                    if (!m_result.Message.empty())
                    {
                        m_result.Message.clear();
                        continue;
                    }

                    m_result.Fields["inspection"]["truncated"] = true;
                    m_result.Fields["inspection"]["complete"] = false;
                    auto& reasons =
                        m_result.Fields["inspection"]["truncationReasons"];
                    if (std::find(reasons.begin(), reasons.end(), "max_output_bytes") ==
                        reasons.end())
                    {
                        reasons.push_back("max_output_bytes");
                    }
                    if (SerializedEnvelopeBytes() > m_request.MaxOutputBytes)
                    {
                        // The remaining fixed metadata cannot be reduced without
                        // changing the schema. Emit the smallest schema-valid
                        // incomplete result that fits the configured byte cap.
                        Json minimal = {
                            {"schemaVersion", 1},
                            {"application", "BootstrapForge"},
                            {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                            {"operation", m_request.Operation},
                            {"status", "success"},
                            {"exitCode", 0},
                            {"workspaceChanged", false},
                            {"approvalRequired", false},
                            {"summary", {
                                {"planned", 0}, {"completed", 0}, {"skipped", 0},
                                {"failed", 0}, {"notExecuted", 0}}},
                            {"operations", Json::array()},
                            {"diagnostics", Json::array()},
                            {"inspection", {
                                {"truncated", true}, {"complete", false},
                                {"truncationReasons", Json::array({"max_output_bytes"})}}}};
                        m_result.Fields = {{"inspection", minimal["inspection"]}};
                        m_result.Diagnostics = Json::array();
                        m_result.Message.clear();
                    }
                    break;
                }
                m_result.ObservedReadBytes = m_bytesRead;
                m_result.ObservationComplete = !m_truncated && m_result.ExitCode == 0;
            }

            const WorkspaceInspectionRequest& m_request;
            const std::filesystem::path& m_root;
            WorkspaceInspectionResult m_result;
            std::size_t m_directoriesVisited = 0;
            std::size_t m_entriesInspected = 0;
            std::size_t m_filesVisited = 0;
            std::size_t m_filesRead = 0;
            std::size_t m_bytesRead = 0;
            std::size_t m_bytesScanned = 0;
            std::size_t m_bytesReturned = 0;
            std::size_t m_filteredEntries = 0;
            std::size_t m_matchesObserved = 0;
            std::size_t m_overviewCppFiles = 0;
            std::size_t m_overviewSourceAttempts = 0;
            bool m_overviewScanStopped = false;
            Json m_overviewSymbols = Json::array();
            std::int64_t m_indexNow = 0;
            std::string m_indexWorkspace, m_indexBaselineStatus = "not_supplied";
            std::map<std::string, Json> m_indexCache, m_persistentRows;
            Json m_persistentContext=nullptr;
            std::size_t m_indexPersistentReused=0;
            Json m_indexRecords = Json::array();
            std::map<std::string, std::string> m_deltaCurrent;
            bool m_deltaBaselineComplete = false;
            std::string m_deltaBaselineDigest;
            std::int64_t m_deltaBaselineStamp = 0;
            std::size_t m_indexScanned = 0, m_indexReused = 0, m_indexBaselineBudgetCharged = 0;
            std::size_t m_indexSessionReused = 0;
            std::size_t m_contentLimit = 0;
            std::size_t m_entryPathBytesCollected = 0;
            bool m_truncated = false;
            bool m_diagnosticsTruncated = false;
            bool m_stopped = false;
            std::set<std::string> m_truncationReasons;
#ifdef _WIN32
            NativeHandlePtr m_rootHandle;
            NativeFileInfo m_rootInfo;
            std::wstring m_rootFinalPath;
            bool m_rootReady = false;
#endif
        };
    }

    namespace
    {
        // Deliberately narrow quoted edit-header syntax. Native pinned
        // source reading provides the separate filesystem safety check.
        bool IsPreparationPath(std::string_view path)
        {
            if (path.empty() || path.size() > 1024) return false;
            while (!path.empty())
            {
                const auto slash = path.find('/');
                const auto part = path.substr(0, slash);
                if (part.empty() || part.size() > 255 || part == "." || part == ".." ||
                    part.front() == ' ' || part.back() == ' ' || part.back() == '.')
                    return false;
                if (!std::all_of(part.begin(), part.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ' ';
                })) return false;
                const auto folded = LowerAscii(std::string(part));
                const auto stem = folded.substr(0, folded.find('.'));
                if (folded == ".git" || folded == ".bootstrapforge" ||
                    folded.ends_with(".bfjournal") || folded.starts_with(".bf-journal-") ||
                    stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                    (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                        stem[3] >= '0' && stem[3] <= '9'))
                    return false;
                if (slash == std::string_view::npos) return true;
                path.remove_prefix(slash + 1);
            }
            return false;
        }

        WorkspaceInspectionResult ExtractDefinition(const WorkspaceInspectionRequest& request,
            const std::filesystem::path& workspace)
        {
            WorkspaceInspectionResult result;
            std::size_t charged = 0;
            const auto fail = [&](int code, const char* diagnostic, std::string_view reason) {
                result.ExitCode = code;
                result.ObservedReadBytes = charged;
                result.Fields = {{"extractionFormat", "cpp-lexical-definition-v1"},
                    {"semanticResolution", false}, {"reason", reason},
                    {"inspection", {{"complete", false}, {"bytesReadCharged", charged}}}};
                result.Diagnostics.push_back({{"code", diagnostic}, {"severity", "error"},
                    {"message", "No definition range emitted; use ordinary verified source inspection."}});
                return result;
            };
            const auto& path = request.RelativePath;
            if (!IsPreparationPath(path))
                return fail(4, "EXTRACT_INVALID_PATH", "unsafe_path");
            const auto ext = LowerAscii(PathToUtf8(PathFromUtf8(path).extension()));
            static const std::set<std::string> extensions{".cpp", ".cc", ".cxx", ".h", ".hpp",
                ".hh", ".hxx", ".ipp", ".inl", ".ixx"};
            if (!extensions.contains(ext))
                return fail(4, "EXTRACT_UNSUPPORTED_SOURCE", "unsupported_extension");
            const auto limit = std::min({request.MaxTotalBytes, request.MaxFileBytes,
                static_cast<std::size_t>(4u * 1024u * 1024u)});
            std::string bytes, detail;
            {
                ProfileScope profile(ProfileStage::BoundedRead);
                const auto read = Infrastructure::Generation::ReadPinnedEditSource(
                    workspace, PathFromUtf8(path), limit, bytes, detail);
                charged = read ? bytes.size() : limit;
                profile.SetInputBytes(charged);
                if (!read) return fail(7, "EXTRACT_SOURCE_UNAVAILABLE", "pinned_read_failed");
            }
            std::size_t bom = 0;
            bool unsupported = false;
            const auto source = StripBom(bytes, bom, unsupported);
            if (unsupported || !IsUtf8Text(source))
                return fail(7, "EXTRACT_UNSUPPORTED_SOURCE", "non_utf8_text");
            const auto definition = [&] {
                ProfileScope profile(ProfileStage::Lexical, source.size());
                return FindCppDefinition(source, request.Query);
            }();
            if (!definition.Reason.empty())
                return fail(4, "EXTRACT_RANGE_UNAVAILABLE", definition.Reason);
            const auto count = definition.End - definition.Begin;
            if (count > request.MaxReturnBytes)
                return fail(8, "EXTRACT_RANGE_BUDGET", "max_return_bytes");
            const auto range = std::string_view(bytes).substr(bom + definition.Begin, count);
            result.Fields = {{"extractionFormat", "cpp-lexical-definition-v1"},
                {"semanticResolution", false}, {"discoveryOnly", true},
                {"definition", {{"path", path}, {"name", request.Query}, {"kind", definition.Kind},
                    {"startLine", definition.StartLine}, {"endLine", definition.EndLine},
                    {"startByte", bom + definition.Begin}, {"endByteExclusive", bom + definition.End},
                    {"sourceBytes", bytes.size()}, {"sourceBlake3", ByteFingerprint(bytes)},
                    {"rangeBlake3", ByteFingerprint(range)}, {"text", range}}},
                {"inspection", {{"complete", true}, {"bytesReadCharged", charged}}}};
            if (result.Fields.dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1536 >
                request.MaxOutputBytes)
                return fail(8, "EXTRACT_OUTPUT_BUDGET", "max_output_bytes");
            result.ObservedReadBytes = charged;
            result.ObservationComplete = true;
            return result;
        }

        WorkspaceInspectionResult PrepareEditHeaders(const WorkspaceInspectionRequest& request,
            const std::filesystem::path& workspace)
        {
            WorkspaceInspectionResult result;
            std::size_t verifiedBytes = 0, chargedBytes = 0, verifiedTargets = 0;
            const auto fail = [&](int code, std::string reason, std::string_view path = {}) {
                result.ExitCode = code;
                result.ObservedReadBytes = chargedBytes;
                result.Fields = {{"preparationFormat", "edit-headers-v1"},
                    {"inspection", {{"complete", false}, {"truncated", true},
                        {"requested", request.BatchPaths.size()}, {"verifiedTargets", verifiedTargets},
                        {"verifiedBytes", verifiedBytes}, {"readBudgetCharged", chargedBytes}}}};
                Json diagnostic = {{"code", reason}, {"severity", "error"},
                    {"message", "No edit headers emitted; preparation did not complete."}};
                if (!path.empty() && path.size() <= 1024) diagnostic["path"] = path;
                result.Diagnostics.push_back(std::move(diagnostic));
                return result;
            };
            if (request.BatchPaths.empty() || request.BatchPaths.size() > 16)
                return fail(2, "EDIT_PREPARE_INVALID_COUNT");
            std::set<std::string> paths;
            for (const auto& path : request.BatchPaths)
                if (!IsPreparationPath(path) || !paths.insert(LowerAscii(path)).second)
                    return fail(4, "EDIT_PREPARE_INVALID_PATH", path);
            const auto totalLimit = std::min<std::size_t>(request.MaxTotalBytes, 16u * 1024u * 1024u);
            const auto fileLimit = std::min<std::size_t>(request.MaxFileBytes, 4u * 1024u * 1024u);
            Json headers = Json::array();
            for (const auto& path : request.BatchPaths)
            {
                const auto limit = std::min(fileLimit, totalLimit - chargedBytes);
                if (!limit) return fail(8, "EDIT_PREPARE_READ_BUDGET", path);
                std::string bytes, detail;
                const auto read = [&] {
                    ProfileScope profile(ProfileStage::BoundedRead, limit);
                    const auto ok = Infrastructure::Generation::ReadPinnedEditSource(workspace,
                        PathFromUtf8(path), limit, bytes, detail);
                    profile.SetInputBytes(ok ? bytes.size() : limit);
                    return ok;
                }();
                if (!read)
                {
                    // The native reader does not expose bytes consumed on
                    // failure. Charge the reserved maximum and stop.
                    chargedBytes += limit;
                    return fail(7, "EDIT_PREPARE_SOURCE_UNAVAILABLE", path);
                }
                chargedBytes += bytes.size();
                verifiedBytes += bytes.size();
                std::size_t bom = 0;
                bool unsupported = false;
                const auto text = StripBom(bytes, bom, unsupported);
                if (unsupported || !IsUtf8Text(text))
                    return fail(7, "EDIT_PREPARE_UNSUPPORTED_SOURCE", path);
                const auto fingerprint = ByteFingerprint(bytes);
                headers.push_back({{"path", path}, {"originalBlake3", fingerprint},
                    {"sizeBytes", bytes.size()}, {"header",
                        "edit file(\"" + path + "\") expect blake3 = \"" + fingerprint + "\" {"}});
                ++verifiedTargets;
            }
            result.Fields = {{"preparationFormat", "edit-headers-v1"},
                {"requiresEditBody", true}, {"headers", std::move(headers)},
                {"inspection", {{"complete", true}, {"truncated", false},
                    {"requested", request.BatchPaths.size()}, {"verifiedTargets", verifiedTargets},
                    {"verifiedBytes", verifiedBytes}, {"readBudgetCharged", chargedBytes}}}};
            // Reserve the fixed outer CLI envelope, including escaping and
            // newline; never return a partial or syntactically usable body.
            if (result.Fields.dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1536 >
                request.MaxOutputBytes)
                return fail(8, "EDIT_PREPARE_OUTPUT_BUDGET");
            result.ObservedReadBytes = chargedBytes;
            result.ObservationComplete = true;
            return result;
        }
    }

    WorkspaceInspectionResult InspectWorkspace(
        const WorkspaceInspectionRequest& request,
        const std::filesystem::path& canonicalWorkspace)
    {
        if (request.Operation == "advise")
            return AdviseInspection(request);
        if (request.Operation == "build-plan")
        {
            ProfileScope profile(ProfileStage::BuildPlanning);
            return PlanIncrementalBuild(request, canonicalWorkspace);
        }
        if (request.Operation == "extract")
            return ExtractDefinition(request, canonicalWorkspace);
        if (request.Operation == "edit-prepare")
            return PrepareEditHeaders(request, canonicalWorkspace);
        if (request.Operation != "batch-stat" && request.Operation != "batch-read")
            return Inspector(request, canonicalWorkspace).Run();

        WorkspaceInspectionResult result;
        if (request.BatchPaths.empty() || request.BatchPaths.size() > 16)
        {
            result.ExitCode = 2;
            result.Message = "Batch inspection requires 1-16 paths.";
            return result;
        }
        using Json = nlohmann::ordered_json;
        Json items = Json::array();
        std::size_t bytesRead = 0, attempted = 0, complete = 0, failed = 0;
        std::string stopReason;
        // Leave a conservative fixed reserve for the outer CLI envelope and
        // aggregate counters. Each nested result uses the remaining budget.
        std::size_t remainingOutput = request.MaxOutputBytes > 1536
            ? request.MaxOutputBytes - 1536 : 0;
        if (request.Jobs < 1 || request.Jobs > 4)
        {
            result.ExitCode = 2;
            result.Message = "Batch inspection jobs must be 1-4.";
            return result;
        }
        const bool reading = request.Operation == "batch-read";
        // Even stat without --hash reads an encoding prefix.
        constexpr bool readsBytes = true;
        std::size_t largestWave = 0, launchFallbacks = 0;
        std::size_t hintAttempts = 0, weightedWaves = 0, inlineWaves = 0,
            poolStarts = 0, pooledTasks = 0, largestConcurrentWave = 0;
        bool poolUnavailable = false;
        // Independent inspectors own all their handles and counters. No
        // worker changes aggregate state or publishes output. Reservations
        // are fixed before dispatch, and results are consumed in input order.
        auto* const profileContext = ActiveInspectionProfile;
        ProfileScope batchProfile(ProfileStage::BatchCoordination);
        const auto runChild = [&](const WorkspaceInspectionRequest& child) {
            ProfileBinding binding(profileContext);
            try { return Inspector(child, canonicalWorkspace).Run(); }
            catch (...)
            {
                WorkspaceInspectionResult failure;
                failure.ExitCode = 7;
                // An exception may hide a partial read. Charge the entire
                // reservation, not an invented observed byte count.
                failure.ObservedReadBytes = readsBytes ? child.MaxTotalBytes : 0;
                failure.Diagnostics.push_back({{"code", "BATCH_WORKER_FAILURE"},
                    {"severity", "error"}, {"message", "Read-only inspector failed."}});
                return failure;
            }
        };
        // Destroy/join the pool before runChild and its captured state,
        // including on exceptional unwinding.
        std::unique_ptr<BatchWorkerPool> pool;
        for (std::size_t next = 0; next < request.BatchPaths.size();)
        {
            if (remainingOutput < 1024)
            {
                stopReason = "max_output_bytes";
                break;
            }
            const auto remainingRead = request.MaxTotalBytes -
                std::min(bytesRead, request.MaxTotalBytes);
            if (readsBytes && remainingRead < 4)
            {
                stopReason = "max_total_bytes";
                break;
            }
            auto wave = std::min({request.Jobs, request.BatchPaths.size() - next,
                std::max<std::size_t>(1, remainingOutput / 1280)});
            if (readsBytes) wave = std::min(wave, remainingRead / 4);
            std::vector<std::size_t> estimates;
            bool known = request.Adaptive;
            if (request.Adaptive && wave > 1)
            {
                for (std::size_t i = 0; i < wave; ++i)
                {
                    auto hint = request;
                    hint.Operation = reading ? "read" : "stat";
                    hint.RelativePath = request.BatchPaths[next+i];
                    hint.MaxTotalBytes = remainingRead;
                    ++hintAttempts;
                    try
                    {
                        const auto estimate = Inspector(hint, canonicalWorkspace).EstimateBatchRead();
                        if (!estimate) { known = false; break; }
                        estimates.push_back(*estimate);
                    }
                    catch (...) { known = false; break; }
                }
            }
            else known = false;
            std::size_t demand = 0;
            if (known)
            {
                // Reserve a feasible prefix, not equal shares that would
                // unnecessarily truncate a large file beside small ones.
                std::size_t fit = 0;
                while (fit < wave && estimates[fit] <= remainingRead - demand)
                    demand += estimates[fit++];
                wave = std::max<std::size_t>(1, fit);
                if (fit == 0) known = false;
            }
            largestWave = std::max(largestWave, wave);
            std::vector<std::size_t> readQuotas(wave, remainingRead / wave);
            if (known)
            {
                ++weightedWaves;
                const auto spare = (remainingRead - demand) / wave;
                for (std::size_t i = 0; i < wave; ++i)
                    readQuotas[i] = estimates[i] + spare;
            }
            // Small known workloads avoid thread launch/coordination costs.
            // Threshold is heuristic; unknown hints retain equal-share policy.
            bool inlineWave = wave == 1 || (request.Adaptive && known && demand < 64u * 1024u);
            if (request.Adaptive && !inlineWave && !pool && !poolUnavailable)
            {
                try { pool = std::make_unique<BatchWorkerPool>(request.Jobs); poolStarts = request.Jobs; }
                catch (...) { poolUnavailable = true; ++launchFallbacks; }
            }
            if (request.Adaptive && !pool) inlineWave = true;
            if (inlineWave) ++inlineWaves;
            largestConcurrentWave = std::max(largestConcurrentWave, inlineWave ? 1u : wave);
            const auto outputQuota = remainingOutput / wave;
            std::vector<WorkspaceInspectionResult> observations(wave);
            std::vector<std::future<WorkspaceInspectionResult>> futures(wave);
            for (std::size_t i = 0; i < wave; ++i)
            {
                auto child = request;
                child.Operation = reading ? "read" : "stat";
                child.RelativePath = request.BatchPaths[next + i];
                child.BatchPaths.clear();
                child.Jobs = 1;
                child.MaxTotalBytes = readQuotas[i];
                child.MaxOutputBytes = outputQuota - 256;
                if (inlineWave) observations[i] = runChild(child);
                else
                {
                    try
                    {
                        if (pool)
                        {
                            futures[i] = pool->Submit([&, child] { return runChild(child); });
                            ++pooledTasks;
                        }
                        else futures[i] = std::async(std::launch::async,
                            [&, child] { return runChild(child); });
                    }
                    catch (...)
                    {
                        // No task was launched. Execute this reservation
                        // inline rather than exceeding the worker cap.
                        ++launchFallbacks;
                        observations[i] = runChild(child);
                    }
                }
            }
            for (std::size_t i = 0; i < wave; ++i)
            {
                if (futures[i].valid()) observations[i] = futures[i].get();
                ++attempted;
                bytesRead += observations[i].ObservedReadBytes;
            }
            // Every attempted task is joined and charged even if an earlier
            // item exhausts the serialized output allowance.
            for (std::size_t i = 0; i < wave; ++i)
            {
                auto& observed = observations[i];
                Json item = {{"path", request.BatchPaths[next + i]},
                    {"exitCode", observed.ExitCode},
                    {"complete", observed.ObservationComplete},
                    {"diagnostics", std::move(observed.Diagnostics)}};
                for (auto& field : observed.Fields.items())
                    item[field.key()] = std::move(field.value());
                const auto size = item.dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1;
                if (size > remainingOutput)
                {
                    stopReason = "max_output_bytes";
                    break;
                }
                remainingOutput -= size;
                if (observed.ObservationComplete) ++complete;
                if (observed.ExitCode != 0) ++failed;
                items.push_back(std::move(item));
            }
            if (!stopReason.empty()) break;
            next += wave;
        }
        const auto returned = items.size();
        const bool allComplete = complete == request.BatchPaths.size();
        result.ExitCode = allComplete ? 0 : 8;
        result.ObservedReadBytes = bytesRead;
        result.ObservationComplete = allComplete;
        result.Fields = {{"batchFormat", "inspection-v1"}, {"items", std::move(items)},
            {"inspection", {{"requested", request.BatchPaths.size()}, {"attempted", attempted},
                {"returned", returned}, {"omitted", request.BatchPaths.size() - returned},
                {"completeItems", complete}, {"failedItems", failed}, {"bytesRead", bytesRead},
                {"complete", allComplete}, {"truncated", !allComplete},
                {"stopReason", stopReason.empty() ? Json(nullptr) : Json(stopReason)}}}};
        if (request.Jobs > 1)
        {
            result.Fields["inspection"]["requestedJobs"] = request.Jobs;
            result.Fields["inspection"]["largestReservedWave"] = largestWave;
            result.Fields["inspection"]["launchFallbacks"] = launchFallbacks;
            result.Fields["inspection"]["budgetAllocation"] = request.Adaptive ?
                "adaptive_size_hint_v1" : "equal_per_wave";
            if (request.Adaptive)
            {
                auto& metrics = result.Fields["inspection"];
                metrics["sizeHintAttempts"] = hintAttempts;
                metrics["weightedWaves"] = weightedWaves;
                metrics["inlineWaves"] = inlineWaves;
                metrics["workerThreadsStarted"] = poolStarts;
                metrics["pooledTasks"] = pooledTasks;
                metrics["largestConcurrentWave"] = largestConcurrentWave;
                metrics["sizeHintsAuthoritative"] = false;
            }
        }
        return result;
    }
}
