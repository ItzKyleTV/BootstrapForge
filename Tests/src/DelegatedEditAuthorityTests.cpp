#include <BootstrapForge/CLI/DelegatedEditAuthority.hpp>

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace
{
    using namespace BootstrapForge::CLI;
    using namespace std::chrono_literals;
    using Status = DelegatedAuthorityStatus;

    void Require(bool condition, const char* message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    DelegatedEditScope Scope()
    {
        return {
            std::string(64, 'a'), std::string(64, 'b'),
            {std::string(64, 'c'), {
                {"src/A.cpp", std::string(64, 'd'), std::string(64, 'e')},
                {"src/B.cpp", std::string(64, '1'), std::string(64, '2')}}},
            std::string(64, 'f'), "review-01.bfjournal"};
    }

    const auto approve = [](const DelegatedEditScope&) { return true; };

    void TestLifecycle()
    {
        const auto scope = Scope();
        DelegatedEditAuthority authority;
        Require(authority.Consume(scope) == Status::NoGrant, "missing grant");
        int calls = 0;
        Require(authority.Issue(scope, 1min, [&](const auto& presented) {
            ++calls;
            Require(presented == scope, "owner received incorrect scope");
            Require(authority.Consume(scope) == Status::NoGrant, "issuance not complete");
            return true;
        }) == Status::Granted && calls == 1, "issue failed");
        Require(authority.Issue(scope, 1min, approve) == Status::AlreadyIssued, "reissue");
        Require(authority.Consume(scope) == Status::Authorized, "exact scope denied");
        Require(authority.Consume(scope) == Status::Consumed, "replay accepted");
        authority.Revoke();
        Require(authority.Consume(scope) == Status::Consumed, "revoke revived consumed grant");
    }

    void TestInvalid()
    {
        const auto scope = Scope();
        DelegatedEditAuthority authority;
        int calls = 0;
        const auto callback = [&](const auto&) { ++calls; return true; };
        Require(authority.Issue(scope, 0s, callback) == Status::InvalidLifetime, "zero lifetime");
        Require(authority.Issue(scope, -1s, callback) == Status::InvalidLifetime, "negative lifetime");
        Require(authority.Issue(scope, 5min + 1s, callback) == Status::InvalidLifetime, "long lifetime");
        for (const auto* leaf : {"../x.bfjournal", "CON.bfjournal", "lpt1.bfjournal",
                 "x:y.bfjournal", ".bfjournal", "a.txt", "a.bfjournal ", "a.b.BFjournal"})
        {
            auto bad = scope;
            bad.JournalFileName = leaf;
            Require(authority.Issue(bad, 1min, callback) == Status::InvalidScope, "unsafe journal leaf");
        }
        auto bad = scope;
        bad.WorkspaceIdentityBlake3 = std::string(64, '0');
        Require(authority.Issue(bad, 1min, callback) == Status::InvalidScope, "zero digest");
        bad = scope;
        bad.Review.OrderedTargets.clear();
        Require(authority.Issue(bad, 1min, callback) == Status::InvalidScope, "empty targets");
        Require(calls == 0, "invalid scope prompted owner");
        Require(authority.Issue(scope, 5min, callback) == Status::Granted, "maximum lifetime");
    }

    void TestBinding()
    {
        const auto scope = Scope();
        const auto mismatch = [&](auto mutate) {
            DelegatedEditAuthority authority;
            Require(authority.Issue(scope, 1min, approve) == Status::Granted, "grant");
            auto observed = scope;
            mutate(observed);
            Require(authority.Consume(observed) == Status::Mismatch, "changed binding accepted");
            Require(authority.Consume(scope) == Status::Consumed, "mismatch did not burn grant");
        };
        mismatch([](auto& x){ x.WorkspaceIdentityBlake3[0] = 'b'; });
        mismatch([](auto& x){ x.ProposalBlake3[0] = 'c'; });
        mismatch([](auto& x){ x.Review.PlanBlake3[0] = 'd'; });
        mismatch([](auto& x){ x.JournalDirectoryIdentityBlake3[0] = 'a'; });
        mismatch([](auto& x){ x.JournalFileName = "different.bfjournal"; });
        mismatch([](auto& x){ x.Review.OrderedTargets[0].Path = "src/C.cpp"; });
        mismatch([](auto& x){ x.Review.OrderedTargets[0].OriginalBlake3[0] = 'a'; });
        mismatch([](auto& x){ x.Review.OrderedTargets[0].ProposedBlake3[0] = 'a'; });
        mismatch([](auto& x){ std::swap(x.Review.OrderedTargets[0], x.Review.OrderedTargets[1]); });
        mismatch([](auto& x){ x.Review.OrderedTargets.pop_back(); });

        DelegatedEditAuthority authority;
        Require(authority.Issue(scope, 1min, approve) == Status::Granted, "grant");
        auto invalid = scope;
        invalid.ProposalBlake3.clear();
        Require(authority.Consume(invalid) == Status::InvalidScope, "invalid observation");
        Require(authority.Consume(scope) == Status::Consumed, "invalid observation replay");
    }

    void TestDenialAndExpiry()
    {
        const auto scope = Scope();
        DelegatedEditAuthority denied;
        Require(denied.Issue(scope, 1min, {}) == Status::Denied, "absent approver");
        Require(denied.Consume(scope) == Status::Revoked, "denied grant usable");
        Require(denied.Issue(scope, 1min, approve) == Status::AlreadyIssued, "denial reissue");

        DelegatedEditAuthority exception;
        Require(exception.Issue(scope, 1min, [](const auto&) -> bool {
            throw std::runtime_error("host failure");
        }) == Status::Denied, "exception granted approval");

        DelegatedEditAuthority revoked;
        Require(revoked.Issue(scope, 1min, [&](const auto&) {
            revoked.Revoke();
            return true;
        }) == Status::Revoked, "revocation during approval lost");
        Require(revoked.Consume(scope) == Status::Revoked, "revoked grant usable");

        DelegatedEditAuthority laterRevoked;
        Require(laterRevoked.Issue(scope, 1min, approve) == Status::Granted, "grant");
        laterRevoked.Revoke();
        Require(laterRevoked.Consume(scope) == Status::Revoked, "post-issue revoke");

        DelegatedEditAuthority expired;
        Require(expired.Issue(scope, 1ms, approve) == Status::Granted, "short grant");
        std::this_thread::sleep_for(20ms);
        Require(expired.Consume(scope) == Status::Expired, "expired grant accepted");
        Require(expired.Consume(scope) == Status::Expired, "expiry not terminal");
    }

    void TestConcurrentConsumption()
    {
        const auto scope = Scope();
        DelegatedEditAuthority authority;
        Require(authority.Issue(scope, 1min, approve) == Status::Granted, "grant");
        std::atomic<int> authorized{0};
        std::atomic<int> consumed{0};
        auto attempt = [&] {
            const auto status = authority.Consume(scope);
            if (status == Status::Authorized) ++authorized;
            if (status == Status::Consumed) ++consumed;
        };
        std::jthread first(attempt);
        std::jthread second(attempt);
        first.join();
        second.join();
        Require(authorized == 1 && consumed == 1, "concurrent replay accepted");
    }
}

int main()
{
    try
    {
        TestLifecycle();
        TestInvalid();
        TestBinding();
        TestDenialAndExpiry();
        TestConcurrentConsumption();
        std::cout << "PASS: delegated authority lifecycle, binding, expiry, denial and replay\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
