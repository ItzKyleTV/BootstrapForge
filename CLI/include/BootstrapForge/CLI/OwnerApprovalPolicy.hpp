#pragma once

#include <BootstrapForge/CLI/OwnerReviewEvidence.hpp>
#include <BootstrapForge/CLI/AgentHostAdmission.hpp>
#include <algorithm>
#include <chrono>
#include <functional>
#include <set>
#include <utility>

namespace BootstrapForge::CLI
{
    enum class OwnerReviewMode { Manual, Delegated };

    // Trusted owner-side session policy, not a wire/configuration field.
    // No automatic default allowance. The launcher must bind the selected
    // authenticated principal and enrolled workspace independently.
    struct OwnerApprovalPolicy final
    {
        using Clock = std::chrono::steady_clock;
        OwnerReviewMode Mode = OwnerReviewMode::Manual;
        AgentWorkspaceBinding Binding;
        std::vector<std::string> AllowedExistingTargets;
        std::size_t MaximumTargets = 1;
        std::size_t MaximumContentBytes = 64u * 1024u;
        Clock::time_point ExpiresAt{};
    };

    enum class OwnerApprovalDecision
    {
        Allowed, InvalidPolicy, ScopeDenied, EvidenceDenied, ReviewDenied, Expired
    };

    // The manual callback must be an actual trusted owner interaction.
    // Neither this policy nor a successful decision replaces native single-use
    // authority, fresh pinned validation, durable claim or journal publication.
    using OwnerManualReview = std::function<bool(std::string_view)>;

    [[nodiscard]] inline OwnerApprovalDecision EvaluateOwnerApproval(
        const OwnerApprovalPolicy& policy,
        std::string_view authenticatedPrincipal,
        std::string_view enrolledAlias,
        const std::filesystem::path& workspace,
        const std::filesystem::path& journalDirectory,
        const DelegatedEditScope& scope,
        const Infrastructure::Generation::PinnedEditBatchEvidence& evidence,
        const OwnerManualReview& manualReview = {})
    {
        using Decision = OwnerApprovalDecision;
        using Clock = OwnerApprovalPolicy::Clock;
        try
        {
            const auto now = Clock::now();
            const auto expiry = policy.ExpiresAt;
            if (expiry <= now) return Decision::Expired;
            if (expiry - now > std::chrono::hours(8) ||
                (policy.Mode != OwnerReviewMode::Manual && policy.Mode != OwnerReviewMode::Delegated) ||
                policy.MaximumTargets == 0 || policy.MaximumTargets > MaximumDelegatedReviewTargets ||
                policy.MaximumContentBytes == 0 ||
                policy.MaximumContentBytes > MaximumOwnerReviewContentBytes ||
                policy.AllowedExistingTargets.empty() || policy.AllowedExistingTargets.size() > 256)
                return Decision::InvalidPolicy;
            const auto identifier = [](std::string_view value) {
                return !value.empty() && value.size() <= 64 &&
                    value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == value.npos;
            };
            if (!identifier(policy.Binding.Principal) || !identifier(policy.Binding.Alias) ||
                !policy.Binding.Workspace.is_absolute() || !policy.Binding.JournalDirectory.is_absolute() ||
                !OwnerReviewDetail::DigestSyntax(policy.Binding.Identity.WorkspaceIdentityBlake3) ||
                !OwnerReviewDetail::DigestSyntax(policy.Binding.Identity.JournalDirectoryIdentityBlake3))
                return Decision::InvalidPolicy;
            std::set<std::string> allowed, folded;
            for (const auto& path : policy.AllowedExistingTargets)
            {
                // Reuse native review path restrictions; allow exact spelling
                // only, not globs, directory prefixes or path normalization.
                DelegatedEditReview check{std::string(64, 'a'),
                    {{path, std::string(64, 'b'), std::string(64, 'c')}}};
                if (CompareDelegatedEditReviews(check, check) != DelegatedEditReviewStatus::Ready ||
                    !allowed.insert(path).second)
                    return Decision::InvalidPolicy;
                auto lower = path;
                for (char& c : lower) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
                if (!folded.insert(lower).second) return Decision::InvalidPolicy;
            }
            if (authenticatedPrincipal != policy.Binding.Principal || enrolledAlias != policy.Binding.Alias ||
                workspace.native() != policy.Binding.Workspace.native() ||
                journalDirectory.native() != policy.Binding.JournalDirectory.native() ||
                scope.WorkspaceIdentityBlake3 != policy.Binding.Identity.WorkspaceIdentityBlake3 ||
                scope.JournalDirectoryIdentityBlake3 != policy.Binding.Identity.JournalDirectoryIdentityBlake3 ||
                scope.Review.OrderedTargets.size() > policy.MaximumTargets ||
                CompareDelegatedEditReviews(scope.Review, scope.Review) != DelegatedEditReviewStatus::Ready)
                return Decision::ScopeDenied;
            // AgentHostAdmission derives this leaf from a nonzero request ID.
            const auto& leaf = scope.JournalFileName;
            if (leaf.size() != 6 + 32 + 10 || !leaf.starts_with("agent-") || !leaf.ends_with(".bfjournal"))
                return Decision::ScopeDenied;
            const auto requestId = std::string_view(leaf).substr(6, 32);
            if (requestId.find_first_not_of("0123456789abcdef") != requestId.npos ||
                requestId.find_first_not_of('0') == requestId.npos)
                return Decision::ScopeDenied;
            for (const auto& target : scope.Review.OrderedTargets)
                if (!allowed.contains(target.Path)) return Decision::ScopeDenied;
            if (evidence.OrderedTargets.size() != scope.Review.OrderedTargets.size())
                return Decision::EvidenceDenied;
            std::size_t remaining = policy.MaximumContentBytes;
            for (const auto& target : evidence.OrderedTargets)
            {
                if (target.OriginalContent.size() > remaining) return Decision::EvidenceDenied;
                remaining -= target.OriginalContent.size();
                if (target.ProposedContent.size() > remaining) return Decision::EvidenceDenied;
                remaining -= target.ProposedContent.size();
            }
            const auto review = BuildOwnerReviewEvidence(workspace, journalDirectory, scope, evidence);
            if (!review) return Decision::EvidenceDenied;
            if (Clock::now() >= expiry) return Decision::Expired;
            if (policy.Mode == OwnerReviewMode::Manual && (!manualReview || !manualReview(*review)))
                return Decision::ReviewDenied;
            // A long manual review must not extend the delegated session.
            return Clock::now() >= expiry ? Decision::Expired : Decision::Allowed;
        }
        catch (...) { return Decision::ReviewDenied; }
    }
}
