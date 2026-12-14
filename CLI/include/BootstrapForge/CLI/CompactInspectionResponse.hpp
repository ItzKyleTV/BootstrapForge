#pragma once

#include <nlohmann/json.hpp>
#include <optional>

namespace BootstrapForge::CLI
{
    // Only the mixed read-only inspection result is transformed. If the
    // compact representation is not smaller or supported, return unchanged.
    [[nodiscard]] nlohmann::ordered_json CompactMixedInspectionResponse(
        const nlohmann::ordered_json& ordinary);

    // Decode a parsed response, not authorization or trusted evidence.
    // Nullopt on malformed/unsupported compact structures.
    [[nodiscard]] std::optional<nlohmann::ordered_json> ExpandMixedInspectionResponse(
        const nlohmann::ordered_json& compact);
}
