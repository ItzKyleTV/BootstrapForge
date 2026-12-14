#include <BootstrapForge/CLI/AgentProtectedHost.hpp>

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <sddl.h>
#endif

namespace BootstrapForge::CLI
{
#ifdef _WIN32
    namespace
    {
        bool Identifier(std::string_view value)
        {
            return !value.empty() && value.size() <= 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
                });
        }

        struct LocalMemory
        {
            HLOCAL Value;
            ~LocalMemory() { if (Value) LocalFree(Value); }
        };

        // Deliberately narrow account SID syntax, not proof of account
        // existence, non-administrative privileges or application identity.
        bool PeerSid(std::wstring_view value, PSID host)
        {
            if (value.empty() || value.size() > 184) return false;
            const std::wstring input(value);
            PSID raw = nullptr;
            if (!ConvertStringSidToSidW(input.c_str(), &raw)) return false;
            LocalMemory sid{raw};
            if (!IsValidSid(raw) || EqualSid(raw, host)) return false;
            SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
            if (std::memcmp(GetSidIdentifierAuthority(raw), &nt, sizeof(nt)) != 0 ||
                *GetSidSubAuthorityCount(raw) != 5 ||
                *GetSidSubAuthority(raw, 0) != SECURITY_NT_NON_UNIQUE ||
                *GetSidSubAuthority(raw, 4) < 1000)
                return false;
            LPWSTR canonical = nullptr;
            if (!ConvertSidToStringSidW(raw, &canonical)) return false;
            LocalMemory canonicalMemory{canonical};
            return input == canonical;
        }
    }
#endif

    AgentProtectedHostStatus QualifyAgentProtectedHost(
        const AgentProtectedHostConfiguration& configuration)
    {
        using Status = AgentProtectedHostStatus;
#ifdef _WIN32
        try
        {
            if (configuration.Peers.empty() || configuration.Peers.size() > 16 ||
                configuration.Workspaces.empty() || configuration.Workspaces.size() > 64)
                return Status::InvalidConfiguration;
            HANDLE impersonation = nullptr;
            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &impersonation))
            {
                CloseHandle(impersonation);
                return Status::InvalidConfiguration;
            }
            if (GetLastError() != ERROR_NO_TOKEN) return Status::Unavailable;
            HANDLE token = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
                return Status::Unavailable;
            struct TokenGuard
            {
                HANDLE Value;
                ~TokenGuard() { CloseHandle(Value); }
            } guard{token};
            DWORD size = 0;
            GetTokenInformation(token, TokenUser, nullptr, 0, &size);
            if (!size || size > 65536) return Status::Unavailable;
            std::vector<std::byte> data(size);
            if (!GetTokenInformation(token, TokenUser, data.data(), size, &size))
                return Status::Unavailable;
            PSID host = reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid;
            std::set<std::string> principals, pipes, registered;
            std::set<std::wstring> sids;
            for (const auto& peer : configuration.Peers)
            {
                if (!Identifier(peer.Principal) || !Identifier(peer.PipeSuffix) ||
                    !principals.insert(peer.Principal).second ||
                    !pipes.insert(peer.PipeSuffix).second)
                    return Status::InvalidConfiguration;
                if (!PeerSid(peer.AllowedUserSid, host) ||
                    !sids.insert(peer.AllowedUserSid).second)
                    return Status::PeerIdentityDenied;
            }
            for (const auto& entry : configuration.Workspaces)
            {
                if (!principals.contains(entry.Principal))
                    return Status::InvalidConfiguration;
                registered.insert(entry.Principal);
            }
            if (registered != principals) return Status::InvalidConfiguration;
            return QualifyAgentHostStorage(configuration.Ledger, configuration.Workspaces) ==
                AgentStorageStatus::Ready ? Status::Ready : Status::StorageDenied;
        }
        catch (...) { return Status::Unavailable; }
#else
        static_cast<void>(configuration);
        return Status::Unavailable;
#endif
    }

    AgentProtectedHostReport ServeOneProtectedAgentPipe(
        AgentProtectedHostConfiguration configuration,
        std::string_view principal,
        const TrustedDelegatedEditApproval& trustedApproval)
    {
        using Status = AgentProtectedHostStatus;
        AgentProtectedHostReport report;
        try
        {
            if (!trustedApproval)
            {
                report.Qualification = Status::InvalidConfiguration;
                return report;
            }
            report.Qualification = QualifyAgentProtectedHost(configuration);
            if (report.Qualification != Status::Ready) return report;
            const auto selected = std::find_if(configuration.Peers.begin(), configuration.Peers.end(),
                [&](const auto& peer) { return peer.Principal == principal; });
            if (selected == configuration.Peers.end())
            {
                report.Qualification = Status::InvalidConfiguration;
                return report;
            }
            const auto stillQualified = [&] {
                return QualifyAgentProtectedHost(configuration) == Status::Ready;
            };
            configuration.Ledger.RequirePrivateRecordAcl = true;
            const auto persistent = MakePersistentAgentLedger(configuration.Ledger);
            const AgentHostLedger protectedLedger{
                [&](const AgentHostClaim& claim) {
                    if (claim.Principal != selected->Principal || !stillQualified())
                        return AgentHostClaimStatus::Unavailable;
                    return persistent.Claim(claim);
                },
                [&](const AgentHostClaim& claim, AgentHostOutcome outcome,
                    const DelegatedEditExecutionReport& result) {
                    return claim.Principal == selected->Principal && stillQualified() &&
                        persistent.Finish(claim, outcome, result);
                }};
            // Retain native private-root/records and workspace ancestor pins
            // throughout the one-shot service, not just at qualification.
            // This prevents rename/delete through parent directory rights
            // during the call; offline protection is still owner provisioning.
            std::vector<std::filesystem::path> roots;
            for (const auto& workspace : configuration.Workspaces)
                roots.push_back(workspace.Workspace);
            const bool entered = Infrastructure::Generation::WithDisjointPinnedDirectoryTrees(
                configuration.Ledger.Root, roots, [&] {
                    return Infrastructure::Generation::WithPinnedEditDirectories(
                        configuration.Ledger.Root, configuration.Ledger.RecordsDirectory,
                        [&](const auto& observed) {
                            if (observed.WorkspaceIdentityBlake3 !=
                                    configuration.Ledger.Identity.WorkspaceIdentityBlake3 ||
                                observed.JournalDirectoryIdentityBlake3 !=
                                    configuration.Ledger.Identity.JournalDirectoryIdentityBlake3 ||
                                !stillQualified())
                                return false;
                            report.Transport = ServeOneAgentLocalPipe(*selected, configuration.Workspaces,
                                protectedLedger, [&](const auto& workspace, const auto& journal,
                                    const auto& scope, const auto& evidence) {
                                    return stillQualified() &&
                                        trustedApproval(workspace, journal, scope, evidence) &&
                                        stillQualified();
                                });
                            return true;
                        });
                });
            if (!entered)
                report.Qualification = Status::StorageDenied;
            return report;
        }
        catch (...) {
            report.Qualification = Status::Unavailable;
            return report;
        }
    }
}
