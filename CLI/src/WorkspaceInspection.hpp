#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace BootstrapForge::CLI::Details
{
    struct WorkspaceInspectionRequest final
    {
        std::string Operation;
        std::filesystem::path Workspace;
        std::string RelativePath = ".";
        std::vector<std::string> BatchPaths;
        std::size_t Jobs = 1;
        bool Adaptive = false;
        std::string Query;
        std::string IndexBaseline, ExpectedPersistentIndex;
        std::string BuildIndex, TestInventory, BuildConfiguration;
        std::string AdviceGoal, AdviceBaseline = "unknown";
        std::size_t AdviceFiles = 0, AdviceBytes = 0, AdviceRequests = 0;
        std::vector<std::string> IncludePatterns;
        std::vector<std::string> ExcludePatterns;
        std::size_t MaxDepth = 4;
        std::size_t MaxEntries = 2'000;
        std::size_t MaxFiles = 500;
        std::size_t MaxFileBytes = 4 * 1024 * 1024;
        std::size_t MaxTotalBytes = 32 * 1024 * 1024;
        std::size_t MaxHashBytes = 16 * 1024 * 1024;
        std::size_t MaxResults = 100;
        std::size_t ContextLines = 0;
        std::size_t MaxReturnBytes = 64 * 1024;
        std::size_t MaxOutputBytes = 1024 * 1024;
        std::size_t StartLine = 1;
        std::size_t EndLine = 1;
        bool FreshIndex = false;
        bool Profile = false;
        bool Compact = false;
        bool Hash = false;
        bool IgnoreCase = false;
    };

    struct WorkspaceInspectionResult final
    {
        int ExitCode = 0;
        // Internal accounting survives serialized-output truncation.
        std::size_t ObservedReadBytes = 0;
        bool ObservationComplete = false;
        std::string Message;
        nlohmann::ordered_json Fields = nlohmann::ordered_json::object();
        nlohmann::ordered_json Diagnostics = nlohmann::ordered_json::array();
    };

    [[nodiscard]]
    WorkspaceInspectionResult InspectWorkspace(
        const WorkspaceInspectionRequest& request,
        const std::filesystem::path& canonicalWorkspace);
}
