#pragma once

#include <BootstrapForge/CLI/RetainedProcessAccount.hpp>
#include <string>
#include <string_view>

namespace BootstrapForge::CLI
{
    // Observed process image pathname, not a measurement of loaded image
    // bytes, dependency trust, installer provenance, or account isolation.
    struct RetainedLaunchIdentity final
    {
        RetainedProcessAccount Account;
        std::wstring ImagePath;
        bool operator==(const RetainedLaunchIdentity&) const = default;
    };

    [[nodiscard]] inline std::optional<RetainedLaunchIdentity>
        ObserveRetainedLaunchIdentity(void* process)
    {
#ifdef _WIN32
        try
        {
            const auto before = ObserveRetainedProcessAccount(process);
            if (!before) return {};
            // Query the process itself, not a file inferred from its PID.
            std::wstring path(32768, L'\0');
            DWORD size = static_cast<DWORD>(path.size());
            if (!QueryFullProcessImageNameW(process, 0, path.data(), &size) ||
                size == 0 || size >= path.size()) return {};
            path.resize(size);
            if (path.find(L'\0') != path.npos) return {};
            const auto after = ObserveRetainedProcessAccount(process);
            if (!after || *before != *after) return {};
            return RetainedLaunchIdentity{*before, std::move(path)};
        }
        catch (...) { return {}; }
#else
        static_cast<void>(process);
        return {};
#endif
    }

    enum class LaunchIdentityMatch
    {
        ObservationsMatched, InvalidExpectation, Unavailable,
        ProcessMismatch, AccountMismatch, SessionMismatch, ImagePathMismatch
    };

    // Inputs must originate from independent owner-controlled policy and
    // retained launch evidence. No data from a request can establish trust.
    // A match is NOT authority, and cannot establish file provenance.
    [[nodiscard]] inline LaunchIdentityMatch MatchRetainedLaunchIdentity(
        void* process, const RetainedLaunchIdentity& expected)
    {
        using Result = LaunchIdentityMatch;
        const auto& path = expected.ImagePath;
        // Deliberately narrow Win32 drive-absolute spelling. No relative,
        // UNC, device, or alias expansion. Compare exactly as observed.
        if (!expected.Account.Process.ProcessId ||
            !expected.Account.Process.CreationTicks ||
            expected.Account.AccountSid.empty() ||
            path.size() < 4 || path.size() >= 32768 ||
            !((path[0] >= L'A' && path[0] <= L'Z') ||
              (path[0] >= L'a' && path[0] <= L'z')) ||
            path[1] != L':' || path[2] != L'\\' ||
            path.find_first_of(L"/:*?\"<>|", 2) != path.npos ||
            path.find(L'\0') != path.npos)
            return Result::InvalidExpectation;

        const auto account = QualifyRetainedProcessAccount(
            process, expected.Account.AccountSid, expected.Account.TokenSession);
        using AccountStatus = RetainedAccountQualification;
        switch (account)
        {
        case AccountStatus::InvalidExpectation: return Result::InvalidExpectation;
        case AccountStatus::Unavailable: return Result::Unavailable;
        case AccountStatus::IdentityMismatch: return Result::AccountMismatch;
        case AccountStatus::SessionMismatch: return Result::SessionMismatch;
        case AccountStatus::Matched: break;
        default: return Result::Unavailable;
        }
        const auto observed = ObserveRetainedLaunchIdentity(process);
        if (!observed) return Result::Unavailable;
        if (observed->Account.Process != expected.Account.Process)
            return Result::ProcessMismatch;
        if (observed->Account.AccountSid != expected.Account.AccountSid)
            return Result::AccountMismatch;
        if (observed->Account.TokenSession != expected.Account.TokenSession)
            return Result::SessionMismatch;
        if (observed->ImagePath != path) return Result::ImagePathMismatch;
        return Result::ObservationsMatched;
    }

    enum class DistinctLaunchMatch
    {
        ObservationsMatched, HostDenied, PeerDenied, SharedProcess, SharedAccount
    };

    // Reject a shared process or account even when both individual
    // observations match. This is still only observational qualification.
    [[nodiscard]] inline DistinctLaunchMatch MatchDistinctRetainedLaunches(
        void* host, const RetainedLaunchIdentity& expectedHost,
        void* peer, const RetainedLaunchIdentity& expectedPeer)
    {
        using Result = DistinctLaunchMatch;
        if (MatchRetainedLaunchIdentity(host, expectedHost) !=
            LaunchIdentityMatch::ObservationsMatched) return Result::HostDenied;
        if (MatchRetainedLaunchIdentity(peer, expectedPeer) !=
            LaunchIdentityMatch::ObservationsMatched) return Result::PeerDenied;
        if (expectedHost.Account.Process == expectedPeer.Account.Process)
            return Result::SharedProcess;
        if (expectedHost.Account.AccountSid == expectedPeer.Account.AccountSid)
            return Result::SharedAccount;
        // Recheck both handles. Observations have a finite lifetime and do
        // not replace the native admission or owner approval gates.
        if (MatchRetainedLaunchIdentity(host, expectedHost) !=
            LaunchIdentityMatch::ObservationsMatched) return Result::HostDenied;
        if (MatchRetainedLaunchIdentity(peer, expectedPeer) !=
            LaunchIdentityMatch::ObservationsMatched) return Result::PeerDenied;
        return Result::ObservationsMatched;
    }
}
