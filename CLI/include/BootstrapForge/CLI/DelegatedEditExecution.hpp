#pragma once

#include <BootstrapForge/CLI/DelegatedEditAuthority.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace BootstrapForge::CLI
{
    struct DelegatedEditRequest final
    {
        std::filesystem::path Workspace;
        std::filesystem::path JournalDirectory;
        std::string JournalFileName;
        std::string ProposalBytes;
        std::string ExpectedProposalBlake3;
        DelegatedEditReview ExpectedReview;
    };

    struct DelegatedEditExecutionReport final
    {
        std::string DiagnosticCode;
        std::optional<DelegatedAuthorityStatus> AuthorityStatus;
        bool NativeCallInvoked = false;
        bool OutcomeUncertain = false;
        std::optional<Infrastructure::Generation::RecoveryJournalBackedExecutionResult> Native;
    };

    // Only a trusted, owner-controlled in-process host may supply the approver.
    // Evidence borrows native snapshots only during the synchronous callback.
    // Request data never grants authority; the host must actually review the
    // scope, the requested destination, and the exact before/after bytes.
    using TrustedDelegatedEditApproval = std::function<bool(
        const std::filesystem::path& canonicalWorkspace,
        const std::filesystem::path& requestedJournalDirectory,
        const DelegatedEditScope&,
        const Infrastructure::Generation::PinnedEditBatchEvidence&)>;

    inline constexpr std::size_t MaximumDelegatedProposalBytes = 1024u * 1024u;

    // No CLI switch or remote transport. The single-use authority is owned
    // by the host. A consumed authority cannot execute a second request.
    [[nodiscard]] DelegatedEditExecutionReport ExecuteDelegatedEdit(
        DelegatedEditRequest request,
        DelegatedEditAuthority& authority,
        const TrustedDelegatedEditApproval& trustedApproval);
}
