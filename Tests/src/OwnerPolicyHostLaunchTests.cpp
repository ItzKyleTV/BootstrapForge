#include <BootstrapForge/CLI/OwnerPolicyHostLaunch.hpp>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace BootstrapForge::CLI;
    using namespace BootstrapForge::Infrastructure::Generation;
    using Json = nlohmann::ordered_json;
    void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
    void Run()
    {
        const Json identity{{"workspaceBlake3", std::string(64, 'a')},
            {"directoryBlake3", std::string(64, 'b')}};
        Json config{{"schemaVersion", 1},
            {"ledger", {{"root", "C:/Private Fixture"}, {"recordsDirectory", "C:/Private Fixture/records"},
                {"identity", identity}}},
            {"peers", Json::array({{{"principal", "peer"}, {"pipeSuffix", "fixture-peer"},
                {"accountSid", "S-1-5-21-101-202-303-1008"}}})},
            {"workspaces", Json::array({{{"alias", "qualification"}, {"principal", "peer"},
                {"workspace", "C:/Fixture"}, {"journalDirectory", "C:/Fixture/journals"},
                {"identity", identity}}})}};
        const auto bytes = config.dump();
        ProtectedHostLaunchPolicy launch{OwnerReviewDetail::Digest(bytes),
            L"S-1-5-21-101-202-303-1007", "peer"};
        const auto decoded = DecodeProtectedHostConfiguration(bytes, launch.ExpectedConfigurationBlake3);
        Require(decoded.Configuration.has_value(), "fixture decode");
        OwnerApprovalPolicy owner;
        owner.Binding = decoded.Configuration->Workspaces.front();
        owner.AllowedExistingTargets = {"src/example.txt"};
        owner.ExpiresAt = OwnerApprovalPolicy::Clock::now() + std::chrono::minutes(5);
        Require(MatchOwnerPolicyToLaunch(bytes, launch, owner), "valid binding");
        Require(!MatchOwnerPolicyToLaunch(bytes + " ", launch, owner), "modified bytes");
        auto bad = owner; bad.Binding.Alias = "other";
        Require(!MatchOwnerPolicyToLaunch(bytes, launch, bad), "wrong alias");
        bad = owner; bad.Binding.Principal = "other";
        Require(!MatchOwnerPolicyToLaunch(bytes, launch, bad), "wrong principal");
        bad = owner; bad.Binding.Workspace /= "other";
        Require(!MatchOwnerPolicyToLaunch(bytes, launch, bad), "wrong path");
        bad = owner; bad.Binding.Identity.JournalDirectoryIdentityBlake3[0] = 'c';
        Require(!MatchOwnerPolicyToLaunch(bytes, launch, bad), "wrong directory identity");
        auto second = config["workspaces"][0];
        second["alias"] = "other";
        config["workspaces"].push_back(second);
        const auto ambiguous = config.dump();
        auto ambiguousLaunch = launch;
        ambiguousLaunch.ExpectedConfigurationBlake3 = OwnerReviewDetail::Digest(ambiguous);
        Require(!MatchOwnerPolicyToLaunch(ambiguous, ambiguousLaunch, owner), "ambiguous alias accepted");

        // Only refusal paths of the serving wrapper are exercised. No pipe
        // creation, ledger reservation, native edit, or account change.
        const auto manual = ServeOneOwnerPolicyProtectedHost(bytes, launch, owner);
        Require(manual.Status == ProtectedHostLaunchStatus::InvalidPolicy && !manual.ServeInvoked,
            "manual live route enabled");
        owner.Mode = OwnerReviewMode::Delegated;
        const auto wrong = ServeOneOwnerPolicyProtectedHost(bytes + " ", launch, owner);
        Require(wrong.Status == ProtectedHostLaunchStatus::InvalidPolicy && !wrong.ServeInvoked,
            "changed config served");

        auto expired = owner;
        expired.ExpiresAt = OwnerApprovalPolicy::Clock::now();
        const auto expiredReport = ServeOneOwnerPolicyProtectedHost(bytes, launch, expired);
        Require(expiredReport.Status == ProtectedHostLaunchStatus::InvalidPolicy && !expiredReport.ServeInvoked,
            "expired policy served");
        const auto wrongAccount = ServeOneOwnerPolicyProtectedHost(bytes, launch, owner);
        Require(wrongAccount.Status == ProtectedHostLaunchStatus::AccountDenied &&
            !wrongAccount.ServeInvoked, "synthetic host identity accepted");

        GenerationPreparedEditSnapshot target{"src/example.txt", "before", "after",
            OwnerReviewDetail::Digest("before"), OwnerReviewDetail::Digest("after")};
        DelegatedEditScope scope{std::string(64, 'a'), std::string(64, 'c'),
            {std::string(64, 'd'), {{"src/example.txt", target.OriginalBlake3, target.ProposedBlake3}}},
            std::string(64, 'b'), "agent-" + std::string(32, 'e') + ".bfjournal"};
        const auto review = [&](OwnerApprovalSession& session, std::string_view principal = "peer",
            const OwnerManualReview& callback = {}) {
            return session.Review(principal, "qualification", owner.Binding.Workspace,
                owner.Binding.JournalDirectory, scope,
                {scope.WorkspaceIdentityBlake3, scope.JournalDirectoryIdentityBlake3,
                    scope.JournalFileName, std::span(&target, 1)}, callback);
        };
        OwnerApprovalSession session(owner);
        Require(review(session), "delegated decision refused");
        Require(!review(session), "session reused");
        OwnerApprovalSession revoked(owner);
        revoked.Revoke();
        Require(!review(revoked), "revoked session accepted");
        OwnerApprovalSession denied(owner);
        Require(!review(denied, "wrong") && !review(denied), "denial did not consume attempt");
        auto manualOwner = owner; manualOwner.Mode = OwnerReviewMode::Manual;
        OwnerApprovalSession during(manualOwner);
        Require(!review(during, "peer", [&](auto) { during.Revoke(); return true; }),
            "revocation during callback ignored");
        Require(!review(during, "peer", [](auto){return true;}), "revoked session revived");
        OwnerApprovalSession snapshot(owner);
        owner.AllowedExistingTargets = {"src/other.txt"};
        Require(review(snapshot), "session policy not immutable");
        std::cout << "Exact launcher binding and one-attempt revocable policy session passed\n";
    }
}
int main()
{
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
