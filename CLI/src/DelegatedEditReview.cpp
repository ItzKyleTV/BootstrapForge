#include <BootstrapForge/CLI/DelegatedEditReview.hpp>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <set>

namespace BootstrapForge::CLI
{
    namespace
    {
        using Json = nlohmann::json;
        using Status = DelegatedEditReviewStatus;

        bool IsHash(std::string_view value)
        {
            return value.size() == 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                }) && value.find_first_not_of('0') != std::string_view::npos;
        }

        // Intentionally narrower than ordinary workspace path syntax.
        bool IsReviewPath(std::string_view path)
        {
            if (path.empty() || path.size() > 1024)
                return false;
            while (!path.empty())
            {
                const auto slash = path.find('/');
                const auto segment = path.substr(0, slash);
                if (segment.empty() || segment == "." || segment == ".." ||
                    segment.back() == '.' || segment.back() == ' ' ||
                    segment.front() == ' ')
                    return false;
                for (const unsigned char c : segment)
                    if (c < 0x20 || c > 0x7e || c == '\\' || c == ':' ||
                        c == '*' || c == '?' || c == '"' || c == '<' ||
                        c == '>' || c == '|')
                        return false;
                if (slash == std::string_view::npos)
                    return true;
                path.remove_prefix(slash + 1);
            }
            return false;
        }

        std::string FoldPath(std::string path)
        {
            for (char& c : path)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            return path;
        }

        bool IsCount(const Json& value, std::size_t expected)
        {
            return value.is_number_integer() && value == expected;
        }

        bool IsFlag(const Json& value, bool expected)
        {
            return value.is_boolean() && value == expected;
        }

        Status Validate(const DelegatedEditReview& review)
        {
            if (!IsHash(review.PlanBlake3))
                return Status::InvalidIdentity;
            if (review.OrderedTargets.empty())
                return Status::UnsupportedOperation;
            if (review.OrderedTargets.size() > MaximumDelegatedReviewTargets)
                return Status::LimitExceeded;
            std::set<std::string> paths;
            for (const auto& target : review.OrderedTargets)
            {
                if (!IsReviewPath(target.Path) ||
                    !paths.insert(FoldPath(target.Path)).second ||
                    !IsHash(target.OriginalBlake3) || !IsHash(target.ProposedBlake3))
                    return Status::InvalidIdentity;
                if (target.OriginalBlake3 == target.ProposedBlake3)
                    return Status::UnsupportedOperation;
            }
            return Status::Ready;
        }
    }

    DelegatedEditReviewResult ParseDelegatedEditReview(std::string_view report)
    {
        if (report.size() > MaximumDelegatedReviewBytes)
            return {Status::LimitExceeded, {}};
        // Reject duplicate keys and excessive nesting before trusting a projection.
        struct InvalidInput {};
        std::vector<std::set<std::string>> keys;
        try
        {
            const auto root = Json::parse(report.begin(), report.end(),
                [&](int depth, Json::parse_event_t event, Json& value) {
                    if (depth > 32)
                        throw InvalidInput{};
                    if (event == Json::parse_event_t::object_start)
                        keys.emplace_back();
                    else if (event == Json::parse_event_t::object_end)
                        keys.pop_back();
                    else if (event == Json::parse_event_t::key &&
                        !keys.back().insert(value.get<std::string>()).second)
                        throw InvalidInput{};
                    return true;
                });
            if (!IsCount(root.at("schemaVersion"), 1) ||
                root.at("application") != "BootstrapForge" ||
                root.at("operation") != "dry-run" || root.at("status") != "success" ||
                !IsCount(root.at("exitCode"), 0) ||
                !IsFlag(root.at("workspaceChanged"), false) ||
                !IsFlag(root.at("approvalRequired"), true) ||
                !root.at("diagnostics").is_array() || !root.at("diagnostics").empty())
                return {Status::InvalidReport, {}};
            const auto& plan = root.at("plan");
            if (!IsCount(plan.at("formatVersion"), 3) ||
                plan.at("fingerprintAlgorithm") != "blake3" ||
                !IsFlag(plan.at("valid"), true) ||
                !IsFlag(plan.at("readyForApproval"), true) ||
                !IsFlag(plan.at("summaryOnly"), true) ||
                !IsFlag(plan.at("overallApprovalRequired"), true) ||
                !IsFlag(plan.at("operationApprovalRequired"), true) ||
                !IsCount(plan.at("blockingConflicts"), 0))
                return {Status::InvalidReport, {}};
            const auto& operations = root.at("operations");
            if (!operations.is_array())
                return {Status::InvalidReport, {}};
            if (operations.size() > MaximumDelegatedReviewTargets)
                return {Status::LimitExceeded, {}};
            const auto& summary = root.at("summary");
            if (!IsCount(summary.at("planned"), operations.size()) ||
                !IsCount(summary.at("notExecuted"), operations.size()) ||
                !IsCount(summary.at("completed"), 0) ||
                !IsCount(summary.at("skipped"), 0) ||
                !IsCount(summary.at("failed"), 0))
                return {Status::InvalidReport, {}};
            DelegatedEditReview review{plan.at("fingerprint").get<std::string>(), {}};
            for (const auto& operation : operations)
            {
                if (operation.at("type") != "edit_file")
                    return {Status::UnsupportedOperation, {}};
                if (!IsCount(operation.at("id"), review.OrderedTargets.size() + 1) ||
                    operation.at("status") != "planned" ||
                    operation.at("approvalDecision") != "not_requested" ||
                    !IsFlag(operation.at("approvalRequired"), true))
                    return {Status::InvalidReport, {}};
                const auto& edit = operation.at("edit");
                const auto& before = operation.at("existingContent");
                const auto& after = operation.at("proposedContent");
                if (edit.at("validationStatus") != "valid" ||
                    before.at("availability") != "available" ||
                    after.at("availability") != "available" ||
                    !IsFlag(before.at("payloadOmitted"), true) ||
                    !IsFlag(after.at("payloadOmitted"), true) ||
                    before.at("blake3") != edit.at("originalBlake3") ||
                    after.at("blake3") != edit.at("proposedBlake3"))
                    return {Status::InvalidReport, {}};
                review.OrderedTargets.push_back({
                    operation.at("path").get<std::string>(),
                    edit.at("originalBlake3").get<std::string>(),
                    edit.at("proposedBlake3").get<std::string>()});
            }
            const auto status = Validate(review);
            if (status != Status::Ready)
                return {status, {}};
            return {status, std::move(review)};
        }
        catch (const Json::exception&)
        {
            return {Status::InvalidReport, {}};
        }
        catch (const InvalidInput&)
        {
            return {Status::InvalidReport, {}};
        }
    }

    DelegatedEditReviewStatus CompareDelegatedEditReviews(
        const DelegatedEditReview& expected, const DelegatedEditReview& observed)
    {
        if (const auto status = Validate(expected); status != Status::Ready)
            return status;
        if (const auto status = Validate(observed); status != Status::Ready)
            return status;
        return expected == observed ? Status::Ready : Status::Mismatch;
    }
}
