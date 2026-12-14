#include <BootstrapForge/CLI/DelegatedEditAuthority.hpp>

#include <algorithm>
#include <string_view>
#include <utility>

namespace BootstrapForge::CLI
{
    namespace
    {
        using Status = DelegatedAuthorityStatus;

        bool IsDigest(std::string_view value)
        {
            return value.size() == 64 &&
                value.find_first_not_of('0') != std::string_view::npos &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                });
        }

        bool SafeJournalLeaf(std::string_view value)
        {
            constexpr std::string_view suffix = ".bfjournal";
            if (value.size() <= suffix.size() || value.size() > 128 ||
                !value.ends_with(suffix))
                return false;
            const auto stem = value.substr(0, value.size() - suffix.size());
            const auto alnum = [](char c) {
                return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9');
            };
            if (!alnum(stem.front()) ||
                !std::all_of(stem.begin(), stem.end(), [&](char c) {
                    return alnum(c) || c == '-' || c == '_';
                }))
                return false;
            std::string upper(stem);
            for (char& c : upper)
                if (c >= 'a' && c <= 'z')
                    c = static_cast<char>(c - 'a' + 'A');
            if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL")
                return false;
            return !(upper.size() == 4 &&
                (upper.starts_with("COM") || upper.starts_with("LPT")) &&
                upper[3] >= '0' && upper[3] <= '9');
        }

        bool ValidScope(const DelegatedEditScope& scope)
        {
            return IsDigest(scope.WorkspaceIdentityBlake3) &&
                IsDigest(scope.ProposalBlake3) &&
                IsDigest(scope.JournalDirectoryIdentityBlake3) &&
                SafeJournalLeaf(scope.JournalFileName) &&
                CompareDelegatedEditReviews(scope.Review, scope.Review) ==
                    DelegatedEditReviewStatus::Ready;
        }
    }

    DelegatedAuthorityStatus DelegatedEditAuthority::Issue(
        DelegatedEditScope scope, Clock::duration lifetime,
        const Approval& trustedApproval)
    {
        {
            std::lock_guard lock(m_mutex);
            if (m_state != State::Empty)
                return Status::AlreadyIssued;
            if (!ValidScope(scope))
                return Status::InvalidScope;
            if (lifetime <= Clock::duration::zero() || lifetime > MaximumLifetime)
                return Status::InvalidLifetime;
            m_state = State::Issuing;
        }

        // No lock is held across a trusted host callback. A concurrent
        // revocation is terminal and cannot be undone by the callback.
        bool approved = false;
        try
        {
            approved = trustedApproval && trustedApproval(scope);
        }
        catch (...)
        {
            approved = false;
        }

        std::lock_guard lock(m_mutex);
        if (m_state == State::Revoked)
            return Status::Revoked;
        if (!approved)
        {
            m_state = State::Revoked;
            return Status::Denied;
        }
        m_scope.emplace(std::move(scope));
        m_expiry = Clock::now() + lifetime;
        m_state = State::Granted;
        return Status::Granted;
    }

    DelegatedAuthorityStatus DelegatedEditAuthority::Consume(
        const DelegatedEditScope& observed)
    {
        std::lock_guard lock(m_mutex);
        switch (m_state)
        {
        case State::Empty:
        case State::Issuing: return Status::NoGrant;
        case State::Consumed: return Status::Consumed;
        case State::Revoked: return Status::Revoked;
        case State::Expired: return Status::Expired;
        case State::Granted: break;
        }
        if (Clock::now() >= m_expiry)
        {
            m_state = State::Expired;
            m_scope.reset();
            return Status::Expired;
        }
        // Burn on every attempted consumption, including a mismatch.
        m_state = State::Consumed;
        auto expected = std::move(*m_scope);
        m_scope.reset();
        if (!ValidScope(observed))
            return Status::InvalidScope;
        if (!(expected == observed))
            return Status::Mismatch;
        if (Clock::now() >= m_expiry)
        {
            m_state = State::Expired;
            return Status::Expired;
        }
        return Status::Authorized;
    }

    void DelegatedEditAuthority::Revoke()
    {
        std::lock_guard lock(m_mutex);
        if (m_state != State::Consumed && m_state != State::Expired)
        {
            m_state = State::Revoked;
            m_scope.reset();
        }
    }
}
