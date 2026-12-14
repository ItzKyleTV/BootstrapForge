#pragma once

#include <BootstrapForge/CLI/OwnerApprovalPolicy.hpp>
#include <BootstrapForge/CLI/AgentProtectedHostLaunch.hpp>
#include <algorithm>
#include <mutex>

namespace BootstrapForge::CLI
{
    // Observation only: bind an independently supplied owner policy to exact
    // decoded configuration bytes. No OS/account/storage qualification or
    // service activation here. The current callback lacks the request alias,
    // so require precisely one registered workspace for the selected principal.
    [[nodiscard]] inline bool MatchOwnerPolicyToLaunch(
        std::string_view configurationBytes,
        const ProtectedHostLaunchPolicy& launch,
        const OwnerApprovalPolicy& policy)
    {
        try
        {
            if (launch.Principal != policy.Binding.Principal) return false;
            const auto decoded = DecodeProtectedHostConfiguration(
                configurationBytes, launch.ExpectedConfigurationBlake3);
            if (decoded.Status != ProtectedHostConfigurationStatus::Ready ||
                !decoded.Configuration) return false;
            const auto& config = *decoded.Configuration;
            if (std::count_if(config.Peers.begin(), config.Peers.end(),
                [&](const auto& peer){return peer.Principal == launch.Principal;}) != 1)
                return false;
            const AgentWorkspaceBinding* selected = nullptr;
            for (const auto& entry : config.Workspaces)
            {
                if (entry.Principal != launch.Principal) continue;
                if (selected) return false;
                selected = &entry;
            }
            return selected && selected->Alias == policy.Binding.Alias &&
                selected->Workspace.native() == policy.Binding.Workspace.native() &&
                selected->JournalDirectory.native() == policy.Binding.JournalDirectory.native() &&
                selected->Identity.WorkspaceIdentityBlake3 ==
                    policy.Binding.Identity.WorkspaceIdentityBlake3 &&
                selected->Identity.JournalDirectoryIdentityBlake3 ==
                    policy.Binding.Identity.JournalDirectoryIdentityBlake3;
        }
        catch (...) { return false; }
    }

    // Immutable owner-selected policy snapshot, one review attempt per
    // session. No request-derived policy and no serialized approval token.
    // Revocation before a successful decision prevents that decision. Once
    // returned, approval may already be consumed by the native executor:
    // this is not a cancellation mechanism or rollback guarantee.
    class OwnerApprovalSession final
    {
    public:
        explicit OwnerApprovalSession(OwnerApprovalPolicy policy)
            : m_policy(std::move(policy)) {}
        OwnerApprovalSession(const OwnerApprovalSession&) = delete;
        OwnerApprovalSession& operator=(const OwnerApprovalSession&) = delete;

        [[nodiscard]] bool Review(
            std::string_view principal, std::string_view alias,
            const std::filesystem::path& workspace,
            const std::filesystem::path& journal,
            const DelegatedEditScope& scope,
            const Infrastructure::Generation::PinnedEditBatchEvidence& evidence,
            const OwnerManualReview& manual = {})
        {
            {
                std::lock_guard guard(m_mutex);
                if (m_state != State::Unused) return false;
                m_state = State::Evaluating;
            }
            const auto decision = EvaluateOwnerApproval(m_policy, principal, alias,
                workspace, journal, scope, evidence, manual);
            std::lock_guard guard(m_mutex);
            if (m_state != State::Evaluating) return false;
            m_state = State::Finished;
            return decision == OwnerApprovalDecision::Allowed &&
                OwnerApprovalPolicy::Clock::now() < m_policy.ExpiresAt;
        }

        void Revoke()
        {
            std::lock_guard guard(m_mutex);
            m_state = State::Revoked;
        }

    private:
        enum class State { Unused, Evaluating, Finished, Revoked };
        const OwnerApprovalPolicy m_policy;
        std::mutex m_mutex;
        State m_state = State::Unused;
    };

    // Owner-side integration point for the existing one-shot launcher.
    // Manual mode deliberately unavailable on this live route until an
    // independent owner-review stage exists; no automatic fallback.
    // This function must NOT be exposed as a requester command or public
    // command-line switch. A trusted installed launcher and independently
    // protected owner policy are still required. No production deployment.
    [[nodiscard]] inline ProtectedHostLaunchReport ServeOneOwnerPolicyProtectedHost(
        std::string_view configurationBytes,
        ProtectedHostLaunchPolicy launch,
        OwnerApprovalPolicy owner)
    {
        ProtectedHostLaunchReport refused;
        refused.Status = ProtectedHostLaunchStatus::InvalidPolicy;
        try
        {
            if (owner.Mode != OwnerReviewMode::Delegated ||
                owner.ExpiresAt <= OwnerApprovalPolicy::Clock::now() ||
                !MatchOwnerPolicyToLaunch(configurationBytes, launch, owner))
                return refused;
            // Preserve the exact independently checked configuration across
            // the synchronous call. No alias inference from observed paths.
            const std::string bytes(configurationBytes);
            if (!MatchOwnerPolicyToLaunch(bytes, launch, owner)) return refused;
            const auto principal = owner.Binding.Principal;
            const auto alias = owner.Binding.Alias;
            OwnerApprovalSession session(std::move(owner));
            return ServeOneConfiguredProtectedHost(bytes, std::move(launch),
                [&](const auto& workspace, const auto& journal, const auto& scope,
                    const auto& evidence) {
                    return session.Review(principal, alias, workspace, journal,
                        scope, evidence);
                });
        }
        catch (...) { return {}; }
    }
}
