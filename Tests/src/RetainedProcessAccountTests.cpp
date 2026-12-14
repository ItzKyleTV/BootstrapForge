#include <BootstrapForge/CLI/RetainedProcessAccount.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
    using namespace BootstrapForge::CLI;
    using Status = RetainedAccountQualification;
    struct Handle final
    {
        HANDLE Value = nullptr;
        explicit Handle(HANDLE h = nullptr) : Value(h) {}
        ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };
    void Require(bool condition, const char* reason)
    {
        if (!condition) throw std::runtime_error(reason);
    }
    HANDLE Self(DWORD rights)
    {
        HANDLE h = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
            &h, rights, FALSE, 0) != FALSE, "fixture handle duplication");
        return h;
    }
    void Run()
    {
        Handle self(Self(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE));
        const auto actual = ObserveRetainedProcessAccount(self.Value);
        Require(actual && actual->Process.ProcessId == GetCurrentProcessId() &&
            actual->AccountSid.starts_with(L"S-1-"), "current token unavailable");
        Require(ObserveRetainedProcessAccount(self.Value) == actual, "unstable observation");
        Require(QualifyRetainedProcessAccount(self.Value, actual->AccountSid,
            actual->TokenSession) == Status::Matched, "exact identity refused");
        Require(QualifyRetainedProcessAccount(self.Value, actual->AccountSid) ==
            Status::Matched, "optional session refused");
        const auto wrongSid = actual->AccountSid == L"S-1-5-18" ? L"S-1-5-19" : L"S-1-5-18";
        Require(QualifyRetainedProcessAccount(self.Value, wrongSid) ==
            Status::IdentityMismatch, "wrong SID accepted");
        Require(QualifyRetainedProcessAccount(self.Value, actual->AccountSid,
            actual->TokenSession ^ 1u) == Status::SessionMismatch, "wrong session accepted");
        for (const auto invalid : {L"", L"Administrator", L"S-1-", L"S-1-5--18",
            L"S-1-5-18 ", L"S-1-5-018", L"S-1-5-4294967296"})
            Require(QualifyRetainedProcessAccount(self.Value, invalid) ==
                Status::InvalidExpectation, "malformed expectation accepted");
        Require(!ObserveRetainedProcessAccount(nullptr), "null accepted");
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Require(event.Value && !ObserveRetainedProcessAccount(event.Value), "event accepted");
        Handle sync(Self(SYNCHRONIZE));
        Require(QualifyRetainedProcessAccount(sync.Value, actual->AccountSid) ==
            Status::Unavailable, "missing query accepted");
        Handle query(Self(PROCESS_QUERY_LIMITED_INFORMATION));
        Require(!ObserveRetainedProcessAccount(query.Value), "missing synchronize accepted");

        std::wstring image(32768, L'\0');
        const auto n = GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
        Require(n && n < image.size(), "fixture image unavailable");
        image.resize(n);
        auto command = L"\"" + image + L"\" --fixture-wait";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        Require(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE,
            0, nullptr, nullptr, &startup, &child) != FALSE, "fixture launch failed");
        Handle process(child.hProcess), thread(child.hThread);
        HANDLE raw = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), process.Value, GetCurrentProcess(), &raw,
            PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0) != FALSE,
            "narrow child handle unavailable");
        Handle narrow(raw);
        const auto other = ObserveRetainedProcessAccount(narrow.Value);
        Require(other && other->Process.ProcessId == child.dwProcessId &&
            other->Process != actual->Process, "independent child observation refused");
        Require(other->AccountSid == actual->AccountSid &&
            other->TokenSession == actual->TokenSession, "same-account fixture mismatch");
        Require(QualifyRetainedProcessAccount(narrow.Value, actual->AccountSid,
            actual->TokenSession) == Status::Matched, "child identity refused");
        Require(QualifyRetainedProcessAccount(narrow.Value, wrongSid) ==
            Status::IdentityMismatch, "child impersonated expectation");
        Require(WaitForSingleObject(narrow.Value, 5000) == WAIT_OBJECT_0, "child timeout");
        DWORD code = 1;
        Require(GetExitCodeProcess(narrow.Value, &code) && code == 0, "child exit failed");
        Require(!ObserveRetainedProcessAccount(narrow.Value), "exited child accepted");
        Require(QualifyRetainedProcessAccount(narrow.Value, actual->AccountSid) ==
            Status::Unavailable, "exited child qualified");
        std::cout << "PASS: native retained-token SID/session qualification; actual child; "
            "wrong account, wrong session, invalid handle and exited process refused\n";
    }
}
int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && std::wstring_view(argv[1]) == L"--fixture-wait") { Sleep(1000); return 0; }
    if (argc != 1) return 2;
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
