#include <BootstrapForge/CLI/RetainedProcessObservation.hpp>

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
    using namespace BootstrapForge::CLI;
    constexpr DWORD DeadlineMs = 5000;
    constexpr std::wstring_view Prefix = L"\\\\.\\pipe\\BootstrapForge.SeparateIdentityFixture.";
    struct Handle final
    {
        HANDLE Value;
        explicit Handle(HANDLE value = nullptr) : Value(value) {}
        ~Handle() { if (Valid()) CloseHandle(Value); }
        bool Valid() const { return Value && Value != INVALID_HANDLE_VALUE; }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };

    void Require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    template<class Start>
    bool BoundedIo(HANDLE pipe, Start start, DWORD& count, bool connect = false)
    {
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event.Valid()) return false;
        OVERLAPPED operation{};
        operation.hEvent = event.Value;
        if (start(&operation, &count)) return true;
        const DWORD error = GetLastError();
        if (connect && error == ERROR_PIPE_CONNECTED) return true;
        if (error != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(event.Value, DeadlineMs) == WAIT_OBJECT_0)
            return GetOverlappedResult(pipe, &operation, &count, FALSE) != FALSE;
        CancelIoEx(pipe, &operation);
        GetOverlappedResult(pipe, &operation, &count, TRUE);
        return false;
    }

    bool ValidSuffix(std::wstring_view suffix)
    {
        return !suffix.empty() && suffix.size() <= 48 &&
            suffix.find_first_not_of(L"0123456789-") == suffix.npos;
    }

    // Test-only child: fixed one-byte round trip, never an edit, shell,
    // agent message, credential, or service operation.
    int FixtureServer(std::wstring_view suffix)
    {
        if (!ValidSuffix(suffix)) return 2;
        const auto name = std::wstring(Prefix) + std::wstring(suffix);
        Handle pipe(CreateNamedPipeW(name.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, 16, 16, 0, nullptr));
        if (!pipe.Valid()) return 3;
        DWORD count = 0;
        if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD*) {
            return ConnectNamedPipe(pipe.Value, ov);
        }, count, true)) return 4;
        char probe[2]{};
        count = 0;
        if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
            return ReadFile(pipe.Value, probe, sizeof(probe), n, ov);
        }, count) || count != 1 || probe[0] != 'Q') return 5;
        const char reply = 'A';
        count = 0;
        if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
            return WriteFile(pipe.Value, &reply, 1, n, ov);
        }, count) || count != 1) return 6;
        // A second fixed byte acknowledges receipt. This avoids a close
        // racing the client's response read, without an unbounded flush.
        count = 0;
        if (!BoundedIo(pipe.Value, [&](OVERLAPPED* ov, DWORD* n) {
            return ReadFile(pipe.Value, probe, sizeof(probe), n, ov);
        }, count) || count != 1 || probe[0] != 'D') return 7;
        return 0;
    }

    void Run()
    {
        const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64());
        const auto name = std::wstring(Prefix) + suffix;
        std::wstring image(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
        Require(length && length < image.size(), "fixture executable path unavailable");
        image.resize(length);
        auto command = L"\"" + image + L"\" --fixture-server " + suffix;
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        Require(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr,
            FALSE, 0, nullptr, nullptr, &startup, &child) != FALSE, "fixture launch failed");
        Handle process(child.hProcess), thread(child.hThread);
        // Narrow a handle already retained from CreateProcess, never open
        // an arbitrary PID and never modify any process object's ACL.
        HANDLE raw = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), process.Value, GetCurrentProcess(),
            &raw, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0) != FALSE,
            "restricted retained handle duplication failed");
        Handle restricted(raw);
        DWORD flags = 0;
        Require(GetHandleInformation(restricted.Value, &flags) && !(flags & HANDLE_FLAG_INHERIT),
            "restricted handle unexpectedly inheritable");
        const auto expected = ObserveRetainedServerProcess(restricted.Value);
        Require(expected && expected->ProcessId == child.dwProcessId &&
            expected->ProcessId != GetCurrentProcessId(), "child process identity unavailable");

        // Only pre-write readiness polling, bounded by a deadline. Once
        // connected, the fixture never reconnects or resends.
        HANDLE connected = INVALID_HANDLE_VALUE;
        const auto start = GetTickCount64();
        while (GetTickCount64() - start < DeadlineMs)
        {
            connected = CreateFileW(name.c_str(), FILE_READ_DATA | FILE_WRITE_DATA |
                FILE_WRITE_ATTRIBUTES | SYNCHRONIZE, 0, nullptr, OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
            if (connected != INVALID_HANDLE_VALUE) break;
            const auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) break;
            if (WaitForSingleObject(restricted.Value, 0) != WAIT_TIMEOUT) break;
            Sleep(10);
        }
        Handle client(connected);
        Require(client.Valid(), "child fixture pipe unavailable");
        Require(MatchesRetainedPipeServer(client.Value, restricted.Value, *expected),
            "actual separate-process pipe identity denied");
        HANDLE selfRaw = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
            &selfRaw, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, 0) != FALSE,
            "parent observation handle unavailable");
        Handle self(selfRaw);
        const auto parent = ObserveRetainedServerProcess(self.Value);
        Require(parent && !MatchesRetainedPipeServer(client.Value, self.Value, *parent),
            "wrong live process accepted");
        auto wrongTime = *expected;
        ++wrongTime.CreationTicks;
        Require(!MatchesRetainedPipeServer(client.Value, restricted.Value, wrongTime),
            "wrong creation time accepted");

        DWORD mode = PIPE_READMODE_MESSAGE;
        Require(SetNamedPipeHandleState(client.Value, &mode, nullptr, nullptr) != FALSE,
            "fixture message mode unavailable");
        Require(MatchesRetainedPipeServer(client.Value, restricted.Value, *expected),
            "identity changed before fixed probe");
        const char probe = 'Q';
        DWORD count = 0;
        Require(BoundedIo(client.Value, [&](OVERLAPPED* ov, DWORD* n) {
            return WriteFile(client.Value, &probe, 1, n, ov);
        }, count) && count == 1, "fixed probe failed");
        char reply[2]{};
        count = 0;
        Require(BoundedIo(client.Value, [&](OVERLAPPED* ov, DWORD* n) {
            return ReadFile(client.Value, reply, sizeof(reply), n, ov);
        }, count) && count == 1 && reply[0] == 'A', "fixed response failed");
        const char done = 'D';
        count = 0;
        Require(BoundedIo(client.Value, [&](OVERLAPPED* ov, DWORD* n) {
            return WriteFile(client.Value, &done, 1, n, ov);
        }, count) && count == 1, "fixed acknowledgement failed");
        Require(WaitForSingleObject(restricted.Value, DeadlineMs) == WAIT_OBJECT_0,
            "child fixture did not exit");
        DWORD exitCode = 1;
        Require(GetExitCodeProcess(restricted.Value, &exitCode) && exitCode == 0,
            "child fixture exit failure");
        Require(!ObserveRetainedServerProcess(restricted.Value), "exited child accepted");
        Require(!MatchesRetainedPipeServer(client.Value, restricted.Value, *expected),
            "exited server accepted");
        std::cout << "PASS: separate-process retained narrow handle, wrong-live-process refusal, "
            "fixed probe/response, clean child exit and post-exit refusal; same account only\n";
    }
}

int wmain(int argc, wchar_t** argv)
{
    if (argc == 3 && std::wstring_view(argv[1]) == L"--fixture-server")
        return FixtureServer(argv[2]);
    if (argc != 1) return 2;
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
