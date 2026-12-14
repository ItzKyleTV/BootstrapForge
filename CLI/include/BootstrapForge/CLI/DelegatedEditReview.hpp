#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::CLI
{
    // Evidence only. A match is not authentication or permission to execute.
    struct DelegatedEditTarget final
    {
        std::string Path;
        std::string OriginalBlake3;
        std::string ProposedBlake3;

        bool operator==(const DelegatedEditTarget&) const = default;
    };

    struct DelegatedEditReview final
    {
        std::string PlanBlake3;
        std::vector<DelegatedEditTarget> OrderedTargets;

        bool operator==(const DelegatedEditReview&) const = default;
    };

    enum class DelegatedEditReviewStatus
    {
        Ready,
        InvalidReport,
        UnsupportedOperation,
        InvalidIdentity,
        LimitExceeded,
        Mismatch
    };

    struct DelegatedEditReviewResult final
    {
        DelegatedEditReviewStatus Status = DelegatedEditReviewStatus::InvalidReport;
        DelegatedEditReview Review;
    };

    inline constexpr std::size_t MaximumDelegatedReviewBytes = 1024u * 1024u;
    inline constexpr std::size_t MaximumDelegatedReviewTargets = 32;

    // Accepts a successful, complete compact schema-1 dry-run of changed,
    // existing targeted edits only. Does not read files or call an executor.
    [[nodiscard]] DelegatedEditReviewResult ParseDelegatedEditReview(
        std::string_view report);

    // Requires exact ordered plan and target identities. Does not authorize.
    [[nodiscard]] DelegatedEditReviewStatus CompareDelegatedEditReviews(
        const DelegatedEditReview& expected, const DelegatedEditReview& observed);
}
