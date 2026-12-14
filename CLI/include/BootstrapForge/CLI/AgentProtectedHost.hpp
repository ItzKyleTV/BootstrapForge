#pragma once

#include <BootstrapForge/CLI/AgentLocalPipe.hpp>
#include <BootstrapForge/CLI/AgentStorageQualification.hpp>

namespace BootstrapForge::CLI
{
    // Trusted owner configuration, never populated by the wire decoder.
    struct AgentProtectedHostConfiguration final
    {
        AgentLedgerBinding Ledger;
        std::vector<AgentWorkspaceBinding> Workspaces;
        std::vector<AgentLocalPipeBinding> Peers;
    };

    enum class AgentProtectedHostStatus
    {
        Ready, InvalidConfiguration, PeerIdentityDenied, StorageDenied, Unavailable
    };

    struct AgentProtectedHostReport final
    {
        AgentProtectedHostStatus Qualification = AgentProtectedHostStatus::Unavailable;
        std::optional<AgentLocalPipeStatus> Transport;
    };

    // Checks canonical distinct account SIDs, one-to-one principal/pipe
    // mappings, complete workspace registration, and storage preflight.
    // Does not create accounts, attest their privileges, or prove that an
    // application owns the account. Owner must provision isolated accounts.
    [[nodiscard]] AgentProtectedHostStatus QualifyAgentProtectedHost(
        const AgentProtectedHostConfiguration& configuration);

    // One-shot owner-controlled entry point, with a copied configuration.
    // Storage is rechecked before reservation and around explicit approval,
    // and before outcome publication. No automatic listener or CLI switch.
    [[nodiscard]] AgentProtectedHostReport ServeOneProtectedAgentPipe(
        AgentProtectedHostConfiguration configuration,
        std::string_view principal,
        const TrustedDelegatedEditApproval& trustedApproval);
}
