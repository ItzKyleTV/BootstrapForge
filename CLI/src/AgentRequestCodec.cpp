#include <BootstrapForge/CLI/AgentRequestCodec.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <initializer_list>
#include <set>
#include <string_view>

namespace BootstrapForge::CLI
{
    namespace
    {
        using Json = nlohmann::json;
        using Status = AgentRequestDecodeStatus;
        struct InvalidInput {};
        struct ExcessiveInput {};

        bool ExactKeys(const Json& object, std::initializer_list<std::string_view> keys)
        {
            if (!object.is_object() || object.size() != keys.size()) return false;
            for (const auto key : keys)
                if (!object.contains(std::string(key))) return false;
            return true;
        }
        bool Hex(std::string_view value, std::size_t length)
        {
            return value.size() == length &&
                value.find_first_not_of('0') != std::string_view::npos &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
                });
        }
        bool Alias(std::string_view value)
        {
            return !value.empty() && value.size() <= 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
                });
        }
        std::string Digest(std::string_view bytes)
        {
            return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
        }
    }

    AgentRequestDecodeResult DecodeAgentEditRequest(std::string_view bytes)
    {
        if (bytes.size() > MaximumAgentRequestBytes) return {Status::LimitExceeded, {}};
        // nlohmann accepts a BOM; this wire protocol does not. Embedded raw
        // NUL is forbidden before parse to avoid parser end-of-input ambiguity.
        if (bytes.empty() || bytes.starts_with("\xef\xbb\xbf") ||
            bytes.find('\0') != std::string_view::npos)
            return {Status::InvalidMessage, {}};
        try
        {
            std::vector<std::set<std::string>> objects;
            std::size_t events = 0;
            const auto root = Json::parse(bytes.begin(), bytes.end(),
                [&](int depth, Json::parse_event_t event, Json& value) {
                    if (depth > 12 || ++events > 2048) throw ExcessiveInput{};
                    if (event == Json::parse_event_t::object_start)
                        objects.emplace_back();
                    else if (event == Json::parse_event_t::object_end)
                        objects.pop_back();
                    else if (event == Json::parse_event_t::key &&
                        !objects.back().insert(value.get<std::string>()).second)
                        throw InvalidInput{};
                    return true;
                });
            if (!ExactKeys(root, {"schemaVersion", "operation", "requestId", "workspaceAlias",
                "proposal", "proposalBlake3", "review"}))
                return {Status::InvalidMessage, {}};
            if (!root.at("schemaVersion").is_number_integer() ||
                root.at("schemaVersion") != 1 || root.at("operation") != "edit")
                return {Status::UnsupportedSchema, {}};
            AgentHostRequest request;
            request.RequestId = root.at("requestId").get<std::string>();
            request.WorkspaceAlias = root.at("workspaceAlias").get<std::string>();
            request.ProposalBytes = root.at("proposal").get<std::string>();
            request.ExpectedProposalBlake3 = root.at("proposalBlake3").get<std::string>();
            if (request.ProposalBytes.size() > MaximumDelegatedProposalBytes)
                return {Status::LimitExceeded, {}};
            if (!Hex(request.RequestId, 32) || !Alias(request.WorkspaceAlias) ||
                request.ProposalBytes.empty() || request.ProposalBytes.find('\0') != std::string::npos ||
                !Hex(request.ExpectedProposalBlake3, 64) ||
                Digest(request.ProposalBytes) != request.ExpectedProposalBlake3)
                return {Status::InvalidEvidence, {}};
            const auto& review = root.at("review");
            if (!ExactKeys(review, {"planBlake3", "targets"}) ||
                !review.at("targets").is_array())
                return {Status::InvalidMessage, {}};
            request.ExpectedReview.PlanBlake3 = review.at("planBlake3").get<std::string>();
            const auto& targets = review.at("targets");
            if (targets.size() > MaximumDelegatedReviewTargets)
                return {Status::LimitExceeded, {}};
            for (const auto& target : targets)
            {
                if (!ExactKeys(target, {"path", "originalBlake3", "proposedBlake3"}))
                    return {Status::InvalidMessage, {}};
                request.ExpectedReview.OrderedTargets.push_back({
                    target.at("path").get<std::string>(),
                    target.at("originalBlake3").get<std::string>(),
                    target.at("proposedBlake3").get<std::string>()});
            }
            if (CompareDelegatedEditReviews(request.ExpectedReview, request.ExpectedReview) !=
                DelegatedEditReviewStatus::Ready)
                return {Status::InvalidEvidence, {}};
            return {Status::Ready, std::move(request)};
        }
        catch (const ExcessiveInput&) { return {Status::LimitExceeded, {}}; }
        catch (...) { return {Status::InvalidMessage, {}}; }
    }

    std::string EncodeAgentEditResponse(const AgentHostReport& report)
    {
        // Fixed vocabulary, not caller-controlled diagnostic text.
        const auto& result = report.Execution;
        const bool completed = result && result->Native && result->Native->Completed &&
            result->Native->JournalVerified && Hex(result->Native->JournalFingerprint, 64) && !result->OutcomeUncertain &&
            report.OutcomeRecorded && !report.NeedsInspection;
        const bool inspection = report.NeedsInspection ||
            (result && (result->OutcomeUncertain ||
                (result->Native && (result->Native->Completed || result->Native->Partial ||
                    result->Native->WorkspaceChanged || result->Native->JournalPublished ||
                    result->Native->JournalResidualArtifactPossible ||
                    result->Native->TargetResidualArtifactPossible) && !completed)));
        const char* status = inspection ? "needs_inspection" : completed ? "completed" :
            report.DiagnosticCode == "HOST_REQUEST_REPLAY" ? "replay_rejected" :
            !report.Admitted ? "admission_denied" : "rejected";
        std::string journal;
        if (completed && Hex(result->Native->JournalFingerprint, 64))
            journal = result->Native->JournalFingerprint;
        return Json{{"schemaVersion", 1}, {"status", status},
            {"admitted", report.Admitted}, {"claimed", report.Claimed},
            {"outcomeRecorded", report.OutcomeRecorded},
            {"needsInspection", inspection},
            {"journalBlake3", journal.empty() ? Json(nullptr) : Json(journal)}}.dump();
    }
}
