#pragma once
#include <filesystem>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace BootstrapForge::CLI
{
    enum class InspectionOperation
    {
        Tree, List, Stat, Read, BatchStat, BatchRead, Search, Symbols,
        Overview, Extract, EditPrepare, Index
    };
    struct InspectionSelection
    {
        InspectionOperation Operation;
        std::vector<std::string> Options;
    };
    struct InspectionClientRequest
    {
        std::vector<InspectionSelection> Selections;
        bool Mixed = false;
        bool Compact = false;
        std::size_t ReadBytes = 262144;
        std::size_t OutputBytes = 131072;
    };
    enum class InspectionClientStatus
    {
        Completed, InvalidRequest, UnsupportedPlatform, StartupFailed,
        TransportFailed, InvalidResponse, SessionClosed
    };
    struct InspectionClientReport
    {
        InspectionClientStatus Status = InspectionClientStatus::InvalidRequest;
        std::vector<nlohmann::json> Responses;
        std::string Reason;
        // Number of validated but intentionally unsent suffix frames.
        std::size_t SkippedAfterFailure = 0;
    };
    // Caller supplies a trusted installed CLI executable and fixed local
    // workspace. One finite read-only session; no automatic replay, approval,
    // endpoint enrollment, authentication or executable provenance proof.
    // Completed describes transport, not success of each inspection.
    [[nodiscard]] InspectionClientReport RunInspectionClient(
        const std::filesystem::path& executable,
        const std::filesystem::path& workspace,
        const std::vector<InspectionClientRequest>& requests,
        bool stopOnNativeFailure = false);
}
