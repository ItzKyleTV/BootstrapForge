#pragma once

#include <cstddef>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    [[nodiscard]] inline char LowerReplacementPathAscii(unsigned char value) noexcept
    {
        return static_cast<char>(value >= 'A' && value <= 'Z'
            ? value + ('a' - 'A') : value);
    }

    [[nodiscard]] inline int CompareFoldedReplacementPaths(
        std::string_view left, std::string_view right) noexcept
    {
        const std::size_t common = left.size() < right.size() ? left.size() : right.size();
        for (std::size_t index = 0; index < common; ++index)
        {
            const char a = LowerReplacementPathAscii(static_cast<unsigned char>(left[index]));
            const char b = LowerReplacementPathAscii(static_cast<unsigned char>(right[index]));
            if (a < b) return -1;
            if (a > b) return 1;
        }
        if (left.size() < right.size()) return -1;
        if (left.size() > right.size()) return 1;
        return 0;
    }

    // D1 sorts by ASCII-folded path, then uses exact spelling as a stable tie-break.
    // Fold-equivalent duplicate destinations remain invalid in the preparer/codec.
    [[nodiscard]] inline int CompareCanonicalReplacementPaths(
        std::string_view left, std::string_view right) noexcept
    {
        const int folded = CompareFoldedReplacementPaths(left, right);
        if (folded != 0) return folded;
        if (left < right) return -1;
        if (left > right) return 1;
        return 0;
    }
}
