#include <BootstrapForge/CLI/OwnerApprovalPolicy.hpp>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace BootstrapForge::CLI;
    using namespace BootstrapForge::Infrastructure::Generation;
    using D = OwnerApprovalDecision;
    void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
    void Run()
    {
        const auto root = std::filesystem::absolute("owner-policy-fixture");
        const auto journal = root / "journals";
        GenerationPreparedEditSnapshot target{"src/example.txt", "before", "after",
            OwnerReviewDetail::Digest("before"), OwnerReviewDetail::Digest("after")};
        DelegatedEditScope scope{std::string(64, 'a'), std::string(64, 'b'),
            {std::string(64, 'c'), {{"src/example.txt", target.OriginalBlake3, target.ProposedBlake3}}},
            std::string(64, 'd'), "agent-" + std::string(32, 'e') + ".bfjournal"};
        OwnerApprovalPolicy policy;
        policy.Binding = {"qualification", "peer", root, journal,
            {scope.WorkspaceIdentityBlake3, scope.JournalDirectoryIdentityBlake3}};
        policy.AllowedExistingTargets = {"src/example.txt"};
        policy.ExpiresAt = OwnerApprovalPolicy::Clock::now() + std::chrono::minutes(5);
        const auto evaluate = [&](const auto& p, const auto& s, const auto& t,
            const OwnerManualReview& manual = {}, std::string_view principal = "peer",
            std::string_view alias = "qualification") {
            return EvaluateOwnerApproval(p, principal, alias, root, journal, s,
                {scope.WorkspaceIdentityBlake3, scope.JournalDirectoryIdentityBlake3,
                    scope.JournalFileName, std::span(&t, 1)}, manual);
        };
        int prompts = 0;
        const OwnerManualReview approve = [&](auto bytes) {
            ++prompts; return !bytes.empty();
        };
        Require(evaluate(policy, scope, target) == D::ReviewDenied, "manual default bypass");
        Require(evaluate(policy, scope, target, approve) == D::Allowed && prompts == 1, "manual approval");
        Require(evaluate(policy, scope, target, [](auto){return false;}) == D::ReviewDenied, "manual denial");
        Require(evaluate(policy, scope, target, [](auto)->bool{throw 1;}) == D::ReviewDenied, "callback exception");
        policy.Mode = OwnerReviewMode::Delegated;
        Require(evaluate(policy, scope, target, approve) == D::Allowed && prompts == 1, "delegation prompted");
        Require(evaluate(policy, scope, target, {}, "wrong") == D::ScopeDenied, "wrong principal");
        Require(evaluate(policy, scope, target, {}, "peer", "wrong") == D::ScopeDenied, "wrong alias");
        auto bad = policy;
        bad.Binding.Workspace /= "other";
        Require(evaluate(bad, scope, target) == D::ScopeDenied, "wrong workspace");
        bad = policy; bad.AllowedExistingTargets = {"src/other.txt"};
        Require(evaluate(bad, scope, target) == D::ScopeDenied, "unlisted file");
        bad.AllowedExistingTargets = {"src/*"};
        Require(evaluate(bad, scope, target) == D::InvalidPolicy, "wildcard accepted");
        bad.AllowedExistingTargets = {"src/example.txt", "src/EXAMPLE.txt"};
        Require(evaluate(bad, scope, target) == D::InvalidPolicy, "case alias accepted");
        bad = policy; bad.MaximumContentBytes = 10;
        Require(evaluate(bad, scope, target) == D::EvidenceDenied, "byte budget");
        bad = policy; bad.ExpiresAt = OwnerApprovalPolicy::Clock::now();
        Require(evaluate(bad, scope, target) == D::Expired, "expired policy");
        bad.ExpiresAt = OwnerApprovalPolicy::Clock::now() + std::chrono::hours(9);
        Require(evaluate(bad, scope, target) == D::InvalidPolicy, "unbounded session");
        auto changed = target; changed.ProposedContent += '!';
        Require(evaluate(policy, scope, changed) == D::EvidenceDenied, "changed bytes");
        auto altered = scope; altered.JournalFileName = "other.bfjournal";
        Require(evaluate(policy, altered, target) == D::ScopeDenied, "wrong journal");
        altered = scope; altered.WorkspaceIdentityBlake3[0] = 'f';
        Require(evaluate(policy, altered, target) == D::ScopeDenied, "stale identity");
        Require(prompts == 1, "unexpected human interaction");
        std::cout << "Manual default and bounded delegated policy checks passed\n";
    }
}
int main()
{
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
