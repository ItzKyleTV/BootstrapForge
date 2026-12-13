#pragma once

#include <BootstrapForge/CLI/AgentProtectedHost.hpp>
#include <string_view>

namespace BootstrapForge::CLI
{
    inline constexpr std::size_t MaximumProtectedHostConfigurationBytes = 128u * 1024u;

    enum class ProtectedHostConfigurationStatus
    {
        Ready, InvalidMessage, LimitExceeded, UnsupportedSchema,
        FingerprintMismatch, InvalidConfiguration, UnsupportedPlatform
    };

    struct ProtectedHostConfigurationDecodeResult final
    {
        ProtectedHostConfigurationStatus Status = ProtectedHostConfigurationStatus::InvalidMessage;
        std::optional<AgentProtectedHostConfiguration> Configuration;
    };

    // Trusted launcher input only. expectedBlake3 must come independently
    // from the owner-controlled launch boundary, never from the document
    // or an agent request. Matching bytes alone do not authenticate origin.
    // No file opens, account enrollment, storage qualification or approval.
    [[nodiscard]] ProtectedHostConfigurationDecodeResult DecodeProtectedHostConfiguration(
        std::string_view bytes, std::string_view expectedBlake3);
}
