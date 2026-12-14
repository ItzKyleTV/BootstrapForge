#include <BootstrapForge/CLI/OwnerReviewEvidence.hpp>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace BootstrapForge::CLI;
    using namespace BootstrapForge::Infrastructure::Generation;
    void Require(bool ok, const char* why)
    {
        if (!ok) throw std::runtime_error(why);
    }
    std::string Decode(std::string_view value)
    {
        std::string result;
        auto digit = [](char c) -> unsigned {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            throw std::runtime_error("bad escape");
        };
        for (std::size_t i = 0; i < value.size(); ++i)
        {
            if (value[i] != '\\') { result.push_back(value[i]); continue; }
            Require(i + 3 < value.size() && value[i + 1] == 'x', "bad encoding");
            result.push_back(static_cast<char>((digit(value[i + 2]) << 4) | digit(value[i + 3])));
            i += 3;
        }
        return result;
    }
    void Run()
    {
        const auto root = std::filesystem::absolute("owner-review-fixture");
        const auto journal = root / "journals";
        std::string every;
        for (unsigned i = 0; i < 256; ++i) every.push_back(static_cast<char>(i));
        GenerationPreparedEditSnapshot target{"src/example.txt", every, "after\\x00\r\n",
            OwnerReviewDetail::Digest(every), OwnerReviewDetail::Digest("after\\x00\r\n")};
        DelegatedEditScope scope{std::string(64, 'a'), std::string(64, 'b'),
            {std::string(64, 'c'), {{"src/example.txt", target.OriginalBlake3, target.ProposedBlake3}}},
            std::string(64, 'd'), "request.bfjournal"};
        const auto render = [&](const auto& s, const auto& t) {
            return BuildOwnerReviewEvidence(root, journal, s,
                {scope.WorkspaceIdentityBlake3, scope.JournalDirectoryIdentityBlake3,
                    scope.JournalFileName, std::span(&t, 1)});
        };
        const auto result = render(scope, target);
        Require(result.has_value(), "valid evidence refused");
        Require(result == render(scope, target), "nondeterministic evidence");
        for (unsigned char c : *result) Require(c >= 32 && c <= 126, "unsafe presentation byte");
        const auto json = nlohmann::json::parse(*result);
        const auto& row = json.at("targets").at(0);
        Require(Decode(row.at("originalEscaped").get<std::string>()) == every, "original loss");
        Require(Decode(row.at("proposedEscaped").get<std::string>()) == target.ProposedContent, "proposed loss");
        Require(!json.at("approvalAuthority").get<bool>() && !json.at("reviewPerformed").get<bool>(),
            "unexpected authority");
        auto bad = target;
        bad.ProposedContent += '!';
        Require(!render(scope, bad), "changed bytes accepted");
        bad = target;
        bad.RelativePath = "src/other.txt";
        Require(!render(scope, bad), "changed path accepted");
        bad = target;
        bad.OriginalContent.assign(MaximumOwnerReviewContentBytes + 1, 'x');
        Require(!render(scope, bad), "over-budget content accepted");
        auto changed = scope;
        changed.JournalFileName = "different.bfjournal";
        Require(!render(changed, target), "changed journal accepted");
        changed = scope;
        changed.WorkspaceIdentityBlake3[0] = 'f';
        Require(!render(changed, target), "changed workspace identity accepted");
        changed = scope;
        changed.Review.OrderedTargets.clear();
        Require(!render(changed, target), "missing target accepted");
        Require(!BuildOwnerReviewEvidence("relative", journal, scope,
            {scope.WorkspaceIdentityBlake3, scope.JournalDirectoryIdentityBlake3,
                scope.JournalFileName, std::span(&target, 1)}), "relative workspace accepted");
        std::cout << "Owner review evidence: exact round trip of all 256 byte values; refusal checks passed\n";
    }
}
int main()
{
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
