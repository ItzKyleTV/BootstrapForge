#include <BootstrapForge/CLI/CliApplication.hpp>
#include "SessionDeadline.hpp"
#include <thread>
#include <optional>

#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#include <fcntl.h>
#include <io.h>
#include <cstdio>
#else
#include <unistd.h>
#endif

namespace
{
    bool IsInteractiveApprovalSession() noexcept
    {
#ifdef _WIN32
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
        DWORD consoleMode = 0;
        return input != nullptr && input != INVALID_HANDLE_VALUE &&
            error != nullptr && error != INVALID_HANDLE_VALUE &&
            GetConsoleMode(input, &consoleMode) != 0 &&
            GetConsoleMode(error, &consoleMode) != 0;
#else
        return isatty(STDIN_FILENO) != 0 &&
            isatty(STDERR_FILENO) != 0;
#endif
    }

#ifdef _WIN32
    bool ToUtf8(const wchar_t* value, std::string& output)
    {
        if (value == nullptr)
        {
            return false;
        }
        const int required = WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0, nullptr, nullptr);
        if (required <= 0)
        {
            return false;
        }
        output.resize(static_cast<std::size_t>(required));
        if (required == 1)
        {
            output.clear();
            return true;
        }
        if (WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, value, -1,
            output.data(), required, nullptr, nullptr) != required)
        {
            output.clear();
            return false;
        }
        output.pop_back();
        return true;
    }
#endif
}

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[])
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    std::vector<std::string> arguments;
    arguments.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int index = 1; index < argc; ++index)
    {
        std::string value;
        if (!ToUtf8(argv[index], value))
        {
            std::cerr << "Invalid UTF-16 command-line argument.\n";
            return static_cast<int>(BootstrapForge::CLI::CliExitCode::InvalidArguments);
        }
        arguments.push_back(std::move(value));
    }
#else
int main(int argc, char* argv[])
{
    std::vector<std::string> arguments;
    arguments.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    for (int index = 1; index < argc; ++index)
    {
        arguments.emplace_back(argv[index]);
    }
#endif
#ifdef _WIN32
    if (!arguments.empty() && (arguments.front() == "inspection-session" ||
        arguments.front() == "mixed-inspect" || arguments.front() == "context-package"))
    {
        // Preserve protocol bytes, including Ctrl-Z, rather than applying
        // Windows text-mode EOF or CRLF translation to the framed stream.
        if (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
            _setmode(_fileno(stdout), _O_BINARY) == -1)
            return static_cast<int>(BootstrapForge::CLI::CliExitCode::FilesystemFailure);
    }
#endif
    if (!arguments.empty() && arguments.front() == "inspection-session")
        std::cin.tie(nullptr); // protocol replies are explicitly flushed
#ifdef _WIN32
    // A dedicated read-only child can enforce hard deadlines even when a
    // synchronous filesystem or stream call blocks. Never install this
    // process-termination watchdog for embedded calls or mutation commands.
    std::optional<BootstrapForge::CLI::Details::SessionDeadline> deadline;
    std::jthread watchdog;
    if (arguments.size() == 5 && arguments[0] == "inspection-session" &&
        arguments[1] == "--workspace" && arguments[3] == "--protocol" &&
        arguments[4] == "2")
    {
        deadline.emplace();
        BootstrapForge::CLI::Details::ActiveSessionDeadline = &*deadline;
        watchdog = std::jthread([&](std::stop_token stop) {
            while (!stop.stop_requested())
            {
                const auto now = deadline->Tick();
                if (now >= deadline->Absolute ||
                    now >= deadline->Deadline.load(std::memory_order_relaxed))
                {
                    // Only terminate this explicitly launched read-only
                    // session child. The parent treats a broken frame as
                    // incomplete and may establish a fresh session.
                    TerminateProcess(GetCurrentProcess(), 124);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
    }
#endif
    const auto result = BootstrapForge::CLI::CliApplication{}.Run(
        arguments, std::cin, std::cout, std::cerr, IsInteractiveApprovalSession());
#ifdef _WIN32
    watchdog.request_stop();
    BootstrapForge::CLI::Details::ActiveSessionDeadline = nullptr;
#endif
    return static_cast<int>(result.Code);
}
