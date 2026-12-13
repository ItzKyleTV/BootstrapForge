#pragma once

#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    inline constexpr std::string_view PhysicalIdPrefix = "bf-win-fileid-v1:";

    inline char LowerAscii(unsigned char value) noexcept
    {
        return value >= 'A' && value <= 'Z'
            ? static_cast<char>(value + ('a' - 'A'))
            : static_cast<char>(value);
    }

    inline int CompareFolded(std::string_view left, std::string_view right) noexcept
    {
        const std::size_t common = left.size() < right.size() ? left.size() : right.size();
        for (std::size_t index = 0; index < common; ++index)
        {
            const char a = LowerAscii(static_cast<unsigned char>(left[index]));
            const char b = LowerAscii(static_cast<unsigned char>(right[index]));
            if (a < b) return -1;
            if (a > b) return 1;
        }
        if (left.size() < right.size()) return -1;
        if (left.size() > right.size()) return 1;
        return 0;
    }

    inline bool StartsWithFolded(std::string_view value, std::string_view prefix) noexcept
    {
        return value.size() >= prefix.size() &&
            CompareFolded(value.substr(0, prefix.size()), prefix) == 0;
    }

    inline bool EndsWithFolded(std::string_view value, std::string_view suffix) noexcept
    {
        return value.size() >= suffix.size() &&
            CompareFolded(value.substr(value.size() - suffix.size()), suffix) == 0;
    }

    inline bool IsValidUtf8(std::string_view value, bool rejectControls = false) noexcept
    {
        std::size_t index = 0;
        while (index < value.size())
        {
            const auto first = static_cast<unsigned char>(value[index]);
            if (first == 0) return false;
            if (first <= 0x7f)
            {
                if (rejectControls && (first < 0x20 || first == 0x7f)) return false;
                ++index;
                continue;
            }
            std::size_t count = 0;
            std::uint32_t scalar = 0;
            if (first >= 0xc2 && first <= 0xdf) { count = 1; scalar = first & 0x1f; }
            else if (first >= 0xe0 && first <= 0xef) { count = 2; scalar = first & 0x0f; }
            else if (first >= 0xf0 && first <= 0xf4) { count = 3; scalar = first & 0x07; }
            else return false;
            if (count > value.size() - index - 1) return false;
            for (std::size_t offset = 1; offset <= count; ++offset)
            {
                const auto next = static_cast<unsigned char>(value[index + offset]);
                if ((next & 0xc0) != 0x80) return false;
                scalar = (scalar << 6) | (next & 0x3f);
            }
            if ((count == 1 && scalar < 0x80) || (count == 2 && scalar < 0x800) ||
                (count == 3 && scalar < 0x10000) || (scalar >= 0xd800 && scalar <= 0xdfff) ||
                scalar > 0x10ffff || (rejectControls && scalar >= 0x80 && scalar <= 0x9f))
                return false;
            index += count + 1;
        }
        return true;
    }

    inline bool IsReservedDevice(std::string_view component) noexcept
    {
        const std::size_t dot = component.find('.');
        auto stem = component.substr(0, dot);
        while (!stem.empty() && stem.back() == ' ') stem.remove_suffix(1);
        std::array<char, 16> buffer{};
        if (stem.size() > buffer.size()) return false;
        for (std::size_t index = 0; index < stem.size(); ++index)
            buffer[index] = LowerAscii(static_cast<unsigned char>(stem[index]));
        const std::string_view folded(buffer.data(), stem.size());
        if (folded == "con" || folded == "prn" || folded == "aux" || folded == "nul" ||
            folded == "conin$" || folded == "conout$" || folded == "clock$") return true;
        return folded.size() == 4 && (folded.starts_with("com") || folded.starts_with("lpt")) &&
            folded[3] >= '1' && folded[3] <= '9';
    }

    inline bool IsReservedRootDevice(std::string_view component) noexcept
    {
        if (IsReservedDevice(component)) return true;
        const std::size_t dot = component.find('.');
        const auto stem = component.substr(0, dot);
        if (stem.size() != 5 ||
            (CompareFolded(stem.substr(0, 3), "com") != 0 &&
                CompareFolded(stem.substr(0, 3), "lpt") != 0)) return false;
        const auto suffix = stem.substr(3);
        return suffix == "\xC2\xB9" || suffix == "\xC2\xB2" || suffix == "\xC2\xB3";
    }

    inline bool IsRecoveryArtifactComponent(std::string_view component) noexcept
    {
        if (EndsWithFolded(component, ".bfjournal")) return true;
        constexpr std::string_view prefix = ".bf-journal-stage-";
        if (!StartsWithFolded(component, prefix) || !EndsWithFolded(component, ".tmp")) return false;
        const std::size_t stop = component.size() - 4;
        const std::size_t split = component.find('-', prefix.size());
        if (split == std::string_view::npos || split == prefix.size() || split + 1 >= stop) return false;
        for (std::size_t index = prefix.size(); index < stop; ++index)
        {
            if (index == split) continue;
            if (component[index] < '0' || component[index] > '9') return false;
        }
        return true;
    }

    inline bool IsReservedComponent(std::string_view component) noexcept
    {
        return CompareFolded(component, ".git") == 0 ||
            CompareFolded(component, ".bootstrapforge") == 0 ||
            IsRecoveryArtifactComponent(component);
    }

    inline bool IsSafeRelativePath(
        std::string_view path,
        std::size_t maxPathBytes,
        std::size_t maxComponentBytes,
        bool& reserved,
        std::size_t& componentCount) noexcept
    {
        reserved = false;
        componentCount = 0;
        if (path.empty() || path.size() > maxPathBytes || path.front() == '/' ||
            path.back() == '/' || path.find('\\') != std::string_view::npos ||
            path.find(':') != std::string_view::npos) return false;
        std::size_t start = 0;
        while (start < path.size())
        {
            const std::size_t slash = path.find('/', start);
            const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
            const auto component = path.substr(start, stop - start);
            if (component.empty() || component.size() > maxComponentBytes ||
                component == "." || component == ".." || component.front() == ' ' ||
                component.back() == ' ' || component.back() == '.' || IsReservedDevice(component))
                return false;
            ++componentCount;
            for (const unsigned char character : component)
            {
                if (character < 0x20 || character >= 0x7f || character == '<' || character == '>' ||
                    character == '"' || character == '|' || character == '?' || character == '*' ||
                    character == '~') return false;
            }
            if (IsReservedComponent(component))
            {
                reserved = true;
                return false;
            }
            if (slash == std::string_view::npos) break;
            start = slash + 1;
        }
        return true;
    }

    inline bool IsPhysicalId(std::string_view value) noexcept
    {
        if (value.size() != PhysicalIdPrefix.size() + 49 || !value.starts_with(PhysicalIdPrefix))
            return false;
        const std::size_t separator = PhysicalIdPrefix.size() + 16;
        if (value[separator] != ':') return false;
        for (std::size_t index = PhysicalIdPrefix.size(); index < value.size(); ++index)
        {
            if (index == separator) continue;
            const char character = value[index];
            if (!((character >= '0' && character <= '9') ||
                (character >= 'a' && character <= 'f'))) return false;
        }
        return true;
    }

    inline bool SameVolume(std::string_view left, std::string_view right) noexcept
    {
        return IsPhysicalId(left) && IsPhysicalId(right) &&
            left.substr(PhysicalIdPrefix.size(), 16) == right.substr(PhysicalIdPrefix.size(), 16);
    }

    inline bool IsSafeRootIdentity(
        const Filesystem::PhysicalSnapshotRootIdentity& root) noexcept
    {
        const auto path = std::string_view(root.CanonicalPath);
        if (root.Version != "bf-win-root-v1" || !IsPhysicalId(root.PhysicalId) ||
            path.size() < 7 || path.size() > 32'768 || path.substr(0, 4) != "\\\\?\\" ||
            !((path[4] >= 'A' && path[4] <= 'Z') || (path[4] >= 'a' && path[4] <= 'z')) ||
            path[5] != ':' || path[6] != '\\' || !IsValidUtf8(path, true) ||
            path.find('/') != std::string_view::npos ||
            (path.size() > 7 && path.back() == '\\')) return false;
        std::size_t start = 7;
        while (start < path.size())
        {
            const std::size_t slash = path.find('\\', start);
            const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
            const auto component = path.substr(start, stop - start);
            if (component.empty() || component.size() > 255 || component == "." || component == ".." ||
                component.back() == '.' || component.back() == ' ' || IsReservedRootDevice(component))
                return false;
            for (const unsigned char character : component)
                if (character < 0x20 || character == '<' || character == '>' || character == ':' ||
                    character == '"' || character == '|' || character == '?' || character == '*')
                    return false;
            if (IsReservedComponent(component)) return false;
            if (slash == std::string_view::npos) break;
            start = slash + 1;
        }
        return true;
    }
}
