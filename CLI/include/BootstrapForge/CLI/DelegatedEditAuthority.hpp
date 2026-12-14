#pragma once

#include <BootstrapForge/CLI/DelegatedEditReview.hpp>

#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace BootstrapForge::CLI
{
    // Digests must come from trusted native observations, not from the agent.
    // The workspace digest includes its canonical path and physical identity;
    // the journal-directory digest identifies the pinned destination directory.
    struct DelegatedEditScope final
    {
        std::string WorkspaceIdentityBlake3;
        std::string ProposalBlake3;
        DelegatedEditReview Review;
        std::string JournalDirectoryIdentityBlake3;
        std::string JournalFileName;

        bool operator==(const DelegatedEditScope&) const = default;
    };

    enum class DelegatedAuthorityStatus
    {
        Granted, Authorized, InvalidScope, InvalidLifetime, Denied,
        AlreadyIssued, NoGrant, Expired, Mismatch, Consumed, Revoked
    };

    // Process-local, single-issue, single-consumption authority. Not a
    // transport, authentication mechanism, or serialized bearer token.
    // Only an owner-controlled host may construct/issue this authority.
    class DelegatedEditAuthority final
    {
    public:
        using Clock = std::chrono::steady_clock;
        using Approval = std::function<bool(const DelegatedEditScope&)>;
        static constexpr auto MaximumLifetime = std::chrono::minutes(5);

        DelegatedEditAuthority() = default;
        DelegatedEditAuthority(const DelegatedEditAuthority&) = delete;
        DelegatedEditAuthority& operator=(const DelegatedEditAuthority&) = delete;

        [[nodiscard]] DelegatedAuthorityStatus Issue(
            DelegatedEditScope scope, Clock::duration lifetime,
            const Approval& trustedApproval);
        // A mismatch/invalid observation burns the grant. Consumption must
        // occur once, before native execution, using fresh trusted evidence.
        [[nodiscard]] DelegatedAuthorityStatus Consume(
            const DelegatedEditScope& observed);
        void Revoke();

    private:
        enum class State { Empty, Issuing, Granted, Consumed, Revoked, Expired };
        std::mutex m_mutex;
        State m_state = State::Empty;
        std::optional<DelegatedEditScope> m_scope;
        Clock::time_point m_expiry{};
    };
}
