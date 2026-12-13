#define NOMINMAX
#include <Windows.h>

#include <string>
#include <filesystem>
#include <fstream>
#include <vector>

namespace
{
    class UniqueHandle final
    {
    public:
        explicit UniqueHandle(HANDLE value = INVALID_HANDLE_VALUE) noexcept
            : value_(value)
        {
        }

        ~UniqueHandle()
        {
            if (value_ != INVALID_HANDLE_VALUE && value_ != nullptr)
            {
                CloseHandle(value_);
            }
        }

        UniqueHandle(const UniqueHandle&) = delete;
        UniqueHandle& operator=(const UniqueHandle&) = delete;

        UniqueHandle(UniqueHandle&& other) noexcept
            : value_(other.value_)
        {
            other.value_ = INVALID_HANDLE_VALUE;
        }

        UniqueHandle& operator=(UniqueHandle&& other) noexcept
        {
            if (this != &other)
            {
                if (value_ != INVALID_HANDLE_VALUE && value_ != nullptr)
                {
                    CloseHandle(value_);
                }
                value_ = other.value_;
                other.value_ = INVALID_HANDLE_VALUE;
            }
            return *this;
        }

        [[nodiscard]] HANDLE Get() const noexcept
        {
            return value_;
        }

    private:
        HANDLE value_;
    };

    void Report(HANDLE output, const std::string& message) noexcept
    {
        if (output == nullptr || output == INVALID_HANDLE_VALUE)
        {
            return;
        }

        DWORD written = 0;
        WriteFile(output, message.data(),
            static_cast<DWORD>(message.size()), &written, nullptr);
    }

    std::wstring QuoteArgument(const std::wstring& argument)
    {
        std::wstring quoted(1, L'"');
        std::size_t backslashes = 0;
        for (const wchar_t character : argument)
        {
            if (character == L'\\')
            {
                ++backslashes;
                continue;
            }

            if (character == L'"')
            {
                quoted.append(backslashes * 2 + 1, L'\\');
            }
            else
            {
                quoted.append(backslashes, L'\\');
            }
            backslashes = 0;
            quoted.push_back(character);
        }
        quoted.append(backslashes * 2, L'\\');
        quoted.push_back(L'"');
        return quoted;
    }

    void AppendArgument(std::wstring& command, const std::wstring& argument)
    {
        if (!command.empty())
        {
            command.push_back(L' ');
        }
        command.append(QuoteArgument(argument));
    }

    void AddKeyEvent(
        std::vector<INPUT_RECORD>& records,
        const wchar_t character,
        const WORD virtualKey)
    {
        INPUT_RECORD record{};
        record.EventType = KEY_EVENT;
        record.Event.KeyEvent.bKeyDown = TRUE;
        record.Event.KeyEvent.wRepeatCount = 1;
        record.Event.KeyEvent.wVirtualKeyCode = virtualKey;
        record.Event.KeyEvent.wVirtualScanCode =
            static_cast<WORD>(MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC));
        record.Event.KeyEvent.uChar.UnicodeChar = character;
        records.push_back(record);

        record.Event.KeyEvent.bKeyDown = FALSE;
        records.push_back(record);
    }

    bool QueueAffirmativeLines(HANDLE input, bool targetedFixture, bool deny=false, int count=0)
    {
        std::vector<INPUT_RECORD> records;
        records.reserve(32);
        for (int line = 0; line < (count?count:(targetedFixture ? 3 : 4)); ++line)
        {
            AddKeyEvent(records, deny?L'n':L'y', static_cast<WORD>(deny?'N':'Y'));
            if (!targetedFixture)
            {
                AddKeyEvent(records, L'e', static_cast<WORD>('E'));
                AddKeyEvent(records, L's', static_cast<WORD>('S'));
            }
            AddKeyEvent(records, L'\r', VK_RETURN);
        }

        DWORD written = 0;
        const DWORD requested = static_cast<DWORD>(records.size());
        return WriteConsoleInputW(input, records.data(), requested, &written) != FALSE &&
            written == requested;
    }

    std::string ReadConsoleScreen(HANDLE output)
    {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(output, &info) == FALSE)
        {
            return "[unable to read console buffer]\n";
        }

        const SHORT lastRow = info.dwCursorPosition.Y;
        const SHORT firstRow = lastRow < 29 ? 0 : static_cast<SHORT>(lastRow - 29);
        std::string result = "cursor=(" +
            std::to_string(info.dwCursorPosition.X) + "," +
            std::to_string(info.dwCursorPosition.Y) + ") buffer=(" +
            std::to_string(info.dwSize.X) + "," +
            std::to_string(info.dwSize.Y) + ")\n";
        std::vector<wchar_t> line(static_cast<std::size_t>(info.dwSize.X));
        for (SHORT row = firstRow; row <= lastRow; ++row)
        {
            COORD origin{0, row};
            DWORD read = 0;
            if (ReadConsoleOutputCharacterW(
                    output, line.data(), static_cast<DWORD>(line.size()),
                    origin, &read) == FALSE)
            {
                continue;
            }

            while (read > 0 && (line[read - 1] == L' ' || line[read - 1] == L'\0'))
            {
                --read;
            }
            for (DWORD index = 0; index < read; ++index)
            {
                const wchar_t character = line[index];
                result.push_back(character >= 0x20 && character <= 0x7e
                    ? static_cast<char>(character) : '?');
            }
            if (read > 0)
            {
                result.push_back('\n');
            }
        }
        return result;
    }

    std::wstring BuildCommand(
        const std::wstring& mode,
        const std::wstring& executable,
        const std::wstring& workspace,
        const std::wstring& manifest,
        const std::wstring& journalFile,
        const std::wstring& rawHash,
        const std::wstring& c2Hash,
        const std::wstring& d1Hash)
    {
        std::wstring command;
        AppendArgument(command, executable);
        if (mode == L"task-apply-fixture" || mode == L"task-deny-fixture" || mode == L"task-drift-fixture" || mode == L"task-multi-fixture")
        {
            AppendArgument(command, L"--run-agent-task");
            AppendArgument(command, L"--workspace");
            AppendArgument(command, workspace);
            AppendArgument(command, L"--manifest");
            AppendArgument(command, manifest);
            AppendArgument(command, L"--expect-manifest");
            AppendArgument(command, rawHash);
            AppendArgument(command, L"--authorize-task");
            AppendArgument(command, rawHash);
            return command;
        }
        if(mode==L"task-multi-rollback-fixture")
        {
            AppendArgument(command,L"journal-rollback");
            AppendArgument(command,L"--workspace");AppendArgument(command,workspace);
            AppendArgument(command,L"--journal-dir");AppendArgument(command,workspace+L"\\.bootstrapforge\\journals");
            AppendArgument(command,L"--journal-file");AppendArgument(command,journalFile);
            AppendArgument(command,L"--expect-journal-blake3");AppendArgument(command,rawHash);
            AppendArgument(command,L"--json");return command;
        }
        if (mode == L"targeted-fixture")
        {
            AppendArgument(command, L"apply");
            AppendArgument(command, L"--workspace");
            AppendArgument(command, workspace);
            AppendArgument(command, L"--command-file");
            AppendArgument(command, manifest);
            AppendArgument(command, L"--expect-plan-blake3");
            AppendArgument(command, rawHash);
            AppendArgument(command, L"--journal-dir");
            AppendArgument(command, workspace + L"\\.bootstrapforge\\journals");
            AppendArgument(command, L"--journal-file");
            AppendArgument(command, journalFile);
            AppendArgument(command, L"--json");
            return command;
        }
        AppendArgument(command, L"reconcile-update");
        AppendArgument(command, L"--workspace");
        AppendArgument(command, workspace);
        AppendArgument(command, L"--manifest-file");
        AppendArgument(command, manifest);
        AppendArgument(command, L"--journal-file");
        AppendArgument(command, journalFile);
        AppendArgument(command, L"--expect-manifest-blake3");
        AppendArgument(command, rawHash);
        AppendArgument(command, L"--expect-reconciliation-blake3");
        AppendArgument(command, c2Hash);
        AppendArgument(command, L"--expect-update-batch-blake3");
        AppendArgument(command, d1Hash);
        AppendArgument(command, L"--json");
        return command;
    }

    int RunProcess(
        const std::wstring& mode,
        const std::wstring& executable,
        const std::wstring& workspace,
        const std::wstring& manifest,
        const std::wstring& journalFile,
        const std::wstring& rawHash,
        const std::wstring& c2Hash,
        const std::wstring& d1Hash,
        const std::wstring& stdoutPath,
        const std::wstring& stderrPath)
    {
        HANDLE diagnosticOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        FreeConsole();
        if (AllocConsole() == FALSE)
        {
            Report(diagnosticOutput, "AllocConsole failed.\n");
            return 1;
        }

        const HWND consoleWindow = GetConsoleWindow();
        if (consoleWindow != nullptr)
        {
            ShowWindow(consoleWindow, SW_HIDE);
        }

        SECURITY_ATTRIBUTES inheritable{};
        inheritable.nLength = sizeof(inheritable);
        inheritable.bInheritHandle = TRUE;

        UniqueHandle consoleInput(CreateFileW(
            L"CONIN$", GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
            OPEN_EXISTING, 0, nullptr));
        UniqueHandle consoleOutput(CreateFileW(
            L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
            OPEN_EXISTING, 0, nullptr));
        UniqueHandle stdoutFile(CreateFileW(
            stdoutPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            &inheritable, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));

        if (consoleInput.Get() == INVALID_HANDLE_VALUE ||
            consoleOutput.Get() == INVALID_HANDLE_VALUE ||
            stdoutFile.Get() == INVALID_HANDLE_VALUE)
        {
            Report(diagnosticOutput, "Opening inherited console or stdout handles failed.\n");
            FreeConsole();
            return 1;
        }

        DWORD inputMode = 0;
        DWORD outputMode = 0;
        if (GetConsoleMode(consoleInput.Get(), &inputMode) == FALSE ||
            GetConsoleMode(consoleOutput.Get(), &outputMode) == FALSE ||
            SetConsoleMode(consoleInput.Get(), inputMode |
                ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT) == FALSE)
        {
            Report(diagnosticOutput, "The test input/output handles are not console handles.\n");
            FreeConsole();
            return 1;
        }

        const bool redirectedStderr = mode == L"redirected-stderr";
        UniqueHandle stderrFile;
        HANDLE childStderr = consoleOutput.Get();
        if (redirectedStderr)
        {
            stderrFile = UniqueHandle(CreateFileW(
                stderrPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                &inheritable, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (stderrFile.Get() == INVALID_HANDLE_VALUE)
            {
                Report(diagnosticOutput, "Opening redirected stderr failed.\n");
                FreeConsole();
                return 1;
            }
            DWORD redirectedMode = 0;
            if (GetConsoleMode(stderrFile.Get(), &redirectedMode) != FALSE)
            {
                Report(diagnosticOutput, "The redirected stderr handle unexpectedly reports console mode.\n");
                FreeConsole();
                return 1;
            }
            childStderr = stderrFile.Get();
        }

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = consoleInput.Get();
        startup.hStdOutput = stdoutFile.Get();
        startup.hStdError = childStderr;

        PROCESS_INFORMATION process{};
        std::wstring command = BuildCommand(mode, executable, workspace, manifest,
            journalFile, rawHash, c2Hash, d1Hash);
        if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                0, nullptr, nullptr, &startup, &process) == FALSE)
        {
            Report(diagnosticOutput, "CreateProcessW failed.\n");
            FreeConsole();
            return 1;
        }
        CloseHandle(process.hThread);

        bool queued=true;
        if(mode == L"task-drift-fixture")
        {
            // Test-only: the disposable TEMP task is changed while its actual
            // native publication prompt is visible, before the last approval.
            const auto path=std::filesystem::path(workspace)/manifest;
            queued=std::filesystem::path(workspace).filename().wstring().starts_with(L"bf-task-evidence-")&&
                manifest==L"state/task-interactive-drift.json"&&
                QueueAffirmativeLines(consoleInput.Get(),true,false,2);
            if(queued)
            {
                bool seen=false;
                for(int i=0;i<200&&!seen;++i)
                {
                    seen=ReadConsoleScreen(consoleOutput.Get()).find("Publish this recovery journal")!=std::string::npos;
                    if(!seen)Sleep(20);
                }
                if(seen)
                {
                    std::ofstream changed(path,std::ios::binary|std::ios::app);
                    changed.put(' ');changed.close();
                    queued=static_cast<bool>(changed)&&QueueAffirmativeLines(consoleInput.Get(),true,false,1);
                }
                else queued=false;
            }
        }
        else if(mode==L"task-multi-rollback-fixture")
            queued=std::filesystem::path(workspace).filename().wstring().starts_with(L"bf-task-evidence-wa12-")&&journalFile==L"multi.bfjournal"&&QueueAffirmativeLines(consoleInput.Get(),true,false,3);
        else if(mode==L"task-multi-fixture")
            queued=std::filesystem::path(workspace).filename().wstring().starts_with(L"bf-task-evidence-wa12-")&&manifest==L"state/task-multi.json"&&QueueAffirmativeLines(consoleInput.Get(),true,false,4);
        else if(!redirectedStderr)
            queued=QueueAffirmativeLines(consoleInput.Get(),mode==L"targeted-fixture"||mode==L"task-apply-fixture"||mode==L"task-deny-fixture",mode==L"task-deny-fixture");
        if (!queued)
        {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            CloseHandle(process.hProcess);
            Report(diagnosticOutput, "Writing console approval lines failed.\n");
            FreeConsole();
            return 1;
        }

        const DWORD wait = WaitForSingleObject(process.hProcess, 10000);
        if (wait != WAIT_OBJECT_0)
        {
            DWORD pendingInputEvents = 0;
            GetNumberOfConsoleInputEvents(consoleInput.Get(), &pendingInputEvents);
            const std::string screen = ReadConsoleScreen(consoleOutput.Get());
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            CloseHandle(process.hProcess);
            Report(diagnosticOutput,
                "The CLI process did not finish within 10 seconds; pending input events=" +
                std::to_string(pendingInputEvents) + ". Console screen follows:\n" +
                screen);
            FreeConsole();
            return 1;
        }

        DWORD exitCode = 0;
        const bool gotExitCode = GetExitCodeProcess(process.hProcess, &exitCode) != FALSE;
        CloseHandle(process.hProcess);
        if (!gotExitCode)
        {
            Report(diagnosticOutput, "Reading the CLI process exit code failed.\n");
            FreeConsole();
            return 1;
        }

        const DWORD expectedExit = redirectedStderr ? 5u : (mode == L"task-deny-fixture" || mode == L"task-drift-fixture") ? 8u : 0u;
        if (exitCode != expectedExit)
        {
            Report(diagnosticOutput, "Unexpected CLI exit code: " +
                std::to_string(exitCode) + "\n");
            FreeConsole();
            return 1;
        }

        FreeConsole();
        return 0;
    }
}

int wmain(int argc, wchar_t* argv[])
{
    if (argc != 11)
    {
        return 2;
    }

    const std::wstring mode = argv[1];
    if (mode != L"success" && mode != L"redirected-stderr" &&
        mode != L"targeted-fixture" && mode != L"task-apply-fixture" && mode != L"task-deny-fixture" && mode != L"task-drift-fixture" && mode != L"task-multi-fixture" && mode != L"task-multi-rollback-fixture")
    {
        return 2;
    }

    return RunProcess(mode, argv[2], argv[3], argv[4], argv[5],
        argv[6], argv[7], argv[8], argv[9], argv[10]);
}
