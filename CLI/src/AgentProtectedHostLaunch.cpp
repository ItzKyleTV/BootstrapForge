#include <BootstrapForge/CLI/AgentProtectedHostLaunch.hpp>
#include <algorithm>
#include <cstring>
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
    namespace
    {
        using LaunchStatus = ProtectedHostLaunchStatus;
        bool Identifier(std::string_view text)
        {
            return !text.empty() && text.size() <= 64 &&
                text.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == text.npos;
        }
        struct Prepared
        {
            ProtectedHostLaunchReport Report;
            std::optional<AgentProtectedHostConfiguration> Configuration;
        };

        Prepared Prepare(std::string_view bytes, const ProtectedHostLaunchPolicy& policy)
        {
            Prepared result;
            auto& report = result.Report;
            if (!Identifier(policy.Principal))
            {
                report.Status = LaunchStatus::InvalidPolicy;
                return result;
            }
            auto decoded = DecodeProtectedHostConfiguration(bytes, policy.ExpectedConfigurationBlake3);
            report.Configuration = decoded.Status;
            if (!decoded.Configuration || decoded.Status != ProtectedHostConfigurationStatus::Ready)
            {
                report.Status = LaunchStatus::ConfigurationDenied;
                return result;
            }
            auto& config = *decoded.Configuration;
            if (std::none_of(config.Peers.begin(), config.Peers.end(), [&](const auto& peer) {
                return peer.Principal == policy.Principal;
            }))
            {
                report.Status = LaunchStatus::InvalidPolicy;
                return result;
            }
            report.Account = QualifyProtectedHostAccount(policy.ExpectedHostAccountSid);
            if (report.Account != ProtectedHostAccountStatus::Ready)
            {
                report.Status = LaunchStatus::AccountDenied;
                return result;
            }
            report.Qualification = QualifyAgentProtectedHost(config);
            if (report.Qualification != AgentProtectedHostStatus::Ready)
            {
                report.Status = LaunchStatus::HostQualificationDenied;
                return result;
            }
            report.Status = LaunchStatus::Ready;
            result.Configuration = std::move(config);
            return result;
        }

#ifdef _WIN32
        struct TokenHandle
        {
            HANDLE Value = nullptr;
            ~TokenHandle() { if (Value) CloseHandle(Value); }
        };
        struct LocalMemory
        {
            HLOCAL Value = nullptr;
            ~LocalMemory() { if (Value) LocalFree(Value); }
        };
        // Fixed maximum query buffer: no arbitrary allocation from a token.
        bool Query(HANDLE token, TOKEN_INFORMATION_CLASS kind, std::vector<std::byte>& data)
        {
            DWORD bytes = 0;
            if (GetTokenInformation(token, kind, nullptr, 0, &bytes) ||
                GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes || bytes > 256u * 1024u)
                return false;
            data.resize(bytes);
            return GetTokenInformation(token, kind, data.data(), bytes, &bytes) != FALSE;
        }
#endif
    }

    ProtectedHostAccountStatus QualifyProtectedHostAccount(std::wstring_view expectedAccountSid)
    {
        using Status = ProtectedHostAccountStatus;
#ifndef _WIN32
        static_cast<void>(expectedAccountSid);
        return Status::Unavailable;
#else
        try
        {
            if (expectedAccountSid.empty() || expectedAccountSid.size() > 184 ||
                expectedAccountSid.find(L'\0') != expectedAccountSid.npos)
                return Status::InvalidExpectedSid;
            const std::wstring expected(expectedAccountSid);
            PSID raw = nullptr;
            if (!ConvertStringSidToSidW(expected.c_str(), &raw))
                return Status::InvalidExpectedSid;
            LocalMemory expectedMemory{raw};
            SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
            if (!IsValidSid(raw) ||
                std::memcmp(GetSidIdentifierAuthority(raw), &nt, sizeof(nt)) != 0 ||
                *GetSidSubAuthorityCount(raw) != 5 ||
                *GetSidSubAuthority(raw, 0) != SECURITY_NT_NON_UNIQUE ||
                *GetSidSubAuthority(raw, 4) < 1000)
                return Status::InvalidExpectedSid;
            LPWSTR canonical = nullptr;
            if (!ConvertSidToStringSidW(raw, &canonical)) return Status::Unavailable;
            LocalMemory canonicalMemory{canonical};
            if (expected != canonical) return Status::InvalidExpectedSid;

            TokenHandle thread;
            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &thread.Value))
                return Status::Impersonating;
            if (GetLastError() != ERROR_NO_TOKEN) return Status::Unavailable;
            TokenHandle process;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &process.Value))
                return Status::Unavailable;
            std::vector<std::byte> data;
            if (!Query(process.Value, TokenUser, data)) return Status::Unavailable;
            if (!EqualSid(raw, reinterpret_cast<const TOKEN_USER*>(data.data())->User.Sid))
                return Status::IdentityMismatch;

            TOKEN_ELEVATION elevation{};
            TOKEN_ELEVATION_TYPE elevationType{};
            DWORD bytes = 0;
            if (!GetTokenInformation(process.Value, TokenElevation, &elevation, sizeof(elevation), &bytes) ||
                !GetTokenInformation(process.Value, TokenElevationType, &elevationType, sizeof(elevationType), &bytes))
                return Status::Unavailable;
            if (elevation.TokenIsElevated || elevationType != TokenElevationTypeDefault)
                return Status::ElevatedOrSplitToken;
            alignas(DWORD) std::byte administrators[SECURITY_MAX_SID_SIZE]{};
            DWORD adminSize = sizeof(administrators);
            if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, administrators, &adminSize) ||
                !Query(process.Value, TokenGroups, data))
                return Status::Unavailable;
            const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(data.data());
            // Refuse even deny-only/disabled Administrators membership.
            for (DWORD i = 0; i < groups->GroupCount; ++i)
                if (EqualSid(groups->Groups[i].Sid, administrators))
                    return Status::AdministratorGroupPresent;

            // Presence, not just enabled state, is denied for this narrow
            // host policy. This is not a complete privilege/isolation audit.
            if (!Query(process.Value, TokenPrivileges, data)) return Status::Unavailable;
            const auto* privileges = reinterpret_cast<const TOKEN_PRIVILEGES*>(data.data());
            for (const auto* name : {L"SeDebugPrivilege", L"SeTcbPrivilege", L"SeBackupPrivilege",
                L"SeRestorePrivilege", L"SeTakeOwnershipPrivilege", L"SeCreateTokenPrivilege",
                L"SeAssignPrimaryTokenPrivilege", L"SeLoadDriverPrivilege", L"SeSecurityPrivilege",
                L"SeImpersonatePrivilege"})
            {
                LUID luid{};
                if (!LookupPrivilegeValueW(nullptr, name, &luid)) return Status::Unavailable;
                for (DWORD i = 0; i < privileges->PrivilegeCount; ++i)
                {
                    const auto& current = privileges->Privileges[i].Luid;
                    if (current.LowPart == luid.LowPart && current.HighPart == luid.HighPart)
                        return Status::HighRiskPrivilegePresent;
                }
            }
            return Status::Ready;
        }
        catch (...) { return Status::Unavailable; }
#endif
    }

    ProtectedHostLaunchReport QualifyProtectedHostLaunch(
        std::string_view configurationBytes, ProtectedHostLaunchPolicy policy)
    {
        try { return Prepare(configurationBytes, policy).Report; }
        catch (...) { return {}; }
    }

    ProtectedHostLaunchReport ServeOneConfiguredProtectedHost(
        std::string_view configurationBytes, ProtectedHostLaunchPolicy policy,
        const TrustedDelegatedEditApproval& trustedApproval)
    {
        ProtectedHostLaunchReport report;
        try
        {
            if (!trustedApproval)
            {
                report.Status = LaunchStatus::InvalidPolicy;
                return report;
            }
            auto prepared = Prepare(configurationBytes, policy);
            report = std::move(prepared.Report);
            if (!prepared.Configuration || report.Status != LaunchStatus::Ready) return report;
            report.Account = QualifyProtectedHostAccount(policy.ExpectedHostAccountSid);
            if (report.Account != ProtectedHostAccountStatus::Ready)
            {
                report.Status = LaunchStatus::AccountDenied;
                return report;
            }
            report.ServeInvoked = true;
            report.Service = ServeOneProtectedAgentPipe(std::move(*prepared.Configuration),
                policy.Principal, [&](const auto& workspace, const auto& journal,
                    const auto& scope, const auto& evidence) {
                    return QualifyProtectedHostAccount(policy.ExpectedHostAccountSid) ==
                            ProtectedHostAccountStatus::Ready &&
                        trustedApproval(workspace, journal, scope, evidence) &&
                        QualifyProtectedHostAccount(policy.ExpectedHostAccountSid) ==
                            ProtectedHostAccountStatus::Ready;
                });
            if (report.Service->Qualification != AgentProtectedHostStatus::Ready)
                report.Status = LaunchStatus::HostQualificationDenied;
            return report;
        }
        catch (...) { report.Status = LaunchStatus::Unavailable; return report; }
    }
}
