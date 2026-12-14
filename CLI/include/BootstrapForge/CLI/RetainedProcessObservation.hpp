#pragma once

#include <cstdint>
#include <optional>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace BootstrapForge::CLI
{
    // A live-process observation, not executable provenance or authorization.
    // The caller MUST obtain and retain the handle through a trusted owner
    // launch boundary, with query-limited and synchronize access. Never
    // substitute a requester-supplied PID, path, or numeric handle.
    struct RetainedProcessObservation final
    {
        std::uint32_t ProcessId = 0;
        std::uint64_t CreationTicks = 0;
        bool operator==(const RetainedProcessObservation&) const = default;
    };

    [[nodiscard]] inline std::optional<RetainedProcessObservation>
        ObserveRetainedServerProcess(void* process) noexcept
    {
#ifdef _WIN32
        if (!process || process == INVALID_HANDLE_VALUE ||
            WaitForSingleObject(process, 0) != WAIT_TIMEOUT)
            return {};
        const auto pid = GetProcessId(process);
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!pid || !GetProcessTimes(process, &created, &exited, &kernel, &user))
            return {};
        const auto ticks = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) |
            created.dwLowDateTime;
        if (!ticks || GetProcessId(process) != pid ||
            WaitForSingleObject(process, 0) != WAIT_TIMEOUT)
            return {};
        return RetainedProcessObservation{pid, ticks};
#else
        static_cast<void>(process);
        return {};
#endif
    }

    // Check the connected pipe itself against an earlier observation of the
    // same retained trusted process. Never opens a process by PID. No data
    // is read or written, no rights are granted and no process is launched.
    [[nodiscard]] inline bool MatchesRetainedPipeServer(
        void* pipe, void* process, const RetainedProcessObservation& expected) noexcept
    {
#ifdef _WIN32
        if (!pipe || pipe == INVALID_HANDLE_VALUE) return false;
        ULONG server = 0;
        if (!GetNamedPipeServerProcessId(pipe, &server) || !server ||
            server != expected.ProcessId)
            return false;
        const auto current = ObserveRetainedServerProcess(process);
        return current && *current == expected;
#else
        static_cast<void>(pipe);
        static_cast<void>(process);
        static_cast<void>(expected);
        return false;
#endif
    }
}
