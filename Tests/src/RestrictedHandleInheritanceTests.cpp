#include <BootstrapForge/CLI/RetainedProcessObservation.hpp>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace BootstrapForge::CLI;
    struct Handle final
    {
        HANDLE Value = nullptr;
        explicit Handle(HANDLE value = nullptr) : Value(value) {}
        ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };
    void Require(bool ok, const char* reason)
    {
        if (!ok) throw std::runtime_error(reason);
    }
    struct Attributes final
    {
        std::vector<std::max_align_t> Buffer;
        LPPROC_THREAD_ATTRIBUTE_LIST Value = nullptr;
        Attributes()
        {
            SIZE_T bytes = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
            Require(bytes && bytes <= 65536, "attribute size");
            Buffer.resize((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
            auto ptr = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(Buffer.data());
            Require(InitializeProcThreadAttributeList(ptr, 1, 0, &bytes) != FALSE,
                "attribute initialization");
            Value = ptr;
        }
        ~Attributes() { if (Value) DeleteProcThreadAttributeList(Value); }
        Attributes(const Attributes&) = delete;
        Attributes& operator=(const Attributes&) = delete;
    };
    std::uint64_t Number(std::wstring_view text)
    {
        Require(!text.empty() && text.size() <= 20, "invalid fixture argument");
        std::uint64_t result = 0;
        for (const auto c : text)
        {
            Require(c >= L'0' && c <= L'9', "invalid fixture digit");
            const auto digit = static_cast<unsigned>(c - L'0');
            Require(result <= (std::numeric_limits<std::uint64_t>::max() - digit) / 10,
                "fixture argument overflow");
            result = result * 10 + digit;
        }
        return result;
    }

    // Test-only child. The numeric values are references to handles actually
    // inherited from this fixture's own parent, not an authentication protocol.
    // No external process lookup, credential, edit dispatch, or ACL changes.
    int Child(const wchar_t* const* args)
    {
        const auto raw = Number(args[0]);
        const auto pid = Number(args[1]);
        const auto ticks = Number(args[2]);
        Require(raw && raw <= std::numeric_limits<std::uintptr_t>::max() &&
            pid && pid <= std::numeric_limits<std::uint32_t>::max(), "fixture identity bounds");
        Handle inherited(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(raw)));
        const auto observed = ObserveRetainedServerProcess(inherited.Value);
        Require(observed && observed->ProcessId == pid && observed->CreationTicks == ticks &&
            observed->ProcessId != GetCurrentProcessId(), "inherited identity mismatch");
        DWORD flags = 0;
        Require(GetHandleInformation(inherited.Value, &flags) != FALSE, "inherited handle unavailable");
        Require(SetHandleInformation(inherited.Value, HANDLE_FLAG_INHERIT, 0) != FALSE,
            "cannot clear fixture inheritance");
        Require(GetHandleInformation(inherited.Value, &flags) && !(flags & HANDLE_FLAG_INHERIT),
            "fixture inheritance remained enabled");
        // Read-only rights are sufficient; attempts to duplicate the same
        // handle with process termination rights must not be relied on as
        // a proof of access masks. No destructive rights are requested here.
        return 0;
    }

    void Run()
    {
        HANDLE raw = nullptr;
        Require(DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(),
            &raw, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, TRUE, 0) != FALSE,
            "restricted fixture handle creation");
        Handle inherited(raw);
        const auto expected = ObserveRetainedServerProcess(inherited.Value);
        Require(expected.has_value(), "parent identity unavailable");
        DWORD flags = 0;
        Require(GetHandleInformation(inherited.Value, &flags) && (flags & HANDLE_FLAG_INHERIT),
            "fixture handle not inheritable");

        Attributes attributes;
        HANDLE allowlist[]{inherited.Value};
        Require(UpdateProcThreadAttribute(attributes.Value, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            allowlist, sizeof(allowlist), nullptr, nullptr) != FALSE, "explicit handle list");
        std::wstring image(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, image.data(), static_cast<DWORD>(image.size()));
        Require(length && length < image.size(), "fixture image path");
        image.resize(length);
        auto command = L"\"" + image + L"\" --fixture-inherit " +
            std::to_wstring(reinterpret_cast<std::uintptr_t>(inherited.Value)) + L" " +
            std::to_wstring(expected->ProcessId) + L" " + std::to_wstring(expected->CreationTicks);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attributes.Value;
        PROCESS_INFORMATION child{};
        Require(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &child) != FALSE,
            "explicit-list fixture launch");
        Handle process(child.hProcess), thread(child.hThread);
        Require(SetHandleInformation(inherited.Value, HANDLE_FLAG_INHERIT, 0) != FALSE,
            "parent inheritance cleanup");
        Require(WaitForSingleObject(process.Value, 5000) == WAIT_OBJECT_0, "child timeout");
        DWORD code = 1;
        Require(GetExitCodeProcess(process.Value, &code) && code == 0, "child refused inherited handle");
        Require(ObserveRetainedServerProcess(inherited.Value) == expected, "parent identity changed");
        std::cout << "PASS: explicit one-handle inheritance to same-account child, exact retained identity, "
            "inheritance cleared in both processes; no edit or service authority\n";
    }
}
int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc == 5 && std::wstring_view(argv[1]) == L"--fixture-inherit")
            return Child(argv + 2);
        if (argc != 1) return 2;
        Run();
        return 0;
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
