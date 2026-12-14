#include <BootstrapForge/CLI/RetainedProcessObservation.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
    using namespace BootstrapForge::CLI;
    struct Handle
    {
        HANDLE Value;
        explicit Handle(HANDLE value) : Value(value) {}
        ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };
    void Require(bool condition, const char* why)
    {
        if (!condition) throw std::runtime_error(why);
    }
    HANDLE DuplicateSelf(DWORD rights)
    {
        HANDLE result = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
            GetCurrentProcess(), &result, rights, FALSE, 0) != FALSE,
            "cannot duplicate fixture process handle");
        return result;
    }
    void Run()
    {
        Handle process(DuplicateSelf(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE));
        const auto observed = ObserveRetainedServerProcess(process.Value);
        Require(observed && observed->ProcessId == GetCurrentProcessId() &&
            observed->CreationTicks, "live retained handle denied");
        Require(ObserveRetainedServerProcess(process.Value) == observed, "unstable identity");
        Require(!ObserveRetainedServerProcess(nullptr), "null accepted");
        Require(!ObserveRetainedServerProcess(INVALID_HANDLE_VALUE), "invalid handle accepted");
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        Require(event.Value && !ObserveRetainedServerProcess(event.Value), "event accepted as process");
        Handle query(DuplicateSelf(PROCESS_QUERY_LIMITED_INFORMATION));
        Handle sync(DuplicateSelf(SYNCHRONIZE));
        Require(!ObserveRetainedServerProcess(query.Value), "missing synchronize accepted");
        Require(!ObserveRetainedServerProcess(sync.Value), "missing query accepted");

        // Actual local pipe object, same-process non-mutating identity probe.
        // No agent protocol, request bytes, approval, or execution.
        const auto name = L"\\\\.\\pipe\\BootstrapForge.IdentityFixture." +
            std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
        Handle server(CreateNamedPipeW(name.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, 1024, 1024, 0, nullptr));
        Require(server.Value != INVALID_HANDLE_VALUE, "fixture pipe creation failed");
        Handle client(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE,
            0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        Require(client.Value != INVALID_HANDLE_VALUE, "fixture connection failed");
        Require(MatchesRetainedPipeServer(client.Value, process.Value, *observed),
            "actual pipe server denied");
        auto wrong = *observed;
        ++wrong.ProcessId;
        Require(!MatchesRetainedPipeServer(client.Value, process.Value, wrong), "wrong pid accepted");
        wrong = *observed;
        ++wrong.CreationTicks;
        Require(!MatchesRetainedPipeServer(client.Value, process.Value, wrong), "wrong creation accepted");
        Require(!MatchesRetainedPipeServer(client.Value, event.Value, *observed), "nonprocess accepted");
        Require(!MatchesRetainedPipeServer(event.Value, process.Value, *observed), "nonpipe accepted");
        Require(!MatchesRetainedPipeServer(nullptr, process.Value, *observed), "null pipe accepted");

        // Start only this test executable in its immediate-exit fixture mode,
        // not an arbitrary executable or command. Retain the kernel handle.
        std::wstring image(32768, L'\0');
        const auto count = GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
        Require(count && count < image.size(), "fixture image path unavailable");
        image.resize(count);
        auto command = L"\"" + image + L"\" --fixture-exit";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION child{};
        Require(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr,
            FALSE, 0, nullptr, nullptr, &startup, &child) != FALSE, "fixture launch failed");
        Handle childProcess(child.hProcess), childThread(child.hThread);
        Require(WaitForSingleObject(childProcess.Value, 10000) == WAIT_OBJECT_0,
            "fixture did not exit");
        DWORD exitCode = 1;
        Require(GetExitCodeProcess(childProcess.Value, &exitCode) && !exitCode, "fixture exit failure");
        Require(!ObserveRetainedServerProcess(childProcess.Value), "terminated process accepted");
        Require(!MatchesRetainedPipeServer(client.Value, childProcess.Value, *observed),
            "terminated process matched");
        std::cout << "Live retained process and actual pipe identity checks passed; no edit traffic\n";
    }
}
int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && std::wstring_view(argv[1]) == L"--fixture-exit") return 0;
    if (argc != 1) return 2;
    try { Run(); return 0; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
