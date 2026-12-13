#pragma once

#include <BootstrapForge/CLI/AgentRequestCodec.hpp>

namespace BootstrapForge::CLI
{
    // Explicitly owner-configured local Windows account SID to principal
    // mapping. A Windows SID identifies an account, not an AI application.
    struct AgentLocalPipeBinding final
    {
        std::string PipeSuffix;
        std::wstring AllowedUserSid;
        std::string Principal;
    };

    enum class AgentLocalPipeStatus
    {
        Responded, InvalidConfiguration, Unavailable, TransportFailure,
        PeerDenied, ResponseLost
    };

    enum class AgentLocalClientStatus
    {
        Responded, InvalidRequest, Unavailable, ServerIdentityDenied, OutcomeUnknown
    };

    struct AgentLocalClientResult final
    {
        AgentLocalClientStatus Status = AgentLocalClientStatus::Unavailable;
        std::string Response;
    };

    // The process handle must be obtained from a trusted launch boundary,
    // retained by the caller, and have PROCESS_QUERY_LIMITED_INFORMATION
    // and SYNCHRONIZE. A PID or a caller-selected executable path is not
    // sufficient. No request bytes are sent until the live pipe server is
    // matched to that process. No automatic resubmission after a write.
    [[nodiscard]] AgentLocalClientResult ExchangeAgentLocalPipe(
        std::string_view pipeSuffix, std::string_view requestBytes,
        void* trustedServerProcess);

    // One connection, one message, no listener loop. Rejects remote clients.
    // Call only from an owner-controlled host with a dedicated trusted thread.
    // A failed response never authorizes retry; inspect persistent records.
    [[nodiscard]] AgentLocalPipeStatus ServeOneAgentLocalPipe(
        AgentLocalPipeBinding binding,
        std::span<const AgentWorkspaceBinding> ownerRegistry,
        const AgentHostLedger& ledger,
        const TrustedDelegatedEditApproval& trustedApproval);
}
