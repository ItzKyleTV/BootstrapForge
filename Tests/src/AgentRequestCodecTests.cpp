#include <BootstrapForge/CLI/AgentRequestCodec.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>

using namespace BootstrapForge::CLI;
using Json = nlohmann::json;
using Status = AgentRequestDecodeStatus;

namespace
{
    void Require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }
    std::string Digest(std::string_view bytes)
    {
        return BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
    }
    Json Request()
    {
        const std::string proposal = std::string("\xef\xbb\xbf", 3) + "generate {\r\n}\r\n";
        return {{"schemaVersion", 1}, {"operation", "edit"},
            {"requestId", "1234567890abcdef1234567890abcdef"}, {"workspaceAlias", "forge"},
            {"proposal", proposal}, {"proposalBlake3", Digest(proposal)},
            {"review", {{"planBlake3", std::string(64, 'a')},
                {"targets", Json::array({{{"path", "src/A.cpp"},
                    {"originalBlake3", std::string(64, 'b')},
                    {"proposedBlake3", std::string(64, 'c')}}})}}}};
    }
    void Reject(std::string_view bytes, Status status)
    {
        const auto result = DecodeAgentEditRequest(bytes);
        Require(result.Status == status && !result.Request, "invalid message returned request or wrong status");
    }
}

int main()
{
    try
    {
        const auto base = Request();
        const auto bytes = base.dump();
        const auto good = DecodeAgentEditRequest(bytes);
        Require(good.Status == Status::Ready && good.Request &&
            good.Request->ProposalBytes == base.at("proposal").get<std::string>() &&
            good.Request->ExpectedProposalBlake3 == base.at("proposalBlake3").get<std::string>() &&
            good.Request->ExpectedReview.OrderedTargets.size() == 1 &&
            good.Request->ExpectedReview.OrderedTargets[0].Path == "src/A.cpp",
            "wire round trip must preserve exact proposal bytes and review");
        for (const auto* key : {"principal", "authenticated", "approval", "workspace",
                 "journalDirectory", "journalFileName", "command", "callback"})
        {
            auto bad = base;
            bad[key] = true;
            Reject(bad.dump(), Status::InvalidMessage);
        }
        auto bad = base;
        bad["review"]["approved"] = true;
        Reject(bad.dump(), Status::InvalidMessage);
        bad = base;
        bad["review"]["targets"][0]["approved"] = true;
        Reject(bad.dump(), Status::InvalidMessage);
        bad = base;
        bad["schemaVersion"] = 2;
        Reject(bad.dump(), Status::UnsupportedSchema);
        bad = base;
        bad["operation"] = "shell";
        Reject(bad.dump(), Status::UnsupportedSchema);
        bad = base;
        bad["schemaVersion"] = 1.0;
        Reject(bad.dump(), Status::UnsupportedSchema);
        bad = base;
        bad["workspaceAlias"] = "../forge";
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        bad["requestId"] = std::string(32, '0');
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        bad["proposal"] = "changed";
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        bad["proposal"] = std::string("abc\0def", 7);
        bad["proposalBlake3"] = Digest(bad["proposal"].get<std::string>());
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        bad["review"]["targets"][0]["path"] = "../escape";
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        bad["review"]["targets"][0]["proposedBlake3"] = std::string(64, 'b');
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        auto duplicate = bad["review"]["targets"][0];
        duplicate["path"] = "SRC/a.cpp";
        bad["review"]["targets"].push_back(duplicate);
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        bad["review"]["targets"] = Json::array();
        Reject(bad.dump(), Status::InvalidEvidence);
        bad = base;
        for (int i = 0; i < 32; ++i)
            bad["review"]["targets"].push_back(duplicate);
        Reject(bad.dump(), Status::LimitExceeded);
        bad = base;
        bad["proposal"] = std::string(MaximumDelegatedProposalBytes + 1, 'x');
        Reject(bad.dump(), Status::LimitExceeded);
        Reject(std::string(MaximumAgentRequestBytes + 1, ' '), Status::LimitExceeded);
        Reject(bytes + std::string("\0", 1), Status::InvalidMessage);
        Reject(bytes + "{}", Status::InvalidMessage);
        Reject(std::string("\xef\xbb\xbf", 3) + bytes, Status::InvalidMessage);
        Reject("{\"schemaVersion\":1," + bytes.substr(1), Status::InvalidMessage);
        Reject("{\"review\":{\"targets\":[],\"targets\":[]}}", Status::InvalidMessage);
        Reject(std::string(20, '[') + "0" + std::string(20, ']'), Status::LimitExceeded);
        std::string many = "[";
        for (int i = 0; i < 2100; ++i) many += "0,";
        Reject(many + "0]", Status::LimitExceeded);
        Reject("{\"x\":\"\xff\"}", Status::InvalidMessage);

        AgentHostReport report;
        report.DiagnosticCode = "secret C:\\Private\\path";
        auto response = Json::parse(EncodeAgentEditResponse(report));
        Require(response.at("status") == "admission_denied" &&
            response.dump().find("secret") == std::string::npos &&
            response.at("journalBlake3").is_null(), "response must not expose raw diagnostics");
        report.Admitted = true;
        report.DiagnosticCode = "HOST_REQUEST_REPLAY";
        response = Json::parse(EncodeAgentEditResponse(report));
        Require(response.at("status") == "replay_rejected", "replay response");
        report.Claimed = true;
        report.Execution.emplace();
        report.Execution->Native.emplace();
        report.Execution->Native->Completed = true;
        report.Execution->Native->JournalVerified = true;
        report.Execution->Native->WorkspaceChanged = true;
        report.Execution->Native->JournalPublished = true;
        report.Execution->Native->JournalFingerprint = std::string(64, 'd');
        report.OutcomeRecorded = true;
        response = Json::parse(EncodeAgentEditResponse(report));
        Require(response.at("status") == "completed" &&
            response.at("journalBlake3") == std::string(64, 'd'), "verified success response");
        for (const auto& invalidJournal : {std::string{}, std::string(64, '0'),
            std::string(64, 'z'), std::string(63, 'd'), std::string(65, 'd'),
            std::string(64, 'D')})
        {
            report.Execution->Native->JournalFingerprint = invalidJournal;
            response = Json::parse(EncodeAgentEditResponse(report));
            Require(response.at("status") == "needs_inspection" &&
                response.at("needsInspection") == true &&
                response.at("journalBlake3").is_null(), "invalid journal fingerprint must not claim success");
        }
        auto& native = *report.Execution->Native;
        native.Partial = false;
        native.WorkspaceChanged = false;
        native.JournalPublished = false;
        native.JournalResidualArtifactPossible = false;
        native.TargetResidualArtifactPossible = false;
        native.JournalFingerprint = std::string(64, '0');
        response = Json::parse(EncodeAgentEditResponse(report));
        Require(response.at("status") == "needs_inspection" &&
            response.at("needsInspection") == true &&
            response.at("journalBlake3").is_null(), "completed with invalid journal must require inspection even without other side effect flags");
        native.WorkspaceChanged = true;
        native.JournalPublished = true;
        native.JournalFingerprint = std::string(64, 'd');
        report.OutcomeRecorded = false;
        response = Json::parse(EncodeAgentEditResponse(report));
        Require(response.at("status") == "needs_inspection" &&
            response.at("journalBlake3").is_null(), "unrecorded completion must not claim success");
        std::cout << "PASS: bounded agent request codec and redacted outcome projection\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
