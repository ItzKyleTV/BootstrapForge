#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace BootstrapForge::CLI::Details
{
    using BoundedJson = nlohmann::ordered_json;

    inline constexpr std::size_t MaxSchemaV1RecoveryJsonBytes = 1024u * 1024u;

    struct BoundedJsonArraySpec
    {
        BoundedJson::json_pointer Pointer;
        // Count omitted upstream (for example, by the recovery store) and
        // report it separately from output-budget omission.
        std::size_t UpstreamOmitted = 0;
    };

    struct BoundedJsonArrayResult
    {
        bool Fits = true;
        bool Truncated = false;
        std::size_t SerializedBytes = 0; // Includes the final newline.
        std::vector<std::size_t> Total;
        std::vector<std::size_t> Returned;
        std::vector<std::size_t> UpstreamOmitted;
        std::vector<std::size_t> OmittedByOutput;
    };

    inline std::size_t MinimumJsonBytes(
        const BoundedJson& value, std::size_t maximum,
        std::vector<const BoundedJson*>& pending)
    {
        const std::size_t beyondMaximum = maximum ==
                std::numeric_limits<std::size_t>::max()
            ? maximum : maximum + 1;
        std::size_t bytes = 0;
        pending.clear();
        pending.push_back(&value);
        const auto add = [&](std::size_t amount) -> bool
        {
            if (amount > maximum - bytes)
            {
                return false;
            }
            bytes += amount;
            return true;
        };
        while (!pending.empty())
        {
            const BoundedJson& current = *pending.back();
            pending.pop_back();
            switch (current.type())
            {
            case BoundedJson::value_t::object:
            {
                if (!add(2) || !add(current.empty() ? 0 : current.size() - 1))
                {
                    return beyondMaximum;
                }
                std::size_t minimumChildren = 0;
                for (auto item = current.begin(); item != current.end(); ++item)
                {
                    if (item.key().size() > maximum || !add(item.key().size()) ||
                        !add(3)) // quotes and colon
                    {
                        return beyondMaximum;
                    }
                    if (minimumChildren == maximum)
                    {
                        return beyondMaximum;
                    }
                    ++minimumChildren;
                    pending.push_back(&item.value());
                }
                if (minimumChildren > maximum - bytes)
                {
                    return beyondMaximum;
                }
                break;
            }
            case BoundedJson::value_t::array:
                if (!add(2) || !add(current.empty() ? 0 : current.size() - 1))
                {
                    return beyondMaximum;
                }
                if (current.size() > maximum - bytes)
                {
                    return beyondMaximum;
                }
                for (const auto& item : current)
                {
                    pending.push_back(&item);
                }
                break;
            case BoundedJson::value_t::string:
            {
                const std::size_t length = current.get_ref<const std::string&>().size();
                if (length > maximum || !add(length) || !add(2))
                {
                    return beyondMaximum;
                }
                break;
            }
            case BoundedJson::value_t::null:
            case BoundedJson::value_t::boolean:
            case BoundedJson::value_t::number_integer:
            case BoundedJson::value_t::number_unsigned:
            case BoundedJson::value_t::number_float:
                if (!add(1))
                {
                    return beyondMaximum;
                }
                break;
            case BoundedJson::value_t::binary:
            case BoundedJson::value_t::discarded:
                return beyondMaximum;
            }
        }
        return bytes;
    }

    // Limits one or more ordered arrays in priority order. `prepareMetadata`
    // must be deterministic and update only scalar metadata, not the arrays.
    // For reserve=true, returned/omitted values are their maximum possible
    // decimal widths; the final truncated metadata can only reduce the size.
    // Array item JSON is serialized once, and selection is a linear pass.
    template<class PrepareMetadata>
    BoundedJsonArrayResult BoundOrderedJsonArrays(
        BoundedJson& document,
        std::span<const BoundedJsonArraySpec> specs,
        std::size_t maxSerializedBytes,
        PrepareMetadata&& prepareMetadata)
    {
        BoundedJsonArrayResult result;
        const std::size_t count = specs.size();
        std::vector<BoundedJson> originalArrays;
        originalArrays.reserve(count);
        result.Total.reserve(count);
        result.Returned.assign(count, 0);
        result.UpstreamOmitted.reserve(count);
        result.OmittedByOutput.assign(count, 0);
        std::set<std::string> arrayPaths;
        for (const auto& spec : specs)
        {
            if (!document.contains(spec.Pointer) || !document[spec.Pointer].is_array())
            {
                result.Fits = false;
                return result;
            }
            if (!arrayPaths.insert(spec.Pointer.to_string()).second)
            {
                result.Fits = false;
                return result;
            }
        }
        for (const auto& spec : specs)
        {
            originalArrays.push_back(std::move(document[spec.Pointer]));
            result.Total.push_back(originalArrays.back().size());
            result.UpstreamOmitted.push_back(spec.UpstreamOmitted);
            document[spec.Pointer] = BoundedJson::array();
        }
        std::vector<std::vector<std::size_t>> encodedItemBytes(count);
        std::vector<const BoundedJson*> sizingStack;
        sizingStack.reserve(16);
        const std::size_t tooLargeItem = maxSerializedBytes ==
                std::numeric_limits<std::size_t>::max()
            ? maxSerializedBytes : maxSerializedBytes + 1;

        const auto serializedBaseBytes = [&]() -> std::size_t
        {
            const std::size_t bytes = document.dump(-1, ' ', false,
                BoundedJson::error_handler_t::replace).size();
            return bytes == std::numeric_limits<std::size_t>::max()
                ? bytes : bytes + 1;
        };
        const auto addArrayContents = [&](std::size_t baseBytes,
            const std::vector<std::size_t>& prefixCounts) -> std::size_t
        {
            std::size_t bytes = baseBytes;
            for (std::size_t arrayIndex = 0; arrayIndex < count; ++arrayIndex)
            {
                for (std::size_t itemIndex = 0;
                    itemIndex < prefixCounts[arrayIndex]; ++itemIndex)
                {
                    const std::size_t itemBytes = encodedItemBytes[arrayIndex][itemIndex];
                    const std::size_t separatorBytes = itemIndex == 0 ? 0 : 1;
                    if (itemBytes > std::numeric_limits<std::size_t>::max() - separatorBytes)
                    {
                        return std::numeric_limits<std::size_t>::max();
                    }
                    const std::size_t addition = itemBytes + separatorBytes;
                    if (bytes > std::numeric_limits<std::size_t>::max() - addition)
                    {
                        return std::numeric_limits<std::size_t>::max();
                    }
                    bytes += addition;
                }
            }
            return bytes;
        };
        const auto restorePrefix = [&](const std::vector<std::size_t>& prefixCounts)
        {
            for (std::size_t index = 0; index < count; ++index)
            {
                document[specs[index].Pointer] = BoundedJson::array();
                for (std::size_t item = 0; item < prefixCounts[index]; ++item)
                {
                    document[specs[index].Pointer].push_back(originalArrays[index][item]);
                }
            }
        };
        const auto addUpstream = [&](std::size_t index, std::size_t outputOmitted,
            std::size_t& combined) -> bool
        {
            if (outputOmitted > std::numeric_limits<std::size_t>::max() -
                    specs[index].UpstreamOmitted)
            {
                return false;
            }
            combined = outputOmitted + specs[index].UpstreamOmitted;
            return true;
        };
        const auto measureItem = [&](std::size_t arrayIndex,
            std::size_t itemIndex) -> std::size_t
        {
            auto& measured = encodedItemBytes[arrayIndex];
            if (itemIndex < measured.size())
            {
                return measured[itemIndex];
            }
            const std::size_t minimumBytes = MinimumJsonBytes(
                originalArrays[arrayIndex][itemIndex], maxSerializedBytes,
                sizingStack);
            const std::size_t itemBytes = minimumBytes > maxSerializedBytes
                ? tooLargeItem
                : originalArrays[arrayIndex][itemIndex].dump(-1, ' ', false,
                    BoundedJson::error_handler_t::replace).size();
            measured.push_back(itemBytes);
            return itemBytes;
        };

        std::vector<std::size_t> fullCounts = result.Total;
        prepareMetadata(document, fullCounts, result.OmittedByOutput, false, false);
        std::size_t fullBytes = serializedBaseBytes();
        bool fullDoesNotFit = fullBytes > maxSerializedBytes;
        if (!fullDoesNotFit)
        {
            for (std::size_t arrayIndex = 0; arrayIndex < count && !fullDoesNotFit;
                ++arrayIndex)
            {
                for (std::size_t itemIndex = 0;
                    itemIndex < originalArrays[arrayIndex].size(); ++itemIndex)
                {
                    const std::size_t itemBytes = measureItem(arrayIndex, itemIndex);
                    const std::size_t separatorBytes = itemIndex == 0 ? 0 : 1;
                    if (itemBytes > std::numeric_limits<std::size_t>::max() - separatorBytes)
                    {
                        fullDoesNotFit = true;
                        break;
                    }
                    const std::size_t addition = itemBytes + separatorBytes;
                    if (fullBytes > maxSerializedBytes ||
                        addition > maxSerializedBytes - fullBytes)
                    {
                        fullDoesNotFit = true;
                        break;
                    }
                    fullBytes += addition;
                }
            }
        }
        if (!fullDoesNotFit)
        {
            result.SerializedBytes = fullBytes;
            restorePrefix(fullCounts);
            result.Returned = fullCounts;
            return result;
        }

        result.Truncated = true;
        std::vector<std::size_t> reservedOmissions = result.Total;
        for (std::size_t index = 0; index < count; ++index)
        {
            std::size_t ignored = 0;
            if (!addUpstream(index, reservedOmissions[index], ignored))
            {
                result.Fits = false;
                return result;
            }
        }
        prepareMetadata(document, fullCounts, reservedOmissions, true, true);
        std::vector<std::size_t> prefixCounts(count, 0);
        const std::size_t baseBytes = serializedBaseBytes();
        if (baseBytes > maxSerializedBytes)
        {
            std::vector<std::size_t> noOutputOmissions = result.Total;
            prepareMetadata(document, prefixCounts, noOutputOmissions, true, false);
            result.OmittedByOutput = noOutputOmissions;
            for (std::size_t index = 0; index < count; ++index)
            {
                std::size_t combined = 0;
                if (!addUpstream(index, noOutputOmissions[index], combined))
                {
                    result.Fits = false;
                    return result;
                }
            }
            result.SerializedBytes = serializedBaseBytes();
            result.Fits = result.SerializedBytes <= maxSerializedBytes;
            return result;
        }

        std::size_t bytesUsed = baseBytes;
        for (std::size_t arrayIndex = 0; arrayIndex < count; ++arrayIndex)
        {
            for (std::size_t itemIndex = 0;
                itemIndex < originalArrays[arrayIndex].size(); ++itemIndex)
            {
                const std::size_t itemBytes = measureItem(arrayIndex, itemIndex);
                const std::size_t separatorBytes = itemIndex == 0 ? 0 : 1;
                if (itemBytes > std::numeric_limits<std::size_t>::max() - separatorBytes)
                {
                    break;
                }
                const std::size_t addition = itemBytes + separatorBytes;
                if (bytesUsed > maxSerializedBytes ||
                    addition > maxSerializedBytes - bytesUsed)
                {
                    break;
                }
                bytesUsed += addition;
                ++prefixCounts[arrayIndex];
            }
        }

        result.OmittedByOutput.resize(count);
        for (std::size_t index = 0; index < count; ++index)
        {
            result.OmittedByOutput[index] = result.Total[index] - prefixCounts[index];
        }
        prepareMetadata(document, prefixCounts, result.OmittedByOutput, true, false);
        result.SerializedBytes = addArrayContents(serializedBaseBytes(), prefixCounts);
        if (result.SerializedBytes > maxSerializedBytes)
        {
            // Defensive bounded fallback if a metadata callback violates the
            // reserve contract: emit no details but retain the outcome fields.
            std::fill(prefixCounts.begin(), prefixCounts.end(), 0);
            result.OmittedByOutput = result.Total;
            prepareMetadata(document, prefixCounts, result.OmittedByOutput, true, false);
            result.SerializedBytes = serializedBaseBytes();
            result.Fits = result.SerializedBytes <= maxSerializedBytes;
        }
        restorePrefix(prefixCounts);
        result.Returned = std::move(prefixCounts);
        return result;
    }
}
