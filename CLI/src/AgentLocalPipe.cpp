#include <BootstrapForge/CLI/AgentLocalPipe.hpp>
#include <BootstrapForge/CLI/RetainedProcessObservation.hpp>

#include <algorithm>
#include <exception>
#include <string_view>
#include <vector>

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
        using Status = AgentLocalPipeStatus;
        constexpr DWORD IoDeadlineMs = 5000;
        struct Handle final
        {
            HANDLE Value;
            explicit Handle(HANDLE value) : Value(value) {}
            ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
            bool Valid() const { return Value && Value != INVALID_HANDLE_VALUE; }
        };
        struct LocalMemory final
        {
            HLOCAL Value = nullptr;
            ~LocalMemory() { if (Value) LocalFree(Value); }
        };
        bool Identifier(std::string_view value)
        {
            return !value.empty() && value.size() <= 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
                });
        }

        template<class Start>
        bool BoundedIo(HANDLE pipe, Start start, DWORD& count, bool connecting = false)
        {
            Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!event.Valid()) return false;
            OVERLAPPED pending{};
            pending.hEvent = event.Value;
            if (start(&pending, &count)) return true;
            const DWORD error = GetLastError();
            if (connecting && error == ERROR_PIPE_CONNECTED) return true;
            if (error != ERROR_IO_PENDING) return false;
            if (WaitForSingleObject(event.Value, IoDeadlineMs) == WAIT_OBJECT_0)
                return GetOverlappedResult(pipe, &pending, &count, FALSE) != FALSE;
            // The OVERLAPPED and its buffer must outlive cancellation.
            CancelIoEx(pipe, &pending);
            GetOverlappedResult(pipe, &pending, &count, TRUE);
            return false;
        }

        bool PeerMatches(HANDLE pipe, PSID expected)
        {
            // Windows identifies the sender of the last message read.
            if (!ImpersonateNamedPipeClient(pipe)) return false;
            HANDLE raw = nullptr;
            const bool opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &raw) != FALSE;
            // Never enter the executor with the peer's impersonation token.
            if (!RevertToSelf()) std::terminate();
            Handle token(raw);
            if (!opened || !token.Valid()) return false;
            SECURITY_IMPERSONATION_LEVEL level{};
            DWORD size = 0;
            if (!GetTokenInformation(token.Value, TokenImpersonationLevel,
                &level, sizeof(level), &size) || level < SecurityIdentification)
                return false;
            GetTokenInformation(token.Value, TokenUser, nullptr, 0, &size);
            if (size == 0 || size > 65536) return false;
            std::vector<std::byte> data(size);
            if (!GetTokenInformation(token.Value, TokenUser, data.data(), size, &size))
                return false;
            const auto* user = reinterpret_cast<const TOKEN_USER*>(data.data());
            return EqualSid(user->User.Sid, expected) != FALSE;
        }
    }
#endif

    AgentLocalClientResult ExchangeAgentLocalPipe(
        std::string_view pipeSuffix, std::string_view requestBytes,
        void* trustedServerProcess)
    {
        using ClientStatus = AgentLocalClientStatus;
#ifdef _WIN32
        bool attemptedWrite = false;
        try
        {
            if (!Identifier(pipeSuffix) ||
                DecodeAgentEditRequest(requestBytes).Status != AgentRequestDecodeStatus::Ready)
                return {ClientStatus::InvalidRequest, {}};
            const auto expectedProcess = ObserveRetainedServerProcess(trustedServerProcess);
            if (!expectedProcess)
                return {ClientStatus::ServerIdentityDenied, {}};
            const std::wstring name = L"\\\\.\\pipe\\BootstrapForge.Agent." +
                std::wstring(pipeSuffix.begin(), pipeSuffix.end());
            Handle pipe(CreateFileW(name.c_str(),
                FILE_READ_DATA | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE, 0, nullptr,
                OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT |
                SECURITY_IDENTIFICATION, nullptr));
            if (!pipe.Valid()) return {ClientStatus::Unavailable, {}};
            if (!MatchesRetainedPipeServer(pipe.Value, trustedServerProcess, *expectedProcess))
                return {ClientStatus::ServerIdentityDenied, {}};
            DWORD mode = PIPE_READMODE_MESSAGE;
            if (!SetNamedPipeHandleState(pipe.Value, &mode, nullptr, nullptr))
                return {ClientStatus::Unavailable, {}};
            // The connected handle is bound to this instance. Do not
            // reconnect or send the request a second time on any failure.
            DWORD count = 0;
            attemptedWrite = true;
            if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
                return WriteFile(pipe.Value, requestBytes.data(),
                    static_cast<DWORD>(requestBytes.size()), n, ov);
            }, count) || count != requestBytes.size())
                return {ClientStatus::OutcomeUnknown, {}};
            std::string response(4097, '\0');
            count = 0;
            if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
                return ReadFile(pipe.Value, response.data(),
                    static_cast<DWORD>(response.size()), n, ov);
            }, count) || count == 0 || count > 4096)
                return {ClientStatus::OutcomeUnknown, {}};
            response.resize(count);
            return {ClientStatus::Responded, std::move(response)};
        }
        catch (...) {
            return {attemptedWrite ? ClientStatus::OutcomeUnknown : ClientStatus::Unavailable, {}};
        }
#else
        static_cast<void>(pipeSuffix);
        static_cast<void>(requestBytes);
        static_cast<void>(trustedServerProcess);
        return {ClientStatus::Unavailable, {}};
#endif
    }

    AgentLocalPipeStatus ServeOneAgentLocalPipe(
        AgentLocalPipeBinding binding,
        std::span<const AgentWorkspaceBinding> ownerRegistry,
        const AgentHostLedger& ledger,
        const TrustedDelegatedEditApproval& trustedApproval)
    {
#ifdef _WIN32
        using Status = AgentLocalPipeStatus;
        bool dispatched = false;
        try
        {
            if (!Identifier(binding.PipeSuffix) || !Identifier(binding.Principal) ||
                binding.AllowedUserSid.empty() || binding.AllowedUserSid.size() > 184 ||
                !ledger.Claim || !ledger.Finish || !trustedApproval)
                return Status::InvalidConfiguration;
            // Require a dedicated non-impersonating server thread.
            HANDLE previous = nullptr;
            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &previous))
            {
                CloseHandle(previous);
                return Status::InvalidConfiguration;
            }
            if (GetLastError() != ERROR_NO_TOKEN) return Status::InvalidConfiguration;
            PSID rawSid = nullptr;
            if (!ConvertStringSidToSidW(binding.AllowedUserSid.c_str(), &rawSid))
                return Status::InvalidConfiguration;
            LocalMemory sid{rawSid};
            LPWSTR canonical = nullptr;
            if (!ConvertSidToStringSidW(rawSid, &canonical))
                return Status::InvalidConfiguration;
            LocalMemory canonicalMemory{canonical};
            if (binding.AllowedUserSid != canonical)
                return Status::InvalidConfiguration;
            // Explicit read/write data rights, not GENERIC_WRITE (which
            // includes FILE_CREATE_PIPE_INSTANCE). No Everyone ACE.
            const std::wstring sddl = L"D:P(A;;0x0012019b;;;" + binding.AllowedUserSid + L")";
            PSECURITY_DESCRIPTOR rawDescriptor = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),
                SDDL_REVISION_1, &rawDescriptor, nullptr))
                return Status::InvalidConfiguration;
            LocalMemory descriptor{rawDescriptor};
            SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), rawDescriptor, FALSE};
            const std::wstring name = L"\\\\.\\pipe\\BootstrapForge.Agent." +
                std::wstring(binding.PipeSuffix.begin(), binding.PipeSuffix.end());
            Handle pipe(CreateNamedPipeW(name.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1, 4096, 65536, 0, &security));
            if (!pipe.Valid()) return Status::Unavailable;
            DWORD count = 0;
            if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD*) {
                return ConnectNamedPipe(pipe.Value, ov);
            }, count, true))
                return Status::TransportFailure;
            std::string bytes(MaximumAgentRequestBytes + 1, '\0');
            if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
                return ReadFile(pipe.Value, bytes.data(), static_cast<DWORD>(bytes.size()), n, ov);
            }, count) || count == 0 || count > MaximumAgentRequestBytes)
                return Status::TransportFailure;
            if (!PeerMatches(pipe.Value, rawSid)) return Status::PeerDenied;
            bytes.resize(count);
            const auto decoded = DecodeAgentEditRequest(bytes);
            std::string response;
            if (decoded.Status != AgentRequestDecodeStatus::Ready || !decoded.Request)
                response = R"({"schemaVersion":1,"status":"invalid_request"})";
            else
            {
                dispatched = true;
                response = EncodeAgentEditResponse(ExecuteAdmittedAgentEdit(
                    {binding.Principal}, ownerRegistry, *decoded.Request, ledger, trustedApproval));
            }
            count = 0;
            if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
                return WriteFile(pipe.Value, response.data(), static_cast<DWORD>(response.size()), n, ov);
            }, count) || count != response.size())
                return Status::ResponseLost;
            return Status::Responded;
        }
        catch (...) { return dispatched ? Status::ResponseLost : Status::TransportFailure; }
#else
        static_cast<void>(binding);
        static_cast<void>(ownerRegistry);
        static_cast<void>(ledger);
        static_cast<void>(trustedApproval);
        return AgentLocalPipeStatus::Unavailable;
#endif
    }
}
