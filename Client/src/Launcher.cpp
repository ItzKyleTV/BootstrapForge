#include <Windows.h>
#include <shellapi.h>

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#ifndef BOOTSTRAPFORGE_CONFIGURATION
#define BOOTSTRAPFORGE_CONFIGURATION L"Release"
#endif

namespace
{
    bool HasMicrosoftRuntime()
    {
        const HMODULE runtime = LoadLibraryW(L"VCRUNTIME140_1.dll");
        if (runtime == nullptr)
        {
            return false;
        }
        FreeLibrary(runtime);

        const HMODULE standardLibrary = LoadLibraryW(L"MSVCP140.dll");
        if (standardLibrary == nullptr)
        {
            return false;
        }
        FreeLibrary(standardLibrary);
        return true;
    }

    // Diagnostic-only child: fixed argument, explicit application path,
    // bounded wait, no installer, no shell dispatch, no inherited handles.
    int RunStartupSmoke(const std::filesystem::path& applicationPath,
        const std::filesystem::path& applicationDirectory)
    {
        std::error_code error;
        if (!std::filesystem::is_regular_file(applicationPath, error) || error)
            return 2;
        if (!HasMicrosoftRuntime())
            return 3;

        std::wstring command = L"\"" + applicationPath.wstring() + L"\" --startup-smoke";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(applicationPath.c_str(), command.data(), nullptr, nullptr,
            FALSE, 0, nullptr, applicationDirectory.c_str(), &startup, &process))
            return 4;
        CloseHandle(process.hThread);
        const DWORD wait = WaitForSingleObject(process.hProcess, 20000);
        DWORD exitCode = 0;
        int result = 0;
        if (wait != WAIT_OBJECT_0)
        {
            // Only this launcher-owned smoke child, never an existing GUI.
            TerminateProcess(process.hProcess, 7);
            WaitForSingleObject(process.hProcess, 2000);
            result = 5;
        }
        else if (!GetExitCodeProcess(process.hProcess, &exitCode) || exitCode != 0)
            result = 6;
        CloseHandle(process.hProcess);
        return result;
    }

    int ShowLaunchError(const std::wstring& message)
    {
        MessageBoxW(
            nullptr,
            message.c_str(),
            L"BootstrapForge",
            MB_OK | MB_ICONERROR);
        return 1;
    }
}

int WINAPI wWinMain(
    HINSTANCE,
    HINSTANCE,
    PWSTR arguments,
    int)
{
    const bool smoke = arguments && std::wstring_view(arguments) == L"--startup-smoke";
    std::array<wchar_t, 32768> modulePathBuffer{};
    const DWORD modulePathLength = GetModuleFileNameW(
        nullptr,
        modulePathBuffer.data(),
        static_cast<DWORD>(modulePathBuffer.size()));

    if (modulePathLength == 0 || modulePathLength >= modulePathBuffer.size())
    {
        return smoke ? 2 : ShowLaunchError(
            L"BootstrapForge could not determine its installation folder.");
    }

    const std::filesystem::path launcherPath(
        std::wstring(modulePathBuffer.data(), modulePathLength));
    const std::filesystem::path applicationDirectory =
        launcherPath.parent_path() /
        L"client-package" /
        BOOTSTRAPFORGE_CONFIGURATION;
    const std::filesystem::path applicationPath =
        applicationDirectory / L"BootstrapForge.Client.exe";

    if (smoke)
        return RunStartupSmoke(applicationPath, applicationDirectory);

    if (!HasMicrosoftRuntime())
    {
        const std::filesystem::path redistributablePath =
            applicationDirectory / L"vc_redist.x64.exe";
        if (!std::filesystem::is_regular_file(redistributablePath))
        {
            return ShowLaunchError(
                L"BootstrapForge requires the Microsoft Visual C++ 2015-2022 "
                L"x64 Redistributable. Install it, then launch BootstrapForge again.");
        }

        const int answer = MessageBoxW(
            nullptr,
            L"BootstrapForge needs the Microsoft Visual C++ 2015-2022 "
            L"x64 Redistributable. Install it now?",
            L"BootstrapForge Runtime Setup",
            MB_YESNO | MB_ICONINFORMATION | MB_DEFBUTTON1);
        if (answer == IDYES)
        {
            const auto setupResult = ShellExecuteW(
                nullptr,
                L"open",
                redistributablePath.c_str(),
                nullptr,
                applicationDirectory.c_str(),
                SW_SHOWNORMAL);
            if (reinterpret_cast<INT_PTR>(setupResult) <= 32)
            {
                return ShowLaunchError(
                    L"Windows could not start the Visual C++ Redistributable installer.");
            }
        }
        return 0;
    }

    if (!std::filesystem::is_regular_file(applicationPath))
    {
        return ShowLaunchError(
            L"The BootstrapForge application package is missing.\n\n"
            L"Expected to find:\n" + applicationPath.wstring() +
            L"\n\nBuild the BootstrapForge.Client and BootstrapForge.Launcher targets "
            L"or restore the complete client-package\\Release folder.");
    }

    const auto result = ShellExecuteW(
        nullptr,
        L"open",
        applicationPath.c_str(),
        nullptr,
        applicationDirectory.c_str(),
        SW_SHOWNORMAL);

    if (reinterpret_cast<INT_PTR>(result) <= 32)
    {
        return ShowLaunchError(
            L"Windows could not start BootstrapForge.Client.exe.\n\n" +
            applicationPath.wstring());
    }

    return 0;
}
