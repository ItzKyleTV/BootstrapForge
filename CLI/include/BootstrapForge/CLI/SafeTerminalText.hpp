#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    struct SafeTerminalTextResult
    {
        std::string Text;
        std::size_t SourceBytesShown = 0;
        std::size_t SourceBytesOmitted = 0;

        [[nodiscard]] bool Truncated() const noexcept
        {
            return SourceBytesOmitted != 0;
        }
    };

    namespace SafeTerminalTextInternals
    {
        struct DecodedCodePoint
        {
            std::uint32_t Value = 0;
            std::size_t Bytes = 1;
            bool Valid = false;
        };

        inline DecodedCodePoint DecodeUtf8(
            std::string_view source, std::size_t offset) noexcept
        {
            const auto byte = [&](std::size_t index)
            {
                return static_cast<unsigned char>(source[index]);
            };
            const unsigned char first = byte(offset);
            if (first <= 0x7f)
            {
                return {first, 1, true};
            }

            std::size_t length = 0;
            std::uint32_t value = 0;
            std::uint32_t minimum = 0;
            if (first >= 0xc2 && first <= 0xdf)
            {
                length = 2;
                value = first & 0x1f;
                minimum = 0x80;
            }
            else if (first >= 0xe0 && first <= 0xef)
            {
                length = 3;
                value = first & 0x0f;
                minimum = 0x800;
            }
            else if (first >= 0xf0 && first <= 0xf4)
            {
                length = 4;
                value = first & 0x07;
                minimum = 0x10000;
            }
            else
            {
                return {first, 1, false};
            }

            if (length > source.size() - offset)
            {
                return {first, 1, false};
            }
            for (std::size_t index = 1; index < length; ++index)
            {
                const unsigned char continuation = byte(offset + index);
                if ((continuation & 0xc0) != 0x80)
                {
                    return {first, 1, false};
                }
                value = (value << 6) | (continuation & 0x3f);
            }
            if (value < minimum || value > 0x10ffff ||
                (value >= 0xd800 && value <= 0xdfff))
            {
                return {first, 1, false};
            }
            return {value, length, true};
        }

        inline bool IsUnsafeFormatCodePoint(std::uint32_t value) noexcept
        {
            return value == 0x00ad || value == 0x034f ||
                (value >= 0x0600 && value <= 0x0605) || value == 0x061c ||
                value == 0x06dd || value == 0x070f ||
                (value >= 0x0890 && value <= 0x0891) || value == 0x08e2 ||
                (value >= 0x115f && value <= 0x1160) ||
                (value >= 0x17b4 && value <= 0x17b5) ||
                (value >= 0x180b && value <= 0x180f) ||
                (value >= 0x200b && value <= 0x200f) ||
                (value >= 0x2028 && value <= 0x202e) ||
                (value >= 0x2060 && value <= 0x206f) || value == 0x3164 ||
                (value >= 0xfe00 && value <= 0xfe0f) || value == 0xfeff ||
                value == 0xffa0 || (value >= 0xfff9 && value <= 0xfffb) ||
                value == 0x110bd || value == 0x110cd ||
                (value >= 0x13430 && value <= 0x1343f) ||
                (value >= 0x1bca0 && value <= 0x1bca3) ||
                (value >= 0x1d173 && value <= 0x1d17a) ||
                value == 0xe0001 || (value >= 0xe0020 && value <= 0xe007f) ||
                (value >= 0xe0100 && value <= 0xe01ef) ||
                (value >= 0xfdd0 && value <= 0xfdef) ||
                (value & 0xffff) == 0xfffe || (value & 0xffff) == 0xffff;
        }

        inline bool IsUnsafeControl(std::uint32_t value) noexcept
        {
            return value <= 0x1f || (value >= 0x7f && value <= 0x9f);
        }

        inline std::string UnicodeEscape(std::uint32_t value)
        {
            constexpr char digits[] = "0123456789ABCDEF";
            char buffer[8]{};
            std::size_t count = 0;
            do
            {
                buffer[count++] = digits[value & 0xf];
                value >>= 4;
            } while (value != 0);
            while (count < 4)
            {
                buffer[count++] = '0';
            }

            std::string result = "\\u{";
            while (count != 0)
            {
                result.push_back(buffer[--count]);
            }
            result.push_back('}');
            return result;
        }

        inline std::string ByteEscape(unsigned char value)
        {
            constexpr char digits[] = "0123456789ABCDEF";
            std::string result = "\\x00";
            result[2] = digits[(value >> 4) & 0xf];
            result[3] = digits[value & 0xf];
            return result;
        }

        inline std::string SourceOmissionSuffix(std::size_t omitted)
        {
            return " [" + std::to_string(omitted) + " source bytes omitted]";
        }

        inline std::size_t RenderedByteBudget(std::size_t sourceBytes) noexcept
        {
            constexpr std::size_t extra = 64;
            constexpr std::size_t maximum =
                std::numeric_limits<std::size_t>::max();
            return sourceBytes > (maximum - extra) / 8
                ? maximum : sourceBytes * 8 + extra;
        }
    }

    // Unsafe scalars and malformed bytes are emitted as complete ASCII escape
    // tokens. Literal backslashes are doubled so data cannot impersonate an
    // escape generated by this renderer. In multiline mode, LF is represented
    // as a real line boundary and every following data line receives a prefix.
    inline SafeTerminalTextResult RenderTerminalText(
        std::string_view source,
        std::size_t maximumSourceBytes,
        std::size_t maximumRenderedBytes,
        bool multiline = false)
    {
        using namespace SafeTerminalTextInternals;
        SafeTerminalTextResult result;
        std::size_t offset = 0;
        bool initialLinePrefixPending = multiline && !source.empty();

        while (offset < source.size())
        {
            const DecodedCodePoint decoded = DecodeUtf8(source, offset);
            if (decoded.Valid && decoded.Bytes > maximumSourceBytes -
                    std::min(maximumSourceBytes, result.SourceBytesShown))
            {
                break;
            }
            if (!decoded.Valid && result.SourceBytesShown >= maximumSourceBytes)
            {
                break;
            }

            std::string token;
            if (!decoded.Valid)
            {
                token = ByteEscape(static_cast<unsigned char>(source[offset]));
            }
            else if (multiline && decoded.Value == '\n')
            {
                token = "\n| ";
            }
            else if (IsUnsafeControl(decoded.Value) ||
                IsUnsafeFormatCodePoint(decoded.Value))
            {
                token = UnicodeEscape(decoded.Value);
            }
            else if (decoded.Value == '\\')
            {
                token = "\\\\";
            }
            else
            {
                token.assign(source.substr(offset, decoded.Bytes));
            }

            constexpr std::string_view linePrefix = "| ";
            const std::size_t prefixBytes = initialLinePrefixPending
                ? linePrefix.size() : 0;
            const std::size_t remainingRenderedBytes = maximumRenderedBytes -
                std::min(maximumRenderedBytes, result.Text.size());
            if (prefixBytes > remainingRenderedBytes ||
                token.size() > remainingRenderedBytes - prefixBytes)
            {
                break;
            }
            if (initialLinePrefixPending)
            {
                result.Text.append(linePrefix);
                initialLinePrefixPending = false;
            }
            result.Text += token;
            offset += decoded.Bytes;
            result.SourceBytesShown += decoded.Bytes;
        }
        result.SourceBytesOmitted = source.size() - result.SourceBytesShown;
        return result;
    }

    inline std::string RenderSafeTerminalField(
        std::string_view source, std::size_t maximumSourceBytes = 2048)
    {
        const std::size_t maximumRenderedBytes =
            SafeTerminalTextInternals::RenderedByteBudget(maximumSourceBytes);
        SafeTerminalTextResult rendered = RenderTerminalText(
            source, maximumSourceBytes, maximumRenderedBytes, false);
        if (rendered.Truncated())
        {
            rendered.Text += SafeTerminalTextInternals::SourceOmissionSuffix(rendered.SourceBytesOmitted);
        }
        return rendered.Text;
    }
}
