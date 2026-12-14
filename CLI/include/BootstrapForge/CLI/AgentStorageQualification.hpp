#pragma once

#include <BootstrapForge/CLI/AgentPersistentLedger.hpp>

namespace BootstrapForge::CLI
{
    enum class AgentStorageStatus
    {
        Ready, InvalidConfiguration, DirectoryIdentityDenied,
        WorkspaceOverlapOrUnavailable, PrivateAclDenied, Unavailable
    };

    // Read-only owner-side preflight. Strict profile: private root and records
    // directory are owned by the non-impersonating host account and have
    // protected DACLs granting full inheritable access only to that account
    // and SYSTEM. No permission changes or automatic enrollment.
    // Does not authenticate peer applications, inspect existing record ACLs,
    // or guarantee that ACLs remain unchanged after observation.
    [[nodiscard]] AgentStorageStatus QualifyAgentHostStorage(
        const AgentLedgerBinding& binding,
        std::span<const AgentWorkspaceBinding> ownerRegistry);
}
