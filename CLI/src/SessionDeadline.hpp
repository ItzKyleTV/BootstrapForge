#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace BootstrapForge::CLI::Details
{
    // Only the dedicated CLI child installs this pointer. Embedded callers
    // retain responsibility for their own I/O deadlines and cancellation.
    struct SessionDeadline
    {
        using Clock = std::chrono::steady_clock;
        static constexpr auto Idle = std::chrono::seconds(5);
        static constexpr auto Request = std::chrono::seconds(30);
        static constexpr auto Lifetime = std::chrono::seconds(120);
        static std::int64_t Tick() noexcept
        {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now().time_since_epoch()).count();
        }
        std::atomic<std::int64_t> Deadline{Tick() + 30000};
        const std::int64_t Absolute = Tick() + 120000;
        void Arm(std::chrono::milliseconds duration) noexcept
        {
            Deadline.store(Tick() + duration.count(), std::memory_order_relaxed);
        }
    };
    inline thread_local SessionDeadline* ActiveSessionDeadline = nullptr;
    inline void ArmSessionDeadline(std::chrono::milliseconds duration) noexcept
    {
        if (ActiveSessionDeadline) ActiveSessionDeadline->Arm(duration);
    }
}
