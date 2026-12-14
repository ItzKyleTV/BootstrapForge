#include <BootstrapForge/CLI/RetainedLaunchIdentity.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
    using namespace BootstrapForge::CLI;
    using Status = LaunchIdentityMatch;
    using PairStatus = DistinctLaunchMatch;
    struct Handle final
    {
        HANDLE Value = nullptr;
        explicit Handle(HANDLE h = nullptr) : Value(h) {}
        ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };
    void Require(bool ok, const char* reason)
    {
        if (!ok) throw std::runtime_error(reason);
    }
    HANDLE Narrow(HANDLE source)
    {
        HANDLE h = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &h,
            PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0) != FALSE,
            "restricted fixture handle unavailable");
        return h;
    }
    void Run()
    {
        Handle self(Narrow(GetCurrentProcess()));
        const auto actual = ObserveRetainedLaunchIdentity(self.Value);
        Require(actual && actual->Account.Process.ProcessId == GetCurrentProcessId(),
            "current process image unavailable");
        Require(ObserveRetainedLaunchIdentity(self.Value) == actual, "unstable observation");
        Require(MatchRetainedLaunchIdentity(self.Value, *actual) == Status::ObservationsMatched,
            "exact observation rejected");
        auto changed = *actual;
        ++changed.Account.Process.CreationTicks;
        Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::ProcessMismatch,
            "wrong creation timestamp accepted");
        changed = *actual;
        ++changed.Account.Process.ProcessId;
        Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::ProcessMismatch,
            "wrong PID accepted");
        changed = *actual;
        changed.Account.AccountSid = actual->Account.AccountSid == L"S-1-5-18" ?
            L"S-1-5-19" : L"S-1-5-18";
        Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::AccountMismatch,
            "wrong account accepted");
        changed = *actual;
        changed.Account.TokenSession ^= 1u;
        Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::SessionMismatch,
            "wrong session accepted");
        changed = *actual;
        changed.ImagePath += L".other";
        Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::ImagePathMismatch,
            "wrong image path accepted");
        for (const auto bad : {L"", L"relative.exe", L"C:/image.exe",
            L"\\\\server\\share\\image.exe", L"C:\\image.exe:stream"})
        {
            changed = *actual;
            changed.ImagePath = bad;
            Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::InvalidExpectation,
                "unsupported image spelling accepted");
        }
        changed = *actual;
        changed.Account.AccountSid = L"administrator";
        Require(MatchRetainedLaunchIdentity(self.Value, changed) == Status::InvalidExpectation,
            "invalid account spelling accepted");
        Require(MatchRetainedLaunchIdentity(nullptr, *actual) == Status::Unavailable,
            "null process accepted");
        Require(MatchDistinctRetainedLaunches(self.Value, *actual, self.Value, *actual) ==
            PairStatus::SharedProcess, "single process accepted as distinct launch pair");

        std::wstring image(32768, L'\0');
        const auto n = GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
        Require(n && n < image.size(), "fixture image path unavailable");
        image.resize(n);
        auto command = L"\"" + image + L"\" --fixture-wait";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        Require(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE,
            0, nullptr, nullptr, &startup, &child) != FALSE, "fixture launch failed");
        Handle process(child.hProcess), thread(child.hThread), narrow(Narrow(process.Value));
        const auto observed = ObserveRetainedLaunchIdentity(narrow.Value);
        Require(observed && observed->Account.Process.ProcessId == child.dwProcessId,
            "child observation unavailable");
        Require(MatchRetainedLaunchIdentity(narrow.Value, *observed) == Status::ObservationsMatched,
            "child exact identity denied");
        Require(MatchDistinctRetainedLaunches(self.Value, *actual, narrow.Value, *observed) ==
            PairStatus::SharedAccount, "same-account processes accepted as distinct accounts");
        Require(MatchDistinctRetainedLaunches(nullptr, *actual, narrow.Value, *observed) ==
            PairStatus::HostDenied, "missing host accepted");
        Require(MatchDistinctRetainedLaunches(self.Value, *actual, nullptr, *observed) ==
            PairStatus::PeerDenied, "missing peer accepted");
        Require(MatchDistinctRetainedLaunches(self.Value, *actual, narrow.Value, *actual) ==
            PairStatus::PeerDenied, "substituted peer accepted");
        Require(WaitForSingleObject(narrow.Value, 5000) == WAIT_OBJECT_0, "fixture exit timeout");
        DWORD code = 1;
        Require(GetExitCodeProcess(narrow.Value, &code) && code == 0, "fixture exit failed");
        Require(MatchRetainedLaunchIdentity(narrow.Value, *observed) == Status::Unavailable,
            "exited child accepted");
        std::cout << "PASS: retained process/account/session/image observations and "
            "shared-account pair rejection; no executable attestation or edit authority\n";
    }
}
int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && std::wstring_view(argv[1]) == L"--fixture-wait") { Sleep(1000); return 0; }
    if (argc != 1) return 2;
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
