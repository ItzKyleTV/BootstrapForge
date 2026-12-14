#pragma once

#include <BootstrapForge/CLI/DelegatedEditExecution.hpp>

#include <span>
#include <string>
#include <vector>

namespace BootstrapForge::CLI
{
    // Supplied by the trusted authentication boundary, never decoded from
    // a request body. This component does not authenticate a connection.
    struct AuthenticatedAgentContext final
    {
        std::string Principal;
    };

    // Owner-enrolled configuration. Identity digests are obtained during
    // explicit enrollment using WithPinnedEditDirectories.
    struct AgentWorkspaceBinding final
    {
        std::string Alias;
        std::string Principal;
        std::filesystem::path Workspace;
        std::filesystem::path JournalDirectory;
        Infrastructure::Generation::PinnedEditDirectories Identity;
    };

    // Wire-facing data has no filesystem root, journal path or approval flag.
    struct AgentHostRequest final
    {
        std::string RequestId;
        std::string WorkspaceAlias;
        std::string ProposalBytes;
        std::string ExpectedProposalBlake3;
        DelegatedEditReview ExpectedReview;
    };

    struct AgentHostClaim final
    {
        std::string RequestId;
        std::string Principal;
        std::string WorkspaceAlias;
        std::string WorkspaceIdentityBlake3;
        std::string JournalDirectoryIdentityBlake3;
        std::string ProposalBlake3;
        std::string PlanBlake3;
        std::string JournalFileName;
    };

    enum class AgentHostClaimStatus { Claimed, Existing, Unavailable };
    enum class AgentHostOutcome { Completed, Rejected, NeedsInspection };

    // A trusted host-owned durable backend must atomically reserve a request
    // identity before returning Claimed. It must never clear a claim on
    // failure. Failed outcome persistence is treated as uncertain.
    struct AgentHostLedger final
    {
        std::function<AgentHostClaimStatus(const AgentHostClaim&)> Claim;
        std::function<bool(const AgentHostClaim&, AgentHostOutcome,
            const DelegatedEditExecutionReport&)> Finish;
    };

    struct AgentHostReport final
    {
        std::string DiagnosticCode;
        bool Admitted = false;
        bool Claimed = false;
        bool OutcomeRecorded = false;
        bool NeedsInspection = false;
        std::optional<DelegatedEditExecutionReport> Execution;
    };

    // Trusted in-process entry point only. Authenticated context, registry,
    // ledger and write approver must be supplied by the owner-controlled
    // host, not by the remote requester. No arbitrary command dispatch.
    [[nodiscard]] AgentHostReport ExecuteAdmittedAgentEdit(
        AuthenticatedAgentContext authenticated,
        std::span<const AgentWorkspaceBinding> ownerRegistry,
        AgentHostRequest request,
        const AgentHostLedger& ledger,
        const TrustedDelegatedEditApproval& trustedApproval);
}
