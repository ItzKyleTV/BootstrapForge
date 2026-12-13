#include <BootstrapForge/CLI/AgentHostAdmission.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>

#include <algorithm>
#include <string_view>

namespace BootstrapForge::CLI
{
    namespace
    {
        using namespace Infrastructure::Generation;

        bool Identifier(std::string_view value)
        {
            return !value.empty() && value.size() <= 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
                });
        }

        bool Hex(std::string_view value, std::size_t length)
        {
            return value.size() == length &&
                value.find_first_not_of('0') != std::string_view::npos &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
                });
        }

        std::string Digest(std::string_view bytes)
        {
            return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
        }

        bool SameIdentity(const PinnedEditDirectories& expected,
            const PinnedEditDirectories& observed)
        {
            return expected.WorkspaceIdentityBlake3 == observed.WorkspaceIdentityBlake3 &&
                expected.JournalDirectoryIdentityBlake3 == observed.JournalDirectoryIdentityBlake3;
        }
    }

    AgentHostReport ExecuteAdmittedAgentEdit(
        AuthenticatedAgentContext authenticated,
        std::span<const AgentWorkspaceBinding> ownerRegistry,
        AgentHostRequest request,
        const AgentHostLedger& ledger,
        const TrustedDelegatedEditApproval& trustedApproval)
    {
        AgentHostReport report;
        try
        {
            if (!Identifier(authenticated.Principal) ||
                !Identifier(request.WorkspaceAlias) ||
                !Hex(request.RequestId, 32) || !ledger.Claim || !ledger.Finish ||
                !trustedApproval || ownerRegistry.empty() || ownerRegistry.size() > 64)
            {
                report.DiagnosticCode = "HOST_ADMISSION_DENIED";
                return report;
            }

            // Exact principal/alias pair, no ambiguous or caller-supplied paths.
            std::optional<AgentWorkspaceBinding> binding;
            for (const auto& candidate : ownerRegistry)
            {
                if (candidate.Principal != authenticated.Principal ||
                    candidate.Alias != request.WorkspaceAlias)
                    continue;
                if (binding)
                {
                    report.DiagnosticCode = "HOST_ADMISSION_DENIED";
                    return report;
                }
                binding = candidate;
            }
            if (!binding || !Hex(binding->Identity.WorkspaceIdentityBlake3, 64) ||
                !Hex(binding->Identity.JournalDirectoryIdentityBlake3, 64) ||
                !binding->Workspace.is_absolute() ||
                !binding->JournalDirectory.is_absolute())
            {
                report.DiagnosticCode = "HOST_ADMISSION_DENIED";
                return report;
            }

            if (request.ProposalBytes.empty() ||
                request.ProposalBytes.size() > MaximumDelegatedProposalBytes ||
                !Hex(request.ExpectedProposalBlake3, 64) ||
                Digest(request.ProposalBytes) != request.ExpectedProposalBlake3 ||
                CompareDelegatedEditReviews(request.ExpectedReview, request.ExpectedReview) !=
                    DelegatedEditReviewStatus::Ready)
            {
                report.DiagnosticCode = "HOST_INVALID_REQUEST";
                return report;
            }

            const AgentHostClaim claim{
                request.RequestId, authenticated.Principal, request.WorkspaceAlias,
                binding->Identity.WorkspaceIdentityBlake3,
                binding->Identity.JournalDirectoryIdentityBlake3,
                request.ExpectedProposalBlake3, request.ExpectedReview.PlanBlake3,
                "agent-" + request.RequestId + ".bfjournal"};

            report.DiagnosticCode = "HOST_PINNED_IDENTITY_DENIED";
            const bool entered = WithPinnedEditDirectories(binding->Workspace,
                binding->JournalDirectory, [&](const auto& observed)
                {
                    if (!SameIdentity(binding->Identity, observed))
                        return false;
                    report.Admitted = true;
                    // This is the only route to source inspection. A durable
                    // backend must reserve this ID before the native call.
                    const auto reserved = ledger.Claim(claim);
                    if (reserved != AgentHostClaimStatus::Claimed)
                    {
                        report.DiagnosticCode = reserved == AgentHostClaimStatus::Existing
                            ? "HOST_REQUEST_REPLAY" : "HOST_LEDGER_UNAVAILABLE";
                        report.NeedsInspection = reserved != AgentHostClaimStatus::Existing;
                        return true;
                    }
                    report.Claimed = true;
                    DelegatedEditAuthority authority;
                    report.Execution = ExecuteDelegatedEdit(
                        {binding->Workspace, binding->JournalDirectory,
                            claim.JournalFileName, std::move(request.ProposalBytes),
                            request.ExpectedProposalBlake3, std::move(request.ExpectedReview)},
                        authority, [&](const auto& workspace, const auto& journal,
                            const auto& scope, const auto& evidence)
                        {
                            // Independent second binding at the write boundary.
                            if (scope.WorkspaceIdentityBlake3 != observed.WorkspaceIdentityBlake3 ||
                                scope.JournalDirectoryIdentityBlake3 != observed.JournalDirectoryIdentityBlake3 ||
                                scope.JournalFileName != claim.JournalFileName ||
                                scope.ProposalBlake3 != claim.ProposalBlake3 ||
                                scope.Review.PlanBlake3 != claim.PlanBlake3)
                                return false;
                            return trustedApproval(workspace, journal, scope, evidence);
                        });
                    const auto& result = *report.Execution;
                    const bool completed = result.Native && result.Native->Completed &&
                        result.Native->JournalVerified && !result.OutcomeUncertain;
                    report.NeedsInspection = result.OutcomeUncertain ||
                        (result.Native && (result.Native->Partial ||
                            result.Native->WorkspaceChanged || result.Native->JournalPublished ||
                            result.Native->JournalResidualArtifactPossible ||
                            result.Native->TargetResidualArtifactPossible) && !completed);
                    const auto outcome = report.NeedsInspection
                        ? AgentHostOutcome::NeedsInspection
                        : completed ? AgentHostOutcome::Completed : AgentHostOutcome::Rejected;
                    report.OutcomeRecorded = ledger.Finish(claim, outcome, result);
                    report.DiagnosticCode = result.DiagnosticCode;
                    if (!report.OutcomeRecorded)
                    {
                        report.NeedsInspection = true;
                        report.DiagnosticCode = "HOST_OUTCOME_NOT_RECORDED";
                    }
                    return true;
                });
            if (!entered && report.Claimed)
            {
                report.NeedsInspection = true;
                report.DiagnosticCode = "HOST_PINNED_EXECUTION_UNCERTAIN";
            }
            return report;
        }
        catch (...)
        {
            // If the ledger callback threw before reporting a claim, the
            // claim may still have been created. Never retry automatically.
            report.NeedsInspection = report.Admitted;
            report.DiagnosticCode = "HOST_INTERNAL_FAILURE";
            return report;
        }
    }
}
