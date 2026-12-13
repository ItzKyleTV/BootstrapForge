#pragma once

#include <BootstrapForge/CLI/RetainedProcessObservation.hpp>
#include <string>
#include <string_view>
#include <vector>
#include <cstddef>

#ifdef _WIN32
#include <sddl.h>
#endif

namespace BootstrapForge::CLI
{
    // Read-only observation of the primary token of a retained process.
    // Not proof of executable provenance, privilege isolation, or future
    // token state. Never acquire a process handle from a requester PID.
    struct RetainedProcessAccount final
    {
        RetainedProcessObservation Process;
        std::wstring AccountSid;
        std::uint32_t TokenSession = 0;
        bool operator==(const RetainedProcessAccount&) const = default;
    };

    [[nodiscard]] inline std::optional<RetainedProcessAccount>
        ObserveRetainedProcessAccount(void* process)
    {
#ifdef _WIN32
        try
        {
            const auto before = ObserveRetainedServerProcess(process);
            if (!before) return {};
            struct TokenHandle final
            {
                HANDLE Value = nullptr;
                ~TokenHandle() { if (Value) CloseHandle(Value); }
            } token;
            if (!OpenProcessToken(process, TOKEN_QUERY, &token.Value)) return {};
            DWORD bytes = 0;
            if (GetTokenInformation(token.Value, TokenUser, nullptr, 0, &bytes) ||
                GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
                bytes < sizeof(TOKEN_USER) || bytes > 65536) return {};
            std::vector<std::max_align_t> buffer(
                (bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
            if (!GetTokenInformation(token.Value, TokenUser, buffer.data(), bytes, &bytes) ||
                bytes < sizeof(TOKEN_USER)) return {};
            const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
            if (!user->User.Sid || !IsValidSid(user->User.Sid)) return {};
            struct SidString final
            {
                LPWSTR Value = nullptr;
                ~SidString() { if (Value) LocalFree(Value); }
            } sid;
            if (!ConvertSidToStringSidW(user->User.Sid, &sid.Value) || !sid.Value) return {};
            DWORD session = 0;
            DWORD sessionBytes = 0;
            if (!GetTokenInformation(token.Value, TokenSessionId, &session,
                sizeof(session), &sessionBytes) || sessionBytes != sizeof(session)) return {};
            RetainedProcessAccount result{*before, sid.Value, session};
            const auto after = ObserveRetainedServerProcess(process);
            if (!after || *after != *before) return {};
            return result;
        }
        catch (...) { return {}; }
#else
        static_cast<void>(process);
        return {};
#endif
    }

    enum class RetainedAccountQualification
    {
        Matched, Unavailable, InvalidExpectation, IdentityMismatch, SessionMismatch
    };

    // Independent owner expectations only. Exact canonical SID spelling is
    // intentional; no account-name lookup, aliases, or default allowance.
    [[nodiscard]] inline RetainedAccountQualification QualifyRetainedProcessAccount(
        void* process, std::wstring_view expectedSid,
        std::optional<std::uint32_t> expectedTokenSession = {})
    {
        using Status = RetainedAccountQualification;
        if (expectedSid.empty() || expectedSid.size() > 184 ||
            !expectedSid.starts_with(L"S-1-") ||
            expectedSid.find_first_not_of(L"S-0123456789") != expectedSid.npos ||
            expectedSid.back() == L'-') return Status::InvalidExpectation;
#ifdef _WIN32
        try
        {
            struct SidMemory final
            {
                PSID Value = nullptr;
                ~SidMemory() { if (Value) LocalFree(Value); }
            } parsed;
            const std::wstring input(expectedSid);
            if (!ConvertStringSidToSidW(input.c_str(), &parsed.Value) ||
                !IsValidSid(parsed.Value)) return Status::InvalidExpectation;
            struct SidText final
            {
                LPWSTR Value = nullptr;
                ~SidText() { if (Value) LocalFree(Value); }
            } canonical;
            if (!ConvertSidToStringSidW(parsed.Value, &canonical.Value) ||
                !canonical.Value) return Status::Unavailable;
            if (input != canonical.Value) return Status::InvalidExpectation;
            const auto actual = ObserveRetainedProcessAccount(process);
            if (!actual) return Status::Unavailable;
            if (actual->AccountSid != expectedSid) return Status::IdentityMismatch;
            if (expectedTokenSession && actual->TokenSession != *expectedTokenSession)
                return Status::SessionMismatch;
            return Status::Matched;
        }
        catch (...) { return Status::Unavailable; }
#else
        static_cast<void>(process);
        static_cast<void>(expectedTokenSession);
        return Status::Unavailable;
#endif
    }
}
