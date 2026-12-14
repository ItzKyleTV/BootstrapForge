#pragma once

#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace BootstrapForge::CLI::Details
{
    enum class ProfileStage : std::size_t
    {
        ArgumentSetup, WorkspaceResolution, PathResolution, Traversal,
        BoundedRead, RangePipeline, StatPipeline, SourcePipeline, Hashing, Lexical, BaselineLoad,
        CacheValidation, Assembly, BuildPlanning, BatchCoordination,
        Output, Count
    };
    using ProfileClock = std::chrono::steady_clock;
    struct InspectionProfile final
    {
        struct Counter
        {
            std::atomic<std::uint64_t> Nanoseconds{0}, Calls{0}, InputBytes{0};
        };
        std::array<Counter, static_cast<std::size_t>(ProfileStage::Count)> Counters{};
        void Add(ProfileStage stage, std::uint64_t ns, std::uint64_t bytes = 0) noexcept
        {
            auto& c = Counters[static_cast<std::size_t>(stage)];
            c.Nanoseconds.fetch_add(ns, std::memory_order_relaxed);
            c.Calls.fetch_add(1, std::memory_order_relaxed);
            c.InputBytes.fetch_add(bytes, std::memory_order_relaxed);
        }
        nlohmann::ordered_json Report(std::uint64_t wallNs, std::size_t readBytes) const
        {
            static constexpr std::array names{
                "argument_setup", "workspace_resolution", "path_resolution", "traversal",
                "bounded_read", "range_read_pipeline", "stat_pipeline", "source_pipeline", "blake3", "lexical_analysis",
                "baseline_load", "cached_candidate_validation", "result_assembly",
                "build_planning", "batch_coordination", "output_serialization_and_write"};
            static_assert(names.size() == static_cast<std::size_t>(ProfileStage::Count));
            auto stages = nlohmann::ordered_json::object();
            for (std::size_t i = 0; i < names.size(); ++i)
            {
                const auto& c = Counters[i];
                stages[names[i]] = {{"exclusiveNanoseconds", c.Nanoseconds.load()},
                    {"calls", c.Calls.load()}, {"inputBytes", c.InputBytes.load()}};
            }
            return {{"profileFormat", "inspection-profile-v1"}, {"wallNanoseconds", wallNs},
                {"inspectionReadBytesCharged", readBytes}, {"parallelStageTimesMayOverlap", true},
                {"stages", std::move(stages)}};
        }
    };
    class ProfileScope;
    inline thread_local InspectionProfile* ActiveInspectionProfile = nullptr;
    inline thread_local ProfileScope* ActiveProfileScope = nullptr;

    // Each worker explicitly binds the request-owned accumulator. Inline
    // fallback preserves the existing nesting rather than resetting it.
    class ProfileBinding final
    {
        InspectionProfile* previous_ = ActiveInspectionProfile;
        ProfileScope* previousScope_ = ActiveProfileScope;
    public:
        explicit ProfileBinding(InspectionProfile* profile) noexcept
        {
            if (profile != previous_) ActiveProfileScope = nullptr;
            ActiveInspectionProfile = profile;
        }
        ~ProfileBinding()
        {
            ActiveInspectionProfile = previous_;
            ActiveProfileScope = previousScope_;
        }
        ProfileBinding(const ProfileBinding&) = delete;
        ProfileBinding& operator=(const ProfileBinding&) = delete;
    };

    class ProfileScope final
    {
        InspectionProfile* profile_ = ActiveInspectionProfile;
        ProfileScope* parent_ = nullptr;
        ProfileClock::time_point start_{};
        ProfileStage stage_;
        std::uint64_t nested_ = 0, bytes_;
        const std::size_t* byteCounter_ = nullptr;
        std::size_t initialBytes_ = 0;
    public:
        explicit ProfileScope(ProfileStage stage, std::uint64_t bytes = 0) noexcept
            : stage_(stage), bytes_(bytes)
        {
            if (!profile_) return;
            parent_ = ActiveProfileScope;
            ActiveProfileScope = this;
            start_ = ProfileClock::now();
        }
        ~ProfileScope()
        {
            if (!profile_) return;
            const auto elapsed = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    ProfileClock::now() - start_).count());
            if (byteCounter_) bytes_ = *byteCounter_ >= initialBytes_
                ? *byteCounter_ - initialBytes_ : 0;
            profile_->Add(stage_, elapsed >= nested_ ? elapsed - nested_ : 0, bytes_);
            if (parent_) parent_->nested_ += elapsed;
            ActiveProfileScope = parent_;
        }
        void SetInputBytes(std::uint64_t bytes) noexcept { if (profile_) bytes_ = bytes; }
        void TrackBytes(const std::size_t& counter) noexcept
        {
            if (profile_) { byteCounter_ = &counter; initialBytes_ = counter; }
        }
        ProfileScope(const ProfileScope&) = delete;
        ProfileScope& operator=(const ProfileScope&) = delete;
    };
}
