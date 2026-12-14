#include <BootstrapForge/CLI/AgentPersistentLedger.hpp>
#include <atomic>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace BootstrapForge::CLI;
using namespace BootstrapForge::Infrastructure::Generation;
namespace fs = std::filesystem;

namespace
{
    void Require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }
    AgentHostClaim Claim(std::string id = "1234567890abcdef1234567890abcdef")
    {
        return {id, "rogue", "forge", std::string(64, 'a'), std::string(64, 'b'),
            std::string(64, 'c'), std::string(64, 'd'), "agent-" + id + ".bfjournal"};
    }
    void Write(const fs::path& path, std::string_view bytes)
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        Require(static_cast<bool>(f), "fixture write");
    }
    std::string Read(const fs::path& path)
    {
        std::ifstream f(path, std::ios::binary);
        Require(static_cast<bool>(f), "fixture read");
        return {std::istreambuf_iterator<char>(f), {}};
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 3, "usage: mode fixture-root");
        const std::string mode = argv[1];
        const auto root = fs::canonical(fs::path(argv[2]));
        const auto records = root / "records";
        const auto identityFile = root / "enrollment.txt";
        AgentLedgerBinding binding{root, records, {}};
        if (mode == "initialize")
        {
            fs::create_directory(records);
            Require(WithPinnedEditDirectories(root, records, [&](const auto& identity) {
                binding.Identity = identity;
                return true;
            }), "enrollment");
            Write(identityFile, binding.Identity.WorkspaceIdentityBlake3 + "\n" +
                binding.Identity.JournalDirectoryIdentityBlake3 + "\n");
            return 0;
        }
        std::ifstream identity(identityFile);
        identity >> binding.Identity.WorkspaceIdentityBlake3 >>
            binding.Identity.JournalDirectoryIdentityBlake3;
        Require(static_cast<bool>(identity), "read prior enrollment");
        auto ledger = MakePersistentAgentLedger(binding);
        const auto claim = Claim();
        const auto claimPath = records / (claim.RequestId + ".claim");
        const auto outcomePath = records / (claim.RequestId + ".outcome");
        DelegatedEditExecutionReport rejected;
        rejected.DiagnosticCode = "TEST_REJECTED";
        if (mode == "first")
        {
            Require(ledger.Claim(claim) == AgentHostClaimStatus::Claimed, "first reservation");
            Require(!fs::exists(outcomePath), "claim alone must have no outcome");
            const auto observation = InspectPersistentAgentRequest(binding, claim.RequestId);
            Require(observation.State == AgentLedgerInspectionState::ClaimOnly &&
                observation.Claim && observation.Claim->PlanBlake3 == claim.PlanBlake3,
                "claim-only inspection");
            Require(Read(claimPath).find(claim.PlanBlake3) != std::string::npos, "persisted plan");
        }
        else if (mode == "restart")
        {
            const auto before = Read(claimPath);
            Require(ledger.Claim(claim) == AgentHostClaimStatus::Existing, "restart replay");
            auto altered = claim;
            altered.Principal = "codex";
            Require(ledger.Claim(altered) == AgentHostClaimStatus::Existing, "cross-principal replay");
            Require(!ledger.Finish(altered, AgentHostOutcome::Rejected, rejected), "altered claim finish");
            Require(!fs::exists(outcomePath), "mismatched finish published");
            Require(ledger.Finish(claim, AgentHostOutcome::Rejected, rejected), "record outcome");
            Require(Read(claimPath) == before, "immutable claim");
            const auto observation = InspectPersistentAgentRequest(binding, claim.RequestId);
            Require(observation.State == AgentLedgerInspectionState::Rejected &&
                observation.Claim && observation.DiagnosticCode == "TEST_REJECTED",
                "rejected outcome inspection");
        }
        else if (mode == "finished")
        {
            const auto before = Read(outcomePath);
            Require(before.find("\"outcome\":\"rejected\"") != std::string::npos, "retained outcome");
            Require(ledger.Claim(claim) == AgentHostClaimStatus::Existing, "finished replay");
            Require(!ledger.Finish(claim, AgentHostOutcome::NeedsInspection, rejected),
                "outcome overwrite");
            Require(Read(outcomePath) == before, "immutable outcome");

            auto torn = Claim("2234567890abcdef1234567890abcdef");
            Write(records / (torn.RequestId + ".claim"), "");
            Require(ledger.Claim(torn) == AgentHostClaimStatus::Existing, "torn claim replay");
            Require(!ledger.Finish(torn, AgentHostOutcome::Rejected, rejected), "torn claim finish");
            auto orphan = Claim("3234567890abcdef1234567890abcdef");
            Write(records / (orphan.RequestId + ".outcome"), "partial");
            Require(ledger.Claim(orphan) == AgentHostClaimStatus::Existing, "orphan outcome replay");
            Require(!fs::exists(records / (orphan.RequestId + ".claim")), "orphan recreated");
            auto wrong = binding;
            wrong.Identity.JournalDirectoryIdentityBlake3[0] =
                wrong.Identity.JournalDirectoryIdentityBlake3[0] == 'a' ? 'b' : 'a';
            auto other = Claim("4234567890abcdef1234567890abcdef");
            Require(MakePersistentAgentLedger(wrong).Claim(other) ==
                AgentHostClaimStatus::Unavailable, "changed directory identity");
            Require(!fs::exists(records / (other.RequestId + ".claim")), "wrong identity wrote");
            auto invalid = other;
            invalid.RequestId = "../escape";
            Require(ledger.Claim(invalid) == AgentHostClaimStatus::Unavailable, "unsafe ID");
            auto missing = Claim("5234567890abcdef1234567890abcdef");
            Require(!ledger.Finish(missing, AgentHostOutcome::Rejected, rejected), "unclaimed outcome");

            std::atomic<int> winners{0};
            auto compete = [&] {
                auto independent = MakePersistentAgentLedger(binding);
                if (independent.Claim(other) == AgentHostClaimStatus::Claimed) ++winners;
            };
            std::jthread first(compete), second(compete);
            first.join(); second.join();
            Require(winners == 1, "concurrent reservation must have one winner");
            Require(ledger.Claim(other) == AgentHostClaimStatus::Existing, "concurrent claim replay");
            using State = AgentLedgerInspectionState;
            const auto inspect = [&](const AgentHostClaim& c) {
                return InspectPersistentAgentRequest(binding, c.RequestId);
            };
            Require(inspect(claim).State == State::Rejected, "restart outcome inspection");
            Require(inspect(torn).State == State::InvalidRecord && !inspect(torn).Claim,
                "torn claim inspection");
            Require(inspect(orphan).State == State::InvalidRecord, "orphan outcome inspection");
            Require(inspect(missing).State == State::Absent, "absent claim inspection");
            Require(inspect(invalid).State == State::Unavailable, "invalid inspection ID");
            Require(InspectPersistentAgentRequest(wrong, claim.RequestId).State ==
                State::Unavailable, "changed inspection directory identity");
            Require(inspect(other).State == State::ClaimOnly, "unresolved concurrent claim");
            DelegatedEditExecutionReport uncertain;
            uncertain.NativeCallInvoked = true;
            uncertain.OutcomeUncertain = true;
            Require(ledger.Finish(other, AgentHostOutcome::NeedsInspection, uncertain),
                "uncertain outcome publication");
            Require(inspect(other).State == State::NeedsInspection, "uncertain outcome inspection");

            auto malformed = Claim("6234567890abcdef1234567890abcdef");
            Require(ledger.Claim(malformed) == AgentHostClaimStatus::Claimed, "malformed fixture claim");
            const auto malformedPath = records / (malformed.RequestId + ".outcome");
            Require(ledger.Finish(malformed, AgentHostOutcome::Rejected, rejected), "fixture outcome");
            const auto validOutcome = Read(malformedPath);
            Write(malformedPath, "{\"schema\":1," + validOutcome.substr(1));
            Require(inspect(malformed).State == State::InvalidRecord &&
                !inspect(malformed).Claim, "duplicate key outcome inspection");
            Write(malformedPath, std::string(16385, 'x'));
            Require(inspect(malformed).State == State::InvalidRecord, "oversized record inspection");
            Write(malformedPath, validOutcome + std::string(1, '\0'));
            Require(inspect(malformed).State == State::InvalidRecord, "trailing NUL inspection");
            Write(malformedPath, validOutcome);
            const auto alias = root / "record-alias";
            fs::create_hard_link(malformedPath, alias);
            Require(inspect(malformed).State == State::InvalidRecord, "hard-linked outcome inspection");
            fs::remove(alias);
            Require(Read(malformedPath) == validOutcome && inspect(malformed).State == State::Rejected,
                "inspection never repairs or rewrites records");
        }
        else throw std::runtime_error("unknown fixture mode");
        std::cout << "PASS " << mode << '\n';
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
