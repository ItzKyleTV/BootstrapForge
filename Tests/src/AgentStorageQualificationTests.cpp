#include <BootstrapForge/CLI/AgentStorageQualification.hpp>
#include <BootstrapForge/CLI/AgentProtectedHost.hpp>
#include <BootstrapForge/CLI/AgentProtectedHostConfiguration.hpp>
#include <BootstrapForge/CLI/AgentProtectedHostLaunch.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <span>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <sddl.h>

#include <iostream>
#include <stdexcept>
#include <vector>

using namespace BootstrapForge::CLI;
using namespace BootstrapForge::Infrastructure::Generation;
namespace fs = std::filesystem;

namespace
{
    void Require(bool value, const char* reason)
    {
        if (!value) throw std::runtime_error(reason);
    }

    std::wstring HostSid()
    {
        HANDLE token = nullptr;
        Require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) != FALSE, "open host token");
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<std::byte> data(size);
        const bool read = GetTokenInformation(token, TokenUser, data.data(), size, &size) != FALSE;
        CloseHandle(token);
        Require(read, "read host SID");
        LPWSTR raw = nullptr;
        Require(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &raw)
            != FALSE, "format host SID");
        std::wstring sid(raw);
        LocalFree(raw);
        return sid;
    }

    void NewPrivateDirectory(const fs::path& path, const std::wstring& sid, bool extraAce = false)
    {
        const std::wstring sddl = L"O:" + sid + L"D:P(A;OICI;FA;;;" + sid +
            L")(A;OICI;FA;;;SY)" + (extraAce ? L"(A;OICI;FR;;;WD)" : L"");
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        Require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),
            SDDL_REVISION_1, &descriptor, nullptr) != FALSE, "fixture security descriptor");
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
        const bool created = CreateDirectoryW(path.c_str(), &attributes) != FALSE;
        LocalFree(descriptor);
        Require(created, "create disposable protected directory");
    }

    PinnedEditDirectories Observe(const fs::path& root, const fs::path& child)
    {
        PinnedEditDirectories result;
        Require(WithPinnedEditDirectories(root, child, [&](const auto& current) {
            result = current;
            return true;
        }), "observe directory identities");
        return result;
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 3 && std::string(argv[1]) == "qualify", "fixture arguments");
        const auto base = fs::canonical(fs::path(argv[2]));
        const auto workspace = base / "workspace";
        const auto journal = workspace / "journals";
        fs::create_directories(journal);
        std::vector<AgentWorkspaceBinding> registry{
            {"forge", "rogue", workspace, journal, Observe(workspace, journal)}};
        const auto sid = HostSid();
        const auto root = base / "private";
        const auto records = root / "records";
        NewPrivateDirectory(root, sid);
        NewPrivateDirectory(records, sid);
        AgentLedgerBinding binding{root, records, Observe(root, records)};
        using Status = AgentStorageStatus;
        Require(QualifyAgentHostStorage(binding, registry) == Status::Ready,
            "protected separate directories qualify");
        const auto broad = base / "broad";
        const auto broadRecords = broad / "records";
        NewPrivateDirectory(broad, sid);
        NewPrivateDirectory(broadRecords, sid, true);
        AgentLedgerBinding broadBinding{broad, broadRecords, Observe(broad, broadRecords)};
        Require(QualifyAgentHostStorage(broadBinding, registry) == Status::PrivateAclDenied,
            "extra broad read ACE must fail strict profile");
        const auto inherited = base / "inherited";
        fs::create_directories(inherited / "records");
        AgentLedgerBinding inheritedBinding{inherited, inherited / "records",
            Observe(inherited, inherited / "records")};
        Require(QualifyAgentHostStorage(inheritedBinding, registry) == Status::PrivateAclDenied,
            "unprotected inherited ACL denied");

        const auto nested = workspace / "private";
        NewPrivateDirectory(nested, sid);
        NewPrivateDirectory(nested / "records", sid);
        AgentLedgerBinding nestedBinding{nested, nested / "records", Observe(nested, nested / "records")};
        Require(QualifyAgentHostStorage(nestedBinding, registry) == Status::WorkspaceOverlapOrUnavailable,
            "private directory inside workspace denied");
        const auto nestedWorkspace = root / "workspace";
        fs::create_directories(nestedWorkspace / "journals");
        auto reverse = registry;
        reverse[0].Workspace = nestedWorkspace;
        reverse[0].JournalDirectory = nestedWorkspace / "journals";
        reverse[0].Identity = Observe(reverse[0].Workspace, reverse[0].JournalDirectory);
        Require(QualifyAgentHostStorage(binding, reverse) == Status::WorkspaceOverlapOrUnavailable,
            "workspace inside private root denied");
        auto same = registry;
        same[0].Workspace = root;
        same[0].JournalDirectory = records;
        same[0].Identity = binding.Identity;
        Require(QualifyAgentHostStorage(binding, same) == Status::WorkspaceOverlapOrUnavailable,
            "identical directory denied");
        auto wrong = binding;
        wrong.Identity.JournalDirectoryIdentityBlake3[0] =
            wrong.Identity.JournalDirectoryIdentityBlake3[0] == 'a' ? 'b' : 'a';
        Require(QualifyAgentHostStorage(wrong, registry) == Status::DirectoryIdentityDenied,
            "wrong ledger enrollment denied");
        auto wrongRegistry = registry;
        wrongRegistry[0].Identity.WorkspaceIdentityBlake3.clear();
        Require(QualifyAgentHostStorage(binding, wrongRegistry) == Status::DirectoryIdentityDenied,
            "wrong workspace enrollment denied");
        wrongRegistry = registry;
        wrongRegistry.push_back(registry[0]);
        Require(QualifyAgentHostStorage(binding, wrongRegistry) == Status::InvalidConfiguration,
            "ambiguous registry denied");
        Require(fs::is_empty(records) && fs::is_empty(journal), "preflight never writes records");
        Require(QualifyAgentHostStorage(binding, registry) == Status::Ready,
            "preflight leaves original protection intact");

        // Synthetic SID values exercise the configuration contract only.
        // No accounts are created, logged on, or granted filesystem access.
        // While the native separation observation is active, the private
        // directory must not be renameable even by this fixture's owner.
        Require(WithDisjointPinnedDirectoryTrees(root, std::vector<fs::path>{workspace}, [&] {
            return WithPinnedEditDirectories(root, records, [&](const auto&) {
                HANDLE deletion = CreateFileW(root.c_str(), DELETE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                if (deletion != INVALID_HANDLE_VALUE) {
                    CloseHandle(deletion);
                    return false;
                }
                return GetLastError() == ERROR_SHARING_VIOLATION;
            });
        }), "retained directory pins exclude delete access during service");
        using HostStatus = AgentProtectedHostStatus;
        auto both = registry;
        both.push_back(registry[0]);
        both.back().Principal = "codex";
        const std::string suffix = "protected-test-" + std::to_string(GetCurrentProcessId());
        AgentProtectedHostConfiguration config{binding, both,
            {{suffix + "-rogue", L"S-1-5-21-101-202-303-1001", "rogue"},
             {suffix + "-codex", L"S-1-5-21-101-202-303-1002", "codex"}}};
        Require(QualifyAgentProtectedHost(config) == HostStatus::Ready,
            "distinct syntactic account identities and protected storage qualify");
        // The production decoder must feed the existing qualification path
        // without bypassing any native physical identity or private ACL checks.
        using Json = nlohmann::json;
        const auto identityJson = [](const auto& identity) {
            return Json{{"workspaceBlake3", identity.WorkspaceIdentityBlake3},
                {"directoryBlake3", identity.JournalDirectoryIdentityBlake3}};
        };
        Json ownerConfig{{"schemaVersion", 1},
            {"ledger", {{"root", root.generic_string()}, {"recordsDirectory", records.generic_string()},
                {"identity", identityJson(binding.Identity)}}},
            {"peers", Json::array()}, {"workspaces", Json::array()}};
        for (const auto& p : config.Peers)
        {
            std::string account;
            for (const auto c : p.AllowedUserSid)
            {
                Require(c >= 0 && c <= 127, "fixture SID must be ASCII");
                account.push_back(static_cast<char>(c));
            }
            ownerConfig["peers"].push_back({{"principal", p.Principal}, {"pipeSuffix", p.PipeSuffix},
                {"accountSid", account}});
        }
        for (const auto& w : config.Workspaces)
            ownerConfig["workspaces"].push_back({{"alias", w.Alias}, {"principal", w.Principal},
                {"workspace", w.Workspace.generic_string()}, {"journalDirectory", w.JournalDirectory.generic_string()},
                {"identity", identityJson(w.Identity)}});
        const auto decode = [](const Json& j) {
            const auto bytes = j.dump();
            const auto digest = BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
            return DecodeProtectedHostConfiguration(bytes, digest);
        };
        const auto decoded = decode(ownerConfig);
        Require(decoded.Status == ProtectedHostConfigurationStatus::Ready && decoded.Configuration &&
            decoded.Configuration->Ledger.RequirePrivateRecordAcl &&
            QualifyAgentProtectedHost(*decoded.Configuration) == HostStatus::Ready,
            "decoded owner configuration enters native storage qualification");
        auto staleConfig = ownerConfig;
        auto& staleDigest = staleConfig["ledger"]["identity"]["directoryBlake3"];
        auto staleText = staleDigest.get<std::string>();
        staleText[0] = staleText[0] == 'a' ? 'b' : 'a';
        staleDigest = staleText;
        const auto stale = decode(staleConfig);
        Require(stale.Status == ProtectedHostConfigurationStatus::Ready && stale.Configuration &&
            QualifyAgentProtectedHost(*stale.Configuration) == HostStatus::StorageDenied,
            "byte-matched config cannot override physical identity checks");

        using LaunchStatus = ProtectedHostLaunchStatus;
        using AccountStatus = ProtectedHostAccountStatus;
        const auto hash = [](std::string_view bytes) {
            return BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
        };
        const auto configBytes = ownerConfig.dump();
        ProtectedHostLaunchPolicy policy{hash(configBytes), sid, "rogue"};
        const auto account = QualifyProtectedHostAccount(sid);
        // A developer running tests as an admin is not a qualified host.
        Require(account == AccountStatus::Ready || account == AccountStatus::ElevatedOrSplitToken ||
            account == AccountStatus::AdministratorGroupPresent || account == AccountStatus::HighRiskPrivilegePresent ||
            account == AccountStatus::InvalidExpectedSid, "current account observation");
        Require(QualifyProtectedHostAccount(L"S-1-5-18") == AccountStatus::InvalidExpectedSid &&
            QualifyProtectedHostAccount(L"not-a-sid") == AccountStatus::InvalidExpectedSid,
            "unsupported host accounts refused");
        Require(QualifyProtectedHostAccount(config.Peers[0].AllowedUserSid) ==
            AccountStatus::IdentityMismatch, "wrong expected host refused");

        const auto qualified = QualifyProtectedHostLaunch(configBytes, policy);
        Require(!qualified.ServeInvoked && !qualified.Service &&
            qualified.Account == account, "qualification never starts transport");
        if (account == AccountStatus::Ready)
        {
            Require(qualified.Status == LaunchStatus::Ready &&
                qualified.Qualification == HostStatus::Ready, "complete fixture launch preflight");
            const auto staleBytes = staleConfig.dump();
            auto stalePolicy = policy;
            stalePolicy.ExpectedConfigurationBlake3 = hash(staleBytes);
            const auto staleLaunch = QualifyProtectedHostLaunch(staleBytes, stalePolicy);
            Require(staleLaunch.Status == LaunchStatus::HostQualificationDenied &&
                staleLaunch.Qualification == HostStatus::StorageDenied && !staleLaunch.ServeInvoked,
                "matching stale configuration fails host launch");
        }
        else
            Require(qualified.Status == LaunchStatus::AccountDenied && !qualified.Qualification,
                "unsuitable account fails before native qualification");

        unsigned launchApprovals = 0;
        const TrustedDelegatedEditApproval launchApproval = [&](const auto&, const auto&,
            const auto&, const auto&) { ++launchApprovals; return false; };
        auto wrongPolicy = policy;
        wrongPolicy.ExpectedHostAccountSid = config.Peers[0].AllowedUserSid;
        auto refused = ServeOneConfiguredProtectedHost(configBytes, wrongPolicy, launchApproval);
        Require(refused.Status == LaunchStatus::AccountDenied &&
            refused.Account == AccountStatus::IdentityMismatch && !refused.ServeInvoked &&
            !refused.Service, "wrong host cannot invoke service");
        wrongPolicy = policy;
        wrongPolicy.ExpectedConfigurationBlake3[0] =
            wrongPolicy.ExpectedConfigurationBlake3[0] == 'a' ? 'b' : 'a';
        refused = ServeOneConfiguredProtectedHost(configBytes, wrongPolicy, launchApproval);
        Require(refused.Status == LaunchStatus::ConfigurationDenied &&
            refused.Configuration == ProtectedHostConfigurationStatus::FingerprintMismatch &&
            !refused.ServeInvoked && !refused.Service, "wrong configuration cannot invoke service");
        wrongPolicy = policy;
        wrongPolicy.Principal = "unknown";
        refused = ServeOneConfiguredProtectedHost(configBytes, wrongPolicy, launchApproval);
        Require(refused.Status == LaunchStatus::InvalidPolicy && !refused.ServeInvoked &&
            !refused.Service, "unknown principal cannot invoke service");
        refused = ServeOneConfiguredProtectedHost(configBytes, policy, {});
        Require(refused.Status == LaunchStatus::InvalidPolicy && !refused.ServeInvoked &&
            !refused.Service && launchApprovals == 0 && fs::is_empty(records) &&
            fs::is_empty(journal), "missing approval refuses before service or writes");
        const char* accountLabel = account == AccountStatus::Ready ? "ready" :
            account == AccountStatus::ElevatedOrSplitToken ? "elevated_or_split_token" :
            account == AccountStatus::AdministratorGroupPresent ? "administrator_group_present" :
            account == AccountStatus::HighRiskPrivilegePresent ? "high_risk_privilege_present" :
            "unsupported_account_sid";
        std::cout << "Launch account fixture: " << accountLabel << '\n';
        auto bad = config;
        bad.Peers[0].AllowedUserSid = sid;
        Require(QualifyAgentProtectedHost(bad) == HostStatus::PeerIdentityDenied,
            "host account cannot be enrolled as a peer");
        bad = config;
        bad.Peers[1].AllowedUserSid = bad.Peers[0].AllowedUserSid;
        Require(QualifyAgentProtectedHost(bad) == HostStatus::PeerIdentityDenied,
            "two agents cannot share one account SID");
        bad = config;
        bad.Peers[0].AllowedUserSid = L"S-1-5-18";
        Require(QualifyAgentProtectedHost(bad) == HostStatus::PeerIdentityDenied,
            "system account denied");
        bad = config;
        bad.Peers[0].AllowedUserSid = L"S-1-5-21-101-202-303-500";
        Require(QualifyAgentProtectedHost(bad) == HostStatus::PeerIdentityDenied,
            "built-in administrator RID denied");
        bad = config;
        bad.Peers[0].AllowedUserSid = L"not-a-sid";
        Require(QualifyAgentProtectedHost(bad) == HostStatus::PeerIdentityDenied,
            "malformed SID denied");
        bad = config;
        bad.Peers[1].PipeSuffix = bad.Peers[0].PipeSuffix;
        Require(QualifyAgentProtectedHost(bad) == HostStatus::InvalidConfiguration,
            "ambiguous endpoint denied");
        bad = config;
        bad.Peers[1].Principal = bad.Peers[0].Principal;
        Require(QualifyAgentProtectedHost(bad) == HostStatus::InvalidConfiguration,
            "duplicate principal denied");
        bad = config;
        bad.Workspaces.pop_back();
        Require(QualifyAgentProtectedHost(bad) == HostStatus::InvalidConfiguration,
            "peer without enrolled workspace denied");
        bad = config;
        bad.Workspaces[0].Principal = "unregistered";
        Require(QualifyAgentProtectedHost(bad) == HostStatus::InvalidConfiguration,
            "unmapped workspace denied");
        bad = config;
        bad.Ledger = broadBinding;
        unsigned approvals = 0;
        const TrustedDelegatedEditApproval approval = [&](const auto&, const auto&,
            const auto&, const auto&) { ++approvals; return false; };
        const auto storageDenied = ServeOneProtectedAgentPipe(bad, "rogue", approval);
        Require(storageDenied.Qualification == HostStatus::StorageDenied &&
            !storageDenied.Transport, "unsafe storage prevents transport activation");
        const auto missingApproval = ServeOneProtectedAgentPipe(config, "rogue", {});
        Require(missingApproval.Qualification == HostStatus::InvalidConfiguration &&
            !missingApproval.Transport, "missing trusted approval prevents transport activation");
        const auto unknown = ServeOneProtectedAgentPipe(config, "unknown", approval);
        Require(unknown.Qualification == HostStatus::InvalidConfiguration &&
            !unknown.Transport, "unknown principal prevents transport activation");
        bad = config;
        bad.Peers[0].AllowedUserSid = sid;
        const auto sameAccount = ServeOneProtectedAgentPipe(bad, "rogue", approval);
        Require(sameAccount.Qualification == HostStatus::PeerIdentityDenied &&
            !sameAccount.Transport && approvals == 0 && fs::is_empty(records),
            "same-account request cannot open production entry point");
        // Exercise protected record creation and inspection using the actual
        // host account, only inside the disposable fixture.
        auto strictBinding = binding;
        strictBinding.RequirePrivateRecordAcl = true;
        const auto strict = MakePersistentAgentLedger(strictBinding);
        const auto legacy = MakePersistentAgentLedger(binding);
        const auto makeClaim = [&](std::string id) {
            return AgentHostClaim{id, "rogue", "forge",
                registry[0].Identity.WorkspaceIdentityBlake3,
                registry[0].Identity.JournalDirectoryIdentityBlake3,
                std::string(64, 'a'), std::string(64, 'b'),
                "agent-" + id + ".bfjournal"};
        };
        const auto firstClaim = makeClaim("1234567890abcdef1234567890abcdef");
        DelegatedEditExecutionReport rejected;
        rejected.DiagnosticCode = "FIXTURE_REJECTED";
        using ClaimStatus = AgentHostClaimStatus;
        using RecordState = AgentLedgerInspectionState;
        Require(strict.Claim(firstClaim) == ClaimStatus::Claimed,
            "protected claim creation");
        Require(InspectPersistentAgentRequest(strictBinding, firstClaim.RequestId).State ==
            RecordState::ClaimOnly, "protected claim inspection");
        Require(strict.Finish(firstClaim, AgentHostOutcome::Rejected, rejected),
            "protected outcome creation");
        Require(InspectPersistentAgentRequest(strictBinding, firstClaim.RequestId).State ==
            RecordState::Rejected, "protected outcome inspection");
        Require(strict.Claim(firstClaim) == ClaimStatus::Existing, "protected replay rejected");

        const auto inheritedClaim = makeClaim("2234567890abcdef1234567890abcdef");
        Require(legacy.Claim(inheritedClaim) == ClaimStatus::Claimed, "inherited record fixture");
        Require(InspectPersistentAgentRequest(strictBinding, inheritedClaim.RequestId).State ==
            RecordState::InvalidRecord, "inherited record protection refused");
        Require(!strict.Finish(inheritedClaim, AgentHostOutcome::Rejected, rejected) &&
            strict.Claim(inheritedClaim) == ClaimStatus::Existing,
            "unqualified record cannot be finished or replayed");

        // Change only this fixture's outcome ACL to demonstrate detection
        // of an otherwise byte-identical record with extra permissions.
        const auto outcomePath = records / (firstClaim.RequestId + ".outcome");
        const std::wstring broadAcl = L"D:P(A;;FA;;;" + sid + L")(A;;FA;;;SY)(A;;FR;;;WD)";
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        Require(ConvertStringSecurityDescriptorToSecurityDescriptorW(broadAcl.c_str(),
            SDDL_REVISION_1, &descriptor, nullptr) != FALSE, "fixture broad record descriptor");
        const bool changed = SetFileSecurityW(outcomePath.c_str(),
            DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor) != FALSE;
        LocalFree(descriptor);
        Require(changed, "broaden disposable outcome ACL");
        Require(InspectPersistentAgentRequest(strictBinding, firstClaim.RequestId).State ==
            RecordState::InvalidRecord && strict.Claim(firstClaim) == ClaimStatus::Existing,
            "extra record permission detected without replay");
        Require(InspectPersistentAgentRequest(binding, firstClaim.RequestId).State ==
            RecordState::Rejected, "fixture outcome bytes remain valid");
        std::cout << "PASS: explicit private record ACLs and unqualified record refusal\n";
        std::cout << "PASS: protected host identity and admission configuration\n";
        std::cout << "PASS: protected storage ACL and physical workspace separation\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
