#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cwctype>
#include <exception>
#include <fstream>
#include <map>
#include <sstream>
#include <span>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace BootstrapForge::Infrastructure::Generation
{
    namespace
    {
        std::atomic<unsigned long long> temporaryCounter{0};

        struct CollisionApproval
        {
            std::string ExistingContent;
            std::string StaleDiagnosticCode =
                "DESTINATION_CHANGED_AFTER_PREVIEW";
            bool RevalidateAfterStaging = false;
        };

        std::string ErrorText(const std::error_code& error)
        {
            return error.message();
        }

#ifdef _WIN32
        std::string WindowsErrorText(DWORD error)
        {
            return std::system_category().message(
                static_cast<int>(error));
        }
#endif

        bool EqualName(
            const std::filesystem::path& left,
            const std::filesystem::path& right)
        {
#ifdef _WIN32
            std::wstring leftName = left.filename().wstring();
            std::wstring rightName = right.filename().wstring();
            std::transform(leftName.begin(), leftName.end(), leftName.begin(), towlower);
            std::transform(rightName.begin(), rightName.end(), rightName.begin(), towlower);
            return leftName == rightName;
#else
            std::string leftName = left.filename().generic_string();
            std::string rightName = right.filename().generic_string();
            std::transform(leftName.begin(), leftName.end(), leftName.begin(),
                [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
            std::transform(rightName.begin(), rightName.end(), rightName.begin(),
                [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
            return leftName == rightName;
#endif
        }

        std::filesystem::path FindCaseInsensitiveChild(
            const std::filesystem::path& parent,
            const std::filesystem::path& requested,
            std::error_code& error)
        {
            std::filesystem::directory_iterator iterator(parent, error);
            if (error)
            {
                return {};
            }

            const std::filesystem::directory_iterator end;
            while (iterator != end)
            {
                const auto& entry = *iterator;
                if (EqualName(entry.path(), requested))
                {
                    return entry.path();
                }

                iterator.increment(error);
                if (error)
                {
                    return {};
                }
            }
            return {};
        }

        std::string PathComponentUtf8(
            const std::filesystem::path& component)
        {
            const auto value = component.generic_u8string();
            return std::string(
                reinterpret_cast<const char*>(value.data()), value.size());
        }

        bool IsSafePathComponent(
            const std::filesystem::path& component)
        {
            const std::string value = PathComponentUtf8(component);
            if (value.empty() || value == "." || value == ".." ||
                value.back() == '.' || value.back() == ' ')
            {
                return false;
            }

            for (const unsigned char character : value)
            {
                if (character < 32 || character == '<' || character == '>' ||
                    character == ':' || character == '"' || character == '/' ||
                    character == '\\' || character == '|' || character == '?' ||
                    character == '*')
                {
                    return false;
                }
            }

            std::string stem = value.substr(0, value.find('.'));
            std::transform(stem.begin(), stem.end(), stem.begin(),
                [](unsigned char character)
                {
                    return static_cast<char>(std::tolower(character));
                });
            if (stem == "con" || stem == "prn" || stem == "aux" ||
                stem == "nul")
            {
                return false;
            }
            return !(stem.size() == 4 &&
                (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem[3] >= '1' && stem[3] <= '9');
        }

        bool IsLinkOrReparsePoint(
            const std::filesystem::path& path,
            const std::filesystem::file_status& status,
            std::error_code& error)
        {
            if (std::filesystem::is_symlink(status))
            {
                return true;
            }
#ifdef _WIN32
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES)
            {
                error = std::error_code(
                    static_cast<int>(GetLastError()), std::system_category());
                return false;
            }
            return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
            static_cast<void>(path);
            static_cast<void>(error);
            return false;
#endif
        }

        bool IsSafeRelativePath(const std::filesystem::path& path)
        {
            if (path.empty() || path.is_absolute() || path.has_root_name() ||
                path.has_root_directory())
            {
                return false;
            }

            for (const auto& component : path)
            {
                if (!IsSafePathComponent(component))
                {
                    return false;
                }
            }
            return true;
        }

        std::string PathKey(const std::filesystem::path& path)
        {
            std::string key = path.generic_string();
            std::transform(key.begin(), key.end(), key.begin(),
                [](unsigned char value)
                {
                    return static_cast<char>(std::tolower(value));
                });
            return key;
        }

        bool LocateExistingFile(
            const std::filesystem::path& root,
            const std::filesystem::path& relative,
            std::filesystem::path& existing,
            std::string& errorMessage,
            std::string* diagnosticCode = nullptr)
        {
            const auto setCode = [diagnosticCode](const char* value)
            {
                if (diagnosticCode != nullptr)
                {
                    *diagnosticCode = value;
                }
            };
            if (!IsSafeRelativePath(relative) || relative.filename().empty())
            {
                setCode("UNSAFE_DESTINATION_PATH");
                errorMessage = "Unsafe relative file path.";
                return false;
            }

            auto parent = root;
            for (const auto& component : relative.parent_path())
            {
                std::error_code error;
                auto child = FindCaseInsensitiveChild(parent, component, error);
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect directory '" + parent.string() +
                        "': " + ErrorText(error);
                    return false;
                }
                if (child.empty())
                {
                    return true;
                }

                const auto status = std::filesystem::symlink_status(child, error);
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect path '" + child.string() +
                        "': " + ErrorText(error);
                    return false;
                }
                if (IsLinkOrReparsePoint(child, status, error))
                {
                    setCode("SYMLINK_OR_REPARSE_POINT");
                    errorMessage = "Refusing to traverse a symbolic link or reparse point '" +
                        child.string() + "'.";
                    return false;
                }
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect path '" + child.string() +
                        "': " + ErrorText(error);
                    return false;
                }
                if (!std::filesystem::is_directory(status))
                {
                    setCode("FILE_DIRECTORY_CONFLICT");
                    errorMessage = "A file blocks the generated file's parent path: '" +
                        child.string() + "'.";
                    return false;
                }
                parent = std::move(child);
            }

            std::error_code error;
            existing = FindCaseInsensitiveChild(
                parent, relative.filename(), error);
            if (error)
            {
                setCode("FILESYSTEM_ACCESS_FAILURE");
                errorMessage = "Cannot inspect target directory '" +
                    parent.string() + "': " + ErrorText(error);
                return false;
            }
            return true;
        }

        bool LocateExistingDirectory(
            const std::filesystem::path& root,
            const std::filesystem::path& relative,
            std::filesystem::path& resolved,
            bool& exists,
            std::string& errorMessage,
            std::string* diagnosticCode = nullptr)
        {
            const auto setCode = [diagnosticCode](const char* value)
            {
                if (diagnosticCode != nullptr)
                {
                    *diagnosticCode = value;
                }
            };
            if (!IsSafeRelativePath(relative))
            {
                setCode("UNSAFE_DESTINATION_PATH");
                errorMessage = "Unsafe relative directory path.";
                return false;
            }

            resolved = root;
            exists = true;
            for (const auto& component : relative)
            {
                std::error_code error;
                auto child = FindCaseInsensitiveChild(resolved, component, error);
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect directory '" +
                        resolved.string() + "': " + ErrorText(error);
                    return false;
                }
                if (child.empty())
                {
                    exists = false;
                    return true;
                }

                const auto status = std::filesystem::symlink_status(child, error);
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect path '" + child.string() +
                        "': " + ErrorText(error);
                    return false;
                }
                if (IsLinkOrReparsePoint(child, status, error))
                {
                    setCode("SYMLINK_OR_REPARSE_POINT");
                    errorMessage = "Refusing to traverse a symbolic link or reparse point '" +
                        child.string() + "'.";
                    return false;
                }
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect path '" + child.string() +
                        "': " + ErrorText(error);
                    return false;
                }
                if (!std::filesystem::is_directory(status))
                {
                    setCode("FILE_DIRECTORY_CONFLICT");
                    errorMessage = "A file already occupies directory path '" +
                        child.string() + "'.";
                    return false;
                }
                resolved = std::move(child);
            }
            return true;
        }

        bool EnsureDirectoryPath(
            const std::filesystem::path& root,
            const std::filesystem::path& relative,
            std::filesystem::path& resolved,
            std::string& errorMessage,
            bool* changed = nullptr,
            std::string* diagnosticCode = nullptr)
        {
            const auto setCode = [diagnosticCode](const char* value)
            {
                if (diagnosticCode != nullptr)
                {
                    *diagnosticCode = value;
                }
            };
            if (changed != nullptr)
            {
                *changed = false;
            }
            if (!IsSafeRelativePath(relative))
            {
                setCode("UNSAFE_DESTINATION_PATH");
                errorMessage = "Unsafe relative directory path.";
                return false;
            }

            resolved = root;
            for (const auto& component : relative)
            {
                std::error_code error;
                auto existing = FindCaseInsensitiveChild(resolved, component, error);
                if (error)
                {
                    setCode("FILESYSTEM_ACCESS_FAILURE");
                    errorMessage = "Cannot inspect directory '" +
                        resolved.string() + "': " + ErrorText(error);
                    return false;
                }

                if (!existing.empty())
                {
                    const auto status = std::filesystem::symlink_status(existing, error);
                    if (error)
                    {
                        setCode("FILESYSTEM_ACCESS_FAILURE");
                        errorMessage = "Cannot inspect path '" + existing.string() +
                            "': " + ErrorText(error);
                        return false;
                    }
                    if (IsLinkOrReparsePoint(existing, status, error))
                    {
                        setCode("SYMLINK_OR_REPARSE_POINT");
                        errorMessage = "Refusing to traverse a symbolic link or reparse point '" +
                            existing.string() + "'.";
                        return false;
                    }
                    if (error)
                    {
                        setCode("FILESYSTEM_ACCESS_FAILURE");
                        errorMessage = "Cannot inspect path '" + existing.string() +
                            "': " + ErrorText(error);
                        return false;
                    }
                    if (!std::filesystem::is_directory(status))
                    {
                        setCode("FILE_DIRECTORY_CONFLICT");
                        errorMessage = "A file already occupies directory path '" +
                            existing.string() + "'.";
                        return false;
                    }
                    resolved = std::move(existing);
                    continue;
                }

                const auto createdPath = resolved / component;
                const bool created = std::filesystem::create_directory(createdPath, error);
                if (!created && error)
                {
                    setCode("FILESYSTEM_CREATE_FAILURE");
                    errorMessage = "Cannot create directory '" +
                        createdPath.string() + "': " + ErrorText(error);
                    return false;
                }

                if (error)
                {
                    setCode("FILESYSTEM_CREATE_FAILURE");
                    errorMessage = "Cannot create directory '" +
                        createdPath.string() + "': " + ErrorText(error);
                    return false;
                }

                if (changed != nullptr && created)
                {
                    *changed = true;
                }

                resolved = createdPath;
            }
            return true;
        }

        bool ReadFile(
            const std::filesystem::path& path,
            std::string& content,
            std::string& errorMessage)
        {
            std::ifstream input(path, std::ios::binary);
            if (!input)
            {
                errorMessage = "Cannot open existing file for preview: '" +
                    path.string() + "'.";
                return false;
            }
            std::ostringstream buffer;
            buffer << input.rdbuf();
            if (input.bad())
            {
                errorMessage = "Cannot read existing file for preview: '" +
                    path.string() + "'.";
                return false;
            }
            content = buffer.str();
            return true;
        }

        bool IsSupportedUtf8Text(
            std::string_view content,
            std::string& diagnosticCode,
            std::string& detail)
        {
            diagnosticCode = "UNSUPPORTED_FILE_ENCODING";
            detail = "Edit target is not valid UTF-8 text.";
            if (content.size() >= 2 &&
                ((static_cast<unsigned char>(content[0]) == 0xff &&
                    static_cast<unsigned char>(content[1]) == 0xfe) ||
                 (static_cast<unsigned char>(content[0]) == 0xfe &&
                    static_cast<unsigned char>(content[1]) == 0xff) ||
                 (content.size() >= 4 &&
                    ((static_cast<unsigned char>(content[0]) == 0x00 &&
                      static_cast<unsigned char>(content[1]) == 0x00 &&
                      static_cast<unsigned char>(content[2]) == 0xfe &&
                      static_cast<unsigned char>(content[3]) == 0xff) ||
                     (static_cast<unsigned char>(content[0]) == 0xff &&
                      static_cast<unsigned char>(content[1]) == 0xfe &&
                      static_cast<unsigned char>(content[2]) == 0x00 &&
                      static_cast<unsigned char>(content[3]) == 0x00)))))
            {
                detail = "Edit target uses a UTF-16 or UTF-32 encoding.";
                return false;
            }

            std::size_t offset =
                content.starts_with("\xef\xbb\xbf") ? 3 : 0;
            while (offset < content.size())
            {
                const unsigned char first =
                    static_cast<unsigned char>(content[offset]);
                std::uint32_t codePoint = 0;
                std::size_t continuationCount = 0;
                if (first < 0x80)
                {
                    codePoint = first;
                }
                else if (first >= 0xc2 && first <= 0xdf)
                {
                    codePoint = first & 0x1f;
                    continuationCount = 1;
                }
                else if (first >= 0xe0 && first <= 0xef)
                {
                    codePoint = first & 0x0f;
                    continuationCount = 2;
                }
                else if (first >= 0xf0 && first <= 0xf4)
                {
                    codePoint = first & 0x07;
                    continuationCount = 3;
                }
                else
                {
                    return false;
                }

                if (offset + continuationCount >= content.size())
                {
                    return false;
                }
                for (std::size_t index = 1; index <= continuationCount; ++index)
                {
                    const unsigned char next =
                        static_cast<unsigned char>(content[offset + index]);
                    if ((next & 0xc0) != 0x80)
                    {
                        return false;
                    }
                    codePoint = (codePoint << 6) | (next & 0x3f);
                }

                const std::uint32_t minimum = continuationCount == 1 ? 0x80 :
                    (continuationCount == 2 ? 0x800 :
                        (continuationCount == 3 ? 0x10000 : 0));
                if (codePoint < minimum || codePoint > 0x10ffff ||
                    (codePoint >= 0xd800 && codePoint <= 0xdfff))
                {
                    return false;
                }
                if (codePoint == 0 ||
                    (codePoint < 0x20 && codePoint != '\t' &&
                        codePoint != '\n' && codePoint != '\r') ||
                    (codePoint >= 0x7f && codePoint <= 0x9f))
                {
                    diagnosticCode = "BINARY_FILE_NOT_SUPPORTED";
                    detail = "Edit target contains binary control bytes.";
                    return false;
                }
                offset += continuationCount + 1;
            }
            return true;
        }

        std::string MatchOffsetsText(
            const std::vector<std::size_t>& offsets,
            std::size_t total)
        {
            std::ostringstream output;
            output << total << " matching fragments at byte offsets ";
            for (std::size_t index = 0; index < offsets.size(); ++index)
            {
                if (index != 0)
                {
                    output << ", ";
                }
                output << offsets[index];
            }
            if (offsets.size() < total)
            {
                output << " (first " << offsets.size() << " shown)";
            }
            return output.str();
        }

        void InitializeEditMatches(
            const Application::Generation::GenerationPlanEntry& entry,
            GenerationPreviewEntry& preview)
        {
            preview.EditMatches.clear();
            preview.EditMatches.reserve(entry.Edits.size());
            for (std::size_t index = 0; index < entry.Edits.size(); ++index)
            {
                const auto& edit = entry.Edits[index];
                preview.EditMatches.push_back({
                    edit.Kind,
                    index + 1,
                    0,
                    {},
                    false,
                    false,
                    edit.Span});
            }
        }

        bool ResolveEdits(
            const Application::Generation::GenerationPlanEntry& entry,
            std::string_view original,
            std::string& candidate,
            GenerationPreviewEntry& preview,
            std::optional<std::size_t> maxCandidateBytes = std::nullopt)
        {
            if (maxCandidateBytes && original.size() > *maxCandidateBytes)
            {
                preview.DiagnosticCode = "SNAPSHOT_BYTE_LIMIT_EXCEEDED";
                return false;
            }
            candidate.assign(original);
            InitializeEditMatches(entry, preview);
            for (std::size_t index = 0; index < entry.Edits.size(); ++index)
            {
                const auto& edit = entry.Edits[index];
                auto& match = preview.EditMatches[index];
                match.Evaluated = true;
                if (edit.Search.empty())
                {
                    preview.DiagnosticCode = "EMPTY_SEARCH_FRAGMENT";
                    preview.Detail = "Edit declaration " +
                        std::to_string(index + 1) +
                        " has an empty search fragment.";
                    return false;
                }

                std::size_t searchFrom = 0;
                while (searchFrom <= candidate.size())
                {
                    const std::size_t found = candidate.find(edit.Search, searchFrom);
                    if (found == std::string::npos)
                    {
                        break;
                    }
                    ++match.MatchCount;
                    if (match.MatchedByteOffsets.size() < 32)
                    {
                        match.MatchedByteOffsets.push_back(found);
                    }
                    searchFrom = found + 1;
                }

                if (match.MatchCount == 0)
                {
                    preview.DiagnosticCode = "NO_MATCHING_FRAGMENT";
                    preview.Detail = "Edit declaration " +
                        std::to_string(index + 1) +
                        " found no exact matching fragment.";
                    return false;
                }
                if (match.MatchCount != 1)
                {
                    preview.DiagnosticCode = "AMBIGUOUS_MATCHING_FRAGMENT";
                    preview.Detail = "Edit declaration " +
                        std::to_string(index + 1) + " has " +
                        MatchOffsetsText(match.MatchedByteOffsets, match.MatchCount) + ".";
                    return false;
                }

                const std::size_t found = match.MatchedByteOffsets.front();
                if (maxCandidateBytes)
                {
                    const auto retained = candidate.size() -
                        (edit.Kind == Application::Generation::GenerationEditKind::Replace ||
                         edit.Kind == Application::Generation::GenerationEditKind::RemoveText
                            ? edit.Search.size() : 0);
                    const auto added =
                        edit.Kind == Application::Generation::GenerationEditKind::RemoveText
                            ? 0 : edit.Content.size();
                    if (retained > *maxCandidateBytes ||
                        added > *maxCandidateBytes - retained)
                    {
                        preview.DiagnosticCode = "SNAPSHOT_BYTE_LIMIT_EXCEEDED";
                        return false;
                    }
                }
                match.Applied = true;
                switch (edit.Kind)
                {
                case Application::Generation::GenerationEditKind::Replace:
                    candidate.replace(found, edit.Search.size(), edit.Content);
                    break;
                case Application::Generation::GenerationEditKind::InsertBefore:
                    candidate.insert(found, edit.Content);
                    break;
                case Application::Generation::GenerationEditKind::InsertAfter:
                    candidate.insert(found + edit.Search.size(), edit.Content);
                    break;
                case Application::Generation::GenerationEditKind::RemoveText:
                    candidate.erase(found, edit.Search.size());
                    break;
                }
            }
            return true;
        }

        // A failed cleanup may leave a persistent staging artifact. Report
        // it conservatively rather than claiming the workspace is unchanged.
        void CleanupFailedWrite(
            const std::filesystem::path& path,
            std::string& errorMessage,
            bool* cleanupFailed)
        {
            std::error_code cleanupError;
            std::filesystem::remove(path, cleanupError);
            if (cleanupError && cleanupFailed != nullptr)
            {
                *cleanupFailed = true;
                errorMessage += "; cannot remove staging artifact '" +
                    path.string() + "': " + ErrorText(cleanupError);
            }
        }

        bool WriteExclusive(
            const std::filesystem::path& path,
            const std::string& contents,
            std::string& errorMessage,
            bool* cleanupFailed = nullptr)
        {
#ifdef _WIN32
            HANDLE file = CreateFileW(
                path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                errorMessage = WindowsErrorText(GetLastError());
                return false;
            }

            std::size_t offset = 0;
            while (offset < contents.size())
            {
                const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(
                    contents.size() - offset, 1024 * 1024));
                DWORD written = 0;
                if (!WriteFile(file, contents.data() + offset, chunk, &written, nullptr) ||
                    written != chunk)
                {
                    const DWORD error = GetLastError();
                    CloseHandle(file);
                    errorMessage = WindowsErrorText(error);
                    CleanupFailedWrite(path, errorMessage, cleanupFailed);
                    return false;
                }
                offset += written;
            }

            const bool flushed = FlushFileBuffers(file) != 0;
            const DWORD flushError = flushed ? ERROR_SUCCESS : GetLastError();
            CloseHandle(file);
            if (!flushed)
            {
                errorMessage = WindowsErrorText(flushError);
                CleanupFailedWrite(path, errorMessage, cleanupFailed);
                return false;
            }
            return true;
#else
            const int descriptor = ::open(
                path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
            if (descriptor < 0)
            {
                errorMessage = std::error_code(errno, std::system_category()).message();
                return false;
            }

            std::size_t offset = 0;
            while (offset < contents.size())
            {
                const ssize_t written = ::write(
                    descriptor, contents.data() + offset, contents.size() - offset);
                if (written <= 0)
                {
                    const auto error = std::error_code(errno, std::system_category());
                    ::close(descriptor);
                    errorMessage = error.message();
                    CleanupFailedWrite(path, errorMessage, cleanupFailed);
                    return false;
                }
                offset += static_cast<std::size_t>(written);
            }

            if (::fsync(descriptor) != 0)
            {
                const auto error = std::error_code(errno, std::system_category());
                ::close(descriptor);
                errorMessage = error.message();
                CleanupFailedWrite(path, errorMessage, cleanupFailed);
                return false;
            }
            ::close(descriptor);
            return true;
#endif
        }

        bool ReplaceFileAtomically(
            const std::filesystem::path& path,
            const std::string& contents,
            std::string& errorMessage,
            const std::string* expectedOriginal = nullptr,
            std::string* validationDiagnosticCode = nullptr,
            bool* cleanupFailed = nullptr)
        {
            const auto cleanup = [&](const std::filesystem::path& temporary)
            {
                CleanupFailedWrite(temporary, errorMessage, cleanupFailed);
                if (cleanupFailed && *cleanupFailed && validationDiagnosticCode)
                {
                    *validationDiagnosticCode = "STAGING_CLEANUP_FAILURE";
                }
            };
            std::filesystem::path temporary;
            bool temporaryCreated = false;
            for (int attempt = 0; attempt < 32; ++attempt)
            {
                temporary = path;
                temporary += ".bootstrapforge-" +
                    std::to_string(temporaryCounter.fetch_add(1)) + ".tmp";
                if (WriteExclusive(temporary, contents, errorMessage, cleanupFailed))
                {
                    temporaryCreated = true;
                    break;
                }
                if (cleanupFailed && *cleanupFailed)
                {
                    if (validationDiagnosticCode)
                    {
                        *validationDiagnosticCode = "STAGING_CLEANUP_FAILURE";
                    }
                    return false;
                }
            }

            if (!temporaryCreated)
            {
                errorMessage = "Cannot stage replacement file: " + errorMessage;
                return false;
            }

            if (expectedOriginal != nullptr)
            {
                std::string current;
                if (!ReadFile(path, current, errorMessage))
                {
                    if (validationDiagnosticCode != nullptr)
                    {
                        *validationDiagnosticCode = "FILESYSTEM_READ_FAILURE";
                    }
                    cleanup(temporary);
                    return false;
                }
                if (current != *expectedOriginal)
                {
                    errorMessage =
                        "The existing file changed immediately before replacement; refusing to overwrite it.";
                    if (validationDiagnosticCode != nullptr)
                    {
                        *validationDiagnosticCode = "STALE_ORIGINAL_CONTENT";
                    }
                    cleanup(temporary);
                    return false;
                }
            }

#ifdef _WIN32
            if (!MoveFileExW(
                temporary.c_str(),
                path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                errorMessage = WindowsErrorText(GetLastError());
                cleanup(temporary);
                return false;
            }
#else
            std::error_code error;
            std::filesystem::rename(temporary, path, error);
            if (error)
            {
                errorMessage = ErrorText(error);
                cleanup(temporary);
                return false;
            }
#endif
            return true;
        }

        bool ExecuteDirectory(
            const std::filesystem::path& root,
            const std::filesystem::path& relative,
            std::string& errorMessage,
            bool& changed,
            std::string& diagnosticCode)
        {
            std::filesystem::path resolved;
            return EnsureDirectoryPath(root, relative, resolved, errorMessage,
                &changed, &diagnosticCode);
        }

        bool ExecuteFile(
            const std::filesystem::path& root,
            const Application::Generation::GenerationPlanEntry& entry,
            const GenerationExecutor::CollisionHandler& onCollision,
            const CollisionApproval* approval,
            bool& skipped,
            bool& stopRequested,
            std::string& errorMessage,
            std::string& diagnosticCode,
            bool& changed,
            bool existingOnly = false)
        {
            changed = false;
            if (!IsSafeRelativePath(entry.RelativePath) ||
                entry.RelativePath.filename().empty())
            {
                diagnosticCode = "UNSAFE_DESTINATION_PATH";
                errorMessage = "Unsafe relative file path.";
                return false;
            }

            const auto parentRelative = entry.RelativePath.parent_path();
            std::filesystem::path parent;
            std::filesystem::path existing;
            std::error_code error;
            if (existingOnly)
            {
                // An edit batch must never recreate a vanished ancestor.
                if (!approval || !LocateExistingFile(root, entry.RelativePath,
                        existing, errorMessage, &diagnosticCode))
                {
                    if (!approval)
                    {
                        diagnosticCode = "APPROVAL_REQUIRED";
                        errorMessage = "An existing-file edit requires a validated approval.";
                    }
                    return false;
                }
                if (existing.empty())
                {
                    stopRequested = true;
                    diagnosticCode = approval->StaleDiagnosticCode;
                    errorMessage = "The existing file or its parent disappeared; refusing to recreate it.";
                    return false;
                }
                parent = existing.parent_path();
            }
            else
            {
                bool parentChanged = false;
                if (parentRelative.empty())
                {
                    parent = root;
                }
                else if (!EnsureDirectoryPath(root, parentRelative, parent, errorMessage,
                        &parentChanged, &diagnosticCode))
                {
                    changed = parentChanged;
                    return false;
                }
                changed = parentChanged;
                existing = FindCaseInsensitiveChild(
                    parent, entry.RelativePath.filename(), error);
                if (error)
                {
                    diagnosticCode = "FILESYSTEM_ACCESS_FAILURE";
                    errorMessage = "Cannot inspect target directory '" +
                        parent.string() + "': " + ErrorText(error);
                    return false;
                }
            }

            const std::string desired = entry.Content.value_or(std::string{});
            if (existing.empty())
            {
                if (approval != nullptr)
                {
                    stopRequested = true;
                    diagnosticCode = approval != nullptr
                        ? approval->StaleDiagnosticCode
                        : "DESTINATION_CHANGED_AFTER_PREVIEW";
                    errorMessage = "The existing file disappeared after preview; refusing to apply a stale approval.";
                    return false;
                }
                const bool written = WriteExclusive(
                    parent / entry.RelativePath.filename(), desired, errorMessage);
                if (!written)
                {
                    diagnosticCode = "FILESYSTEM_WRITE_FAILURE";
                }
                changed = changed || written;
                return written;
            }

            const auto status = std::filesystem::symlink_status(existing, error);
            if (error)
            {
                diagnosticCode = "FILESYSTEM_ACCESS_FAILURE";
                errorMessage = "Cannot inspect existing target '" +
                    existing.string() + "': " + ErrorText(error);
                return false;
            }
            const bool targetIsLink = IsLinkOrReparsePoint(existing, status, error);
            if (targetIsLink || error || !std::filesystem::is_regular_file(status))
            {
                diagnosticCode = error
                    ? "FILESYSTEM_ACCESS_FAILURE"
                    : (targetIsLink
                        ? "SYMLINK_OR_REPARSE_POINT"
                        : "DESTINATION_TYPE_CONFLICT");
                errorMessage = error
                    ? "Cannot inspect existing target '" + existing.string() +
                        "': " + ErrorText(error)
                    : "Existing target is not a regular file: '" +
                        existing.string() + "'.";
                return false;
            }

            std::string preview;
            if (!ReadFile(existing, preview, errorMessage))
            {
                diagnosticCode = "FILESYSTEM_READ_FAILURE";
                return false;
            }

            const CollisionDecision decision = approval
                ? CollisionDecision::Replace
                : (onCollision
                    ? onCollision(entry.RelativePath, preview, desired)
                    : CollisionDecision::Stop);

            if (decision == CollisionDecision::Skip)
            {
                skipped = true;
                return true;
            }
            if (decision == CollisionDecision::Stop)
            {
                stopRequested = true;
                diagnosticCode = "APPROVAL_DENIED";
                errorMessage = "File collision was declined by the user.";
                return false;
            }

            std::string current;
            if (!ReadFile(existing, current, errorMessage))
            {
                diagnosticCode = "FILESYSTEM_READ_FAILURE";
                return false;
            }
            const std::string& approvedContent = approval
                ? approval->ExistingContent
                : preview;
            if (current != approvedContent)
            {
                stopRequested = true;
                diagnosticCode = approval != nullptr
                    ? approval->StaleDiagnosticCode
                    : "DESTINATION_CHANGED_AFTER_PREVIEW";
                errorMessage = "The existing file changed after preview; refusing to replace it.";
                return false;
            }

            std::string validationDiagnosticCode;
            const std::string* expectedOriginal = approval != nullptr &&
                approval->RevalidateAfterStaging
                ? &approval->ExistingContent : nullptr;
            bool cleanupFailed = false;
            const bool replaced = ReplaceFileAtomically(
                existing, desired, errorMessage, expectedOriginal,
                &validationDiagnosticCode, existingOnly ? &cleanupFailed : nullptr);
            if (!replaced)
            {
                diagnosticCode = validationDiagnosticCode.empty()
                    ? "FILESYSTEM_WRITE_FAILURE"
                    : validationDiagnosticCode;
            }
            changed = changed || replaced || cleanupFailed;
            return replaced;
        }

        bool ExecuteRemoveFile(
            const std::filesystem::path& root,
            const std::filesystem::path& relative,
            const std::string& approvedContent,
            bool& stopRequested,
            std::string& errorMessage,
            std::string& diagnosticCode,
            bool& changed)
        {
            changed = false;
            std::filesystem::path existing;
            if (!LocateExistingFile(root, relative, existing, errorMessage,
                    &diagnosticCode))
            {
                return false;
            }
            if (existing.empty())
            {
                stopRequested = true;
                diagnosticCode = "DESTINATION_CHANGED_AFTER_PREVIEW";
                errorMessage =
                    "The file selected for removal disappeared after preview; "
                    "refusing to apply a stale approval.";
                return false;
            }

            std::error_code error;
            const auto status = std::filesystem::symlink_status(existing, error);
            if (error)
            {
                diagnosticCode = "FILESYSTEM_ACCESS_FAILURE";
                errorMessage = "Cannot inspect file selected for removal '" +
                    existing.string() + "': " + ErrorText(error);
                return false;
            }
            const bool targetIsLink = IsLinkOrReparsePoint(existing, status, error);
            if (targetIsLink || error || !std::filesystem::is_regular_file(status))
            {
                diagnosticCode = error
                    ? "FILESYSTEM_ACCESS_FAILURE"
                    : (targetIsLink
                        ? "SYMLINK_OR_REPARSE_POINT"
                        : "DESTINATION_TYPE_CONFLICT");
                errorMessage = error
                    ? "Cannot inspect removal target '" + existing.string() +
                        "': " + ErrorText(error)
                    : "Removal target is no longer a regular file: '" +
                        existing.string() + "'.";
                return false;
            }

            std::string currentContent;
            if (!ReadFile(existing, currentContent, errorMessage))
            {
                diagnosticCode = "FILESYSTEM_READ_FAILURE";
                return false;
            }
            if (currentContent != approvedContent)
            {
                stopRequested = true;
                diagnosticCode = "DESTINATION_CHANGED_AFTER_PREVIEW";
                errorMessage =
                    "The file changed after its removal preview; refusing to "
                    "apply a stale approval.";
                return false;
            }

#ifdef _WIN32
            if (!DeleteFileW(existing.c_str()))
            {
                diagnosticCode = "FILESYSTEM_DELETE_FAILURE";
                errorMessage = "Cannot remove file '" + existing.string() + "': " +
                    WindowsErrorText(GetLastError());
                return false;
            }
#else
            if (::unlink(existing.c_str()) != 0)
            {
                diagnosticCode = "FILESYSTEM_DELETE_FAILURE";
                errorMessage = "Cannot remove file '" + existing.string() + "': " +
                    std::error_code(errno, std::generic_category()).message();
                return false;
            }
#endif
            changed = true;
            return true;
        }
    }

    bool GenerationPreviewReport::HasConflicts() const noexcept
    {
        return std::any_of(Entries.begin(), Entries.end(), [](const auto& entry)
        {
            return entry.Action == GenerationPreviewAction::Conflict;
        });
    }

    bool GenerationPreviewReport::RequiresApproval() const noexcept
    {
        return std::any_of(Entries.begin(), Entries.end(), [](const auto& entry)
        {
            return entry.Action == GenerationPreviewAction::ReplaceFileAction ||
                entry.Action == GenerationPreviewAction::EditFileAction ||
                entry.Action == GenerationPreviewAction::RemoveFile;
        });
    }

    GenerationPreviewReport GenerationExecutor::Preview(
        const Application::Generation::GenerationPlan& plan,
        const std::filesystem::path& workspaceRoot,
        const ExistingEditReader& reader,
        std::optional<std::size_t> maxCandidateBytes) const
    {
        GenerationPreviewReport report;
        std::error_code error;
        const auto rootStatus = std::filesystem::status(workspaceRoot, error);
        if (error || !std::filesystem::is_directory(rootStatus))
        {
            GenerationPreviewEntry entry;
            entry.Action = GenerationPreviewAction::Conflict;
            entry.DestinationState = error
                ? GenerationDestinationState::Unreadable
                : GenerationDestinationState::InvalidEntry;
            entry.Detail = error
                ? "Workspace root is unavailable: " + ErrorText(error)
                : "Workspace root is not a directory.";
            entry.DiagnosticCode = "WORKSPACE_UNAVAILABLE";
            report.Entries.push_back(std::move(entry));
            return report;
        }

        const auto root = std::filesystem::canonical(workspaceRoot, error);
        if (error)
        {
            GenerationPreviewEntry entry;
            entry.Action = GenerationPreviewAction::Conflict;
            entry.DestinationState = GenerationDestinationState::Unreadable;
            entry.Detail = "Cannot resolve workspace root: " + ErrorText(error);
            entry.DiagnosticCode = "WORKSPACE_UNAVAILABLE";
            report.Entries.push_back(std::move(entry));
            return report;
        }
        report.WorkspaceValid = true;
        report.Entries.reserve(plan.Entries().size());

        for (const auto& entry : plan.Entries())
        {
            GenerationPreviewEntry preview;
            preview.RelativePath = entry.RelativePath;

            if (reader && entry.Kind != Application::Generation::GenerationEntryKind::EditFile)
            {
                preview.DiagnosticCode = "PINNED_PREVIEW_EDIT_ONLY";
                report.Entries.push_back(std::move(preview));
                continue;
            }
            if (entry.Kind == Application::Generation::GenerationEntryKind::Directory)
            {
                std::filesystem::path resolved;
                bool exists = false;
                if (!LocateExistingDirectory(root, entry.RelativePath, resolved,
                        exists, preview.Detail, &preview.DiagnosticCode))
                {
                    preview.Action = GenerationPreviewAction::Conflict;
                    preview.DestinationState = preview.DiagnosticCode ==
                        "FILESYSTEM_ACCESS_FAILURE"
                        ? GenerationDestinationState::Unreadable
                        : (preview.DiagnosticCode == "SYMLINK_OR_REPARSE_POINT"
                            ? GenerationDestinationState::ProhibitedEntry
                            : GenerationDestinationState::InvalidEntry);
                }
                else if (exists)
                {
                    preview.Action = GenerationPreviewAction::ReuseDirectory;
                    preview.DestinationState =
                        GenerationDestinationState::ExistingDirectory;
                    preview.Detail = "Existing directory will be reused.";
                }
                else
                {
                    preview.Action = GenerationPreviewAction::CreateDirectoryAction;
                    preview.DestinationState = GenerationDestinationState::Missing;
                    preview.Detail = "Directory will be created.";
                }
                report.Entries.push_back(std::move(preview));
                continue;
            }

            std::filesystem::path existing;
            const bool editing =
                entry.Kind == Application::Generation::GenerationEntryKind::EditFile;
            if (editing)
            {
                InitializeEditMatches(entry, preview);
            }
            const bool removing =
                entry.Kind == Application::Generation::GenerationEntryKind::RemoveFile;
            if (!reader)
            {
            if (!LocateExistingFile(root, entry.RelativePath, existing,
                    preview.Detail, &preview.DiagnosticCode))
            {
                preview.Action = GenerationPreviewAction::Conflict;
                if (editing &&
                    preview.DiagnosticCode == "FILESYSTEM_ACCESS_FAILURE")
                {
                    preview.DiagnosticCode = "EDIT_TARGET_UNREADABLE";
                }
                preview.DestinationState = preview.DiagnosticCode ==
                    "FILESYSTEM_ACCESS_FAILURE" ||
                    preview.DiagnosticCode == "EDIT_TARGET_UNREADABLE"
                    ? GenerationDestinationState::Unreadable
                    : (preview.DiagnosticCode == "SYMLINK_OR_REPARSE_POINT"
                        ? GenerationDestinationState::ProhibitedEntry
                        : GenerationDestinationState::InvalidEntry);
                report.Entries.push_back(std::move(preview));
                continue;
            }

            if (existing.empty())
            {
                preview.DestinationState = GenerationDestinationState::Missing;
                if (editing)
                {
                    preview.Action = GenerationPreviewAction::Conflict;
                    preview.Detail = "The edit target file does not exist.";
                    preview.DiagnosticCode = "EDIT_TARGET_MISSING";
                }
                else if (removing)
                {
                    preview.Action = GenerationPreviewAction::Conflict;
                    preview.Detail = "The file scheduled for removal does not exist.";
                    preview.DiagnosticCode = "MISSING_REMOVAL_TARGET";
                }
                else
                {
                    preview.Action = GenerationPreviewAction::CreateFileAction;
                    preview.ProposedContent = entry.Content.value_or(std::string{});
                    preview.Detail = "File will be created; existing files are not overwritten.";
                }
                report.Entries.push_back(std::move(preview));
                continue;
            }

            const auto status = std::filesystem::symlink_status(existing, error);
            if (error)
            {
                preview.Action = GenerationPreviewAction::Conflict;
                preview.DestinationState = GenerationDestinationState::Unreadable;
                preview.DiagnosticCode = "FILESYSTEM_ACCESS_FAILURE";
                preview.Detail = "Cannot inspect existing target '" +
                    existing.string() + "': " + ErrorText(error);
                report.Entries.push_back(std::move(preview));
                continue;
            }
            const bool targetIsLink = IsLinkOrReparsePoint(existing, status, error);
            if (targetIsLink || error || !std::filesystem::is_regular_file(status))
            {
                preview.Action = GenerationPreviewAction::Conflict;
                preview.DestinationState = error
                    ? GenerationDestinationState::Unreadable
                    : (targetIsLink
                        ? GenerationDestinationState::ProhibitedEntry
                        : (std::filesystem::is_directory(status)
                            ? GenerationDestinationState::ExistingDirectory
                            : GenerationDestinationState::InvalidEntry));
                preview.DiagnosticCode = error
                    ? "FILESYSTEM_ACCESS_FAILURE"
                    : (targetIsLink
                        ? "SYMLINK_OR_REPARSE_POINT"
                        : "DESTINATION_TYPE_CONFLICT");
                preview.Detail = error
                    ? "Cannot inspect existing target '" + existing.string() +
                        "': " + ErrorText(error)
                    : "Existing target is not a regular file or is a link/reparse point: '" +
                        existing.string() + "'.";
                report.Entries.push_back(std::move(preview));
                continue;
            }

            }
            std::string existingContent;
            const bool read = reader
                ? reader(entry.RelativePath, existingContent, preview.Detail)
                : ReadFile(existing, existingContent, preview.Detail);
            if (!read)
            {
                preview.Action = GenerationPreviewAction::Conflict;
                preview.DestinationState = GenerationDestinationState::Unreadable;
                preview.DiagnosticCode = editing
                    ? "EDIT_TARGET_UNREADABLE" : "FILESYSTEM_READ_FAILURE";
                report.Entries.push_back(std::move(preview));
                continue;
            }
            preview.ExistingContent = std::move(existingContent);
            preview.DestinationState = preview.ExistingContent->empty()
                ? GenerationDestinationState::EmptyFile
                : GenerationDestinationState::NonemptyFile;
            if (editing && entry.ExpectedSourceFingerprint)
            {
                const auto& source = *preview.ExistingContent;
                const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
                const std::string observed = hasher.Compute(std::as_bytes(
                    std::span(source.data(), source.size()))).ToHex();
                preview.ExpectedSourceFingerprint =
                    entry.ExpectedSourceFingerprint;
                preview.ObservedSourceFingerprint = observed;
                if (observed != *entry.ExpectedSourceFingerprint)
                {
                    preview.Action = GenerationPreviewAction::Conflict;
                    preview.DiagnosticCode = "SOURCE_FINGERPRINT_MISMATCH";
                    preview.Detail = "Expected source fingerprint " +
                        *entry.ExpectedSourceFingerprint + " but observed " +
                        observed + ".";
                    report.Entries.push_back(std::move(preview));
                    continue;
                }
            }
            if (editing)
            {
                std::string encodingCode;
                std::string encodingDetail;
                if (!IsSupportedUtf8Text(
                    *preview.ExistingContent, encodingCode, encodingDetail))
                {
                    preview.Action = GenerationPreviewAction::Conflict;
                    preview.DiagnosticCode = std::move(encodingCode);
                    preview.Detail = std::move(encodingDetail);
                    report.Entries.push_back(std::move(preview));
                    continue;
                }

                std::string candidate;
                if (!ResolveEdits(entry, *preview.ExistingContent,
                        candidate, preview, maxCandidateBytes))
                {
                    preview.Action = GenerationPreviewAction::Conflict;
                    report.Entries.push_back(std::move(preview));
                    continue;
                }

                preview.Action = GenerationPreviewAction::EditFileAction;
                preview.ProposedContent = std::move(candidate);
                preview.Detail = "Targeted edit requires explicit approval.";
            }
            else if (removing)
            {
                preview.Action = GenerationPreviewAction::RemoveFile;
                preview.Detail = "File removal requires explicit approval.";
            }
            else
            {
                preview.Action = GenerationPreviewAction::ReplaceFileAction;
                preview.ProposedContent = entry.Content.value_or(std::string{});
                preview.Detail = "Replacement requires explicit approval.";
            }
            report.Entries.push_back(std::move(preview));
        }

        return report;
    }

    GenerationEditBatchPreparation GenerationExecutor::PrepareEditBatch(
        const Application::Generation::GenerationPlan& plan,
        const GenerationPreviewReport& preview,
        std::size_t maxRetainedSnapshotBytes) const
    {
        GenerationEditBatchPreparation preparation;
        preparation.SnapshotByteLimit = maxRetainedSnapshotBytes;

        const auto fail = [&preparation](
            GenerationEditPreparationErrorCode code,
            std::optional<std::size_t> entryIndex,
            const std::filesystem::path& relativePath,
            std::string message)
        {
            preparation.Ready = false;
            preparation.RetainedSnapshotBytes = 0;
            preparation.Files.clear();
            preparation.Failure = GenerationEditPreparationFailure{
                code, entryIndex, relativePath, std::move(message)};
            return preparation;
        };

        if (!preview.WorkspaceValid)
        {
            return fail(
                GenerationEditPreparationErrorCode::InvalidWorkspace,
                std::nullopt, {},
                "The supplied preview does not have a valid workspace.");
        }
        if (preview.HasConflicts())
        {
            const auto conflict = std::find_if(
                preview.Entries.begin(), preview.Entries.end(), [](const auto& entry)
                {
                    return entry.Action == GenerationPreviewAction::Conflict;
                });
            return fail(
                GenerationEditPreparationErrorCode::BlockedPreview,
                conflict == preview.Entries.end()
                    ? std::nullopt
                    : std::optional(static_cast<std::size_t>(
                        std::distance(preview.Entries.begin(), conflict))),
                conflict == preview.Entries.end()
                    ? std::filesystem::path{} : conflict->RelativePath,
                "The supplied preview contains a blocking conflict.");
        }

        const auto& entries = plan.Entries();
        if (entries.empty())
        {
            return fail(
                GenerationEditPreparationErrorCode::EmptyBatch,
                std::nullopt, {}, "An edit batch must contain at least one file.");
        }
        if (preview.Entries.size() != entries.size())
        {
            return fail(
                GenerationEditPreparationErrorCode::EntryCountMismatch,
                std::nullopt, {},
                "Plan and preview entry counts do not match.");
        }

        const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        std::map<std::string, std::size_t> destinations;
        std::size_t retainedBytes = 0;
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            const auto& planned = entries[index];
            const auto& observed = preview.Entries[index];
            if (planned.Kind != Application::Generation::GenerationEntryKind::EditFile)
            {
                return fail(
                    GenerationEditPreparationErrorCode::UnsupportedOperation,
                    index, planned.RelativePath,
                    "Read-only edit preparation supports targeted edit operations only.");
            }
            if (planned.RelativePath != observed.RelativePath)
            {
                return fail(
                    GenerationEditPreparationErrorCode::EntryPathMismatch,
                    index, planned.RelativePath,
                    "Plan and preview paths do not match at the same entry index.");
            }
            if (observed.Action != GenerationPreviewAction::EditFileAction)
            {
                return fail(
                    GenerationEditPreparationErrorCode::EntryActionMismatch,
                    index, planned.RelativePath,
                    "The preview action does not correspond to a targeted edit.");
            }
            if (!IsSafeRelativePath(planned.RelativePath) ||
                planned.RelativePath != planned.RelativePath.lexically_normal())
            {
                return fail(
                    GenerationEditPreparationErrorCode::InvalidRelativePath,
                    index, planned.RelativePath,
                    "The targeted edit path is not a normalized safe relative path.");
            }

            const std::string destinationKey = PathKey(
                planned.RelativePath.lexically_normal());
            if (!destinations.emplace(destinationKey, index).second)
            {
                return fail(
                    GenerationEditPreparationErrorCode::DuplicateDestination,
                    index, planned.RelativePath,
                    "The edit batch contains a duplicate normalized destination.");
            }

            if ((observed.DestinationState != GenerationDestinationState::EmptyFile &&
                    observed.DestinationState != GenerationDestinationState::NonemptyFile) ||
                !observed.ExistingContent || !observed.ProposedContent)
            {
                return fail(
                    GenerationEditPreparationErrorCode::SnapshotUnavailable,
                    index, planned.RelativePath,
                    "The preview does not contain both original and proposed file bytes.");
            }

            const auto& original = *observed.ExistingContent;
            const std::string originalFingerprint = hasher.Compute(std::as_bytes(
                std::span(original.data(), original.size()))).ToHex();
            if (planned.ExpectedSourceFingerprint)
            {
                if (observed.ExpectedSourceFingerprint !=
                        planned.ExpectedSourceFingerprint ||
                    !observed.ObservedSourceFingerprint ||
                    *observed.ObservedSourceFingerprint != originalFingerprint ||
                    *observed.ObservedSourceFingerprint !=
                        *planned.ExpectedSourceFingerprint)
                {
                    return fail(
                        GenerationEditPreparationErrorCode::SourcePreconditionMismatch,
                        index, planned.RelativePath,
                        "The edit source precondition does not match the previewed raw bytes.");
                }
            }
            else if (observed.ExpectedSourceFingerprint ||
                observed.ObservedSourceFingerprint)
            {
                return fail(
                    GenerationEditPreparationErrorCode::SourcePreconditionMismatch,
                    index, planned.RelativePath,
                    "The preview contains source precondition data absent from the plan.");
            }

            const auto addRetainedBytes = [&](std::size_t byteCount)
            {
                if (byteCount > maxRetainedSnapshotBytes - retainedBytes)
                {
                    return false;
                }
                retainedBytes += byteCount;
                return true;
            };
            if (!addRetainedBytes(observed.ExistingContent->size()) ||
                !addRetainedBytes(observed.ProposedContent->size()))
            {
                return fail(
                    GenerationEditPreparationErrorCode::SnapshotByteLimitExceeded,
                    index, planned.RelativePath,
                    "The retained original and proposed snapshots exceed the configured byte limit.");
            }
        }

        preparation.Files.reserve(entries.size());
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            const auto& planned = entries[index];
            const auto& observed = preview.Entries[index];
            // Reconstruct the candidate from the supplied plan, rather than
            // trusting a structurally compatible preview's proposed bytes.
            std::string encodingCode;
            std::string encodingDetail;
            std::string candidate;
            GenerationPreviewEntry replay;
            if (planned.Edits.empty() ||
                !IsSupportedUtf8Text(*observed.ExistingContent,
                    encodingCode, encodingDetail) ||
                !ResolveEdits(planned, *observed.ExistingContent,
                    candidate, replay, maxRetainedSnapshotBytes) ||
                candidate != *observed.ProposedContent)
            {
                return fail(
                    replay.DiagnosticCode == "SNAPSHOT_BYTE_LIMIT_EXCEEDED"
                        ? GenerationEditPreparationErrorCode::SnapshotByteLimitExceeded
                        : GenerationEditPreparationErrorCode::EditContentMismatch,
                    index, planned.RelativePath,
                    "The proposed snapshot could not be reproduced from the planned edits within the byte budget.");
            }
            GenerationPreparedEditSnapshot snapshot;
            snapshot.RelativePath = planned.RelativePath;
            snapshot.OriginalContent = *observed.ExistingContent;
            snapshot.ProposedContent = std::move(candidate);
            snapshot.OriginalBlake3 = hasher.Compute(std::as_bytes(std::span(
                snapshot.OriginalContent.data(), snapshot.OriginalContent.size()))).ToHex();
            snapshot.ProposedBlake3 = hasher.Compute(std::as_bytes(std::span(
                snapshot.ProposedContent.data(), snapshot.ProposedContent.size()))).ToHex();
            preparation.Files.emplace_back(std::move(snapshot));
        }
        preparation.Ready = true;
        preparation.RetainedSnapshotBytes = retainedBytes;
        preparation.Failure.reset();
        return preparation;
    }

    GenerationEditBatchExecutionReport GenerationExecutor::ExecuteEditBatch(
        const Application::Generation::GenerationPlan& plan,
        const GenerationPreviewReport& preview,
        const std::filesystem::path& workspaceRoot,
        std::size_t maxRetainedSnapshotBytes,
        const EditBatchAuthorizationHandler& authorizeBatch,
        const CollisionHandler& authorizeEdit) const
    {
        GenerationEditBatchExecutionReport report;
        report.Steps.reserve(plan.Entries().size());
        for (const auto& entry : plan.Entries())
        {
            report.Steps.push_back({
                entry.RelativePath,
                GenerationEditBatchStepStatus::NotExecuted,
                {}, {}, false});
        }

        const auto failAt = [&report](
            std::size_t index,
            std::string code,
            std::string detail)
        {
            report.Stopped = true;
            report.DiagnosticCode = code;
            report.Detail = detail;
            if (index < report.Steps.size())
            {
                auto& step = report.Steps[index];
                step.Status = GenerationEditBatchStepStatus::Failed;
                step.DiagnosticCode = std::move(code);
                step.Detail = std::move(detail);
            }
            report.Partial = report.WorkspaceChanged && !report.Completed;
        };

        const auto failGlobally = [&report](std::string code, std::string detail)
        {
            report.Stopped = true;
            report.DiagnosticCode = std::move(code);
            report.Detail = std::move(detail);
            report.Partial = report.WorkspaceChanged && !report.Completed;
        };

        // Never accept caller-supplied readiness flags or fingerprints: rebuild
        // the owned snapshots from the plan declarations and observed preview.
        const auto preparation = PrepareEditBatch(
            plan, preview, maxRetainedSnapshotBytes);
        if (!preparation.Ready || preparation.Failure ||
            preparation.Files.size() != plan.Entries().size())
        {
            report.PreparationFailure = preparation.Failure;
            const auto code = preparation.Failure
                ? "EDIT_BATCH_PREPARATION_FAILED"
                : "EDIT_BATCH_PREPARATION_INVALID";
            const auto detail = preparation.Failure
                ? preparation.Failure->Message
                : "Edit batch preparation did not return a complete ready snapshot.";
            if (preparation.Failure && preparation.Failure->EntryIndex)
            {
                failAt(*preparation.Failure->EntryIndex, code, detail);
            }
            else
            {
                failGlobally(code, detail);
            }
            return report;
        }

        if (!authorizeBatch || !authorizeEdit)
        {
            failGlobally(
                "APPROVAL_REQUIRED",
                "Explicit batch and per-file approval callbacks are required.");
            return report;
        }

        std::error_code rootError;
        const auto rootStatus = std::filesystem::status(workspaceRoot, rootError);
        if (rootError || !std::filesystem::is_directory(rootStatus))
        {
            const std::string detail = rootError
                ? "Workspace root is unavailable: " + ErrorText(rootError)
                : "Workspace root is not a directory.";
            if (!report.Steps.empty())
            {
                failAt(0, "WORKSPACE_UNAVAILABLE", detail);
            }
            else
            {
                failGlobally("WORKSPACE_UNAVAILABLE", detail);
            }
            return report;
        }

        std::error_code canonicalError;
        const auto root = std::filesystem::canonical(workspaceRoot, canonicalError);
        if (canonicalError)
        {
            const std::string detail =
                "Cannot resolve workspace root: " + ErrorText(canonicalError);
            if (!report.Steps.empty())
            {
                failAt(0, "WORKSPACE_UNAVAILABLE", detail);
            }
            else
            {
                failGlobally("WORKSPACE_UNAVAILABLE", detail);
            }
            return report;
        }

        const auto verifySources = [&]()
        {
            for (std::size_t index = 0;
                index < preparation.Files.size(); ++index)
            {
                const auto& snapshot = preparation.Files[index];
                std::filesystem::path existing;
                std::string detail;
                std::string code;
                if (!LocateExistingFile(root, snapshot.RelativePath,
                        existing, detail, &code))
                {
                    failAt(index, code.empty()
                        ? "FILESYSTEM_ACCESS_FAILURE" : code, detail);
                    return false;
                }
                if (existing.empty())
                {
                    failAt(index, "STALE_ORIGINAL_CONTENT",
                        "The edit target disappeared after preview.");
                    return false;
                }

                std::error_code statusError;
                const auto status = std::filesystem::symlink_status(
                    existing, statusError);
                if (statusError)
                {
                    failAt(index, "FILESYSTEM_ACCESS_FAILURE",
                        "Cannot inspect edit target '" + existing.string() +
                            "': " + ErrorText(statusError));
                    return false;
                }
                const bool link = IsLinkOrReparsePoint(
                    existing, status, statusError);
                if (statusError || link || !std::filesystem::is_regular_file(status))
                {
                    failAt(index, statusError
                        ? "FILESYSTEM_ACCESS_FAILURE"
                        : (link ? "SYMLINK_OR_REPARSE_POINT"
                                : "DESTINATION_TYPE_CONFLICT"),
                        statusError
                            ? "Cannot inspect edit target '" + existing.string() +
                                "': " + ErrorText(statusError)
                            : "Edit target is not a regular file: '" +
                                existing.string() + "'.");
                    return false;
                }

                std::string current;
                if (!ReadFile(existing, current, detail))
                {
                    failAt(index, "FILESYSTEM_READ_FAILURE", detail);
                    return false;
                }
                if (current != snapshot.OriginalContent ||
                    current.size() != snapshot.OriginalContent.size())
                {
                    failAt(index, "STALE_ORIGINAL_CONTENT",
                        "The edit source changed after review; no stale snapshot was applied.");
                    return false;
                }
            }
            return true;
        };

        // First preflight every file before presenting any approval request.
        if (!verifySources())
        {
            return report;
        }

        bool batchApproved = false;
        try
        {
            batchApproved = authorizeBatch(root, preparation.Files);
        }
        catch (const std::exception& exception)
        {
            failGlobally("APPROVAL_CALLBACK_FAILURE",
                "Batch approval callback failed: " + std::string(exception.what()));
            return report;
        }
        catch (...)
        {
            failGlobally("APPROVAL_CALLBACK_FAILURE",
                "Batch approval callback failed.");
            return report;
        }
        if (!batchApproved)
        {
            failGlobally("BATCH_APPROVAL_DENIED",
                "The edit batch was not approved; no files were changed.");
            return report;
        }

        for (std::size_t index = 0;
            index < preparation.Files.size(); ++index)
        {
            const auto& snapshot = preparation.Files[index];
            CollisionDecision decision = CollisionDecision::Stop;
            try
            {
                decision = authorizeEdit(
                    snapshot.RelativePath,
                    snapshot.OriginalContent,
                    snapshot.ProposedContent);
            }
            catch (const std::exception& exception)
            {
                failAt(index, "APPROVAL_CALLBACK_FAILURE",
                    "Per-file approval callback failed: " +
                        std::string(exception.what()));
                return report;
            }
            catch (...)
            {
                failAt(index, "APPROVAL_CALLBACK_FAILURE",
                    "Per-file approval callback failed.");
                return report;
            }

            if (decision != CollisionDecision::Replace)
            {
                auto& step = report.Steps[index];
                step.DiagnosticCode = decision == CollisionDecision::Skip
                    ? "OPERATION_SKIPPED" : "APPROVAL_DENIED";
                step.Detail = decision == CollisionDecision::Skip
                    ? "The edit was skipped; the entire batch stopped before writes."
                    : "The edit was declined; the entire batch stopped before writes.";
                failGlobally(step.DiagnosticCode, step.Detail);
                return report;
            }
        }

        // Approval callbacks may take time or cause external changes. Check the
        // entire source set again before allowing the first replacement.
        if (!verifySources())
        {
            return report;
        }

        for (std::size_t index = 0;
            index < preparation.Files.size(); ++index)
        {
            const auto& snapshot = preparation.Files[index];
            Application::Generation::GenerationPlanEntry fileEntry;
            fileEntry.Kind = Application::Generation::GenerationEntryKind::File;
            fileEntry.RelativePath = snapshot.RelativePath;
            fileEntry.Content = snapshot.ProposedContent;

            const CollisionApproval approval{
                snapshot.OriginalContent, "STALE_ORIGINAL_CONTENT", true};
            bool skipped = false;
            bool stopRequested = false;
            bool changed = false;
            std::string detail;
            std::string code;
            const bool succeeded = ExecuteFile(
                root, fileEntry, authorizeEdit, &approval,
                skipped, stopRequested, detail, code, changed, true);
            auto& step = report.Steps[index];
            step.Changed = changed;
            report.WorkspaceChanged = report.WorkspaceChanged || changed;
            if (!succeeded || skipped)
            {
                failAt(index,
                    code.empty() ? "FILESYSTEM_WRITE_FAILURE" : code,
                    detail.empty()
                        ? "The guarded file replacement did not complete."
                        : detail);
                return report;
            }

            step.Status = GenerationEditBatchStepStatus::Completed;
        }

        report.Completed = true;
        report.Stopped = false;
        report.Partial = false;
        return report;
    }

    GenerationExecutionReport GenerationExecutor::Execute(
        const Application::Generation::GenerationPlan& plan,
        const std::filesystem::path& workspaceRoot,
        const CollisionHandler& onCollision,
        const FailureHandler& onFailure,
        const RemovalHandler& onRemoval,
        const GenerationPreviewReport* validatedPreview) const
    {
        GenerationExecutionReport report;
        std::error_code rootError;
        const auto rootStatus = std::filesystem::status(workspaceRoot, rootError);
        if (rootError || !std::filesystem::is_directory(rootStatus))
        {
            report.Stopped = true;
            report.Steps.push_back({
                {}, false, false,
                rootError
                    ? "Workspace root is unavailable: " + ErrorText(rootError)
                    : "Workspace root is not a directory."});
            return report;
        }

        std::error_code canonicalError;
        const auto root = std::filesystem::canonical(workspaceRoot, canonicalError);
        if (canonicalError)
        {
            report.Stopped = true;
            report.Steps.push_back({
                {}, false, false,
                "Cannot resolve workspace root: " + ErrorText(canonicalError)});
            return report;
        }

        GenerationPreviewReport localPreview;
        const GenerationPreviewReport* previewForExecution = validatedPreview;
        const bool planContainsEdits = std::any_of(
            plan.Entries().begin(), plan.Entries().end(), [](const auto& entry)
            {
                return entry.Kind ==
                    Application::Generation::GenerationEntryKind::EditFile;
            });
        if (planContainsEdits && previewForExecution == nullptr)
        {
            localPreview = Preview(plan, root);
            previewForExecution = &localPreview;
        }

        std::map<std::string, CollisionApproval> approvedReplacements;
        std::map<std::string, std::string> approvedRemovals;
        std::map<std::string, std::string> preflightSkips;
        const auto appendPreflightSkips = [&]()
        {
            for (const auto& skippedEntry : preflightSkips)
            {
                const auto entry = std::find_if(
                    plan.Entries().begin(), plan.Entries().end(),
                    [&skippedEntry](const auto& candidate)
                    {
                        return PathKey(candidate.RelativePath) == skippedEntry.first;
                    });
                if (entry != plan.Entries().end())
                {
                    report.Steps.push_back({
                        entry->RelativePath, false, true, skippedEntry.second,
                        "OPERATION_SKIPPED"});
                }
            }
        };

        // Resolve every existing-file collision before the first filesystem
        // mutation. A user who declines a later collision should not be left
        // with earlier directories created by the same command.
        for (std::size_t entryIndex = 0;
            entryIndex < plan.Entries().size(); ++entryIndex)
        {
            const auto& entry = plan.Entries()[entryIndex];
            if (entry.Kind == Application::Generation::GenerationEntryKind::Directory)
            {
                continue;
            }

            const bool editing =
                entry.Kind == Application::Generation::GenerationEntryKind::EditFile;
            const bool removing =
                entry.Kind == Application::Generation::GenerationEntryKind::RemoveFile;
            const std::string key = PathKey(entry.RelativePath);
            const GenerationPreviewEntry* expectedEditPreview =
                editing && previewForExecution != nullptr &&
                    entryIndex < previewForExecution->Entries.size()
                    ? &previewForExecution->Entries[entryIndex] : nullptr;
            if (editing && (expectedEditPreview == nullptr ||
                expectedEditPreview->Action != GenerationPreviewAction::EditFileAction ||
                !expectedEditPreview->ExistingContent ||
                !expectedEditPreview->ProposedContent))
            {
                report.Steps.push_back({
                    entry.RelativePath, false, false,
                    expectedEditPreview != nullptr
                        ? expectedEditPreview->Detail
                        : "No validated edit preview is available.",
                    expectedEditPreview != nullptr &&
                        !expectedEditPreview->DiagnosticCode.empty()
                        ? expectedEditPreview->DiagnosticCode
                        : "STALE_ORIGINAL_CONTENT"});
                report.Stopped = true;
                appendPreflightSkips();
                return report;
            }
            while (true)
            {
                std::filesystem::path existing;
                std::string errorMessage;
                if (!LocateExistingFile(root, entry.RelativePath, existing, errorMessage))
                {
                    const FailureDecision decision = onFailure
                        ? onFailure(entry.RelativePath, errorMessage)
                        : FailureDecision::Stop;
                    if (decision == FailureDecision::Retry)
                    {
                        continue;
                    }
                    if (decision == FailureDecision::Skip)
                    {
                        preflightSkips[key] = errorMessage;
                        break;
                    }
                    appendPreflightSkips();
                    report.Steps.push_back({
                        entry.RelativePath, false, false, errorMessage,
                        "FILESYSTEM_ACCESS_FAILURE"});
                    report.Stopped = true;
                    return report;
                }

                if (existing.empty())
                {
                    if (editing)
                    {
                        appendPreflightSkips();
                        report.Steps.push_back({
                            entry.RelativePath, false, false,
                            "Edit target disappeared after preview.",
                            "STALE_ORIGINAL_CONTENT"});
                        report.Stopped = true;
                        return report;
                    }
                    if (removing)
                    {
                        appendPreflightSkips();
                        report.Steps.push_back({
                            entry.RelativePath,
                            false,
                            false,
                            "File to remove does not exist; nothing was changed.",
                            "MISSING_REMOVAL_TARGET"});
                        report.Stopped = true;
                        return report;
                    }
                    break;
                }

                std::error_code statusError;
                const auto status = std::filesystem::symlink_status(existing, statusError);
                const bool reparsePoint = !statusError &&
                    IsLinkOrReparsePoint(existing, status, statusError);
                if (statusError || reparsePoint ||
                    !std::filesystem::is_regular_file(status))
                {
                    errorMessage = statusError
                        ? "Cannot inspect existing target '" + existing.string() +
                            "': " + ErrorText(statusError)
                        : "Existing target is not a regular file or is a link/reparse point: '" +
                            existing.string() + "'.";
                    const FailureDecision decision = onFailure
                        ? onFailure(entry.RelativePath, errorMessage)
                        : FailureDecision::Stop;
                    if (decision == FailureDecision::Retry)
                    {
                        continue;
                    }
                    if (decision == FailureDecision::Skip)
                    {
                        preflightSkips[key] = errorMessage;
                        break;
                    }
                    appendPreflightSkips();
                    report.Steps.push_back({
                        entry.RelativePath, false, false, errorMessage,
                        "DESTINATION_TYPE_CONFLICT"});
                    report.Stopped = true;
                    return report;
                }

                std::string existingContent;
                if (!ReadFile(existing, existingContent, errorMessage))
                {
                    const FailureDecision decision = onFailure
                        ? onFailure(entry.RelativePath, errorMessage)
                        : FailureDecision::Stop;
                    if (decision == FailureDecision::Retry)
                    {
                        continue;
                    }
                    if (decision == FailureDecision::Skip)
                    {
                        preflightSkips[key] = errorMessage;
                        break;
                    }
                    appendPreflightSkips();
                    report.Steps.push_back({
                        entry.RelativePath, false, false, errorMessage,
                        "FILESYSTEM_READ_FAILURE"});
                    report.Stopped = true;
                    return report;
                }

                std::string proposedContent =
                    entry.Content.value_or(std::string{});
                if (editing)
                {
                    if (!expectedEditPreview->ExistingContent ||
                        existingContent != *expectedEditPreview->ExistingContent)
                    {
                        appendPreflightSkips();
                        report.Steps.push_back({
                            entry.RelativePath, false, false,
                            "The original edit target changed after preview.",
                            "STALE_ORIGINAL_CONTENT"});
                        report.Stopped = true;
                        return report;
                    }
                    proposedContent = *expectedEditPreview->ProposedContent;
                }

                if (removing)
                {
                    const RemovalDecision decision = onRemoval
                        ? onRemoval(entry.RelativePath, existingContent)
                        : RemovalDecision::Stop;
                    if (decision == RemovalDecision::Skip)
                    {
                        preflightSkips[key] =
                            "Existing file kept after removal preview.";
                        break;
                    }
                    if (decision == RemovalDecision::Stop)
                    {
                        appendPreflightSkips();
                        report.Steps.push_back({
                            entry.RelativePath,
                            false,
                            false,
                            "File removal was declined by the user.",
                            "APPROVAL_DENIED"});
                        report.Stopped = true;
                        return report;
                    }

                    approvedRemovals.emplace(
                        key, std::move(existingContent));
                    break;
                }

                const CollisionDecision decision = onCollision
                    ? onCollision(
                        entry.RelativePath,
                        existingContent,
                        proposedContent)
                    : CollisionDecision::Stop;

                if (decision == CollisionDecision::Skip)
                {
                    preflightSkips[key] = "Existing file kept after preview.";
                    break;
                }
                if (decision == CollisionDecision::Stop)
                {
                    appendPreflightSkips();
                    report.Steps.push_back({
                        entry.RelativePath,
                        false,
                        false,
                        "File collision was declined by the user.",
                        "APPROVAL_DENIED"});
                    report.Stopped = true;
                    return report;
                }

                approvedReplacements.emplace(
                    key,
                    CollisionApproval{
                        std::move(existingContent),
                        editing ? "STALE_ORIGINAL_CONTENT"
                            : "DESTINATION_CHANGED_AFTER_PREVIEW"});
                break;
            }
        }

        for (std::size_t entryIndex = 0;
            entryIndex < plan.Entries().size(); ++entryIndex)
        {
            const auto& entry = plan.Entries()[entryIndex];
            const std::string key = PathKey(entry.RelativePath);
            if (const auto skippedEntry = preflightSkips.find(key);
                skippedEntry != preflightSkips.end())
            {
                report.Steps.push_back({
                    entry.RelativePath,
                    false,
                    true,
                    skippedEntry->second,
                    "OPERATION_SKIPPED"});
                continue;
            }

            while (true)
            {
                std::string errorMessage;
                bool succeeded = false;
                bool skipped = false;
                bool stopRequested = false;
                bool changed = false;
                std::string diagnosticCode;

                if (entry.Kind == Application::Generation::GenerationEntryKind::Directory)
                {
                    succeeded = ExecuteDirectory(root, entry.RelativePath,
                        errorMessage, changed, diagnosticCode);
                }
                else if (entry.Kind == Application::Generation::GenerationEntryKind::File ||
                    entry.Kind == Application::Generation::GenerationEntryKind::EditFile)
                {
                    const auto approval = approvedReplacements.find(key);
                    auto executableEntry = entry;
                    if (entry.Kind ==
                        Application::Generation::GenerationEntryKind::EditFile)
                    {
                        executableEntry.Kind =
                            Application::Generation::GenerationEntryKind::File;
                        executableEntry.Content =
                            previewForExecution->Entries[entryIndex].ProposedContent;
                    }
                    succeeded = ExecuteFile(
                        root,
                        executableEntry,
                        onCollision,
                        approval == approvedReplacements.end() ? nullptr : &approval->second,
                        skipped,
                        stopRequested,
                        errorMessage,
                        diagnosticCode,
                        changed);
                }
                else
                {
                    const auto approval = approvedRemovals.find(key);
                    if (approval == approvedRemovals.end())
                    {
                        stopRequested = true;
                        errorMessage =
                            "No removal preview approval was recorded; refusing to delete the file.";
                    }
                    else
                    {
                        succeeded = ExecuteRemoveFile(
                            root,
                            entry.RelativePath,
                            approval->second,
                            stopRequested,
                            errorMessage,
                            diagnosticCode,
                            changed);
                    }
                }

                if (succeeded)
                {
                    report.Steps.push_back({
                        entry.RelativePath, true, skipped, {}, {}, changed});
                    break;
                }

                if (stopRequested)
                {
                    report.Steps.push_back({
                        entry.RelativePath, false, false, errorMessage,
                        diagnosticCode.empty()
                            ? "FILESYSTEM_EXECUTION_FAILURE"
                            : diagnosticCode});
                    report.Stopped = true;
                    return report;
                }

                const FailureDecision decision = onFailure
                    ? onFailure(entry.RelativePath, errorMessage)
                    : FailureDecision::Stop;

                if (decision == FailureDecision::Retry)
                {
                    continue;
                }
                if (decision == FailureDecision::Skip)
                {
                    report.Steps.push_back({
                        entry.RelativePath, false, true, errorMessage,
                        "FILESYSTEM_EXECUTION_FAILURE"});
                    break;
                }

                report.Steps.push_back({
                    entry.RelativePath, false, false, errorMessage,
                    "FILESYSTEM_EXECUTION_FAILURE"});
                report.Stopped = true;
                return report;
            }
        }

        return report;
    }
}
