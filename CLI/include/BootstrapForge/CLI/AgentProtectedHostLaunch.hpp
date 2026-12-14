#pragma once

#include <BootstrapForge/CLI/AgentProtectedHostConfiguration.hpp>

namespace BootstrapForge::CLI
{
    // Owner-controlled in-process policy. Never decode these fields from
    // an agent request, or derive the digest/SID from the untrusted input.
    struct ProtectedHostLaunchPolicy final
    {
        std::string ExpectedConfigurationBlake3;
        std::wstring ExpectedHostAccountSid;
        std::string Principal;
    };

    enum class ProtectedHostAccountStatus
    {
        Ready, InvalidExpectedSid, IdentityMismatch, Impersonating,
        ElevatedOrSplitToken, AdministratorGroupPresent, HighRiskPrivilegePresent, Unavailable
    };

    enum class ProtectedHostLaunchStatus
    {
        Ready, InvalidPolicy, ConfigurationDenied, AccountDenied,
        HostQualificationDenied, Unavailable
    };

    struct ProtectedHostLaunchReport final
    {
        ProtectedHostLaunchStatus Status = ProtectedHostLaunchStatus::Unavailable;
        std::optional<ProtectedHostConfigurationStatus> Configuration;
        std::optional<ProtectedHostAccountStatus> Account;
        std::optional<AgentProtectedHostStatus> Qualification;
        std::optional<AgentProtectedHostReport> Service;
        bool ServeInvoked = false;
    };

    // Non-mutating current-token observation, not proof of account
    // isolation, executable provenance, or future privileges.
    [[nodiscard]] ProtectedHostAccountStatus QualifyProtectedHostAccount(
        std::wstring_view expectedAccountSid);

    // Trusted owner launcher calls only; no file loading or shell dispatch.
    // Ready means the current configuration/account/storage gates passed.
    [[nodiscard]] ProtectedHostLaunchReport QualifyProtectedHostLaunch(
        std::string_view configurationBytes, ProtectedHostLaunchPolicy policy);

    // Explicit one-shot call from a trusted launcher. Requires a real
    // owner-controlled approver, rechecks account around approval, and
    // delegates to the native host (which requalifies storage). No automatic
    // launch, process creation, retry or serialized approval.
    [[nodiscard]] ProtectedHostLaunchReport ServeOneConfiguredProtectedHost(
        std::string_view configurationBytes, ProtectedHostLaunchPolicy policy,
        const TrustedDelegatedEditApproval& trustedApproval);
}
