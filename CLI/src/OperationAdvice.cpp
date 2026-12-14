#include "OperationAdvice.hpp"

#include <algorithm>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    WorkspaceInspectionResult AdviseInspection(const WorkspaceInspectionRequest& request)
    {
        using Json = nlohmann::ordered_json;
        WorkspaceInspectionResult result;
        const auto& goal = request.AdviceGoal;
        const auto files = request.AdviceFiles;
        const auto bytes = request.AdviceBytes;
        const auto requests = request.AdviceRequests;
        const auto& baseline = request.AdviceBaseline;
        const bool comparable = baseline == "comparable";
        const bool validGoal = goal == "structure" || goal == "hash" ||
            goal == "read" || goal == "text" || goal == "symbol" ||
            goal == "overview" || goal == "index" || goal == "changes" ||
            goal == "prepare" || goal == "build-tests";
        if (!validGoal || (baseline != "unknown" && baseline != "none" && !comparable) ||
            files > 5000 || bytes > 1024u * 1024u * 1024u || requests > 1000)
        {
            result.ExitCode = 2;
            result.Message = "Invalid operation-advice workload.";
            return result;
        }

        // Measurements are fixed historical evidence, not a prediction or a
        // self-modifying policy. They refer to the documented OPT-11 fixture.
        Json evidence = Json::array(), cautions = Json::array(), alternatives = Json::array();
        const auto cite = [&](const char* name, const char* metric, double value) {
            evidence.push_back({{"case", name}, {"metric", metric}, {"percent", value},
                {"source", "OPT-11 Release standardized fixture"}});
        };
        std::string operation, reason;
        Json options = Json::object();
        std::size_t batchLimit = 0;
        bool needsBaseline = false, sessionCompatible = false;
        if (goal == "structure")
        {
            operation = "tree"; options["compact"] = true; sessionCompatible = true;
            reason = "Compact tree retains structural metadata.";
            cite("compact_tree", "outputReduction", 37.44);
        }
        else if (goal == "hash" || goal == "read")
        {
            const bool batch = files > 1;
            operation = goal == "hash" ? (batch ? "batch-stat" : "stat") :
                (batch ? "batch-read" : "read");
            options["hash"] = true;
            sessionCompatible = true;
            reason = batch ? "Group known paths to avoid repeated process startup." :
                "Use exact-path inspection; batch only when multiple paths are known.";
            if (batch)
            {
                batchLimit = 16;
                options["jobs"] = 1;
                cite("batch_stat", "elapsedReduction", 87.01);
                if (files >= 4 && bytes >= 256u * 1024u)
                {
                    alternatives.push_back({{"operation", operation}, {"jobs", 4},
                        {"condition", "Balanced source sizes and sufficient per-worker budgets; benchmark locally."}});
                    cite("parallel_batch", "elapsedReduction", 5.81);
                    cautions.push_back("Parallel equal-share reservations can truncate skewed files earlier.");
                }
                if (files > batchLimit)
                    cautions.push_back("Split into batches of at most 16 paths; preserve an aggregate client budget.");
                if (goal == "read")
                    cautions.push_back("Batch-read requires the same requested line range for every path.");
            }
            if (goal == "read")
                cautions.push_back("Choose bounded line ranges; verify actual returned bytes and fingerprints.");
        }
        else if (goal == "text")
        {
            operation = "search"; options["compact"] = true; sessionCompatible = true;
            reason = "Use literal search for text and references, not declaration-only candidates.";
            cite("compact_search", "outputReduction", 27.48);
        }
        else if (goal == "symbol")
        {
            operation = "symbols"; sessionCompatible = true;
            reason = "Find lexical declaration candidates; use literal search for references.";
            alternatives.push_back({{"operation", "search"}, {"compact", true},
                {"condition", "Find references, unsupported syntax or a missing declaration candidate."}});
            cite("symbol_lookup", "elapsedReduction", -3.60);
            cite("symbol_lookup", "outputReduction", 11.71);
            cautions.push_back("Lexical navigation is not semantic resolution; verify current source before editing.");
        }
        else if (goal == "overview")
        {
            operation = "overview"; sessionCompatible = true;
            reason = "Combine observed structure and lexical candidates in one traversal.";
            cite("subsystem_overview", "elapsedReduction", 31.79);
            cautions.push_back("The overview omits full entry detail and does not parse build semantics.");
        }
        else if (goal == "index")
        {
            operation = "index";
            reason = "Start with a fresh content index unless local measurements justify cache reuse.";
            cite("incremental_index", "elapsedReduction", -9.29);
            if (comparable)
            {
                alternatives.push_back({{"operation", "index"}, {"useRetainedBaseline", true},
                    {"condition", "Compare fresh and reused profiles on the actual scope."}});
                cautions.push_back("Cache reuse still reads and hashes current files; baseline validity must be checked by index.");
            }
            else cautions.push_back("A comparable retained baseline has not been established.");
            alternatives.push_back({{"operation", "index"}, {"transport", "inspection-session-v2"},
                {"condition", "Repeated index of the same source within a managed session; fresh hashes still required."}});
        }
        else if (goal == "changes")
        {
            if (comparable)
            {
                operation = "delta"; needsBaseline = true;
                reason = "Compare current verified C++ content with the retained comparable observation.";
                cite("unchanged_delta", "outputReduction", 98.35);
                cite("unchanged_delta", "elapsedReduction", 45.70);
                cautions.push_back("Delta validates baseline comparability; incomplete observations cannot establish removals.");
            }
            else
            {
                operation = "index";
                reason = "Capture a baseline first; no historical change conclusion is available.";
                cautions.push_back("A fresh index cannot reconstruct prior file changes.");
            }
        }
        else if (goal == "prepare")
        {
            operation = "edit-prepare"; batchLimit = 16;
            reason = "Generate guarded headers from fresh pinned reads; no edit body or authority is emitted.";
            cite("guarded_preparation", "outputReduction", 56.87);
            cautions.push_back("Prepare at most 16 existing paths per invocation; review the completed proposal separately.");
            if (files > batchLimit)
                cautions.push_back("Split discovery/preparation requests; actual execution remains subject to its own limits.");
        }
        else
        {
            operation = "build-plan";
            reason = "Use refreshed CMake/CTest evidence to propose focused tests; full qualification remains required.";
            cautions.push_back("Header/configuration changes or unknown dependencies require full regression.");
            cautions.push_back("The advisor cannot attest evidence freshness or execute commands.");
        }

        std::string transport = "one_shot";
        if (sessionCompatible && requests >= 3)
        {
            // Three requests is a conservative policy threshold, not a
            // measured crossover. The measured workload used 24 requests.
            transport = "consider_local_session";
            cite("persistent_session", "elapsedReduction", 91.20);
            cautions.push_back("Session threshold is heuristic; parent owns lifetime; 64 frames, 4 MiB reads per request.");
        }
        else if (sessionCompatible && requests == 0)
            alternatives.push_back({{"transport", "inspection-session"},
                {"condition", "Several sequential bounded read-only requests in the same workspace."}});

        if (bytes > request.MaxTotalBytes || files > request.MaxFiles)
            cautions.push_back("Estimated workload exceeds the current inspection budget; narrow or split the scope.");
        result.Fields = {{"adviceFormat", "inspection-advice-v1"},
            {"policyVersion", 1}, {"advisoryOnly", true},
            {"executesOperations", false}, {"requiresFreshVerification", true},
            {"input", {{"goal", goal}, {"estimatedFiles", files ? Json(files) : Json(nullptr)},
                {"estimatedBytes", bytes ? Json(bytes) : Json(nullptr)},
                {"estimatedRequests", requests ? Json(requests) : Json(nullptr)},
                {"baselineState", baseline}, {"baselineVerified", false}}},
            {"recommendation", {{"operation", operation}, {"options", options},
                {"transport", transport}, {"requiresBaseline", needsBaseline},
                {"maxPathsPerBatch", batchLimit ? Json(batchLimit) : Json(nullptr)},
                {"reason", reason}}},
            {"alternatives", alternatives}, {"historicalEvidence", evidence},
            {"cautions", cautions}, {"performancePrediction", nullptr},
            {"evidenceScope", "Historical fixture results, not guaranteed on this workload."}};
        if (result.Fields.dump().size() + 1536 > request.MaxOutputBytes)
        {
            result.Fields = {{"adviceFormat", "inspection-advice-v1"},
                {"advisoryOnly", true}, {"executesOperations", false},
                {"recommendation", nullptr}, {"reason", "output_budget"}};
            result.ExitCode = 8;
            return result;
        }
        result.ObservationComplete = true;
        return result;
    }
}
