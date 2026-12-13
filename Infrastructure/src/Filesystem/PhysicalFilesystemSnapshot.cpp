#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include "PhysicalFilesystemSnapshotTestAccess.hpp"
#include "PhysicalFilesystemSnapshotInternal.hpp"

#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>

#include <BootstrapForge/Domain/Models/Resource.hpp>
#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
#include <BootstrapForge/Domain/Types/Name.hpp>
#include <BootstrapForge/Domain/Types/Path.hpp>
#include <BootstrapForge/Domain/Types/ResourceId.hpp>
#include <BootstrapForge/Domain/Values/FileContent.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <winternl.h>
#endif

namespace BootstrapForge::Infrastructure::Filesystem
{
    namespace
    {
        constexpr std::size_t HardMaxEntries = 16'384;
        constexpr std::size_t HardMaxDepth = 256;
        constexpr std::size_t HardMaxPathBytes = 4'096;
        constexpr std::size_t HardMaxRootPathBytes = 32'768;
        constexpr std::uint64_t HardMaxFileBytes = 48ull * 1024 * 1024;
        constexpr std::uint64_t HardMaxAggregateBytes = 256ull * 1024 * 1024;
        constexpr std::size_t HardMaxDiagnostics = 128;

        void AddDiagnostic(
            PhysicalFilesystemSnapshot& result,
            const PhysicalSnapshotLimits& limits,
            PhysicalSnapshotDiagnosticCode code,
            std::string relativePath = {})
        {
            if (result.Diagnostics.size() < std::min(limits.MaxDiagnostics, HardMaxDiagnostics))
            {
                result.Diagnostics.push_back({ code, std::move(relativePath) });
            }
            else
            {
                ++result.Metrics.DiagnosticsOmitted;
            }
        }

        void MarkIncomplete(
            PhysicalFilesystemSnapshot& result,
            const PhysicalSnapshotLimits& limits,
            PhysicalSnapshotDiagnosticCode code,
            std::string relativePath = {})
        {
            if (result.Status == PhysicalSnapshotStatus::Complete)
            {
                result.Status = PhysicalSnapshotStatus::Incomplete;
            }
            AddDiagnostic(result, limits, code, std::move(relativePath));
        }

        void MarkBlocked(
            PhysicalFilesystemSnapshot& result,
            const PhysicalSnapshotLimits& limits,
            PhysicalSnapshotDiagnosticCode code,
            std::string relativePath = {})
        {
            result.Status = PhysicalSnapshotStatus::Blocked;
            AddDiagnostic(result, limits, code, std::move(relativePath));
        }

        char FoldAscii(char value) noexcept
        {
            return value >= 'A' && value <= 'Z'
                ? static_cast<char>(value - 'A' + 'a') : value;
        }

        bool EqualAsciiInsensitive(std::string_view left, std::string_view right) noexcept
        {
            if (left.size() != right.size()) return false;
            for (std::size_t index = 0; index < left.size(); ++index)
                if (FoldAscii(left[index]) != FoldAscii(right[index])) return false;
            return true;
        }

        bool IsPathAncestorAsciiInsensitive(
            std::string_view ancestor, std::string_view descendant) noexcept
        {
            return descendant.size() > ancestor.size() &&
                descendant[ancestor.size()] == '/' &&
                EqualAsciiInsensitive(descendant.substr(0, ancestor.size()), ancestor);
        }

        bool IsReservedScopeComponent(std::string_view component) noexcept
        {
            constexpr std::string_view stagePrefix = ".bf-journal-stage-";
            return EqualAsciiInsensitive(component, ".git") ||
                EqualAsciiInsensitive(component, ".bootstrapforge") ||
                (component.size() >= 10 && EqualAsciiInsensitive(
                    component.substr(component.size() - 10), ".bfjournal")) ||
                (component.size() >= stagePrefix.size() &&
                    EqualAsciiInsensitive(component.substr(0, stagePrefix.size()), stagePrefix));
        }

        bool IsExplicitScopeExclusionValid(
            std::string_view path, std::size_t maximumBytes) noexcept
        {
            if (path.empty() || path.size() > maximumBytes || path.front() == '/' ||
                path.back() == '/') return false;
            std::size_t start = 0;
            while (start < path.size())
            {
                const std::size_t slash = path.find('/', start);
                const std::size_t end = slash == std::string_view::npos
                    ? path.size() : slash;
                const std::string_view component = path.substr(start, end - start);
                if (component.empty() || component == "." || component == ".." ||
                    component.back() == '.' || component.back() == ' ' ||
                    IsReservedScopeComponent(component)) return false;
                for (const unsigned char character : component)
                {
                    if (character < 0x21 || character > 0x7e || character == '\\' ||
                        character == ':' || character == '<' || character == '>' ||
                        character == '"' || character == '|' || character == '?' ||
                        character == '*') return false;
                }
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            return true;
        }

        bool ExplicitScopeExclusionsAreValid(
            const PhysicalSnapshotLimits& limits) noexcept
        {
            if (limits.ExplicitScopeExclusions.size() >
                PhysicalSnapshotMaxExplicitScopeExclusions) return false;
            for (std::size_t index = 0;
                index < limits.ExplicitScopeExclusions.size(); ++index)
            {
                const auto& path = limits.ExplicitScopeExclusions[index];
                if (!IsExplicitScopeExclusionValid(path, limits.MaxPathBytes)) return false;
                for (std::size_t prior = 0; prior < index; ++prior)
                {
                    const auto& previous = limits.ExplicitScopeExclusions[prior];
                    if (EqualAsciiInsensitive(previous, path) ||
                        IsPathAncestorAsciiInsensitive(previous, path) ||
                        IsPathAncestorAsciiInsensitive(path, previous)) return false;
                }
            }
            return true;
        }

        bool LimitsAreValid(const PhysicalSnapshotLimits& limits) noexcept
        {
            return limits.MaxEntries > 0 && limits.MaxEntries <= HardMaxEntries &&
                limits.MaxDepth > 0 && limits.MaxDepth <= HardMaxDepth &&
                limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
                limits.MaxFileBytes > 0 && limits.MaxFileBytes <= HardMaxFileBytes &&
                limits.MaxAggregateBytes > 0 &&
                limits.MaxAggregateBytes <= HardMaxAggregateBytes &&
                limits.MaxDiagnostics <= HardMaxDiagnostics &&
                ExplicitScopeExclusionsAreValid(limits);
        }

#ifdef _WIN32
        constexpr ULONG OpenReparsePoint = 0x00200000;
        constexpr ULONG OpenForBackupIntent = 0x00004000;
        constexpr NTSTATUS StatusObjectNameNotFound = static_cast<NTSTATUS>(0xC0000034L);
        constexpr NTSTATUS StatusObjectPathNotFound = static_cast<NTSTATUS>(0xC000003AL);

        class Handle final
        {
        public:
            Handle() = default;
            explicit Handle(HANDLE value) : m_value(value) {}
            ~Handle() { Reset(); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
            Handle(Handle&& other) noexcept : m_value(other.Release()) {}
            Handle& operator=(Handle&& other) noexcept
            {
                if (this != &other)
                {
                    Reset();
                    m_value = other.Release();
                }
                return *this;
            }
            [[nodiscard]] HANDLE Get() const noexcept { return m_value; }
            [[nodiscard]] bool Valid() const noexcept
            {
                return m_value != INVALID_HANDLE_VALUE && m_value != nullptr;
            }
            HANDLE Release() noexcept
            {
                const HANDLE value = m_value;
                m_value = INVALID_HANDLE_VALUE;
                return value;
            }
            void Reset(HANDLE value = INVALID_HANDLE_VALUE) noexcept
            {
                if (Valid()) CloseHandle(m_value);
                m_value = value;
            }
        private:
            HANDLE m_value = INVALID_HANDLE_VALUE;
        };

        struct FileIdentity final
        {
            ULONGLONG Volume = 0;
            std::array<std::byte, 16> Id{};
            bool operator==(const FileIdentity&) const = default;
            [[nodiscard]] std::string ToString() const
            {
                constexpr char hex[] = "0123456789abcdef";
                std::string value = "bf-win-fileid-v1:";
                for (int shift = 60; shift >= 0; shift -= 4)
                {
                    value.push_back(hex[(Volume >> shift) & 0xf]);
                }
                value.push_back(':');
                for (const auto byte : Id)
                {
                    const auto number = std::to_integer<unsigned int>(byte);
                    value.push_back(hex[(number >> 4) & 0xf]);
                    value.push_back(hex[number & 0xf]);
                }
                return value;
            }
        };

        struct EntrySignature final
        {
            std::wstring Name;
            DWORD Attributes = 0;
            std::uint64_t DirectoryFileId = 0;
            bool operator==(const EntrySignature& other) const
            {
                // Directory namespace identity; mutable file metadata is
                // checked through the retained source handles.
                return Name == other.Name && Attributes == other.Attributes &&
                    DirectoryFileId == other.DirectoryFileId;
            }
        };

        struct ScanNode final
        {
            std::wstring RelativeWide;
            std::string RelativeUtf8;
            std::wstring FinalPath;
            FileIdentity Identity;
            PhysicalSnapshotEvidence Evidence;
            FILE_BASIC_INFO InitialBasicInfo{};
            DWORD InitialLinkCount = 0;
            bool HasInitialBasicInfo = false;
            bool IsDirectory = false;
            bool Included = false;
            bool ProtectedMetadata = false;
            bool HasListing = false;
            std::vector<EntrySignature> Children;
        };

        struct RetainedFileRead final
        {
            Handle File;
            std::size_t NodeIndex = 0;
            std::uint64_t Size = 0;
            DWORD LinkCount = 0;
            FILE_BASIC_INFO BasicInfo{};
            std::wstring FinalPath;
        };

        using NtCreateFileFunction = NTSTATUS(NTAPI*)(
            PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK,
            PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);

        NtCreateFileFunction NtCreateFileEntry()
        {
            const HMODULE module = GetModuleHandleW(L"ntdll.dll");
            return module == nullptr ? nullptr :
                reinterpret_cast<NtCreateFileFunction>(GetProcAddress(module, "NtCreateFile"));
        }

        bool WideToUtf8(
            std::wstring_view value,
            std::string& output,
            std::size_t maximumBytes)
        {
            if (value.size() > static_cast<std::size_t>(INT_MAX)) return false;
            const int required = WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
            if (required < 0 || static_cast<std::size_t>(required) > maximumBytes) return false;
            output.resize(static_cast<std::size_t>(required));
            return required == 0 || WideCharToMultiByte(
                CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                static_cast<int>(value.size()), output.data(), required,
                nullptr, nullptr) == required;
        }

        bool FoldPath(std::wstring_view value, std::wstring& folded)
        {
            if (value.empty())
            {
                folded.clear();
                return true;
            }
            if (value.size() > static_cast<std::size_t>(INT_MAX)) return false;
            const int required = LCMapStringEx(
                LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value.data(),
                static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr, 0);
            if (required <= 0) return false;
            folded.resize(static_cast<std::size_t>(required));
            return LCMapStringEx(
                LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value.data(),
                static_cast<int>(value.size()), folded.data(), required,
                nullptr, nullptr, 0) == required;
        }

        bool EqualInsensitive(std::wstring_view left, std::wstring_view right)
        {
            if (left.size() > static_cast<std::size_t>(INT_MAX) ||
                right.size() > static_cast<std::size_t>(INT_MAX)) return false;
            return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
        }

        std::wstring JoinPath(std::wstring_view parent, std::wstring_view child)
        {
            std::wstring joined(parent);
            if (!joined.empty() && joined.back() != L'\\') joined.push_back(L'\\');
            joined.append(child);
            return joined;
        }

        bool IsSafeComponent(std::wstring_view name)
        {
            if (name.empty() || name == L"." || name == L".." ||
                name.back() == L'.' || name.back() == L' ' ||
                name.find(L'\\') != std::wstring_view::npos ||
                name.find(L'/') != std::wstring_view::npos ||
                name.find(L':') != std::wstring_view::npos)
            {
                return false;
            }
            for (wchar_t character : name)
            {
                if (character < 0x20 || (character >= 0x7f && character <= 0x9f))
                    return false;
            }
            const auto dot = name.find(L'.');
            std::wstring stem(name.substr(0, dot));
            while (!stem.empty() && (stem.back() == L' ' || stem.back() == L'.'))
                stem.pop_back();
            std::transform(stem.begin(), stem.end(), stem.begin(),
                [](wchar_t value)
                {
                    return value >= L'a' && value <= L'z'
                        ? static_cast<wchar_t>(value - L'a' + L'A') : value;
                });
            if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" ||
                stem == L"NUL" || stem == L"CONIN$" || stem == L"CONOUT$" ||
                stem == L"CLOCK$") return false;
            if (stem.size() == 4 &&
                (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0) &&
                stem[3] >= L'1' && stem[3] <= L'9') return false;
            return true;
        }

        bool IsStageArtifact(std::wstring_view name)
        {
            constexpr std::wstring_view prefix = L".bf-journal-stage-";
            if (name.size() <= prefix.size() + 1 + 1 + 4 ||
                !EqualInsensitive(name.substr(0, prefix.size()), prefix) ||
                !EqualInsensitive(name.substr(name.size() - 4), L".tmp")) return false;
            const std::size_t separator = name.find(L'-', prefix.size());
            if (separator == std::wstring_view::npos || separator == prefix.size() ||
                separator + 1 >= name.size() - 4) return false;
            for (std::size_t i = prefix.size(); i < separator; ++i)
                if (name[i] < L'0' || name[i] > L'9') return false;
            for (std::size_t i = separator + 1; i < name.size() - 4; ++i)
                if (name[i] < L'0' || name[i] > L'9') return false;
            return true;
        }

        bool IsJournalArtifact(std::wstring_view name)
        {
            constexpr std::wstring_view suffix = L".bfjournal";
            return name.size() >= suffix.size() &&
                EqualInsensitive(name.substr(name.size() - suffix.size()), suffix);
        }

        bool IsExcludedComponent(std::wstring_view name)
        {
            return EqualInsensitive(name, L".git") ||
                EqualInsensitive(name, L".bootstrapforge");
        }

        bool GetIdentity(HANDLE handle, FileIdentity& identity)
        {
            FILE_ID_INFO info{};
            if (!GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof(info)))
                return false;
            identity.Volume = info.VolumeSerialNumber;
            std::transform(std::begin(info.FileId.Identifier),
                std::end(info.FileId.Identifier), identity.Id.begin(),
                [](UCHAR byte) { return static_cast<std::byte>(byte); });
            return identity.Volume != 0 && std::any_of(
                identity.Id.begin(), identity.Id.end(),
                [](std::byte byte) { return byte != std::byte{0}; });
        }

        bool GetFinalPath(HANDLE handle, std::wstring& path)
        {
            std::vector<wchar_t> buffer(512);
            for (int attempt = 0; attempt < 8; ++attempt)
            {
                const DWORD length = GetFinalPathNameByHandleW(
                    handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                    FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
                if (length == 0) return false;
                if (length < buffer.size())
                {
                    path.assign(buffer.data(), length);
                    return true;
                }
                if (length >= 32'768) return false;
                buffer.resize(static_cast<std::size_t>(length) + 1);
            }
            return false;
        }

        bool CheckType(HANDLE handle, bool directory)
        {
            FILE_ATTRIBUTE_TAG_INFO tag{};
            FILE_STANDARD_INFO standard{};
            if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo,
                    &tag, sizeof(tag)) ||
                !GetFileInformationByHandleEx(handle, FileStandardInfo,
                    &standard, sizeof(standard)) ||
                (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                return false;
            return ((tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory &&
                (standard.Directory != FALSE) == directory;
        }

        NTSTATUS OpenRelative(
            HANDLE parent,
            std::wstring_view component,
            ACCESS_MASK access,
            ULONG share,
            Handle& output)
        {
            const auto create = NtCreateFileEntry();
            if (create == nullptr || !IsSafeComponent(component) ||
                component.size() > std::numeric_limits<USHORT>::max() / sizeof(wchar_t))
                return static_cast<NTSTATUS>(0xC000000DL);
            std::wstring nameStorage(component);
            UNICODE_STRING name{};
            name.Buffer = nameStorage.data();
            name.Length = static_cast<USHORT>(nameStorage.size() * sizeof(wchar_t));
            name.MaximumLength = name.Length;
            OBJECT_ATTRIBUTES attributes{};
            attributes.Length = sizeof(attributes);
            attributes.RootDirectory = parent;
            attributes.ObjectName = &name;
            attributes.Attributes = OBJ_CASE_INSENSITIVE;
            IO_STATUS_BLOCK io{};
            HANDLE child = INVALID_HANDLE_VALUE;
            const NTSTATUS status = create(
                &child, access, &attributes, &io, nullptr, FILE_ATTRIBUTE_NORMAL,
                share, FILE_OPEN, OpenReparsePoint | OpenForBackupIntent |
                    FILE_SYNCHRONOUS_IO_NONALERT,
                nullptr, 0);
            if (status >= 0) output.Reset(child);
            return status;
        }

        bool IsMissingStatus(NTSTATUS status)
        {
            return status == StatusObjectNameNotFound || status == StatusObjectPathNotFound;
        }

        bool IsDirectoryAttribute(DWORD attributes)
        {
            return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }

        bool IsReparseAttribute(DWORD attributes)
        {
            return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        }

        bool EntryLess(const EntrySignature& left, const EntrySignature& right)
        {
            const int insensitive = CompareStringOrdinal(
                left.Name.data(), static_cast<int>(left.Name.size()),
                right.Name.data(), static_cast<int>(right.Name.size()), TRUE);
            if (insensitive != CSTR_EQUAL) return insensitive == CSTR_LESS_THAN;
            return left.Name < right.Name;
        }

        bool EnumerateDirectory(
            HANDLE directory,
            std::size_t maximumEntries,
            std::vector<EntrySignature>& entries,
            bool* entryLimitExceeded = nullptr)
        {
            entries.clear();
            if (entryLimitExceeded != nullptr) *entryLimitExceeded = false;
            std::vector<std::byte> buffer(64 * 1024);
            bool restart = true;
            for (;;)
            {
                const FILE_INFO_BY_HANDLE_CLASS infoClass = restart
                    ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo;
                restart = false;
                if (!GetFileInformationByHandleEx(directory, infoClass,
                        buffer.data(), static_cast<DWORD>(buffer.size())))
                {
                    const DWORD error = GetLastError();
                    if (error == ERROR_NO_MORE_FILES) break;
                    return false;
                }
                std::size_t offset = 0;
                for (;;)
                {
                    if (offset > buffer.size() - offsetof(FILE_ID_BOTH_DIR_INFO, FileName))
                        return false;
                    const auto* record = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(
                        buffer.data() + offset);
                    const std::size_t header = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
                    const std::size_t nameBytes = record->FileNameLength;
                    if ((nameBytes % sizeof(wchar_t)) != 0 ||
                        nameBytes > buffer.size() - offset - header) return false;
                    EntrySignature entry;
                    entry.Name.assign(record->FileName,
                        record->FileNameLength / sizeof(wchar_t));
                    if (entry.Name != L"." && entry.Name != L"..")
                    {
                        entry.Attributes = record->FileAttributes;
                        entry.DirectoryFileId = static_cast<std::uint64_t>(record->FileId.QuadPart);
                        if (entries.size() >= maximumEntries)
                        {
                            if (entryLimitExceeded != nullptr) *entryLimitExceeded = true;
                            return false;
                        }
                        entries.push_back(std::move(entry));
                    }
                    const ULONG next = record->NextEntryOffset;
                    if (next == 0) break;
                    if (next < header || next > buffer.size() - offset) return false;
                    offset += next;
                }
            }
            std::sort(entries.begin(), entries.end(), EntryLess);
            return true;
        }

        bool SameDirectoryListing(
            const std::vector<EntrySignature>& expected,
            const std::vector<EntrySignature>& actual)
        {
            return expected == actual;
        }

        std::wstring FirstListingDifference(
            const std::vector<EntrySignature>& expected,
            const std::vector<EntrySignature>& actual)
        {
            const std::size_t common = std::min(expected.size(), actual.size());
            for (std::size_t index = 0; index < common; ++index)
            {
                if (!(expected[index] == actual[index]))
                {
                    return expected[index].Name == actual[index].Name
                        ? expected[index].Name
                        : actual[index].Name;
                }
            }
            if (expected.size() > common) return expected[common].Name;
            if (actual.size() > common) return actual[common].Name;
            return {};
        }

        bool EnumerateWithinBudget(
            HANDLE directory,
            std::size_t& remainingEntries,
            std::vector<EntrySignature>& entries)
        {
            if (remainingEntries == std::numeric_limits<std::size_t>::max()) return false;
            const std::size_t enumerationLimit = std::min(
                remainingEntries + 1, HardMaxEntries);
            if (!EnumerateDirectory(directory, enumerationLimit, entries) ||
                entries.size() > remainingEntries)
                return false;
            remainingEntries -= entries.size();
            return true;
        }

        std::wstring RelativeJoin(std::wstring_view parent, std::wstring_view child)
        {
            std::wstring path(parent);
            if (!path.empty()) path.push_back(L'\\');
            path.append(child);
            return path;
        }

        std::size_t RelativeDepth(std::wstring_view relative)
        {
            if (relative.empty()) return 0;
            return static_cast<std::size_t>(std::count(relative.begin(), relative.end(), L'\\')) + 1;
        }

        std::wstring ToLogicalSeparators(std::wstring value)
        {
            std::replace(value.begin(), value.end(), L'\\', L'/');
            return value;
        }

        bool ValidatePathLength(
            std::wstring_view relative,
            const PhysicalSnapshotLimits& limits,
            std::string& utf8)
        {
            if (relative.size() > limits.MaxPathBytes) return false;
            if (!WideToUtf8(relative, utf8, limits.MaxPathBytes)) return false;
            std::replace(utf8.begin(), utf8.end(), '\\', '/');
            return true;
        }

        bool IsDriveRootedPath(const std::filesystem::path& root)
        {
            if (!root.is_absolute() || root.has_root_directory() == false) return false;
            const std::wstring rootName = root.root_name().native();
            return rootName.size() == 2 && rootName[1] == L':' &&
                ((rootName[0] >= L'A' && rootName[0] <= L'Z') ||
                    (rootName[0] >= L'a' && rootName[0] <= L'z'));
        }

        bool GetBasicInfo(HANDLE handle, FILE_BASIC_INFO& info)
        {
            return GetFileInformationByHandleEx(handle, FileBasicInfo, &info, sizeof(info)) != FALSE;
        }

        bool GetFileSize(HANDLE handle, std::uint64_t& size, DWORD* linkCount = nullptr)
        {
            FILE_STANDARD_INFO info{};
            if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof(info)) ||
                info.EndOfFile.QuadPart < 0 || info.NumberOfLinks == 0) return false;
            size = static_cast<std::uint64_t>(info.EndOfFile.QuadPart);
            if (linkCount != nullptr) *linkCount = info.NumberOfLinks;
            return true;
        }

        PhysicalSnapshotExcludedKind ExcludedKind(DWORD attributes)
        {
            if (IsReparseAttribute(attributes))
                return PhysicalSnapshotExcludedKind::ReparsePoint;
            if (IsDirectoryAttribute(attributes))
                return PhysicalSnapshotExcludedKind::Directory;
            if ((attributes & FILE_ATTRIBUTE_DEVICE) != 0)
                return PhysicalSnapshotExcludedKind::Other;
            return PhysicalSnapshotExcludedKind::File;
        }

        void AddExcludedEvidence(
            PhysicalFilesystemSnapshot& result,
            const PhysicalSnapshotLimits& limits,
            std::string relativePath,
            PhysicalSnapshotExcludedKind kind,
            PhysicalSnapshotExclusionReason reason)
        {
            if (result.ExcludedEvidence.size() >= limits.MaxEntries)
            {
                MarkIncomplete(result, limits,
                    PhysicalSnapshotDiagnosticCode::EntryLimitExceeded,
                    std::move(relativePath));
                return;
            }
            result.ExcludedEvidence.push_back({
                std::move(relativePath), kind, reason});
        }

        void AccountFailedEnumeration(
            PhysicalFilesystemSnapshot& result,
            const PhysicalSnapshotLimits& limits,
            std::size_t returnedEntries,
            bool protectedMetadata)
        {
            const std::size_t remaining = result.Metrics.EntriesVisited >= limits.MaxEntries
                ? 0 : limits.MaxEntries - result.Metrics.EntriesVisited;
            const std::size_t accounted = std::min(returnedEntries, remaining);
            result.Metrics.EntriesVisited += accounted;
            if (protectedMetadata)
            {
                result.Metrics.ProtectedMetadataEntriesInspected += accounted;
                result.Metrics.EntriesExcluded += accounted;
            }
        }

        PhysicalFilesystemSnapshot RunWindowsScan(
            const std::filesystem::path& requestedRoot,
            const PhysicalSnapshotLimits& limits,
            const Detail::PhysicalSnapshotTestHooks* hooks,
            void* hookContext,
            std::wstring_view pinnedStageRelativePath = {},
            HANDLE pinnedStageHandle = nullptr,
            std::span<const Detail::PinnedDirectoryView> pinnedDirectories = {})
        {
            PhysicalFilesystemSnapshot result;
            result.Status = PhysicalSnapshotStatus::Complete;
            result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
            result.AppliedLimits = limits;
            std::vector<Domain::Models::Resource> resources;
            const auto finish = [&]()
            {
                std::sort(result.Evidence.begin(), result.Evidence.end(),
                    [](const auto& left, const auto& right)
                    {
                        return left.RelativePath < right.RelativePath;
                    });
                std::sort(result.ExcludedEvidence.begin(), result.ExcludedEvidence.end(),
                    [](const auto& left, const auto& right)
                    {
                        if (left.RelativePath != right.RelativePath)
                            return left.RelativePath < right.RelativePath;
                        if (left.Kind != right.Kind) return left.Kind < right.Kind;
                        return left.Reason < right.Reason;
                    });
                std::sort(resources.begin(), resources.end(),
                    [](const auto& left, const auto& right)
                    {
                        return left.Path().Value().native() < right.Path().Value().native();
                    });
                result.Model = Domain::Models::ArchitectureModel(std::move(resources), {});
                return std::move(result);
            };
            if (!LimitsAreValid(limits))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::InvalidLimits);
                return finish();
            }
            result.Diagnostics.reserve(limits.MaxDiagnostics);
            if (!IsDriveRootedPath(requestedRoot))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::InvalidRoot);
                return finish();
            }
            for (const auto& part : requestedRoot)
            {
                if (part == L"..")
                {
                    MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::UnsafePath);
                    return finish();
                }
            }

            const std::filesystem::path normalized = requestedRoot.lexically_normal();
            for (const auto& part : normalized.relative_path())
            {
                const std::wstring component = part.native();
                if (IsExcludedComponent(component) || IsJournalArtifact(component) ||
                    IsStageArtifact(component))
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    return finish();
                }
            }
            const std::filesystem::path volumeRoot =
                std::filesystem::path(normalized.root_name().native() + L"\\");
            if (GetDriveTypeW(volumeRoot.c_str()) != DRIVE_FIXED)
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::UnsupportedVolume);
                return finish();
            }

            const DWORD shareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
            const DWORD shareReadWrite = FILE_SHARE_READ | FILE_SHARE_WRITE;
            const auto findPinnedDirectory = [&](std::string_view relativePath)
                -> const Detail::PinnedDirectoryView*
            {
                for (const auto& view : pinnedDirectories)
                {
                    if (view.RelativePath == relativePath) return &view;
                }
                return nullptr;
            };
            Handle current(CreateFileW(
                volumeRoot.c_str(), FILE_LIST_DIRECTORY | FILE_TRAVERSE |
                    FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                shareAll, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!current.Valid() || !CheckType(current.Get(), true))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::RootUnavailable);
                return finish();
            }

            FileIdentity volumeIdentity;
            std::wstring currentFinal;
            if (!GetIdentity(current.Get(), volumeIdentity) ||
                !GetFinalPath(current.Get(), currentFinal))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::RootUnavailable);
                return finish();
            }
            for (const auto& part : normalized.relative_path())
            {
                const std::wstring component = part.native();
                if (!IsSafeComponent(component))
                {
                    MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::UnsafePath);
                    return finish();
                }
                Handle next;
                const NTSTATUS status = OpenRelative(
                    current.Get(), component,
                    FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                    shareAll, next);
                if (status < 0 || !CheckType(next.Get(), true))
                {
                    MarkBlocked(result, limits,
                        IsMissingStatus(status)
                            ? PhysicalSnapshotDiagnosticCode::RootUnavailable
                            : PhysicalSnapshotDiagnosticCode::InvalidRoot);
                    return finish();
                }
                FileIdentity identity;
                std::wstring finalPath;
                if (!GetIdentity(next.Get(), identity) || !GetFinalPath(next.Get(), finalPath) ||
                    !EqualInsensitive(finalPath, JoinPath(currentFinal, component)))
                {
                    MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::UnsafePath);
                    return finish();
                }
                current = std::move(next);
                currentFinal = std::move(finalPath);
            }

            std::string rootUtf8;
            if (!WideToUtf8(currentFinal, rootUtf8, HardMaxRootPathBytes))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::InvalidRoot);
                return finish();
            }
            FileIdentity rootIdentity;
            if (!GetIdentity(current.Get(), rootIdentity))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::RootUnavailable);
                return finish();
            }
            result.Root.CanonicalPath = rootUtf8;
            result.Root.PhysicalId = rootIdentity.ToString();

            FileIdentity pinnedStageIdentity;
            std::wstring pinnedStageFinalPath;
            std::uint64_t pinnedStageSize = 0;
            DWORD pinnedStageLinks = 0;
            FILE_BASIC_INFO pinnedStageBasic{};
            bool pinnedStageObserved = false;
            std::wstring_view pinnedStageParentRelativePath;
            std::string pinnedStageParentRelativeUtf8;
            if ((pinnedStageHandle == nullptr) != pinnedStageRelativePath.empty())
            {
                MarkBlocked(result, limits,
                    PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                return finish();
            }
            if (pinnedStageHandle != nullptr)
            {
                if (pinnedStageRelativePath.empty() ||
                    pinnedStageRelativePath.size() > limits.MaxPathBytes ||
                    pinnedStageRelativePath.front() == L'\\' ||
                    pinnedStageRelativePath.back() == L'\\')
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    return finish();
                }
                std::wstring expectedStagePath = currentFinal;
                std::size_t start = 0;
                std::size_t depth = 0;
                while (start < pinnedStageRelativePath.size())
                {
                    const std::size_t slash = pinnedStageRelativePath.find(L'\\', start);
                    const std::size_t end = slash == std::wstring_view::npos
                        ? pinnedStageRelativePath.size() : slash;
                    const std::wstring_view component = pinnedStageRelativePath.substr(
                        start, end - start);
                    if (!IsSafeComponent(component) ||
                        component.size() > limits.MaxPathBytes ||
                        ++depth > limits.MaxDepth)
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                        return finish();
                    }
                    expectedStagePath = JoinPath(expectedStagePath, component);
                    start = end + 1;
                }
                const std::size_t leafSeparator = pinnedStageRelativePath.find_last_of(L'\\');
                pinnedStageParentRelativePath = leafSeparator == std::wstring_view::npos
                    ? std::wstring_view{}
                    : pinnedStageRelativePath.substr(0, leafSeparator);
                if (!WideToUtf8(pinnedStageParentRelativePath,
                        pinnedStageParentRelativeUtf8, limits.MaxPathBytes))
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    return finish();
                }
                const auto leaf = leafSeparator == std::wstring_view::npos
                    ? pinnedStageRelativePath
                    : pinnedStageRelativePath.substr(leafSeparator + 1);
                FILE_ATTRIBUTE_TAG_INFO pinnedAttributes{};
                if (!IsStageArtifact(leaf) ||
                    !CheckType(pinnedStageHandle, false) ||
                    !GetFileInformationByHandleEx(pinnedStageHandle,
                        FileAttributeTagInfo, &pinnedAttributes, sizeof(pinnedAttributes)) ||
                    (pinnedAttributes.FileAttributes &
                        (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY |
                         FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
                         FILE_ATTRIBUTE_RECALL_ON_OPEN |
                         FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) != 0 ||
                    !GetIdentity(pinnedStageHandle, pinnedStageIdentity) ||
                    pinnedStageIdentity.Volume != rootIdentity.Volume ||
                    !GetFinalPath(pinnedStageHandle, pinnedStageFinalPath) ||
                    pinnedStageFinalPath != expectedStagePath ||
                    !GetFileSize(pinnedStageHandle, pinnedStageSize, &pinnedStageLinks) ||
                    pinnedStageLinks != 1 ||
                    !GetBasicInfo(pinnedStageHandle, pinnedStageBasic))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    return finish();
                }
            }
            if (pinnedStageHandle == nullptr)
            {
                if (!pinnedDirectories.empty())
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    return finish();
                }
            }
            else
            {
                const auto* rootPin = findPinnedDirectory({});
                const auto* journalPin = findPinnedDirectory(".bootstrapforge/journals");
                const auto* targetParentPin = findPinnedDirectory(
                    pinnedStageParentRelativeUtf8);
                if (rootPin == nullptr || rootPin->Handle == nullptr ||
                    journalPin == nullptr || journalPin->Handle == nullptr ||
                    !journalPin->AllowsConcurrentWrite || targetParentPin == nullptr ||
                    targetParentPin->Handle == nullptr ||
                    !targetParentPin->AllowsConcurrentWrite ||
                    rootPin->AllowsConcurrentWrite != pinnedStageParentRelativeUtf8.empty())
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    return finish();
                }
                for (std::size_t index = 0; index < pinnedDirectories.size(); ++index)
                {
                    const auto& view = pinnedDirectories[index];
                    if (view.Handle == nullptr || view.RelativePath.size() > limits.MaxPathBytes ||
                        (view.RelativePath.size() != 0 &&
                            (view.RelativePath.front() == '/' || view.RelativePath.back() == '/' ||
                             view.RelativePath.find('\\') != std::string_view::npos)) ||
                        (view.AllowsConcurrentWrite &&
                            view.RelativePath != pinnedStageParentRelativeUtf8 &&
                            view.RelativePath != ".bootstrapforge/journals"))
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                        return finish();
                    }
                    for (std::size_t prior = 0; prior < index; ++prior)
                    {
                        if (pinnedDirectories[prior].RelativePath == view.RelativePath)
                        {
                            MarkBlocked(result, limits,
                                PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath);
                            return finish();
                        }
                    }
                }
                const auto rootPinHandle = static_cast<HANDLE>(rootPin->Handle);
                FileIdentity pinnedRootIdentity;
                std::wstring pinnedRootPath;
                if (!CheckType(rootPinHandle, true) ||
                    !GetIdentity(rootPinHandle, pinnedRootIdentity) ||
                    !(pinnedRootIdentity == rootIdentity) ||
                    !GetFinalPath(rootPinHandle, pinnedRootPath) ||
                    pinnedRootPath != currentFinal)
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::IdentityChanged);
                    return finish();
                }
            }

            std::vector<ScanNode> nodes;
            nodes.reserve(std::min<std::size_t>(limits.MaxEntries + 1, 4096));
            ScanNode rootNode;
            rootNode.FinalPath = currentFinal;
            rootNode.Identity = rootIdentity;
            rootNode.IsDirectory = true;
            rootNode.Included = false;
            rootNode.HasListing = true;
            nodes.push_back(std::move(rootNode));

            struct DirectoryFrame final
            {
                std::size_t NodeIndex = 0;
                Handle Directory;
                std::size_t Depth = 0;
            };

            HANDLE duplicate = INVALID_HANDLE_VALUE;
            if (!DuplicateHandle(GetCurrentProcess(), current.Get(), GetCurrentProcess(),
                    &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
            {
                MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::RootUnavailable);
                return finish();
            }
            std::vector<DirectoryFrame> frames;
            frames.push_back({ 0, Handle(duplicate), 0 });
            std::vector<std::wstring> bootstrapDirectories;
            std::map<std::wstring, std::size_t> nodeByFoldedPath;
            std::set<std::string> physicalIds;
            std::set<std::string> protectedPhysicalIds;
            std::set<std::wstring> normalizedPaths;
            std::vector<Handle> protectedFileLocks;
            std::vector<bool> explicitScopeMatched(
                limits.ExplicitScopeExclusions.size(), false);

            const auto failEntryCap = [&]()
            {
                MarkIncomplete(result, limits, PhysicalSnapshotDiagnosticCode::EntryLimitExceeded);
            };

            while (!frames.empty() && result.Status == PhysicalSnapshotStatus::Complete)
            {
                DirectoryFrame frame = std::move(frames.back());
                frames.pop_back();
                if (frame.Depth > limits.MaxDepth)
                {
                    MarkIncomplete(result, limits, PhysicalSnapshotDiagnosticCode::DepthLimitExceeded,
                        nodes[frame.NodeIndex].RelativeUtf8);
                    break;
                }
                std::vector<EntrySignature> entries;
                const std::size_t remainingEntries = limits.MaxEntries -
                    result.Metrics.EntriesVisited;
                const std::size_t enumerationLimit = std::min(
                    limits.MaxEntries, remainingEntries + 1);
                bool entryLimitExceeded = false;
                const bool enumerated = EnumerateDirectory(
                    frame.Directory.Get(), enumerationLimit, entries, &entryLimitExceeded);
                if (!enumerated || entries.size() > remainingEntries)
                {
                    AccountFailedEnumeration(result, limits, entries.size(), false);
                    MarkIncomplete(result, limits,
                        entryLimitExceeded || entries.size() > remainingEntries
                            ? PhysicalSnapshotDiagnosticCode::EntryLimitExceeded
                            : PhysicalSnapshotDiagnosticCode::EnumerationFailed,
                        nodes[frame.NodeIndex].RelativeUtf8);
                    break;
                }
                nodes[frame.NodeIndex].Children = entries;
                std::vector<DirectoryFrame> childFrames;
                for (const auto& entry : entries)
                {
                    if (result.Metrics.EntriesVisited >= limits.MaxEntries)
                    {
                        failEntryCap();
                        break;
                    }
                    ++result.Metrics.EntriesVisited;
                    if (!IsSafeComponent(entry.Name))
                    {
                        MarkBlocked(result, limits, PhysicalSnapshotDiagnosticCode::UnsafePath,
                            nodes[frame.NodeIndex].RelativeUtf8);
                        break;
                    }
                    const std::wstring relativeWide = RelativeJoin(
                        nodes[frame.NodeIndex].RelativeWide, entry.Name);
                    std::string relativeUtf8;
                    if (!ValidatePathLength(relativeWide, limits, relativeUtf8))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::PathLimitExceeded,
                            nodes[frame.NodeIndex].RelativeUtf8);
                        break;
                    }
                    if (frame.Depth + 1 > limits.MaxDepth)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::DepthLimitExceeded,
                            relativeUtf8);
                        break;
                    }
                    std::size_t explicitScopeIndex = limits.ExplicitScopeExclusions.size();
                    for (std::size_t scopeIndex = 0;
                        scopeIndex < limits.ExplicitScopeExclusions.size(); ++scopeIndex)
                    {
                        if (EqualAsciiInsensitive(
                            relativeUtf8, limits.ExplicitScopeExclusions[scopeIndex]))
                        {
                            explicitScopeIndex = scopeIndex;
                            explicitScopeMatched[scopeIndex] = true;
                            break;
                        }
                    }
                    if (IsExcludedComponent(entry.Name))
                    {
                        ++result.Metrics.EntriesExcluded;
                        const bool isBootstrapForge =
                            EqualInsensitive(entry.Name, L".bootstrapforge");
                        AddExcludedEvidence(result, limits, relativeUtf8,
                            ExcludedKind(entry.Attributes), isBootstrapForge
                                ? PhysicalSnapshotExclusionReason::InternalMetadata
                                : PhysicalSnapshotExclusionReason::VersionControl);
                        if (result.Status != PhysicalSnapshotStatus::Complete) break;
                        if (isBootstrapForge)
                        {
                            if (IsReparseAttribute(entry.Attributes))
                            {
                                MarkIncomplete(result, limits,
                                    PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable,
                                    relativeUtf8);
                                break;
                            }
                            if (IsDirectoryAttribute(entry.Attributes))
                            {
                                if (frame.Depth + 1 > limits.MaxDepth)
                                {
                                    MarkIncomplete(result, limits,
                                        PhysicalSnapshotDiagnosticCode::DepthLimitExceeded,
                                        relativeUtf8);
                                    break;
                                }
                                bootstrapDirectories.push_back(relativeWide);
                            }
                        }
                        continue;
                    }
                    if (explicitScopeIndex < limits.ExplicitScopeExclusions.size() &&
                        !IsReparseAttribute(entry.Attributes))
                    {
                        ++result.Metrics.EntriesExcluded;
                        AddExcludedEvidence(result, limits, relativeUtf8,
                            ExcludedKind(entry.Attributes),
                            PhysicalSnapshotExclusionReason::ConfiguredScope);
                        if (result.Status != PhysicalSnapshotStatus::Complete) break;
                        continue;
                    }
                    if (IsReparseAttribute(entry.Attributes))
                    {
                        ++result.Metrics.EntriesExcluded;
                        AddExcludedEvidence(result, limits, relativeUtf8,
                            PhysicalSnapshotExcludedKind::ReparsePoint,
                            PhysicalSnapshotExclusionReason::ReparsePoint);
                        if (result.Status != PhysicalSnapshotStatus::Complete) break;
                        AddDiagnostic(result, limits,
                            PhysicalSnapshotDiagnosticCode::ReparsePointExcluded,
                            relativeUtf8);
                        continue;
                    }
                    if ((entry.Attributes & FILE_ATTRIBUTE_DEVICE) != 0 ||
                        (entry.Attributes & FILE_ATTRIBUTE_OFFLINE) != 0 ||
                        (entry.Attributes & FILE_ATTRIBUTE_RECALL_ON_OPEN) != 0 ||
                        (entry.Attributes & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::UnsupportedEntryKind,
                            relativeUtf8);
                        break;
                    }

                    const bool directory = IsDirectoryAttribute(entry.Attributes);
                    const bool protectedName = IsJournalArtifact(entry.Name) ||
                        IsStageArtifact(entry.Name);
                    const bool pinnedStageEntry = pinnedStageHandle != nullptr &&
                        relativeWide == pinnedStageRelativePath;
                    Handle child;
                    const ACCESS_MASK access = directory
                        ? FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE
                        : protectedName
                            ? FILE_READ_ATTRIBUTES | SYNCHRONIZE
                            : FILE_READ_ATTRIBUTES | FILE_READ_DATA | SYNCHRONIZE;
                    const NTSTATUS openStatus = OpenRelative(
                        frame.Directory.Get(), entry.Name, access,
                        protectedName && !pinnedStageEntry ? FILE_SHARE_READ : shareAll, child);
                    if (openStatus < 0)
                    {
                        MarkIncomplete(result, limits,
                            IsMissingStatus(openStatus)
                                ? PhysicalSnapshotDiagnosticCode::IdentityChanged
                                : PhysicalSnapshotDiagnosticCode::EnumerationFailed,
                            relativeUtf8);
                        break;
                    }
                    if (!CheckType(child.Get(), directory))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged, relativeUtf8);
                        break;
                    }
                    FileIdentity identity;
                    std::wstring finalPath;
                    if (!GetIdentity(child.Get(), identity) || !GetFinalPath(child.Get(), finalPath) ||
                        !EqualInsensitive(finalPath, JoinPath(nodes[frame.NodeIndex].FinalPath,
                            entry.Name)))
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::UnsafePath, relativeUtf8);
                        break;
                    }
                    if (protectedName)
                    {
                        if (pinnedStageEntry)
                        {
                            std::uint64_t pinnedEntrySize = 0;
                            DWORD pinnedEntryLinks = 0;
                            FILE_BASIC_INFO pinnedEntryBasic{};
                            FileIdentity pinnedEntryIdentity;
                            if (directory || !(identity == pinnedStageIdentity) ||
                                finalPath != pinnedStageFinalPath ||
                                !GetFileSize(child.Get(), pinnedEntrySize, &pinnedEntryLinks) ||
                                pinnedEntrySize != pinnedStageSize || pinnedEntryLinks != 1 ||
                                !GetBasicInfo(child.Get(), pinnedEntryBasic) ||
                                pinnedEntryBasic.LastWriteTime.QuadPart !=
                                    pinnedStageBasic.LastWriteTime.QuadPart ||
                                pinnedEntryBasic.ChangeTime.QuadPart !=
                                    pinnedStageBasic.ChangeTime.QuadPart)
                            {
                                MarkIncomplete(result, limits,
                                    PhysicalSnapshotDiagnosticCode::IdentityChanged,
                                    relativeUtf8);
                                break;
                            }
                            if (pinnedStageObserved)
                            {
                                MarkBlocked(result, limits,
                                    PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath,
                                    relativeUtf8);
                                break;
                            }
                            pinnedStageObserved = true;
                        }
                        ++result.Metrics.EntriesExcluded;
                        AddExcludedEvidence(result, limits, relativeUtf8,
                            directory ? PhysicalSnapshotExcludedKind::Directory
                                : PhysicalSnapshotExcludedKind::File,
                            PhysicalSnapshotExclusionReason::RecoveryArtifact);
                        if (result.Status != PhysicalSnapshotStatus::Complete) break;
                        protectedPhysicalIds.insert(identity.ToString());
                        protectedFileLocks.push_back(std::move(child));
                        continue;
                    }

                    std::wstring foldedPath;
                    if (!FoldPath(relativeWide, foldedPath))
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::UnsafePath, relativeUtf8);
                        break;
                    }
                    if (!normalizedPaths.insert(foldedPath).second)
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath,
                            relativeUtf8);
                        break;
                    }
                    const std::string identityText = identity.ToString();
                    if (!physicalIds.insert(identityText).second)
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::DuplicatePhysicalIdentity,
                            relativeUtf8);
                        break;
                    }

                    std::uint64_t rawSize = 0;
                    DWORD linkCount = 0;
                    FILE_BASIC_INFO initialBasicInfo{};
                    if (!directory && (!GetFileSize(child.Get(), rawSize, &linkCount) ||
                            !GetBasicInfo(child.Get(), initialBasicInfo)))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::ReadFailed, relativeUtf8);
                        break;
                    }
                    ScanNode node;
                    node.RelativeWide = relativeWide;
                    node.RelativeUtf8 = relativeUtf8;
                    node.FinalPath = finalPath;
                    node.Identity = identity;
                    node.InitialBasicInfo = initialBasicInfo;
                    node.InitialLinkCount = linkCount;
                    node.HasInitialBasicInfo = !directory;
                    node.IsDirectory = directory;
                    node.Included = true;
                    node.HasListing = directory;
                    node.Evidence.RelativePath = relativeUtf8;
                    node.Evidence.Kind = directory
                        ? Domain::Models::ResourceKind::Directory
                        : Domain::Models::ResourceKind::File;
                    node.Evidence.RawSizeBytes = rawSize;
                    node.Evidence.PhysicalId = identityText;
                    const std::size_t nodeIndex = nodes.size();
                    nodes.push_back(std::move(node));
                    nodeByFoldedPath.emplace(std::move(foldedPath), nodeIndex);
                    if (directory)
                    {
                        if (frame.Depth + 1 > limits.MaxDepth)
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::DepthLimitExceeded,
                                relativeUtf8);
                            break;
                        }
                        childFrames.push_back({ nodeIndex, std::move(child), frame.Depth + 1 });
                    }
                }
                for (auto it = childFrames.rbegin(); it != childFrames.rend(); ++it)
                    frames.push_back(std::move(*it));
            }

            // Metadata-only pass over every conventional .bootstrapforge/journals tree.
            // Journal bytes are never opened for reading or hashed.
            for (const auto& baseRelative : bootstrapDirectories)
            {
                if (result.Status != PhysicalSnapshotStatus::Complete) break;
                std::vector<Handle> chain;
                std::vector<std::wstring> parts;
                std::wstring pathPart;
                std::size_t start = 0;
                while (start < baseRelative.size())
                {
                    const std::size_t slash = baseRelative.find(L'\\', start);
                    const std::size_t end = slash == std::wstring::npos
                        ? baseRelative.size() : slash;
                    parts.emplace_back(baseRelative.substr(start, end - start));
                    start = end + 1;
                }
                HANDLE parent = current.Get();
                std::wstring expectedPath = currentFinal;
                bool openOk = true;
                for (const auto& component : parts)
                {
                    Handle next;
                    const NTSTATUS status = OpenRelative(
                        parent, component,
                        FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        shareAll, next);
                    if (status < 0 || !CheckType(next.Get(), true))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable,
                            baseRelative.empty() ? std::string{} : nodes[0].RelativeUtf8);
                        openOk = false;
                        break;
                    }
                    expectedPath = JoinPath(expectedPath, component);
                    FileIdentity identity;
                    std::wstring finalPath;
                    if (!GetIdentity(next.Get(), identity) || !GetFinalPath(next.Get(), finalPath) ||
                        !EqualInsensitive(finalPath, expectedPath))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                        openOk = false;
                        break;
                    }
                    pathPart = pathPart.empty()
                        ? component : RelativeJoin(pathPart, component);
                    std::wstring foldedBase;
                    if (!FoldPath(pathPart, foldedBase))
                    {
                        MarkBlocked(result, limits,
                            PhysicalSnapshotDiagnosticCode::UnsafePath);
                        openOk = false;
                        break;
                    }
                    const auto existing = nodeByFoldedPath.find(foldedBase);
                    if (existing != nodeByFoldedPath.end())
                    {
                        if (!(nodes[existing->second].Identity == identity))
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::IdentityChanged,
                                "<bootstrap-directory-identity>");
                            openOk = false;
                            break;
                        }
                    }
                    else
                    {
                        ScanNode metadataDirectory;
                        metadataDirectory.RelativeWide = pathPart;
                        if (!WideToUtf8(pathPart, metadataDirectory.RelativeUtf8,
                                limits.MaxPathBytes))
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::PathLimitExceeded);
                            openOk = false;
                            break;
                        }
                        metadataDirectory.FinalPath = finalPath;
                        metadataDirectory.Identity = identity;
                        metadataDirectory.IsDirectory = true;
                        metadataDirectory.ProtectedMetadata = true;
                        const std::size_t index = nodes.size();
                        nodes.push_back(std::move(metadataDirectory));
                        nodeByFoldedPath.emplace(std::move(foldedBase), index);
                    }
                    chain.push_back(std::move(next));
                    parent = chain.back().Get();
                }
                if (!openOk) continue;

                std::wstring foldedBase;
                (void)FoldPath(baseRelative, foldedBase);
                const auto baseNode = nodeByFoldedPath.find(foldedBase);
                std::vector<EntrySignature> baseEntries;
                const std::size_t baseRemainingEntries = limits.MaxEntries -
                    result.Metrics.EntriesVisited;
                const std::size_t baseEnumerationLimit = std::min(
                    limits.MaxEntries, baseRemainingEntries + 1);
                bool baseEntryLimitExceeded = false;
                const bool baseEnumerated = baseNode != nodeByFoldedPath.end() &&
                    EnumerateDirectory(chain.back().Get(), baseEnumerationLimit,
                        baseEntries, &baseEntryLimitExceeded);
                if (!baseEnumerated || baseEntries.size() > baseRemainingEntries)
                {
                    AccountFailedEnumeration(result, limits, baseEntries.size(), true);
                    MarkIncomplete(result, limits,
                        baseEntryLimitExceeded || baseEntries.size() > baseRemainingEntries
                            ? PhysicalSnapshotDiagnosticCode::EntryLimitExceeded
                            : PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable,
                        baseRelative.empty() ? std::string{} : nodes[0].RelativeUtf8);
                    continue;
                }
                nodes[baseNode->second].Children = baseEntries;
                nodes[baseNode->second].HasListing = true;
                bool baseWithinLimit = true;
                std::wstring journalComponent;
                for (const auto& internalEntry : baseEntries)
                {
                    if (result.Metrics.EntriesVisited >= limits.MaxEntries)
                    {
                        failEntryCap();
                        baseWithinLimit = false;
                        break;
                    }
                    ++result.Metrics.EntriesVisited;
                    ++result.Metrics.ProtectedMetadataEntriesInspected;
                    ++result.Metrics.EntriesExcluded;
                    if (!IsSafeComponent(internalEntry.Name))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable,
                            nodes[baseNode->second].RelativeUtf8);
                        baseWithinLimit = false;
                        break;
                    }
                    const std::wstring internalRelative = RelativeJoin(
                        baseRelative, internalEntry.Name);
                    std::string internalRelativeUtf8;
                    if (!ValidatePathLength(internalRelative, limits, internalRelativeUtf8) ||
                        RelativeDepth(internalRelative) > limits.MaxDepth)
                    {
                        MarkIncomplete(result, limits,
                            RelativeDepth(internalRelative) > limits.MaxDepth
                                ? PhysicalSnapshotDiagnosticCode::DepthLimitExceeded
                                : PhysicalSnapshotDiagnosticCode::PathLimitExceeded,
                            nodes[baseNode->second].RelativeUtf8);
                        baseWithinLimit = false;
                        break;
                    }
                    AddExcludedEvidence(result, limits, std::move(internalRelativeUtf8),
                        ExcludedKind(internalEntry.Attributes),
                        EqualInsensitive(internalEntry.Name, L"journals")
                            ? PhysicalSnapshotExclusionReason::RecoveryArtifact
                            : PhysicalSnapshotExclusionReason::InternalMetadata);
                    if (EqualInsensitive(internalEntry.Name, L"journals"))
                    {
                        if (!journalComponent.empty())
                        {
                            MarkBlocked(result, limits,
                                PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath,
                                nodes[baseNode->second].RelativeUtf8);
                            baseWithinLimit = false;
                            break;
                        }
                        journalComponent = internalEntry.Name;
                    }
                    if (result.Status != PhysicalSnapshotStatus::Complete)
                    {
                        baseWithinLimit = false;
                        break;
                    }
                }
                if (!baseWithinLimit) continue;
                if (journalComponent.empty()) continue;

                ScanNode journalNode;
                journalNode.RelativeWide = RelativeJoin(pathPart, journalComponent);
                std::string journalRelativeUtf8;
                if (!ValidatePathLength(journalNode.RelativeWide, limits,
                        journalRelativeUtf8) ||
                    RelativeDepth(journalNode.RelativeWide) > limits.MaxDepth)
                {
                    MarkIncomplete(result, limits,
                        RelativeDepth(journalNode.RelativeWide) > limits.MaxDepth
                            ? PhysicalSnapshotDiagnosticCode::DepthLimitExceeded
                            : PhysicalSnapshotDiagnosticCode::PathLimitExceeded);
                    continue;
                }

                const bool privatePinnedJournalDirectory = pinnedStageHandle != nullptr &&
                    journalRelativeUtf8 == ".bootstrapforge/journals";
                const auto* pinnedJournalDirectory = privatePinnedJournalDirectory
                    ? findPinnedDirectory(journalRelativeUtf8) : nullptr;
                if (privatePinnedJournalDirectory &&
                    (pinnedJournalDirectory == nullptr ||
                        !pinnedJournalDirectory->AllowsConcurrentWrite))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable,
                        journalRelativeUtf8);
                    continue;
                }
                Handle journalDirectory;
                const NTSTATUS journalStatus = OpenRelative(
                    chain.back().Get(), journalComponent,
                    FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                    privatePinnedJournalDirectory ? shareReadWrite : shareAll,
                    journalDirectory);
                if (IsMissingStatus(journalStatus)) continue;
                if (journalStatus < 0 || !CheckType(journalDirectory.Get(), true))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    continue;
                }
                std::wstring journalFinal;
                FileIdentity journalIdentity;
                if (!GetIdentity(journalDirectory.Get(), journalIdentity) ||
                    !GetFinalPath(journalDirectory.Get(), journalFinal) ||
                    !EqualInsensitive(journalFinal, JoinPath(expectedPath, journalComponent)) ||
                    (privatePinnedJournalDirectory &&
                        (pinnedJournalDirectory->Handle == nullptr ||
                            !CheckType(static_cast<HANDLE>(pinnedJournalDirectory->Handle), true) ||
                            [&]()
                            {
                                FileIdentity pinnedIdentity;
                                std::wstring pinnedPath;
                                return !GetIdentity(
                                           static_cast<HANDLE>(pinnedJournalDirectory->Handle),
                                           pinnedIdentity) || pinnedIdentity != journalIdentity ||
                                    !GetFinalPath(
                                           static_cast<HANDLE>(pinnedJournalDirectory->Handle),
                                           pinnedPath) || pinnedPath != journalFinal;
                            }())))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    continue;
                }
                journalNode.RelativeUtf8 = std::move(journalRelativeUtf8);
                journalNode.FinalPath = journalFinal;
                journalNode.Identity = journalIdentity;
                journalNode.IsDirectory = true;
                journalNode.ProtectedMetadata = true;
                journalNode.HasListing = true;
                const std::size_t journalNodeIndex = nodes.size();
                nodes.push_back(std::move(journalNode));
                std::wstring foldedJournal;
                if (!FoldPath(nodes.back().RelativeWide, foldedJournal) ||
                    !nodeByFoldedPath.emplace(std::move(foldedJournal), journalNodeIndex).second)
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath);
                    continue;
                }

                std::vector<DirectoryFrame> journalFrames;
                HANDLE journalDup = INVALID_HANDLE_VALUE;
                if (!DuplicateHandle(GetCurrentProcess(), journalDirectory.Get(),
                        GetCurrentProcess(), &journalDup, 0, FALSE, DUPLICATE_SAME_ACCESS))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                    continue;
                }
                journalFrames.push_back({ journalNodeIndex, Handle(journalDup),
                    RelativeDepth(nodes[journalNodeIndex].RelativeWide) });
                while (!journalFrames.empty() &&
                    result.Status == PhysicalSnapshotStatus::Complete)
                {
                    DirectoryFrame frame = std::move(journalFrames.back());
                    journalFrames.pop_back();
                    if (frame.Depth > limits.MaxDepth)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::DepthLimitExceeded);
                        break;
                    }
                    std::vector<EntrySignature> entries;
                    const std::size_t metadataRemainingEntries = limits.MaxEntries -
                        result.Metrics.EntriesVisited;
                    const std::size_t metadataEnumerationLimit = std::min(
                        limits.MaxEntries, metadataRemainingEntries + 1);
                    bool metadataEntryLimitExceeded = false;
                    const bool metadataEnumerated = EnumerateDirectory(
                        frame.Directory.Get(), metadataEnumerationLimit, entries,
                        &metadataEntryLimitExceeded);
                    if (!metadataEnumerated || entries.size() > metadataRemainingEntries)
                    {
                        AccountFailedEnumeration(
                            result, limits, entries.size(), true);
                        MarkIncomplete(result, limits,
                            metadataEntryLimitExceeded ||
                                entries.size() > metadataRemainingEntries
                                ? PhysicalSnapshotDiagnosticCode::EntryLimitExceeded
                                : PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable,
                            nodes[frame.NodeIndex].RelativeUtf8);
                        break;
                    }
                    nodes[frame.NodeIndex].Children = entries;
                    std::vector<DirectoryFrame> childFrames;
                    for (const auto& entry : entries)
                    {
                        if (result.Metrics.EntriesVisited >= limits.MaxEntries)
                        {
                            failEntryCap();
                            break;
                        }
                        ++result.Metrics.EntriesVisited;
                        ++result.Metrics.ProtectedMetadataEntriesInspected;
                        ++result.Metrics.EntriesExcluded;
                        if (!IsSafeComponent(entry.Name) || IsReparseAttribute(entry.Attributes))
                        {
                            const std::wstring rejectedRelative = IsSafeComponent(entry.Name)
                                ? RelativeJoin(nodes[frame.NodeIndex].RelativeWide, entry.Name)
                                : std::wstring{};
                            std::string rejectedUtf8;
                            if (!rejectedRelative.empty() && ValidatePathLength(
                                    rejectedRelative, limits, rejectedUtf8))
                            {
                                AddExcludedEvidence(result, limits, rejectedUtf8,
                                    ExcludedKind(entry.Attributes),
                                    PhysicalSnapshotExclusionReason::RecoveryArtifact);
                            }
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                            break;
                        }
                        const bool directory = IsDirectoryAttribute(entry.Attributes);
                        const std::wstring relative = RelativeJoin(
                            nodes[frame.NodeIndex].RelativeWide, entry.Name);
                        std::string relativeUtf8;
                        if (!ValidatePathLength(relative, limits, relativeUtf8))
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::PathLimitExceeded);
                            break;
                        }
                        if (RelativeDepth(relative) > limits.MaxDepth)
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::DepthLimitExceeded,
                                relativeUtf8);
                            break;
                        }
                        const bool pinnedStageEntry = pinnedStageHandle != nullptr &&
                            relative == pinnedStageRelativePath;
                        AddExcludedEvidence(result, limits, relativeUtf8,
                            directory ? PhysicalSnapshotExcludedKind::Directory
                                : PhysicalSnapshotExcludedKind::File,
                            PhysicalSnapshotExclusionReason::RecoveryArtifact);
                        if (result.Status != PhysicalSnapshotStatus::Complete) break;
                        Handle child;
                        const NTSTATUS status = OpenRelative(
                            frame.Directory.Get(), entry.Name,
                            directory
                                ? FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE
                                : FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                            pinnedStageEntry ? shareAll : FILE_SHARE_READ, child);
                        if (status < 0 || !CheckType(child.Get(), directory))
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                            break;
                        }
                        FileIdentity identity;
                        std::wstring finalPath;
                        if (!GetIdentity(child.Get(), identity) || !GetFinalPath(child.Get(), finalPath) ||
                            !EqualInsensitive(finalPath,
                                JoinPath(nodes[frame.NodeIndex].FinalPath, entry.Name)))
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable);
                            break;
                        }
                        if (pinnedStageEntry)
                        {
                            std::uint64_t enumeratedStageSize = 0;
                            DWORD enumeratedStageLinks = 0;
                            FILE_BASIC_INFO enumeratedStageBasic{};
                            if (directory || !(identity == pinnedStageIdentity) ||
                                finalPath != pinnedStageFinalPath ||
                                !GetFileSize(child.Get(), enumeratedStageSize,
                                    &enumeratedStageLinks) ||
                                enumeratedStageSize != pinnedStageSize ||
                                enumeratedStageLinks != 1 ||
                                !GetBasicInfo(child.Get(), enumeratedStageBasic) ||
                                enumeratedStageBasic.LastWriteTime.QuadPart !=
                                    pinnedStageBasic.LastWriteTime.QuadPart ||
                                enumeratedStageBasic.ChangeTime.QuadPart !=
                                    pinnedStageBasic.ChangeTime.QuadPart ||
                                pinnedStageObserved)
                            {
                                MarkIncomplete(result, limits,
                                    PhysicalSnapshotDiagnosticCode::IdentityChanged,
                                    relativeUtf8);
                                break;
                            }
                            pinnedStageObserved = true;
                        }
                        if (directory)
                        {
                            if (frame.Depth + 1 > limits.MaxDepth)
                            {
                                MarkIncomplete(result, limits,
                                    PhysicalSnapshotDiagnosticCode::DepthLimitExceeded);
                                break;
                            }
                            ScanNode metadataNode;
                            metadataNode.RelativeWide = relative;
                            metadataNode.RelativeUtf8 = relativeUtf8;
                            metadataNode.FinalPath = finalPath;
                            metadataNode.Identity = identity;
                            metadataNode.IsDirectory = true;
                            metadataNode.ProtectedMetadata = true;
                            metadataNode.HasListing = true;
                            const std::size_t index = nodes.size();
                            nodes.push_back(std::move(metadataNode));
                            std::wstring foldedMetadata;
                            if (!FoldPath(nodes.back().RelativeWide, foldedMetadata) ||
                                !nodeByFoldedPath.emplace(
                                    std::move(foldedMetadata), index).second)
                            {
                                MarkIncomplete(result, limits,
                                    PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath);
                                break;
                            }
                            childFrames.push_back({ index, std::move(child), frame.Depth + 1 });
                        }
                        else
                        {
                            protectedPhysicalIds.insert(identity.ToString());
                            protectedFileLocks.push_back(std::move(child));
                        }
                    }
                    for (auto it = childFrames.rbegin(); it != childFrames.rend(); ++it)
                        journalFrames.push_back(std::move(*it));
                }
            }

            if (result.Status != PhysicalSnapshotStatus::Complete) return finish();

            for (const auto& node : nodes)
            {
                if (!node.Included || node.IsDirectory) continue;
                if (protectedPhysicalIds.contains(node.Evidence.PhysicalId))
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::ProtectedArtifactAlias,
                        node.RelativeUtf8);
                    return finish();
                }
                if (node.InitialLinkCount != 1)
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::AmbiguousHardLink,
                        node.RelativeUtf8);
                    return finish();
                }
            }

            // Pin every in-scope directory and protected journal file with
            // read-only sharing before reading source bytes. This prevents
            // ordinary create/rename/delete operations during the read phase;
            // if an existing writer prevents a pin, the result is incomplete.
            const auto* pinnedRootDirectory = pinnedStageHandle == nullptr
                ? nullptr : findPinnedDirectory({});
            const bool writableRootIsPinned = pinnedStageHandle != nullptr &&
                pinnedStageParentRelativeUtf8.empty() && pinnedRootDirectory != nullptr &&
                pinnedRootDirectory->AllowsConcurrentWrite;
            Handle lockedRoot(CreateFileW(
                currentFinal.c_str(),
                FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                writableRootIsPinned ? shareReadWrite : FILE_SHARE_READ,
                nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            FileIdentity lockedRootIdentity;
            std::wstring lockedRootPath;
            if (!lockedRoot.Valid() || !CheckType(lockedRoot.Get(), true) ||
                !GetIdentity(lockedRoot.Get(), lockedRootIdentity) ||
                !(lockedRootIdentity == rootIdentity) ||
                !GetFinalPath(lockedRoot.Get(), lockedRootPath) ||
                !EqualInsensitive(lockedRootPath, currentFinal) ||
                (pinnedStageHandle != nullptr &&
                    (pinnedRootDirectory == nullptr ||
                        pinnedRootDirectory->Handle == nullptr ||
                        static_cast<HANDLE>(pinnedRootDirectory->Handle) == INVALID_HANDLE_VALUE ||
                        [&]()
                        {
                            FileIdentity pinIdentity;
                            std::wstring pinPath;
                            const auto handle = static_cast<HANDLE>(
                                pinnedRootDirectory->Handle);
                            return !CheckType(handle, true) || !GetIdentity(handle, pinIdentity) ||
                                pinIdentity != lockedRootIdentity ||
                                !GetFinalPath(handle, pinPath) || pinPath != lockedRootPath;
                        }())))
            {
                MarkIncomplete(result, limits,
                    PhysicalSnapshotDiagnosticCode::IdentityChanged,
                    {});
                return finish();
            }

            std::vector<Handle> directoryLocks;
            directoryLocks.reserve(std::min<std::size_t>(nodes.size() + 1, limits.MaxEntries + 1));
            directoryLocks.push_back(std::move(lockedRoot));
            std::map<std::wstring, std::size_t> lockedByPath;
            lockedByPath.emplace(L"", 0);
            if (pinnedStageHandle != nullptr)
            {
                std::set<std::string> pinnedPhysicalIds;
                for (const auto& view : pinnedDirectories)
                {
                    const auto observed = std::find_if(nodes.begin(), nodes.end(),
                        [&](const ScanNode& node)
                        {
                            return node.RelativeUtf8 == view.RelativePath && node.IsDirectory;
                        });
                    FileIdentity pinnedIdentity;
                    std::wstring pinnedPath;
                    const auto handle = static_cast<HANDLE>(view.Handle);
                    if (observed == nodes.end() || handle == nullptr ||
                        !CheckType(handle, true) || !GetIdentity(handle, pinnedIdentity) ||
                        pinnedIdentity != observed->Identity ||
                        !GetFinalPath(handle, pinnedPath) || pinnedPath != observed->FinalPath ||
                        !pinnedPhysicalIds.insert(pinnedIdentity.ToString()).second)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            std::string(view.RelativePath));
                        break;
                    }
                }
            }
            for (std::size_t nodeIndex = 1; nodeIndex < nodes.size() &&
                result.Status == PhysicalSnapshotStatus::Complete; ++nodeIndex)
            {
                const auto& node = nodes[nodeIndex];
                if (!node.IsDirectory) continue;
                std::vector<std::wstring> components;
                std::size_t componentStart = 0;
                while (componentStart < node.RelativeWide.size())
                {
                    const std::size_t slash = node.RelativeWide.find(L'\\', componentStart);
                    const std::size_t end = slash == std::wstring::npos
                        ? node.RelativeWide.size() : slash;
                    components.emplace_back(node.RelativeWide.substr(
                        componentStart, end - componentStart));
                    componentStart = end + 1;
                }
                HANDLE parent = directoryLocks.front().Get();
                std::wstring expectedParentPath = currentFinal;
                std::wstring prefix;
                for (const auto& component : components)
                {
                    prefix = RelativeJoin(prefix, component);
                    std::wstring folded;
                    if (!FoldPath(prefix, folded))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::UnsafePath,
                            node.RelativeUtf8);
                        break;
                    }
                    const auto existingLock = lockedByPath.find(folded);
                    if (existingLock != lockedByPath.end())
                    {
                        parent = directoryLocks[existingLock->second].Get();
                        const auto observed = nodeByFoldedPath.find(folded);
                        if (observed == nodeByFoldedPath.end() ||
                            !nodes[observed->second].IsDirectory ||
                            (EqualInsensitive(prefix, node.RelativeWide) &&
                                !(nodes[observed->second].Identity == node.Identity)))
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::IdentityChanged,
                                node.RelativeUtf8);
                            break;
                        }
                        expectedParentPath = nodes[observed->second].FinalPath;
                        continue;
                    }

                    const auto observed = nodeByFoldedPath.find(folded);
                    if (observed == nodeByFoldedPath.end() ||
                        !nodes[observed->second].IsDirectory)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            node.RelativeUtf8);
                        break;
                    }
                    const auto* pin = findPinnedDirectory(nodes[observed->second].RelativeUtf8);
                    const bool writeSharePinned = pin != nullptr &&
                        pin->AllowsConcurrentWrite;
                    if (writeSharePinned)
                    {
                        FileIdentity pinIdentity;
                        std::wstring pinPath;
                        const auto pinHandle = static_cast<HANDLE>(pin->Handle);
                        if (pinHandle == nullptr || !CheckType(pinHandle, true) ||
                            !GetIdentity(pinHandle, pinIdentity) ||
                            pinIdentity != nodes[observed->second].Identity ||
                            !GetFinalPath(pinHandle, pinPath) ||
                            pinPath != nodes[observed->second].FinalPath)
                        {
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::IdentityChanged,
                                nodes[observed->second].RelativeUtf8);
                            break;
                        }
                    }
                    Handle lockedChild;
                    const NTSTATUS status = OpenRelative(
                        parent, component,
                        FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        writeSharePinned ? shareReadWrite : FILE_SHARE_READ,
                        lockedChild);
                    if (status < 0 || !CheckType(lockedChild.Get(), true))
                    {
                        std::string failedDirectory;
                        (void)WideToUtf8(node.RelativeWide, failedDirectory,
                            limits.MaxPathBytes);
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            failedDirectory);
                        break;
                    }
                    FileIdentity identity;
                    std::wstring finalPath;
                    if (!GetIdentity(lockedChild.Get(), identity) ||
                        !(identity == nodes[observed->second].Identity))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            node.RelativeUtf8);
                        break;
                    }
                    if (!GetFinalPath(lockedChild.Get(), finalPath) ||
                        !EqualInsensitive(finalPath, JoinPath(expectedParentPath, component)))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            node.RelativeUtf8);
                        break;
                    }
                    expectedParentPath = finalPath;
                    directoryLocks.push_back(std::move(lockedChild));
                    parent = directoryLocks.back().Get();
                    lockedByPath.emplace(std::move(folded), directoryLocks.size() - 1);
                }
            }
            if (result.Status != PhysicalSnapshotStatus::Complete) return finish();

            std::size_t preReadRevalidated = 0;
            std::size_t preReadEntryBudget = limits.MaxEntries;
            for (const auto& node : nodes)
            {
                if (!node.IsDirectory || !node.HasListing) continue;
                std::wstring folded;
                if (!FoldPath(node.RelativeWide, folded))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::UnsafePath,
                        node.RelativeUtf8);
                    break;
                }
                const auto lock = lockedByPath.find(folded);
                std::vector<EntrySignature> listing;
                if (lock == lockedByPath.end() ||
                    !EnumerateWithinBudget(directoryLocks[lock->second].Get(),
                        preReadEntryBudget, listing))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::IdentityChanged,
                        node.RelativeUtf8);
                    break;
                }
                if (!SameDirectoryListing(node.Children, listing))
                {
                    const std::wstring difference = FirstListingDifference(node.Children, listing);
                    std::string differenceUtf8;
                    if (!WideToUtf8(difference, differenceUtf8, limits.MaxPathBytes))
                        differenceUtf8.clear();
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            node.RelativeUtf8.empty() ? differenceUtf8
                                : node.RelativeUtf8 + "/" + differenceUtf8);
                    break;
                }
                ++preReadRevalidated;
            }
            result.Metrics.DirectoriesRevalidated = preReadRevalidated;
            if (result.Status != PhysicalSnapshotStatus::Complete) return finish();

            // Read only after the full path inventory is known, so a differently
            // named hard link to a protected journal is refused before bytes are read.
            Cryptography::Hashing::Blake3Hasher hasher;
            std::vector<RetainedFileRead> retainedFileReads;
            retainedFileReads.reserve(std::count_if(nodes.begin(), nodes.end(),
                [](const ScanNode& node) { return node.Included && !node.IsDirectory; }));
            resources.reserve(nodes.size());
            result.Evidence.reserve(nodes.size());
            for (auto& node : nodes)
            {
                if (!node.Included) continue;
                std::optional<Domain::Values::FileContent> content;
                if (!node.IsDirectory)
                {
                    if (node.Evidence.RawSizeBytes > limits.MaxFileBytes)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::FileLimitExceeded,
                            node.RelativeUtf8);
                        break;
                    }
                    if (node.Evidence.RawSizeBytes >
                        limits.MaxAggregateBytes - result.Metrics.BytesRead)
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::AggregateLimitExceeded,
                            node.RelativeUtf8);
                        break;
                    }
                    std::vector<Handle> chain;
                    HANDLE parent = current.Get();
                    std::wstring parentFinal = currentFinal;
                    const std::wstring relative = node.RelativeWide;
                    std::size_t componentStart = 0;
                    std::vector<std::wstring> components;
                    while (componentStart < relative.size())
                    {
                        const std::size_t slash = relative.find(L'\\', componentStart);
                        const std::size_t end = slash == std::wstring::npos
                            ? relative.size() : slash;
                        components.emplace_back(relative.substr(componentStart, end - componentStart));
                        componentStart = end + 1;
                    }
                    bool valid = true;
                    for (std::size_t componentIndex = 0;
                        componentIndex < components.size(); ++componentIndex)
                    {
                        const bool finalComponent = componentIndex + 1 == components.size();
                        Handle next;
                        const NTSTATUS status = OpenRelative(
                            parent, components[componentIndex],
                            finalComponent
                                ? FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE
                                : FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                            finalComponent ? FILE_SHARE_READ : shareAll, next);
                        if (status < 0)
                        {
                            valid = false;
                            break;
                        }
                        const bool directory = !finalComponent;
                        FileIdentity identity;
                        std::wstring finalPath;
                        const std::wstring expected = JoinPath(parentFinal,
                            components[componentIndex]);
                        if (!CheckType(next.Get(), directory) ||
                            !GetIdentity(next.Get(), identity) ||
                            !GetFinalPath(next.Get(), finalPath) ||
                            !EqualInsensitive(finalPath, expected))
                        {
                            valid = false;
                            break;
                        }
                        if (finalComponent)
                        {
                            if (!(identity == node.Identity)) valid = false;
                            if (!valid) break;
                            std::uint64_t currentSize = 0;
                            DWORD currentLinkCount = 0;
                            FILE_BASIC_INFO before{};
                            if (!GetFileSize(next.Get(), currentSize, &currentLinkCount) ||
                                currentSize != node.Evidence.RawSizeBytes ||
                                !GetBasicInfo(next.Get(), before) ||
                                !node.HasInitialBasicInfo ||
                                before.LastWriteTime.QuadPart !=
                                    node.InitialBasicInfo.LastWriteTime.QuadPart ||
                                before.ChangeTime.QuadPart !=
                                    node.InitialBasicInfo.ChangeTime.QuadPart)
                            {
                                valid = false;
                                break;
                            }
                            if (currentLinkCount != node.InitialLinkCount ||
                                currentLinkCount != 1)
                            {
                                MarkBlocked(result, limits,
                                    protectedPhysicalIds.contains(node.Evidence.PhysicalId)
                                        ? PhysicalSnapshotDiagnosticCode::ProtectedArtifactAlias
                                        : PhysicalSnapshotDiagnosticCode::AmbiguousHardLink,
                                    node.RelativeUtf8);
                                valid = false;
                                break;
                            }
                            if (currentSize > limits.MaxFileBytes ||
                                currentSize > limits.MaxAggregateBytes - result.Metrics.BytesRead)
                            {
                                MarkIncomplete(result, limits,
                                    currentSize > limits.MaxFileBytes
                                        ? PhysicalSnapshotDiagnosticCode::FileLimitExceeded
                                        : PhysicalSnapshotDiagnosticCode::AggregateLimitExceeded,
                                    node.RelativeUtf8);
                                valid = false;
                                break;
                            }
                            std::string bytes(static_cast<std::size_t>(currentSize), '\0');
                            std::size_t offset = 0;
                            bool readFailed = false;
                            while (offset < bytes.size())
                            {
                                const DWORD request = static_cast<DWORD>(std::min<std::size_t>(
                                    bytes.size() - offset, 1024 * 1024));
                                DWORD read = 0;
                                const BOOL readOk = ReadFile(next.Get(), bytes.data() + offset,
                                    request, &read, nullptr);
                                if (read > request || read >
                                    limits.MaxAggregateBytes - result.Metrics.BytesRead)
                                {
                                    MarkIncomplete(result, limits,
                                        PhysicalSnapshotDiagnosticCode::AggregateLimitExceeded,
                                        node.RelativeUtf8);
                                    valid = false;
                                    break;
                                }
                                result.Metrics.BytesRead += read;
                                offset += read;
                                if (!readOk || read == 0)
                                {
                                    readFailed = true;
                                    valid = false;
                                    break;
                                }
                                if (hooks != nullptr && hooks->AfterReadChunk != nullptr &&
                                    !hooks->AfterReadChunk(
                                        requestedRoot / std::filesystem::path(node.RelativeWide),
                                        offset, hookContext))
                                {
                                    readFailed = true;
                                    valid = false;
                                    break;
                                }
                            }
                            if (readFailed)
                            {
                                MarkIncomplete(result, limits,
                                    PhysicalSnapshotDiagnosticCode::ReadFailed,
                                    node.RelativeUtf8);
                            }
                            FileIdentity afterIdentity;
                            std::uint64_t afterSize = 0;
                            DWORD afterLinkCount = 0;
                            FILE_BASIC_INFO after{};
                            if (!valid || !GetIdentity(next.Get(), afterIdentity) ||
                                !(afterIdentity == node.Identity) ||
                                !GetFileSize(next.Get(), afterSize, &afterLinkCount) ||
                                afterSize != currentSize || afterLinkCount != currentLinkCount ||
                                !GetBasicInfo(next.Get(), after) ||
                                before.LastWriteTime.QuadPart != after.LastWriteTime.QuadPart ||
                                before.ChangeTime.QuadPart != after.ChangeTime.QuadPart ||
                                !GetFinalPath(next.Get(), finalPath) ||
                                !EqualInsensitive(finalPath, node.FinalPath))
                            {
                                valid = false;
                                break;
                            }
                            const auto raw = std::as_bytes(std::span(bytes.data(), bytes.size()));
                            node.Evidence.RawBlake3 = hasher.Compute(raw);
                            ++result.Metrics.FilesRead;
                            content.emplace(std::move(bytes));
                            retainedFileReads.push_back({
                                std::move(next),
                                static_cast<std::size_t>(&node - nodes.data()),
                                currentSize,
                                afterLinkCount,
                                after,
                                node.FinalPath});
                        }
                        else
                        {
                            const std::wstring intermediate = RelativeJoin(
                                components.empty() ? L"" : L"", components[componentIndex]);
                            (void)intermediate;
                            // Each ancestor's stable identity is checked by matching the
                            // path against its corresponding directory observation.
                            std::wstring prefix;
                            for (std::size_t i = 0; i <= componentIndex; ++i)
                            {
                                prefix = RelativeJoin(prefix, components[i]);
                            }
                            std::wstring foldedPrefix;
                            if (!FoldPath(prefix, foldedPrefix))
                            {
                                valid = false;
                                break;
                            }
                            const auto found = nodeByFoldedPath.find(foldedPrefix);
                            if (found == nodeByFoldedPath.end() ||
                                !(nodes[found->second].Identity == identity))
                            {
                                valid = false;
                                break;
                            }
                            parentFinal = std::move(finalPath);
                            chain.push_back(std::move(next));
                            parent = chain.back().Get();
                        }
                    }
                    if (!valid)
                    {
                        if (result.Status == PhysicalSnapshotStatus::Complete)
                            MarkIncomplete(result, limits,
                                PhysicalSnapshotDiagnosticCode::IdentityChanged,
                                node.RelativeUtf8);
                        break;
                    }
                }

                const std::wstring logicalWide = L"/" + ToLogicalSeparators(node.RelativeWide);
                const std::wstring nameWide = node.RelativeWide.substr(
                    node.RelativeWide.find_last_of(L'\\') == std::wstring::npos
                        ? 0 : node.RelativeWide.find_last_of(L'\\') + 1);
                Domain::Types::Name resourceName;
                Domain::Types::Path resourcePath{ std::filesystem::path(logicalWide) };
                try
                {
                    // Keep the established Domain identity representation
                    // (native path string plus native filename string). The
                    // sidecar evidence path remains strict normalized UTF-8.
                    resourceName = Domain::Types::Name(
                        std::filesystem::path(nameWide).string());
                }
                catch (const std::exception&)
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::UnsafePath,
                        node.RelativeUtf8);
                    break;
                }
                std::string canonical;
                try
                {
                    const Domain::Models::Resource identityDraft(
                        Domain::Types::ResourceId{}, resourceName,
                        resourcePath, node.Evidence.Kind);
                    canonical = identityDraft.IdentityCanonical();
                }
                catch (const std::exception&)
                {
                    MarkBlocked(result, limits,
                        PhysicalSnapshotDiagnosticCode::UnsafePath,
                        node.RelativeUtf8);
                    break;
                }
                const auto identityBytes = std::as_bytes(
                    std::span(canonical.data(), canonical.size()));
                const Domain::Types::Hash logicalId = hasher.Compute(identityBytes);
                const bool retainedContent = content.has_value();
                resources.emplace_back(
                    Domain::Types::ResourceId(logicalId),
                    std::move(resourceName),
                    std::move(resourcePath),
                    node.Evidence.Kind,
                    std::move(content));
                result.Evidence.push_back(node.Evidence);
                if (retainedContent)
                    result.Metrics.BytesRetained += node.Evidence.RawSizeBytes;
            }

            if (result.Status != PhysicalSnapshotStatus::Complete)
                return finish();

            if (hooks != nullptr && hooks->BeforeFinalValidation != nullptr)
                hooks->BeforeFinalValidation(requestedRoot, hookContext);

            // Recheck every observed directory listing and identity after reads.
            // This narrows races but does not make the observation atomic.
            std::size_t revalidated = 0;
            std::size_t postReadEntryBudget = limits.MaxEntries;
            for (const auto& node : nodes)
            {
                if (!node.IsDirectory || !node.HasListing) continue;
                if (node.RelativeWide.empty())
                {
                    std::vector<EntrySignature> listing;
                    if (!EnumerateWithinBudget(current.Get(), postReadEntryBudget, listing))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged);
                        break;
                    }
                    if (!SameDirectoryListing(node.Children, listing))
                    {
                        const std::wstring difference =
                            FirstListingDifference(node.Children, listing);
                        std::string differenceUtf8;
                        if (!WideToUtf8(difference, differenceUtf8, limits.MaxPathBytes))
                            differenceUtf8.clear();
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            differenceUtf8);
                        break;
                    }
                    ++revalidated;
                    continue;
                }
                std::vector<Handle> chain;
                HANDLE parent = current.Get();
                std::wstring parentPath = currentFinal;
                std::vector<std::wstring> parts;
                std::size_t start = 0;
                while (start < node.RelativeWide.size())
                {
                    const std::size_t slash = node.RelativeWide.find(L'\\', start);
                    const std::size_t end = slash == std::wstring::npos
                        ? node.RelativeWide.size() : slash;
                    parts.emplace_back(node.RelativeWide.substr(start, end - start));
                    start = end + 1;
                }
                bool valid = true;
                for (std::size_t i = 0; i < parts.size(); ++i)
                {
                    Handle next;
                    const NTSTATUS status = OpenRelative(
                        parent, parts[i],
                        FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        shareAll, next);
                    FileIdentity identity;
                    std::wstring finalPath;
                    if (status < 0 || !CheckType(next.Get(), true) ||
                        !GetIdentity(next.Get(), identity) ||
                        !GetFinalPath(next.Get(), finalPath) ||
                        !EqualInsensitive(finalPath, JoinPath(parentPath, parts[i])))
                    {
                        valid = false;
                        break;
                    }
                    const std::wstring prefix = [&]()
                    {
                        std::wstring value;
                        for (std::size_t j = 0; j <= i; ++j)
                            value = RelativeJoin(value, parts[j]);
                        return value;
                    }();
                    std::wstring folded;
                    if (!FoldPath(prefix, folded))
                    {
                        valid = false;
                        break;
                    }
                    const auto lookup = nodeByFoldedPath.find(folded);
                    if (lookup != nodeByFoldedPath.end() &&
                        !(nodes[lookup->second].Identity == identity))
                    {
                        valid = false;
                        break;
                    }
                    if (EqualInsensitive(prefix, node.RelativeWide) &&
                        !(identity == node.Identity))
                    {
                        valid = false;
                        break;
                    }
                    parentPath = std::move(finalPath);
                    chain.push_back(std::move(next));
                    parent = chain.back().Get();
                }
                std::vector<EntrySignature> listing;
                if (!valid || !EnumerateWithinBudget(parent, postReadEntryBudget, listing) ||
                    !SameDirectoryListing(node.Children, listing))
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::IdentityChanged,
                        node.RelativeUtf8);
                    break;
                }
                ++revalidated;
            }
            result.Metrics.DirectoriesRevalidated = preReadRevalidated + revalidated;

            if (result.Status == PhysicalSnapshotStatus::Complete)
            {
                for (const auto& retained : retainedFileReads)
                {
                    const auto& node = nodes[retained.NodeIndex];
                    FileIdentity identity;
                    std::uint64_t size = 0;
                    DWORD linkCount = 0;
                    FILE_BASIC_INFO basicInfo{};
                    std::wstring finalPath;
                    if (!retained.File.Valid() || !CheckType(retained.File.Get(), false) ||
                        !GetIdentity(retained.File.Get(), identity) ||
                        !(identity == node.Identity) ||
                        !GetFileSize(retained.File.Get(), size, &linkCount) ||
                        size != retained.Size || linkCount != retained.LinkCount ||
                        linkCount != 1 || !GetBasicInfo(retained.File.Get(), basicInfo) ||
                        basicInfo.LastWriteTime.QuadPart !=
                            retained.BasicInfo.LastWriteTime.QuadPart ||
                        basicInfo.ChangeTime.QuadPart !=
                            retained.BasicInfo.ChangeTime.QuadPart ||
                        !GetFinalPath(retained.File.Get(), finalPath) ||
                        !EqualInsensitive(finalPath, retained.FinalPath))
                    {
                        MarkIncomplete(result, limits,
                            PhysicalSnapshotDiagnosticCode::IdentityChanged,
                            node.RelativeUtf8);
                        break;
                    }
                }
            }

            FileIdentity finalRootIdentity;
            std::wstring finalRootPath;
            if (result.Status == PhysicalSnapshotStatus::Complete &&
                !GetIdentity(current.Get(), finalRootIdentity))
            {
                MarkIncomplete(result, limits,
                    PhysicalSnapshotDiagnosticCode::IdentityChanged);
            }
            else if (result.Status == PhysicalSnapshotStatus::Complete &&
                !(finalRootIdentity == rootIdentity))
            {
                MarkIncomplete(result, limits,
                    PhysicalSnapshotDiagnosticCode::IdentityChanged);
            }
            else if (result.Status == PhysicalSnapshotStatus::Complete &&
                !GetFinalPath(current.Get(), finalRootPath))
            {
                MarkIncomplete(result, limits,
                    PhysicalSnapshotDiagnosticCode::IdentityChanged);
            }
            else if (result.Status == PhysicalSnapshotStatus::Complete &&
                !EqualInsensitive(finalRootPath, currentFinal))
            {
                MarkIncomplete(result, limits,
                    PhysicalSnapshotDiagnosticCode::IdentityChanged);
            }

            if (result.Status == PhysicalSnapshotStatus::Complete)
            {
                for (std::size_t scopeIndex = 0;
                    scopeIndex < limits.ExplicitScopeExclusions.size(); ++scopeIndex)
                {
                    if (explicitScopeMatched[scopeIndex]) continue;
                    ++result.Metrics.ScopeExclusionsNotFound;
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound,
                        limits.ExplicitScopeExclusions[scopeIndex]);
                }
            }

            if (result.Status == PhysicalSnapshotStatus::Complete &&
                pinnedStageHandle != nullptr)
            {
                FileIdentity finalStageIdentity;
                std::uint64_t finalStageSize = 0;
                DWORD finalStageLinks = 0;
                FILE_BASIC_INFO finalStageBasic{};
                std::wstring finalStagePath;
                if (!pinnedStageObserved ||
                    !CheckType(pinnedStageHandle, false) ||
                    !GetIdentity(pinnedStageHandle, finalStageIdentity) ||
                    !(finalStageIdentity == pinnedStageIdentity) ||
                    !GetFileSize(pinnedStageHandle, finalStageSize, &finalStageLinks) ||
                    finalStageSize != pinnedStageSize || finalStageLinks != 1 ||
                    !GetBasicInfo(pinnedStageHandle, finalStageBasic) ||
                    finalStageBasic.LastWriteTime.QuadPart !=
                        pinnedStageBasic.LastWriteTime.QuadPart ||
                    finalStageBasic.ChangeTime.QuadPart !=
                        pinnedStageBasic.ChangeTime.QuadPart ||
                    !GetFinalPath(pinnedStageHandle, finalStagePath) ||
                    finalStagePath != pinnedStageFinalPath)
                {
                    MarkIncomplete(result, limits,
                        PhysicalSnapshotDiagnosticCode::IdentityChanged,
                        {});
                }
            }

            return finish();
        }
#endif
    }

    bool PhysicalFilesystemScanner::AreLimitsValid(
        const PhysicalSnapshotLimits& limits) noexcept
    {
        return LimitsAreValid(limits);
    }

    PhysicalFilesystemSnapshot PhysicalFilesystemScanner::ScanDetailed(
        const std::filesystem::path& root,
        const PhysicalSnapshotLimits& limits) const
    {
#ifdef _WIN32
        try
        {
            return RunWindowsScan(root, limits, nullptr, nullptr);
        }
        catch (const std::bad_alloc&)
        {
            PhysicalFilesystemSnapshot result;
            result.Status = PhysicalSnapshotStatus::Incomplete;
            result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
            result.AppliedLimits = limits;
            try
            {
                AddDiagnostic(result, limits,
                    PhysicalSnapshotDiagnosticCode::AllocationFailure);
            }
            catch (...)
            {
                result.Metrics.DiagnosticsOmitted = 1;
            }
            return result;
        }
        catch (const std::exception&)
        {
            PhysicalFilesystemSnapshot result;
            result.Status = PhysicalSnapshotStatus::Incomplete;
            result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
            result.AppliedLimits = limits;
            try
            {
                AddDiagnostic(result, limits,
                    PhysicalSnapshotDiagnosticCode::EnumerationFailed);
            }
            catch (...)
            {
                result.Metrics.DiagnosticsOmitted = 1;
            }
            return result;
        }
#else
        (void)root;
        (void)limits;
        PhysicalFilesystemSnapshot result;
        result.Status = PhysicalSnapshotStatus::UnsupportedPlatform;
        result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
        result.AppliedLimits = limits;
        AddDiagnostic(result, limits, PhysicalSnapshotDiagnosticCode::UnsupportedVolume);
        return result;
#endif
    }

    namespace Detail
    {
        PhysicalFilesystemSnapshot ScanDetailedWithTestHooks(
            const std::filesystem::path& root,
            const PhysicalSnapshotLimits& limits,
            const PhysicalSnapshotTestHooks& hooks,
            void* context)
        {
#ifdef _WIN32
            try
            {
                return RunWindowsScan(root, limits, &hooks, context);
            }
            catch (const std::bad_alloc&)
            {
                PhysicalFilesystemSnapshot result;
                result.Status = PhysicalSnapshotStatus::Incomplete;
                result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
                result.AppliedLimits = limits;
                try
                {
                    AddDiagnostic(result, limits,
                        PhysicalSnapshotDiagnosticCode::AllocationFailure);
                }
                catch (...) { result.Metrics.DiagnosticsOmitted = 1; }
                return result;
            }
            catch (const std::exception&)
            {
                PhysicalFilesystemSnapshot result;
                result.Status = PhysicalSnapshotStatus::Incomplete;
                result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
                result.AppliedLimits = limits;
                try
                {
                    AddDiagnostic(result, limits,
                        PhysicalSnapshotDiagnosticCode::EnumerationFailed);
                }
                catch (...) { result.Metrics.DiagnosticsOmitted = 1; }
                return result;
            }
#else
            (void)root;
            (void)hooks;
            (void)context;
            PhysicalFilesystemSnapshot result;
            result.Status = PhysicalSnapshotStatus::UnsupportedPlatform;
            result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
            result.AppliedLimits = limits;
            AddDiagnostic(result, limits,
                PhysicalSnapshotDiagnosticCode::UnsupportedVolume);
            return result;
#endif
        }

        PhysicalFilesystemSnapshot ScanDetailedWithPinnedStageArtifact(
            const std::filesystem::path& root,
            const PhysicalSnapshotLimits& limits,
            std::wstring_view relativePath,
            void* pinnedFileHandle,
            std::span<const PinnedDirectoryView> pinnedDirectories)
        {
#ifdef _WIN32
            try
            {
                return RunWindowsScan(root, limits, nullptr, nullptr,
                    relativePath, static_cast<HANDLE>(pinnedFileHandle), pinnedDirectories);
            }
            catch (const std::bad_alloc&)
            {
                PhysicalFilesystemSnapshot result;
                result.Status = PhysicalSnapshotStatus::Incomplete;
                result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
                result.AppliedLimits = limits;
                try
                {
                    AddDiagnostic(result, limits,
                        PhysicalSnapshotDiagnosticCode::AllocationFailure);
                }
                catch (...) { result.Metrics.DiagnosticsOmitted = 1; }
                return result;
            }
            catch (const std::exception&)
            {
                PhysicalFilesystemSnapshot result;
                result.Status = PhysicalSnapshotStatus::Incomplete;
                result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
                result.AppliedLimits = limits;
                try
                {
                    AddDiagnostic(result, limits,
                        PhysicalSnapshotDiagnosticCode::EnumerationFailed);
                }
                catch (...) { result.Metrics.DiagnosticsOmitted = 1; }
                return result;
            }
#else
            (void)root;
            (void)relativePath;
            (void)pinnedFileHandle;
            (void)pinnedDirectories;
            PhysicalFilesystemSnapshot result;
            result.Status = PhysicalSnapshotStatus::UnsupportedPlatform;
            result.ScanPolicyVersion = std::string(PhysicalSnapshotPolicyVersionFor(limits));
            result.AppliedLimits = limits;
            AddDiagnostic(result, limits,
                PhysicalSnapshotDiagnosticCode::UnsupportedVolume);
            return result;
#endif
        }
    }
}
