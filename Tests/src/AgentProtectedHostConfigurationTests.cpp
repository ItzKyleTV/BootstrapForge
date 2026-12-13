#include <BootstrapForge/CLI/AgentProtectedHostConfiguration.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <span>
#include <stdexcept>

using namespace BootstrapForge::CLI;
using Json = nlohmann::json;
using Status = ProtectedHostConfigurationStatus;

namespace
{
    void Require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }
    std::string Hash(std::string_view bytes)
    {
        return BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
    }
    Json Fixture()
    {
        const Json identity{{"workspaceBlake3", std::string(64, 'a')},
            {"directoryBlake3", std::string(64, 'b')}};
        return {{"schemaVersion", 1},
            {"ledger", {{"root", "C:/Private Forge"}, {"recordsDirectory", "C:/Private Forge/records"},
                {"identity", identity}}},
            {"peers", Json::array({{{"principal", "rogue"}, {"pipeSuffix", "forge-rogue"},
                {"accountSid", "S-1-5-21-101-202-303-1001"}}})},
            {"workspaces", Json::array({{{"alias", "forge"}, {"principal", "rogue"},
                {"workspace", "C:/Projects/Forge"}, {"journalDirectory", "C:/Projects/Forge/.bootstrapforge/journals"},
                {"identity", identity}}})}};
    }
    void Reject(std::string_view bytes, Status status)
    {
        const auto decoded = DecodeProtectedHostConfiguration(bytes, Hash(bytes));
        Require(decoded.Status == status && !decoded.Configuration, "expected refusal without partial configuration");
    }
    void RejectJson(const Json& j, Status status) { Reject(j.dump(), status); }
}

int main()
{
    try
    {
        const auto base = Fixture();
        const auto bytes = base.dump();
        const auto good = DecodeProtectedHostConfiguration(bytes, Hash(bytes));
        Require(good.Status == Status::Ready && good.Configuration.has_value(), "valid config");
        const auto& c = *good.Configuration;
        Require(c.Ledger.RequirePrivateRecordAcl && c.Ledger.Root == std::filesystem::path(L"C:\\Private Forge") &&
            c.Ledger.Identity.JournalDirectoryIdentityBlake3 == std::string(64, 'b') &&
            c.Peers.size() == 1 && c.Peers[0].AllowedUserSid == L"S-1-5-21-101-202-303-1001" &&
            c.Workspaces.size() == 1 && c.Workspaces[0].Alias == "forge", "exact typed config");
        for (const auto* key : {"approval", "command", "requestId", "authenticated", "expectedBlake3"})
        {
            auto bad = base; bad[key] = true;
            RejectJson(bad, Status::InvalidMessage);
        }
        auto bad = base; bad["ledger"]["requirePrivateRecordAcl"] = false;
        RejectJson(bad, Status::InvalidMessage);
        bad = base; bad["workspaces"][0]["approved"] = true;
        RejectJson(bad, Status::InvalidMessage);
        bad = base; bad["schemaVersion"] = 1.0; RejectJson(bad, Status::UnsupportedSchema);
        bad["schemaVersion"] = 2; RejectJson(bad, Status::UnsupportedSchema);
        for (const auto* path : {"C:relative", "C:/", "C:/a/../b", "C:/a/./b", "C:/a//b",
                 "C:/a/b/", "C:/a/b.", "C:/a/b ", "C:/a/ b", "C:/a/CON.txt", "C:/a/COM1 .txt",
                 "C:/a/b:stream", "C:/a/B~1", "//server/share", "\\\\?\\C:\\x", "c:/a"})
        {
            bad = base; bad["workspaces"][0]["workspace"] = path;
            RejectJson(bad, Status::InvalidConfiguration);
        }
        for (const auto* records : {"C:/private forge", "C:/Private Forge-other/records",
                 "D:/Private Forge/records", "C:/Other/records"})
        {
            bad = base; bad["ledger"]["recordsDirectory"] = records;
            RejectJson(bad, Status::InvalidConfiguration);
        }
        for (const auto* journal : {"C:/projects/forge", "C:/Projects/Forge2/journals",
                 "D:/Projects/Forge/journals"})
        {
            bad = base; bad["workspaces"][0]["journalDirectory"] = journal;
            RejectJson(bad, Status::InvalidConfiguration);
        }
        bad = base; bad["peers"][0]["pipeSuffix"] = "Forge-rogue";
        RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["ledger"]["identity"]["workspaceBlake3"] = std::string(64, '0');
        RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["ledger"]["identity"]["directoryBlake3"] = std::string(64, 'A');
        RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["peers"][0]["accountSid"] = "not-a-sid";
        RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["peers"].push_back(bad["peers"][0]); RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["workspaces"].push_back(bad["workspaces"][0]); RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["workspaces"][0]["principal"] = "unregistered"; RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["workspaces"] = Json::array(); RejectJson(bad, Status::InvalidConfiguration);
        bad = base; bad["peers"] = Json::array();
        for (int i = 0; i < 17; ++i) bad["peers"].push_back(base["peers"][0]);
        RejectJson(bad, Status::LimitExceeded);
        Reject("{\"schemaVersion\":1,\"schemaVersion\":1}", Status::InvalidMessage);
        Reject(bytes + "{}", Status::InvalidMessage);
        Reject(std::string("\xef\xbb\xbf", 3) + bytes, Status::InvalidMessage);
        Reject(bytes + std::string("\0", 1), Status::InvalidMessage);
        Reject(std::string(20, '[') + "0" + std::string(20, ']'), Status::LimitExceeded);
        Reject(std::string(MaximumProtectedHostConfigurationBytes + 1, ' '), Status::LimitExceeded);
        for (const auto& digest : {std::string{}, std::string(64, '0'), std::string(64, 'z'), Hash(bytes + " ")})
        {
            const auto r = DecodeProtectedHostConfiguration(bytes, digest);
            Require(r.Status == Status::FingerprintMismatch && !r.Configuration, "independent digest required");
        }
        Require(DecodeProtectedHostConfiguration(bytes + " ", Hash(bytes)).Status == Status::FingerprintMismatch,
            "exact byte binding includes whitespace");
        std::cout << "PASS: bounded trusted host configuration decoder; no enrollment or transport\n";
        return 0;
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
