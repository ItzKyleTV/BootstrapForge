#pragma once

#include <BootstrapForge/CLI/AgentHostAdmission.hpp>

namespace BootstrapForge::CLI
{
    // Schema 1, a single complete UTF-8 JSON message. Framing, peer
    // authentication and admission are separate transport responsibilities.
    inline constexpr std::size_t MaximumAgentRequestBytes = 2u * 1024u * 1024u;
    enum class AgentRequestDecodeStatus
    {
        Ready, InvalidMessage, LimitExceeded, UnsupportedSchema, InvalidEvidence
    };
    struct AgentRequestDecodeResult final
    {
        AgentRequestDecodeStatus Status = AgentRequestDecodeStatus::InvalidMessage;
        std::optional<AgentHostRequest> Request;
    };

    // Reject unknown/duplicate fields, including purported auth or approval
    // data. Does not perform I/O or grant permission.
    [[nodiscard]] AgentRequestDecodeResult DecodeAgentEditRequest(std::string_view bytes);

    // Bounded response projection. Deliberately excludes source bytes, paths,
    // native exception detail, and other callers' request records.
    [[nodiscard]] std::string EncodeAgentEditResponse(const AgentHostReport& report);
}
