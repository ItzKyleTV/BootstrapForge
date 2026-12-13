#include <BootstrapForge/CLI/CliApplication.hpp>
#include <BootstrapForge/CLI/DelegatedEditExecution.hpp>
#include <BootstrapForge/CLI/AgentRequestCodec.hpp>
#include <BootstrapForge/CLI/BoundedJsonOutput.hpp>
#include <BootstrapForge/CLI/SafeTerminalText.hpp>
#include "GuardedCreationCliReport.hpp"
#include "GuardedUpdateCliFallback.hpp"

#include <BootstrapForge/Architecture/Diagnostics/DiagnosticEngine.hpp>
#include <BootstrapForge/Architecture/Grammar/Grammar.hpp>
#include <BootstrapForge/Architecture/Parsing/GenerateCommandParser.hpp>
#include <BootstrapForge/Application/Generation/GenerationPlanner.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/GenerationExecutor.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/LiveReconciliationPreview.hpp>
#include "ReconciliationPreviewCliPolicy.hpp"
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include "WorkspaceInspection.hpp"
#include "InspectionSession.hpp"
#include "InspectionProfile.hpp"
#include <BootstrapForge/CLI/CompactInspectionResponse.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace BootstrapForge::CLI
{
    namespace
    {
        std::filesystem::path PathFromUtf8Bytes(std::string_view pathBytes)
        {
            std::u8string utf8Path;
            utf8Path.reserve(pathBytes.size());
            for (const unsigned char byte : pathBytes)
                utf8Path.push_back(static_cast<char8_t>(byte));
            return std::filesystem::path(std::move(utf8Path));
        }

        using Json = nlohmann::ordered_json;
        using Details::GuardedApprovalPhaseToken;
        using Details::GuardedCreationFailurePhaseToken;
        using Details::GuardedCreationHasConfirmedEffects;
        using Details::GuardedCreationHasPossibleEffects;
        using Details::GuardedCreationReasonToken;
        using Details::GuardedCreationStatusToken;
        using Details::GuardedStageNameObservationToken;

        enum class Operation
        {
            Validate,
            Preview,
            Apply,
            DryRun,
            Tree,
            List,
            Stat,
            Read,
            BatchStat,
            BatchRead,
            EditPrepare,
            Search,
            Symbols,
            Overview,
            Index,
            Delta,
            BuildPlan,
            Advise,
            MixedInspect,
            DevelopmentContext,
            Extract,
            JournalInspect,
            JournalRollback,
            CreationRecoveryInspect,
            ReconcilePreview,
            ReconcileCreate,
            ReconcileUpdate
        };

        struct ParsedArguments final
        {
            Operation Action = Operation::Validate;
            std::string ActionName = "unknown";
            std::filesystem::path Workspace;
            std::filesystem::path ManifestFile;
            std::optional<std::string> SelectedCreatePath;
            std::vector<std::string> ExplicitScopeExclusions;
            std::optional<std::string> ExpectedManifestBlake3;
            std::optional<std::string> ExpectedReconciliationBlake3;
            std::optional<std::string> ExpectedCreationIntentBlake3;
            std::optional<std::string> ExpectedUpdateBatchBlake3;
            bool ReviewExistingFileUpdates = false;
            std::filesystem::path JournalDirectory;
            std::string JournalFile;
            std::string CommandFile;
            bool Json = false;
            bool SummaryOnly = false;
            bool AgentHandoff = false;
            std::optional<std::string> CompareReviewFile;
            std::optional<std::string> ExpectedPlanFingerprint;
            std::optional<std::string> ExpectedJournalFingerprint;
            Details::WorkspaceInspectionRequest Inspection;
            Infrastructure::Generation::RecoveryJournalInspectionLimits RecoveryLimits;
            Infrastructure::Generation::CreationRecoveryInspectionLimits CreationRecoveryLimits;
            std::optional<std::uint64_t> CreationOperationId;
            std::set<std::string> InspectionOptions;
            bool Help = false;
            bool Version = false;
        };

        constexpr std::string_view Usage = R"(BootstrapForgeCLI — deterministic project workspace builder

Usage:
  BootstrapForgeCLI --help
  BootstrapForgeCLI --version
  BootstrapForgeCLI advise --workspace <directory> --goal GOAL [--estimated-files N] [--estimated-bytes N] [--estimated-requests N] [--baseline-state unknown|none|comparable] --json
  BootstrapForgeCLI extract --workspace <directory> --path RELATIVE_CPP_FILE --query EXACT_NAME --json
  BootstrapForgeCLI mixed-inspect --workspace <absolute-directory> [--max-total-bytes N] [--max-output-bytes N] [--compact] --json < request.json
  BootstrapForgeCLI context-package --workspace <absolute-directory> [--max-total-bytes N] [--max-output-bytes N] --json < request.json
  BootstrapForgeCLI inspection-session --workspace <absolute-directory> [--protocol 2]
  Read-only inspection operations accept --profile (JSON timing report on stderr).
  BootstrapForgeCLI validate --workspace <directory> --command-file <file|-> [--json]
  BootstrapForgeCLI preview  --workspace <directory> --command-file <file|-> [--json]
  BootstrapForgeCLI apply    --workspace <directory> --command-file <file|-> [--json] [--expect-plan-blake3 <64-hex>] [--journal-dir <existing-absolute-directory> --journal-file <safe-name>]
  BootstrapForgeCLI dry-run --workspace <directory> --command-file <file|-> --json [--summary-only | --agent-handoff [--compare-review <prior-report>]]
  BootstrapForgeCLI tree --workspace <directory> [--path RELATIVE] [--max-depth N] [--max-entries N] [--exclude GLOB] [--compact] --json
  BootstrapForgeCLI list --workspace <directory> [--path RELATIVE] [--max-entries N] [--exclude GLOB] [--compact] --json
  BootstrapForgeCLI edit-prepare --workspace <directory> --path RELATIVE [--path RELATIVE ...] --json
  BootstrapForgeCLI batch-stat --workspace <directory> --path RELATIVE [--path RELATIVE ...] [--hash] [--jobs 1-4] --json
  BootstrapForgeCLI batch-read --workspace <directory> --path RELATIVE [--path RELATIVE ...] --start-line N --end-line N [--hash] [--jobs 1-4] --json
  BootstrapForgeCLI stat --workspace <directory> --path RELATIVE [--hash] --json
  BootstrapForgeCLI read --workspace <directory> --path RELATIVE --start-line N --end-line N [--hash] --json
  BootstrapForgeCLI build-plan --workspace <directory> --path CHANGED_SOURCE [--path CHANGED_SOURCE ...] --build-index RELATIVE_JSON --test-inventory RELATIVE_JSON --configuration NAME --json
  BootstrapForgeCLI delta --workspace <directory> [--path RELATIVE] --index-baseline RELATIVE_JSON [--max-depth N] --json
  BootstrapForgeCLI index --workspace <directory> [--path RELATIVE] [--index-baseline RELATIVE_JSON] [--max-results N] --json
  BootstrapForgeCLI overview --workspace <directory> [--path RELATIVE] [--max-depth N] [--max-results N] --json
  BootstrapForgeCLI symbols --workspace <directory> [--path RELATIVE] [--query EXACT_NAME] [--max-results N] --json
  BootstrapForgeCLI search --workspace <directory> [--path RELATIVE] --query TEXT [--include GLOB] [--exclude GLOB] [--ignore-case] [--compact] --json
  BootstrapForgeCLI journal-inspect --workspace <absolute-directory> --journal-dir <existing-absolute-directory> --journal-file <safe-name> [--max-entries N] [--max-file-bytes N] [--max-total-bytes N] --json
  BootstrapForgeCLI journal-rollback --workspace <absolute-directory> --journal-dir <existing-absolute-directory> --journal-file <safe-name> [--expect-journal-blake3 <64-hex>] --json
  BootstrapForgeCLI creation-recovery-inspect --workspace <absolute-directory> --operation-id <uint64-decimal> --json
    [--max-aggregate-record-read-bytes N] [--max-aggregate-object-read-bytes N]
  BootstrapForgeCLI reconcile-preview --workspace <absolute-directory> --manifest-file <absolute-file> --json
    [--select-create <exact-canonical-relative-file-path> | --review-updates]
    [--exclude-scope <exact-canonical-relative-path> ...]
  BootstrapForgeCLI reconcile-create --workspace <absolute-directory> --manifest-file <absolute-file>
    --select-create <exact-canonical-relative-file-path> --operation-id <canonical-uint64-decimal>
    --expect-manifest-blake3 <64-hex> --expect-reconciliation-blake3 <64-hex>
    --expect-creation-intent-blake3 <64-hex> --json
  BootstrapForgeCLI reconcile-update --workspace <absolute-directory> --manifest-file <absolute-file>
    --journal-file <safe-exact-leaf.bfjournal>
    --expect-manifest-blake3 <64-hex> --expect-reconciliation-blake3 <64-hex>
    --expect-update-batch-blake3 <64-hex> --json
  BootstrapForgeCLI tree --workspace <directory> [--path RELATIVE] [--max-depth N] [--max-entries N] [--exclude GLOB] [--compact] --json
  BootstrapForgeCLI list --workspace <directory> [--path RELATIVE] [--max-entries N] [--exclude GLOB] [--compact] --json
  BootstrapForgeCLI edit-prepare --workspace <directory> --path RELATIVE [--path RELATIVE ...] --json
  BootstrapForgeCLI batch-stat --workspace <directory> --path RELATIVE [--path RELATIVE ...] [--hash] [--jobs 1-4] --json
  BootstrapForgeCLI batch-read --workspace <directory> --path RELATIVE [--path RELATIVE ...] --start-line N --end-line N [--hash] [--jobs 1-4] --json
  BootstrapForgeCLI stat --workspace <directory> --path RELATIVE [--hash] --json
  BootstrapForgeCLI read --workspace <directory> --path RELATIVE --start-line N --end-line N [--hash] --json
  BootstrapForgeCLI search --workspace <directory> [--path RELATIVE] --query TEXT [--include GLOB] [--exclude GLOB] [--compact] --json

The command file contains BootstrapForge's existing generate { ... } syntax.
Use --command-file - to read UTF-8 command text from standard input.
validate and preview never change workspace files. apply always requires an
interactive approval; replacements and removals require separate approval.
--expect-plan-blake3 is an optional apply-only guard against a changed plan.
Supplying both --journal-dir and --journal-file opts apply into the guarded,
journal-backed existing-file edit flow. Both are required together; this mode
supports existing targeted edits only and requires separate batch, per-file,
and journal-publication approvals. The journal directory must already exist.
dry-run is read-only and returns a deterministic plan fingerprint. --summary-only
omits file payloads while retaining exact sizes and BLAKE3 content fingerprints.
--agent-handoff implies --summary-only and prepares a bounded guarded-edit
request template. It grants no approval; supply a request ID and enrolled
workspace alias before submitting it to a trusted host.
--json writes one versioned result document to standard output.
Inspection operations are read-only, exclude .git by default, and include
bounded resource metrics and explicit truncation reasons.
Tree, list, and search also omit .bootstrapforge/journals/**, **/*.bfjournal,
and exact .bf-journal-stage-<pid>-<counter>.tmp recovery artifacts by default.
Direct inspection of those reserved paths fails with
RECOVERY_ARTIFACT_PROTECTED; filters cannot override the policy.
journal-inspect reads only the selected recovery journal through the verified
recovery store. It is read-only and never authorizes rollback. The journal
contains exact source snapshots; protect its directory with trusted ACLs.
journal-rollback requires an interactive terminal, a batch approval, and a
separate approval for every proposed-to-original restoration. It retains the
journal and never performs automatic recovery.
creation-recovery-inspect is read-only and derives only the conventional
creation-recovery artifact names from the workspace and operation ID. It does
not establish authorship, execution success, ownership, or recovery authority;
historical creation recovery remains manual-only. Its JSON uses the inspector's
bounded default limits and reports observations, not recommendations.
reconcile-preview validates the manifest once through the Infrastructure
file adapter, builds an initial C2 preview, then C3 rescans the workspace using
that same owned validated input. Its bounded identity handoff is not an
approval, execution plan, freshness guarantee, or mutation authority.
Repeated --exclude-scope options select exact existing canonical ASCII paths
for this read-only preview. Excluded paths and contents remain unknown;
scopes cannot be combined with --select-create or --review-updates, and every
configured path must be encountered for the preview to complete.
The optional --review-updates mode performs an additional read-only D2A
verification of every reviewed existing-file UpdateCandidate and prepares its
typed D1/v1 record. It reports a third workspace scan; creates stay deferred,
extras stay informational, and no journal is published or target is changed.
reconcile-create is a separate JSON-only command. It requires all three
reviewed identities, one exact selected create path, and an explicit operation
ID; all six interactive approvals are mandatory. It never initializes the
protected metadata or journal directories. Noninteractive input is refused
before manifest or workspace IO. Successful creation leaves unkeyed recovery
records for explicit inspection; no automatic cleanup or recovery is offered.
reconcile-update applies every reviewed existing regular-file update in
canonical D1 order. It requires the raw-manifest, C2, and D1 batch fingerprints,
a safe .bfjournal leaf, and separate interactive batch, per-file, and publication
approvals. Creates remain deferred and extras informational; no metadata folder
is initialized and no automatic rollback or cleanup is performed.
))";

        std::filesystem::path PathFromUtf8(std::string_view value)
        {
            const auto* begin = reinterpret_cast<const char8_t*>(value.data());
            return std::filesystem::path(std::u8string(begin, value.size()));
        }

        std::string PathToUtf8(const std::filesystem::path& path)
        {
            const auto value = path.generic_u8string();
            return std::string(
                reinterpret_cast<const char*>(value.data()), value.size());
        }

        bool IsValidUtf8(std::string_view value) noexcept
        {
            std::size_t offset = 0;
            while (offset < value.size())
            {
                const auto first = static_cast<unsigned char>(value[offset]);
                if (first <= 0x7f)
                {
                    ++offset;
                    continue;
                }

                std::size_t continuationCount = 0;
                std::uint32_t codePoint = 0;
                if (first >= 0xc2 && first <= 0xdf)
                {
                    continuationCount = 1;
                    codePoint = first & 0x1f;
                }
                else if (first >= 0xe0 && first <= 0xef)
                {
                    continuationCount = 2;
                    codePoint = first & 0x0f;
                }
                else if (first >= 0xf0 && first <= 0xf4)
                {
                    continuationCount = 3;
                    codePoint = first & 0x07;
                }
                else
                {
                    return false;
                }

                if (value.size() - offset <= continuationCount)
                {
                    return false;
                }
                for (std::size_t index = 1; index <= continuationCount; ++index)
                {
                    const auto next = static_cast<unsigned char>(value[offset + index]);
                    if ((next & 0xc0) != 0x80)
                    {
                        return false;
                    }
                    codePoint = (codePoint << 6) | (next & 0x3f);
                }

                if ((continuationCount == 1 && codePoint < 0x80) ||
                    (continuationCount == 2 && codePoint < 0x800) ||
                    (continuationCount == 3 && codePoint < 0x10000) ||
                    codePoint > 0x10ffff ||
                    (codePoint >= 0xd800 && codePoint <= 0xdfff))
                {
                    return false;
                }
                offset += continuationCount + 1;
            }
            return true;
        }

        std::string Base64(std::string_view value)
        {
            constexpr std::string_view alphabet =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string output;
            output.reserve(((value.size() + 2) / 3) * 4);
            for (std::size_t index = 0; index < value.size(); index += 3)
            {
                const auto first = static_cast<unsigned char>(value[index]);
                const auto second = index + 1 < value.size()
                    ? static_cast<unsigned char>(value[index + 1]) : 0;
                const auto third = index + 2 < value.size()
                    ? static_cast<unsigned char>(value[index + 2]) : 0;
                const unsigned int block = (static_cast<unsigned int>(first) << 16) |
                    (static_cast<unsigned int>(second) << 8) | third;
                output.push_back(alphabet[(block >> 18) & 0x3f]);
                output.push_back(alphabet[(block >> 12) & 0x3f]);
                output.push_back(index + 1 < value.size()
                    ? alphabet[(block >> 6) & 0x3f] : '=');
                output.push_back(index + 2 < value.size()
                    ? alphabet[block & 0x3f] : '=');
            }
            return output;
        }

        Json ContentValue(
            std::string_view availability,
            const std::optional<std::string>& content = std::nullopt)
        {
            Json value = {{"availability", availability}};
            if (availability != "available" || !content)
            {
                return value;
            }
            if (IsValidUtf8(*content))
            {
                value["encoding"] = "utf-8";
                value["value"] = *content;
            }
            else
            {
                value["encoding"] = "base64";
                value["value"] = Base64(*content);
            }
            return value;
        }

        bool TakesValue(const std::string& option)
        {
            static const std::set<std::string> valueOptions = {
                "--workspace", "--command-file", "--compare-review", "--path", "--query",
                "--journal-dir", "--journal-file",
                "--manifest-file",
                "--select-create", "--exclude-scope",
                "--expect-manifest-blake3",
                "--expect-reconciliation-blake3",
                "--expect-creation-intent-blake3",
                "--expect-update-batch-blake3",
                "--expect-plan-blake3",
                "--expect-journal-blake3",
                "--operation-id",
                "--max-aggregate-record-read-bytes",
                "--max-aggregate-object-read-bytes",
                "--goal", "--estimated-files", "--estimated-bytes", "--estimated-requests", "--baseline-state",
                "--build-index", "--test-inventory", "--configuration",
                "--jobs", "--index-baseline", "--expect-persistent-index", "--include", "--exclude", "--max-depth", "--max-entries",
                "--max-files", "--max-file-bytes", "--max-total-bytes",
                "--max-hash-bytes", "--max-results", "--context-lines",
                "--max-return-bytes", "--max-output-bytes", "--start-line",
                "--end-line"};
            return valueOptions.contains(option);
        }

        std::optional<std::string> NormalizePlanFingerprint(
            std::string_view value)
        {
            if (value.size() != 64)
            {
                return std::nullopt;
            }

            std::string normalized(value);
            for (char& character : normalized)
            {
                if (character >= 'A' && character <= 'F')
                {
                    character = static_cast<char>(character - 'A' + 'a');
                }
                else if (!((character >= 'a' && character <= 'f') ||
                        (character >= '0' && character <= '9')))
                {
                    return std::nullopt;
                }
            }
            return normalized;
        }

        bool FindJsonOption(
            const std::vector<std::string>& arguments,
            bool& duplicate)
        {
            bool found = false;
            duplicate = false;
            for (std::size_t index = 0; index < arguments.size(); ++index)
            {
                if (TakesValue(arguments[index]))
                {
                    ++index;
                    continue;
                }
                if (arguments[index] == "--json")
                {
                    duplicate = duplicate || found;
                    found = true;
                }
            }
            return found;
        }

        bool ParseSize(
            const std::string& option,
            const std::string& value,
            std::size_t minimum,
            std::size_t maximum,
            std::size_t& output,
            std::string& message)
        {
            std::uint64_t parsedValue = 0;
            const auto [end, error] = std::from_chars(
                value.data(), value.data() + value.size(), parsedValue);
            if (error != std::errc{} || end != value.data() + value.size() ||
                parsedValue < minimum || parsedValue > maximum)
            {
                message = option + " must be an integer from " +
                    std::to_string(minimum) + " through " +
                    std::to_string(maximum) + ".";
                return false;
            }
            output = static_cast<std::size_t>(parsedValue);
            return true;
        }

        bool ParseCanonicalOperationId(
            std::string_view value,
            std::uint64_t& result) noexcept
        {
            if (value.empty() || (value.size() > 1 && value.front() == '0') ||
                !std::all_of(value.begin(), value.end(), [](unsigned char character)
                {
                    return character >= '0' && character <= '9';
                }))
            {
                return false;
            }
            std::uint64_t parsed = 0;
            const auto [end, error] = std::from_chars(
                value.data(), value.data() + value.size(), parsed, 10);
            if (error != std::errc{} || end != value.data() + value.size())
            {
                return false;
            }
            result = parsed;
            return true;
        }

        bool IsSafeJournalFileNameArgument(std::string_view name)
        {
            if (name.empty() || name.size() > 255 || name == "." || name == ".." ||
                name.back() == '.' || name.back() == ' ')
            {
                return false;
            }
            for (const unsigned char character : name)
            {
                if (character < 0x21 || character > 0x7e || character == '/' ||
                    character == '\\' || character == ':' || character == '"' ||
                    character == '<' || character == '>' || character == '|' ||
                    character == '?' || character == '*')
                {
                    return false;
                }
            }
            std::string stem(name.substr(0, name.find('.')));
            while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.'))
            {
                stem.pop_back();
            }
            std::transform(stem.begin(), stem.end(), stem.begin(),
                [](unsigned char value)
                {
                    return static_cast<char>(std::toupper(value));
                });
            if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
                stem == "CONIN$" || stem == "CONOUT$" || stem == "CLOCK$")
            {
                return false;
            }
            return !(stem.size() == 4 &&
                (stem.starts_with("COM") || stem.starts_with("LPT")) &&
                stem[3] >= '1' && stem[3] <= '9');
        }

        bool IsInspection(Operation action) noexcept
        {
            return action == Operation::Tree || action == Operation::List ||
                action == Operation::Stat || action == Operation::Read ||
                action == Operation::Search || action == Operation::BatchStat ||
                action == Operation::BatchRead || action == Operation::EditPrepare ||
                action == Operation::Symbols || action == Operation::Overview ||
                action == Operation::Index || action == Operation::Delta || action == Operation::BuildPlan ||
                action == Operation::Advise || action == Operation::MixedInspect || action == Operation::Extract ||
                action == Operation::DevelopmentContext;
        }

        bool ParseArguments(
            const std::vector<std::string>& arguments,
            bool jsonMode,
            bool duplicateJson,
            ParsedArguments& parsed,
            std::string& message)
        {
            parsed.Json = jsonMode;
            if (!arguments.empty())
            {
                parsed.ActionName = arguments.front();
                if (parsed.ActionName == "validate") parsed.Action = Operation::Validate;
                else if (parsed.ActionName == "preview") parsed.Action = Operation::Preview;
                else if (parsed.ActionName == "apply") parsed.Action = Operation::Apply;
                else if (parsed.ActionName == "dry-run") parsed.Action = Operation::DryRun;
                else if (parsed.ActionName == "tree") parsed.Action = Operation::Tree;
                else if (parsed.ActionName == "list") parsed.Action = Operation::List;
                else if (parsed.ActionName == "stat") parsed.Action = Operation::Stat;
                else if (parsed.ActionName == "read") parsed.Action = Operation::Read;
                else if (parsed.ActionName == "batch-stat") parsed.Action = Operation::BatchStat;
                else if (parsed.ActionName == "batch-read") parsed.Action = Operation::BatchRead;
                else if (parsed.ActionName == "edit-prepare") parsed.Action = Operation::EditPrepare;
                else if (parsed.ActionName == "search") parsed.Action = Operation::Search;
                else if (parsed.ActionName == "symbols") parsed.Action = Operation::Symbols;
                else if (parsed.ActionName == "overview") parsed.Action = Operation::Overview;
                else if (parsed.ActionName == "index") parsed.Action = Operation::Index;
                else if (parsed.ActionName == "delta") parsed.Action = Operation::Delta;
                else if (parsed.ActionName == "build-plan") parsed.Action = Operation::BuildPlan;
                else if (parsed.ActionName == "advise") parsed.Action = Operation::Advise;
                else if (parsed.ActionName == "mixed-inspect") parsed.Action = Operation::MixedInspect;
                else if (parsed.ActionName == "context-package") parsed.Action = Operation::DevelopmentContext;
                else if (parsed.ActionName == "extract") parsed.Action = Operation::Extract;
                else if (parsed.ActionName == "journal-inspect") parsed.Action = Operation::JournalInspect;
                else if (parsed.ActionName == "journal-rollback") parsed.Action = Operation::JournalRollback;
                else if (parsed.ActionName == "creation-recovery-inspect") parsed.Action = Operation::CreationRecoveryInspect;
                else if (parsed.ActionName == "reconcile-preview") parsed.Action = Operation::ReconcilePreview;
                else if (parsed.ActionName == "reconcile-create") parsed.Action = Operation::ReconcileCreate;
                else if (parsed.ActionName == "reconcile-update") parsed.Action = Operation::ReconcileUpdate;
                else parsed.ActionName = "unknown";
            }

            if (arguments.empty() || arguments.front() == "--help" ||
                arguments.front() == "-h" || arguments.front() == "help")
            {
                parsed.Help = true;
                parsed.ActionName = "help";
                return true;
            }
            if (arguments.front() == "--version" &&
                (arguments.size() == 1 ||
                    (arguments.size() == 2 && arguments[1] == "--json")))
            {
                parsed.Version = true;
                parsed.ActionName = "version";
                return true;
            }
            if (duplicateJson)
            {
                message = "--json may be supplied only once.";
                return false;
            }
            if (parsed.ActionName == "unknown")
            {
                message = "Expected validate, preview, apply, dry-run, tree, list, stat, read, batch-stat, batch-read, edit-prepare, search, symbols, overview, index, delta, build-plan, advise, mixed-inspect, context-package, extract, journal-inspect, journal-rollback, creation-recovery-inspect, reconcile-preview, reconcile-create, reconcile-update, --help, or --version.";
                return false;
            }

            bool workspaceSeen = false;
            bool commandFileSeen = false;
            bool pathSeen = false;
            bool querySeen = false;
            bool hashSeen = false;
            bool ignoreCaseSeen = false;
            bool summaryOnlySeen = false;
            bool startLineSeen = false;
            bool endLineSeen = false;
            bool expectedPlanFingerprintSeen = false;
            bool expectedJournalFingerprintSeen = false;
            bool journalDirectorySeen = false;
            bool journalFileSeen = false;
            bool creationOperationIdSeen = false;
            bool creationRecordReadCapSeen = false;
            bool creationObjectReadCapSeen = false;
            bool manifestFileSeen = false;
            bool selectedCreateSeen = false;
            bool reviewUpdatesSeen = false;
            bool expectedManifestBlake3Seen = false;
            bool expectedReconciliationBlake3Seen = false;
            bool expectedCreationIntentBlake3Seen = false;
            bool expectedUpdateBatchBlake3Seen = false;
            std::size_t filterBytes = 0;
            for (std::size_t index = 1; index < arguments.size(); ++index)
            {
                const std::string& option = arguments[index];
                if (option == "--json" && jsonMode)
                {
                    continue;
                }
                if (option == "--agent-handoff")
                {
                    if (parsed.AgentHandoff || parsed.Action != Operation::DryRun || !jsonMode)
                    {
                        message = "--agent-handoff is supported once, only with dry-run --json.";
                        return false;
                    }
                    parsed.AgentHandoff = true;
                    parsed.SummaryOnly = true;
                    continue;
                }
                if (option == "--summary-only")
                {
                    if (summaryOnlySeen)
                    {
                        message = "--summary-only may be supplied only once.";
                        return false;
                    }
                    summaryOnlySeen = true;
                    parsed.SummaryOnly = true;
                    continue;
                }
                if (option == "--adaptive")
                {
                    if (parsed.Inspection.Adaptive ||
                        (parsed.Action != Operation::BatchStat && parsed.Action != Operation::BatchRead))
                    {
                        message = "--adaptive is supported once, only on batch-stat or batch-read.";
                        return false;
                    }
                    parsed.Inspection.Adaptive = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (option == "--fresh-index")
                {
                    if (parsed.Inspection.FreshIndex || parsed.Action != Operation::Index)
                    {
                        message = "--fresh-index is supported once, only on index.";
                        return false;
                    }
                    parsed.Inspection.FreshIndex = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (option == "--profile")
                {
                    if (parsed.Inspection.Profile || !IsInspection(parsed.Action))
                    {
                        message = "--profile is supported once, only on read-only inspection operations.";
                        return false;
                    }
                    parsed.Inspection.Profile = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (option == "--compact")
                {
                    if (parsed.Inspection.Compact ||
                        (parsed.Action != Operation::Tree && parsed.Action != Operation::List &&
                            parsed.Action != Operation::Search && parsed.Action != Operation::MixedInspect))
                    {
                        message = "--compact is supported once, only with tree, list, search or mixed-inspect.";
                        return false;
                    }
                    parsed.Inspection.Compact = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (option == "--hash")
                {
                    if (hashSeen)
                    {
                        message = "--hash may be supplied only once.";
                        return false;
                    }
                    hashSeen = true;
                    parsed.Inspection.Hash = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (option == "--ignore-case")
                {
                    if (ignoreCaseSeen)
                    {
                        message = "--ignore-case may be supplied only once.";
                        return false;
                    }
                    ignoreCaseSeen = true;
                    parsed.Inspection.IgnoreCase = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (option == "--review-updates")
                {
                    if (reviewUpdatesSeen)
                    {
                        message = "--review-updates may be supplied only once.";
                        return false;
                    }
                    reviewUpdatesSeen = true;
                    parsed.ReviewExistingFileUpdates = true;
                    parsed.InspectionOptions.insert(option);
                    continue;
                }
                if (!TakesValue(option))
                {
                    message = "Unknown option: " + option;
                    return false;
                }
                if (index + 1 >= arguments.size() || arguments[index + 1].empty())
                {
                    message = "Missing value for " + option + ".";
                    return false;
                }
                const std::string& value = arguments[++index];
                if (option == "--include" || option == "--exclude")
                {
                    parsed.InspectionOptions.insert(option);
                }
                else if (option == "--expect-plan-blake3")
                {
                    if (expectedPlanFingerprintSeen)
                    {
                        message = "--expect-plan-blake3 may be supplied only once.";
                        return false;
                    }
                    expectedPlanFingerprintSeen = true;
                    const auto normalized = NormalizePlanFingerprint(value);
                    if (!normalized)
                    {
                        message = "--expect-plan-blake3 must be exactly 64 hexadecimal characters.";
                        return false;
                    }
                    parsed.ExpectedPlanFingerprint = *normalized;
                }
                else if (option == "--expect-journal-blake3")
                {
                    if (expectedJournalFingerprintSeen)
                    {
                        message = "--expect-journal-blake3 may be supplied only once.";
                        return false;
                    }
                    expectedJournalFingerprintSeen = true;
                    const auto normalized = NormalizePlanFingerprint(value);
                    if (!normalized)
                    {
                        message = "--expect-journal-blake3 must be exactly 64 hexadecimal characters.";
                        return false;
                    }
                    parsed.ExpectedJournalFingerprint = *normalized;
                }
                else if (option == "--expect-manifest-blake3" ||
                    option == "--expect-reconciliation-blake3" ||
                    option == "--expect-creation-intent-blake3" ||
                    option == "--expect-update-batch-blake3")
                {
                    bool* seen = option == "--expect-manifest-blake3"
                        ? &expectedManifestBlake3Seen
                        : option == "--expect-reconciliation-blake3"
                            ? &expectedReconciliationBlake3Seen
                            : option == "--expect-creation-intent-blake3"
                                ? &expectedCreationIntentBlake3Seen
                                : &expectedUpdateBatchBlake3Seen;
                    if (*seen)
                    {
                        message = option + " may be supplied only once.";
                        return false;
                    }
                    *seen = true;
                    const auto normalized = NormalizePlanFingerprint(value);
                    const auto hash = normalized
                        ? Domain::Types::Hash::FromHex(*normalized) : std::nullopt;
                    if (!normalized || !hash || hash->IsEmpty())
                    {
                        message = option + " must be a nonzero 64-character hexadecimal BLAKE3 hash.";
                        return false;
                    }
                    if (option == "--expect-manifest-blake3")
                        parsed.ExpectedManifestBlake3 = *normalized;
                    else if (option == "--expect-reconciliation-blake3")
                        parsed.ExpectedReconciliationBlake3 = *normalized;
                    else
                    {
                        if (option == "--expect-creation-intent-blake3")
                            parsed.ExpectedCreationIntentBlake3 = *normalized;
                        else
                            parsed.ExpectedUpdateBatchBlake3 = *normalized;
                    }
                }
                else if (option == "--operation-id")
                {
                    if (creationOperationIdSeen)
                    {
                        message = "--operation-id may be supplied only once.";
                        return false;
                    }
                    creationOperationIdSeen = true;
                    std::uint64_t operationId = 0;
                    if (!ParseCanonicalOperationId(value, operationId))
                    {
                        message = "--operation-id must be canonical unsigned decimal from 0 through 18446744073709551615.";
                        return false;
                    }
                    parsed.CreationOperationId = operationId;
                }
                else if (option == "--exclude-scope")
                {
                    parsed.ExplicitScopeExclusions.push_back(value);
                    parsed.InspectionOptions.insert(option);
                }
                else if (option == "--path" &&
                    (parsed.Action == Operation::BatchStat || parsed.Action == Operation::BatchRead ||
                        parsed.Action == Operation::EditPrepare || parsed.Action == Operation::BuildPlan))
                {
                    parsed.InspectionOptions.insert(option);
                }
                else if (option != "--workspace" && option != "--command-file" &&
                    option != "--compare-review" && !parsed.InspectionOptions.insert(option).second)
                {
                    message = option + " may be supplied only once.";
                    return false;
                }
                if (option == "--workspace")
                {
                    if (workspaceSeen || !IsValidUtf8(value) ||
                        ((parsed.Action == Operation::CreationRecoveryInspect ||
                            parsed.Action == Operation::ReconcilePreview ||
                            parsed.Action == Operation::ReconcileCreate ||
                            parsed.Action == Operation::ReconcileUpdate) &&
                            value.size() > 4'096))
                    {
                        message = workspaceSeen
                            ? "--workspace may be supplied only once."
                            : (!IsValidUtf8(value)
                                ? "--workspace must be valid UTF-8."
                                : "--workspace may not exceed 4096 UTF-8 bytes.");
                        return false;
                    }
                    parsed.Workspace = PathFromUtf8(value);
                    workspaceSeen = true;
                }
                else if (option == "--journal-dir")
                {
                    if (!IsValidUtf8(value) || value.size() > 4'096)
                    {
                        message = "--journal-dir must be valid UTF-8 and at most 4096 bytes.";
                        return false;
                    }
                    parsed.JournalDirectory = PathFromUtf8(value);
                    journalDirectorySeen = true;
                }
                else if (option == "--journal-file")
                {
                    if (!IsSafeJournalFileNameArgument(value))
                    {
                        message = "--journal-file must be one safe printable ASCII filename.";
                        return false;
                    }
                    parsed.JournalFile = value;
                    journalFileSeen = true;
                }
                else if (option == "--manifest-file")
                {
                    if (!IsValidUtf8(value) || value.size() > 4'096)
                    {
                        message = "--manifest-file must be valid UTF-8 and at most 4096 bytes.";
                        return false;
                    }
                    parsed.ManifestFile = PathFromUtf8(value);
                    manifestFileSeen = true;
                }
                else if (option == "--select-create")
                {
                    if (selectedCreateSeen)
                    {
                        message = "--select-create may be supplied only once.";
                        return false;
                    }
                    selectedCreateSeen = true;
                    if (!Infrastructure::Generation::ExactFileCreationIntentPreparer::
                            IsSafeSelectedRelativePath(value))
                    {
                        message = "--select-create must be one safe exact canonical ASCII relative file path.";
                        return false;
                    }
                    parsed.SelectedCreatePath = value;
                }
                else if (option == "--compare-review")
                {
                    if (parsed.CompareReviewFile || parsed.Action != Operation::DryRun ||
                        !jsonMode || value == "-" || !IsValidUtf8(value))
                    {
                        message = "--compare-review requires dry-run --json and one explicit prior report file.";
                        return false;
                    }
                    parsed.CompareReviewFile = value;
                }
                else if (option == "--command-file")
                {
                    if (commandFileSeen)
                    {
                        message = "--command-file may be supplied only once.";
                        return false;
                    }
                    parsed.CommandFile = value;
                    commandFileSeen = true;
                }
                else if (option == "--path")
                {
                    if (parsed.Action == Operation::BatchStat || parsed.Action == Operation::BatchRead ||
                        parsed.Action == Operation::EditPrepare || parsed.Action == Operation::BuildPlan)
                    {
                        auto& paths = parsed.Inspection.BatchPaths;
                        if (!IsValidUtf8(value) || value.size() > 1024 || paths.size() >= 16 ||
                            std::find(paths.begin(), paths.end(), value) != paths.end())
                        {
                            message = "Batch inspection requires 1-16 distinct UTF-8 paths, each at most 1024 bytes.";
                            return false;
                        }
                        paths.push_back(value);
                        pathSeen = true;
                        continue;
                    }
                    if (pathSeen || !IsValidUtf8(value) || value.size() > 1'024)
                    {
                        message = pathSeen ? "--path may be supplied only once."
                            : (!IsValidUtf8(value) ? "--path must be valid UTF-8."
                                                   : "--path may not exceed 1024 bytes.");
                        return false;
                    }
                    parsed.Inspection.RelativePath = value;
                    pathSeen = true;
                }
                else if (option == "--build-index" || option == "--test-inventory" ||
                    option == "--configuration")
                {
                    if (value.empty() || value.size() > 1024 || !IsValidUtf8(value))
                    {
                        message = option + " requires a bounded nonempty UTF-8 value.";
                        return false;
                    }
                    if (option == "--build-index") parsed.Inspection.BuildIndex = value;
                    else if (option == "--test-inventory") parsed.Inspection.TestInventory = value;
                    else parsed.Inspection.BuildConfiguration = value;
                }
                else if (option == "--index-baseline")
                {
                    if (value.empty() || value.size() > 1024 || !IsValidUtf8(value))
                    {
                        message = "--index-baseline requires a nonempty UTF-8 workspace-relative path.";
                        return false;
                    }
                    parsed.Inspection.IndexBaseline = value;
                }
                else if (option == "--expect-persistent-index")
                {
                    if (value.size() != 64 || value.find_first_not_of("0123456789abcdef") != std::string::npos ||
                        value.find_first_not_of('0') == std::string::npos)
                    {
                        message = "--expect-persistent-index requires a nonzero lowercase BLAKE3 fingerprint.";
                        return false;
                    }
                    parsed.Inspection.ExpectedPersistentIndex = value;
                }
                else if (option == "--query")
                {
                    if (querySeen || !IsValidUtf8(value) || value.size() > 512)
                    {
                        message = querySeen ? "--query may be supplied only once."
                            : "--query must be valid UTF-8 and at most 512 bytes.";
                        return false;
                    }
                    parsed.Inspection.Query = value;
                    querySeen = true;
                }
                else if (option == "--include")
                {
                    if (value.size() > 128 ||
                        parsed.Inspection.IncludePatterns.size() +
                            parsed.Inspection.ExcludePatterns.size() >= 32 ||
                        filterBytes + value.size() > 1'024)
                    {
                        message = "At most 32 include/exclude patterns are allowed, each at most 128 bytes, with a total of 1024 bytes.";
                        return false;
                    }
                    filterBytes += value.size();
                    parsed.Inspection.IncludePatterns.push_back(value);
                }
                else if (option == "--exclude")
                {
                    if (value.size() > 128 ||
                        parsed.Inspection.ExcludePatterns.size() >= 32 ||
                        parsed.Inspection.IncludePatterns.size() +
                            parsed.Inspection.ExcludePatterns.size() >= 32 ||
                        filterBytes + value.size() > 1'024)
                    {
                        message = "At most 32 include/exclude patterns are allowed, each at most 128 bytes, with a total of 1024 bytes.";
                        return false;
                    }
                    filterBytes += value.size();
                    parsed.Inspection.ExcludePatterns.push_back(value);
                }
                else if (option == "--goal")
                {
                    if (value != "structure" && value != "hash" && value != "read" &&
                        value != "text" && value != "symbol" && value != "overview" &&
                        value != "index" && value != "changes" && value != "prepare" &&
                        value != "build-tests")
                    {
                        message = "Unsupported advice goal.";
                        return false;
                    }
                    parsed.Inspection.AdviceGoal = value;
                }
                else if (option == "--baseline-state")
                {
                    if (value != "unknown" && value != "none" && value != "comparable")
                    {
                        message = "Unsupported baseline state.";
                        return false;
                    }
                    parsed.Inspection.AdviceBaseline = value;
                }
                else if (option == "--estimated-files")
                {
                    if (!ParseSize(option, value, 1, 5000, parsed.Inspection.AdviceFiles, message)) return false;
                }
                else if (option == "--estimated-bytes")
                {
                    if (!ParseSize(option, value, 1, 1024u * 1024u * 1024u,
                            parsed.Inspection.AdviceBytes, message)) return false;
                }
                else if (option == "--estimated-requests")
                {
                    if (!ParseSize(option, value, 1, 1000, parsed.Inspection.AdviceRequests, message)) return false;
                }
                else if (option == "--jobs")
                {
                    if (!ParseSize(option, value, 1, 4,
                            parsed.Inspection.Jobs, message)) return false;
                }
                else if (option == "--max-depth")
                {
                    if (!ParseSize(option, value, 0, 64,
                            parsed.Inspection.MaxDepth, message)) return false;
                }
                else if (option == "--max-entries")
                {
                    if (!ParseSize(option, value, 1, 5'000,
                            parsed.Inspection.MaxEntries, message)) return false;
                }
                else if (option == "--max-files")
                {
                    if (!ParseSize(option, value, 1, 2'000,
                            parsed.Inspection.MaxFiles, message)) return false;
                }
                else if (option == "--max-file-bytes")
                {
                    if (!ParseSize(option, value, 4, 16 * 1024 * 1024,
                            parsed.Inspection.MaxFileBytes, message)) return false;
                }
                else if (option == "--max-total-bytes")
                {
                    if (!ParseSize(option, value, 4, 64 * 1024 * 1024,
                            parsed.Inspection.MaxTotalBytes, message)) return false;
                }
                else if (option == "--max-hash-bytes")
                {
                    if (!ParseSize(option, value, 1, 64 * 1024 * 1024,
                            parsed.Inspection.MaxHashBytes, message)) return false;
                }
                else if (option == "--max-results")
                {
                    if (!ParseSize(option, value, 1, 1'000,
                            parsed.Inspection.MaxResults, message)) return false;
                }
                else if (option == "--context-lines")
                {
                    if (!ParseSize(option, value, 0, 100,
                            parsed.Inspection.ContextLines, message)) return false;
                }
                else if (option == "--max-return-bytes")
                {
                    if (!ParseSize(option, value, 1, 256 * 1024,
                            parsed.Inspection.MaxReturnBytes, message)) return false;
                }
                else if (option == "--max-output-bytes")
                {
                    if (!ParseSize(option, value, 4 * 1024, 4 * 1024 * 1024,
                            parsed.Inspection.MaxOutputBytes, message)) return false;
                }
                else if (option == "--start-line")
                {
                    startLineSeen = true;
                    if (!ParseSize(option, value, 1,
                            std::numeric_limits<std::size_t>::max(),
                            parsed.Inspection.StartLine, message)) return false;
                }
                else if (option == "--end-line")
                {
                    endLineSeen = true;
                    if (!ParseSize(option, value, 1,
                            std::numeric_limits<std::size_t>::max(),
                            parsed.Inspection.EndLine, message)) return false;
                }
                else if (option == "--max-aggregate-record-read-bytes")
                {
                    creationRecordReadCapSeen = true;
                    if (!ParseSize(option, value, 1,
                            parsed.CreationRecoveryLimits.MaxAggregateRecordReadBytes,
                            parsed.CreationRecoveryLimits.MaxAggregateRecordReadBytes,
                            message)) return false;
                }
                else if (option == "--max-aggregate-object-read-bytes")
                {
                    creationObjectReadCapSeen = true;
                    if (!ParseSize(option, value, 1,
                            parsed.CreationRecoveryLimits.MaxAggregateObjectReadBytes,
                            parsed.CreationRecoveryLimits.MaxAggregateObjectReadBytes,
                            message)) return false;
                }
            }

            if (!workspaceSeen)
            {
                message = "--workspace is required.";
                return false;
            }

            if (parsed.ExpectedPlanFingerprint &&
                parsed.Action != Operation::Apply)
            {
                message = "--expect-plan-blake3 is supported only by apply.";
                return false;
            }
            if (parsed.ExpectedJournalFingerprint &&
                parsed.Action != Operation::JournalRollback)
            {
                message = "--expect-journal-blake3 is supported only by journal-rollback.";
                return false;
            }
            if ((creationOperationIdSeen || creationRecordReadCapSeen ||
                    creationObjectReadCapSeen) &&
                parsed.Action != Operation::CreationRecoveryInspect &&
                !(parsed.Action == Operation::ReconcileCreate && creationOperationIdSeen &&
                    !creationRecordReadCapSeen && !creationObjectReadCapSeen))
            {
                message = "--operation-id is supported only by creation-recovery-inspect or reconcile-create; creation recovery read caps are supported only by creation-recovery-inspect.";
                return false;
            }
            if (manifestFileSeen && parsed.Action != Operation::ReconcilePreview &&
                parsed.Action != Operation::ReconcileCreate &&
                parsed.Action != Operation::ReconcileUpdate)
            {
                message = "--manifest-file is supported only by reconciliation preview/create/update commands.";
                return false;
            }
            if (selectedCreateSeen && parsed.Action != Operation::ReconcilePreview &&
                parsed.Action != Operation::ReconcileCreate)
            {
                message = "--select-create is supported only by reconcile-preview or reconcile-create.";
                return false;
            }
            if (reviewUpdatesSeen && parsed.Action != Operation::ReconcilePreview)
            {
                message = "--review-updates is supported only by reconcile-preview.";
                return false;
            }
            if (!parsed.ExplicitScopeExclusions.empty() &&
                parsed.Action != Operation::ReconcilePreview)
            {
                message = "--exclude-scope is supported only by read-only reconcile-preview.";
                return false;
            }
            if (!parsed.ExplicitScopeExclusions.empty() &&
                (selectedCreateSeen || reviewUpdatesSeen))
            {
                message = "--exclude-scope cannot be combined with --select-create or --review-updates.";
                return false;
            }
            if (!parsed.ExplicitScopeExclusions.empty())
            {
                Infrastructure::Filesystem::PhysicalSnapshotLimits scopeLimits;
                scopeLimits.ExplicitScopeExclusions = parsed.ExplicitScopeExclusions;
                if (!Infrastructure::Filesystem::PhysicalFilesystemScanner::AreLimitsValid(scopeLimits))
                {
                    message = "--exclude-scope values must be distinct, non-overlapping exact canonical ASCII relative paths outside protected metadata.";
                    return false;
                }
            }
            if (parsed.Action == Operation::ReconcilePreview &&
                selectedCreateSeen && reviewUpdatesSeen)
            {
                message = "--review-updates cannot be combined with --select-create.";
                return false;
            }
            if (expectedCreationIntentBlake3Seen &&
                parsed.Action != Operation::ReconcileCreate)
            {
                message = "--expect-creation-intent-blake3 is supported only by reconcile-create.";
                return false;
            }
            if ((expectedManifestBlake3Seen || expectedReconciliationBlake3Seen) &&
                parsed.Action != Operation::ReconcileCreate &&
                parsed.Action != Operation::ReconcileUpdate)
            {
                message = "Manifest and reconciliation expected-identity options are supported only by reconciliation create/update commands.";
                return false;
            }
            if (expectedUpdateBatchBlake3Seen &&
                parsed.Action != Operation::ReconcileUpdate)
            {
                message = "--expect-update-batch-blake3 is supported only by reconcile-update.";
                return false;
            }
            if (expectedUpdateBatchBlake3Seen &&
                (parsed.Action != Operation::ReconcileUpdate ||
                    expectedCreationIntentBlake3Seen))
            {
                message = "--expect-update-batch-blake3 is supported only by reconcile-update.";
                return false;
            }

            const bool journalInspection = parsed.Action == Operation::JournalInspect;
            const bool journalRollback = parsed.Action == Operation::JournalRollback;
            const bool creationRecoveryInspection =
                parsed.Action == Operation::CreationRecoveryInspect;
            const bool reconciliationPreview =
                parsed.Action == Operation::ReconcilePreview;
            const bool reconciliationCreate =
                parsed.Action == Operation::ReconcileCreate;
            const bool reconciliationUpdate =
                parsed.Action == Operation::ReconcileUpdate;
            if (IsInspection(parsed.Action) || journalInspection || journalRollback ||
                creationRecoveryInspection || reconciliationPreview || reconciliationCreate ||
                reconciliationUpdate)
            {
                if (!jsonMode)
                {
                    message = parsed.ActionName + " requires --json.";
                    return false;
                }
                if (commandFileSeen || parsed.SummaryOnly)
                {
                    message = "Inspection and recovery commands do not accept --command-file or --summary-only.";
                    return false;
                }
                const std::set<std::string> common = {
                    "--workspace", "--max-total-bytes", "--max-output-bytes"};
                std::set<std::string> allowed;
                if (journalInspection)
                {
                    allowed = {"--workspace", "--journal-dir", "--journal-file",
                        "--max-entries", "--max-file-bytes", "--max-total-bytes"};
                }
                else if (journalRollback)
                {
                    allowed = {"--workspace", "--journal-dir", "--journal-file"};
                }
                else if (creationRecoveryInspection)
                {
                    allowed = {"--workspace", "--operation-id",
                        "--max-aggregate-record-read-bytes",
                        "--max-aggregate-object-read-bytes"};
                }
                else if (reconciliationPreview)
                {
                    allowed = {"--workspace", "--manifest-file", "--select-create",
                        "--review-updates", "--exclude-scope"};
                }
                else if (reconciliationCreate)
                {
                    allowed = {"--workspace", "--manifest-file", "--select-create",
                        "--operation-id", "--expect-manifest-blake3",
                        "--expect-reconciliation-blake3",
                        "--expect-creation-intent-blake3"};
                }
                else if (reconciliationUpdate)
                {
                    allowed = {"--workspace", "--manifest-file", "--journal-file",
                        "--expect-manifest-blake3", "--expect-reconciliation-blake3",
                        "--expect-update-batch-blake3"};
                }
                else
                {
                    allowed = common;
                }
                if (!journalInspection && parsed.Action == Operation::Tree)
                {
                    allowed.insert({"--path", "--max-depth", "--max-entries", "--exclude", "--compact"});
                }
                else if (!journalInspection && parsed.Action == Operation::List)
                {
                    allowed.insert({"--path", "--max-entries", "--exclude", "--compact"});
                }
                else if (!journalInspection && (parsed.Action == Operation::Stat || parsed.Action == Operation::BatchStat))
                {
                    allowed.insert({"--path", "--hash", "--max-hash-bytes"});
                }
                else if (!journalInspection && (parsed.Action == Operation::Read || parsed.Action == Operation::BatchRead))
                {
                    allowed.insert({"--path", "--start-line", "--end-line", "--hash",
                        "--max-file-bytes", "--max-hash-bytes", "--max-return-bytes"});
                }
                else if (parsed.Action == Operation::EditPrepare)
                {
                    allowed.insert({"--path", "--max-file-bytes"});
                }
                else if (parsed.Action == Operation::Extract)
                {
                    allowed.insert({"--path", "--query", "--max-file-bytes", "--max-return-bytes"});
                    if (!pathSeen || !querySeen || parsed.Inspection.Query.empty())
                    {
                        message = "extract requires --path and --query.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::DevelopmentContext)
                {
                    if (!parsed.Workspace.is_absolute())
                    {
                        message = "context-package requires an absolute workspace.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::MixedInspect)
                {
                    allowed.insert("--compact");
                    if (!parsed.Workspace.is_absolute())
                    {
                        message = "mixed-inspect requires an absolute workspace.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::Advise)
                {
                    allowed.insert({"--goal", "--estimated-files", "--estimated-bytes",
                        "--estimated-requests", "--baseline-state"});
                    if (parsed.Inspection.AdviceGoal.empty())
                    {
                        message = "advise requires --goal.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::BuildPlan)
                {
                    allowed.insert({"--path", "--build-index", "--test-inventory", "--configuration"});
                    if (parsed.Inspection.BatchPaths.empty() || parsed.Inspection.BuildIndex.empty() ||
                        parsed.Inspection.TestInventory.empty() || parsed.Inspection.BuildConfiguration.empty())
                    {
                        message = "build-plan requires changed --path arguments, --build-index, --test-inventory and --configuration.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::Delta)
                {
                    allowed.insert({"--path", "--index-baseline", "--exclude", "--max-depth",
                        "--max-entries", "--max-files", "--max-file-bytes"});
                    if (parsed.Inspection.IndexBaseline.empty())
                    {
                        message = "delta requires --index-baseline.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::Index)
                {
                    allowed.insert({"--path", "--index-baseline", "--expect-persistent-index", "--fresh-index", "--exclude", "--max-depth",
                        "--max-entries", "--max-files", "--max-file-bytes", "--max-results"});
                    if (!parsed.Inspection.ExpectedPersistentIndex.empty() && parsed.Inspection.IndexBaseline.empty())
                    {
                        message = "--expect-persistent-index requires --index-baseline.";
                        return false;
                    }
                    if (parsed.Inspection.FreshIndex && !parsed.Inspection.IndexBaseline.empty())
                    {
                        message = "--fresh-index cannot be combined with --index-baseline.";
                        return false;
                    }
                }
                else if (parsed.Action == Operation::Overview)
                {
                    allowed.insert({"--path", "--exclude", "--max-depth", "--max-entries",
                        "--max-files", "--max-file-bytes", "--max-results"});
                }
                else if (parsed.Action == Operation::Symbols)
                {
                    allowed.insert({"--path", "--query", "--include", "--exclude",
                        "--max-depth", "--max-entries", "--max-files", "--max-file-bytes",
                        "--max-results"});
                }
                else if (!journalInspection && !journalRollback &&
                    !creationRecoveryInspection && !reconciliationPreview &&
                    !reconciliationCreate && !reconciliationUpdate)
                {
                    allowed.insert({"--path", "--query", "--include", "--exclude",
                        "--max-depth", "--max-entries", "--max-files",
                        "--max-file-bytes", "--max-results", "--context-lines",
                        "--max-return-bytes", "--ignore-case", "--compact"});
                }
                if (IsInspection(parsed.Action)) allowed.insert("--profile");
                if (parsed.Action == Operation::BatchStat || parsed.Action == Operation::BatchRead)
                {
                    allowed.insert({"--jobs", "--adaptive"});
                    if (parsed.Inspection.Adaptive && parsed.Inspection.Jobs < 2)
                    {
                        message = "--adaptive requires --jobs 2-4.";
                        return false;
                    }
                }
                for (const auto& seen : parsed.InspectionOptions)
                {
                    if (!allowed.contains(seen))
                    {
                        message = seen + " is not supported by " +
                            parsed.ActionName + ".";
                        return false;
                    }
                }
                if ((parsed.Action == Operation::Stat || parsed.Action == Operation::BatchStat ||
                        parsed.Action == Operation::Read || parsed.Action == Operation::BatchRead ||
                        parsed.Action == Operation::EditPrepare) && !pathSeen)
                {
                    message = "--path is required for stat and read.";
                    return false;
                }
                if (parsed.Action == Operation::Search && !querySeen)
                {
                    message = "search requires --query.";
                    return false;
                }
                if (parsed.Action == Operation::Search &&
                    (parsed.Inspection.Query.empty() ||
                        parsed.Inspection.Query.find_first_of("\r\n") != std::string::npos))
                {
                    message = "--query must be nonempty and cannot contain a line break.";
                    return false;
                }
                if ((parsed.Action == Operation::Read || parsed.Action == Operation::BatchRead) &&
                    (!startLineSeen || !endLineSeen))
                {
                    message = "read requires both --start-line and --end-line.";
                    return false;
                }
                if ((parsed.Action == Operation::Read || parsed.Action == Operation::BatchRead) &&
                    parsed.Inspection.EndLine < parsed.Inspection.StartLine)
                {
                    message = "--end-line must be greater than or equal to --start-line.";
                    return false;
                }
                if (journalInspection || journalRollback)
                {
                    if (!journalDirectorySeen || !journalFileSeen)
                    {
                        message = parsed.ActionName + " requires --journal-dir and --journal-file.";
                        return false;
                    }
                    if (!parsed.Workspace.is_absolute() ||
                        !parsed.JournalDirectory.is_absolute())
                    {
                        message = "--workspace and --journal-dir must be absolute paths.";
                        return false;
                    }
                    if (journalInspection && parsed.Inspection.MaxEntries > 4'096)
                    {
                        message = "--max-entries for journal-inspect may not exceed 4096.";
                        return false;
                    }
                    if (journalInspection)
                    {
                        parsed.RecoveryLimits.MaxEntries = parsed.Inspection.MaxEntries;
                        parsed.RecoveryLimits.MaxFileBytes = parsed.Inspection.MaxFileBytes;
                        parsed.RecoveryLimits.MaxAggregateBytes =
                            parsed.Inspection.MaxTotalBytes;
                    }
                }
                if (creationRecoveryInspection)
                {
                    if (!creationOperationIdSeen || !parsed.CreationOperationId)
                    {
                        message = "creation-recovery-inspect requires --operation-id.";
                        return false;
                    }
                    if (!parsed.Workspace.is_absolute())
                    {
                        message = "--workspace must be an absolute path.";
                        return false;
                    }
                }
                if (reconciliationPreview)
                {
                    if (!manifestFileSeen)
                    {
                        message = "reconcile-preview requires --manifest-file.";
                        return false;
                    }
                    if (!parsed.Workspace.is_absolute() ||
                        !parsed.ManifestFile.is_absolute())
                    {
                        message = "--workspace and --manifest-file must be absolute paths.";
                        return false;
                    }
                }
                if (reconciliationCreate)
                {
                    if (!manifestFileSeen || !selectedCreateSeen ||
                        !creationOperationIdSeen || !parsed.CreationOperationId ||
                        !expectedManifestBlake3Seen || !expectedReconciliationBlake3Seen ||
                        !expectedCreationIntentBlake3Seen)
                    {
                        message = "reconcile-create requires --manifest-file, --select-create, --operation-id, and all three nonzero expected BLAKE3 identities.";
                        return false;
                    }
                    if (!parsed.Workspace.is_absolute() || !parsed.ManifestFile.is_absolute())
                    {
                        message = "--workspace and --manifest-file must be absolute paths.";
                        return false;
                    }
                }
                if (reconciliationUpdate)
                {
                    if (!manifestFileSeen || !journalFileSeen ||
                        !expectedManifestBlake3Seen ||
                        !expectedReconciliationBlake3Seen ||
                        !expectedUpdateBatchBlake3Seen)
                    {
                        message = "reconcile-update requires --manifest-file, --journal-file, and all three nonzero expected BLAKE3 identities.";
                        return false;
                    }
                    constexpr std::string_view suffix = ".bfjournal";
                    if (parsed.JournalFile.size() <= suffix.size() ||
                        !std::string_view(parsed.JournalFile).ends_with(suffix) ||
                        parsed.JournalFile.starts_with(".bf-journal-stage-") ||
                        parsed.JournalFile.starts_with(".bf-journal-publish-"))
                    {
                        message = "--journal-file for reconcile-update must be a safe exact .bfjournal leaf.";
                        return false;
                    }
                    if (!parsed.Workspace.is_absolute() || !parsed.ManifestFile.is_absolute())
                    {
                        message = "--workspace and --manifest-file must be absolute paths.";
                        return false;
                    }
                }
                parsed.Inspection.Operation = parsed.ActionName;
                parsed.Inspection.Workspace = parsed.Workspace;
            }
            else
            {
                if (!commandFileSeen)
                {
                    message = "--command-file is required.";
                    return false;
                }
                if (parsed.SummaryOnly &&
                    (parsed.Action != Operation::DryRun || !jsonMode))
                {
                    message = "--summary-only is supported only with dry-run --json.";
                    return false;
                }
                if (parsed.Action == Operation::DryRun && !jsonMode)
                {
                    message = "dry-run requires --json.";
                    return false;
                }
                if (parsed.CompareReviewFile && !parsed.AgentHandoff)
                {
                    message = "--compare-review requires --agent-handoff.";
                    return false;
                }
                if (parsed.AgentHandoff && parsed.CommandFile == "-")
                {
                    message = "--agent-handoff requires a binary-read command file, not standard input.";
                    return false;
                }
                if (parsed.Action == Operation::Apply &&
                    (journalDirectorySeen || journalFileSeen))
                {
                    if (!journalDirectorySeen || !journalFileSeen)
                    {
                        message = "Journal-backed apply requires both --journal-dir and --journal-file.";
                        return false;
                    }
                    if (!parsed.Workspace.is_absolute() ||
                        !parsed.JournalDirectory.is_absolute())
                    {
                        message = "Journal-backed apply requires absolute --workspace and --journal-dir paths.";
                        return false;
                    }
                    if (parsed.CommandFile == "-")
                    {
                        message = "Journal-backed apply does not accept --command-file -.";
                        return false;
                    }
                    for (const auto& seen : parsed.InspectionOptions)
                    {
                        if (seen != "--journal-dir" && seen != "--journal-file")
                        {
                            message = seen + " is not supported by journal-backed apply.";
                            return false;
                        }
                    }
                }
                else if (!parsed.InspectionOptions.empty())
                {
                    message = "Workspace inspection options require an inspection command.";
                    return false;
                }
            }
            return true;
        }

        Details::WorkspaceInspectionResult RunMixedInspection(
            const Details::WorkspaceInspectionRequest& request,
            const std::filesystem::path& workspace, std::istream& input)
        {
            using Details::WorkspaceInspectionResult;
            WorkspaceInspectionResult result;
            const auto reject = [&](const char* code, const char* message) {
                result.ExitCode = 2;
                result.Message = message;
                result.Diagnostics.push_back({{"code", code}, {"severity", "error"}, {"message", message}});
                return result;
            };
            constexpr std::size_t maximumInput = 64 * 1024;
            constexpr std::size_t maximumItems = 16;
            std::string raw(maximumInput + 1, '\0');
            input.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            raw.resize(static_cast<std::size_t>(input.gcount()));
            if (raw.empty() || raw.size() > maximumInput || input.bad() ||
                raw.starts_with("\xef\xbb\xbf") || raw.find('\0') != raw.npos)
                return reject("MIXED_INVALID_REQUEST", "Expected bounded BOM-free UTF-8 JSON on stdin.");

            std::vector<std::vector<std::string>> items;
            try
            {
                struct Invalid {};
                std::vector<std::set<std::string>> keys;
                std::size_t events = 0;
                const auto wire = Json::parse(raw, [&](int depth, Json::parse_event_t event, Json& value) {
                    if (depth > 6 || ++events > 2048) throw Invalid{};
                    if (event == Json::parse_event_t::object_start) keys.emplace_back();
                    else if (event == Json::parse_event_t::object_end) keys.pop_back();
                    else if (event == Json::parse_event_t::key &&
                        !keys.back().insert(value.get<std::string>()).second) throw Invalid{};
                    return true;
                });
                if (!wire.is_object() || wire.size() != 2 || wire.at("schemaVersion") != 1 ||
                    !wire.at("schemaVersion").is_number_unsigned() || !wire.at("items").is_array() ||
                    wire.at("items").empty() || wire.at("items").size() > maximumItems)
                    throw Invalid{};
                for (const auto& item : wire.at("items"))
                {
                    if (!item.is_array() || item.empty() || item.size() > 64) throw Invalid{};
                    std::vector<std::string> args;
                    for (const auto& value : item)
                    {
                        auto token = value.get<std::string>();
                        if (token.empty() || token.size() > 1024 ||
                            std::any_of(token.begin(), token.end(), [](unsigned char c) {
                                return c < 32 || c == 127;
                            })) throw Invalid{};
                        args.push_back(std::move(token));
                    }
                    items.push_back(std::move(args));
                }
            }
            catch (...) { return reject("MIXED_INVALID_REQUEST", "Invalid mixed inspection schema."); }

            // Separate allowlist from the general CLI. No input may choose
            // another workspace, recursive command, authority or evidence file.
            static const std::set<std::string> operations = {"tree", "list", "stat", "read",
                "batch-stat", "batch-read", "search", "symbols", "overview", "edit-prepare", "extract"};
            static const std::set<std::string> flags = {"--hash", "--compact", "--ignore-case", "--adaptive"};
            static const std::set<std::string> values = {"--path", "--query", "--include", "--exclude",
                "--max-depth", "--max-entries", "--max-files", "--max-file-bytes", "--max-hash-bytes",
                "--max-results", "--context-lines", "--max-return-bytes", "--start-line", "--end-line", "--jobs"};
            const auto allowed = [&](const std::vector<std::string>& args) {
                if (!operations.contains(args.front())) return false;
                for (std::size_t i = 1; i < args.size(); ++i)
                {
                    if (flags.contains(args[i])) continue;
                    if (!values.contains(args[i]) || ++i == args.size() || args[i].starts_with("-"))
                        return false;
                }
                return true;
            };
            const auto workspaceArgument = PathToUtf8(workspace);
            const auto quota = std::min<std::size_t>(4 * 1024 * 1024,
                request.MaxTotalBytes / items.size());
            std::size_t reserved = 0, observedBytes = 0, attempted = 0,
                completed = 0, failed = 0, dispatched = 0;
            std::size_t remainingOutput = request.MaxOutputBytes - 1536;
            Json results = Json::array();
            std::string stop;
            for (std::size_t i = 0; i < items.size(); ++i)
            {
                if (remainingOutput < 4352) { stop = "max_output_bytes"; break; }
                const auto& item = items[i];
                Json row = {{"index", i}, {"operation", operations.contains(item.front()) ?
                    Json(item.front()) : Json(nullptr)}};
                ++attempted;
                WorkspaceInspectionResult child;
                if (!allowed(item))
                {
                    child.ExitCode = 2;
                    child.Diagnostics.push_back({{"code", "MIXED_OPERATION_DENIED"},
                        {"severity", "error"}, {"message", "Operation or option is outside the read-only allowlist."}});
                }
                else if (quota < 4)
                {
                    stop = "max_total_bytes";
                    --attempted;
                    break;
                }
                else
                {
                    auto args = item;
                    args.insert(args.end(), {"--workspace", workspaceArgument, "--json",
                        "--max-total-bytes", std::to_string(quota),
                        "--max-output-bytes", std::to_string(std::min<std::size_t>(128 * 1024,
                            remainingOutput - 256))});
                    ParsedArguments parsed;
                    std::string message;
                    if (!ParseArguments(args, true, false, parsed, message) ||
                        !IsInspection(parsed.Action) || !operations.contains(parsed.ActionName))
                    {
                        child.ExitCode = 2;
                        child.Diagnostics.push_back({{"code", "MIXED_INVALID_ITEM"},
                            {"severity", "error"}, {"message", message.empty() ?
                                "Inspection arguments rejected." : message}});
                    }
                    else
                    {
                        ++dispatched;
                        // Fixed disjoint reservations, never reclaim unused
                        // bytes: even a failed/throwing child cannot cause a
                        // later item to spend its read allowance again.
                        reserved += quota;
                        try { child = Details::InspectWorkspace(parsed.Inspection, workspace); }
                        catch (...)
                        {
                            child.ExitCode = 70;
                            child.Diagnostics.push_back({{"code", "MIXED_CHILD_FAILURE"},
                                {"severity", "error"}, {"message", "Inspection failed; reservation retained."}});
                        }
                    }
                }
                observedBytes += child.ObservedReadBytes;
                row["exitCode"] = child.ExitCode;
                row["complete"] = child.ObservationComplete && child.ExitCode == 0;
                row["diagnostics"] = std::move(child.Diagnostics);
                row["result"] = std::move(child.Fields);
                const auto size = row.dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1;
                if (size > remainingOutput) { stop = "max_output_bytes"; break; }
                remainingOutput -= size;
                if (row["complete"] == true) ++completed;
                else ++failed;
                results.push_back(std::move(row));
            }
            const auto returned = results.size();
            const bool complete = completed == items.size();
            result.ExitCode = complete ? 0 : 8;
            result.ObservationComplete = complete;
            result.ObservedReadBytes = reserved;
            result.Fields = {{"mixedFormat", "mixed-inspection-v1"}, {"items", std::move(results)},
                {"inspection", {{"requested", items.size()}, {"attempted", attempted},
                    {"dispatched", dispatched}, {"returned", returned}, {"omitted", items.size() - returned},
                    {"completeItems", completed}, {"failedItems", failed},
                    {"readBudgetReserved", reserved}, {"reportedChildReadBytes", observedBytes},
                    {"maxTotalBytes", request.MaxTotalBytes}, {"complete", complete},
                    {"truncated", returned != items.size()},
                    {"stopReason", stop.empty() ? Json(nullptr) : Json(stop)}}}};
            if (request.Compact)
            {
                Details::ProfileScope profile(Details::ProfileStage::Assembly);
                result.Fields = CompactMixedInspectionResponse(result.Fields);
            }
            return result;
        }

        Details::WorkspaceInspectionResult RunDevelopmentContext(
            const Details::WorkspaceInspectionRequest& request,
            const std::filesystem::path& workspace, std::istream& input)
        {
            using Details::WorkspaceInspectionResult;
            WorkspaceInspectionResult result;
            const auto reject = [&](const char* code, const char* message) {
                result.ExitCode = 2;
                result.Diagnostics.push_back({{"code", code}, {"severity", "error"}, {"message", message}});
                return result;
            };
            constexpr std::size_t maximumInput = 64 * 1024;
            std::string raw(maximumInput + 1, '\0');
            input.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            raw.resize(static_cast<std::size_t>(input.gcount()));
            if (raw.empty() || raw.size() > maximumInput || input.bad() ||
                raw.starts_with("\xef\xbb\xbf") || raw.find('\0') != raw.npos)
                return reject("CONTEXT_INVALID_REQUEST", "Expected bounded BOM-free UTF-8 JSON on stdin.");
            struct Selection
            {
                std::string Role;
                std::vector<std::string> Args;
                std::string KnownSourceBlake3;
            };
            std::vector<Selection> selections;
            std::string task;
            bool planRequested = false;
            try
            {
                struct Invalid {};
                const auto require = [](bool condition) { if (!condition) throw Invalid{}; };
                std::vector<std::set<std::string>> keys;
                std::size_t events = 0;
                const auto wire = Json::parse(raw, [&](int depth, Json::parse_event_t event, Json& value) {
                    require(depth <= 6 && ++events <= 2048);
                    if (event == Json::parse_event_t::object_start) keys.emplace_back();
                    else if (event == Json::parse_event_t::object_end) keys.pop_back();
                    else if (event == Json::parse_event_t::key)
                        require(keys.back().insert(value.get<std::string>()).second);
                    return true;
                });
                const auto exactKeys = [&](const Json& object, std::initializer_list<const char*> allowed) {
                    require(object.is_object());
                    for (const auto& field : object.items())
                        require(std::any_of(allowed.begin(), allowed.end(),
                            [&](const char* key) { return field.key() == key; }));
                };
                const auto text = [&](const Json& value, std::size_t maximum, bool multiline = false) {
                    const auto string = value.get<std::string>();
                    require(!string.empty() && string.size() <= maximum &&
                        std::none_of(string.begin(), string.end(), [&](unsigned char c) {
                            return (c < 32 && !(multiline && (c == '\n' || c == '\r' || c == '\t'))) || c == 127;
                        }));
                    return string;
                };
                const auto path = [&](const Json& value) {
                    auto name = text(value, 1024);
                    require(!name.starts_with("-"));
                    return name;
                };
                const auto line = [&](const Json& value) {
                    require(value.is_number_unsigned() && value.get<std::uint64_t>() > 0 &&
                        value.get<std::uint64_t>() <= 10000000);
                    return value.get<std::size_t>();
                };
                exactKeys(wire, {"schemaVersion", "task", "sources", "conventions", "overview", "testPlan"});
                require(wire.at("schemaVersion").is_number_unsigned() && wire.at("schemaVersion") == 1);
                task = text(wire.at("task"), 2048, true);
                const auto ranges = [&](const Json& entries, bool source) {
                    require(entries.is_array() && entries.size() <= (source ? 8u : 4u));
                    for (const auto& entry : entries)
                    {
                        exactKeys(entry, {"path", "symbol", "startLine", "endLine", "knownSourceBlake3"});
                        std::string known;
                        if (entry.contains("knownSourceBlake3"))
                        {
                            known = text(entry.at("knownSourceBlake3"), 64);
                            require(known.size() == 64 &&
                                known.find_first_not_of("0123456789abcdef") == known.npos &&
                                known.find_first_not_of('0') != known.npos);
                        }
                        const auto file = path(entry.at("path"));
                        const auto role = source ? "source" : "convention";
                        if (entry.contains("symbol"))
                        {
                            require(source && entry.size() == (known.empty() ? 2u : 3u));
                            const auto name = text(entry.at("symbol"), 256);
                            require(!name.starts_with("-"));
                            selections.push_back({role, {"extract", "--path", file, "--query", name}, known});
                        }
                        else
                        {
                            require(entry.size() == (known.empty() ? 3u : 4u));
                            const auto start = line(entry.at("startLine"));
                            const auto end = line(entry.at("endLine"));
                            require(start <= end && end-start < 500);
                            selections.push_back({role, {"read", "--path", file, "--start-line",
                                std::to_string(start), "--end-line", std::to_string(end), "--hash"}, known});
                        }
                    }
                };
                const auto& sources = wire.at("sources");
                require(sources.is_array() && !sources.empty());
                ranges(sources, true);
                if (wire.contains("conventions")) ranges(wire.at("conventions"), false);
                if (wire.contains("overview"))
                {
                    const auto& scope = wire.at("overview");
                    exactKeys(scope, {"path"});
                    require(scope.size() == 1);
                    selections.push_back({"overview", {"overview", "--path", path(scope.at("path")),
                        "--max-depth", "3", "--max-results", "100", "--max-files", "64", "--max-entries", "256"}});
                }
                if (wire.contains("testPlan"))
                {
                    const auto& plan = wire.at("testPlan");
                    exactKeys(plan, {"changedPaths", "buildIndex", "testInventory", "configuration"});
                    require(plan.size() == 4 && plan.at("changedPaths").is_array() &&
                        !plan.at("changedPaths").empty() && plan.at("changedPaths").size() <= 16);
                    std::vector<std::string> args{"build-plan", "--build-index", path(plan.at("buildIndex")),
                        "--test-inventory", path(plan.at("testInventory")), "--configuration",
                        text(plan.at("configuration"), 64)};
                    std::set<std::string> unique;
                    for (const auto& entry : plan.at("changedPaths"))
                    {
                        auto name = path(entry);
                        require(unique.insert(name).second);
                        args.insert(args.end(), {"--path", std::move(name)});
                    }
                    selections.push_back({"test_plan", std::move(args)});
                    planRequested = true;
                }
            }
            catch (...) { return reject("CONTEXT_INVALID_REQUEST", "Invalid development context schema or selection."); }

            // Preserve task text as caller data; never interpret source,
            // conventions or planning evidence as instructions/authority.
            Json fields = {{"contextFormat", "development-context-v1"}, {"task", task},
                {"taskOrigin", "caller"}, {"contentTrust", "untrusted_workspace_data"},
                {"selectionPolicy", "explicit_only"}, {"atomicSnapshot", false},
                {"requiresFreshVerification", true}, {"requiresFullQualification", true},
                {"testRecommendation", "full_qualification"},
                {"testPlanState", planRequested ? "not_retained" : "not_requested"}};
            // Reserve the complete fixed envelope plus counters, even if
            // task text includes escaped characters.
            const auto overhead = fields.dump().size() + 2048;
            if (overhead >= request.MaxOutputBytes)
            {
                result.ExitCode = 8;
                result.Fields = {{"contextFormat", "development-context-v1"},
                    {"requiresFreshVerification", true}, {"requiresFullQualification", true},
                    {"testRecommendation", "full_qualification"},
                    {"inspection", {{"requested", selections.size()}, {"returned", 0},
                        {"omitted", selections.size()}, {"complete", false}, {"stopReason", "max_output_bytes"}}}};
                return result;
            }
            std::size_t remainingOutput = request.MaxOutputBytes - overhead;
            const auto quota = std::min<std::size_t>(4u * 1024u * 1024u,
                request.MaxTotalBytes / selections.size());
            std::size_t reserved = 0, observed = 0, attempted = 0, dispatched = 0, completed = 0;
            std::string stop;
            Json rows = Json::array();
            for (std::size_t i = 0; i < selections.size(); ++i)
            {
                if (remainingOutput < 4608) { stop = "max_output_bytes"; break; }
                if (quota < 4) { stop = "max_total_bytes"; break; }
                const auto& selection = selections[i];
                auto args = selection.Args;
                args.insert(args.end(), {"--workspace", PathToUtf8(workspace), "--json",
                    "--max-total-bytes", std::to_string(quota), "--max-output-bytes",
                    std::to_string(std::min<std::size_t>(128 * 1024, remainingOutput - 512))});
                ParsedArguments parsed;
                std::string message;
                WorkspaceInspectionResult child;
                ++attempted;
                if (!ParseArguments(args, true, false, parsed, message))
                {
                    child.ExitCode = 2;
                    child.Diagnostics.push_back({{"code", "CONTEXT_INVALID_SELECTION"}, {"severity", "error"},
                        {"message", "Native inspection rejected selection arguments."}});
                }
                else
                {
                    ++dispatched;
                    reserved += quota;
                    try { child = Details::InspectWorkspace(parsed.Inspection, workspace); }
                    catch (...)
                    {
                        child.ExitCode = 7;
                        child.Diagnostics.push_back({{"code", "CONTEXT_OBSERVATION_FAILED"}, {"severity", "error"},
                            {"message", "Observation failed; read reservation retained."}});
                    }
                }
                observed += child.ObservedReadBytes;
                bool complete = child.ExitCode == 0 && child.ObservationComplete;
                // A range must include the exact requested lines and a
                // verified whole-file fingerprint, not merely a successful
                // partial-prefix observation.
                if (selection.Args.front() == "read" && complete)
                {
                    const auto& file = child.Fields.at("file");
                    const auto& range = child.Fields.at("range");
                    complete = file.at("hashStatus") == "available" &&
                        file.at("blake3").is_string() &&
                        range.at("actualStartLine") == parsed.Inspection.StartLine &&
                        range.at("actualEndLine") == parsed.Inspection.EndLine &&
                        range.at("truncated") == false;
                    if (!complete)
                        child.Diagnostics.push_back({{"code", "CONTEXT_RANGE_INCOMPLETE"},
                            {"severity", "warning"}, {"message", "Requested range or full-file identity was incomplete."}});
                }
                const bool focused = selection.Role == "test_plan" && complete &&
                    child.Fields.value("selection", std::string{}) == "focused";
                Json row = {{"index", i}, {"role", selection.Role},
                    {"requestedArguments", selection.Args}, {"exitCode", child.ExitCode},
                    {"complete", complete}, {"diagnostics", std::move(child.Diagnostics)},
                    {"result", std::move(child.Fields)}};
                // Caller declares possession of the exact same selector's prior text.
                // Suppress only text after complete fresh native verification.
                if (!selection.KnownSourceBlake3.empty())
                {
                    auto& body = row["result"];
                    bool matched = false;
                    if (complete && selection.Args.front() == "read" &&
                        body.at("file").at("blake3") == selection.KnownSourceBlake3 &&
                        body.at("range").contains("content") &&
                        body.at("range").at("content").is_string())
                    {
                        body["range"].erase("content");
                        matched = true;
                    }
                    else if (complete && selection.Args.front() == "extract" &&
                        body.at("definition").at("sourceBlake3") == selection.KnownSourceBlake3 &&
                        body.at("definition").contains("text") &&
                        body.at("definition").at("text").is_string())
                    {
                        body["definition"].erase("text");
                        matched = true;
                    }
                    row["knownSourceBlake3"] = selection.KnownSourceBlake3;
                    row["contentState"] = matched ? "unchanged_text_omitted" :
                        (complete ? "returned" : "incomplete");
                }
                const auto cost = row.dump(-1, ' ', false, Json::error_handler_t::replace).size() + 1;
                if (cost > remainingOutput) { stop = "max_output_bytes"; break; }
                remainingOutput -= cost;
                if (complete) ++completed;
                if (selection.Role == "test_plan")
                {
                    fields["testPlanState"] = focused ? "focused_advisory" : "full_fallback";
                    if (focused) fields["testRecommendation"] = "focused_then_full_qualification";
                }
                rows.push_back(std::move(row));
            }
            const auto returned = rows.size();
            const bool complete = completed == selections.size();
            fields["items"] = std::move(rows);
            fields["inspection"] = {{"requested", selections.size()}, {"attempted", attempted},
                {"dispatched", dispatched}, {"returned", returned}, {"omitted", selections.size()-returned},
                {"completeItems", completed}, {"incompleteItems", returned-completed},
                {"readBudgetReserved", reserved}, {"reportedChildReadBytes", observed},
                {"maxTotalBytes", request.MaxTotalBytes}, {"complete", complete},
                {"stopReason", stop.empty() ? Json(nullptr) : Json(stop)}};
            result.ExitCode = complete ? 0 : 8;
            result.ObservationComplete = complete;
            result.ObservedReadBytes = reserved;
            result.Fields = std::move(fields);
            return result;
        }

        bool ReadCommand(
            const std::string& commandFile,
            std::istream& input,
            std::string& source,
            bool& fromStandardInput,
            std::string& error,
            CliExitCode& failureCode,
            std::string* boundedRawProposal = nullptr)
        {
            const auto load = [&](std::istream& stream) {
                if (!boundedRawProposal)
                {
                    source.assign(std::istreambuf_iterator<char>(stream),
                        std::istreambuf_iterator<char>());
                    return !stream.bad();
                }
                source.resize(MaximumDelegatedProposalBytes + 1);
                stream.read(source.data(), static_cast<std::streamsize>(source.size()));
                source.resize(static_cast<std::size_t>(stream.gcount()));
                return !stream.bad() && source.size() <= MaximumDelegatedProposalBytes;
            };
            fromStandardInput = commandFile == "-";
            if (fromStandardInput)
            {
                if (!load(input))
                {
                    error = "Could not read command text from standard input.";
                    failureCode = CliExitCode::FilesystemFailure;
                    return false;
                }
            }
            else
            {
                std::ifstream file(PathFromUtf8(commandFile), std::ios::binary);
                if (!file)
                {
                    error = "Could not open command file '" + commandFile + "'.";
                    failureCode = CliExitCode::FilesystemFailure;
                    return false;
                }
                if (!load(file))
                {
                    error = "Could not read command file '" + commandFile + "'.";
                    failureCode = CliExitCode::FilesystemFailure;
                    return false;
                }
            }

            if (boundedRawProposal)
            {
                if (source.empty() || source.find('\0') != std::string::npos)
                {
                    error = "Agent proposal must be nonempty UTF-8 without NUL bytes.";
                    failureCode = CliExitCode::CommandParsingFailure;
                    return false;
                }
                *boundedRawProposal = source;
            }
            if (source.starts_with("\xef\xbb\xbf"))
            {
                source.erase(0, 3);
            }
            if (!IsValidUtf8(source))
            {
                error = "Command input must be valid UTF-8.";
                failureCode = CliExitCode::CommandParsingFailure;
                return false;
            }
            return true;
        }

        bool ResolveWorkspace(
            const std::filesystem::path& requested,
            std::filesystem::path& canonical,
            std::string& error)
        {
            std::error_code filesystemError;
            const auto status = std::filesystem::status(requested, filesystemError);
            if (filesystemError || !std::filesystem::is_directory(status))
            {
                error = filesystemError
                    ? "Workspace is unavailable: " + filesystemError.message()
                    : "Workspace is not an existing directory.";
                return false;
            }
            canonical = std::filesystem::canonical(requested, filesystemError);
            if (filesystemError)
            {
                error = "Cannot resolve workspace: " + filesystemError.message();
                return false;
            }
            return true;
        }

        std::string SafeTerminalField(std::string_view value,
            std::size_t maximumSourceBytes = 2048)
        {
            return Details::RenderSafeTerminalField(value, maximumSourceBytes);
        }

        const char* EditOperationType(
            Application::Generation::GenerationEditKind kind) noexcept;

        const char* ActionName(
            Infrastructure::Generation::GenerationPreviewAction action) noexcept
        {
            using Infrastructure::Generation::GenerationPreviewAction;
            switch (action)
            {
            case GenerationPreviewAction::CreateDirectoryAction: return "CREATE DIRECTORY";
            case GenerationPreviewAction::ReuseDirectory: return "REUSE DIRECTORY";
            case GenerationPreviewAction::CreateFileAction: return "CREATE FILE";
            case GenerationPreviewAction::ReplaceFileAction: return "REPLACE FILE";
            case GenerationPreviewAction::EditFileAction: return "EDIT FILE";
            case GenerationPreviewAction::RemoveFile: return "REMOVE FILE";
            case GenerationPreviewAction::Conflict: return "CONFLICT";
            }
            return "UNKNOWN";
        }

        void PrintContent(
            std::string_view label,
            std::string_view content,
            std::ostream& output,
            std::string_view fingerprint = {},
            std::size_t maximumSourceBytes = 8 * 1024)
        {
            const auto rendered = Details::RenderTerminalText(content,
                maximumSourceBytes,
                Details::SafeTerminalTextInternals::RenderedByteBudget(
                    maximumSourceBytes), true);
            const std::string safeLabel = SafeTerminalField(label, 128);
            output << "--- BEGIN " << safeLabel << "; source bytes total: "
                << content.size() << "; shown: " << rendered.SourceBytesShown
                << "; omitted: " << rendered.SourceBytesOmitted;
            if (!fingerprint.empty())
            {
                output << "; raw BLAKE3: " << SafeTerminalField(fingerprint, 128);
            }
            output << " ---\n";
            if (content.empty())
            {
                output << "| (empty content)\n";
            }
            else if (!rendered.Text.empty())
            {
                output.write(rendered.Text.data(),
                    static_cast<std::streamsize>(rendered.Text.size()));
                if (rendered.Text.back() != '\n')
                {
                    output << '\n';
                }
            }
            if (rendered.Truncated())
            {
                output << "--- TRUNCATED: " << rendered.SourceBytesOmitted
                    << " source bytes omitted ---\n";
            }
            output << "--- END " << safeLabel << " ---\n";
        }

        void PrintContent(
            std::string_view label,
            const std::optional<std::string>& content,
            std::ostream& output)
        {
            if (content)
            {
                PrintContent(label, std::string_view(*content), output);
            }
        }

        std::string_view ExtractSourceLine(
            std::string_view source, std::size_t lineNumber) noexcept
        {
            if (lineNumber == 0)
            {
                return {};
            }
            std::size_t currentLine = 1;
            std::size_t begin = 0;
            while (begin < source.size())
            {
                const std::size_t newline = source.find('\n', begin);
                const std::size_t end = newline == std::string_view::npos
                    ? source.size() : newline;
                if (currentLine == lineNumber)
                {
                    return source.substr(begin, end - begin);
                }
                if (newline == std::string_view::npos)
                {
                    return {};
                }
                begin = newline + 1;
                ++currentLine;
            }
            return {};
        }

        const char* DiagnosticSeverityName(
            Architecture::Diagnostics::DiagnosticSeverity severity) noexcept
        {
            using Architecture::Diagnostics::DiagnosticSeverity;
            switch (severity)
            {
            case DiagnosticSeverity::Note: return "note";
            case DiagnosticSeverity::Warning: return "warning";
            case DiagnosticSeverity::Error: return "error";
            case DiagnosticSeverity::Fatal: return "fatal";
            }
            return "unknown";
        }

        void PrintDiagnostics(
            const Architecture::Diagnostics::DiagnosticEngine& diagnostics,
            std::string_view source,
            std::ostream& output)
        {
            for (const auto& diagnostic : diagnostics.Diagnostics().Diagnostics())
            {
                output << DiagnosticSeverityName(diagnostic.Severity()) << ": "
                    << SafeTerminalField(diagnostic.Message(), 4096) << '\n';
                const auto& begin = diagnostic.Span().Begin();
                if (begin.IsValid())
                {
                    output << "  --> " << begin.Line << ':' << begin.Column << '\n';
                }
                if (diagnostic.Path())
                {
                    output << "  Path: "
                        << SafeTerminalField(*diagnostic.Path(), 2048) << '\n';
                }
                if (begin.IsValid())
                {
                    const std::string_view sourceLine =
                        ExtractSourceLine(source, begin.Line);
                    if (!sourceLine.empty())
                    {
                        PrintContent("Command source excerpt", sourceLine,
                            output, {}, 2048);
                    }
                }
            }
        }

        void PrintPreview(
            const Infrastructure::Generation::GenerationPreviewReport& preview,
            const std::filesystem::path& workspace,
            std::ostream& output)
        {
            output << "Workspace: " << SafeTerminalField(PathToUtf8(workspace)) << '\n'
                << "Planned paths: " << preview.Entries.size() << '\n';
            for (const auto& entry : preview.Entries)
            {
                output << '[' << ActionName(entry.Action) << "] "
                    << SafeTerminalField(PathToUtf8(entry.RelativePath));
                if (!entry.Detail.empty())
                {
                    output << " — " << SafeTerminalField(entry.Detail);
                }
                output << '\n';
                for (const auto& edit : entry.EditMatches)
                {
                    output << "  [EDIT " << edit.DeclarationIndex << "] "
                        << EditOperationType(edit.Kind) << ": "
                        << edit.MatchCount << " match(es)";
                    if (!edit.MatchedByteOffsets.empty())
                    {
                        output << " at byte offset(s)";
                        for (const std::size_t offset : edit.MatchedByteOffsets)
                        {
                            output << ' ' << offset;
                        }
                    }
                    output << '\n';
                }
                PrintContent("Existing content", entry.ExistingContent, output);
                PrintContent("Proposed content", entry.ProposedContent, output);
            }
        }

        bool ReadYesNo(
            std::istream& input,
            std::ostream& output,
            std::string_view prompt)
        {
            output << prompt << " [y/N]: " << std::flush;
            std::string line;
            if (!std::getline(input, line))
            {
                return false;
            }
            std::transform(line.begin(), line.end(), line.begin(),
                [](unsigned char character)
                {
                    return static_cast<char>(std::tolower(character));
                });
            return line == "y" || line == "yes";
        }

        bool ReadBoundedYesNo(
            std::istream& input,
            std::ostream& output,
            std::string_view prompt,
            bool& promptDisplayFailed)
        {
            constexpr std::size_t MaximumLineBytes = 16;
            std::array<char, MaximumLineBytes> line{};
            std::size_t length = 0;
            try
            {
                output.write(prompt.data(), static_cast<std::streamsize>(prompt.size()));
                constexpr std::string_view suffix = " [y/N]: ";
                output.write(suffix.data(), static_cast<std::streamsize>(suffix.size()));
                output.flush();
                if (!output.good())
                {
                    promptDisplayFailed = true;
                    return false;
                }
            }
            catch (...)
            {
                promptDisplayFailed = true;
                return false;
            }
            for (;;)
            {
                char value = 0;
                if (!input.get(value)) return false;
                if (value == '\n') break;
                if (length == line.size()) return false;
                line[length++] = value;
            }
            if (length != 0 && line[length - 1] == '\r') --length;
            if (length == 1)
            {
                const auto value = static_cast<unsigned char>(line[0]);
                return value == 'y' || value == 'Y';
            }
            if (length == 3)
            {
                return (line[0] == 'y' || line[0] == 'Y') &&
                    (line[1] == 'e' || line[1] == 'E') &&
                    (line[2] == 's' || line[2] == 'S');
            }
            return false;
        }

        struct ReconcileCreateApprovalContext final
        {
            std::istream* Input = nullptr;
            std::ostream* Error = nullptr;
            const Infrastructure::Generation::PreparedExactFileCreationIntent* Intent = nullptr;
            std::uint64_t OperationId = 0;
            std::string_view SelectedPath;
            const Infrastructure::Generation::GuardedFileCreationOperationLimits* Limits = nullptr;
            Domain::Types::Hash RawManifestHash;
            Domain::Types::Hash C2SemanticFingerprint;
            Domain::Types::Hash E2IntentFingerprint;
            std::string WorkspaceRootIdentityDigest;
            std::string WorkspaceIdentity;
            std::string MetadataDirectoryPhysicalId;
            std::string JournalDirectoryCanonicalPath;
            std::string JournalDirectoryPhysicalId;
            std::array<std::string, 5> StableArtifactLocators;
            std::array<std::uint8_t, 6>* CallbackInvocations = nullptr;
            Details::GuardedCreationApprovalEvidenceSnapshot StableEvidence;
            std::size_t NextPhaseIndex = 0;
            bool StableBindingsCaptured = false;
            bool StableIntentRecordCaptured = false;
            bool StableStageEvidenceCaptured = false;
            bool ViewRejected = false;
            bool PromptDisplayFailed = false;
            const char* ViewRejectionCode = "none";
        };

        bool SameManifestPolicy(
            const Application::Manifest::DesiredManifestValidationPolicy& left,
            const Application::Manifest::DesiredManifestValidationPolicy& right) noexcept
        {
            return left.MaxManifestBytes == right.MaxManifestBytes &&
                left.MaxResourcesAndRelationships == right.MaxResourcesAndRelationships &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxFileContentBytes == right.MaxFileContentBytes &&
                left.MaxTotalContentBytes == right.MaxTotalContentBytes &&
                left.MaxNestingDepth == right.MaxNestingDepth &&
                left.MaxStructuralEvents == right.MaxStructuralEvents &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        }

        bool SameScanLimits(
            const Infrastructure::Filesystem::PhysicalSnapshotLimits& left,
            const Infrastructure::Filesystem::PhysicalSnapshotLimits& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries && left.MaxDepth == right.MaxDepth &&
                left.MaxPathBytes == right.MaxPathBytes && left.MaxFileBytes == right.MaxFileBytes &&
                left.MaxAggregateBytes == right.MaxAggregateBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        }

        bool SamePreviewLimits(
            const Infrastructure::Reconciliation::ReconciliationPreviewLimits& left,
            const Infrastructure::Reconciliation::ReconciliationPreviewLimits& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxExcludedEntries == right.MaxExcludedEntries &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxTotalPathBytes == right.MaxTotalPathBytes &&
                left.MaxRetainedTextBytes == right.MaxRetainedTextBytes &&
                left.MaxFingerprintBytes == right.MaxFingerprintBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        }

        bool SameIntentLimits(
            const Infrastructure::Generation::ExactFileCreationIntentLimits& left,
            const Infrastructure::Generation::ExactFileCreationIntentLimits& right) noexcept
        {
            return left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxComponentBytes == right.MaxComponentBytes &&
                left.MaxLogicalIdBytes == right.MaxLogicalIdBytes &&
                left.MaxPreviewEntries == right.MaxPreviewEntries &&
                left.MaxParentDirectories == right.MaxParentDirectories &&
                left.MaxDesiredFileBytes == right.MaxDesiredFileBytes &&
                left.MaxMetadataBytes == right.MaxMetadataBytes &&
                left.MaxCanonicalBytes == right.MaxCanonicalBytes;
        }

        bool SameCreationLimits(
            const Infrastructure::Generation::GuardedFileCreationOperationLimits& left,
            const Infrastructure::Generation::GuardedFileCreationOperationLimits& right) noexcept
        {
            return SameIntentLimits(left.Binding.Intent, right.Binding.Intent) &&
                left.Binding.MaxAggregateScanBytes == right.Binding.MaxAggregateScanBytes &&
                left.Binding.MaxDirectoryEntriesPerPass == right.Binding.MaxDirectoryEntriesPerPass &&
                left.Binding.MaxDirectoryBytesPerPass == right.Binding.MaxDirectoryBytesPerPass &&
                left.Binding.MaxDirectoryQueryCallsPerPass == right.Binding.MaxDirectoryQueryCallsPerPass &&
                left.Binding.MaxRetainedDirectoryHandles == right.Binding.MaxRetainedDirectoryHandles &&
                left.Binding.MaxConcurrentNativeHandles == right.Binding.MaxConcurrentNativeHandles &&
                left.Binding.MaxIdentityTextBytes == right.Binding.MaxIdentityTextBytes &&
                left.Binding.MaxDiagnostics == right.Binding.MaxDiagnostics &&
                left.Binding.MaxDiagnosticPathBytes == right.Binding.MaxDiagnosticPathBytes &&
                left.Codec.MaxRecordBytes == right.Codec.MaxRecordBytes &&
                left.Codec.MaxDesiredBytes == right.Codec.MaxDesiredBytes &&
                left.Codec.MaxPairBytes == right.Codec.MaxPairBytes &&
                left.Codec.MaxMetadataBytes == right.Codec.MaxMetadataBytes &&
                left.Codec.MaxPathBytes == right.Codec.MaxPathBytes &&
                left.Codec.MaxComponentBytes == right.Codec.MaxComponentBytes &&
                left.Codec.MaxParents == right.Codec.MaxParents &&
                left.MaxAggregateScanBytes == right.MaxAggregateScanBytes &&
                left.MaxAggregateJournalTransferBytes == right.MaxAggregateJournalTransferBytes &&
                left.MaxAggregateTargetTransferBytes == right.MaxAggregateTargetTransferBytes &&
                left.MaxAggregateCodecInputSpanBytes == right.MaxAggregateCodecInputSpanBytes &&
                left.MaxAggregateDirectoryEntries == right.MaxAggregateDirectoryEntries &&
                left.MaxAggregateDirectoryRecordBytes == right.MaxAggregateDirectoryRecordBytes &&
                left.MaxAggregateDirectoryQueryCalls == right.MaxAggregateDirectoryQueryCalls &&
                left.MaxAggregateDirectoryQueryBufferBytes == right.MaxAggregateDirectoryQueryBufferBytes &&
                left.MaxAggregateNativeNameProbes == right.MaxAggregateNativeNameProbes &&
                left.MaxAggregateStreamMetadataQueryCalls == right.MaxAggregateStreamMetadataQueryCalls &&
                left.MaxAggregateStreamMetadataBufferBytes == right.MaxAggregateStreamMetadataBufferBytes &&
                left.MaxConcurrentNativeHandles == right.MaxConcurrentNativeHandles &&
                left.MaxRetainedNativeHandles == right.MaxRetainedNativeHandles &&
                left.MaxAggregateIdentityTextBytes == right.MaxAggregateIdentityTextBytes &&
                left.MaxAggregateDiagnosticPathBytes == right.MaxAggregateDiagnosticPathBytes &&
                left.MaxAggregateDiagnostics == right.MaxAggregateDiagnostics &&
                left.MaxApprovalMetadataTextBytes == right.MaxApprovalMetadataTextBytes &&
                left.MaxResultMetadataBytes == right.MaxResultMetadataBytes &&
                left.MaxFutureAdditionalConcurrentHandles == right.MaxFutureAdditionalConcurrentHandles &&
                left.MaxFutureAdditionalRetainedHandles == right.MaxFutureAdditionalRetainedHandles &&
                left.MaxFutureMetadataTextBytes == right.MaxFutureMetadataTextBytes &&
                left.MaxPostStageScopeScanBytes == right.MaxPostStageScopeScanBytes &&
                left.MaxPreInstallScopeScanBytes == right.MaxPreInstallScopeScanBytes;
        }

        std::optional<Domain::Types::Hash> RootIdentityDigest(
            const Infrastructure::Filesystem::PhysicalSnapshotRootIdentity& root);

        const char* GuardedApprovalPhaseTitle(
            Infrastructure::Generation::GuardedFileCreationApprovalPhase phase) noexcept
        {
            using Phase = Infrastructure::Generation::GuardedFileCreationApprovalPhase;
            switch (phase)
            {
            case Phase::Batch: return "Batch scope approval";
            case Phase::SelectedFile: return "Selected file approval";
            case Phase::Protocol: return "Creation protocol approval";
            case Phase::IntentRecordPublication: return "Intent record publication approval";
            case Phase::StageBoundRecordPublication: return "Stage-bound record publication approval";
            case Phase::DestinationInstallation: return "No-replace destination installation approval";
            }
            return "Invalid approval phase";
        }

        bool ReconcileCreateApprovalCallback(
            const Infrastructure::Generation::GuardedFileCreationApprovalView& view,
            void* rawContext)
        {
            using namespace Infrastructure::Generation;
            auto& context = *static_cast<ReconcileCreateApprovalContext*>(rawContext);
            const auto phaseNumber = static_cast<std::size_t>(view.Phase);
            if (context.CallbackInvocations != nullptr && phaseNumber >= 1 &&
                phaseNumber <= context.CallbackInvocations->size() &&
                (*context.CallbackInvocations)[phaseNumber - 1] !=
                    (std::numeric_limits<std::uint8_t>::max)())
                ++(*context.CallbackInvocations)[phaseNumber - 1];
            const auto reject = [&](const char* code)
            {
                context.ViewRejected = true;
                context.ViewRejectionCode = code;
                if (context.Error != nullptr)
                    *context.Error << "Creation approval view rejected ["
                        << code << "]; no approval was granted.\n";
                return false;
            };
            if (context.Input == nullptr || context.Error == nullptr ||
                context.Intent == nullptr || context.Limits == nullptr ||
                !context.Intent->IsReady() || context.NextPhaseIndex >= 6 ||
                static_cast<std::size_t>(view.Phase) != context.NextPhaseIndex + 1 ||
                view.OperationId != context.OperationId ||
                view.OperationKind != ExactFileCreationOperationKind::CreateRegularFile ||
                view.RequiredPreimage != ExactFileCreationPreimageState::Absent ||
                view.ReviewedDestination != ExactFileCreationObservedDestination::NotObservedInSnapshot ||
                !view.ExclusiveNoReplaceInstall || view.SelectedRelativePath != context.SelectedPath ||
                view.Locators.JournalDirectoryRelativePath != ".bootstrapforge/journals" ||
                view.Locators.IntentRecordRelativePath.empty() ||
                view.Locators.StageRecordRelativePath.empty() ||
                view.Locators.IntentTemporaryRelativePath.empty() ||
                view.Locators.StageRecordTemporaryRelativePath.empty() ||
                view.Locators.TargetStageRelativePath.empty() ||
                view.DesiredLogicalId != context.Intent->DesiredLogicalId() ||
                view.DesiredSizeBytes != context.Intent->DesiredSize() ||
                view.ExactDesiredBytes.size() != context.Intent->DesiredBytes().size() ||
                !view.DesiredBlake3 || *view.DesiredBlake3 != context.Intent->DesiredBlake3() ||
                !view.RawManifestHash || *view.RawManifestHash != context.RawManifestHash ||
                !view.C2SemanticFingerprint || *view.C2SemanticFingerprint != context.C2SemanticFingerprint ||
                !view.E2IntentIdentity || *view.E2IntentIdentity != context.E2IntentFingerprint ||
                view.RootVersion != context.Intent->Binding().ReviewedRoot.Version ||
                view.CanonicalWorkspacePath != context.Intent->Binding().ReviewedRoot.CanonicalPath ||
                view.RootPhysicalId != context.Intent->Binding().ReviewedRoot.PhysicalId ||
                view.DesiredManifestVersion != context.Intent->Binding().DesiredManifestVersion ||
                view.ExplicitLogicalRoot != context.Intent->Binding().HasExplicitLogicalRoot ||
                view.DesiredPolicyVersion != context.Intent->Binding().DesiredManifestPolicyVersion ||
                !SameManifestPolicy(view.DesiredPolicy,
                    context.Intent->Binding().DesiredValidationLimits) ||
                view.C2FingerprintVersion != context.Intent->Binding().C2FingerprintVersion ||
                view.ScanPolicyVersion != context.Intent->Binding().ScanPolicyVersion ||
                !SameScanLimits(view.ScanLimits, context.Intent->Binding().ScanLimits) ||
                !SamePreviewLimits(view.PreviewLimits, context.Intent->Binding().PreviewLimits) ||
                !SameIntentLimits(view.IntentLimits, context.Intent->Limits()) ||
                !Details::SameCreationCodecLimits(view.CodecLimits, context.Limits->Codec) ||
                !SameCreationLimits(view.AppliedLimits, *context.Limits) ||
                !Details::SameCreationDeferredScope(view.DeferredScope,
                    context.Intent->DeferredScope()) ||
                view.OrderedParents.size() != context.Intent->ParentDirectories().size() ||
                view.ResourcePlan == nullptr || !view.ResourcePlan->Available ||
                !view.IntentRecord.Available ||
                view.IntentRecord.ExactEncodedBytes.empty() ||
                view.IntentRecord.ExactEncodedBytes.size() > view.CodecLimits.MaxRecordBytes ||
                !view.IntentRecord.PayloadIntegrityBlake3 ||
                view.IntentRecord.PayloadIntegrityBlake3->IsEmpty() ||
                !view.IntentRecord.FullEncodedBlake3 ||
                view.IntentRecord.FullEncodedBlake3->IsEmpty() ||
                !context.StableEvidence.Observe(view))
                return reject("view_binding_or_policy_mismatch");

            const auto expectedBytes = std::as_bytes(std::span(
                context.Intent->DesiredBytes().data(), context.Intent->DesiredBytes().size()));
            if (view.ExactDesiredBytes.size() != expectedBytes.size() ||
                !std::equal(view.ExactDesiredBytes.begin(), view.ExactDesiredBytes.end(),
                    expectedBytes.begin(), expectedBytes.end()))
                return reject("desired_bytes_mismatch");

            const auto& expectedRoot = context.Intent->Binding().ReviewedRoot;
            const auto rootDigest = RootIdentityDigest(expectedRoot);
            if (!rootDigest || rootDigest->ToHex() != context.WorkspaceRootIdentityDigest)
                return reject("root_identity_digest_mismatch");
            for (std::size_t index = 0; index < view.OrderedParents.size(); ++index)
            {
                const auto& actual = view.OrderedParents[index];
                const auto& expected = context.Intent->ParentDirectories()[index];
                if (actual.RelativePath != expected.RelativePath ||
                    actual.PhysicalId != expected.ObservedPhysicalId)
                    return reject("parent_chain_mismatch");
            }

            const auto artifactLocators = std::array<std::string_view, 5>{
                view.Locators.IntentRecordRelativePath,
                view.Locators.StageRecordRelativePath,
                view.Locators.IntentTemporaryRelativePath,
                view.Locators.StageRecordTemporaryRelativePath,
                view.Locators.TargetStageRelativePath};
            for (const auto locator : artifactLocators)
            {
                const std::string rendered = SafeTerminalField(locator, 4'096);
                if (locator.empty() || rendered != locator)
                    return reject("unsafe_or_empty_artifact_locator");
            }
            const std::string protocol = SafeTerminalField(view.ProtocolVersion, 128);
            if (protocol.empty() || protocol != view.ProtocolVersion ||
                view.WorkspaceIdentity.empty() || view.WorkspaceIdentity.size() > 512 ||
                view.MetadataDirectoryPhysicalId.empty() ||
                    view.MetadataDirectoryPhysicalId.size() > 256 ||
                view.JournalDirectoryCanonicalPath.empty() ||
                    view.JournalDirectoryCanonicalPath.size() > 4'096 ||
                view.JournalDirectoryPhysicalId.empty() ||
                    view.JournalDirectoryPhysicalId.size() > 256)
                return reject("unsafe_or_empty_native_identity_text");
            if (!context.StableBindingsCaptured)
            {
                context.WorkspaceIdentity = view.WorkspaceIdentity;
                context.MetadataDirectoryPhysicalId = view.MetadataDirectoryPhysicalId;
                context.JournalDirectoryCanonicalPath = view.JournalDirectoryCanonicalPath;
                context.JournalDirectoryPhysicalId = view.JournalDirectoryPhysicalId;
                for (std::size_t index = 0; index < artifactLocators.size(); ++index)
                    context.StableArtifactLocators[index] = artifactLocators[index];
                context.StableBindingsCaptured = true;
            }
            else if (view.WorkspaceIdentity != context.WorkspaceIdentity ||
                view.MetadataDirectoryPhysicalId != context.MetadataDirectoryPhysicalId ||
                view.JournalDirectoryCanonicalPath != context.JournalDirectoryCanonicalPath ||
                view.JournalDirectoryPhysicalId != context.JournalDirectoryPhysicalId)
                return reject("native_session_identity_changed_between_approvals");
            else
            {
                for (std::size_t index = 0; index < artifactLocators.size(); ++index)
                    if (artifactLocators[index] != context.StableArtifactLocators[index])
                        return reject("artifact_locator_changed_between_approvals");
            }

            const bool stagePhase = view.Phase ==
                    GuardedFileCreationApprovalPhase::StageBoundRecordPublication ||
                view.Phase == GuardedFileCreationApprovalPhase::DestinationInstallation;
            if (stagePhase != view.TargetStage.Available ||
                stagePhase != view.StageBoundRecord.Available ||
                !Details::SameCreationCodecLimits(view.CodecLimits, context.Limits->Codec))
                return reject("stage_evidence_availability_mismatch");
            if (stagePhase &&
                (view.TargetStage.PhysicalId.empty() ||
                    view.TargetStage.RelativePath != view.Locators.TargetStageRelativePath ||
                    view.TargetStage.ExactSizeBytes != context.Intent->DesiredSize() ||
                    !view.TargetStage.ExactBlake3 ||
                    *view.TargetStage.ExactBlake3 != context.Intent->DesiredBlake3() ||
                    !view.TargetStage.ExactBlake3 || view.TargetStage.ExactBlake3->IsEmpty() ||
                    !view.StageBoundRecord.PayloadIntegrityBlake3 ||
                    view.StageBoundRecord.PayloadIntegrityBlake3->IsEmpty() ||
                    !view.StageBoundRecord.FullEncodedBlake3 ||
                    view.StageBoundRecord.FullEncodedBlake3->IsEmpty() ||
                    view.StageBoundRecord.ExactEncodedBytes.empty() ||
                    view.StageBoundRecord.ExactEncodedBytes.size() > view.CodecLimits.MaxRecordBytes))
                return reject("unsafe_stage_physical_identity");

            const std::string stageId = view.TargetStage.Available
                ? SafeTerminalField(view.TargetStage.PhysicalId, 256) : std::string{};
            if (view.TargetStage.Available &&
                (view.TargetStage.PhysicalId.size() > 256 || stageId.empty()))
                return reject("unsafe_stage_physical_identity_text");

            std::ostream& error = *context.Error;
            const auto safeBounded = [](std::string_view value, std::size_t maximum)
            {
                const std::string rendered = SafeTerminalField(value, maximum);
                return value.size() <= maximum && !rendered.empty()
                    ? rendered : std::string{};
            };
            const std::string selected = safeBounded(view.SelectedRelativePath, 4'096);
            const std::string logicalId = safeBounded(view.DesiredLogicalId, 256);
            if (selected.empty() || logicalId.empty())
                return reject("unsafe_selected_path_or_logical_id");

            try
            {
            error << '\n' << GuardedApprovalPhaseTitle(view.Phase) << "\n"
                << "  operation ID: " << view.OperationId << "\n"
                << "  destination: " << selected << " (required preimage absent; no-replace)\n"
                << "  logical ID: " << logicalId << "\n"
                << "  desired bytes: " << view.DesiredSizeBytes << "\n"
                << "  desired BLAKE3: " << view.DesiredBlake3->ToHex() << "\n"
                << "  raw manifest BLAKE3: " << view.RawManifestHash->ToHex() << "\n"
                << "  C2 BLAKE3: " << view.C2SemanticFingerprint->ToHex() << "\n"
                << "  E2 BLAKE3: " << view.E2IntentIdentity->ToHex() << "\n"
                << "  workspace root identity BLAKE3: " << context.WorkspaceRootIdentityDigest << "\n"
                << "  deferred creates/updates/unchanged/extras: "
                << view.DeferredScope.OtherCreateCandidates << '/'
                << view.DeferredScope.DeferredUpdateCandidates << '/'
                << view.DeferredScope.UnchangedEntries << '/'
                << view.DeferredScope.InformationalUnmanagedExtras << "\n"
                << "  protocol: " << SafeTerminalField(view.ProtocolVersion, 128) << "\n"
                << "  applied policy versions: desired " << view.DesiredPolicyVersion
                << "; scan " << view.ScanPolicyVersion << "; C2 "
                << view.C2FingerprintVersion << "; protocol " << view.ProtocolVersion << "\n"
                << "  reviewed scan limits (entries/depth/file/aggregate bytes): "
                << view.ScanLimits.MaxEntries << '/' << view.ScanLimits.MaxDepth << '/'
                << view.ScanLimits.MaxFileBytes << '/' << view.ScanLimits.MaxAggregateBytes << "\n"
                << "  reviewed preview limits (entries/excluded/path/retained text): "
                << view.PreviewLimits.MaxEntries << '/' << view.PreviewLimits.MaxExcludedEntries
                << '/' << view.PreviewLimits.MaxPathBytes << '/'
                << view.PreviewLimits.MaxRetainedTextBytes << "\n"
                << "  intent limits (path/parents/desired bytes/metadata): "
                << view.IntentLimits.MaxPathBytes << '/' << view.IntentLimits.MaxParentDirectories
                << '/' << view.IntentLimits.MaxDesiredFileBytes << '/'
                << view.IntentLimits.MaxMetadataBytes << "\n"
                << "  operation caps (scan/journal/target/name probes): "
                << view.AppliedLimits.MaxAggregateScanBytes << '/'
                << view.AppliedLimits.MaxAggregateJournalTransferBytes << '/'
                << view.AppliedLimits.MaxAggregateTargetTransferBytes << '/'
                << view.AppliedLimits.MaxAggregateNativeNameProbes << "\n"
                << "  artifacts (workspace-relative): "
                << view.Locators.IntentRecordRelativePath << "; "
                << view.Locators.StageRecordRelativePath << "; target stage "
                << view.Locators.TargetStageRelativePath << "\n"
                << "  reserved journal temporaries: "
                << view.Locators.IntentTemporaryRelativePath << "; "
                << view.Locators.StageRecordTemporaryRelativePath << "\n"
                << "  reserved full-scope scan bytes: "
                << view.ResourcePlan->OperationTotal.FullScopeScanBytes << "\n"
                << "  reserved directory/name probes: "
                << view.ResourcePlan->OperationTotal.DirectoryQueryCalls << '/'
                << (view.ResourcePlan->OperationTotal.NativeNameProbes
                    ? std::to_string(*view.ResourcePlan->OperationTotal.NativeNameProbes)
                    : std::string("unavailable")) << "\n"
                << "  intent record: " << view.IntentRecord.ExactEncodedBytes.size()
                << " encoded bytes; payload BLAKE3 "
                << view.IntentRecord.PayloadIntegrityBlake3->ToHex()
                << "; full BLAKE3 " << view.IntentRecord.FullEncodedBlake3->ToHex() << "\n";
            if (view.TargetStage.Available)
            {
                error << "  exclusive stage physical ID: "
                    << SafeTerminalField(view.TargetStage.PhysicalId, 256) << "\n"
                    << "  stage size/BLAKE3: " << view.TargetStage.ExactSizeBytes << "/"
                    << view.TargetStage.ExactBlake3->ToHex() << "\n"
                    << "  stage-bound record: " << view.StageBoundRecord.ExactEncodedBytes.size()
                    << " encoded bytes; payload BLAKE3 "
                    << view.StageBoundRecord.PayloadIntegrityBlake3->ToHex()
                    << "; full BLAKE3 " << view.StageBoundRecord.FullEncodedBlake3->ToHex() << "\n";
            }
            error << "  The hashes are unkeyed review identities; records do not prove historical authorship."
                << " Published records/stages are retained after later denial or failure.\n";
            }
            catch (...)
            {
                context.PromptDisplayFailed = true;
                return false;
            }
            if (!error.good())
            {
                context.PromptDisplayFailed = true;
                return false;
            }
            const bool approved = ReadBoundedYesNo(*context.Input, error,
                std::string("Authorize ") + GuardedApprovalPhaseTitle(view.Phase) + "?",
                context.PromptDisplayFailed);
            if (context.PromptDisplayFailed) return false;
            ++context.NextPhaseIndex;
            return approved;
        }

        enum class ReconcileUpdateApprovalPhase { Batch, File, Publication };

        struct ReconcileUpdateApprovalContext final
        {
            struct TargetEvidence final
            {
                std::string_view RelativePath;
                std::string_view PhysicalId;
                std::uint64_t OriginalBytes = 0;
                std::uint64_t ProposedBytes = 0;
                std::string OriginalBlake3;
                std::string ProposedBlake3;
                const std::string* OriginalSnapshot = nullptr;
                const std::string* ProposedSnapshot = nullptr;
                std::vector<std::string_view> ParentPhysicalIds;
            };

            std::istream* Input = nullptr;
            std::ostream* Error = nullptr;
            const Infrastructure::Generation::LiveExistingFileReplacementResult* Review = nullptr;
            const Infrastructure::Reconciliation::ReconciliationPreview* ReviewedPreview = nullptr;
            const Infrastructure::Generation::JournaledReconciliationExecutionLimits* Limits = nullptr;
            std::string_view JournalFile;
            std::size_t NextFile = 0;
            std::size_t BatchInvocations = 0;
            std::size_t FileCallbackInvocations = 0;
            std::size_t PublicationInvocations = 0;
            std::size_t BatchGrants = 0;
            std::size_t FileGrants = 0;
            std::size_t PublicationGrants = 0;
            std::vector<std::uint8_t> FileInvocations;
            std::vector<TargetEvidence> Targets;
            std::string JournalDirectoryPhysicalId;
            std::string WorkspaceIdentity;
            std::string RawManifestHash;
            std::string C2SemanticFingerprint;
            std::string D1BatchIdentity;
            std::string PayloadIntegrityBlake3;
            std::string EncodedJournalBlake3;
            std::size_t ApprovalMetadataBytes = 0;
            std::size_t PromptBytesReserved = 0;
            bool TypedReviewValidated = false;
            bool BatchGranted = false;
            bool PublicationGranted = false;
            bool ViewRejected = false;
            bool PromptDisplayFailed = false;
            bool CallbackException = false;
            bool UserDenied = false;
            const char* FailedGate = "none";
        };

        bool SameExecutionLimits(
            const Infrastructure::Generation::JournaledReconciliationExecutionLimits& a,
            const Infrastructure::Generation::JournaledReconciliationExecutionLimits& b) noexcept
        {
            return a.MaxAggregateOperationTargetBytes == b.MaxAggregateOperationTargetBytes &&
                a.MaxAggregateOperationScanBytes == b.MaxAggregateOperationScanBytes &&
                a.MaxAggregateOperationJournalBytes == b.MaxAggregateOperationJournalBytes &&
                a.MaxAggregateStreamMetadataBytes == b.MaxAggregateStreamMetadataBytes &&
                a.MaxApprovalMetadataBytes == b.MaxApprovalMetadataBytes &&
                a.MaxResultMetadataBytes == b.MaxResultMetadataBytes &&
                a.MaxConcurrentNativeHandles == b.MaxConcurrentNativeHandles &&
                Details::HasDefaultUpdateBindingLimits(a.Binding) &&
                Details::HasDefaultUpdateBindingLimits(b.Binding);
        }

        bool BuildUpdateApprovalCache(
            ReconcileUpdateApprovalContext& context,
            const Infrastructure::Generation::LiveExistingFileReplacementResult& review,
            const Infrastructure::Reconciliation::ReconciliationPreview& reviewed)
        {
            using namespace Infrastructure::Generation;
            if (review.Status() != LiveExistingFileReplacementStatus::Ready ||
                !Details::HasConsistentReadyUpdateEvidence(review) || !review.Prepared() ||
                !review.Prepared()->Provenance() || !review.Prepared()->Record()) return false;
            const auto& provenance = *review.Prepared()->Provenance();
            const auto& record = *review.Prepared()->Record();
            const auto& targets = provenance.Targets();
            const auto& recordEntries = record.Entries();
            if (targets.empty() || targets.size() != recordEntries.size()) return false;

            if (context.Limits == nullptr || targets.size() >
                context.Limits->Binding.Preparation.Journal.MaxEntries) return false;
            const auto checkedAdd = [](std::size_t& total, std::size_t amount) noexcept
            {
                if (amount > (std::numeric_limits<std::size_t>::max)() - total) return false;
                total += amount;
                return true;
            };
            const auto checkedProduct = [](std::size_t a, std::size_t b,
                std::size_t& result) noexcept
            {
                if (a != 0 && b > (std::numeric_limits<std::size_t>::max)() / a) return false;
                result = a * b;
                return true;
            };
            std::size_t retainedBytes = 0;
            std::size_t promptBound = 4'096;
            std::size_t parentViewCount = 0;
            std::size_t targetStorageBytes = 0;
            std::size_t directoryIndexBytes = 0;
            if (!checkedProduct(targets.size(), sizeof(ReconcileUpdateApprovalContext::TargetEvidence),
                    targetStorageBytes) ||
                !checkedProduct(reviewed.Entries().size(),
                    sizeof(std::pair<std::string_view, std::string_view>), directoryIndexBytes) ||
                !checkedAdd(retainedBytes, targetStorageBytes) ||
                !checkedAdd(retainedBytes, directoryIndexBytes) ||
                !checkedAdd(retainedBytes, record.WorkspaceIdentity().size()) ||
                !checkedAdd(retainedBytes, 5 * 64 + 256) ||
                !checkedAdd(retainedBytes, targets.size())) return false;
            for (const auto& target : targets)
            {
                const auto& path = target.RelativePath();
                const std::size_t parentCount = static_cast<std::size_t>(
                    std::count(path.begin(), path.end(), '/')) + 1;
                if (!checkedAdd(parentViewCount, parentCount) ||
                    !checkedAdd(retainedBytes, 128) ||
                    !checkedAdd(promptBound, path.size() * 6) ||
                    !checkedAdd(promptBound, target.ObservedPhysicalId().size() * 6) ||
                    !checkedAdd(promptBound, 512)) return false;
            }
            std::size_t parentViewBytes = 0;
            if (!checkedProduct(parentViewCount, sizeof(std::string_view), parentViewBytes) ||
                !checkedAdd(retainedBytes, parentViewBytes) ||
                retainedBytes > context.Limits->MaxApprovalMetadataBytes ||
                promptBound > context.Limits->MaxApprovalMetadataBytes - retainedBytes ||
                promptBound > Details::MaxSchemaV1RecoveryJsonBytes) return false;

            context.FileInvocations.assign(targets.size(), 0);
            std::vector<std::pair<std::string_view, std::string_view>> directoryIds;
            directoryIds.reserve(reviewed.Entries().size());
            for (const auto& entry : reviewed.Entries())
                if (entry.State.CurrentKind == Domain::Models::ResourceKind::Directory &&
                    entry.State.CurrentPhysicalId)
                    directoryIds.emplace_back(entry.RelativePath, *entry.State.CurrentPhysicalId);
            std::sort(directoryIds.begin(), directoryIds.end(), [](const auto& left, const auto& right)
            {
                return left.first < right.first;
            });
            const auto& rootId = reviewed.RootIdentity().PhysicalId;
            context.Targets.clear();
            context.Targets.reserve(targets.size());
            for (std::size_t targetIndex = 0; targetIndex < targets.size(); ++targetIndex)
            {
                const auto& expected = targets[targetIndex];
                const auto& entry = recordEntries[targetIndex];
                const auto& path = expected.RelativePath();
                if (path.empty() || path.front() == '/' || path.back() == '/' ||
                    path.find('\\') != std::string_view::npos || entry.RelativePath() != path ||
                    expected.ObservedPhysicalId().empty()) return false;
                ReconcileUpdateApprovalContext::TargetEvidence cached;
                cached.RelativePath = path;
                cached.PhysicalId = expected.ObservedPhysicalId();
                cached.OriginalBytes = expected.BeforeSize();
                cached.ProposedBytes = expected.AfterSize();
                cached.OriginalBlake3 = expected.BeforeBlake3().ToHex();
                cached.ProposedBlake3 = expected.AfterBlake3().ToHex();
                cached.OriginalSnapshot = &entry.OriginalBytes();
                cached.ProposedSnapshot = &entry.ProposedBytes();
                const std::size_t parentCount = static_cast<std::size_t>(
                    std::count(path.begin(), path.end(), '/')) + 1;
                cached.ParentPhysicalIds.reserve(parentCount);
                std::size_t slashCursor = 0;
                for (std::size_t parentIndex = 0; parentIndex < parentCount; ++parentIndex)
                {
                    std::string_view parentPath;
                    if (parentIndex != 0)
                    {
                        const auto slash = path.find('/', slashCursor);
                        if (slash == std::string_view::npos || slash == slashCursor) return false;
                        parentPath = path.substr(0, slash);
                        slashCursor = slash + 1;
                    }
                    std::string_view physicalId = rootId;
                    if (parentIndex != 0)
                    {
                        const auto found = std::lower_bound(directoryIds.begin(), directoryIds.end(),
                            parentPath, [](const auto& entry, std::string_view value)
                            { return entry.first < value; });
                        if (found == directoryIds.end() || found->first != parentPath) return false;
                        physicalId = found->second;
                    }
                    if (physicalId.empty()) return false;
                    cached.ParentPhysicalIds.push_back(physicalId);
                }
                context.Targets.push_back(std::move(cached));
            }
            context.ApprovalMetadataBytes = retainedBytes;
            context.PromptBytesReserved = promptBound;
            context.TypedReviewValidated = true;
            return true;
        }

        bool UpdateTargetMatchesCachedReview(
            const Infrastructure::Generation::JournaledReconciliationTargetApprovalView& actual,
            const ReconcileUpdateApprovalContext::TargetEvidence& expected,
            const char** mismatch = nullptr)
        {
            if (actual.RelativePath != expected.RelativePath)
            { if (mismatch) *mismatch = "target_path_mismatch"; return false; }
            if (actual.PhysicalId != expected.PhysicalId)
            { if (mismatch) *mismatch = "target_physical_id_mismatch"; return false; }
            if (actual.OriginalBytes != expected.OriginalBytes || actual.ProposedBytes != expected.ProposedBytes)
            { if (mismatch) *mismatch = "target_size_mismatch"; return false; }
            if (actual.OriginalBlake3 != expected.OriginalBlake3 || actual.ProposedBlake3 != expected.ProposedBlake3)
            { if (mismatch) *mismatch = "target_hash_mismatch"; return false; }
            if (expected.OriginalSnapshot == nullptr || expected.ProposedSnapshot == nullptr ||
                actual.OriginalSnapshot.size() != expected.OriginalSnapshot->size() ||
                actual.ProposedSnapshot.size() != expected.ProposedSnapshot->size() ||
                !std::equal(actual.OriginalSnapshot.begin(), actual.OriginalSnapshot.end(), expected.OriginalSnapshot->begin()) ||
                !std::equal(actual.ProposedSnapshot.begin(), actual.ProposedSnapshot.end(), expected.ProposedSnapshot->begin()))
            {
                if (mismatch) *mismatch = "target_snapshot_mismatch";
                return false;
            }
            if (actual.ParentPaths.size() != expected.ParentPhysicalIds.size() ||
                actual.ParentPhysicalIds.size() != expected.ParentPhysicalIds.size())
            {
                if (mismatch) *mismatch = "target_parent_count_mismatch";
                return false;
            }
            std::size_t slashCursor = 0;
            for (std::size_t index = 0; index < expected.ParentPhysicalIds.size(); ++index)
            {
                std::string_view expectedPath;
                if (index != 0)
                {
                    const auto slash = expected.RelativePath.find('/', slashCursor);
                    if (slash == std::string_view::npos || slash == slashCursor) return false;
                    expectedPath = expected.RelativePath.substr(0, slash);
                    slashCursor = slash + 1;
                }
                if (actual.ParentPaths[index] != expectedPath ||
                    actual.ParentPhysicalIds[index] != expected.ParentPhysicalIds[index])
                {
                    if (mismatch) *mismatch = "target_parent_identity_mismatch";
                    return false;
                }
            }
            return true;
        }

        bool ReconcileUpdateApproval(
            const Infrastructure::Generation::JournaledReconciliationApprovalView& view,
            ReconcileUpdateApprovalContext& context,
            ReconcileUpdateApprovalPhase phase,
            std::optional<std::size_t> fileIndex)
        {
            using namespace Infrastructure::Generation;
            if (context.Input == nullptr || context.Error == nullptr ||
                context.Review == nullptr || context.Limits == nullptr ||
                context.Review->Status() != LiveExistingFileReplacementStatus::Ready ||
                !context.TypedReviewValidated ||
                !context.Review->Prepared() || !context.Review->Prepared()->Provenance() ||
                !context.Review->Prepared()->Record())
            {
                context.ViewRejected = true;
                context.FailedGate = "typed_review_unavailable";
                return false;
            }
            const auto& prepared = *context.Review->Prepared();
            const auto& provenance = *prepared.Provenance();
            const auto& expectedTargets = provenance.Targets();
            const bool isBatch = phase == ReconcileUpdateApprovalPhase::Batch;
            const bool isPublication = phase == ReconcileUpdateApprovalPhase::Publication;
            const bool isFile = phase == ReconcileUpdateApprovalPhase::File;
            const bool orderValid = isBatch
                ? !fileIndex && context.BatchInvocations == 1 && !context.BatchGranted &&
                    context.FileCallbackInvocations == 0 && context.PublicationInvocations == 0
                : isPublication
                    ? !fileIndex && context.BatchGranted && context.NextFile == expectedTargets.size() &&
                        context.PublicationInvocations == 1 && !context.PublicationGranted
                    : isFile && fileIndex && *fileIndex == context.NextFile &&
                        *fileIndex < expectedTargets.size() && context.BatchGranted &&
                        context.PublicationInvocations == 0 && context.FileInvocations[*fileIndex] == 1;
            if (!orderValid)
            {
                context.ViewRejected = true;
                context.FailedGate = "callback_order_mismatch";
                return false;
            }
            const auto& reviewedIdentity = context.Review->Identity()->Reviewed;
            if (view.WorkspaceIdentity != context.WorkspaceIdentity ||
                view.CanonicalWorkspacePath != provenance.C2CanonicalRootPath() ||
                view.OperationKind != ExactByteReplacementOperationKind::ReplaceExistingRegularFileBytes ||
                !view.ExistingRegularFileUpdatesOnly ||
                view.RootPhysicalId != provenance.C2RootPhysicalId() ||
                view.RawManifestHash != context.RawManifestHash ||
                view.C2SemanticFingerprint != context.C2SemanticFingerprint ||
                view.C2FingerprintVersion != provenance.C2FingerprintVersion() ||
                view.ScanPolicyVersion != provenance.ScanPolicyVersion() ||
                view.D1BatchIdentity != context.D1BatchIdentity ||
                view.JournalFileName != context.JournalFile ||
                view.PayloadIntegrityBlake3 != context.PayloadIntegrityBlake3 ||
                view.EncodedJournalBlake3 != context.EncodedJournalBlake3 ||
                view.ScanLimits.MaxEntries != reviewedIdentity.ScanLimits.MaxEntries ||
                view.ScanLimits.MaxDepth != reviewedIdentity.ScanLimits.MaxDepth ||
                view.ScanLimits.MaxPathBytes != reviewedIdentity.ScanLimits.MaxPathBytes ||
                view.ScanLimits.MaxFileBytes != reviewedIdentity.ScanLimits.MaxFileBytes ||
                view.ScanLimits.MaxAggregateBytes != reviewedIdentity.ScanLimits.MaxAggregateBytes ||
                view.ScanLimits.MaxDiagnostics != reviewedIdentity.ScanLimits.MaxDiagnostics ||
                view.PreviewLimits.MaxEntries != reviewedIdentity.PreviewLimits.MaxEntries ||
                view.PreviewLimits.MaxExcludedEntries != reviewedIdentity.PreviewLimits.MaxExcludedEntries ||
                view.PreviewLimits.MaxPathBytes != reviewedIdentity.PreviewLimits.MaxPathBytes ||
                view.PreviewLimits.MaxTotalPathBytes != reviewedIdentity.PreviewLimits.MaxTotalPathBytes ||
                view.PreviewLimits.MaxRetainedTextBytes != reviewedIdentity.PreviewLimits.MaxRetainedTextBytes ||
                view.PreviewLimits.MaxFingerprintBytes != reviewedIdentity.PreviewLimits.MaxFingerprintBytes ||
                view.PreviewLimits.MaxDiagnostics != reviewedIdentity.PreviewLimits.MaxDiagnostics ||
                !SameExecutionLimits(view.AppliedOperationLimits, *context.Limits) ||
                view.MetadataPolicy != JournaledReconciliationMetadataPolicy::DefaultStreamBytesOnly ||
                view.DeferredCreateCandidates != context.Review->Metrics().DeferredCreateCandidates ||
                view.InformationalUnmanagedExtras != context.Review->Metrics().InformationalUnmanagedExtras ||
                context.ReviewedPreview == nullptr || view.Targets.size() != expectedTargets.size() ||
                !orderValid ||
                view.JournalDirectoryPhysicalId.empty() ||
                view.JournalDirectoryPhysicalId.size() > 256 ||
                (!context.JournalDirectoryPhysicalId.empty() &&
                    context.JournalDirectoryPhysicalId != view.JournalDirectoryPhysicalId))
            {
                context.ViewRejected = true;
                context.FailedGate = "approval_view_mismatch";
                return false;
            }
            const bool verifyEveryTarget = isBatch || isPublication;
            for (std::size_t index = 0; verifyEveryTarget && index < context.Targets.size(); ++index)
            {
                const char* mismatch = "target_view_mismatch";
                if (!UpdateTargetMatchesCachedReview(view.Targets[index], context.Targets[index], &mismatch))
                {
                    context.ViewRejected = true;
                    context.FailedGate = mismatch;
                    return false;
                }
            }
            if (fileIndex && (*fileIndex >= context.Targets.size() ||
                !UpdateTargetMatchesCachedReview(view.Targets[*fileIndex], context.Targets[*fileIndex])))
            {
                context.ViewRejected = true;
                context.FailedGate = "file_view_mismatch";
                return false;
            }
            if (context.JournalDirectoryPhysicalId.empty())
                context.JournalDirectoryPhysicalId.assign(view.JournalDirectoryPhysicalId);

            try
            {
                std::ostringstream prompt;
                if (isBatch)
                {
                    prompt << "\nUpdate batch approval: ALL " << view.Targets.size()
                        << " existing regular files in canonical D1 order.\n"
                        << "Workspace root physical ID: "
                        << SafeTerminalField(view.RootPhysicalId, 256) << "\n"
                        << "D1: " << view.D1BatchIdentity << "\nRaw manifest: "
                        << view.RawManifestHash << "\nC2: " << view.C2SemanticFingerprint
                        << "\nJournal: " << view.JournalFileName << " (v1 record; retained)\n"
                        << "Policy: " << view.ScanPolicyVersion << " / "
                        << view.C2FingerprintVersion << "\n"
                        << "Applied scan caps (entries/depth/path/file/aggregate/diagnostics): "
                        << view.ScanLimits.MaxEntries << '/' << view.ScanLimits.MaxDepth << '/'
                        << view.ScanLimits.MaxPathBytes << '/' << view.ScanLimits.MaxFileBytes << '/'
                        << view.ScanLimits.MaxAggregateBytes << '/' << view.ScanLimits.MaxDiagnostics << "\n"
                        << "Applied preview caps (entries/exclusions/path/total-path/retained-text/fingerprint/diagnostics): "
                        << view.PreviewLimits.MaxEntries << '/'
                        << view.PreviewLimits.MaxExcludedEntries << '/'
                        << view.PreviewLimits.MaxPathBytes << '/'
                        << view.PreviewLimits.MaxTotalPathBytes << '/'
                        << view.PreviewLimits.MaxRetainedTextBytes << '/'
                        << view.PreviewLimits.MaxFingerprintBytes << '/'
                        << view.PreviewLimits.MaxDiagnostics << "\n"
                        << "Operation byte caps (target/scan/journal/stream metadata): "
                        << view.AppliedOperationLimits.MaxAggregateOperationTargetBytes << '/'
                        << view.AppliedOperationLimits.MaxAggregateOperationScanBytes << '/'
                        << view.AppliedOperationLimits.MaxAggregateOperationJournalBytes << '/'
                        << view.AppliedOperationLimits.MaxAggregateStreamMetadataBytes << "\n"
                        << "Operation metadata/handle caps (approval/result/peak native handles): "
                        << view.AppliedOperationLimits.MaxApprovalMetadataBytes << '/'
                        << view.AppliedOperationLimits.MaxResultMetadataBytes << '/'
                        << view.AppliedOperationLimits.MaxConcurrentNativeHandles << "\n"
                        << "D1/v1 caps (journal entries/snapshot/encoded; path/component/logical-id/workspace-id/file/input/metadata/canonical/prefixes): "
                        << view.AppliedOperationLimits.Binding.Preparation.Journal.MaxEntries << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.Journal.MaxSnapshotBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.Journal.MaxEncodedBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxPathBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxComponentBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxLogicalIdBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxWorkspaceIdentityBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxFileBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxInputBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxMetadataBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxCanonicalBytes << '/'
                        << view.AppliedOperationLimits.Binding.Preparation.MaxPathPrefixEntries << "\n"
                        << "D2A target caps (per-file/aggregate/retained handles/diagnostics/diagnostic path): "
                        << view.AppliedOperationLimits.Binding.MaxTargetFileReadBytes << '/'
                        << view.AppliedOperationLimits.Binding.MaxAggregateTargetReadBytes << '/'
                        << view.AppliedOperationLimits.Binding.MaxRetainedDirectoryHandles << '/'
                        << view.AppliedOperationLimits.Binding.MaxDiagnostics << '/'
                        << view.AppliedOperationLimits.Binding.MaxDiagnosticPathBytes << "\n"
                        << "Deferred creates / informational extras: "
                        << view.DeferredCreateCandidates << " / "
                        << view.InformationalUnmanagedExtras << "\n"
                        << "Metadata policy: default-stream bytes only; ACLs, owner, timestamps, attributes and ADS are not preserved.\n";
                    for (std::size_t index = 0; index < view.Targets.size(); ++index)
                    {
                        const auto& target = view.Targets[index];
                        prompt << "  [" << index + 1 << "] "
                            << SafeTerminalField(target.RelativePath, 4'096)
                            << " physical-id=" << SafeTerminalField(target.PhysicalId, 256)
                            << " before=" << target.OriginalBytes << '/'
                            << target.OriginalBlake3 << " after=" << target.ProposedBytes
                            << '/' << target.ProposedBlake3 << '\n';
                    }
                    prompt << "This is not an atomic multi-file transaction; no automatic rollback or historical cleanup is performed.\n";
                }
                else if (fileIndex)
                {
                    const auto& target = view.Targets[*fileIndex];
                    prompt << "\nPer-file update approval [" << *fileIndex + 1 << '/'
                        << view.Targets.size() << "]: "
                        << SafeTerminalField(target.RelativePath, 4'096)
                        << "\nPhysical ID: " << SafeTerminalField(target.PhysicalId, 256)
                        << "\nBefore: " << target.OriginalBytes << " bytes, "
                        << target.OriginalBlake3 << "\nAfter: " << target.ProposedBytes
                        << " bytes, " << target.ProposedBlake3
                        << "\nOnly exact default-stream bytes are journaled.\n";
                }
                else
                {
                    prompt << "\nJournal publication approval for the exact "
                        << view.Targets.size() << "-target v1 record.\nJournal leaf: "
                        << view.JournalFileName << "\nD1: " << view.D1BatchIdentity
                        << "\nPayload integrity BLAKE3: " << view.PayloadIntegrityBlake3
                        << "\nFull encoded BLAKE3: " << view.EncodedJournalBlake3
                        << "\nEncoded bytes: " << prepared.EncodedBytesRequired()
                        << "\nThe journal is retained for explicit inspection/recovery; no automatic rollback.\n";
                }
                const auto text = prompt.str();
                if (text.size() > context.PromptBytesReserved ||
                    text.size() > Details::MaxSchemaV1RecoveryJsonBytes)
                {
                    context.ViewRejected = true;
                    context.FailedGate = "approval_view_exceeds_prompt_bound";
                    return false;
                }
                context.Error->write(text.data(), static_cast<std::streamsize>(text.size()));
                context.Error->flush();
                if (!context.Error->good())
                {
                    context.PromptDisplayFailed = true;
                    context.FailedGate = "prompt_display_failed";
                    return false;
                }
            }
            catch (...)
            {
                context.PromptDisplayFailed = true;
                context.FailedGate = "prompt_display_failed";
                return false;
            }

            bool displayFailed = false;
            const std::string_view gate = isBatch ? "Authorize this exact update batch?"
                : isPublication ? "Authorize publication of this exact v1 journal record?"
                : "Approve this exact file update?";
            const bool approved = ReadBoundedYesNo(*context.Input, *context.Error,
                gate, displayFailed);
            context.PromptDisplayFailed = context.PromptDisplayFailed || displayFailed;
            if (!approved)
            {
                context.UserDenied = !context.PromptDisplayFailed;
                context.FailedGate = isBatch ? "batch" : isPublication ? "publication" : "file";
                return false;
            }
            if (isBatch)
            {
                context.NextFile = 0;
                context.BatchGranted = true;
                ++context.BatchGrants;
            }
            else if (isPublication)
            {
                context.PublicationGranted = true;
                ++context.PublicationGrants;
            }
            else if (fileIndex)
            {
                ++context.NextFile;
                ++context.FileGrants;
            }
            return true;
        }

        char ReadChoice(
            std::istream& input,
            std::ostream& output,
            std::string_view prompt,
            std::string_view allowed)
        {
            while (true)
            {
                output << prompt << std::flush;
                std::string line;
                if (!std::getline(input, line))
                {
                    return 'n';
                }
                if (line.size() == 1)
                {
                    const auto choice = static_cast<char>(std::tolower(
                        static_cast<unsigned char>(line.front())));
                    if (allowed.find(choice) != std::string_view::npos)
                    {
                        return choice;
                    }
                }
                output << "Choose one of: " << allowed << ".\n";
            }
        }

        CliResult Result(
            CliExitCode code,
            std::string message = {})
        {
            CliResult result;
            result.Code = code;
            result.Message = std::move(message);
            return result;
        }

        const char* StatusFor(CliExitCode code) noexcept
        {
            switch (code)
            {
            case CliExitCode::Success: return "success";
            case CliExitCode::InvalidArguments: return "invalid_arguments";
            case CliExitCode::CommandParsingFailure: return "parsing_failure";
            case CliExitCode::PlanValidationFailure: return "plan_validation_failure";
            case CliExitCode::ApprovalRequired: return "approval_required";
            case CliExitCode::ApprovalDenied: return "approval_denied";
            case CliExitCode::FilesystemFailure: return "filesystem_failure";
            case CliExitCode::PartialExecution: return "partial_completion";
            case CliExitCode::InternalFailure: return "internal_failure";
            }
            return "internal_failure";
        }

#ifdef _WIN32
        // stdout is normally in CRT text mode, where the final LF is emitted
        // as CRLF. Reserve its extra byte so the physical UTF-8 output stays
        // within the public 1 MiB cap.
        constexpr std::size_t RecoveryJsonPhysicalNewlineBytes = 2;
#else
        constexpr std::size_t RecoveryJsonPhysicalNewlineBytes = 1;
#endif
        constexpr std::size_t MaxRecoveryJsonDocumentBytes =
            Details::MaxSchemaV1RecoveryJsonBytes - RecoveryJsonPhysicalNewlineBytes;
        constexpr std::size_t MaxJournalApplyOutputBytes =
            MaxRecoveryJsonDocumentBytes + 1;
        constexpr std::size_t MaxJournalInspectionOutputBytes =
            MaxJournalApplyOutputBytes;
        constexpr std::size_t MaxRecoveryJsonMessageBytes = 4 * 1024;

        void BoundRecoveryJsonMessage(Json& document)
        {
            const auto message = document.find("message");
            if (message != document.end() && message->is_string() &&
                message->get_ref<const std::string&>().size() >
                    MaxRecoveryJsonMessageBytes)
            {
                document["message"] =
                    "Recovery message shortened to fit the bounded JSON response.";
                document["messageTruncated"] = true;
            }
        }

        Details::BoundedJsonArrayResult BoundJournalApplyOutput(Json& document)
        {
            const std::vector<Details::BoundedJsonArraySpec> arrays = {
                {Json::json_pointer("/operations"), 0},
                {Json::json_pointer("/diagnostics"), 0}};
            return Details::BoundOrderedJsonArrays(document, arrays,
                MaxJournalApplyOutputBytes,
                [](Json& value, const std::vector<std::size_t>& returned,
                    const std::vector<std::size_t>& omittedByOutput,
                    bool truncated, bool)
                {
                    value["targetResultsComplete"] = omittedByOutput[0] == 0;
                    value["targetResultsReturned"] = returned[0];
                    value["targetResultsOmitted"] = omittedByOutput[0];
                    value["targetResultsOmittedByOutput"] = omittedByOutput[0];
                    value["diagnosticsReturned"] = returned[1];
                    value["diagnosticsOmitted"] = omittedByOutput[1];
                    value["outputTruncated"] = truncated;
                });
        }

        const char* RecoveryStateName(
            Infrastructure::Generation::RecoveryJournalEntryState state) noexcept
        {
            using Infrastructure::Generation::RecoveryJournalEntryState;
            switch (state)
            {
            case RecoveryJournalEntryState::Original: return "original";
            case RecoveryJournalEntryState::Proposed: return "proposed";
            case RecoveryJournalEntryState::Unchanged: return "unchanged";
            case RecoveryJournalEntryState::Missing: return "missing";
            case RecoveryJournalEntryState::Diverged: return "diverged";
            case RecoveryJournalEntryState::Unverifiable: return "unverifiable";
            }
            return "unverifiable";
        }

        const char* RecoveryReasonName(
            Infrastructure::Generation::RecoveryJournalEntryReason reason) noexcept
        {
            using Infrastructure::Generation::RecoveryJournalEntryReason;
            switch (reason)
            {
            case RecoveryJournalEntryReason::None: return "none";
            case RecoveryJournalEntryReason::MissingLeaf: return "missing_leaf";
            case RecoveryJournalEntryReason::MissingAncestor: return "missing_ancestor";
            case RecoveryJournalEntryReason::DefiniteSizeMismatch: return "definite_size_mismatch";
            case RecoveryJournalEntryReason::ContentMismatch: return "content_mismatch";
            case RecoveryJournalEntryReason::PerFileByteLimit: return "per_file_byte_limit";
            case RecoveryJournalEntryReason::AggregateByteLimit: return "aggregate_byte_limit";
            case RecoveryJournalEntryReason::ReparsePoint: return "reparse_point";
            case RecoveryJournalEntryReason::DirectoryConflict: return "directory_conflict";
            case RecoveryJournalEntryReason::PermissionDenied: return "permission_denied";
            case RecoveryJournalEntryReason::ReadFailure: return "read_failure";
            case RecoveryJournalEntryReason::PathAlias: return "path_alias";
            case RecoveryJournalEntryReason::PhysicalAlias: return "physical_alias";
            case RecoveryJournalEntryReason::DuplicatePhysicalDestination:
                return "duplicate_physical_destination";
            case RecoveryJournalEntryReason::IdentityChanged: return "identity_changed";
            case RecoveryJournalEntryReason::JournalChanged: return "journal_changed";
            }
            return "read_failure";
        }

        const char* RecoveryInspectionStatusName(
            Infrastructure::Generation::RecoveryJournalInspectionStatus status) noexcept
        {
            using Infrastructure::Generation::RecoveryJournalInspectionStatus;
            switch (status)
            {
            case RecoveryJournalInspectionStatus::Complete: return "complete";
            case RecoveryJournalInspectionStatus::Incomplete: return "incomplete";
            case RecoveryJournalInspectionStatus::Blocked: return "blocked";
            case RecoveryJournalInspectionStatus::UnsupportedPlatform: return "unsupported";
            }
            return "blocked";
        }

        std::string SafeRecoveryDiagnosticCode(std::string_view code)
        {
            if (code.empty() || code.size() > 64 ||
                !std::all_of(code.begin(), code.end(), [](unsigned char character)
                {
                    return (character >= 'A' && character <= 'Z') ||
                        (character >= '0' && character <= '9') || character == '_';
                }))
            {
                return "RECOVERY_INSPECTION_FAILED";
            }
            return std::string(code);
        }

        Json MakeRecoveryInspectionFields(
            const Infrastructure::Generation::RecoveryJournalInspectionResult& inspection)
        {
            std::string diagnosticCode = inspection.DiagnosticCode.empty()
                ? std::string{} : SafeRecoveryDiagnosticCode(inspection.DiagnosticCode);
            if (diagnosticCode.empty())
            {
                using Infrastructure::Generation::RecoveryJournalInspectionStatus;
                switch (inspection.Status)
                {
                case RecoveryJournalInspectionStatus::Complete:
                    break;
                case RecoveryJournalInspectionStatus::Incomplete:
                    diagnosticCode = "INSPECTION_INCOMPLETE";
                    break;
                case RecoveryJournalInspectionStatus::Blocked:
                    diagnosticCode = "INSPECTION_BLOCKED";
                    break;
                case RecoveryJournalInspectionStatus::UnsupportedPlatform:
                    diagnosticCode = "UNSUPPORTED_PLATFORM";
                    break;
                }
            }
            Json entries = Json::array();
            for (const auto& entry : inspection.Entries)
            {
                Json item = {
                    {"path", entry.RelativePath},
                    {"state", RecoveryStateName(entry.State)},
                    {"reason", RecoveryReasonName(entry.Reason)}};
                if (entry.ObservedBytes)
                {
                    item["observedBytes"] = *entry.ObservedBytes;
                }
                entries.push_back(std::move(item));
            }
            Json result = {
                {"status", RecoveryInspectionStatusName(inspection.Status)},
                {"complete", inspection.IsComplete()},
                {"entriesInspected", inspection.Entries.size()},
                {"entriesOmitted", inspection.EntriesOmitted},
                {"bytesRead", inspection.BytesRead},
                {"targetBytesRead", inspection.BytesRead},
                {"outputTruncated", false},
                {"interpretation", "observed bytes only; not proof of authorship or rollback authorization"},
                {"diagnosticCode", diagnosticCode.empty()
                    ? Json(nullptr) : Json(diagnosticCode)},
                {"entries", std::move(entries)}};
            result["fingerprint"] = inspection.IsComplete() &&
                    !inspection.JournalFingerprint.empty()
                ? Json(inspection.JournalFingerprint) : Json(nullptr);
            return result;
        }

        const char* CreationStatusName(
            Infrastructure::Generation::CreationRecoveryInspectionStatus status) noexcept
        {
            using Infrastructure::Generation::CreationRecoveryInspectionStatus;
            switch (status)
            {
            case CreationRecoveryInspectionStatus::Complete: return "complete";
            case CreationRecoveryInspectionStatus::Incomplete: return "incomplete";
            case CreationRecoveryInspectionStatus::Blocked: return "blocked";
            case CreationRecoveryInspectionStatus::UnsupportedPlatform: return "unsupported_platform";
            }
            return "blocked";
        }

        const char* CreationRecordStateName(
            Infrastructure::Generation::CreationRecoveryRecordState state) noexcept
        {
            using Infrastructure::Generation::CreationRecoveryRecordState;
            switch (state)
            {
            case CreationRecoveryRecordState::NotObserved: return "not_observed";
            case CreationRecoveryRecordState::Absent: return "absent";
            case CreationRecoveryRecordState::Valid: return "valid";
            case CreationRecoveryRecordState::Invalid: return "invalid";
            case CreationRecoveryRecordState::Unverifiable: return "unverifiable";
            }
            return "unverifiable";
        }

        const char* CreationObjectStateName(
            Infrastructure::Generation::CreationRecoveryObjectState state) noexcept
        {
            using Infrastructure::Generation::CreationRecoveryObjectState;
            switch (state)
            {
            case CreationRecoveryObjectState::NotObserved: return "not_observed";
            case CreationRecoveryObjectState::Absent: return "absent";
            case CreationRecoveryObjectState::ContentMatchesUnpaired: return "content_matches_unpaired";
            case CreationRecoveryObjectState::MatchesPairedStageIdentityAndBytes: return "matches_paired_stage_identity_and_bytes";
            case CreationRecoveryObjectState::ContentMatchesDifferentIdentity: return "content_matches_different_identity";
            case CreationRecoveryObjectState::IdentityMatchesButBytesDiffer: return "identity_matches_but_bytes_differ";
            case CreationRecoveryObjectState::DifferentBytes: return "different_bytes";
            case CreationRecoveryObjectState::Unverifiable: return "unverifiable";
            }
            return "unverifiable";
        }

        const char* CreationConclusionName(
            Infrastructure::Generation::CreationRecoveryConclusion conclusion) noexcept
        {
            using Infrastructure::Generation::CreationRecoveryConclusion;
            switch (conclusion)
            {
            case CreationRecoveryConclusion::NoRecordEvidence: return "no_record_evidence";
            case CreationRecoveryConclusion::StageRecordUnpaired: return "stage_record_unpaired";
            case CreationRecoveryConclusion::IntentOnlyNoObjectsObserved: return "intent_only_no_objects_observed";
            case CreationRecoveryConclusion::IntentOnlyStageUnpaired: return "intent_only_stage_unpaired";
            case CreationRecoveryConclusion::DestinationPresentWithoutStageBinding: return "destination_present_without_stage_binding";
            case CreationRecoveryConclusion::PairedStagePresentDestinationAbsent: return "paired_stage_present_destination_absent";
            case CreationRecoveryConclusion::PairedDestinationPresentStageAbsent: return "paired_destination_present_stage_absent";
            case CreationRecoveryConclusion::BothObjectsAbsentAmbiguous: return "both_objects_absent_ambiguous";
            case CreationRecoveryConclusion::BothObjectsPresentConflict: return "both_objects_present_conflict";
            case CreationRecoveryConclusion::ObjectOrRecordMismatch: return "object_or_record_mismatch";
            case CreationRecoveryConclusion::ObservationBlocked: return "observation_blocked";
            }
            return "observation_blocked";
        }

        const char* CreationReasonName(
            Infrastructure::Generation::CreationRecoveryInspectionReason reason) noexcept
        {
            using Infrastructure::Generation::CreationRecoveryInspectionReason;
            switch (reason)
            {
            case CreationRecoveryInspectionReason::None: return "none";
            case CreationRecoveryInspectionReason::JournalDirectoryUnavailable: return "journal_directory_unavailable";
            case CreationRecoveryInspectionReason::PermissionDenied: return "permission_denied";
            case CreationRecoveryInspectionReason::UnsafePath: return "unsafe_path";
            case CreationRecoveryInspectionReason::AliasAmbiguous: return "alias_ambiguous";
            case CreationRecoveryInspectionReason::UnsupportedTypeOrStream: return "unsupported_type_or_stream";
            case CreationRecoveryInspectionReason::PerRecordLimit: return "per_record_limit";
            case CreationRecoveryInspectionReason::AggregateRecordLimit: return "aggregate_record_limit";
            case CreationRecoveryInspectionReason::PerObjectLimit: return "per_object_limit";
            case CreationRecoveryInspectionReason::AggregateObjectLimit: return "aggregate_object_limit";
            case CreationRecoveryInspectionReason::DirectoryWorkLimit: return "directory_work_limit";
            case CreationRecoveryInspectionReason::HandleLimit: return "handle_limit";
            case CreationRecoveryInspectionReason::RecordReadFailure: return "record_read_failure";
            case CreationRecoveryInspectionReason::ObjectReadFailure: return "object_read_failure";
            case CreationRecoveryInspectionReason::InvalidRecord: return "invalid_record";
            case CreationRecoveryInspectionReason::WrongWorkspace: return "wrong_workspace";
            case CreationRecoveryInspectionReason::WrongJournalDirectory: return "wrong_journal_directory";
            case CreationRecoveryInspectionReason::WrongParentChain: return "wrong_parent_chain";
            case CreationRecoveryInspectionReason::DuplicatePhysicalIdentity: return "duplicate_physical_identity";
            case CreationRecoveryInspectionReason::FinalVerificationFailed: return "final_verification_failed";
            case CreationRecoveryInspectionReason::AllocationFailure: return "allocation_failure";
            case CreationRecoveryInspectionReason::StreamMetadataLimitExceeded: return "stream_metadata_limit_exceeded";
            }
            return "invalid_record";
        }

        Json OptionalBytes(const std::optional<std::uint64_t>& value)
        {
            return value ? Json(*value) : Json(nullptr);
        }

        Json OptionalHash(
            const std::optional<Domain::Types::Hash>& value)
        {
            return value ? Json(value->ToHex()) : Json(nullptr);
        }

        Json MakeCreationRecordEvidence(
            std::string_view role,
            const Infrastructure::Generation::CreationRecoveryRecordInspection& record)
        {
            Json evidence = {
                {"role", role},
                {"state", CreationRecordStateName(record.State())},
                {"reason", CreationReasonName(record.Reason())},
                {"relativeLocator", record.RelativeLocator().empty()
                    ? Json(nullptr) : Json(record.RelativeLocator())},
                {"physicalId", record.PhysicalId().empty()
                    ? Json(nullptr) : Json(record.PhysicalId())},
                {"observedBytes", OptionalBytes(record.ObservedBytes())},
                {"payloadIntegrityBlake3", OptionalHash(record.PayloadIntegrityBlake3())},
                {"fullEncodedBlake3", OptionalHash(record.FullEncodedBlake3())}};
            return evidence;
        }

        Json MakeCreationObjectEvidence(
            std::string_view role,
            const Infrastructure::Generation::CreationRecoveryObjectInspection& object)
        {
            return Json{
                {"role", role},
                {"state", CreationObjectStateName(object.State())},
                {"reason", CreationReasonName(object.Reason())},
                {"relativePath", object.RelativePath().empty()
                    ? Json(nullptr) : Json(object.RelativePath())},
                {"physicalId", object.PhysicalId().empty()
                    ? Json(nullptr) : Json(object.PhysicalId())},
                {"observedBytes", OptionalBytes(object.ObservedBytes())},
                {"observedBlake3", OptionalHash(object.ObservedBlake3())}};
        }

        Json MakeCreationRecoveryInspectionFields(
            const Infrastructure::Generation::CreationRecoveryInspectionResult& inspection,
            const Infrastructure::Generation::CreationRecoveryInspectionLimits& limits)
        {
            const auto& metrics = inspection.Metrics();
            Json evidence = Json::array({
                MakeCreationRecordEvidence("p1_intent_record", inspection.IntentRecord()),
                MakeCreationRecordEvidence("p2_stage_bound_record", inspection.StageRecord()),
                MakeCreationObjectEvidence("destination", inspection.Destination()),
                MakeCreationObjectEvidence("stage_leaf", inspection.StageLeaf())});
            Json result = {
                {"inspectionSchemaVersion", 1},
                {"operationName", "creation-recovery-inspect"},
                {"operationId", std::to_string(inspection.OperationId())},
                {"status", CreationStatusName(inspection.Status())},
                {"conclusion", CreationConclusionName(inspection.Conclusion())},
                {"reason", CreationReasonName(inspection.Reason())},
                {"pairValidated", inspection.PairValidated()},
                {"finalVerificationPassed", inspection.FinalVerificationPassed()},
                {"workspaceIdentityBlake3", inspection.RootPhysicalId().empty()
                    ? Json(nullptr) : Json(inspection.WorkspaceIdentityBlake3().ToHex())},
                {"evidence", std::move(evidence)},
                {"metrics", {
                    {"actual", {
                        {"recordBytesRead", metrics.RecordBytesRead},
                        {"objectBytesRead", metrics.ObjectBytesRead},
                        {"directoryEntriesParsed", metrics.DirectoryEntriesParsed},
                        {"directoryRecordBytesParsed", metrics.DirectoryRecordBytesParsed},
                        {"directoryQueryCalls", metrics.DirectoryQueryCalls},
                        {"directoryBufferBytesProvided", metrics.DirectoryBufferBytesProvided},
                        {"streamMetadataBytesObserved", metrics.StreamMetadataBytesObserved},
                        {"codecValidationCalls", metrics.CodecValidationCalls},
                        {"codecValidationInputBytes", metrics.CodecValidationInputBytes}}},
                    {"reserved", {
                        {"recordBytes", metrics.RecordBytesReserved},
                        {"objectBytes", metrics.ObjectBytesReserved},
                        {"directoryRecordBytes", metrics.DirectoryRecordBytesReserved},
                        {"directoryBufferBytes", metrics.DirectoryBufferBytesReserved},
                        {"peakHandles", metrics.PeakHandlesReserved},
                        {"codecValidationInputBytes", metrics.CodecValidationInputBytesReserved},
                        {"metadataTextBytes", metrics.MetadataTextBytesReserved},
                        {"streamMetadataBytes", metrics.StreamMetadataBytesReserved}}},
                    {"limits", {
                        {"aggregateRecordReadBytes", limits.MaxAggregateRecordReadBytes},
                        {"objectBytes", limits.MaxObjectBytes},
                        {"aggregateObjectReadBytes", limits.MaxAggregateObjectReadBytes},
                        {"directoryEntries", limits.MaxDirectoryEntries},
                        {"directoryRecordBytes", limits.MaxDirectoryRecordBytes},
                        {"directoryQueryCalls", limits.MaxDirectoryQueryCalls},
                        {"directoryBufferBytes", limits.MaxDirectoryBufferBytes},
                        {"retainedHandles", limits.MaxRetainedHandles},
                        {"metadataTextBytes", limits.MaxMetadataBytes},
                        {"diagnosticBytes", limits.MaxDiagnosticBytes},
                        {"codecValidationInputBytes", limits.MaxCodecValidationInputBytes},
                        {"streamMetadataQueryBytes", limits.MaxStreamMetadataQueryBytes},
                        {"recordBytes", limits.Codec.MaxRecordBytes},
                        {"desiredBytes", limits.Codec.MaxDesiredBytes},
                        {"pairBytes", limits.Codec.MaxPairBytes},
                        {"codecMetadataBytes", limits.Codec.MaxMetadataBytes},
                        {"pathBytes", limits.Codec.MaxPathBytes},
                        {"componentBytes", limits.Codec.MaxComponentBytes},
                        {"parents", limits.Codec.MaxParents},
                        {"streamMetadataQueryCount", 8}}}}},
                {"authority", {
                    {"established", false},
                    {"historicalOwnershipEstablished", false},
                    {"automaticRecoveryPerformed", false},
                    {"resolution", "manual_only"}}},
                {"disclaimer", "Read-only observations do not prove authorship, execution success, ownership, commit state, or recovery authority. No resume, rollback, deletion, or cleanup is performed."}};
            if (inspection.Reason() !=
                Infrastructure::Generation::CreationRecoveryInspectionReason::None)
            {
                result["diagnostics"] = Json::array({Json{
                    {"code", CreationReasonName(inspection.Reason())},
                    {"message", "The native creation-recovery inspector reported a bounded observation issue."}}});
            }
            else
            {
                result["diagnostics"] = Json::array();
            }
            return result;
        }

        const char* ManifestValidationStatusName(
            Application::Manifest::DesiredManifestValidationStatus status) noexcept
        {
            using Application::Manifest::DesiredManifestValidationStatus;
            switch (status)
            {
            case DesiredManifestValidationStatus::Ready: return "ready";
            case DesiredManifestValidationStatus::Blocked: return "blocked";
            case DesiredManifestValidationStatus::Incomplete: return "incomplete";
            case DesiredManifestValidationStatus::Unsupported: return "unsupported";
            }
            return "blocked";
        }

        const char* ManifestDiagnosticName(
            Application::Manifest::DesiredManifestDiagnosticCode code) noexcept
        {
            using Application::Manifest::DesiredManifestDiagnosticCode;
            switch (code)
            {
            case DesiredManifestDiagnosticCode::InvalidLimits: return "invalid_limits";
            case DesiredManifestDiagnosticCode::InputTooLarge: return "input_too_large";
            case DesiredManifestDiagnosticCode::InputUnavailable: return "input_unavailable";
            case DesiredManifestDiagnosticCode::UnsafeInputPath: return "unsafe_input_path";
            case DesiredManifestDiagnosticCode::UnsupportedPlatform: return "unsupported_platform";
            case DesiredManifestDiagnosticCode::UnstableInput: return "unstable_input";
            case DesiredManifestDiagnosticCode::InvalidJson: return "invalid_json";
            case DesiredManifestDiagnosticCode::DuplicateJsonKey: return "duplicate_json_key";
            case DesiredManifestDiagnosticCode::InvalidSchema: return "invalid_schema";
            case DesiredManifestDiagnosticCode::MissingField: return "missing_field";
            case DesiredManifestDiagnosticCode::UnsupportedVersion: return "unsupported_version";
            case DesiredManifestDiagnosticCode::StructuralLimitExceeded: return "structural_limit_exceeded";
            case DesiredManifestDiagnosticCode::ResourceLimitExceeded: return "resource_limit_exceeded";
            case DesiredManifestDiagnosticCode::NestingLimitExceeded: return "nesting_limit_exceeded";
            case DesiredManifestDiagnosticCode::InvalidIdentifier: return "invalid_identifier";
            case DesiredManifestDiagnosticCode::DuplicateIdentifier: return "duplicate_identifier";
            case DesiredManifestDiagnosticCode::InvalidPath: return "invalid_path";
            case DesiredManifestDiagnosticCode::ReservedPath: return "reserved_path";
            case DesiredManifestDiagnosticCode::DuplicatePath: return "duplicate_path";
            case DesiredManifestDiagnosticCode::PathConflict: return "path_conflict";
            case DesiredManifestDiagnosticCode::ContentLimitExceeded: return "content_limit_exceeded";
            case DesiredManifestDiagnosticCode::UnsupportedKind: return "unsupported_kind";
            case DesiredManifestDiagnosticCode::UnsupportedRelationship: return "unsupported_relationship";
            case DesiredManifestDiagnosticCode::UnknownRelationshipEndpoint: return "unknown_relationship_endpoint";
            }
            return "invalid_schema";
        }

        const char* PhysicalSnapshotStatusName(
            Infrastructure::Filesystem::PhysicalSnapshotStatus status) noexcept
        {
            using Infrastructure::Filesystem::PhysicalSnapshotStatus;
            switch (status)
            {
            case PhysicalSnapshotStatus::Complete: return "complete";
            case PhysicalSnapshotStatus::Incomplete: return "incomplete";
            case PhysicalSnapshotStatus::Blocked: return "blocked";
            case PhysicalSnapshotStatus::UnsupportedPlatform: return "unsupported_platform";
            }
            return "blocked";
        }

        const char* PhysicalDiagnosticName(
            Infrastructure::Filesystem::PhysicalSnapshotDiagnosticCode code) noexcept
        {
            using Infrastructure::Filesystem::PhysicalSnapshotDiagnosticCode;
            switch (code)
            {
            case PhysicalSnapshotDiagnosticCode::InvalidLimits: return "invalid_limits";
            case PhysicalSnapshotDiagnosticCode::InvalidRoot: return "invalid_root";
            case PhysicalSnapshotDiagnosticCode::RootUnavailable: return "root_unavailable";
            case PhysicalSnapshotDiagnosticCode::UnsupportedVolume: return "unsupported_volume";
            case PhysicalSnapshotDiagnosticCode::UnsafePath: return "unsafe_path";
            case PhysicalSnapshotDiagnosticCode::ReparsePointExcluded: return "reparse_point_excluded";
            case PhysicalSnapshotDiagnosticCode::EntryLimitExceeded: return "entry_limit_exceeded";
            case PhysicalSnapshotDiagnosticCode::DepthLimitExceeded: return "depth_limit_exceeded";
            case PhysicalSnapshotDiagnosticCode::PathLimitExceeded: return "path_limit_exceeded";
            case PhysicalSnapshotDiagnosticCode::FileLimitExceeded: return "file_limit_exceeded";
            case PhysicalSnapshotDiagnosticCode::AggregateLimitExceeded: return "aggregate_limit_exceeded";
            case PhysicalSnapshotDiagnosticCode::EnumerationFailed: return "enumeration_failed";
            case PhysicalSnapshotDiagnosticCode::ReadFailed: return "read_failed";
            case PhysicalSnapshotDiagnosticCode::UnsupportedEntryKind: return "unsupported_entry_kind";
            case PhysicalSnapshotDiagnosticCode::DuplicateNormalizedPath: return "duplicate_normalized_path";
            case PhysicalSnapshotDiagnosticCode::DuplicatePhysicalIdentity: return "duplicate_physical_identity";
            case PhysicalSnapshotDiagnosticCode::AmbiguousHardLink: return "ambiguous_hard_link";
            case PhysicalSnapshotDiagnosticCode::ProtectedArtifactAlias: return "protected_artifact_alias";
            case PhysicalSnapshotDiagnosticCode::IdentityChanged: return "identity_changed";
            case PhysicalSnapshotDiagnosticCode::ProtectedScopeUnverifiable: return "protected_scope_unverifiable";
            case PhysicalSnapshotDiagnosticCode::AllocationFailure: return "allocation_failure";
            case PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound: return "scope_exclusion_not_found";
            }
            return "enumeration_failed";
        }

        const char* ReconciliationStatusName(
            Infrastructure::Reconciliation::ReconciliationPreviewStatus status) noexcept
        {
            using Infrastructure::Reconciliation::ReconciliationPreviewStatus;
            switch (status)
            {
            case ReconciliationPreviewStatus::Ready: return "ready";
            case ReconciliationPreviewStatus::Blocked: return "blocked";
            case ReconciliationPreviewStatus::Incomplete: return "incomplete";
            case ReconciliationPreviewStatus::Unsupported: return "unsupported";
            }
            return "blocked";
        }

        const char* ExistingFileReplacementStatusName(
            Infrastructure::Generation::LiveExistingFileReplacementStatus status) noexcept
        {
            using Infrastructure::Generation::LiveExistingFileReplacementStatus;
            switch (status)
            {
            case LiveExistingFileReplacementStatus::Ready: return "ready";
            case LiveExistingFileReplacementStatus::NotRequired: return "not_required";
            case LiveExistingFileReplacementStatus::Changed: return "changed";
            case LiveExistingFileReplacementStatus::Blocked: return "blocked";
            case LiveExistingFileReplacementStatus::Incomplete: return "incomplete";
            case LiveExistingFileReplacementStatus::Unsupported: return "unsupported";
            case LiveExistingFileReplacementStatus::Unverifiable: return "unverifiable";
            }
            return "unverifiable";
        }

        const char* ExistingFileReplacementReasonName(
            Infrastructure::Generation::LiveExistingFileReplacementReason reason) noexcept
        {
            using Infrastructure::Generation::LiveExistingFileReplacementReason;
            switch (reason)
            {
            case LiveExistingFileReplacementReason::None: return "none";
            case LiveExistingFileReplacementReason::InvalidLimits: return "invalid_limits";
            case LiveExistingFileReplacementReason::UnsupportedPlatform: return "unsupported_platform";
            case LiveExistingFileReplacementReason::UnsafeWorkspaceRoot: return "unsafe_workspace_root";
            case LiveExistingFileReplacementReason::DesiredEvidenceNotReady: return "desired_evidence_not_ready";
            case LiveExistingFileReplacementReason::ReviewedPreviewNotReady: return "reviewed_preview_not_ready";
            case LiveExistingFileReplacementReason::RawManifestProvenanceChanged: return "raw_manifest_provenance_changed";
            case LiveExistingFileReplacementReason::SemanticPreviewChanged: return "semantic_preview_changed";
            case LiveExistingFileReplacementReason::RootIdentityChanged: return "root_identity_changed";
            case LiveExistingFileReplacementReason::PolicyChanged: return "policy_changed";
            case LiveExistingFileReplacementReason::PhysicalScanBlocked: return "physical_scan_blocked";
            case LiveExistingFileReplacementReason::PhysicalScanIncomplete: return "physical_scan_incomplete";
            case LiveExistingFileReplacementReason::PreviewNotReady: return "preview_not_ready";
            case LiveExistingFileReplacementReason::WorkspaceIdentityUnavailable: return "workspace_identity_unavailable";
            case LiveExistingFileReplacementReason::NativeTargetUnverifiable: return "native_target_unverifiable";
            case LiveExistingFileReplacementReason::TargetChangedSinceScan: return "target_changed_since_scan";
            case LiveExistingFileReplacementReason::TargetAlias: return "target_alias";
            case LiveExistingFileReplacementReason::TargetReadLimitExceeded: return "target_read_limit_exceeded";
            case LiveExistingFileReplacementReason::PreparationFailed: return "preparation_failed";
            case LiveExistingFileReplacementReason::CodecBridgeFailed: return "codec_bridge_failed";
            case LiveExistingFileReplacementReason::AllocationFailure: return "allocation_failure";
            case LiveExistingFileReplacementReason::UnexpectedFailure: return "unexpected_failure";
            }
            return "unexpected_failure";
        }

        const char* ReconciliationActionName(
            Infrastructure::Reconciliation::ReconciliationPreviewAction action) noexcept
        {
            using Infrastructure::Reconciliation::ReconciliationPreviewAction;
            switch (action)
            {
            case ReconciliationPreviewAction::Unchanged: return "unchanged";
            case ReconciliationPreviewAction::CreateCandidate: return "create_candidate";
            case ReconciliationPreviewAction::UpdateCandidate: return "update_candidate";
            case ReconciliationPreviewAction::UnmanagedExtra: return "unmanaged_extra";
            case ReconciliationPreviewAction::Conflict: return "conflict";
            }
            return "conflict";
        }

        const char* ReconciliationReasonName(
            Infrastructure::Reconciliation::ReconciliationPreviewReason reason) noexcept
        {
            using Infrastructure::Reconciliation::ReconciliationPreviewReason;
            switch (reason)
            {
            case ReconciliationPreviewReason::None: return "none";
            case ReconciliationPreviewReason::NotObservedInSnapshot: return "not_observed_in_snapshot";
            case ReconciliationPreviewReason::FileContentDiffers: return "file_content_differs";
            case ReconciliationPreviewReason::CaseOnlyPathCollision: return "case_only_path_collision";
            case ReconciliationPreviewReason::ResourceKindMismatch: return "resource_kind_mismatch";
            case ReconciliationPreviewReason::ExcludedScopeOverlap: return "excluded_scope_overlap";
            case ReconciliationPreviewReason::NonAsciiPathAmbiguity: return "non_ascii_path_ambiguity";
            case ReconciliationPreviewReason::UnsupportedPhysicalKind: return "unsupported_physical_kind";
            case ReconciliationPreviewReason::AncestorPathConflict: return "ancestor_path_conflict";
            }
            return "none";
        }

        const char* ReconciliationDiagnosticName(
            Infrastructure::Reconciliation::ReconciliationPreviewDiagnosticCode code) noexcept
        {
            using Infrastructure::Reconciliation::ReconciliationPreviewDiagnosticCode;
            switch (code)
            {
            case ReconciliationPreviewDiagnosticCode::InvalidLimits: return "invalid_limits";
            case ReconciliationPreviewDiagnosticCode::UnsupportedScanPolicy: return "unsupported_scan_policy";
            case ReconciliationPreviewDiagnosticCode::InvalidScanLimits: return "invalid_scan_limits";
            case ReconciliationPreviewDiagnosticCode::DesiredEvidenceNotReady: return "desired_evidence_not_ready";
            case ReconciliationPreviewDiagnosticCode::SnapshotNotComplete: return "snapshot_not_complete";
            case ReconciliationPreviewDiagnosticCode::InvalidRootIdentity: return "invalid_root_identity";
            case ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics: return "invalid_snapshot_metrics";
            case ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch: return "model_evidence_mismatch";
            case ReconciliationPreviewDiagnosticCode::InvalidPath: return "invalid_path";
            case ReconciliationPreviewDiagnosticCode::NonAsciiPath: return "non_ascii_path";
            case ReconciliationPreviewDiagnosticCode::CaseCollision: return "case_collision";
            case ReconciliationPreviewDiagnosticCode::DuplicatePhysicalIdentity: return "duplicate_physical_identity";
            case ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence: return "invalid_excluded_evidence";
            case ReconciliationPreviewDiagnosticCode::ExcludedScopeConflict: return "excluded_scope_conflict";
            case ReconciliationPreviewDiagnosticCode::ResourceKindConflict: return "resource_kind_conflict";
            case ReconciliationPreviewDiagnosticCode::UnsupportedDesiredState: return "unsupported_desired_state";
            case ReconciliationPreviewDiagnosticCode::EntryLimitExceeded: return "entry_limit_exceeded";
            case ReconciliationPreviewDiagnosticCode::PathBudgetExceeded: return "path_budget_exceeded";
            case ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded: return "output_budget_exceeded";
            case ReconciliationPreviewDiagnosticCode::FingerprintBudgetExceeded: return "fingerprint_budget_exceeded";
            case ReconciliationPreviewDiagnosticCode::AllocationFailure: return "allocation_failure";
            case ReconciliationPreviewDiagnosticCode::AncestorPathConflict: return "ancestor_path_conflict";
            }
            return "model_evidence_mismatch";
        }

        const char* LiveReconciliationStatusName(
            Infrastructure::Reconciliation::LiveReconciliationStatus status) noexcept
        {
            using Infrastructure::Reconciliation::LiveReconciliationStatus;
            switch (status)
            {
            case LiveReconciliationStatus::Match: return "match";
            case LiveReconciliationStatus::Changed: return "changed";
            case LiveReconciliationStatus::Blocked: return "blocked";
            case LiveReconciliationStatus::Incomplete: return "incomplete";
            case LiveReconciliationStatus::Unsupported: return "unsupported";
            case LiveReconciliationStatus::Unverifiable: return "unverifiable";
            }
            return "unverifiable";
        }

        const char* LiveReconciliationReasonName(
            Infrastructure::Reconciliation::LiveReconciliationReason reason) noexcept
        {
            using Infrastructure::Reconciliation::LiveReconciliationReason;
            switch (reason)
            {
            case LiveReconciliationReason::InvalidLimits: return "invalid_limits";
            case LiveReconciliationReason::DesiredEvidenceNotReady: return "desired_evidence_not_ready";
            case LiveReconciliationReason::ReviewedPreviewNotReady: return "reviewed_preview_not_ready";
            case LiveReconciliationReason::ReviewedIdentityUnavailable: return "reviewed_identity_unavailable";
            case LiveReconciliationReason::PhysicalScanBlocked: return "physical_scan_blocked";
            case LiveReconciliationReason::PhysicalScanIncomplete: return "physical_scan_incomplete";
            case LiveReconciliationReason::UnsupportedPlatform: return "unsupported_platform";
            case LiveReconciliationReason::RebuiltPreviewNotReady: return "rebuilt_preview_not_ready";
            case LiveReconciliationReason::RootIdentityChanged: return "root_identity_changed";
            case LiveReconciliationReason::ScanPolicyChanged: return "scan_policy_changed";
            case LiveReconciliationReason::PreviewPolicyChanged: return "preview_policy_changed";
            case LiveReconciliationReason::SemanticPreviewChanged: return "semantic_preview_changed";
            case LiveReconciliationReason::RawManifestProvenanceChanged: return "raw_manifest_provenance_changed";
            case LiveReconciliationReason::AllocationFailure: return "allocation_failure";
            case LiveReconciliationReason::UnexpectedFailure: return "unexpected_failure";
            }
            return "unexpected_failure";
        }

        const char* ManifestKindName(
            Application::Manifest::ManifestResourceKind kind) noexcept
        {
            using Application::Manifest::ManifestResourceKind;
            switch (kind)
            {
            case ManifestResourceKind::Directory: return "directory";
            case ManifestResourceKind::File: return "file";
            case ManifestResourceKind::SymbolicLink: return "symbolic_link";
            }
            return "unsupported";
        }

        const char* PhysicalKindName(Domain::Models::ResourceKind kind) noexcept
        {
            using Domain::Models::ResourceKind;
            switch (kind)
            {
            case ResourceKind::Directory: return "directory";
            case ResourceKind::File: return "file";
            case ResourceKind::SymbolicLink: return "symbolic_link";
            }
            return "unsupported";
        }

        const char* ExcludedKindName(
            Infrastructure::Filesystem::PhysicalSnapshotExcludedKind kind) noexcept
        {
            using Infrastructure::Filesystem::PhysicalSnapshotExcludedKind;
            switch (kind)
            {
            case PhysicalSnapshotExcludedKind::File: return "file";
            case PhysicalSnapshotExcludedKind::Directory: return "directory";
            case PhysicalSnapshotExcludedKind::ReparsePoint: return "reparse_point";
            case PhysicalSnapshotExcludedKind::Other: return "other";
            }
            return "other";
        }

        const char* ExclusionReasonName(
            Infrastructure::Filesystem::PhysicalSnapshotExclusionReason reason) noexcept
        {
            using Infrastructure::Filesystem::PhysicalSnapshotExclusionReason;
            switch (reason)
            {
            case PhysicalSnapshotExclusionReason::VersionControl: return "version_control";
            case PhysicalSnapshotExclusionReason::InternalMetadata: return "internal_metadata";
            case PhysicalSnapshotExclusionReason::RecoveryArtifact: return "recovery_artifact";
            case PhysicalSnapshotExclusionReason::ReparsePoint: return "reparse_point";
            case PhysicalSnapshotExclusionReason::ConfiguredScope: return "configured_scope";
            }
            return "internal_metadata";
        }

        std::optional<Domain::Types::Hash> RootIdentityDigest(
            const Infrastructure::Filesystem::PhysicalSnapshotRootIdentity& root)
        {
            if (root.Version.empty() || root.CanonicalPath.empty() || root.PhysicalId.empty() ||
                root.Version.size() > 128 || root.CanonicalPath.size() > 4'096 ||
                root.PhysicalId.size() > 256)
            {
                return std::nullopt;
            }
            std::string encoded("bf-cli-workspace-root-identity-v1");
            const auto appendField = [&](std::string_view field)
            {
                const std::uint64_t size = static_cast<std::uint64_t>(field.size());
                for (unsigned int shift = 0; shift < 64; shift += 8)
                {
                    encoded.push_back(static_cast<char>((size >> shift) & 0xff));
                }
                encoded.append(field);
            };
            appendField(root.Version);
            appendField(root.CanonicalPath);
            appendField(root.PhysicalId);
            Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
            return hasher.Compute(std::as_bytes(
                std::span(encoded.data(), encoded.size())));
        }

        Json ManifestLimitsJson(
            const Application::Manifest::DesiredManifestValidationPolicy& limits)
        {
            return Json{{"manifestBytes", limits.MaxManifestBytes},
                {"resourcesAndRelationships", limits.MaxResourcesAndRelationships},
                {"pathBytes", limits.MaxPathBytes}, {"fileContentBytes", limits.MaxFileContentBytes},
                {"totalContentBytes", limits.MaxTotalContentBytes}, {"nestingDepth", limits.MaxNestingDepth},
                {"structuralEvents", limits.MaxStructuralEvents}, {"diagnostics", limits.MaxDiagnostics}};
        }

        Json PhysicalLimitsJson(
            const Infrastructure::Filesystem::PhysicalSnapshotLimits& limits)
        {
            return Json{{"entries", limits.MaxEntries}, {"depth", limits.MaxDepth},
                {"pathBytes", limits.MaxPathBytes}, {"fileBytes", limits.MaxFileBytes},
                {"aggregateBytes", limits.MaxAggregateBytes}, {"diagnostics", limits.MaxDiagnostics},
                {"explicitScopeExclusions", limits.ExplicitScopeExclusions}};
        }

        Json PreviewLimitsJson(
            const Infrastructure::Reconciliation::ReconciliationPreviewLimits& limits)
        {
            return Json{{"entries", limits.MaxEntries}, {"excludedEntries", limits.MaxExcludedEntries},
                {"pathBytes", limits.MaxPathBytes}, {"totalPathBytes", limits.MaxTotalPathBytes},
                {"retainedTextBytes", limits.MaxRetainedTextBytes},
                {"fingerprintBytes", limits.MaxFingerprintBytes}, {"diagnostics", limits.MaxDiagnostics}};
        }

        Json ReplacementPreparationLimitsJson(
            const Infrastructure::Generation::ExactByteReplacementPreparationLimits& limits)
        {
            return Json{{"journal", { {"encodedBytes", limits.Journal.MaxEncodedBytes},
                    {"snapshotBytes", limits.Journal.MaxSnapshotBytes},
                    {"entries", limits.Journal.MaxEntries} }},
                {"pathBytes", limits.MaxPathBytes},
                {"componentBytes", limits.MaxComponentBytes},
                {"logicalIdBytes", limits.MaxLogicalIdBytes},
                {"workspaceIdentityBytes", limits.MaxWorkspaceIdentityBytes},
                {"metadataBytes", limits.MaxMetadataBytes},
                {"canonicalIdentityBytes", limits.MaxCanonicalBytes},
                {"pathPrefixEntries", limits.MaxPathPrefixEntries},
                {"fileBytes", limits.MaxFileBytes},
                {"inputBytes", limits.MaxInputBytes}};
        }

        Json ExistingFileReplacementLimitsJson(
            const Infrastructure::Generation::LiveExistingFileReplacementLimits& limits)
        {
            return Json{{"d1Preparation", ReplacementPreparationLimitsJson(limits.Preparation)},
                {"targetFileReadBytes", limits.MaxTargetFileReadBytes},
                {"aggregateTargetReadBytes", limits.MaxAggregateTargetReadBytes},
                {"retainedDirectoryHandles", limits.MaxRetainedDirectoryHandles},
                {"diagnostics", limits.MaxDiagnostics},
                {"diagnosticPathBytes", limits.MaxDiagnosticPathBytes}};
        }

        const char* CreationIntentStatusName(
            Infrastructure::Generation::ExactFileCreationIntentStatus status) noexcept
        {
            using Infrastructure::Generation::ExactFileCreationIntentStatus;
            switch (status)
            {
            case ExactFileCreationIntentStatus::Ready: return "ready";
            case ExactFileCreationIntentStatus::Blocked: return "blocked";
            case ExactFileCreationIntentStatus::Incomplete: return "incomplete";
            case ExactFileCreationIntentStatus::Unsupported: return "unsupported";
            }
            return "blocked";
        }

        const char* CreationIntentErrorName(
            Infrastructure::Generation::ExactFileCreationIntentError error) noexcept
        {
            using Infrastructure::Generation::ExactFileCreationIntentError;
            switch (error)
            {
            case ExactFileCreationIntentError::InvalidLimits: return "invalid_limits";
            case ExactFileCreationIntentError::DesiredEvidenceNotReady: return "desired_evidence_not_ready";
            case ExactFileCreationIntentError::DesiredEvidenceIncomplete: return "desired_evidence_incomplete";
            case ExactFileCreationIntentError::DesiredEvidenceUnsupported: return "desired_evidence_unsupported";
            case ExactFileCreationIntentError::UnsupportedManifestVersion: return "unsupported_manifest_version";
            case ExactFileCreationIntentError::RelationshipsUnsupported: return "relationships_unsupported";
            case ExactFileCreationIntentError::EmptyIntent: return "empty_intent";
            case ExactFileCreationIntentError::InvalidRootIdentity: return "invalid_root_identity";
            case ExactFileCreationIntentError::UnsupportedScanPolicy: return "unsupported_scan_policy";
            case ExactFileCreationIntentError::InvalidAppliedLimits: return "invalid_applied_limits";
            case ExactFileCreationIntentError::RawManifestMismatch: return "raw_manifest_mismatch";
            case ExactFileCreationIntentError::PreviewNotReady: return "preview_not_ready";
            case ExactFileCreationIntentError::PreviewEvidenceInconsistent: return "preview_evidence_inconsistent";
            case ExactFileCreationIntentError::PreviewEntryLimitExceeded: return "preview_entry_limit_exceeded";
            case ExactFileCreationIntentError::UnsafeSelectedPath: return "unsafe_selected_path";
            case ExactFileCreationIntentError::SelectedResourceMissing: return "selected_resource_missing";
            case ExactFileCreationIntentError::SelectedPathCaseMismatch: return "selected_path_case_mismatch";
            case ExactFileCreationIntentError::SelectedResourceNotFile: return "selected_resource_not_file";
            case ExactFileCreationIntentError::LogicalIdLimitExceeded: return "logical_id_limit_exceeded";
            case ExactFileCreationIntentError::DesiredContentMissing: return "desired_content_missing";
            case ExactFileCreationIntentError::DesiredContentHashMismatch: return "desired_content_hash_mismatch";
            case ExactFileCreationIntentError::SelectedPreviewEntryMissing: return "selected_preview_entry_missing";
            case ExactFileCreationIntentError::SelectedPreviewEntryNotCreateCandidate: return "selected_preview_entry_not_create_candidate";
            case ExactFileCreationIntentError::SelectedDesiredStateMismatch: return "selected_desired_state_mismatch";
            case ExactFileCreationIntentError::ParentNotObservedDirectory: return "parent_not_observed_directory";
            case ExactFileCreationIntentError::ParentPathCaseMismatch: return "parent_path_case_mismatch";
            case ExactFileCreationIntentError::ParentPhysicalIdentityInvalid: return "parent_physical_identity_invalid";
            case ExactFileCreationIntentError::ParentVolumeMismatch: return "parent_volume_mismatch";
            case ExactFileCreationIntentError::DuplicateParentIdentity: return "duplicate_parent_identity";
            case ExactFileCreationIntentError::ParentLimitExceeded: return "parent_limit_exceeded";
            case ExactFileCreationIntentError::FileByteLimitExceeded: return "file_byte_limit_exceeded";
            case ExactFileCreationIntentError::MetadataLimitExceeded: return "metadata_limit_exceeded";
            case ExactFileCreationIntentError::CanonicalIdentityLimitExceeded: return "canonical_identity_limit_exceeded";
            case ExactFileCreationIntentError::AllocationFailure: return "allocation_failure";
            }
            return "preview_evidence_inconsistent";
        }

        Json CreationIntentLimitsJson(
            const Infrastructure::Generation::ExactFileCreationIntentLimits& limits)
        {
            return Json{{"pathBytes", limits.MaxPathBytes},
                {"componentBytes", limits.MaxComponentBytes},
                {"logicalIdBytes", limits.MaxLogicalIdBytes},
                {"previewEntries", limits.MaxPreviewEntries},
                {"parentDirectories", limits.MaxParentDirectories},
                {"desiredFileBytes", limits.MaxDesiredFileBytes},
                {"metadataBytes", limits.MaxMetadataBytes},
                {"canonicalBytes", limits.MaxCanonicalBytes}};
        }

        Json CreationIntentMetricsJson(
            const Infrastructure::Generation::ExactFileCreationIntentMetrics& metrics)
        {
            return Json{{"previewEntriesExamined", metrics.PreviewEntriesExamined},
                {"parentDirectories", metrics.ParentDirectories},
                {"desiredBytesHashed", metrics.DesiredBytesHashed},
                {"desiredBytesRetained", metrics.DesiredBytesRetained},
                {"metadataBytes", metrics.MetadataBytes},
                {"canonicalIdentityBytes", metrics.CanonicalIdentityBytes}};
        }

        Json CreationIntentDeferredScopeJson(
            const Infrastructure::Generation::ExactFileCreationDeferredScope& scope)
        {
            return Json{{"previewEntries", scope.PreviewEntries},
                {"otherCreateCandidates", scope.OtherCreateCandidates},
                {"deferredUpdateCandidates", scope.DeferredUpdateCandidates},
                {"unchangedEntries", scope.UnchangedEntries},
                {"informationalUnmanagedExtras", scope.InformationalUnmanagedExtras}};
        }

        Json SnapshotMetricsJson(
            const Infrastructure::Filesystem::PhysicalSnapshotMetrics& metrics)
        {
            return Json{{"entriesVisited", metrics.EntriesVisited},
                {"entriesExcluded", metrics.EntriesExcluded},
                {"scopeExclusionsNotFound", metrics.ScopeExclusionsNotFound},
                {"protectedMetadataEntriesInspected", metrics.ProtectedMetadataEntriesInspected},
                {"directoriesRevalidated", metrics.DirectoriesRevalidated},
                {"filesRead", metrics.FilesRead}, {"bytesRead", metrics.BytesRead},
                {"bytesRetained", metrics.BytesRetained}, {"diagnosticsOmitted", metrics.DiagnosticsOmitted}};
        }

        Json PreviewMetricsJson(
            const Infrastructure::Reconciliation::ReconciliationPreviewMetrics& metrics)
        {
            return Json{{"desiredResources", metrics.DesiredResources},
                {"implicitDirectories", metrics.ImplicitDirectories},
                {"observedResources", metrics.ObservedResources},
                {"scopeExclusions", metrics.ScopeExclusions},
                {"entriesProduced", metrics.EntriesProduced},
                {"diagnosticsOmitted", metrics.DiagnosticsOmitted},
                {"retainedTextBytes", metrics.RetainedTextBytes},
                {"fingerprintBytesEncoded", metrics.FingerprintBytesEncoded}};
        }

        Json PreviewStateJson(
            const Infrastructure::Reconciliation::ReconciliationPreviewState& state)
        {
            return Json{
                {"desired", {
                    {"kind", state.DesiredKind ? Json(ManifestKindName(*state.DesiredKind)) : Json(nullptr)},
                    {"logicalId", state.DesiredLogicalId ? Json(*state.DesiredLogicalId) : Json(nullptr)},
                    {"implicitDirectory", state.DesiredIsImplicitDirectory},
                    {"sizeBytes", OptionalBytes(state.DesiredRawSizeBytes)},
                    {"rawBlake3", OptionalHash(state.DesiredRawBlake3)}}},
                {"current", {
                    {"kind", state.CurrentKind ? Json(PhysicalKindName(*state.CurrentKind)) : Json(nullptr)},
                    {"logicalIdBlake3", OptionalHash(state.CurrentLogicalId)},
                    {"physicalId", state.CurrentPhysicalId ? Json(*state.CurrentPhysicalId) : Json(nullptr)},
                    {"sizeBytes", OptionalBytes(state.CurrentRawSizeBytes)},
                    {"rawBlake3", OptionalHash(state.CurrentRawBlake3)}}}};
        }

        Json PreviewEntryJson(
            const Infrastructure::Reconciliation::ReconciliationPreviewEntry& entry)
        {
            return Json{{"relativePath", entry.RelativePath},
                {"action", ReconciliationActionName(entry.Action)},
                {"reason", ReconciliationReasonName(entry.Reason)},
                {"relatedPath", entry.RelatedPath ? Json(*entry.RelatedPath) : Json(nullptr)},
                {"destinationObservation", entry.DestinationObservation ==
                    Infrastructure::Reconciliation::ReconciliationDestinationObservation::NotObservedInSnapshot
                        ? "not_observed_in_snapshot" : "not_applicable"},
                {"state", PreviewStateJson(entry.State)}};
        }

        Json PreviewExclusionJson(
            const Infrastructure::Reconciliation::ReconciliationPreviewExclusion& exclusion)
        {
            return Json{{"relativePath", exclusion.RelativePath},
                {"kind", ExcludedKindName(exclusion.Kind)},
                {"reason", ExclusionReasonName(exclusion.Reason)}};
        }

        Json LiveSummaryJson(
            const Infrastructure::Reconciliation::LiveReconciliationEntrySummary& summary)
        {
            return Json{{"relativePath", summary.RelativePath},
                {"action", ReconciliationActionName(summary.Action)},
                {"reason", ReconciliationReasonName(summary.Reason)},
                {"relatedPath", summary.RelatedPath ? Json(*summary.RelatedPath) : Json(nullptr)},
                {"desired", {
                    {"kind", summary.DesiredKind ? Json(ManifestKindName(*summary.DesiredKind)) : Json(nullptr)},
                    {"logicalId", summary.DesiredLogicalId ? Json(*summary.DesiredLogicalId) : Json(nullptr)},
                    {"implicitDirectory", summary.DesiredIsImplicitDirectory},
                    {"sizeBytes", OptionalBytes(summary.DesiredRawSizeBytes)},
                    {"rawBlake3", OptionalHash(summary.DesiredRawBlake3)}}},
                {"current", {
                    {"kind", summary.CurrentKind ? Json(PhysicalKindName(*summary.CurrentKind)) : Json(nullptr)},
                    {"logicalIdBlake3", OptionalHash(summary.CurrentLogicalId)},
                    {"physicalId", summary.CurrentPhysicalId ? Json(*summary.CurrentPhysicalId) : Json(nullptr)},
                    {"sizeBytes", OptionalBytes(summary.CurrentRawSizeBytes)},
                    {"rawBlake3", OptionalHash(summary.CurrentRawBlake3)}}},
                {"nativeDestinationAvailabilityVerified", summary.NativeDestinationAvailabilityVerified}};
        }

        Json LivePathEvidenceJson(
            const Infrastructure::Reconciliation::LiveReconciliationPathEvidence& evidence)
        {
            return Json{{"relativePath", evidence.RelativePath}, {"changed", evidence.Changed},
                {"reviewed", evidence.Reviewed ? LiveSummaryJson(*evidence.Reviewed) : Json(nullptr)},
                {"observed", evidence.Observed ? LiveSummaryJson(*evidence.Observed) : Json(nullptr)}};
        }

        Json ExclusionSummaryJson(
            const Infrastructure::Reconciliation::LiveReconciliationExclusionSummary& summary)
        {
            return Json{{"relativePath", summary.RelativePath},
                {"kind", ExcludedKindName(summary.Kind)},
                {"reason", ExclusionReasonName(summary.Reason)}};
        }

        Json LiveExclusionEvidenceJson(
            const Infrastructure::Reconciliation::LiveReconciliationExclusionEvidence& evidence)
        {
            return Json{{"relativePath", evidence.RelativePath}, {"changed", evidence.Changed},
                {"reviewed", evidence.Reviewed ? ExclusionSummaryJson(*evidence.Reviewed) : Json(nullptr)},
                {"observed", evidence.Observed ? ExclusionSummaryJson(*evidence.Observed) : Json(nullptr)}};
        }

        Json SafeDiagnostic(
            std::string_view code,
            std::string_view relativePath = {})
        {
            Json value{{"code", code}};
            if (!relativePath.empty()) value["relativePath"] = relativePath;
            return value;
        }

        std::size_t BoundedTextAdd(std::size_t total, std::size_t amount) noexcept
        {
            return amount > (std::numeric_limits<std::size_t>::max)() - total
                ? (std::numeric_limits<std::size_t>::max)() : total + amount;
        }

        constexpr std::size_t CliPreviewMaxRowsPerArray = 4'096;
        constexpr std::size_t CliPreviewMaxMappedTextBytesPerArray = 1024u * 1024u;

        template<class Range, class Mapper, class Cost>
        Json BoundedPreviewArray(
            const Range& source,
            std::size_t& omittedBeforeJson,
            Mapper&& mapper,
            Cost&& cost)
        {
            Json result = Json::array();
            std::size_t textBytes = 0;
            for (const auto& item : source)
            {
                const std::size_t itemBytes = cost(item);
                if (result.size() >= CliPreviewMaxRowsPerArray ||
                    itemBytes > CliPreviewMaxMappedTextBytesPerArray -
                        std::min(textBytes, CliPreviewMaxMappedTextBytesPerArray))
                {
                    ++omittedBeforeJson;
                    continue;
                }
                result.push_back(mapper(item));
                textBytes += itemBytes;
            }
            return result;
        }

        std::size_t PreviewEntryTextCost(
            const Infrastructure::Reconciliation::ReconciliationPreviewEntry& entry) noexcept
        {
            std::size_t result = entry.RelativePath.size();
            if (entry.RelatedPath) result = BoundedTextAdd(result, entry.RelatedPath->size());
            if (entry.State.DesiredLogicalId) result = BoundedTextAdd(result, entry.State.DesiredLogicalId->size());
            if (entry.State.CurrentPhysicalId) result = BoundedTextAdd(result, entry.State.CurrentPhysicalId->size());
            return result;
        }

        std::size_t LiveEvidenceTextCost(
            const Infrastructure::Reconciliation::LiveReconciliationPathEvidence& entry) noexcept
        {
            std::size_t result = entry.RelativePath.size();
            const auto addSummary = [&](const auto& summary)
            {
                if (!summary) return;
                result = BoundedTextAdd(result, summary->RelativePath.size());
                if (summary->RelatedPath) result = BoundedTextAdd(result, summary->RelatedPath->size());
                if (summary->DesiredLogicalId) result = BoundedTextAdd(result, summary->DesiredLogicalId->size());
                if (summary->CurrentPhysicalId) result = BoundedTextAdd(result, summary->CurrentPhysicalId->size());
            };
            addSummary(entry.Reviewed);
            addSummary(entry.Observed);
            return result;
        }

        Json ScanDiagnosticArray(
            const std::vector<Infrastructure::Filesystem::PhysicalSnapshotDiagnostic>& source,
            std::size_t& omitted)
        {
            return BoundedPreviewArray(source, omitted,
                [](const auto& item) { return SafeDiagnostic(PhysicalDiagnosticName(item.Code), item.RelativePath); },
                [](const auto& item) { return item.RelativePath.size() + 64; });
        }

        struct ReconciliationCliReport final
        {
            Json Fields = Json::object();
            CliExitCode ExitCode = CliExitCode::FilesystemFailure;
            std::string Message = "Read-only reconciliation preview could not be completed.";
            std::optional<Application::Manifest::DesiredManifestValidationResult> DesiredEvidence;
            std::optional<Infrastructure::Reconciliation::ReconciliationPreview> ReviewedEvidence;
            std::optional<Infrastructure::Reconciliation::LiveReconciliationPreviewResult> LiveEvidence;
            std::optional<Infrastructure::Generation::ExactFileCreationIntentPreparationResult> SelectedIntent;
            std::optional<Infrastructure::Generation::LiveExistingFileReplacementResult> UpdateReviewEvidence;
        };

        Json IdentityJson(
            const Infrastructure::Reconciliation::LiveReconciliationIdentity& identity)
        {
            const auto rootDigest = RootIdentityDigest(identity.Root);
            return Json{{"fingerprintVersion", identity.FingerprintVersion},
                {"semanticFingerprint", OptionalHash(identity.SemanticFingerprint)},
                {"rawManifestBlake3", OptionalHash(identity.RawManifestHash)},
                {"workspaceRootIdentityBlake3", rootDigest ? Json(rootDigest->ToHex()) : Json(nullptr)},
                {"scanPolicyVersion", identity.ScanPolicyVersion},
                {"scanLimits", PhysicalLimitsJson(identity.PhysicalLimits)},
                {"previewLimits", PreviewLimitsJson(identity.PreviewLimits)}};
        }

        struct ExistingFileUpdateProjection final
        {
            bool ReadyBatch = false;
            bool NotRequired = false;
            bool ScanAttempted = false;
            std::size_t TargetRowsOmitted = 0;
            std::size_t DiagnosticsOmitted = 0;
        };

        ExistingFileUpdateProjection ProjectExistingFileUpdateReview(
            Json& output,
            const Infrastructure::Generation::LiveExistingFileReplacementResult& result,
            const Application::Manifest::ValidatedDesiredManifest& desired,
            const Infrastructure::Reconciliation::ReconciliationPreview& reviewed)
        {
            using namespace Infrastructure;
            ExistingFileUpdateProjection projection;
            const auto& metrics = result.Metrics();
            projection.ScanAttempted = metrics.PhysicalScanAttempted;
            output["status"] = ExistingFileReplacementStatusName(result.Status());
            output["reason"] = ExistingFileReplacementReasonName(result.Reason());
            output["notRequired"] = false;
            output["limits"] = result.RequestedLimits()
                ? ExistingFileReplacementLimitsJson(*result.RequestedLimits()) : Json(nullptr);
            output["limitsMeaning"] = "requested D2A limits; successful binding used these values";
            const auto projectIdentity = [](const Generation::LiveExistingFileReplacementComparisonIdentity& identity)
            {
                const auto rootDigest = RootIdentityDigest(identity.Root);
                return Json{{"rawManifestBlake3", identity.RawManifestHash.ToHex()},
                    {"c2SemanticFingerprint", identity.C2SemanticFingerprint.ToHex()},
                    {"workspaceRootIdentityBlake3", rootDigest ? Json(rootDigest->ToHex()) : Json(nullptr)},
                    {"c2FingerprintVersion", identity.C2FingerprintVersion},
                    {"scanPolicyVersion", identity.ScanPolicyVersion},
                    {"scanLimits", PhysicalLimitsJson(identity.ScanLimits)},
                    {"previewLimits", PreviewLimitsJson(identity.PreviewLimits)}};
            };
            if (result.Identity())
            {
                const auto& identity = *result.Identity();
                const auto reviewedRootDigest = RootIdentityDigest(identity.Reviewed.Root);
                const auto observedRootDigest = RootIdentityDigest(identity.Observed.Root);
                output["reviewedIdentity"] = projectIdentity(identity.Reviewed);
                output["observedIdentity"] = projectIdentity(identity.Observed);
                // Preserve the original flat names as reviewed-input facts;
                // fresh D2A facts always have explicit observed* names.
                output["rawManifestBlake3"] = identity.Reviewed.RawManifestHash.ToHex();
                output["c2SemanticFingerprint"] = identity.Reviewed.C2SemanticFingerprint.ToHex();
                output["workspaceRootIdentityBlake3"] = reviewedRootDigest
                    ? Json(reviewedRootDigest->ToHex()) : Json(nullptr);
                output["observedRawManifestBlake3"] = identity.Observed.RawManifestHash.ToHex();
                output["observedC2SemanticFingerprint"] = identity.Observed.C2SemanticFingerprint.ToHex();
                output["observedWorkspaceRootIdentityBlake3"] = observedRootDigest
                    ? Json(observedRootDigest->ToHex()) : Json(nullptr);
                output["appliedPolicies"] = {
                    {"desiredManifestPolicyVersion",
                        Application::Manifest::DesiredManifestValidationPolicyVersion},
                    {"desiredValidationLimits", ManifestLimitsJson(desired.AppliedPolicy())},
                    {"reviewedC2FingerprintVersion", identity.Reviewed.C2FingerprintVersion},
                    {"reviewedScanPolicyVersion", identity.Reviewed.ScanPolicyVersion},
                    {"reviewedScanLimits", PhysicalLimitsJson(identity.Reviewed.ScanLimits)},
                    {"reviewedPreviewLimits", PreviewLimitsJson(identity.Reviewed.PreviewLimits)},
                    {"observedC2FingerprintVersion", identity.Observed.C2FingerprintVersion},
                    {"observedScanPolicyVersion", identity.Observed.ScanPolicyVersion},
                    {"observedScanLimits", PhysicalLimitsJson(identity.Observed.ScanLimits)},
                    {"observedPreviewLimits", PreviewLimitsJson(identity.Observed.PreviewLimits)},
                    {"operation", "existing_regular_file_bytes_only"}};
            }
            else
            {
                for (const auto key : {"reviewedIdentity", "observedIdentity", "rawManifestBlake3",
                        "c2SemanticFingerprint", "workspaceRootIdentityBlake3",
                        "observedRawManifestBlake3", "observedC2SemanticFingerprint",
                        "observedWorkspaceRootIdentityBlake3", "appliedPolicies"})
                    output[key] = nullptr;
            }

            Json targets = Json::array();
            std::size_t targetRowsOmitted = 0;
            const auto countAction = [&](Reconciliation::ReconciliationPreviewAction action)
            {
                return static_cast<std::size_t>(std::count_if(
                    reviewed.Entries().begin(), reviewed.Entries().end(),
                    [action](const auto& entry) { return entry.Action == action; }));
            };
            const auto reviewedUpdates = countAction(
                Reconciliation::ReconciliationPreviewAction::UpdateCandidate);
            const auto reviewedCreates = countAction(
                Reconciliation::ReconciliationPreviewAction::CreateCandidate);
            const auto reviewedExtras = countAction(
                Reconciliation::ReconciliationPreviewAction::UnmanagedExtra);
            const auto reviewedUnchanged = countAction(
                Reconciliation::ReconciliationPreviewAction::Unchanged);
            const auto reviewedConflicts = countAction(
                Reconciliation::ReconciliationPreviewAction::Conflict);
            if (result.Status() == Generation::LiveExistingFileReplacementStatus::NotRequired &&
                Details::HasConsistentNotRequiredUpdateEvidence(result) &&
                RootIdentityDigest(result.Identity()->Reviewed.Root) &&
                RootIdentityDigest(result.Identity()->Observed.Root) &&
                metrics.DeferredCreateCandidates == reviewedCreates &&
                metrics.InformationalUnmanagedExtras == reviewedExtras)
            {
                projection.NotRequired = true;
                output["notRequired"] = true;
                output["orderedTargetsSourceCount"] = 0;
            }
            else if (result.Status() == Generation::LiveExistingFileReplacementStatus::Ready)
            {
                const bool consistent = Details::HasConsistentReadyUpdateEvidence(result) &&
                    RootIdentityDigest(result.Identity()->Reviewed.Root).has_value() &&
                    RootIdentityDigest(result.Identity()->Observed.Root).has_value() &&
                    metrics.ReviewedUpdateCandidates == reviewedUpdates &&
                    metrics.DeferredCreateCandidates == reviewedCreates &&
                    metrics.InformationalUnmanagedExtras == reviewedExtras;
                if (consistent)
                {
                    const auto& prepared = *result.Prepared();
                    const auto& record = *prepared.Record();
                    const auto& provenance = *prepared.Provenance();
                    const auto& d1Targets = provenance.Targets();
                    targets = BoundedPreviewArray(d1Targets, targetRowsOmitted,
                        [](const auto& target)
                        {
                            return Json{{"relativePath", target.RelativePath()},
                                {"desiredLogicalId", target.DesiredLogicalId()},
                                {"currentPhysicalId", target.ObservedPhysicalId()},
                                {"operation", "replace_existing_regular_file_bytes"},
                                {"before", {{"sizeBytes", target.BeforeSize()},
                                    {"rawBlake3", target.BeforeBlake3().ToHex()}}},
                                {"after", {{"sizeBytes", target.AfterSize()},
                                    {"rawBlake3", target.AfterBlake3().ToHex()}}}};
                        },
                        [](const auto& target)
                        {
                            return target.RelativePath().size() +
                                target.DesiredLogicalId().size() +
                                target.ObservedPhysicalId().size() + 256;
                        });
                    projection.ReadyBatch = true;
                    output["d1BatchBlake3"] = provenance.BatchIdentity().ToHex();
                    output["v1JournalVersion"] = record.Version();
                    output["journalPayloadIntegrityBlake3"] = record.IntegrityBlake3();
                    output["journalEncodedBytes"] = prepared.EncodedBytesRequired();
                    output["journalEncodedBlake3"] = prepared.EncodedBytesBlake3()->ToHex();
                    output["rawManifestBlake3"] = provenance.RawManifestHash().ToHex();
                    output["c2SemanticFingerprint"] = provenance.C2SemanticFingerprint().ToHex();
                    const auto rootDigest = RootIdentityDigest(result.Identity()->Reviewed.Root);
                    output["workspaceRootIdentityBlake3"] = rootDigest
                        ? Json(rootDigest->ToHex()) : Json(nullptr);
                    const auto observedRootDigest = RootIdentityDigest(result.Identity()->Observed.Root);
                    output["observedWorkspaceRootIdentityBlake3"] = observedRootDigest
                        ? Json(observedRootDigest->ToHex()) : Json(nullptr);
                    output["orderedTargetsSourceCount"] = d1Targets.size();
                    output["changedTargetCount"] = provenance.ChangedEntryCount();
                    output["noOpEntryCount"] = provenance.NoOpEntryCount();
                    output["defaultStreamScope"] = {
                        {"journalBytes", "exact_default_stream_before_and_after_bytes"},
                        {"preservesAclTimestampsAttributesOrAds", false},
                        {"historicalOwnershipOrApprovalEstablished", false}};
                }
                else
                {
                    output["status"] = "unverifiable";
                    output["reason"] = "codec_bridge_failed";
                    output["notRequired"] = false;
                }
            }
            else if (result.Status() == Generation::LiveExistingFileReplacementStatus::NotRequired)
            {
                output["status"] = "unverifiable";
                output["reason"] = "codec_bridge_failed";
                output["notRequired"] = false;
            }
            else if (result.Status() == Generation::LiveExistingFileReplacementStatus::Ready)
            {
                output["status"] = "unverifiable";
                output["reason"] = "codec_bridge_failed";
                output["notRequired"] = false;
            }
            if (output["orderedTargetsSourceCount"].is_null() && projection.NotRequired)
                output["orderedTargetsSourceCount"] = 0;
            output["orderedTargets"] = std::move(targets);
            projection.TargetRowsOmitted = targetRowsOmitted;
            output["orderedTargetsReturned"] = output["orderedTargets"].size();
            output["orderedTargetsOmitted"] = targetRowsOmitted;

            const auto& diagnostics = result.Diagnostics();
            std::size_t diagnosticRowsOmitted = 0;
            output["diagnostics"] = BoundedPreviewArray(diagnostics, diagnosticRowsOmitted,
                [](const auto& diagnostic)
                {
                    return SafeDiagnostic(ExistingFileReplacementReasonName(diagnostic.Reason),
                        diagnostic.RelativePath);
                },
                [](const auto& diagnostic) { return diagnostic.RelativePath.size() + 64; });
            output["diagnosticsSourceCount"] = BoundedTextAdd(
                diagnostics.size(), metrics.DiagnosticsOmitted);
            output["diagnosticsReturned"] = output["diagnostics"].size();
            output["diagnosticsOmitted"] = BoundedTextAdd(
                metrics.DiagnosticsOmitted, diagnosticRowsOmitted);
            projection.DiagnosticsOmitted = output["diagnosticsOmitted"].get<std::size_t>();
            output["metrics"] = {
                {"d2aFreshScanAttempted", metrics.PhysicalScanAttempted},
                {"d2aPhysicalScanMetricsAvailable", metrics.PhysicalScanMetricsAvailable},
                {"d2aPhysicalScan", metrics.PhysicalScanMetricsAvailable
                    ? SnapshotMetricsJson(metrics.PhysicalScan) : Json(nullptr)},
                {"d2aRebuiltPreviewAttempted", metrics.RebuiltPreviewAttempted},
                {"d2aRebuiltPreviewMetricsAvailable", metrics.RebuiltPreviewMetricsAvailable},
                {"d2aRebuiltPreview", metrics.RebuiltPreviewMetricsAvailable
                    ? PreviewMetricsJson(metrics.RebuiltPreview) : Json(nullptr)},
                {"candidateClassificationAttempted", metrics.CandidateClassificationAttempted},
                {"candidateClassificationComplete", metrics.CandidateClassificationComplete},
                {"candidateEntriesExamined", metrics.CandidateClassificationAttempted
                    ? Json(metrics.CandidateEntriesExamined) : Json(nullptr)},
                {"freshUnchangedEntriesObserved", metrics.CandidateClassificationAttempted
                    ? Json(metrics.CandidateUnchangedEntriesObserved) : Json(nullptr)},
                {"freshConflictsObserved", metrics.CandidateClassificationAttempted
                    ? Json(metrics.CandidateConflictsObserved) : Json(nullptr)},
                {"freshReviewedUpdateCandidates", metrics.CandidateClassificationAttempted
                    ? Json(metrics.ReviewedUpdateCandidates) : Json(nullptr)},
                {"freshDeferredCreateCandidates", metrics.CandidateClassificationAttempted
                    ? Json(metrics.DeferredCreateCandidates) : Json(nullptr)},
                {"freshInformationalUnmanagedExtras", metrics.CandidateClassificationAttempted
                    ? Json(metrics.InformationalUnmanagedExtras) : Json(nullptr)},
                {"targetVerificationMetricsAvailable", metrics.TargetVerificationMetricsAvailable},
                {"targetFilesVerified", metrics.TargetVerificationMetricsAvailable
                    ? Json(metrics.TargetFilesVerified) : Json(nullptr)},
                {"targetBytesRead", metrics.TargetVerificationMetricsAvailable
                    ? Json(metrics.TargetBytesRead) : Json(nullptr)},
                {"targetBytesCompared", metrics.TargetVerificationMetricsAvailable
                    ? Json(metrics.TargetBytesCompared) : Json(nullptr)},
                {"d2aDiagnosticsOmitted", metrics.DiagnosticsOmitted}};
            output["deferredScope"] = {
                {"source", "reviewed_c2_preview"},
                {"reviewedUpdateCandidates", reviewedUpdates},
                {"deferredCreateCandidates", reviewedCreates},
                {"informationalUnmanagedExtras", reviewedExtras},
                {"unchangedEntries", reviewedUnchanged},
                {"conflicts", reviewedConflicts},
                {"unmanagedExtrasAreInformational", true},
                {"createsAreDeferred", true}, {"deletesAreNotInferred", true}};
            output["freshD2aScope"] = metrics.CandidateClassificationAttempted
                ? Json{{"source", "fresh_d2a_rebuilt_preview"},
                    {"classificationComplete", metrics.CandidateClassificationComplete},
                    {"entriesExamined", metrics.CandidateEntriesExamined},
                    {"reviewedUpdateCandidates", metrics.ReviewedUpdateCandidates},
                    {"deferredCreateCandidates", metrics.DeferredCreateCandidates},
                    {"informationalUnmanagedExtras", metrics.InformationalUnmanagedExtras},
                    {"unchangedEntriesObserved", metrics.CandidateUnchangedEntriesObserved},
                    {"conflictsObserved", metrics.CandidateConflictsObserved}}
                : Json(nullptr);
            return projection;
        }

        ReconciliationCliReport BuildReconciliationCliReport(
            const std::filesystem::path& workspace,
            const std::filesystem::path& manifestFile,
            const std::optional<std::string>& selectedCreatePath,
            bool reviewExistingFileUpdates,
            const std::vector<std::string>& explicitScopeExclusions = {})
        {
            namespace Manifest = Application::Manifest;
            namespace Filesystem = Infrastructure::Filesystem;
            namespace Generation = Infrastructure::Generation;
            namespace Reconciliation = Infrastructure::Reconciliation;
            namespace Validation = Infrastructure::Validation;

            const Validation::DesiredManifestValidationLimits validationLimits;
            Filesystem::PhysicalSnapshotLimits scanLimits;
            scanLimits.ExplicitScopeExclusions = explicitScopeExclusions;
            const Reconciliation::ReconciliationPreviewLimits previewLimits;
            auto validated = Validation::DesiredManifestValidator{}.ValidateFile(
                manifestFile, validationLimits);
            const auto validationStatus = validated.Status();
            const auto* desired = validated.Desired();

            Json validationDiagnostics = Json::array();
            std::size_t validationDiagnosticsOmitted = 0;
            validationDiagnostics = BoundedPreviewArray(validated.Diagnostics(),
                validationDiagnosticsOmitted,
                [](const auto& item) { return SafeDiagnostic(ManifestDiagnosticName(item.Code)); },
                [](const auto&) { return std::size_t{64}; });
            validationDiagnosticsOmitted = BoundedTextAdd(
                validationDiagnosticsOmitted, validated.Metrics().DiagnosticsOmitted);

            Json fields = {
                {"reportSchemaVersion", 1},
                {"operationName", "reconcile-preview"},
                {"validatedManifest", {
                    {"status", ManifestValidationStatusName(validationStatus)},
                    {"policyVersion", Manifest::DesiredManifestValidationPolicyVersion},
                    {"version", desired ? Json(desired->Version()) : Json(nullptr)},
                    {"rawManifestBlake3", desired ? Json(desired->RawManifestHash().ToHex()) : Json(nullptr)},
                    {"appliedLimits", ManifestLimitsJson(Manifest::DesiredManifestValidationPolicy{})},
                    {"metrics", {
                        {"inputBytesRead", validated.Metrics().InputBytesRead},
                        {"inputBytesValidated", validated.Metrics().InputBytesValidated},
                        {"validatedFileObservationCount", desired != nullptr ? Json(1) : Json(0)},
                        {"desiredContentBytesRetained", validated.Metrics().DesiredContentBytesRetained},
                        {"resourceDeclarations", validated.Metrics().ResourceDeclarations},
                        {"relationshipDeclarations", validated.Metrics().RelationshipDeclarations},
                        {"structuralEvents", validated.Metrics().StructuralEvents},
                        {"diagnosticsOmitted", validationDiagnosticsOmitted}}},
                    {"diagnosticsSourceCount", BoundedTextAdd(
                        validated.Diagnostics().size(), validated.Metrics().DiagnosticsOmitted)},
                    {"diagnosticsReturned", validationDiagnostics.size()},
                    {"diagnosticsOmitted", validationDiagnosticsOmitted},
                    {"diagnostics", std::move(validationDiagnostics)}}},
                {"initialScan", {
                    {"status", "not_run"}, {"policyVersion",
                        Filesystem::PhysicalSnapshotPolicyVersionFor(scanLimits)},
                    {"appliedLimits", PhysicalLimitsJson(scanLimits)},
                    {"metrics", nullptr}, {"diagnosticsSourceCount", nullptr},
                    {"diagnosticsReturned", 0}, {"diagnosticsOmitted", 0},
                    {"diagnostics", Json::array()}}},
                {"reviewedPreview", {
                    {"status", "not_run"},
                    {"fingerprintVersion", Reconciliation::ReconciliationPreview::FingerprintVersion()},
                    {"semanticFingerprint", nullptr}, {"rawManifestBlake3", nullptr},
                    {"workspaceRootIdentityBlake3", nullptr},
                    {"scanPolicyVersion",
                        Filesystem::PhysicalSnapshotPolicyVersionFor(scanLimits)},
                    {"scanLimits", PhysicalLimitsJson(scanLimits)},
                    {"previewLimits", PreviewLimitsJson(previewLimits)},
                    {"metrics", nullptr}, {"actionCounts", Json::object()},
                    {"entriesSourceCount", nullptr}, {"entriesReturned", 0}, {"entriesOmitted", 0},
                    {"entries", Json::array()}, {"exclusionsSourceCount", nullptr},
                    {"exclusionsReturned", 0}, {"exclusionsOmitted", 0},
                    {"exclusions", Json::array()}, {"diagnosticsSourceCount", nullptr},
                    {"diagnosticsReturned", 0}, {"diagnosticsOmitted", 0},
                    {"diagnostics", Json::array()}}},
                {"liveRevalidation", {
                    {"status", "not_run"}, {"reason", "none"},
                    {"scopeComparisonMatches", false},
                    {"exactRawManifestProvenanceMatches", false},
                    {"reviewedIdentity", nullptr}, {"observedIdentity", nullptr},
                    {"metrics", nullptr}, {"pathEvidenceSourceCount", nullptr},
                    {"pathEvidenceEngineReturned", nullptr},
                    {"pathEvidenceEngineOmitted", nullptr}, {"pathEvidenceReturned", 0},
                    {"pathEvidenceOmitted", 0}, {"pathEvidence", Json::array()},
                    {"exclusionEvidenceSourceCount", nullptr},
                    {"exclusionEvidenceEngineReturned", nullptr},
                    {"exclusionEvidenceEngineOmitted", nullptr},
                    {"exclusionEvidenceReturned", 0}, {"exclusionEvidenceOmitted", 0},
                    {"exclusionEvidence", Json::array()}, {"diagnosticsSourceCount", nullptr},
                    {"diagnosticsReturned", 0}, {"diagnosticsOmitted", 0},
                    {"diagnostics", Json::array()}}},
                {"identityMeaning", "workspaceRootIdentityBlake3 is BLAKE3 over the domain tag bf-cli-workspace-root-identity-v1 followed by uint64 little-endian length-prefixed root version, canonical root path, and physical ID. It is a locator identity digest, not authentication."},
                {"observationScope", "The manifest file is not silently excluded. If it is inside the workspace, it is observed by the physical scan and may appear as an unmanaged extra."},
                {"authority", { {"established", false}, {"approvalRequired", false},
                    {"executionAuthority", false}, {"nativeDestinationAvailabilityVerified", false},
                    {"freshAfterReturn", false} }},
                {"interpretation", "C1 performs one bounded manifest-file validation read; the initial C2 build and C3 rescan reuse that owned validated input and do not reread the external manifest path. Matching semantic and raw identities identify only this bounded observation interval. This is not authentication, approval, an executable plan, or proof of native absence. A later guarded operation must reread the manifest and rebuild its own evidence."},
                {"output", {{"status", "complete"}, {"truncated", false},
                    {"reviewableHandoff", false}, {"maxSerializedBytes", MaxRecoveryJsonDocumentBytes},
                    {"maxMappedRowsPerArray", CliPreviewMaxRowsPerArray},
                    {"maxMappedTextBytesPerArray", CliPreviewMaxMappedTextBytesPerArray}}}};

            ReconciliationCliReport report;
            report.Fields = std::move(fields);
            if (reviewExistingFileUpdates)
            {
                report.Fields["updateBatchReview"] = {
                    {"status", "not_run"}, {"reason", "none"},
                    {"scope", "all_reviewed_existing_regular_file_update_candidates"},
                    {"reviewable", false}, {"notRequired", false},
                    {"d1BatchBlake3", nullptr}, {"v1JournalVersion", nullptr},
                    {"journalPayloadIntegrityBlake3", nullptr},
                    {"journalEncodedBytes", nullptr}, {"journalEncodedBlake3", nullptr},
                    {"rawManifestBlake3", nullptr}, {"c2SemanticFingerprint", nullptr},
                    {"workspaceRootIdentityBlake3", nullptr},
                    {"orderedTargetsSourceCount", nullptr}, {"orderedTargetsReturned", 0},
                    {"orderedTargetsOmitted", 0}, {"orderedTargets", Json::array()},
                    {"deferredScope", nullptr}, {"appliedPolicies", nullptr},
                    {"limits", nullptr}, {"metrics", nullptr},
                    {"diagnosticsSourceCount", nullptr}, {"diagnosticsReturned", 0},
                    {"diagnosticsOmitted", 0}, {"diagnostics", Json::array()},
                    {"executionAuthority", false}, {"approvalEstablished", false},
                    {"journalPublished", false}, {"freshAfterReturn", false}};
                report.Fields["observationCounts"] = {
                    {"manifestValidatedEvidenceObservations", desired != nullptr ? Json(1) : Json(0)},
                    {"manifestFileReadAttemptCount", nullptr},
                    {"manifestInputBytesRead", validated.Metrics().InputBytesRead},
                    {"workspaceFullScans", {{"initialC2", 0}, {"c3Revalidation", 0},
                        {"d2aUpdateBinding", 0}, {"total", 0}}}};
            }
            if (selectedCreatePath)
            {
                report.Fields["selectedCreationIntent"] = {
                    {"preparationAttempted", false},
                    {"status", "not_run"}, {"reason", "preview_not_ready"},
                    {"reviewable", false}, {"selectedRelativePath", *selectedCreatePath},
                    {"desiredLogicalId", nullptr}, {"desiredKind", nullptr},
                    {"preimage", {{"requiredState", "absent"},
                        {"snapshotObservation", nullptr},
                        {"nativeAbsenceVerified", false}}},
                    {"desiredSizeBytes", nullptr}, {"desiredBlake3", nullptr},
                    {"intentIdentity", nullptr}, {"rawManifestBlake3", nullptr},
                    {"c2SemanticFingerprint", nullptr},
                    {"parentsSourceCount", nullptr}, {"parentsReturned", 0},
                    {"parentsOmitted", 0}, {"parents", Json::array()},
                    {"deferredScope", nullptr}, {"appliedPolicies", nullptr},
                    {"limits", nullptr}, {"metrics", nullptr},
                    {"authority", {{"established", false},
                        {"nativeAbsenceVerified", false}, {"reusable", false}}}};
            }
            if (desired != nullptr)
                report.Fields["validatedManifest"]["appliedLimits"] =
                    ManifestLimitsJson(desired->AppliedPolicy());
            if (validationStatus != Manifest::DesiredManifestValidationStatus::Ready || desired == nullptr)
            {
                report.ExitCode = validationStatus == Manifest::DesiredManifestValidationStatus::Incomplete
                    ? CliExitCode::PartialExecution : CliExitCode::FilesystemFailure;
                report.Message = "Desired manifest validation did not produce ready evidence.";
                return report;
            }

            if (reviewExistingFileUpdates)
            {
                auto& counts = report.Fields["observationCounts"]["workspaceFullScans"];
                counts["initialC2"] = 1;
                counts["total"] = 1;
            }
            auto snapshot = Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(workspace, scanLimits);
            report.Fields["initialScan"]["status"] = PhysicalSnapshotStatusName(snapshot.Status);
            report.Fields["initialScan"]["metrics"] = SnapshotMetricsJson(snapshot.Metrics);
            std::size_t scanDiagnosticsOmitted = 0;
            report.Fields["initialScan"]["diagnostics"] = ScanDiagnosticArray(
                snapshot.Diagnostics, scanDiagnosticsOmitted);
            scanDiagnosticsOmitted = BoundedTextAdd(scanDiagnosticsOmitted,
                snapshot.Metrics.DiagnosticsOmitted);
            report.Fields["initialScan"]["diagnosticsSourceCount"] = BoundedTextAdd(
                snapshot.Diagnostics.size(), snapshot.Metrics.DiagnosticsOmitted);
            report.Fields["initialScan"]["diagnosticsReturned"] =
                report.Fields["initialScan"]["diagnostics"].size();
            report.Fields["initialScan"]["diagnosticsOmitted"] = scanDiagnosticsOmitted;
            const auto rootDigest = RootIdentityDigest(snapshot.Root);
            report.Fields["reviewedPreview"]["workspaceRootIdentityBlake3"] =
                rootDigest ? Json(rootDigest->ToHex()) : Json(nullptr);

            auto preview = Reconciliation::ReconciliationPreviewBuilder{}.Build(
                validated, snapshot, previewLimits);
            report.Fields["reviewedPreview"]["status"] = ReconciliationStatusName(preview.Status());
            report.Fields["reviewedPreview"]["semanticFingerprint"] =
                OptionalHash(preview.SemanticFingerprint());
            report.Fields["reviewedPreview"]["rawManifestBlake3"] = OptionalHash(preview.RawManifestHash());
            report.Fields["reviewedPreview"]["scanPolicyVersion"] = preview.ScanPolicyVersion();
            report.Fields["reviewedPreview"]["scanLimits"] = PhysicalLimitsJson(preview.AppliedScanLimits());
            report.Fields["reviewedPreview"]["previewLimits"] = PreviewLimitsJson(preview.AppliedPreviewLimits());
            report.Fields["reviewedPreview"]["metrics"] = PreviewMetricsJson(preview.Metrics());
            std::size_t previewEntriesOmitted = 0;
            report.Fields["reviewedPreview"]["entries"] = BoundedPreviewArray(
                preview.Entries(), previewEntriesOmitted,
                [](const auto& item) { return PreviewEntryJson(item); },
                [](const auto& item) { return PreviewEntryTextCost(item); });
            report.Fields["reviewedPreview"]["entriesSourceCount"] = preview.Entries().size();
            report.Fields["reviewedPreview"]["entriesReturned"] =
                report.Fields["reviewedPreview"]["entries"].size();
            report.Fields["reviewedPreview"]["entriesOmitted"] = previewEntriesOmitted;
            std::size_t previewExclusionsOmitted = 0;
            report.Fields["reviewedPreview"]["exclusions"] = BoundedPreviewArray(
                preview.Exclusions(), previewExclusionsOmitted,
                [](const auto& item) { return PreviewExclusionJson(item); },
                [](const auto& item) { return item.RelativePath.size() + 32; });
            report.Fields["reviewedPreview"]["exclusionsSourceCount"] = preview.Exclusions().size();
            report.Fields["reviewedPreview"]["exclusionsReturned"] =
                report.Fields["reviewedPreview"]["exclusions"].size();
            report.Fields["reviewedPreview"]["exclusionsOmitted"] = previewExclusionsOmitted;
            std::map<std::string, std::size_t> actionCounts;
            for (const auto& item : preview.Entries()) ++actionCounts[ReconciliationActionName(item.Action)];
            report.Fields["reviewedPreview"]["actionCounts"] = Json::object();
            for (const auto& [name, count] : actionCounts)
                report.Fields["reviewedPreview"]["actionCounts"][name] = count;
            std::size_t previewDiagnosticsOmitted = 0;
            report.Fields["reviewedPreview"]["diagnostics"] = BoundedPreviewArray(
                preview.Diagnostics(), previewDiagnosticsOmitted,
                [](const auto& item) { return SafeDiagnostic(ReconciliationDiagnosticName(item.Code), item.RelativePath); },
                [](const auto& item) { return item.RelativePath.size() + 64; });
            previewDiagnosticsOmitted = BoundedTextAdd(previewDiagnosticsOmitted,
                preview.Metrics().DiagnosticsOmitted);
            report.Fields["reviewedPreview"]["diagnosticsSourceCount"] = BoundedTextAdd(
                preview.Diagnostics().size(), preview.Metrics().DiagnosticsOmitted);
            report.Fields["reviewedPreview"]["diagnosticsReturned"] =
                report.Fields["reviewedPreview"]["diagnostics"].size();
            report.Fields["reviewedPreview"]["diagnosticsOmitted"] = previewDiagnosticsOmitted;

            if (snapshot.Status != Filesystem::PhysicalSnapshotStatus::Complete)
            {
                report.ExitCode = snapshot.Status == Filesystem::PhysicalSnapshotStatus::Incomplete
                    ? CliExitCode::PartialExecution : CliExitCode::FilesystemFailure;
                report.Message = "The initial physical observation was not complete.";
                return report;
            }
            if (!preview.IsValid() || preview.Status() != Reconciliation::ReconciliationPreviewStatus::Ready)
            {
                report.ExitCode = preview.Status() == Reconciliation::ReconciliationPreviewStatus::Incomplete
                    ? CliExitCode::PartialExecution : CliExitCode::FilesystemFailure;
                report.Message = "The initial reconciliation preview is not ready.";
                return report;
            }

            if (reviewExistingFileUpdates)
            {
                auto& counts = report.Fields["observationCounts"]["workspaceFullScans"];
                counts["c3Revalidation"] = 1;
                counts["total"] = 2;
            }
            auto live = Reconciliation::LiveReconciliationPreviewBuilder{}.Revalidate(
                validated, preview, workspace);
            auto& liveJson = report.Fields["liveRevalidation"];
            liveJson["status"] = LiveReconciliationStatusName(live.Status());
            liveJson["scopeComparisonMatches"] = live.ScopeComparisonMatches();
            liveJson["exactRawManifestProvenanceMatches"] = live.ExactRawManifestProvenanceMatches();
            liveJson["reviewedIdentity"] = live.ReviewedIdentity()
                ? IdentityJson(*live.ReviewedIdentity()) : Json(nullptr);
            liveJson["observedIdentity"] = live.ObservedIdentity()
                ? IdentityJson(*live.ObservedIdentity()) : Json(nullptr);
            const auto& liveMetrics = live.Metrics();
            liveJson["metrics"] = {
                {"physicalScan", SnapshotMetricsJson(liveMetrics.PhysicalScan)},
                {"rebuiltPreview", PreviewMetricsJson(liveMetrics.RebuiltPreview)},
                {"reviewedEntries", liveMetrics.ReviewedEntries},
                {"observedEntries", liveMetrics.ObservedEntries},
                {"comparedPaths", liveMetrics.ComparedPaths},
                {"pathEvidenceReturnedByEngine", liveMetrics.PathEvidenceReturned},
                {"pathEvidenceOmittedByEngine", liveMetrics.PathEvidenceOmitted},
                {"reviewedExclusions", liveMetrics.ReviewedExclusions},
                {"observedExclusions", liveMetrics.ObservedExclusions},
                {"exclusionEvidenceReturnedByEngine", liveMetrics.ExclusionEvidenceReturned},
                {"exclusionEvidenceOmittedByEngine", liveMetrics.ExclusionEvidenceOmitted},
                {"unresolvedCreateCandidates", liveMetrics.UnresolvedCreateCandidates},
                {"informationalUpdateCandidates", liveMetrics.InformationalUpdateCandidates},
                {"diagnosticsOmitted", liveMetrics.DiagnosticsOmitted},
                {"upstreamDiagnosticsOmitted", liveMetrics.UpstreamDiagnosticsOmitted},
                {"retainedTextBytes", liveMetrics.RetainedTextBytes}};
            liveJson["upstreamDiagnosticsOmitted"] = liveMetrics.UpstreamDiagnosticsOmitted;
            liveJson["pathEvidenceEngineReturned"] = live.PathEvidence().size();
            liveJson["pathEvidenceEngineOmitted"] = liveMetrics.PathEvidenceOmitted;
            std::size_t livePathsOmitted = 0;
            liveJson["pathEvidence"] = BoundedPreviewArray(live.PathEvidence(), livePathsOmitted,
                [](const auto& item) { return LivePathEvidenceJson(item); },
                [](const auto& item) { return LiveEvidenceTextCost(item); });
            liveJson["pathEvidenceSourceCount"] = BoundedTextAdd(
                live.PathEvidence().size(), liveMetrics.PathEvidenceOmitted);
            liveJson["pathEvidenceReturned"] = liveJson["pathEvidence"].size();
            liveJson["pathEvidenceOmitted"] = BoundedTextAdd(
                liveMetrics.PathEvidenceOmitted, livePathsOmitted);
            liveJson["exclusionEvidenceEngineReturned"] = live.ExclusionEvidence().size();
            liveJson["exclusionEvidenceEngineOmitted"] = liveMetrics.ExclusionEvidenceOmitted;
            std::size_t liveExclusionsOmitted = 0;
            liveJson["exclusionEvidence"] = BoundedPreviewArray(live.ExclusionEvidence(),
                liveExclusionsOmitted,
                [](const auto& item) { return LiveExclusionEvidenceJson(item); },
                [](const auto& item) { return item.RelativePath.size() * 3 + 32; });
            liveJson["exclusionEvidenceSourceCount"] = BoundedTextAdd(
                live.ExclusionEvidence().size(), liveMetrics.ExclusionEvidenceOmitted);
            liveJson["exclusionEvidenceReturned"] = liveJson["exclusionEvidence"].size();
            liveJson["exclusionEvidenceOmitted"] = BoundedTextAdd(
                liveMetrics.ExclusionEvidenceOmitted, liveExclusionsOmitted);
            std::size_t liveDiagnosticsOmitted = 0;
            liveJson["diagnostics"] = BoundedPreviewArray(live.Diagnostics(),
                liveDiagnosticsOmitted,
                [](const auto& item) { return SafeDiagnostic(
                    LiveReconciliationReasonName(item.Reason), item.RelativePath); },
                [](const auto& item) { return item.RelativePath.size() + 64; });
            liveDiagnosticsOmitted = BoundedTextAdd(liveDiagnosticsOmitted,
                liveMetrics.DiagnosticsOmitted);
            liveJson["diagnosticsSourceCount"] = BoundedTextAdd(
                live.Diagnostics().size(), liveMetrics.DiagnosticsOmitted);
            liveJson["diagnosticsReturned"] = liveJson["diagnostics"].size();
            liveJson["diagnosticsOmitted"] = liveDiagnosticsOmitted;
            liveJson["reason"] = live.Diagnostics().empty()
                ? "none" : LiveReconciliationReasonName(live.Diagnostics().front().Reason);

            const bool liveMatched =
                live.Status() == Reconciliation::LiveReconciliationStatus::Match &&
                live.ScopeComparisonMatches() && live.ExactRawManifestProvenanceMatches();
            std::size_t selectedParentsOmitted = 0;
            bool selectedIntentSucceeded = false;
            std::optional<Generation::ExactFileCreationIntentPreparationResult>
                preparedSelectedIntent;
            if (selectedCreatePath)
            {
                auto& selectedJson = report.Fields["selectedCreationIntent"];
                if (liveMatched)
                {
                    auto prepared = Generation::ExactFileCreationIntentPreparer{}.Prepare(
                        validated, preview, *selectedCreatePath);
                    selectedJson["preparationAttempted"] = true;
                    if (prepared.Status == Generation::ExactFileCreationIntentStatus::Ready &&
                        !prepared.Succeeded())
                    {
                        selectedJson["status"] = "blocked";
                        selectedJson["reason"] = "preview_evidence_inconsistent";
                    }
                    else
                    {
                        selectedJson["status"] = CreationIntentStatusName(prepared.Status);
                        selectedJson["reason"] = prepared.Failure
                            ? CreationIntentErrorName(prepared.Failure->Code) : "none";
                    }

                    if (prepared.Succeeded())
                    {
                        const auto& intent = *prepared.Intent;
                        const auto& binding = intent.Binding();
                        selectedIntentSucceeded = true;
                        selectedJson["preimage"]["snapshotObservation"] =
                            intent.DestinationObservation() ==
                                Generation::ExactFileCreationObservedDestination::NotObservedInSnapshot
                            ? "not_observed_in_snapshot" : "not_applicable";
                        selectedJson["desiredLogicalId"] = intent.DesiredLogicalId();
                        selectedJson["desiredKind"] = "regular_file";
                        selectedJson["desiredSizeBytes"] = intent.DesiredSize();
                        selectedJson["desiredBlake3"] = intent.DesiredBlake3().ToHex();
                        selectedJson["intentIdentity"] = OptionalHash(intent.IntentIdentity());
                        selectedJson["rawManifestBlake3"] = binding.RawManifestHash.ToHex();
                        selectedJson["c2SemanticFingerprint"] = binding.C2SemanticFingerprint.ToHex();
                        selectedJson["parents"] = BoundedPreviewArray(
                            intent.ParentDirectories(), selectedParentsOmitted,
                            [](const auto& parent)
                            {
                                return Json{{"relativePath", parent.RelativePath},
                                    {"physicalId", parent.ObservedPhysicalId},
                                    {"kind", PhysicalKindName(parent.Kind)}};
                            },
                            [](const auto& parent)
                            {
                                return parent.RelativePath.size() +
                                    parent.ObservedPhysicalId.size() + 24;
                            });
                        selectedJson["parentsSourceCount"] = intent.ParentDirectories().size();
                        selectedJson["parentsReturned"] = selectedJson["parents"].size();
                        selectedJson["parentsOmitted"] = selectedParentsOmitted;
                        selectedJson["deferredScope"] = CreationIntentDeferredScopeJson(
                            intent.DeferredScope());
                        selectedJson["appliedPolicies"] = {
                            {"desiredManifestPolicyVersion", binding.DesiredManifestPolicyVersion},
                            {"desiredValidationLimits", ManifestLimitsJson(binding.DesiredValidationLimits)},
                            {"c2FingerprintVersion", binding.C2FingerprintVersion},
                            {"scanPolicyVersion", binding.ScanPolicyVersion},
                            {"scanLimits", PhysicalLimitsJson(binding.ScanLimits)},
                            {"previewLimits", PreviewLimitsJson(binding.PreviewLimits)}};
                        selectedJson["limits"] = CreationIntentLimitsJson(intent.Limits());
                        selectedJson["metrics"] = CreationIntentMetricsJson(intent.Metrics());
                        preparedSelectedIntent.emplace(std::move(prepared));
                    }
                }
            }

            bool updateBatchReviewReady = false;
            bool updateBatchReviewNotRequired = false;
            std::size_t updateTargetsOmitted = 0;
            std::size_t updateDiagnosticsOmitted = 0;
            if (reviewExistingFileUpdates && liveMatched)
            {
                Generation::LiveExistingFileReplacementLimits updateLimits;
                auto update = Generation::LiveExistingFileReplacementPreparer{}
                    .PrepareExistingFileUpdates(validated, preview, workspace, updateLimits);
                auto& updateJson = report.Fields["updateBatchReview"];
                auto projection = ProjectExistingFileUpdateReview(
                    updateJson, update, *validated.Desired(), preview);
                updateTargetsOmitted = projection.TargetRowsOmitted;
                updateDiagnosticsOmitted = projection.DiagnosticsOmitted;
                updateBatchReviewReady = projection.ReadyBatch;
                updateBatchReviewNotRequired = projection.NotRequired;
                updateJson["reviewable"] = projection.ReadyBatch;
                auto& counts = report.Fields["observationCounts"]["workspaceFullScans"];
                counts["d2aUpdateBinding"] = projection.ScanAttempted ? 1 : 0;
                counts["total"] = BoundedTextAdd(
                    BoundedTextAdd(counts["initialC2"].get<std::size_t>(),
                        counts["c3Revalidation"].get<std::size_t>()),
                    projection.ScanAttempted ? 1 : 0);

                if (!projection.ReadyBatch && !projection.NotRequired)
                {
                    switch (update.Status())
                    {
                    case Generation::LiveExistingFileReplacementStatus::Incomplete:
                    case Generation::LiveExistingFileReplacementStatus::Changed:
                        report.ExitCode = CliExitCode::PartialExecution;
                        break;
                    case Generation::LiveExistingFileReplacementStatus::Blocked:
                    case Generation::LiveExistingFileReplacementStatus::Unsupported:
                    case Generation::LiveExistingFileReplacementStatus::Unverifiable:
                    case Generation::LiveExistingFileReplacementStatus::Ready:
                    case Generation::LiveExistingFileReplacementStatus::NotRequired:
                        report.ExitCode = CliExitCode::FilesystemFailure;
                        break;
                    }
                }
                report.UpdateReviewEvidence.emplace(std::move(update));
            }

            const bool upstreamTruncated = validationDiagnosticsOmitted != 0 ||
                scanDiagnosticsOmitted != 0 || previewEntriesOmitted != 0 ||
                previewExclusionsOmitted != 0 || previewDiagnosticsOmitted != 0 ||
                liveMetrics.PathEvidenceOmitted != 0 ||
                liveMetrics.ExclusionEvidenceOmitted != 0 ||
                livePathsOmitted != 0 || liveExclusionsOmitted != 0 ||
                liveDiagnosticsOmitted != 0 ||
                liveMetrics.UpstreamDiagnosticsOmitted != 0 ||
                selectedParentsOmitted != 0 || updateTargetsOmitted != 0 ||
                updateDiagnosticsOmitted != 0;
            report.ExitCode = Details::ReconciliationPreviewExitCode(
                live.Status(), live.ScopeComparisonMatches(),
                live.ExactRawManifestProvenanceMatches(), upstreamTruncated);
            if (reviewExistingFileUpdates && liveMatched &&
                !updateBatchReviewReady && !updateBatchReviewNotRequired)
            {
                const auto updateStatus = report.Fields["updateBatchReview"].value(
                    "status", std::string("unverifiable"));
                report.ExitCode = updateStatus == "incomplete" || updateStatus == "changed"
                    ? CliExitCode::PartialExecution : CliExitCode::FilesystemFailure;
            }
            bool reviewable = Details::ReconciliationPreviewHandoffAllowed(
                report.ExitCode, report.ExitCode == CliExitCode::Success,
                liveMatched, upstreamTruncated);
            if (selectedCreatePath && liveMatched && !selectedIntentSucceeded)
            {
                const auto status = report.Fields["selectedCreationIntent"].value(
                    "status", std::string("not_run"));
                report.ExitCode = status == "incomplete"
                    ? CliExitCode::PartialExecution : CliExitCode::FilesystemFailure;
                reviewable = false;
            }
            const bool selectedIntentFailedAfterMatch =
                selectedCreatePath.has_value() && liveMatched && !selectedIntentSucceeded;
            const bool updateBatchFailedAfterMatch = reviewExistingFileUpdates && liveMatched &&
                !updateBatchReviewReady && !updateBatchReviewNotRequired;
            report.Fields["output"]["reviewableHandoff"] = reviewable;
            if (selectedCreatePath)
                report.Fields["selectedCreationIntent"]["reviewable"] =
                    reviewable && selectedIntentSucceeded;
            if (report.ExitCode == CliExitCode::Success)
            {
                report.Message = "Read-only reconciliation preview matched during the bounded scan interval.";
            }
            else if (report.ExitCode == CliExitCode::PartialExecution)
            {
                report.Message = "Reconciliation evidence changed or output was incomplete; rebuild and review the complete bounded result.";
            }
            else
            {
                report.ExitCode = CliExitCode::FilesystemFailure;
                report.Message = selectedIntentFailedAfterMatch
                    ? "The selected create intent could not be prepared from the matched preview."
                    : updateBatchFailedAfterMatch
                        ? "The existing-file update batch could not be completely verified under the bounded policy."
                        : "Live reconciliation could not be verified under the bounded policy.";
            }
            if (liveMatched && selectedIntentSucceeded && preparedSelectedIntent)
            {
                report.DesiredEvidence.emplace(std::move(validated));
                report.ReviewedEvidence.emplace(std::move(preview));
                report.LiveEvidence.emplace(std::move(live));
                report.SelectedIntent.emplace(std::move(*preparedSelectedIntent));
            }
            if (reviewExistingFileUpdates && liveMatched && report.UpdateReviewEvidence)
            {
                report.DesiredEvidence.emplace(std::move(validated));
                report.ReviewedEvidence.emplace(std::move(preview));
                report.LiveEvidence.emplace(std::move(live));
            }
            return report;
        }

        Details::BoundedJsonArrayResult BoundReconciliationPreviewOutput(
            Json& document, CliResult& result)
        {
            auto& preview = document["reconciliationPreview"];
            const CliExitCode originalCode = result.Code;
            const std::string originalMessage = result.Message;
            const bool initiallyReviewable = preview["output"].value(
                "reviewableHandoff", false);
            const bool hasSelectedCreationIntent = preview.contains("selectedCreationIntent") &&
                preview["selectedCreationIntent"].is_object();
            const bool initiallySelectedReviewable = hasSelectedCreationIntent &&
                preview["selectedCreationIntent"].value("reviewable", false);
            const bool hasUpdateBatchReview = preview.contains("updateBatchReview") &&
                preview["updateBatchReview"].is_object();
            const bool initiallyUpdateBatchReviewable = hasUpdateBatchReview &&
                preview["updateBatchReview"].value("reviewable", false);
            std::optional<std::size_t> selectedParentsArrayIndex;
            std::optional<std::size_t> updateTargetsArrayIndex;
            std::optional<std::size_t> updateDiagnosticsArrayIndex;
            std::vector<Details::BoundedJsonArraySpec> arrays = {
                {Json::json_pointer("/reconciliationPreview/validatedManifest/diagnostics"),
                    preview["validatedManifest"].value("diagnosticsOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/initialScan/diagnostics"),
                    preview["initialScan"].value("diagnosticsOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/reviewedPreview/entries"),
                    preview["reviewedPreview"].value("entriesOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/reviewedPreview/exclusions"),
                    preview["reviewedPreview"].value("exclusionsOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/reviewedPreview/diagnostics"),
                    preview["reviewedPreview"].value("diagnosticsOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/liveRevalidation/pathEvidence"),
                    preview["liveRevalidation"].value("pathEvidenceOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/liveRevalidation/exclusionEvidence"),
                    preview["liveRevalidation"].value("exclusionEvidenceOmitted", std::size_t{0})},
                {Json::json_pointer("/reconciliationPreview/liveRevalidation/diagnostics"),
                    preview["liveRevalidation"].value("diagnosticsOmitted", std::size_t{0})}};
            if (hasSelectedCreationIntent)
            {
                selectedParentsArrayIndex = arrays.size();
                arrays.push_back({
                    Json::json_pointer("/reconciliationPreview/selectedCreationIntent/parents"),
                    preview["selectedCreationIntent"].value("parentsOmitted", std::size_t{0})});
            }
            if (hasUpdateBatchReview)
            {
                updateTargetsArrayIndex = arrays.size();
                arrays.push_back({
                    Json::json_pointer("/reconciliationPreview/updateBatchReview/orderedTargets"),
                    preview["updateBatchReview"].value("orderedTargetsOmitted", std::size_t{0})});
                updateDiagnosticsArrayIndex = arrays.size();
                arrays.push_back({
                    Json::json_pointer("/reconciliationPreview/updateBatchReview/diagnostics"),
                    preview["updateBatchReview"].value("diagnosticsOmitted", std::size_t{0})});
            }

            const auto setCounts = [](Json& root, std::string_view objectName,
                std::string_view returnedName, std::string_view omittedName,
                std::size_t returned, std::size_t omitted)
            {
                root["reconciliationPreview"][objectName][returnedName] = returned;
                root["reconciliationPreview"][objectName][omittedName] = omitted;
            };
            const auto setOutcome = [&](Json& value, bool omitted)
            {
                const bool keepBlocked = originalCode == CliExitCode::FilesystemFailure;
                result.Code = omitted && !keepBlocked
                    ? CliExitCode::PartialExecution : originalCode;
                result.Message = omitted && !keepBlocked
                    ? "Reconciliation preview output is incomplete; it is not a complete review handoff."
                    : originalMessage;
                value["status"] = StatusFor(result.Code);
                value["exitCode"] = static_cast<int>(result.Code);
                if (!result.Message.empty()) value["message"] = result.Message;
                else value.erase("message");
            };
            const auto hasUpstreamDiagnosticsOmission = [](const Json& live) noexcept
            {
                if (!live.is_object() || !live.contains("upstreamDiagnosticsOmitted"))
                    return false;
                const auto& count = live["upstreamDiagnosticsOmitted"];
                if (count.is_number_unsigned()) return count.get<std::size_t>() != 0;
                if (count.is_number_integer()) return count.get<std::int64_t>() > 0;
                return false;
            };
            const auto setReturnedAndOmittedFromSource = [&](Json& value,
                std::string_view objectName, std::string_view sourceName,
                std::string_view returnedName, std::string_view omittedName)
            {
                const Json& sourceCount = value["reconciliationPreview"][objectName][sourceName];
                std::size_t omitted = 0;
                if (sourceCount.is_number_unsigned())
                    omitted = sourceCount.get<std::size_t>();
                else if (sourceCount.is_number_integer() &&
                    sourceCount.get<std::int64_t>() >= 0)
                    omitted = static_cast<std::size_t>(sourceCount.get<std::int64_t>());
                setCounts(value, objectName, returnedName, omittedName, 0, omitted);
            };
            const auto clearEvidenceArrays = [&](Json& value)
            {
                for (const auto& spec : arrays)
                    value[spec.Pointer] = Json::array();
                setReturnedAndOmittedFromSource(value, "validatedManifest",
                    "diagnosticsSourceCount", "diagnosticsReturned", "diagnosticsOmitted");
                setReturnedAndOmittedFromSource(value, "initialScan",
                    "diagnosticsSourceCount", "diagnosticsReturned", "diagnosticsOmitted");
                setReturnedAndOmittedFromSource(value, "reviewedPreview",
                    "entriesSourceCount", "entriesReturned", "entriesOmitted");
                setReturnedAndOmittedFromSource(value, "reviewedPreview",
                    "exclusionsSourceCount", "exclusionsReturned", "exclusionsOmitted");
                setReturnedAndOmittedFromSource(value, "reviewedPreview",
                    "diagnosticsSourceCount", "diagnosticsReturned", "diagnosticsOmitted");
                setReturnedAndOmittedFromSource(value, "liveRevalidation",
                    "pathEvidenceSourceCount", "pathEvidenceReturned", "pathEvidenceOmitted");
                setReturnedAndOmittedFromSource(value, "liveRevalidation",
                    "exclusionEvidenceSourceCount", "exclusionEvidenceReturned", "exclusionEvidenceOmitted");
                setReturnedAndOmittedFromSource(value, "liveRevalidation",
                    "diagnosticsSourceCount", "diagnosticsReturned", "diagnosticsOmitted");
                if (hasSelectedCreationIntent)
                    setReturnedAndOmittedFromSource(value, "selectedCreationIntent",
                        "parentsSourceCount", "parentsReturned", "parentsOmitted");
                if (hasUpdateBatchReview)
                {
                    setReturnedAndOmittedFromSource(value, "updateBatchReview",
                        "orderedTargetsSourceCount", "orderedTargetsReturned", "orderedTargetsOmitted");
                    setReturnedAndOmittedFromSource(value, "updateBatchReview",
                        "diagnosticsSourceCount", "diagnosticsReturned", "diagnosticsOmitted");
                }
            };
            const auto setExactSerializedByteCount = [&](Json& value) -> std::string
            {
                auto& output = value["reconciliationPreview"]["output"];
                std::size_t claimedBytes = (std::numeric_limits<std::size_t>::max)();
                for (std::size_t attempt = 0; attempt < 5; ++attempt)
                {
                    output["serializedBytes"] = claimedBytes;
                    std::string serialized = value.dump(-1, ' ', false,
                        Json::error_handler_t::replace);
                    if (serialized.size() >
                        (std::numeric_limits<std::size_t>::max)() -
                            RecoveryJsonPhysicalNewlineBytes)
                        return {};
                    const std::size_t actualBytes = serialized.size() +
                        RecoveryJsonPhysicalNewlineBytes;
                    if (actualBytes == claimedBytes)
                        return serialized;
                    claimedBytes = actualBytes;
                }
                return {};
            };
            auto bounded = Details::BoundOrderedJsonArrays(document, arrays,
                MaxRecoveryJsonDocumentBytes,
                [&](Json& value, const std::vector<std::size_t>& returned,
                    const std::vector<std::size_t>& omittedByOutput,
                    bool truncated, bool reserve)
                {
                    const auto& source = value["reconciliationPreview"];
                    const auto omitted = [&](std::size_t index)
                    {
                        const auto upstream = arrays[index].UpstreamOmitted;
                        return omittedByOutput[index] >
                                (std::numeric_limits<std::size_t>::max)() - upstream
                            ? (std::numeric_limits<std::size_t>::max)()
                            : upstream + omittedByOutput[index];
                    };
                    const auto countValue = [&](std::size_t index, bool isReturned)
                    {
                        return reserve
                            ? (std::numeric_limits<std::size_t>::max)()
                            : (isReturned ? returned[index] : omitted(index));
                    };
                    setCounts(value, "validatedManifest", "diagnosticsReturned",
                        "diagnosticsOmitted", countValue(0, true), countValue(0, false));
                    setCounts(value, "initialScan", "diagnosticsReturned",
                        "diagnosticsOmitted", countValue(1, true), countValue(1, false));
                    setCounts(value, "reviewedPreview", "entriesReturned",
                        "entriesOmitted", countValue(2, true), countValue(2, false));
                    setCounts(value, "reviewedPreview", "exclusionsReturned",
                        "exclusionsOmitted", countValue(3, true), countValue(3, false));
                    setCounts(value, "reviewedPreview", "diagnosticsReturned",
                        "diagnosticsOmitted", countValue(4, true), countValue(4, false));
                    setCounts(value, "liveRevalidation", "pathEvidenceReturned",
                        "pathEvidenceOmitted", countValue(5, true), countValue(5, false));
                    setCounts(value, "liveRevalidation", "exclusionEvidenceReturned",
                        "exclusionEvidenceOmitted", countValue(6, true), countValue(6, false));
                    setCounts(value, "liveRevalidation", "diagnosticsReturned",
                        "diagnosticsOmitted", countValue(7, true), countValue(7, false));
                    if (selectedParentsArrayIndex)
                    {
                        const auto index = *selectedParentsArrayIndex;
                        setCounts(value, "selectedCreationIntent", "parentsReturned",
                            "parentsOmitted", countValue(index, true), countValue(index, false));
                    }
                    if (updateTargetsArrayIndex)
                    {
                        setCounts(value, "updateBatchReview", "orderedTargetsReturned",
                            "orderedTargetsOmitted", countValue(*updateTargetsArrayIndex, true),
                            countValue(*updateTargetsArrayIndex, false));
                    }
                    if (updateDiagnosticsArrayIndex)
                    {
                        setCounts(value, "updateBatchReview", "diagnosticsReturned",
                            "diagnosticsOmitted", countValue(*updateDiagnosticsArrayIndex, true),
                            countValue(*updateDiagnosticsArrayIndex, false));
                    }

                    bool anyOmitted = false;
                    for (std::size_t index = 0; index < arrays.size(); ++index)
                        anyOmitted = anyOmitted || omitted(index) != 0;
                    anyOmitted = Details::ReconciliationPreviewOutputOmitted(
                        anyOmitted,
                        hasUpstreamDiagnosticsOmission(source["liveRevalidation"]),
                        truncated, false);
                    const bool reportReady =
                        source["liveRevalidation"].value("status", "not_run") == "match" &&
                        source["liveRevalidation"].value("scopeComparisonMatches", false) &&
                        source["liveRevalidation"].value("exactRawManifestProvenanceMatches", false) &&
                        source["reviewedPreview"].value("status", "not_run") == "ready" &&
                        source["validatedManifest"].value("status", "not_run") == "ready";
                    value["reconciliationPreview"]["output"]["status"] =
                        anyOmitted ? "truncated" : "complete";
                    value["reconciliationPreview"]["output"]["truncated"] = anyOmitted;
                    const bool handoffAllowed =
                        Details::ReconciliationPreviewHandoffAllowed(
                            originalCode, initiallyReviewable, reportReady, anyOmitted);
                    value["reconciliationPreview"]["output"]["reviewableHandoff"] =
                        handoffAllowed;
                    if (hasSelectedCreationIntent)
                        value["reconciliationPreview"]["selectedCreationIntent"]["reviewable"] =
                            initiallySelectedReviewable && handoffAllowed &&
                            value["reconciliationPreview"]["selectedCreationIntent"].value(
                                "status", "not_run") == "ready";
                    if (hasUpdateBatchReview)
                    {
                        const auto& update = value["reconciliationPreview"]["updateBatchReview"];
                        value["reconciliationPreview"]["updateBatchReview"]["reviewable"] =
                            initiallyUpdateBatchReviewable && handoffAllowed &&
                            update.value("status", "not_run") == "ready" &&
                            update.contains("d1BatchBlake3") &&
                            update["d1BatchBlake3"].is_string();
                    }
                    value["reconciliationPreview"]["output"]["maxSerializedBytes"] =
                        Details::MaxSchemaV1RecoveryJsonBytes;
                    value["reconciliationPreview"]["output"]["serializedBytes"] =
                        reserve ? Json((std::numeric_limits<std::size_t>::max)()) : Json(0);
                    setOutcome(value, anyOmitted);
                });

            bool anyOmitted = false;
            for (std::size_t index = 0; index < arrays.size(); ++index)
            {
                const std::size_t omitted = arrays[index].UpstreamOmitted +
                    (index < bounded.OmittedByOutput.size()
                        ? bounded.OmittedByOutput[index] : 0);
                anyOmitted = anyOmitted || omitted != 0;
            }
            anyOmitted = Details::ReconciliationPreviewOutputOmitted(
                anyOmitted,
                hasUpstreamDiagnosticsOmission(preview["liveRevalidation"]),
                bounded.Truncated, !bounded.Fits);
            if (!bounded.Fits)
            {
                clearEvidenceArrays(document);
                auto& output = document["reconciliationPreview"]["output"];
                output["status"] = "truncated";
                output["truncated"] = true;
                output["reviewableHandoff"] = false;
                output["metadataFallback"] = true;
                if (hasSelectedCreationIntent)
                    preview["selectedCreationIntent"]["reviewable"] = false;
                if (hasUpdateBatchReview)
                    preview["updateBatchReview"]["reviewable"] = false;
            }
            if (anyOmitted)
            {
                setOutcome(document, true);
            }
            std::string serialized = setExactSerializedByteCount(document);
            if (serialized.empty() || serialized.size() +
                RecoveryJsonPhysicalNewlineBytes > Details::MaxSchemaV1RecoveryJsonBytes)
            {
                setOutcome(document, true);
                clearEvidenceArrays(document);
                auto& output = document["reconciliationPreview"]["output"];
                output["status"] = "truncated";
                output["truncated"] = true;
                output["reviewableHandoff"] = false;
                output["metadataFallback"] = true;
                output["outputError"] = "metadata_limit";
                if (hasSelectedCreationIntent)
                    preview["selectedCreationIntent"]["reviewable"] = false;
                if (hasUpdateBatchReview)
                    preview["updateBatchReview"]["reviewable"] = false;
                serialized = setExactSerializedByteCount(document);
            }
            if (serialized.empty() || serialized.size() +
                RecoveryJsonPhysicalNewlineBytes > Details::MaxSchemaV1RecoveryJsonBytes)
            {
                // This fixed envelope is reconciliation-specific and keeps a
                // nonreviewable, non-authoritative incomplete/blocked outcome.
                const CliExitCode fallbackCode = originalCode == CliExitCode::FilesystemFailure
                    ? originalCode : CliExitCode::PartialExecution;
                result.Code = fallbackCode;
                result.Message = "Reconciliation preview metadata exceeded its fixed output bound.";
                document = {
                    {"schemaVersion", 1}, {"operation", "reconcile-preview"},
                    {"status", StatusFor(fallbackCode)},
                    {"exitCode", static_cast<int>(fallbackCode)},
                    {"workspaceChanged", false}, {"approvalRequired", false},
                    {"message", result.Message}, {"operations", Json::array()},
                    {"diagnostics", Json::array()},
                    {"reconciliationPreview", {
                        {"reportSchemaVersion", 1},
                        {"validatedManifest", {{"status", "unavailable"}}},
                        {"initialScan", {{"status", "unavailable"}}},
                        {"reviewedPreview", {{"status", "unavailable"}}},
                        {"liveRevalidation", {{"status", "unavailable"}}},
                        {"authority", {{"established", false},
                            {"approvalRequired", false}, {"executionAuthority", false},
                            {"nativeDestinationAvailabilityVerified", false},
                            {"freshAfterReturn", false}}},
                        {"output", {{"status", "truncated"}, {"truncated", true},
                            {"reviewableHandoff", false},
                            {"maxSerializedBytes", Details::MaxSchemaV1RecoveryJsonBytes},
                            {"serializedBytes", (std::numeric_limits<std::size_t>::max)()},
                            {"outputError", "metadata_limit"}}}}}};
                if (hasUpdateBatchReview)
                {
                    document["reconciliationPreview"]["updateBatchReview"] = {
                        {"status", "unavailable"}, {"reason", "metadata_limit"},
                        {"scope", "all_reviewed_existing_regular_file_update_candidates"},
                        {"reviewable", false}, {"notRequired", false},
                        {"d1BatchBlake3", nullptr}, {"v1JournalVersion", nullptr},
                        {"journalPayloadIntegrityBlake3", nullptr},
                        {"journalEncodedBytes", nullptr}, {"journalEncodedBlake3", nullptr},
                        {"rawManifestBlake3", nullptr}, {"c2SemanticFingerprint", nullptr},
                        {"workspaceRootIdentityBlake3", nullptr},
                        {"orderedTargetsSourceCount", nullptr}, {"orderedTargetsReturned", 0},
                        {"orderedTargetsOmitted", 0}, {"orderedTargets", Json::array()},
                        {"executionAuthority", false}, {"approvalEstablished", false},
                        {"journalPublished", false}, {"freshAfterReturn", false}};
                }
                serialized = setExactSerializedByteCount(document);
            }
            document["reconciliationPreview"]["output"]["serializedBytes"] =
                serialized.size() + RecoveryJsonPhysicalNewlineBytes;
            return bounded;
        }

        bool IsCompleteReviewableReconciliationProjection(
            const ReconciliationCliReport& report)
        {
            if (report.ExitCode != CliExitCode::Success ||
                !report.Fields.is_object() ||
                !report.Fields.value("output", Json::object()).value(
                    "reviewableHandoff", false) ||
                !report.Fields.value("selectedCreationIntent", Json::object()).value(
                    "reviewable", false))
                return false;

#ifndef BOOTSTRAPFORGE_CLI_VERSION
#define BOOTSTRAPFORGE_CLI_VERSION "0.0.0"
#endif
            CliResult projectedResult = Result(report.ExitCode, report.Message);
            Json document = {
                {"schemaVersion", 1},
                {"application", "BootstrapForge"},
                {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                {"operation", "reconcile-preview"},
                {"status", StatusFor(projectedResult.Code)},
                {"exitCode", static_cast<int>(projectedResult.Code)},
                {"workspaceChanged", false},
                {"approvalRequired", false},
                {"summary", {{"planned", 0}, {"completed", 0},
                    {"skipped", 0}, {"failed", 0}, {"notExecuted", 0}}},
                {"operations", Json::array()},
                {"diagnostics", Json::array()},
                {"message", report.Message},
                {"reconciliationPreview", report.Fields}};
            BoundRecoveryJsonMessage(document);
            const auto bounded = BoundReconciliationPreviewOutput(document, projectedResult);
            if (!bounded.Fits || projectedResult.Code != CliExitCode::Success ||
                !document["reconciliationPreview"]["output"].value(
                    "reviewableHandoff", false) ||
                !document["reconciliationPreview"]["selectedCreationIntent"].value(
                    "reviewable", false))
                return false;
            const std::string serialized = document.dump(-1, ' ', false,
                Json::error_handler_t::replace);
            if (serialized.size() > MaxRecoveryJsonDocumentBytes -
                    RecoveryJsonPhysicalNewlineBytes)
                return false;
            return document["reconciliationPreview"]["output"].value(
                    "serializedBytes", std::size_t{0}) ==
                serialized.size() + RecoveryJsonPhysicalNewlineBytes;
        }

        bool IsCompleteReviewableUpdateProjection(
            const ReconciliationCliReport& report)
        {
            if (report.ExitCode != CliExitCode::Success || !report.Fields.is_object() ||
                !report.Fields.value("output", Json::object()).value(
                    "reviewableHandoff", false) ||
                !report.Fields.contains("updateBatchReview") ||
                !report.UpdateReviewEvidence || !report.DesiredEvidence ||
                !report.ReviewedEvidence || !report.LiveEvidence)
                return false;
            const auto& update = report.Fields["updateBatchReview"];
            if (!update.is_object() || !update.value("reviewable", false) ||
                update.value("status", std::string{}) != "ready" ||
                update.value("orderedTargetsOmitted", std::size_t{1}) != 0 ||
                update.value("diagnosticsOmitted", std::size_t{1}) != 0 ||
                update.value("orderedTargetsSourceCount", std::size_t{0}) == 0 ||
                update.value("orderedTargetsReturned", std::size_t{0}) !=
                    update.value("orderedTargetsSourceCount", std::size_t{1}) ||
                update["orderedTargets"].size() !=
                    update.value("orderedTargetsSourceCount", std::size_t{0}) ||
                report.LiveEvidence->Status() !=
                    Infrastructure::Reconciliation::LiveReconciliationStatus::Match ||
                !report.LiveEvidence->ScopeComparisonMatches() ||
                !report.LiveEvidence->ExactRawManifestProvenanceMatches() ||
                report.UpdateReviewEvidence->Status() !=
                    Infrastructure::Generation::LiveExistingFileReplacementStatus::Ready)
                return false;

#ifndef BOOTSTRAPFORGE_CLI_VERSION
#define BOOTSTRAPFORGE_CLI_VERSION "0.0.0"
#endif
            CliResult projected = Result(report.ExitCode, report.Message);
            Json document = {
                {"schemaVersion", 1}, {"application", "BootstrapForge"},
                {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                {"operation", "reconcile-preview"},
                {"status", StatusFor(projected.Code)},
                {"exitCode", static_cast<int>(projected.Code)},
                {"workspaceChanged", false}, {"approvalRequired", false},
                {"summary", {{"planned", 0}, {"completed", 0},
                    {"skipped", 0}, {"failed", 0}, {"notExecuted", 0}}},
                {"operations", Json::array()}, {"diagnostics", Json::array()},
                {"message", report.Message}, {"reconciliationPreview", report.Fields}};
            BoundRecoveryJsonMessage(document);
            const auto bounded = BoundReconciliationPreviewOutput(document, projected);
            if (!bounded.Fits || projected.Code != CliExitCode::Success ||
                !document["reconciliationPreview"]["output"].value(
                    "reviewableHandoff", false) ||
                !document["reconciliationPreview"]["updateBatchReview"].value(
                    "reviewable", false))
                return false;
            const std::string serialized = document.dump(-1, ' ', false,
                Json::error_handler_t::replace);
            return serialized.size() <= MaxRecoveryJsonDocumentBytes -
                    RecoveryJsonPhysicalNewlineBytes &&
                document["reconciliationPreview"]["output"].value(
                    "serializedBytes", std::size_t{0}) ==
                    serialized.size() + RecoveryJsonPhysicalNewlineBytes;
        }

        Json GuardedObservedMetricsJson(
            const Infrastructure::Generation::GuardedFileCreationObservedMetrics& actual)
        {
            Json result = Json::object();
            result["scan"] = actual.Scan
                ? Json{{"fullScopeScanBytes", actual.Scan->FullScopeScanBytes}} : Json(nullptr);
            result["transfers"] = actual.Transfers
                ? Json{{"journalBytesRead", actual.Transfers->JournalBytesRead},
                    {"journalBytesWritten", actual.Transfers->JournalBytesWritten},
                    {"targetBytesRead", actual.Transfers->TargetBytesRead},
                    {"targetBytesWritten", actual.Transfers->TargetBytesWritten}} : Json(nullptr);
            result["codec"] = actual.Codec
                ? Json{{"inputSpanBytes", actual.Codec->CodecInputSpanBytes}} : Json(nullptr);
            result["directory"] = actual.Directory
                ? Json{{"entriesParsed", actual.Directory->EntriesParsed},
                    {"recordBytesParsed", actual.Directory->RecordBytesParsed},
                    {"queryCalls", actual.Directory->QueryCalls},
                    {"queryBufferBytesProvided", actual.Directory->QueryBufferBytesProvided},
                    {"nativeNameProbes", actual.Directory->NativeNameProbes}} : Json(nullptr);
            result["streamMetadata"] = actual.StreamMetadata
                ? Json{{"queryCalls", actual.StreamMetadata->QueryCalls},
                    {"parsedBytes", actual.StreamMetadata->ParsedBytes}} : Json(nullptr);
            result["metadataText"] = actual.MetadataText
                ? Json{{"retainedTextBytes", actual.MetadataText->TextBytesRetained}} : Json(nullptr);
            return result;
        }

        Json GuardedPhaseBudgetJson(
            const Infrastructure::Generation::GuardedFileCreationPhaseBudget& budget)
        {
            if (!budget.Available) return nullptr;
            return Json{{"fullScopeScanBytes", budget.FullScopeScanBytes},
                {"journalTransferBytes", budget.JournalTransferBytes},
                {"targetTransferBytes", budget.TargetTransferBytes},
                {"codecInputSpanBytes", budget.CodecInputSpanBytes},
                {"directoryEntries", budget.DirectoryEntries},
                {"directoryRecordBytes", budget.DirectoryRecordBytes},
                {"directoryQueryCalls", budget.DirectoryQueryCalls},
                {"directoryQueryBufferBytes", budget.DirectoryQueryBufferBytes},
                {"nativeNameProbes", budget.NativeNameProbes
                    ? Json(*budget.NativeNameProbes) : Json(nullptr)},
                {"streamMetadataQueryCalls", budget.StreamMetadataQueryCalls},
                {"streamMetadataBufferBytes", budget.StreamMetadataBufferBytes},
                {"additionalConcurrentHandlesPeak", budget.AdditionalConcurrentHandlesPeak},
                {"additionalRetainedHandlesAfterPhase", budget.AdditionalRetainedHandlesAfterPhase},
                {"metadataTextBytes", budget.MetadataTextBytes}};
        }

        Json GuardedCreationResourcePlanJson(
            const Infrastructure::Generation::GuardedFileCreationResourcePlan& plan)
        {
            Json phases = Json::array();
            constexpr std::array<const char*, 6> phaseNames = {
                "initial_binding", "intent_record_publication", "target_stage_preparation",
                "stage_bound_record_publication", "destination_installation", "final_verification"};
            for (std::size_t index = 0; index < plan.Phases.size(); ++index)
            {
                phases.push_back({{"phase", phaseNames[index]},
                    {"reserved", GuardedPhaseBudgetJson(plan.Phases[index])}});
            }
            return Json{{"available", plan.Available},
                {"laterPhasesProvisional", plan.LaterPhasesProvisional},
                {"resultMetadataBytesCap", plan.ResultMetadataBytesCap},
                {"prospectiveIntentRecordEncodedBytes", plan.ProspectiveIntentRecordEncodedBytes
                    ? Json(*plan.ProspectiveIntentRecordEncodedBytes) : Json(nullptr)},
                {"prospectiveStageBoundRecordEncodedBytes", plan.ProspectiveStageBoundRecordEncodedBytes
                    ? Json(*plan.ProspectiveStageBoundRecordEncodedBytes) : Json(nullptr)},
                {"prospectivePairEncodedBytes", plan.ProspectivePairEncodedBytes
                    ? Json(*plan.ProspectivePairEncodedBytes) : Json(nullptr)},
                {"baseConcurrentHandlesReserved", plan.BaseConcurrentHandlesReserved},
                {"baseRetainedHandlesReserved", plan.BaseRetainedHandlesReserved},
                {"postStageScanDiagnosticsPerPass", plan.PostStageScanDiagnosticsPerPass},
                {"postStageScanDiagnosticPathBytesPerPass", plan.PostStageScanDiagnosticPathBytesPerPass},
                {"preInstallScanDiagnosticsPerPass", plan.PreInstallScanDiagnosticsPerPass},
                {"preInstallScanDiagnosticPathBytesPerPass", plan.PreInstallScanDiagnosticPathBytesPerPass},
                {"phases", std::move(phases)},
                {"operationTotal", GuardedPhaseBudgetJson(plan.OperationTotal)}};
        }

        Json GuardedJournalProgressJson(
            const Infrastructure::Generation::GuardedFileCreationJournalProgress& progress)
        {
            return Json{{"temporaryCreated", progress.TemporaryCreated},
                {"writeStarted", progress.WriteStarted}, {"flushed", progress.Flushed},
                {"temporaryBytesVerified", progress.TemporaryBytesVerified},
                {"renameAttempted", progress.RenameAttempted},
                {"renameSucceeded", progress.RenameSucceeded},
                {"publishedBytesVerified", progress.PublishedBytesVerified},
                {"pinned", progress.Pinned},
                {"finalVerificationAttempted", progress.FinalVerificationAttempted},
                {"finalVerificationSucceeded", progress.FinalVerificationSucceeded},
                {"temporaryResidualPossible", progress.TemporaryResidualPossible},
                {"publicationUncertain", progress.PublicationUncertain}};
        }

        Json GuardedCreationResultJson(
            const Infrastructure::Generation::GuardedFileCreationResult& result,
            std::string_view operationId,
            std::string_view selectedPath,
            const std::optional<Domain::Types::Hash>& expectedManifest,
            const std::optional<Domain::Types::Hash>& expectedReconciliation,
            const std::optional<Domain::Types::Hash>& expectedIntent,
            std::optional<std::string_view> workspaceRootDigest)
        {
            using namespace Infrastructure::Generation;
            Json approvals = Json::object();
            constexpr std::array<const char*, 6> approvalNames = {
                "batch", "selectedFile", "protocol", "intentRecordPublication",
                "stageBoundRecordPublication", "destinationInstallation"};
            for (std::size_t index = 0; index < result.ApprovalInvocations.size(); ++index)
                approvals[approvalNames[index]] = result.ApprovalInvocations[index];

            Json phases = Json::array();
            constexpr std::array<const char*, 6> workPhaseNames = {
                "initial_binding", "intent_record_publication", "target_stage_preparation",
                "stage_bound_record_publication", "destination_installation", "final_verification"};
            for (std::size_t index = 0; index < result.PhaseMetrics.size(); ++index)
            {
                phases.push_back({{"phase", workPhaseNames[index]},
                    {"actual", GuardedObservedMetricsJson(result.PhaseMetrics[index].Actual)},
                    {"reserved", GuardedPhaseBudgetJson(result.PhaseMetrics[index].Reserved)}});
            }

            Json diagnostics = Json::array();
            const std::size_t count = std::min(result.DiagnosticCount,
                result.Diagnostics.size());
            for (std::size_t index = 0; index < count; ++index)
            {
                const auto& diagnostic = result.Diagnostics[index];
                diagnostics.push_back({{"reason", GuardedCreationReasonToken(diagnostic.Reason)},
                    {"phase", GuardedCreationFailurePhaseToken(diagnostic.Phase)},
                    {"relativePath", diagnostic.RelativePath.empty()
                        ? Json(nullptr) : Json(diagnostic.RelativePath)}});
            }

            const bool confirmedWorkspaceChange = result.IntentRecord.TemporaryCreated ||
                result.IntentRecord.RenameSucceeded || result.TargetStage.Created ||
                result.StageBoundRecord.TemporaryCreated ||
                result.StageBoundRecord.RenameSucceeded || result.Installation.RenameSucceeded;
            const bool possibleWorkspaceChange = GuardedCreationHasPossibleEffects(result);
            Json locators = nullptr;
            if (result.Locators.Available)
            {
                locators = Json{{"selectedRelativePath", result.Locators.SelectedRelativePath},
                    {"intentRecordRelativePath", result.Locators.IntentRecordRelativePath},
                    {"stageRecordRelativePath", result.Locators.StageRecordRelativePath},
                    {"intentTemporaryRelativePath", result.Locators.IntentTemporaryRelativePath},
                    {"stageRecordTemporaryRelativePath", result.Locators.StageRecordTemporaryRelativePath},
                    {"targetStageRelativePath", result.Locators.TargetStageRelativePath}};
            }

            Json deferred = nullptr;
            if (result.DeferredScope)
            {
                deferred = Json{{"previewEntries", result.DeferredScope->PreviewEntries},
                    {"otherCreateCandidates", result.DeferredScope->OtherCreateCandidates},
                    {"deferredUpdateCandidates", result.DeferredScope->DeferredUpdateCandidates},
                    {"unchangedEntries", result.DeferredScope->UnchangedEntries},
                    {"informationalUnmanagedExtras", result.DeferredScope->InformationalUnmanagedExtras}};
            }

            return Json{{"reportSchemaVersion", 1},
                {"operationId", operationId},
                {"status", GuardedCreationStatusToken(result.Status)},
                {"reason", GuardedCreationReasonToken(result.Reason)},
                {"failurePhase", GuardedCreationFailurePhaseToken(result.FailurePhase)},
                {"deniedAtPhase", result.DeniedAtPhase
                    ? Json(GuardedApprovalPhaseToken(*result.DeniedAtPhase)) : Json(nullptr)},
                {"selectedRelativePath", selectedPath},
                {"locators", std::move(locators)},
                {"workspaceRootIdentityBlake3", workspaceRootDigest
                    ? Json(*workspaceRootDigest) : Json(nullptr)},
                {"expectedIdentity", {
                    {"manifestBlake3", expectedManifest ? Json(expectedManifest->ToHex()) : Json(nullptr)},
                    {"reconciliationBlake3", expectedReconciliation ? Json(expectedReconciliation->ToHex()) : Json(nullptr)},
                    {"creationIntentBlake3", expectedIntent ? Json(expectedIntent->ToHex()) : Json(nullptr)}}},
                {"observedIdentity", {
                    {"manifestBlake3", OptionalHash(result.RawManifestHash)},
                    {"reconciliationBlake3", OptionalHash(result.C2SemanticFingerprint)},
                    {"creationIntentBlake3", OptionalHash(result.E2IntentIdentity)},
                    {"intentRecordPayloadIntegrityBlake3", OptionalHash(result.IntentPayloadIntegrityBlake3)},
                    {"intentRecordFullEncodedBlake3", OptionalHash(result.IntentFullEncodedBlake3)},
                    {"stageBoundRecordPayloadIntegrityBlake3", OptionalHash(result.StageBoundPayloadIntegrityBlake3)},
                    {"stageBoundRecordFullEncodedBlake3", OptionalHash(result.StageBoundFullEncodedBlake3)}}},
                {"deferredScope", std::move(deferred)},
                {"approvals", {{"invocations", std::move(approvals)},
                    {"allSixInvokedExactlyOnce", std::all_of(
                        result.ApprovalInvocations.begin(), result.ApprovalInvocations.end(),
                        [](std::uint8_t count) { return count == 1; })}}},
                {"intentRecord", GuardedJournalProgressJson(result.IntentRecord)},
                {"targetStage", {
                    {"createAttempted", result.TargetStage.CreateAttempted},
                    {"created", result.TargetStage.Created},
                    {"writeStarted", result.TargetStage.WriteStarted},
                    {"flushed", result.TargetStage.Flushed},
                    {"initialBytesVerified", result.TargetStage.InitialBytesVerified},
                    {"pinned", result.TargetStage.Pinned},
                    {"finalVerificationAttempted", result.TargetStage.FinalVerificationAttempted},
                    {"finalVerificationSucceeded", result.TargetStage.FinalVerificationSucceeded},
                    {"ownedAtStageNamePossible", result.TargetStage.OwnedStageAtStageNamePossible},
                    {"formerStageNameFinalObservation", GuardedStageNameObservationToken(result.FormerStageNameAtFinal)}}},
                {"stageBoundRecord", GuardedJournalProgressJson(result.StageBoundRecord)},
                {"installation", {
                    {"attempted", result.Installation.Attempted},
                    {"renameSucceeded", result.Installation.RenameSucceeded},
                    {"destinationBytesVerified", result.Installation.DestinationBytesVerified},
                    {"destinationFinalContentVerified", result.Installation.DestinationFinalContentVerified},
                    {"finalVerificationAttempted", result.Installation.FinalVerificationAttempted},
                    {"finalVerificationSucceeded", result.Installation.FinalVerificationSucceeded},
                    {"mutationPossible", result.Installation.MutationPossible},
                    {"outcomeUncertain", result.Installation.OutcomeUncertain}}},
                {"verification", {
                    {"postStageScopeScanAttempted", result.PostStageScopeScanAttempted},
                    {"postStageScopeScanMatched", result.PostStageScopeScanMatched},
                    {"preInstallScopeScanAttempted", result.PreInstallScopeScanAttempted},
                    {"preInstallScopeScanMatched", result.PreInstallScopeScanMatched},
                    {"finalNamesAndChainsAttempted", result.FinalNamesAndChainsVerificationAttempted},
                    {"finalNamesAndChainsSucceeded", result.FinalNamesAndChainsVerificationSucceeded},
                    {"nativeHandlesReleased", result.NativeHandlesReleased}}},
                {"workspaceMutation", {
                    {"confirmed", confirmedWorkspaceChange},
                    {"possible", possibleWorkspaceChange},
                    {"mayHaveChanged", confirmedWorkspaceChange || possibleWorkspaceChange},
                    {"outcomeUncertain", result.OutcomeUncertain ||
                        result.Installation.OutcomeUncertain ||
                        result.IntentRecord.PublicationUncertain ||
                        result.StageBoundRecord.PublicationUncertain},
                    {"publishedJournalRetainedExpected", result.IntentRecord.RenameSucceeded},
                    {"temporaryJournalResidualPossible", result.JournalTemporaryResidualArtifactPossible}}},
                {"resourcePlan", GuardedCreationResourcePlanJson(result.ResourcePlan)},
                {"actualTotals", GuardedObservedMetricsJson(result.OperationActualTotals)},
                {"phaseMetrics", std::move(phases)},
                {"diagnostics", std::move(diagnostics)},
                {"diagnosticsOmitted", result.DiagnosticsOmitted},
                {"authority", {{"executionAuthorityReturned", false},
                    {"nativeHandlesReturned", false}, {"reusableApprovalReturned", false},
                    {"historicalOwnershipEstablished", false},
                    {"automaticRecoveryOffered", false}}}};
        }

        CliExitCode GuardedCreationExitCode(
            const Infrastructure::Generation::GuardedFileCreationResult& result,
            bool bridgeSequenceVerified,
            bool bridgeFailure) noexcept
        {
            using Status = Infrastructure::Generation::GuardedFileCreationStatus;
            if (result.IsSuccessfulReport() && bridgeSequenceVerified)
                return CliExitCode::Success;
            if (result.Status == Status::Denied)
            {
                const bool anyEffectOrUncertainty = GuardedCreationHasConfirmedEffects(result) ||
                    GuardedCreationHasPossibleEffects(result);
                if (bridgeFailure)
                    return anyEffectOrUncertainty
                        ? CliExitCode::PartialExecution : CliExitCode::FilesystemFailure;
                return anyEffectOrUncertainty
                    ? CliExitCode::PartialExecution : CliExitCode::ApprovalDenied;
            }
            if (result.Status == Status::Incomplete || result.Status == Status::Partial ||
                result.Status == Status::Uncertain || GuardedCreationHasPossibleEffects(result) ||
                GuardedCreationHasConfirmedEffects(result) ||
                result.Status == Status::Completed)
                return CliExitCode::PartialExecution;
            return CliExitCode::FilesystemFailure;
        }

        const char* GuardedCreationMessage(
            const Infrastructure::Generation::GuardedFileCreationResult& result,
            CliExitCode exitCode,
            bool bridgeFailure) noexcept
        {
            return Details::GuardedCreationOutcomeMessage(result,
                exitCode == CliExitCode::Success,
                exitCode == CliExitCode::ApprovalDenied,
                exitCode == CliExitCode::PartialExecution,
                bridgeFailure);
        }

        Details::BoundedJsonArrayResult BoundRecoveryInspectionOutput(
            Json& document, CliResult& result)
        {
            auto& recovery = document["recoveryInspection"];
            const std::string initialRecoveryStatus = recovery.value(
                "status", std::string("blocked"));
            const bool initiallyComplete = initialRecoveryStatus == "complete";
            const bool blockedOrUnsupported = initialRecoveryStatus == "blocked" ||
                initialRecoveryStatus == "unsupported";
            const std::size_t upstreamOmitted = recovery.value(
                "entriesOmitted", std::size_t{0});
            const std::size_t inspectedCount = recovery["entries"].size();
            const std::size_t totalCount = inspectedCount + upstreamOmitted;
            const std::string originalMessage = document.value(
                "message", std::string{});
            const std::string truncationMessage =
                "Journal inspection output was truncated at the fixed 1 MiB byte limit.";
            const std::vector<Details::BoundedJsonArraySpec> arrays = {
                {Json::json_pointer("/recoveryInspection/entries"), upstreamOmitted},
                {Json::json_pointer("/diagnostics"), 0}};

            auto bounded = Details::BoundOrderedJsonArrays(document, arrays,
                MaxJournalInspectionOutputBytes,
                [&](Json& value, const std::vector<std::size_t>& returned,
                    const std::vector<std::size_t>& omittedByOutput,
                    bool truncated, bool reserve)
                {
                    auto& current = value["recoveryInspection"];
                    const std::size_t returnedEntries = returned[0];
                    const std::size_t outputOmitted = omittedByOutput[0];
                    const std::size_t totalOmitted = upstreamOmitted + outputOmitted;
                    current["entriesInspected"] = inspectedCount;
                    current["entriesTotal"] = totalCount;
                    current["entriesReturned"] = returnedEntries;
                    current["entriesOmitted"] = totalOmitted;
                    current["entriesOmittedByStore"] = upstreamOmitted;
                    current["entriesOmittedByOutput"] = outputOmitted;
                    current["diagnosticsReturned"] = returned[1];
                    current["diagnosticsOmitted"] = omittedByOutput[1];
                    current["outputTruncated"] = truncated;
                    current["outputLimitDiagnosticCode"] = truncated
                        ? Json("JSON_OUTPUT_LIMIT") : Json(nullptr);
                    current["complete"] = !truncated && initiallyComplete;

                    if (truncated && !blockedOrUnsupported)
                    {
                        current["status"] = "incomplete";
                        value["status"] = StatusFor(CliExitCode::PartialExecution);
                        value["exitCode"] = static_cast<int>(CliExitCode::PartialExecution);
                        value["message"] = truncationMessage;
                        if (initiallyComplete)
                        {
                            current["diagnosticCode"] = "JSON_OUTPUT_LIMIT";
                        }
                    }
                    else if (!truncated)
                    {
                        value["message"] = originalMessage;
                    }
                    static_cast<void>(reserve);
                });

            if (bounded.Truncated && initiallyComplete)
            {
                result.Code = CliExitCode::PartialExecution;
                result.Message = truncationMessage;
            }
            return bounded;
        }

        std::string RecoveryStatusMessage(
            Infrastructure::Generation::RecoveryJournalInspectionStatus status)
        {
            using Infrastructure::Generation::RecoveryJournalInspectionStatus;
            switch (status)
            {
            case RecoveryJournalInspectionStatus::Complete:
                return "Recovery journal observation completed.";
            case RecoveryJournalInspectionStatus::Incomplete:
                return "Recovery journal observation is incomplete under the configured limits.";
            case RecoveryJournalInspectionStatus::Blocked:
                return "Recovery journal or workspace could not be safely verified.";
            case RecoveryJournalInspectionStatus::UnsupportedPlatform:
                return "Recovery journal inspection is unsupported on this platform.";
            }
            return "Recovery journal observation could not be completed.";
        }

        const char* RecoveryRollbackStatusName(
            Infrastructure::Generation::RecoveryJournalRollbackStatus status) noexcept
        {
            using Infrastructure::Generation::RecoveryJournalRollbackStatus;
            switch (status)
            {
            case RecoveryJournalRollbackStatus::Completed: return "completed";
            case RecoveryJournalRollbackStatus::Blocked: return "blocked";
            case RecoveryJournalRollbackStatus::Denied: return "denied";
            case RecoveryJournalRollbackStatus::Failed: return "failed";
            case RecoveryJournalRollbackStatus::Partial: return "partial";
            case RecoveryJournalRollbackStatus::Uncertain: return "uncertain";
            case RecoveryJournalRollbackStatus::UnsupportedPlatform: return "unsupported";
            }
            return "blocked";
        }

        const char* RecoveryRollbackEntryStatusName(
            Infrastructure::Generation::RecoveryJournalRollbackEntryStatus status) noexcept
        {
            using Infrastructure::Generation::RecoveryJournalRollbackEntryStatus;
            switch (status)
            {
            case RecoveryJournalRollbackEntryStatus::NotExecuted: return "not_executed";
            case RecoveryJournalRollbackEntryStatus::NoOp: return "no_op";
            case RecoveryJournalRollbackEntryStatus::Restored: return "restored";
            case RecoveryJournalRollbackEntryStatus::Failed: return "failed";
            }
            return "not_executed";
        }

        Json MakeRecoveryRollbackFields(
            const Infrastructure::Generation::RecoveryJournalRollbackResult& rollback,
            std::string_view requestedFile,
            std::optional<std::string_view> statusOverride = std::nullopt)
        {
            std::size_t confirmed = 0;
            std::size_t possible = 0;
            Json entries = Json::array();
            for (const auto& entry : rollback.Entries)
            {
                confirmed += entry.MutationConfirmed ? 1u : 0u;
                possible += entry.MutationPossible ? 1u : 0u;
                entries.push_back({
                    {"path", entry.RelativePath},
                    {"observedState", RecoveryStateName(entry.ObservedState)},
                    {"reason", RecoveryReasonName(entry.Reason)},
                    {"status", RecoveryRollbackEntryStatusName(entry.Status)},
                    {"mutationConfirmed", entry.MutationConfirmed},
                    {"mutationPossible", entry.MutationPossible},
                    {"residualArtifactPossible", entry.ResidualArtifactPossible},
                    {"diagnosticCode", entry.DiagnosticCode.empty()
                        ? Json(nullptr) : Json(SafeRecoveryDiagnosticCode(entry.DiagnosticCode))}});
            }
            return {
                {"status", statusOverride
                    ? Json(std::string(*statusOverride))
                    : Json(RecoveryRollbackStatusName(rollback.Status))},
                {"journalVerified", rollback.JournalVerified},
                {"fingerprint", rollback.JournalVerified &&
                        !rollback.JournalFingerprint.empty()
                    ? Json(rollback.JournalFingerprint) : Json(nullptr)},
                {"journalWritePerformed", false},
                {"journalDeletePerformed", false},
                {"requestedFile", std::string(requestedFile)},
                {"locator", {
                    {"kind", "designated_journal_directory"},
                    {"hint", "Reuse the same --journal-dir value supplied to journal-rollback."}}},
                {"complete", rollback.Status ==
                    Infrastructure::Generation::RecoveryJournalRollbackStatus::Completed},
                {"confirmedRestorations", confirmed},
                {"possibleMutations", possible},
                {"partial", rollback.Status ==
                    Infrastructure::Generation::RecoveryJournalRollbackStatus::Partial ||
                    (confirmed != 0 && rollback.Status !=
                        Infrastructure::Generation::RecoveryJournalRollbackStatus::Completed)},
                {"uncertain", rollback.OutcomeUncertain || rollback.Status ==
                    Infrastructure::Generation::RecoveryJournalRollbackStatus::Uncertain},
                {"residualArtifactPossible", rollback.ResidualArtifactPossible},
                {"diagnosticCode", rollback.DiagnosticCode.empty()
                    ? Json(nullptr) : Json(SafeRecoveryDiagnosticCode(rollback.DiagnosticCode))},
                {"entriesTotal", rollback.Entries.size()},
                {"entriesReturned", rollback.Entries.size()},
                {"entriesOmitted", 0},
                {"outputTruncated", false},
                {"entries", std::move(entries)}};
        }

        Details::BoundedJsonArrayResult BoundJournalRollbackOutput(Json& document)
        {
            const std::size_t entryCount =
                document["recoveryRollback"]["entries"].size();
            const std::vector<Details::BoundedJsonArraySpec> arrays = {
                {Json::json_pointer("/recoveryRollback/entries"), 0},
                {Json::json_pointer("/diagnostics"), 0}};
            return Details::BoundOrderedJsonArrays(document, arrays,
                MaxJournalApplyOutputBytes,
                [entryCount](Json& value, const std::vector<std::size_t>& returned,
                    const std::vector<std::size_t>& omittedByOutput,
                    bool truncated, bool)
                {
                    auto& rollback = value["recoveryRollback"];
                    rollback["entriesTotal"] = entryCount;
                    rollback["entriesReturned"] = returned[0];
                    rollback["entriesOmitted"] = omittedByOutput[0];
                    rollback["entriesOmittedByOutput"] = omittedByOutput[0];
                    rollback["diagnosticsReturned"] = returned[1];
                    rollback["diagnosticsOmitted"] = omittedByOutput[1];
                    rollback["outputTruncated"] = truncated;
                });
        }

        void MakeRecoveryJsonMetadataFallback(Json& document, CliResult& result)
        {
            const std::size_t operationCount = document.contains("operations") &&
                    document["operations"].is_array()
                ? document["operations"].size() : 0;
            const std::size_t diagnosticCount = document.contains("diagnostics") &&
                    document["diagnostics"].is_array()
                ? document["diagnostics"].size() : 0;
            document["operations"] = Json::array();
            document["diagnostics"] = Json::array();
            document["message"] =
                "Recovery result details were omitted to preserve the fixed JSON output limit.";
            document["outputTruncated"] = true;

            if (document.contains("recoveryInspection"))
            {
                auto& recovery = document["recoveryInspection"];
                const std::size_t inspected = recovery.value(
                    "entriesInspected", recovery["entries"].size());
                const std::size_t upstream = recovery.value(
                    "entriesOmittedByStore", std::size_t{0});
                recovery["entries"] = Json::array();
                recovery["entriesReturned"] = 0;
                recovery["entriesOmittedByStore"] = upstream;
                recovery["entriesOmittedByOutput"] = inspected;
                recovery["entriesOmitted"] = upstream + inspected;
                recovery["entriesTotal"] = upstream + inspected;
                recovery["diagnosticsReturned"] = 0;
                recovery["diagnosticsOmitted"] = diagnosticCount;
                recovery["complete"] = false;
                recovery["outputTruncated"] = true;
                recovery["outputLimitDiagnosticCode"] = "JSON_OUTPUT_LIMIT";
                const std::string state = recovery.value("status", std::string("blocked"));
                if (state != "blocked" && state != "unsupported")
                {
                    recovery["status"] = "incomplete";
                    recovery["diagnosticCode"] = "JSON_OUTPUT_LIMIT";
                    document["status"] = StatusFor(CliExitCode::PartialExecution);
                    document["exitCode"] = static_cast<int>(CliExitCode::PartialExecution);
                    result.Code = CliExitCode::PartialExecution;
                    result.Message = document["message"].get<std::string>();
                }
            }
            if (document.contains("recoveryJournal"))
            {
                document["targetResultsComplete"] = operationCount == 0;
                document["targetResultsReturned"] = 0;
                document["targetResultsOmitted"] = operationCount;
                document["targetResultsOmittedByOutput"] = operationCount;
                document["diagnosticsReturned"] = 0;
                document["diagnosticsOmitted"] = diagnosticCount;
            }
            document["outputTruncated"] = true;
            if (document.contains("recoveryRollback"))
            {
                auto& rollback = document["recoveryRollback"];
                const std::size_t entries = rollback.value(
                    "entriesTotal", rollback["entries"].size());
                rollback["entries"] = Json::array();
                rollback["entriesReturned"] = 0;
                rollback["entriesOmitted"] = entries;
                rollback["entriesOmittedByOutput"] = entries;
                rollback["diagnosticsReturned"] = 0;
                rollback["diagnosticsOmitted"] = diagnosticCount;
                rollback["outputTruncated"] = true;
            }
        }

        Json MakeDiagnostic(
            std::string_view code,
            std::string_view severity,
            std::string_view message,
            std::optional<std::string> path = std::nullopt,
            std::optional<std::size_t> line = std::nullopt,
            std::optional<std::size_t> column = std::nullopt,
            std::optional<std::size_t> operationId = std::nullopt)
        {
            Json diagnostic = {{"code", code}, {"severity", severity},
                {"message", message}};
            if (path)
            {
                diagnostic["path"] = *path;
            }
            if (line)
            {
                diagnostic["line"] = *line;
            }
            if (column)
            {
                diagnostic["column"] = *column;
            }
            if (operationId)
            {
                diagnostic["operationId"] = *operationId;
            }
            return diagnostic;
        }

        const char* EditOperationType(
            Application::Generation::GenerationEditKind kind) noexcept
        {
            using Application::Generation::GenerationEditKind;
            switch (kind)
            {
            case GenerationEditKind::Replace: return "replace";
            case GenerationEditKind::InsertBefore: return "insert_before";
            case GenerationEditKind::InsertAfter: return "insert_after";
            case GenerationEditKind::RemoveText: return "remove_text";
            }
            return "unknown";
        }

        std::string OperationType(
            Application::Generation::GenerationEntryKind kind)
        {
            using Application::Generation::GenerationEntryKind;
            switch (kind)
            {
            case GenerationEntryKind::Directory: return "create_directory";
            case GenerationEntryKind::File: return "create_file";
            case GenerationEntryKind::RemoveFile: return "remove_file";
            case GenerationEntryKind::EditFile: return "edit_file";
            }
            return "unknown";
        }

        std::string CaseFoldPath(std::string value)
        {
#ifdef _WIN32
            const std::wstring native = PathFromUtf8(value).native();
            if (!native.empty() && native.size() <= static_cast<std::size_t>(INT_MAX))
            {
                const int sourceLength = static_cast<int>(native.size());
                const int required = LCMapStringEx(
                    LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
                    native.data(), sourceLength, nullptr, 0,
                    nullptr, nullptr, 0);
                if (required > 0)
                {
                    std::wstring folded(static_cast<std::size_t>(required), L'\0');
                    if (LCMapStringEx(
                            LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
                            native.data(), sourceLength, folded.data(), required,
                            nullptr, nullptr, 0) > 0)
                    {
                        std::replace(folded.begin(), folded.end(), L'\\', L'/');
                        value = PathToUtf8(std::filesystem::path(folded));
                    }
                }
            }
#else
            std::transform(value.begin(), value.end(), value.begin(),
                [](unsigned char character)
                {
                    return static_cast<char>(std::tolower(character));
                });
#endif
            while (value.size() > 1 && value.back() == '/')
            {
                value.pop_back();
            }
            return value;
        }

        class CanonicalPlanEncoder final
        {
        public:
            void Byte(std::uint8_t value)
            {
                m_bytes.push_back(static_cast<char>(value));
            }

            void U64(std::uint64_t value)
            {
                for (unsigned int index = 0; index < 8; ++index)
                {
                    Byte(static_cast<std::uint8_t>(value & 0xff));
                    value >>= 8;
                }
            }

            void Blob(std::string_view value)
            {
                U64(static_cast<std::uint64_t>(value.size()));
                if (!value.empty())
                {
                    m_bytes.append(value.data(), value.size());
                }
            }

            void Raw(std::span<const std::byte> value)
            {
                U64(static_cast<std::uint64_t>(value.size()));
                if (!value.empty())
                {
                    m_bytes.append(
                        reinterpret_cast<const char*>(value.data()), value.size());
                }
            }

            [[nodiscard]] std::span<const std::byte> Bytes() const noexcept
            {
                return std::as_bytes(std::span(m_bytes.data(), m_bytes.size()));
            }

        private:
            std::string m_bytes;
        };

        std::string ContentFingerprint(std::string_view content)
        {
            const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
            return hasher.Compute(std::as_bytes(std::span(
                content.data(), content.size()))).ToHex();
        }

        const char* DestinationStateName(
            Infrastructure::Generation::GenerationDestinationState state) noexcept
        {
            using Infrastructure::Generation::GenerationDestinationState;
            switch (state)
            {
            case GenerationDestinationState::NotApplicable: return "not_applicable";
            case GenerationDestinationState::Missing: return "missing";
            case GenerationDestinationState::EmptyFile: return "empty_file";
            case GenerationDestinationState::NonemptyFile: return "nonempty_file";
            case GenerationDestinationState::ExistingDirectory: return "existing_directory";
            case GenerationDestinationState::Unreadable: return "unreadable";
            case GenerationDestinationState::InvalidEntry: return "invalid_entry";
            case GenerationDestinationState::ProhibitedEntry: return "prohibited_entry";
            }
            return "invalid_entry";
        }

        std::optional<std::string> PlanFingerprint(
            const Application::Generation::GenerationPlan& plan,
            const Infrastructure::Generation::GenerationPreviewReport& preview,
            const std::filesystem::path& canonicalWorkspace)
        {
            if (!preview.WorkspaceValid || preview.Entries.size() != plan.Entries().size())
            {
                return std::nullopt;
            }

            CanonicalPlanEncoder encoder;
            encoder.Blob("BootstrapForge.ExecutionPlan");
            encoder.U64(3);
            encoder.Blob(CaseFoldPath(PathToUtf8(canonicalWorkspace.lexically_normal())));
            encoder.U64(static_cast<std::uint64_t>(plan.Entries().size()));

            const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
            for (std::size_t index = 0; index < plan.Entries().size(); ++index)
            {
                const auto& planned = plan.Entries()[index];
                const auto& observed = preview.Entries[index];
                encoder.Blob(OperationType(planned.Kind));
                encoder.Blob(CaseFoldPath(PathToUtf8(
                    planned.RelativePath.lexically_normal())));
                encoder.Blob(DestinationStateName(observed.DestinationState));
                if (planned.ExpectedSourceFingerprint)
                {
                    encoder.Byte(1);
                    encoder.Blob(*planned.ExpectedSourceFingerprint);
                }
                else
                {
                    encoder.Byte(0);
                }

                if (planned.Kind == Application::Generation::GenerationEntryKind::File)
                {
                    encoder.Byte(1);
                    encoder.Blob(planned.Content.value_or(std::string{}));
                }
                else if (planned.Kind == Application::Generation::GenerationEntryKind::EditFile)
                {
                    encoder.Byte(2);
                    encoder.U64(static_cast<std::uint64_t>(planned.Edits.size()));
                    for (const auto& edit : planned.Edits)
                    {
                        encoder.Blob(EditOperationType(edit.Kind));
                        encoder.Blob(edit.Search);
                        encoder.Blob(edit.Content);
                    }
                }
                else
                {
                    encoder.Byte(0);
                }

                if (observed.ExistingContent)
                {
                    encoder.Byte(1);
                    encoder.U64(static_cast<std::uint64_t>(observed.ExistingContent->size()));
                    const auto contentHash = hasher.Compute(std::as_bytes(std::span(
                        observed.ExistingContent->data(), observed.ExistingContent->size())));
                    encoder.Raw(contentHash.Bytes());
                }
                else
                {
                    encoder.Byte(0);
                }

                if (planned.Kind == Application::Generation::GenerationEntryKind::EditFile)
                {
                    if (observed.ProposedContent)
                    {
                        encoder.Byte(1);
                        encoder.U64(static_cast<std::uint64_t>(
                            observed.ProposedContent->size()));
                        const auto proposedHash = hasher.Compute(std::as_bytes(std::span(
                            observed.ProposedContent->data(),
                            observed.ProposedContent->size())));
                        encoder.Raw(proposedHash.Bytes());
                    }
                    else
                    {
                        encoder.Byte(0);
                    }
                }
            }
            return hasher.Compute(encoder.Bytes()).ToHex();
        }

        Json CompactContentValue(
            std::string_view availability,
            const std::optional<std::string>& content)
        {
            return {
                {"availability", availability},
                {"payloadOmitted", availability == "available"},
                {"sizeBytes", content ? Json(content->size()) : Json(nullptr)},
                {"blake3", content ? Json(ContentFingerprint(*content)) : Json(nullptr)}};
        }

        std::string PathKey(std::string value)
        {
            std::transform(value.begin(), value.end(), value.begin(),
                [](unsigned char character)
                {
                    return static_cast<char>(std::tolower(character));
                });
            return value;
        }

        Json MakePlanOperation(
            std::size_t id,
            const Application::Generation::GenerationPlanEntry& entry,
            bool validationOnly)
        {
            using Application::Generation::GenerationEntryKind;
            const bool removal = entry.Kind == GenerationEntryKind::RemoveFile;
            const bool directory = entry.Kind == GenerationEntryKind::Directory;
            const Json approval = directory
                ? Json(false)
                : (validationOnly && !removal ? Json(nullptr) : Json(removal));
            Json operation = {
                {"id", id},
                {"type", OperationType(entry.Kind)},
                {"path", PathToUtf8(entry.RelativePath)},
                {"status", "planned"},
                {"approvalRequired", approval},
                {"approvalDecision", directory
                    ? "not_applicable" : "not_requested"}
            };
            return operation;
        }

        Json MakePreviewOperation(
            std::size_t id,
            const Application::Generation::GenerationPlanEntry* planned,
            const Infrastructure::Generation::GenerationPreviewEntry& preview)
        {
            using Infrastructure::Generation::GenerationPreviewAction;
            std::string type = planned != nullptr
                ? OperationType(planned->Kind) : "conflict";
            std::string status = "planned";
            Json approvalRequired = false;
            std::string approvalDecision = "not_requested";
            std::string existingAvailability = "missing";
            std::string proposedAvailability = "not_applicable";
            std::optional<std::string> proposedContent = preview.ProposedContent;

            switch (preview.Action)
            {
            case GenerationPreviewAction::CreateDirectoryAction:
                type = "create_directory";
                existingAvailability = "not_applicable";
                approvalDecision = "not_applicable";
                break;
            case GenerationPreviewAction::ReuseDirectory:
                type = "reuse_directory";
                existingAvailability = "not_applicable";
                approvalDecision = "not_applicable";
                break;
            case GenerationPreviewAction::CreateFileAction:
                type = "create_file";
                proposedAvailability = "available";
                break;
            case GenerationPreviewAction::ReplaceFileAction:
                type = "replace_file";
                approvalRequired = true;
                existingAvailability = "available";
                proposedAvailability = "available";
                break;
            case GenerationPreviewAction::EditFileAction:
                type = "edit_file";
                approvalRequired = true;
                existingAvailability = "available";
                proposedAvailability = "available";
                break;
            case GenerationPreviewAction::RemoveFile:
                type = "remove_file";
                approvalRequired = true;
                existingAvailability = "available";
                break;
            case GenerationPreviewAction::Conflict:
                status = "blocked";
                existingAvailability = preview.DestinationState ==
                    Infrastructure::Generation::GenerationDestinationState::Missing
                    || preview.DiagnosticCode == "MISSING_REMOVAL_TARGET"
                    ? "missing" : "unavailable";
                if (planned != nullptr &&
                    planned->Kind == Application::Generation::GenerationEntryKind::File)
                {
                    proposedAvailability = "available";
                    proposedContent = planned->Content.value_or(std::string{});
                }
                break;
            }

            const auto existing = preview.ExistingContent;
            Json operation = {
                {"id", id},
                {"type", type},
                {"path", PathToUtf8(preview.RelativePath)},
                {"status", status},
                {"approvalRequired", approvalRequired},
                {"approvalDecision", approvalDecision},
                {"existingContent", ContentValue(existingAvailability, existing)},
                {"proposedContent", ContentValue(proposedAvailability, proposedContent)}
            };
            if (planned != nullptr &&
                planned->Kind == Application::Generation::GenerationEntryKind::EditFile)
            {
                Json operationTypes = Json::array();
                Json editOperations = Json::array();
                for (std::size_t index = 0; index < planned->Edits.size(); ++index)
                {
                    const auto& declaration = planned->Edits[index];
                    operationTypes.push_back(EditOperationType(declaration.Kind));
                    const Infrastructure::Generation::GenerationEditMatch* match =
                        index < preview.EditMatches.size()
                        ? &preview.EditMatches[index] : nullptr;
                    Json edit = {
                        {"declarationId", index + 1},
                        {"type", EditOperationType(declaration.Kind)},
                        {"matchCount", match != nullptr ? match->MatchCount : 0},
                        {"matchedByteOffsets", match != nullptr
                            ? Json(match->MatchedByteOffsets) : Json::array()},
                        {"status", match == nullptr || !match->Evaluated
                            ? "not_evaluated"
                            : (match->Applied ? "resolved" : "rejected")},
                        {"applied", match != nullptr && match->Applied}};
                    if (declaration.Span.Begin().IsValid())
                    {
                        edit["line"] = declaration.Span.Begin().Line;
                        edit["column"] = declaration.Span.Begin().Column;
                    }
                    editOperations.push_back(std::move(edit));
                }
                operation["edit"] = {
                    {"declarationCount", planned->Edits.size()},
                    {"operationTypes", std::move(operationTypes)},
                    {"operations", std::move(editOperations)},
                    {"validationStatus", preview.Action ==
                        GenerationPreviewAction::EditFileAction ? "valid" : "invalid"},
                    {"approvalRequired", preview.Action ==
                        GenerationPreviewAction::EditFileAction},
                    {"originalFileSizeBytes", preview.ExistingContent
                        ? Json(preview.ExistingContent->size()) : Json(nullptr)},
                    {"proposedFileSizeBytes", preview.ProposedContent
                        ? Json(preview.ProposedContent->size()) : Json(nullptr)},
                    {"originalBlake3", preview.ExistingContent
                        ? Json(ContentFingerprint(*preview.ExistingContent)) : Json(nullptr)},
                    {"proposedBlake3", preview.ProposedContent
                        ? Json(ContentFingerprint(*preview.ProposedContent)) : Json(nullptr)}};
            }
            if (preview.Action == GenerationPreviewAction::Conflict)
            {
                operation["conflict"] = {
                    {"code", preview.DiagnosticCode.empty()
                        ? "DESTINATION_PATH_CONFLICT" : preview.DiagnosticCode},
                    {"message", preview.Detail}};
            }
            return operation;
        }

        Json PlanContentValue(
            std::string_view availability,
            const std::optional<std::string>& content,
            bool summaryOnly)
        {
            Json value = summaryOnly
                ? CompactContentValue(availability, content)
                : ContentValue(availability, content);
            if (!summaryOnly)
            {
                value["sizeBytes"] = content
                    ? Json(content->size()) : Json(nullptr);
                value["blake3"] = content
                    ? Json(ContentFingerprint(*content)) : Json(nullptr);
            }
            return value;
        }

        Json MakeDryRunOperation(
            std::size_t id,
            const Application::Generation::GenerationPlanEntry* planned,
            const Infrastructure::Generation::GenerationPreviewEntry& preview,
            bool summaryOnly)
        {
            Json operation = MakePreviewOperation(id, planned, preview);
            operation["destinationState"] = DestinationStateName(preview.DestinationState);
            const bool operationApprovalRequired =
                operation.value("approvalRequired", false);
            operation["approvalScope"] = operationApprovalRequired
                ? "operation" : "overall_only";

            std::string existingAvailability = "missing";
            std::optional<std::string> existingContent = preview.ExistingContent;
            std::string proposedAvailability = "not_applicable";
            std::optional<std::string> proposedContent = preview.ProposedContent;
            switch (preview.DestinationState)
            {
            case Infrastructure::Generation::GenerationDestinationState::EmptyFile:
            case Infrastructure::Generation::GenerationDestinationState::NonemptyFile:
                existingAvailability = "available";
                break;
            case Infrastructure::Generation::GenerationDestinationState::Unreadable:
            case Infrastructure::Generation::GenerationDestinationState::InvalidEntry:
            case Infrastructure::Generation::GenerationDestinationState::ProhibitedEntry:
                existingAvailability = "unavailable";
                break;
            case Infrastructure::Generation::GenerationDestinationState::NotApplicable:
                existingAvailability = "not_applicable";
                break;
            case Infrastructure::Generation::GenerationDestinationState::Missing:
                existingAvailability = "missing";
                break;
            case Infrastructure::Generation::GenerationDestinationState::ExistingDirectory:
                existingAvailability = "not_applicable";
                break;
            }

            if (planned != nullptr &&
                planned->Kind == Application::Generation::GenerationEntryKind::File)
            {
                proposedAvailability = "available";
                proposedContent = preview.ProposedContent.value_or(
                    planned->Content.value_or(std::string{}));
            }
            else if (planned != nullptr &&
                planned->Kind == Application::Generation::GenerationEntryKind::EditFile)
            {
                proposedAvailability = preview.ProposedContent
                    ? "available" : "unavailable";
            }
            operation["existingContent"] = PlanContentValue(
                existingAvailability, existingContent, summaryOnly);
            operation["proposedContent"] = PlanContentValue(
                proposedAvailability, proposedContent, summaryOnly);
            return operation;
        }
    }

    DelegatedEditExecutionReport ExecuteDelegatedEdit(
        DelegatedEditRequest request,
        DelegatedEditAuthority& authority,
        const TrustedDelegatedEditApproval& trustedApproval)
    {
        using namespace Infrastructure::Generation;
        DelegatedEditExecutionReport report;
        const auto fail = [&](std::string code)
        {
            report.DiagnosticCode = std::move(code);
            return std::move(report);
        };
        try
        {
            if (!trustedApproval)
                return fail("DELEGATED_TRUSTED_APPROVER_REQUIRED");
            if (request.ProposalBytes.empty() ||
                request.ProposalBytes.size() > MaximumDelegatedProposalBytes ||
                !request.Workspace.is_absolute() ||
                !request.JournalDirectory.is_absolute() ||
                CompareDelegatedEditReviews(request.ExpectedReview,
                    request.ExpectedReview) != DelegatedEditReviewStatus::Ready)
                return fail("DELEGATED_INVALID_REQUEST");
            const auto proposalDigest = ContentFingerprint(request.ProposalBytes);
            if (proposalDigest != request.ExpectedProposalBlake3)
                return fail("DELEGATED_PROPOSAL_MISMATCH");
            std::string source = request.ProposalBytes;
            if (source.starts_with("\xef\xbb\xbf"))
                source.erase(0, 3);
            if (!IsValidUtf8(source))
                return fail("DELEGATED_INVALID_UTF8");

            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnostics;
            Architecture::Parsing::GenerateCommandParser parser(grammar, diagnostics, source);
            const auto command = parser.Parse();
            if (!command || diagnostics.HasErrors())
                return fail("DELEGATED_PARSE_FAILURE");
            const auto plan = Application::Generation::GenerationPlanner{}.Build(*command, diagnostics);
            if (!plan || diagnostics.HasErrors() || plan->Entries().empty() ||
                plan->Entries().size() > MaximumDelegatedReviewTargets)
                return fail("DELEGATED_PLAN_INVALID");
            for (const auto& entry : plan->Entries())
            {
                if (entry.Kind != Application::Generation::GenerationEntryKind::EditFile ||
                    !entry.ExpectedSourceFingerprint)
                    return fail("DELEGATED_GUARDED_EDITS_REQUIRED");
            }

            std::filesystem::path workspace;
            std::string error;
            if (!ResolveWorkspace(request.Workspace, workspace, error))
                return fail("DELEGATED_WORKSPACE_UNAVAILABLE");
            // Match exact reviewed paths and source preconditions before
            // allowing even a read-only observation of proposed targets.
            if (plan->Entries().size() != request.ExpectedReview.OrderedTargets.size())
                return fail("DELEGATED_REVIEW_MISMATCH");
            std::size_t declarations = 0;
            for (std::size_t i = 0; i < plan->Entries().size(); ++i)
            {
                const auto& entry = plan->Entries()[i];
                const auto& expected = request.ExpectedReview.OrderedTargets[i];
                if (PathToUtf8(entry.RelativePath) != expected.Path ||
                    *entry.ExpectedSourceFingerprint != expected.OriginalBlake3)
                    return fail("DELEGATED_REVIEW_MISMATCH");
                if (entry.Edits.size() > 64 - declarations)
                    return fail("DELEGATED_EDIT_LIMIT");
                declarations += entry.Edits.size();
            }
            constexpr std::size_t maxFileBytes = 4u * 1024u * 1024u;
            std::size_t remainingSourceBytes = 16u * 1024u * 1024u;
            const auto preview = GenerationExecutor{}.Preview(*plan, workspace,
                [&](const auto& path, auto& bytes, auto& detail)
                {
                    if (!ReadPinnedEditSource(workspace, path,
                        std::min(maxFileBytes, remainingSourceBytes), bytes, detail))
                        return false;
                    remainingSourceBytes -= bytes.size();
                    return true;
                }, maxFileBytes);
            const auto fingerprint = PlanFingerprint(*plan, preview, workspace);
            if (!fingerprint || preview.HasConflicts())
                return fail("DELEGATED_PREVIEW_BLOCKED");
            DelegatedEditReview fresh{*fingerprint, {}};
            for (std::size_t i = 0; i < plan->Entries().size(); ++i)
            {
                const auto& observed = preview.Entries[i];
                const auto& planned = plan->Entries()[i];
                if (observed.Action != GenerationPreviewAction::EditFileAction ||
                    !observed.ExistingContent || !observed.ProposedContent)
                    return fail("DELEGATED_PREVIEW_BLOCKED");
                const auto before = ContentFingerprint(*observed.ExistingContent);
                if (before != *planned.ExpectedSourceFingerprint)
                    return fail("DELEGATED_SOURCE_MISMATCH");
                fresh.OrderedTargets.push_back({PathToUtf8(planned.RelativePath),
                    before, ContentFingerprint(*observed.ProposedContent)});
            }
            if (CompareDelegatedEditReviews(request.ExpectedReview, fresh) !=
                DelegatedEditReviewStatus::Ready)
                return fail("DELEGATED_REVIEW_MISMATCH");

            bool authorized = false;
            bool batchAccepted = false;
            bool publicationAccepted = false;
            std::size_t approvedFiles = 0;
            std::string approvedWorkspace;
            const auto gate = [&](const PinnedEditBatchEvidence& evidence)
            {
                DelegatedEditScope scope{
                    std::string(evidence.WorkspaceIdentityBlake3), proposalDigest,
                    {*fingerprint, {}},
                    std::string(evidence.JournalDirectoryIdentityBlake3),
                    std::string(evidence.JournalFileName)};
                for (const auto& target : evidence.OrderedTargets)
                    scope.Review.OrderedTargets.push_back({
                        PathToUtf8(target.RelativePath),
                        target.OriginalBlake3, target.ProposedBlake3});
                if (scope.JournalFileName != request.JournalFileName ||
                    CompareDelegatedEditReviews(fresh, scope.Review) !=
                        DelegatedEditReviewStatus::Ready)
                    return false;
                report.AuthorityStatus = authority.Issue(scope,
                    DelegatedEditAuthority::MaximumLifetime,
                    [&](const auto& presented) {
                        return trustedApproval(workspace, request.JournalDirectory, presented, evidence);
                    });
                if (report.AuthorityStatus != DelegatedAuthorityStatus::Granted)
                    return false;
                report.AuthorityStatus = authority.Consume(scope);
                authorized = report.AuthorityStatus == DelegatedAuthorityStatus::Authorized;
                if (authorized)
                    approvedWorkspace = scope.WorkspaceIdentityBlake3;
                return authorized;
            };
            const auto batch = [&](const std::filesystem::path& root,
                const std::vector<GenerationPreparedEditSnapshot>& targets)
            {
                if (!authorized || batchAccepted || root != workspace ||
                    targets.size() != fresh.OrderedTargets.size())
                    return false;
                for (std::size_t i = 0; i < targets.size(); ++i)
                {
                    const auto& t = targets[i];
                    const auto& expected = fresh.OrderedTargets[i];
                    if (PathToUtf8(t.RelativePath) != expected.Path ||
                        t.OriginalBlake3 != expected.OriginalBlake3 ||
                        t.ProposedBlake3 != expected.ProposedBlake3 ||
                        ContentFingerprint(t.OriginalContent) != expected.OriginalBlake3 ||
                        ContentFingerprint(t.ProposedContent) != expected.ProposedBlake3)
                        return false;
                }
                batchAccepted = true;
                return true;
            };
            const auto edit = [&](const std::filesystem::path& path,
                const std::string& before, const std::string& after)
            {
                if (!batchAccepted || publicationAccepted ||
                    approvedFiles >= fresh.OrderedTargets.size())
                    return CollisionDecision::Stop;
                const auto& expected = fresh.OrderedTargets[approvedFiles];
                if (PathToUtf8(path) != expected.Path ||
                    ContentFingerprint(before) != expected.OriginalBlake3 ||
                    ContentFingerprint(after) != expected.ProposedBlake3)
                    return CollisionDecision::Stop;
                ++approvedFiles;
                return CollisionDecision::Replace;
            };
            const auto publication = [&](const RecoveryJournalRecord& record)
            {
                if (!batchAccepted || publicationAccepted ||
                    approvedFiles != fresh.OrderedTargets.size() ||
                    record.Entries().size() != fresh.OrderedTargets.size() ||
                    ContentFingerprint(record.WorkspaceIdentity()) != approvedWorkspace)
                    return false;
                for (std::size_t i = 0; i < record.Entries().size(); ++i)
                {
                    const auto& entry = record.Entries()[i];
                    const auto& expected = fresh.OrderedTargets[i];
                    if (entry.RelativePath() != expected.Path ||
                        entry.OriginalBlake3() != expected.OriginalBlake3 ||
                        entry.ProposedBlake3() != expected.ProposedBlake3 ||
                        ContentFingerprint(entry.OriginalBytes()) != expected.OriginalBlake3 ||
                        ContentFingerprint(entry.ProposedBytes()) != expected.ProposedBlake3)
                        return false;
                }
                publicationAccepted = true;
                return true;
            };
            RecoveryJournalInspectionLimits limits;
            limits.MaxEntries = MaximumDelegatedReviewTargets;
            limits.Journal.MaxEntries = MaximumDelegatedReviewTargets;
            report.NativeCallInvoked = true;
            report.Native = RecoveryJournalStore{}.ExecuteEditBatchWithJournal(
                *plan, preview, workspace, request.JournalDirectory, request.JournalFileName,
                64u * 1024u * 1024u, publication, batch, edit, limits, {}, gate);
            report.OutcomeUncertain = report.Native->OutcomeUncertain ||
                report.Native->JournalPublicationUncertain;
            report.DiagnosticCode = report.Native->DiagnosticCode;
            return report;
        }
        catch (...)
        {
            report.OutcomeUncertain = report.NativeCallInvoked;
            return fail("DELEGATED_INTERNAL_FAILURE");
        }
    }

    CliResult CliApplication::Run(
        const std::vector<std::string>& arguments,
        std::istream& input,
        std::ostream& output,
        std::ostream& error,
        bool interactiveInput) const
    {
        return RunWithJournalGuard(arguments,input,output,error,interactiveInput,{});
    }

    CliResult CliApplication::RunWithJournalGuard(
        const std::vector<std::string>& arguments,
        std::istream& input,std::ostream& output,std::ostream& error,
        bool interactiveInput,const std::function<bool()>& journalGuard) const
    {
        if (!arguments.empty() && arguments.front() == "inspection-session")
        {
            const bool v2 = arguments.size() == 5 &&
                arguments[3] == "--protocol" && arguments[4] == "2";
            if ((!v2 && arguments.size() != 3) || arguments[1] != "--workspace" ||
                arguments[2].empty() || arguments[2].size() > 4096 ||
                !IsValidUtf8(arguments[2]) || arguments[2].find('\0') != std::string::npos)
            {
                error << "inspection-session requires --workspace <absolute-directory> [--protocol 2].\n";
                return Result(CliExitCode::InvalidArguments, "Invalid session arguments.");
            }
            try
            {
                const auto requested = PathFromUtf8(arguments[2]);
                std::filesystem::path workspace;
                std::string detail;
                if (!requested.is_absolute() || !ResolveWorkspace(requested, workspace, detail))
                {
                    error << "Inspection session workspace unavailable.\n";
                    return Result(CliExitCode::FilesystemFailure, "Session workspace unavailable.");
                }
                auto result = Result(CliExitCode::FilesystemFailure,
                    "Session workspace could not be pinned.");
                if (!Infrastructure::Generation::WithPinnedInspectionWorkspace(workspace, [&] {
                    result = v2 ? Details::RunInspectionSessionV2(workspace, input, output)
                        : Details::RunInspectionSession(workspace, input, output);
                    return true;
                }))
                {
                    error << "Inspection session requires a pinnable local Windows workspace.\n";
                }
                return result;
            }
            catch (...)
            {
                return Result(CliExitCode::InternalFailure, "Inspection session failed.");
            }
        }
        const bool profileRequested = std::find(arguments.begin(), arguments.end(), "--profile") != arguments.end();
        const auto profileStart = profileRequested ? Details::ProfileClock::now() : Details::ProfileClock::time_point{};
        bool duplicateJson = false;
        const bool jsonMode = FindJsonOption(arguments, duplicateJson);
        ParsedArguments parsed;
        std::string operationName = "unknown";
        std::string message;
        Json operations = Json::array();
        Json diagnostics = Json::array();
        Json additionalFields = Json::object();
        bool workspaceChanged = false;
        bool approvalRequired = false;
        bool journalApplyMode = false;
        bool guardedCreationStoreInvoked = false;
        std::array<std::uint8_t, 6> guardedCreationCallbackInvocations{};
        std::size_t plannedCount = 0;
        Json dryRunPlan = {
            {"formatVersion", 3},
            {"fingerprintAlgorithm", "blake3"},
            {"fingerprint", nullptr},
            {"valid", false},
            {"readyForApproval", false},
            {"overallApprovalRequired", true},
            {"operationApprovalRequired", false},
            {"blockingConflicts", 0}};

        const auto finish = [&](CliResult result)
        {
            if (jsonMode)
            {
#ifndef BOOTSTRAPFORGE_CLI_VERSION
#define BOOTSTRAPFORGE_CLI_VERSION "0.0.0"
#endif
                const std::size_t notExecuted = result.PlannedOperations >=
                    result.CompletedOperations + result.SkippedOperations +
                    result.FailedOperations
                    ? result.PlannedOperations - result.CompletedOperations -
                        result.SkippedOperations - result.FailedOperations
                    : 0;
                const bool journalInspection = operationName == "journal-inspect";
                const bool journalRollback = operationName == "journal-rollback";
                const bool creationRecoveryInspection =
                    operationName == "creation-recovery-inspect";
                const bool reconciliationPreview =
                    operationName == "reconcile-preview";
                const bool reconciliationCreate =
                    operationName == "reconcile-create";
                const bool reconciliationUpdate =
                    operationName == "reconcile-update";
                Json resultDiagnostics = diagnostics;
                std::string outputMessage = result.Message;
                if (journalInspection)
                {
                    resultDiagnostics = Json::array();
                    std::string code = "INVALID_ARGUMENTS";
                    std::string severity = "error";
                    std::string safeMessage = "Journal inspection arguments were rejected.";
                    if (additionalFields.contains("recoveryInspection"))
                    {
                        const auto& recovery = additionalFields["recoveryInspection"];
                        const std::string state = recovery.value("status", "blocked");
                        if (recovery.contains("diagnosticCode") &&
                            recovery["diagnosticCode"].is_string())
                        {
                            code = recovery["diagnosticCode"].get<std::string>();
                        }
                        else
                        {
                            code = "RECOVERY_INSPECTION_FAILED";
                        }
                        if (state == "complete")
                        {
                            code.clear();
                            safeMessage = RecoveryStatusMessage(
                                Infrastructure::Generation::RecoveryJournalInspectionStatus::Complete);
                        }
                        else if (state == "incomplete")
                        {
                            severity = "warning";
                            safeMessage = RecoveryStatusMessage(
                                Infrastructure::Generation::RecoveryJournalInspectionStatus::Incomplete);
                        }
                        else if (state == "unsupported")
                        {
                            safeMessage = RecoveryStatusMessage(
                                Infrastructure::Generation::RecoveryJournalInspectionStatus::UnsupportedPlatform);
                        }
                        else
                        {
                            safeMessage = RecoveryStatusMessage(
                                Infrastructure::Generation::RecoveryJournalInspectionStatus::Blocked);
                        }
                    }
                    else if (result.Code != CliExitCode::InvalidArguments)
                    {
                        code = "RECOVERY_INSPECTION_FAILED";
                        safeMessage = "Recovery journal inspection could not be completed.";
                    }
                    if (!code.empty())
                    {
                        resultDiagnostics.push_back(MakeDiagnostic(
                            SafeRecoveryDiagnosticCode(code), severity, safeMessage));
                    }
                    outputMessage = safeMessage;
                }
                else if (creationRecoveryInspection)
                {
                    resultDiagnostics = Json::array();
                    std::string code = "CREATION_RECOVERY_INSPECTION_FAILED";
                    std::string severity = "error";
                    std::string safeMessage =
                        "Creation recovery inspection arguments or workspace were rejected.";
                    if (additionalFields.contains("creationRecoveryInspection"))
                    {
                        const auto& recovery = additionalFields["creationRecoveryInspection"];
                        const std::string state = recovery.value("status", "blocked");
                        const std::string reason = recovery.value("reason", "none");
                        if (state == "complete")
                        {
                            code.clear();
                            safeMessage = "Read-only creation recovery observation completed.";
                        }
                        else if (state == "incomplete")
                        {
                            code = "CREATION_RECOVERY_INCOMPLETE";
                            severity = "warning";
                            safeMessage = "Creation recovery observation is incomplete under its bounded limits.";
                        }
                        else if (state == "unsupported_platform")
                        {
                            code = "CREATION_RECOVERY_UNSUPPORTED_PLATFORM";
                            safeMessage = "Creation recovery inspection is unsupported on this platform.";
                        }
                        else
                        {
                            code = "CREATION_RECOVERY_BLOCKED";
                            safeMessage = "Creation recovery evidence could not be safely inspected.";
                        }
                    }
                    if (!code.empty())
                    {
                        resultDiagnostics.push_back(MakeDiagnostic(
                            SafeRecoveryDiagnosticCode(code), severity, safeMessage));
                    }
                    outputMessage = safeMessage;
                }
                else if (reconciliationPreview)
                {
                    resultDiagnostics = Json::array();
                    std::string safeCode = "RECONCILIATION_PREVIEW_FAILED";
                    std::string severity = "error";
                    if (result.Code == CliExitCode::InvalidArguments)
                    {
                        safeCode = "INVALID_ARGUMENTS";
                    }
                    else if (result.Code == CliExitCode::PartialExecution)
                    {
                        safeCode = "RECONCILIATION_PREVIEW_INCOMPLETE";
                        severity = "warning";
                    }
                    if (additionalFields.contains("reconciliationPreview"))
                    {
                        const auto& report = additionalFields["reconciliationPreview"];
                        const std::string liveStatus = report["liveRevalidation"].value(
                            "status", std::string("not_run"));
                        const std::string validationStatus = report["validatedManifest"].value(
                            "status", std::string("not_run"));
                        if (liveStatus == "match") safeCode = "RECONCILIATION_PREVIEW_MATCH";
                        else if (liveStatus == "changed") safeCode = "RECONCILIATION_PREVIEW_CHANGED";
                        else if (liveStatus == "unsupported" || validationStatus == "unsupported")
                            safeCode = "RECONCILIATION_PREVIEW_UNSUPPORTED";
                        else if (liveStatus == "incomplete" || validationStatus == "incomplete")
                        {
                            safeCode = "RECONCILIATION_PREVIEW_INCOMPLETE";
                            severity = "warning";
                        }
                    }
                    if (result.Code != CliExitCode::Success || safeCode != "RECONCILIATION_PREVIEW_MATCH")
                    {
                        resultDiagnostics.push_back(MakeDiagnostic(safeCode, severity,
                            "The bounded reconciliation preview is informational and did not establish execution authority."));
                    }
                    outputMessage = result.Message.empty()
                        ? "Read-only reconciliation preview completed." : result.Message;
                }
                else if (reconciliationCreate)
                {
                    resultDiagnostics = Json::array();
                    std::string code = result.Code == CliExitCode::InvalidArguments
                        ? "INVALID_ARGUMENTS" : "GUARDED_CREATION_FAILED";
                    std::string safeMessage = result.Code == CliExitCode::InvalidArguments
                        ? "reconcile-create arguments were rejected before filesystem access."
                        : "The guarded creation preflight did not reach the Store operation.";
                    if (additionalFields.contains("creationPreflight"))
                    {
                        const auto& preflight = additionalFields["creationPreflight"];
                        const std::string state = preflight.value("status", std::string("rejected"));
                        const std::string reason = preflight.value("reason", std::string("preflight_failed"));
                        if (state == "approval_required")
                        {
                            code = "APPROVAL_REQUIRED";
                            safeMessage = "reconcile-create requires an interactive terminal; no manifest or workspace files were read.";
                        }
                        else if (reason == "expected_identity_mismatch")
                        {
                            code = "EXPECTED_IDENTITY_MISMATCH";
                            safeMessage = "The freshly reconstructed raw manifest, C2, or selected E2 identity did not match the reviewed values.";
                        }
                        else if (reason == "preview_projection_incomplete")
                        {
                            code = "PREVIEW_OUTPUT_INCOMPLETE";
                            safeMessage = "The fresh preview could not be represented as a complete bounded review handoff.";
                        }
                        else if (state == "not_ready")
                        {
                            code = "RECONCILIATION_NOT_READY";
                            safeMessage = "Fresh manifest validation, reconciliation, or selected creation evidence was not ready.";
                        }
                    }
                    resultDiagnostics.push_back(MakeDiagnostic(code,
                        result.Code == CliExitCode::PartialExecution ? "warning" : "error",
                        safeMessage));
                    outputMessage = safeMessage;
                }
                else if (reconciliationUpdate)
                {
                    resultDiagnostics = Json::array();
                    const bool approvalRequiredBeforeIO = additionalFields.contains("updatePreflight") &&
                        additionalFields["updatePreflight"].value("reason", std::string{}) ==
                            "interactive_terminal_required";
                    const std::string code = result.Code == CliExitCode::InvalidArguments
                        ? "INVALID_ARGUMENTS"
                        : approvalRequiredBeforeIO ? "APPROVAL_REQUIRED"
                        : result.Code == CliExitCode::PartialExecution
                            ? "UPDATE_PREFLIGHT_INCOMPLETE" : "UPDATE_PREFLIGHT_REJECTED";
                    outputMessage = approvalRequiredBeforeIO
                        ? "reconcile-update requires an interactive terminal; no manifest or workspace files were read."
                        : "The guarded update preflight did not authorize the Store operation.";
                    resultDiagnostics.push_back(MakeDiagnostic(code,
                        result.Code == CliExitCode::PartialExecution ? "warning" : "error",
                        outputMessage));
                }
                Json document = {
                    {"schemaVersion", 1},
                    {"application", "BootstrapForge"},
                    {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                    {"operation", operationName},
                    {"status", StatusFor(result.Code)},
                    {"exitCode", static_cast<int>(result.Code)},
                    {"workspaceChanged", workspaceChanged},
                    {"approvalRequired", approvalRequired},
                    {"summary", {
                        {"planned", result.PlannedOperations},
                        {"completed", result.CompletedOperations},
                        {"skipped", result.SkippedOperations},
                        {"failed", result.FailedOperations},
                        {"notExecuted", notExecuted}}},
                    {"operations", operations},
                    {"diagnostics", resultDiagnostics}
                };
                for (auto field = additionalFields.begin();
                    field != additionalFields.end(); ++field)
                {
                    document[field.key()] = field.value();
                }
                if (operationName == "dry-run")
                {
                    dryRunPlan["summaryOnly"] = parsed.SummaryOnly;
                    document["plan"] = dryRunPlan;
                }
                if (!outputMessage.empty())
                {
                    document["message"] = outputMessage;
                }
                const bool boundedReconciliationJson = reconciliationPreview &&
                    document.contains("reconciliationPreview");
                const bool boundedRecoveryJson = journalInspection ||
                    journalApplyMode || journalRollback || creationRecoveryInspection ||
                    boundedReconciliationJson;
                if (boundedRecoveryJson)
                {
                    BoundRecoveryJsonMessage(document);
                }
                if (journalInspection && document.contains("recoveryInspection"))
                {
                    const auto bounded = BoundRecoveryInspectionOutput(document, result);
                    if (!bounded.Fits)
                    {
                        MakeRecoveryJsonMetadataFallback(document, result);
                    }
                    if (document["recoveryInspection"].value(
                            "outputTruncated", false))
                    {
                        error << "journal-inspect [JSON_OUTPUT_LIMIT]: "
                            << "The serialized result reached the fixed 1 MiB output limit; omitted entries are reported.\n";
                    }
                }
                if (journalApplyMode)
                {
                    const auto bounded = BoundJournalApplyOutput(document);
                    if (!bounded.Fits)
                    {
                        MakeRecoveryJsonMetadataFallback(document, result);
                    }
                    if (document.value("outputTruncated", false))
                    {
                        error << "Journal-backed apply JSON was bounded to 1 MiB; omitted target details are reported.\n";
                    }
                }
                if (journalRollback && document.contains("recoveryRollback"))
                {
                    const auto bounded = BoundJournalRollbackOutput(document);
                    if (!bounded.Fits)
                    {
                        MakeRecoveryJsonMetadataFallback(document, result);
                    }
                    if (document["recoveryRollback"].value("outputTruncated", false))
                    {
                        error << "journal-rollback [JSON_OUTPUT_LIMIT]: "
                            << "Ordered entry details were omitted to keep JSON within 1 MiB.\n";
                    }
                }
                if (boundedReconciliationJson)
                {
                    (void)BoundReconciliationPreviewOutput(document, result);
                }
                const std::string serialized = document.dump(-1, ' ', false,
                    Json::error_handler_t::replace);
                if (boundedRecoveryJson && !boundedReconciliationJson &&
                    serialized.size() > MaxRecoveryJsonDocumentBytes)
                {
                    // The metadata-only fallback is deliberately applied
                    // after all command accounting. It removes detail arrays
                    // and diagnostics but preserves outcome summaries,
                    // fingerprints, journal state, and inspection status.
                    MakeRecoveryJsonMetadataFallback(document, result);
                }
                std::string finalSerialized = boundedRecoveryJson
                    ? document.dump(-1, ' ', false,
                        Json::error_handler_t::replace)
                    : serialized;
                if (boundedRecoveryJson && !boundedReconciliationJson &&
                    finalSerialized.size() > MaxRecoveryJsonDocumentBytes)
                {
                    // Compact projection is a last-resort bounded record. It
                    // keeps the command outcome, summary, journal identity and
                    // recovery accounting while dropping nonessential fields.
                    Json compact = {
                        {"schemaVersion", document.value("schemaVersion", 1)},
                        {"operation", document.value("operation", operationName)},
                        {"status", document.value("status", std::string("internal_failure"))},
                        {"exitCode", document.value("exitCode",
                            static_cast<int>(result.Code))},
                        {"workspaceChanged", document.value("workspaceChanged", false)},
                        {"summary", document.value("summary", Json::object())},
                        {"message", "Recovery detail arrays were omitted at the output limit."},
                        {"operations", Json::array()}, {"diagnostics", Json::array()},
                        {"outputTruncated", true}};
                    if (document.contains("targetResultsComplete"))
                    {
                        compact["targetResultsComplete"] =
                            document.value("targetResultsComplete", false);
                        compact["targetResultsReturned"] =
                            document.value("targetResultsReturned", 0);
                        compact["targetResultsOmitted"] =
                            document.value("targetResultsOmitted", 0);
                        compact["targetResultsOmittedByOutput"] =
                            document.value("targetResultsOmittedByOutput", 0);
                        compact["diagnosticsReturned"] = 0;
                        compact["diagnosticsOmitted"] =
                            document.value("diagnosticsOmitted", 0);
                    }
                    if (document.contains("recoveryInspection"))
                    {
                        const auto& source = document["recoveryInspection"];
                        Json inspection = Json::object();
                        for (const char* key : {"status", "complete", "entriesInspected",
                                "entriesTotal", "entriesReturned", "entriesOmitted",
                                "entriesOmittedByStore", "entriesOmittedByOutput",
                                "diagnosticsReturned", "diagnosticsOmitted", "bytesRead",
                                "targetBytesRead", "outputTruncated",
                                "outputLimitDiagnosticCode", "interpretation",
                                "diagnosticCode", "fingerprint"})
                        {
                            if (source.contains(key))
                            {
                                inspection[key] = source[key];
                            }
                        }
                        inspection["entries"] = Json::array();
                        compact["recoveryInspection"] = std::move(inspection);
                    }
                    if (document.contains("recoveryJournal"))
                    {
                        compact["recoveryJournal"] = document["recoveryJournal"];
                    }
                    if (document.contains("recoveryRollback"))
                    {
                        compact["recoveryRollback"] = document["recoveryRollback"];
                        compact["recoveryRollback"]["entries"] = Json::array();
                    }
                    if (document.contains("creationRecoveryInspection"))
                    {
                        compact["creationRecoveryInspection"] =
                            document["creationRecoveryInspection"];
                    }
                    finalSerialized = compact.dump(-1, ' ', false,
                        Json::error_handler_t::replace);
                    if (finalSerialized.size() > MaxRecoveryJsonDocumentBytes)
                    {
                        if (creationRecoveryInspection)
                        {
                            result.Code = CliExitCode::PartialExecution;
                            const Json boundedError = {
                                {"schemaVersion", 1},
                                {"application", "BootstrapForge"},
                                {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                                {"operation", "creation-recovery-inspect"},
                                {"status", StatusFor(CliExitCode::PartialExecution)},
                                {"exitCode", static_cast<int>(CliExitCode::PartialExecution)},
                                {"workspaceChanged", false},
                                {"approvalRequired", false},
                                {"summary", {{"planned", 0}, {"completed", 0},
                                    {"skipped", 0}, {"failed", 0}, {"notExecuted", 0}}},
                                {"operations", Json::array()},
                                {"diagnostics", Json::array({MakeDiagnostic(
                                    "JSON_OUTPUT_LIMIT", "warning",
                                    "The bounded inspection result could not fit the CLI output limit.")})},
                                {"outputError", "creation_recovery_inspection_output_limit"},
                                {"outputTruncated", true}};
                            finalSerialized = boundedError.dump(-1, ' ', false,
                                Json::error_handler_t::replace);
                        }
                        else
                        {
                            error << "Recovery JSON metadata could not fit the fixed output limit.\n";
                            return result;
                        }
                    }
                }
                if (boundedReconciliationJson && finalSerialized.size() >
                    MaxRecoveryJsonDocumentBytes)
                {
                    const CliExitCode fallbackCode = result.Code == CliExitCode::FilesystemFailure
                        ? result.Code : CliExitCode::PartialExecution;
                    result.Code = fallbackCode;
                    result.Message = "Reconciliation preview metadata exceeded its fixed output bound.";
                    Json fallback = {
                        {"schemaVersion", 1}, {"operation", "reconcile-preview"},
                        {"status", StatusFor(fallbackCode)},
                        {"exitCode", static_cast<int>(fallbackCode)},
                        {"workspaceChanged", false}, {"approvalRequired", false},
                        {"message", result.Message}, {"operations", Json::array()},
                        {"diagnostics", Json::array()},
                        {"reconciliationPreview", {
                            {"reportSchemaVersion", 1},
                            {"validatedManifest", {{"status", "unavailable"}}},
                            {"initialScan", {{"status", "unavailable"}}},
                            {"reviewedPreview", {{"status", "unavailable"}}},
                            {"liveRevalidation", {{"status", "unavailable"}}},
                            {"authority", {{"established", false},
                                {"approvalRequired", false}, {"executionAuthority", false},
                                {"nativeDestinationAvailabilityVerified", false},
                                {"freshAfterReturn", false}}},
                            {"output", {{"status", "truncated"}, {"truncated", true},
                                {"reviewableHandoff", false},
                                {"maxSerializedBytes", Details::MaxSchemaV1RecoveryJsonBytes},
                                {"serializedBytes", (std::numeric_limits<std::size_t>::max)()},
                                {"outputError", "metadata_limit"}}}}}};
                    auto& outputMetadata = fallback["reconciliationPreview"]["output"];
                    std::string exactFallback;
                    std::size_t claimedFallbackBytes =
                        (std::numeric_limits<std::size_t>::max)();
                    for (std::size_t attempt = 0; attempt < 5; ++attempt)
                    {
                        outputMetadata["serializedBytes"] = claimedFallbackBytes;
                        exactFallback = fallback.dump(-1, ' ', false,
                            Json::error_handler_t::replace);
                        const auto actualFallbackBytes = exactFallback.size() +
                            RecoveryJsonPhysicalNewlineBytes;
                        if (actualFallbackBytes == claimedFallbackBytes) break;
                        claimedFallbackBytes = actualFallbackBytes;
                    }
                    outputMetadata["serializedBytes"] = exactFallback.size() +
                        RecoveryJsonPhysicalNewlineBytes;
                    finalSerialized = fallback.dump(-1, ' ', false,
                        Json::error_handler_t::replace);
                }
                output.write(finalSerialized.data(),
                    static_cast<std::streamsize>(finalSerialized.size()));
                output.put('\n');
            }
            return result;
        };

        std::ostream& humanOutput = jsonMode ? error : output;
        std::ostream& humanError = error;

        try
        {
            std::string argumentMessage;
            if (!ParseArguments(arguments, jsonMode, duplicateJson,
                    parsed, argumentMessage))
            {
                operationName = parsed.ActionName;
                const bool creationRecoveryInspection =
                    operationName == "creation-recovery-inspect";
                const bool reconciliationPreview =
                    operationName == "reconcile-preview";
                const bool reconciliationCreate =
                    operationName == "reconcile-create";
                const bool reconciliationUpdate =
                    operationName == "reconcile-update";
                if (operationName == "journal-inspect")
                {
                    humanError << "Journal inspection arguments were rejected.\n";
                }
                else if (creationRecoveryInspection)
                {
                    humanError << "Creation recovery inspection arguments were rejected.\n";
                }
                else if (reconciliationPreview)
                {
                    humanError << "Reconciliation preview arguments were rejected.\n";
                }
                else if (reconciliationCreate)
                {
                    humanError << "reconcile-create arguments were rejected before filesystem access.\n";
                }
                else if (reconciliationUpdate)
                {
                    humanError << "reconcile-update arguments were rejected before filesystem access.\n";
                }
                else
                {
                    humanError << SafeTerminalField(argumentMessage, 4096)
                        << "\n\n" << Usage;
                }
                diagnostics.push_back(MakeDiagnostic(
                    "INVALID_ARGUMENTS", "error",
                    operationName == "journal-inspect" || creationRecoveryInspection || reconciliationPreview || reconciliationCreate || reconciliationUpdate
                        ? (creationRecoveryInspection
                            ? "Creation recovery inspection arguments were rejected."
                            : (reconciliationPreview
                                ? "Reconciliation preview arguments were rejected."
                                : (reconciliationCreate
                                    ? "reconcile-create arguments were rejected before filesystem access."
                                    : (reconciliationUpdate
                                        ? "reconcile-update arguments were rejected before filesystem access."
                                        : "Journal inspection arguments were rejected."))))
                        : argumentMessage));
                return finish(Result(CliExitCode::InvalidArguments,
                    operationName == "journal-inspect" || creationRecoveryInspection || reconciliationPreview || reconciliationCreate || reconciliationUpdate
                        ? (creationRecoveryInspection
                            ? "Creation recovery inspection arguments were rejected."
                            : (reconciliationPreview
                                ? "Reconciliation preview arguments were rejected."
                                : (reconciliationCreate
                                    ? "reconcile-create arguments were rejected before filesystem access."
                                    : (reconciliationUpdate
                                        ? "reconcile-update arguments were rejected before filesystem access."
                                        : "Journal inspection arguments were rejected."))))
                        : argumentMessage));
            }
            operationName = parsed.ActionName;
            journalApplyMode = parsed.Action == Operation::Apply &&
                !parsed.JournalDirectory.empty() && !parsed.JournalFile.empty();
            if (journalApplyMode)
            {
                additionalFields["recoveryJournal"] = {
                    {"requestedFile", parsed.JournalFile},
                    {"locator", {
                        {"kind", "designated_journal_directory"},
                        {"workspaceRelativePath", nullptr},
                        {"hint", "Use the same --journal-dir value supplied to apply."}}},
                    {"fingerprint", nullptr},
                    {"publication", {
                        {"state", "not_published"},
                        {"verified", false},
                        {"uncertain", false},
                        {"residualArtifactPossible", false}}},
                    {"approvals", {
                        {"batch", "not_requested"},
                        {"changedFilesApproved", 0},
                        {"changedFilesDenied", 0},
                        {"publication", "not_requested"}}},
                    {"targetOutcome", {
                        {"changed", 0},
                        {"mutationPossible", 0},
                        {"residualArtifactPossible", false},
                        {"partial", false},
                        {"uncertain", false}}}
                };
            }
            if (parsed.Action == Operation::ReconcileUpdate)
            {
                using namespace Infrastructure::Generation;
                approvalRequired = true;
                const auto expectedRaw = Domain::Types::Hash::FromHex(
                    *parsed.ExpectedManifestBlake3);
                const auto expectedC2 = Domain::Types::Hash::FromHex(
                    *parsed.ExpectedReconciliationBlake3);
                const auto expectedD1 = Domain::Types::Hash::FromHex(
                    *parsed.ExpectedUpdateBatchBlake3);
                const auto expectedJson = [&]()
                {
                    return Json{{"manifestBlake3", expectedRaw ? Json(expectedRaw->ToHex()) : Json(nullptr)},
                        {"reconciliationBlake3", expectedC2 ? Json(expectedC2->ToHex()) : Json(nullptr)},
                        {"updateBatchBlake3", expectedD1 ? Json(expectedD1->ToHex()) : Json(nullptr)}};
                };
                if (!interactiveInput)
                {
                    const std::string failure =
                        "reconcile-update requires an interactive terminal; no manifest or workspace files were read.";
                    humanError << failure << '\n';
                    additionalFields["updatePreflight"] = {
                        {"status", "approval_required"},
                        {"reason", "interactive_terminal_required"},
                        {"storeCalled", false}, {"manifestFileObservations", 0},
                        {"workspaceFullScans", 0}, {"expectedIdentity", expectedJson()}};
                    diagnostics.push_back(MakeDiagnostic("APPROVAL_REQUIRED", "warning",
                        "Interactive approval is required before manifest or workspace access."));
                    return finish(Result(CliExitCode::ApprovalRequired, failure));
                }

                ReconciliationCliReport review;
                try
                {
                    review = BuildReconciliationCliReport(
                        parsed.Workspace, parsed.ManifestFile, std::nullopt, true);
                }
                catch (...)
                {
                    additionalFields["updatePreflight"] = {
                        {"status", "incomplete"}, {"reason", "preflight_exception"},
                        {"storeCalled", false}, {"manifestFileObservations", nullptr},
                        {"workspaceFullScans", nullptr}, {"expectedIdentity", expectedJson()}};
                    return finish(Result(CliExitCode::PartialExecution,
                        "The bounded update preflight did not complete; the Store was not called."));
                }

                const auto actualIdentity = [&]()
                {
                    if (!review.Fields.contains("updateBatchReview"))
                        return Json{{"manifestBlake3", nullptr},
                            {"reconciliationBlake3", nullptr}, {"updateBatchBlake3", nullptr}};
                    const auto& value = review.Fields["updateBatchReview"];
                    return Json{{"manifestBlake3", value.value("rawManifestBlake3", Json(nullptr))},
                        {"reconciliationBlake3", value.value("c2SemanticFingerprint", Json(nullptr))},
                        {"updateBatchBlake3", value.value("d1BatchBlake3", Json(nullptr))}};
                };
                if (review.UpdateReviewEvidence && review.UpdateReviewEvidence->Status() ==
                    Infrastructure::Generation::LiveExistingFileReplacementStatus::NotRequired)
                {
                    additionalFields["updatePreflight"] = {
                        {"status", "not_required"}, {"reason", "no_existing_file_updates"},
                        {"storeCalled", false}, {"expectedIdentity", expectedJson()},
                        {"actualIdentity", actualIdentity()},
                        {"manifestValidatedEvidenceObservations", review.Fields.contains("observationCounts")
                            ? review.Fields["observationCounts"].value(
                                "manifestValidatedEvidenceObservations", Json(nullptr)) : Json(nullptr)},
                        {"workspaceFullScansBeforeStore", review.Fields.contains("observationCounts")
                            ? review.Fields["observationCounts"]["workspaceFullScans"].value("total", Json(nullptr))
                            : Json(nullptr)}};
                    return finish(Result(CliExitCode::FilesystemFailure,
                        "No existing-file updates are required; this command has no executable work."));
                }
                bool expectedMatches = false;
                bool typedReady = review.DesiredEvidence && review.DesiredEvidence->Desired() &&
                    review.ReviewedEvidence && review.UpdateReviewEvidence &&
                    review.UpdateReviewEvidence->Status() ==
                        LiveExistingFileReplacementStatus::Ready &&
                    review.LiveEvidence &&
                    review.LiveEvidence->Status() ==
                        Infrastructure::Reconciliation::LiveReconciliationStatus::Match &&
                    review.LiveEvidence->ScopeComparisonMatches() &&
                    review.LiveEvidence->ExactRawManifestProvenanceMatches();
                if (typedReady && expectedRaw && expectedC2 && expectedD1)
                {
                    const Details::ExpectedReconciliationUpdateIdentity expected{
                        expectedRaw, expectedC2, expectedD1};
                    expectedMatches = Details::MatchesExpectedReconciliationUpdateIdentity(
                        *review.UpdateReviewEvidence, expected);
                }
                const bool projectionComplete = typedReady &&
                    IsCompleteReviewableUpdateProjection(review);
                if (review.ExitCode != CliExitCode::Success || !typedReady ||
                    !expectedMatches || !projectionComplete)
                {
                    const bool mismatch = typedReady && !expectedMatches;
                    const CliExitCode code = mismatch
                        ? CliExitCode::PlanValidationFailure
                        : review.ExitCode == CliExitCode::Success
                            ? (projectionComplete ? CliExitCode::FilesystemFailure
                                : CliExitCode::PartialExecution)
                            : review.ExitCode;
                    const char* reason = mismatch ? "expected_identity_mismatch"
                        : !projectionComplete ? "review_projection_incomplete"
                        : !typedReady ? "typed_update_evidence_not_ready"
                        : "review_preflight_failed";
                    additionalFields["updatePreflight"] = {
                        {"status", code == CliExitCode::PartialExecution
                            ? "incomplete" : "not_ready"},
                        {"reason", reason}, {"storeCalled", false},
                        {"expectedIdentity", expectedJson()},
                        {"actualIdentity", actualIdentity()},
                        {"manifestValidatedEvidenceObservations",
                            review.Fields.contains("observationCounts")
                                ? review.Fields["observationCounts"].value(
                                    "manifestValidatedEvidenceObservations", Json(nullptr))
                                : Json(nullptr)},
                        {"workspaceFullScans", review.Fields.contains("observationCounts")
                            ? review.Fields["observationCounts"]["workspaceFullScans"]["total"]
                            : Json(nullptr)},
                        {"reviewProjectionComplete", projectionComplete}};
                    return finish(Result(code, mismatch
                        ? "Fresh raw manifest, C2, or D1 identity did not match the reviewed values."
                        : "Fresh typed update evidence or its bounded review was not ready."));
                }

                auto& typedUpdate = *review.UpdateReviewEvidence;
                if (!typedUpdate.Prepared() || !typedUpdate.Prepared()->Record() ||
                    !typedUpdate.Prepared()->Provenance() || !review.DesiredEvidence ||
                    !review.ReviewedEvidence)
                {
                    additionalFields["updatePreflight"] = {
                        {"status", "not_ready"}, {"reason", "typed_update_evidence_not_ready"},
                        {"storeCalled", false}, {"expectedIdentity", expectedJson()},
                        {"actualIdentity", actualIdentity()}};
                    return finish(Result(CliExitCode::FilesystemFailure,
                        "The checked update batch evidence was unavailable."));
                }

                const auto& d1 = *typedUpdate.Prepared()->Provenance();
                const auto& v1 = *typedUpdate.Prepared()->Record();
                JournaledReconciliationExecutionLimits limits;
                ReconcileUpdateApprovalContext context;
                context.Input = &input;
                context.Error = &humanError;
                context.Review = &typedUpdate;
                context.ReviewedPreview = &*review.ReviewedEvidence;
                context.Limits = &limits;
                context.JournalFile = parsed.JournalFile;
                try
                {
                    if (!BuildUpdateApprovalCache(context, typedUpdate, *context.ReviewedPreview) ||
                        !typedUpdate.Prepared()->EncodedBytesBlake3())
                    {
                        additionalFields["updatePreflight"] = {
                            {"status", "not_ready"}, {"reason", "approval_evidence_cache_unavailable"},
                            {"storeCalled", false}, {"expectedIdentity", expectedJson()},
                            {"actualIdentity", actualIdentity()}};
                        return finish(Result(CliExitCode::FilesystemFailure,
                            "Bounded approval evidence could not be prepared; the Store was not called."));
                    }
                    context.WorkspaceIdentity = v1.WorkspaceIdentity();
                    context.RawManifestHash = d1.RawManifestHash().ToHex();
                    context.C2SemanticFingerprint = d1.C2SemanticFingerprint().ToHex();
                    context.D1BatchIdentity = d1.BatchIdentity().ToHex();
                    context.PayloadIntegrityBlake3 = v1.IntegrityBlake3();
                    context.EncodedJournalBlake3 = typedUpdate.Prepared()->EncodedBytesBlake3()->ToHex();
                }
                catch (...)
                {
                    additionalFields["updatePreflight"] = {
                        {"status", "incomplete"}, {"reason", "approval_evidence_cache_failed"},
                        {"storeCalled", false}, {"expectedIdentity", expectedJson()},
                        {"actualIdentity", actualIdentity()}};
                    return finish(Result(CliExitCode::PartialExecution,
                        "Bounded approval evidence preparation failed; the Store was not called."));
                }
                const std::filesystem::path expectedJournalPath =
                    PathFromUtf8Bytes(d1.C2CanonicalRootPath()) /
                    ".bootstrapforge" / "journals" / std::filesystem::path(parsed.JournalFile);

                const auto authorizeBatch = [&](const JournaledReconciliationApprovalView& view)
                {
                    ++context.BatchInvocations;
                    try
                    {
                        return ReconcileUpdateApproval(view, context,
                            ReconcileUpdateApprovalPhase::Batch, std::nullopt);
                    }
                    catch (...)
                    {
                        context.CallbackException = true;
                        context.ViewRejected = true;
                        context.FailedGate = "bridge_callback_exception";
                        return false;
                    }
                };
                const auto approveFile = [&](const JournaledReconciliationApprovalView& view,
                    const JournaledReconciliationTargetApprovalView& target)
                {
                    if (context.FileCallbackInvocations !=
                        (std::numeric_limits<std::size_t>::max)())
                        ++context.FileCallbackInvocations;
                    const auto index = context.NextFile;
                    try
                    {
                        if (index < context.FileInvocations.size() &&
                            context.FileInvocations[index] != (std::numeric_limits<std::uint8_t>::max)())
                            ++context.FileInvocations[index];
                        if (index >= context.Targets.size() ||
                            !UpdateTargetMatchesCachedReview(target, context.Targets[index]))
                        {
                            context.ViewRejected = true;
                            context.FailedGate = "file_callback_target_mismatch";
                            return false;
                        }
                        return ReconcileUpdateApproval(view, context,
                            ReconcileUpdateApprovalPhase::File, index);
                    }
                    catch (...)
                    {
                        context.CallbackException = true;
                        context.ViewRejected = true;
                        context.FailedGate = "bridge_callback_exception";
                        return false;
                    }
                };
                const auto authorizePublication = [&](const JournaledReconciliationApprovalView& view)
                {
                    ++context.PublicationInvocations;
                    try
                    {
                        return ReconcileUpdateApproval(view, context,
                            ReconcileUpdateApprovalPhase::Publication, std::nullopt);
                    }
                    catch (...)
                    {
                        context.CallbackException = true;
                        context.ViewRejected = true;
                        context.FailedGate = "bridge_callback_exception";
                        return false;
                    }
                };

                auto statusToken = [](JournaledReconciliationStatus value) noexcept
                {
                    switch (value)
                    {
                    case JournaledReconciliationStatus::Completed: return "completed";
                    case JournaledReconciliationStatus::NotRequired: return "not_required";
                    case JournaledReconciliationStatus::Denied: return "denied";
                    case JournaledReconciliationStatus::Changed: return "changed";
                    case JournaledReconciliationStatus::Incomplete: return "incomplete";
                    case JournaledReconciliationStatus::Blocked: return "blocked";
                    case JournaledReconciliationStatus::Failed: return "failed";
                    case JournaledReconciliationStatus::Partial: return "partial";
                    case JournaledReconciliationStatus::Uncertain: return "uncertain";
                    case JournaledReconciliationStatus::Unsupported: return "unsupported";
                    }
                    return "invalid_status";
                };
                auto safeCode = [](std::string_view value) -> Json
                {
                    if (value.empty() || value.size() > 96) return nullptr;
                    for (const unsigned char ch : value)
                        if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_'))
                            return nullptr;
                    return std::string(value);
                };

                const auto emitFallback = [&](const JournaledReconciliationExecutionResult* native,
                    const char* reportFailure, bool fullyVerified) noexcept
                {
                    Details::GuardedUpdateFallbackFacts facts;
                    facts.NativeAvailable = native != nullptr;
                    facts.FullyVerified = fullyVerified;
                    facts.ReportFailure = reportFailure;
                    facts.JournalFile = parsed.JournalFile;
                    facts.BridgeBatchCallbacks = context.BatchInvocations;
                    facts.BridgeFileCallbacks = context.FileCallbackInvocations;
                    facts.BridgePublicationCallbacks = context.PublicationInvocations;
                    facts.BridgeBatchGrants = context.BatchGrants;
                    facts.BridgeFileGrants = context.FileGrants;
                    facts.BridgePublicationGrants = context.PublicationGrants;
                    facts.FailedGate = context.FailedGate;
                    facts.FailureKind = context.UserDenied ? "user_denial"
                        : context.PromptDisplayFailed ? "prompt_display_failure"
                        : context.CallbackException ? "bridge_callback_exception"
                        : context.ViewRejected ? "approval_view_rejected"
                        : std::string_view(reportFailure) == "native_result_unavailable"
                            ? "native_result_unavailable" : "report_projection_failure";
                    facts.DeniedPhase = context.UserDenied ? context.FailedGate : std::string_view{};
                    facts.DeniedFileIndexKnown = context.UserDenied &&
                        std::string_view(context.FailedGate) == "file";
                    facts.DeniedFileIndex = context.NextFile;
                    if (native != nullptr)
                    {
                        facts.NativeStatus = statusToken(native->Status);
                        facts.NativeDiagnosticCode = native->DiagnosticCode;
                        facts.WorkspaceChanged = native->JournalPublished;
                        facts.PossibleWorkspaceMutation = native->OutcomeUncertain ||
                            native->JournalPublicationUncertain || native->JournalResidualArtifactPossible ||
                            native->TargetResidualArtifactPossible;
                        facts.NativeOutcomeUncertain = native->OutcomeUncertain;
                        facts.JournalPublished = native->JournalPublished;
                        facts.JournalContentVerified = native->JournalContentVerified;
                        facts.JournalPinnedAndVerified = native->JournalPinnedAndVerified;
                        facts.JournalFinalVerificationAttempted = native->JournalFinalVerificationAttempted;
                        facts.JournalFinalVerificationSucceeded = native->JournalFinalVerificationSucceeded;
                        facts.JournalPublicationUncertain = native->JournalPublicationUncertain;
                        facts.JournalResidualArtifactPossible = native->JournalResidualArtifactPossible;
                        facts.JournalError = static_cast<int>(native->JournalError);
                        facts.TargetsFinalVerificationAttempted = native->TargetsFinalVerificationAttempted;
                        facts.TargetsFinalVerificationSucceeded = native->TargetsFinalVerificationSucceeded;
                        facts.Partial = native->Partial;
                        facts.TargetResidualArtifactPossible = native->TargetResidualArtifactPossible;
                        facts.NativeBatchCallbacks = native->BatchApprovals;
                        facts.NativeFileCallbacks = native->FileApprovals;
                        facts.NativePublicationCallbacks = native->PublicationApprovals;
                        facts.StepsSourceCount = native->Steps.size();
                        facts.StepsSourceCountKnown = true;
                        for (const auto& step : native->Steps)
                        {
                            if (step.StageCreated) { ++facts.StageCreatedSteps; facts.WorkspaceChanged = true; }
                            if (step.StageCleanupVerified) ++facts.StageCleanupVerifiedSteps;
                            if (step.RenameAttempted) ++facts.RenameAttemptedSteps;
                            if (step.RenameSucceeded) ++facts.RenameSucceededSteps;
                            if (step.InstalledBytesVerified) ++facts.InstalledBytesVerifiedSteps;
                            if (step.MutationConfirmed)
                            {
                                ++facts.ConfirmedStepMutations;
                                facts.WorkspaceChanged = true;
                            }
                            if (step.MutationPossible || step.ResidualArtifactPossible)
                            {
                                ++facts.PossibleStepMutations;
                                facts.PossibleWorkspaceMutation = true;
                            }
                            if (step.ResidualArtifactPossible) ++facts.ResidualStepArtifacts;
                        }
                    }
                    return Details::WriteGuardedUpdateFallbackOnce(output, facts);
                };

                JournaledReconciliationExecutionResult native;
                try
                {
                    native = RecoveryJournalStore{}.ExecuteExistingFileReconciliationWithJournal(
                        *review.DesiredEvidence, *review.ReviewedEvidence, parsed.Workspace,
                        parsed.JournalFile, authorizeBatch, approveFile, authorizePublication, limits);
                }
                catch (...)
                {
                    (void)emitFallback(nullptr, "native_result_unavailable", false);
                    CliResult failed = Result(CliExitCode::PartialExecution);
                    failed.PlannedOperations = 1;
                    failed.FailedOperations = 1;
                    return failed;
                }

                bool operationVerified = false;
                bool reportTransportAttempted = false;
                try
                {
                const auto& nativeTargets = d1.Targets();
                bool allFileCallbacksOnce = context.FileInvocations.size() == nativeTargets.size() &&
                    std::all_of(context.FileInvocations.begin(), context.FileInvocations.end(),
                        [](std::uint8_t count) { return count == 1; });
                bool returnedIdentityMatches = native.WorkspaceIdentity == context.WorkspaceIdentity &&
                    !native.JournalIdentity.empty() && native.JournalPath.has_filename() &&
                    native.JournalPath == expectedJournalPath &&
                    native.PayloadIntegrityBlake3 == context.PayloadIntegrityBlake3 &&
                    native.EncodedJournalBlake3 == context.EncodedJournalBlake3 &&
                    native.Steps.size() == nativeTargets.size();
                if (returnedIdentityMatches)
                {
                    for (std::size_t index = 0; index < native.Steps.size(); ++index)
                        if (native.Steps[index].RelativePath != nativeTargets[index].RelativePath())
                            returnedIdentityMatches = false;
                }
                const bool callbacksOnce = context.BatchInvocations == 1 &&
                    context.PublicationInvocations == 1 && allFileCallbacksOnce &&
                    context.BatchGrants == 1 && context.FileGrants == nativeTargets.size() &&
                    context.PublicationGrants == 1 &&
                    native.BatchApprovals == 1 && native.FileApprovals == nativeTargets.size() &&
                    native.PublicationApprovals == 1;
                bool nativeStepsVerified = native.Steps.size() == nativeTargets.size();
                for (std::size_t index = 0; index < native.Steps.size(); ++index)
                {
                    const auto& step = native.Steps[index];
                    nativeStepsVerified = nativeStepsVerified &&
                        step.RelativePath == nativeTargets[index].RelativePath() &&
                        step.Status == JournaledReconciliationStepStatus::Replaced &&
                        step.RenameAttempted && step.RenameSucceeded &&
                        step.InstalledBytesVerified && step.MutationConfirmed &&
                        !step.MutationPossible && !step.ResidualArtifactPossible;
                }
                const bool nativeVerified = native.Status == JournaledReconciliationStatus::Completed &&
                    native.JournalPublished && native.JournalContentVerified &&
                    native.JournalPinnedAndVerified && native.JournalFinalVerificationAttempted &&
                    native.JournalFinalVerificationSucceeded &&
                    native.TargetsFinalVerificationAttempted &&
                    native.TargetsFinalVerificationSucceeded && nativeStepsVerified &&
                    !native.Partial && !native.OutcomeUncertain &&
                    !native.JournalPublicationUncertain &&
                    !native.JournalResidualArtifactPossible &&
                    !native.TargetResidualArtifactPossible;
                const bool bridgeFailure = context.ViewRejected || context.PromptDisplayFailed ||
                    context.CallbackException ||
                    (nativeVerified && (!returnedIdentityMatches || !callbacksOnce));
                operationVerified = nativeVerified && !bridgeFailure && callbacksOnce &&
                    returnedIdentityMatches && context.NextFile == nativeTargets.size();
                const bool confirmedEffects = native.JournalPublished || std::any_of(
                    native.Steps.begin(), native.Steps.end(), [](const auto& step)
                    { return step.StageCreated || step.MutationConfirmed; });
                const bool possibleEffects = native.OutcomeUncertain ||
                    native.JournalPublicationUncertain || native.JournalResidualArtifactPossible ||
                    native.TargetResidualArtifactPossible || std::any_of(
                        native.Steps.begin(), native.Steps.end(), [](const auto& step)
                        { return step.MutationPossible || step.ResidualArtifactPossible; });
                CliExitCode code = CliExitCode::FilesystemFailure;
                if (operationVerified) code = CliExitCode::Success;
                else if (context.UserDenied && !confirmedEffects && !possibleEffects)
                    code = CliExitCode::ApprovalDenied;
                else if (native.Status == JournaledReconciliationStatus::Changed ||
                    native.Status == JournaledReconciliationStatus::Incomplete ||
                    native.Status == JournaledReconciliationStatus::Partial ||
                    native.Status == JournaledReconciliationStatus::Uncertain ||
                    confirmedEffects || possibleEffects)
                    code = CliExitCode::PartialExecution;

                CliResult cliResult = Result(code);
                cliResult.PlannedOperations = 1;
                cliResult.CompletedOperations = operationVerified ? 1 : 0;
                cliResult.FailedOperations = operationVerified ? 0 : 1;
                auto statusName = [&](JournaledReconciliationStepStatus value) noexcept
                {
                    switch (value)
                    {
                    case JournaledReconciliationStepStatus::NotExecuted: return "not_executed";
                    case JournaledReconciliationStepStatus::NoOp: return "no_op";
                    case JournaledReconciliationStepStatus::Replaced: return "replaced";
                    case JournaledReconciliationStepStatus::Failed: return "failed";
                    }
                    return "invalid_status";
                };
                bool reportWritten = false;
                try
                {
                    std::size_t projectedStepBytes = 16'384;
                    for (const auto& step : native.Steps)
                    {
                        const auto boundedContribution = [&](std::size_t amount) noexcept
                        {
                            if (amount > (std::numeric_limits<std::size_t>::max)() / 6) return false;
                            const auto escaped = amount * 6;
                            if (escaped > MaxRecoveryJsonDocumentBytes ||
                                projectedStepBytes > MaxRecoveryJsonDocumentBytes - escaped ||
                                projectedStepBytes + escaped > MaxRecoveryJsonDocumentBytes - 512)
                                return false;
                            projectedStepBytes += escaped + 512;
                            return true;
                        };
                        if (!boundedContribution(step.RelativePath.size()) ||
                            !boundedContribution(step.DiagnosticCode.size()))
                            throw std::length_error("step projection exceeds output cap");
                    }
                    Json steps = Json::array();
                    for (const auto& step : native.Steps)
                    {
                        steps.push_back({{"relativePath", step.RelativePath},
                            {"status", statusName(step.Status)},
                            {"stageCreated", step.StageCreated},
                            {"stageCleanupVerified", step.StageCleanupVerified},
                            {"renameAttempted", step.RenameAttempted},
                            {"renameSucceeded", step.RenameSucceeded},
                            {"installedBytesVerified", step.InstalledBytesVerified},
                            {"mutationConfirmed", step.MutationConfirmed},
                            {"mutationPossible", step.MutationPossible},
                            {"residualArtifactPossible", step.ResidualArtifactPossible},
                            {"diagnosticCode", safeCode(step.DiagnosticCode)}});
                    }
                    Json document = {
                        {"schemaVersion", 1}, {"application", "BootstrapForge"},
                        {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                        {"operation", "reconcile-update"}, {"status", StatusFor(code)},
                        {"exitCode", static_cast<int>(code)},
                        {"workspaceChanged", confirmedEffects},
                        {"possibleWorkspaceMutation", possibleEffects},
                        {"workspaceChangeState", confirmedEffects ? "confirmed"
                            : possibleEffects ? "possible" : "none_observed"},
                        {"approvalRequired", true},
                        {"summary", {{"planned", 1},
                            {"completed", cliResult.CompletedOperations}, {"skipped", 0},
                            {"failed", cliResult.FailedOperations}, {"notExecuted", 0}}},
                        {"operations", Json::array()}, {"diagnostics", Json::array()},
                        {"preflight", {
                            {"manifestValidatedEvidenceObservations", review.Fields.contains("observationCounts")
                                ? review.Fields["observationCounts"].value(
                                    "manifestValidatedEvidenceObservations", Json(nullptr)) : Json(nullptr)},
                            {"workspaceFullScansBeforeStore", review.Fields.contains("observationCounts")
                                ? review.Fields["observationCounts"]["workspaceFullScans"].value("total", Json(nullptr))
                                : Json(nullptr)},
                            {"scanCountsExcludeD3NativeWork", true},
                            {"reviewedEvidenceOwned", true}}},
                        {"updateExecution", {
                            {"reportCompleteness", "complete"},
                            {"nativeResultAvailable", true},
                            {"nativeStatus", statusToken(native.Status)},
                            {"nativeDiagnosticCode", safeCode(native.DiagnosticCode)},
                            {"bridgeFailure", bridgeFailure},
                            {"bridgeFailureGate", context.FailedGate},
                            {"returnedIdentityMatches", returnedIdentityMatches},
                            {"allRequiredCallbacksOnce", callbacksOnce},
                            {"journal", {{"file", parsed.JournalFile},
                                {"payloadIntegrityBlake3", native.PayloadIntegrityBlake3.empty()
                                    ? Json(nullptr) : Json(native.PayloadIntegrityBlake3)},
                                {"encodedBlake3", native.EncodedJournalBlake3.empty()
                                    ? Json(nullptr) : Json(native.EncodedJournalBlake3)},
                                {"published", native.JournalPublished},
                                {"contentVerified", native.JournalContentVerified},
                                {"pinnedAndVerified", native.JournalPinnedAndVerified},
                                {"finalVerificationAttempted", native.JournalFinalVerificationAttempted},
                                {"finalVerificationSucceeded", native.JournalFinalVerificationSucceeded},
                                {"publicationUncertain", native.JournalPublicationUncertain},
                                {"error", static_cast<int>(native.JournalError)},
                                {"residualArtifactPossible", native.JournalResidualArtifactPossible}}},
                            {"targetVerification", {{"attempted", native.TargetsFinalVerificationAttempted},
                                {"succeeded", native.TargetsFinalVerificationSucceeded},
                                {"partial", native.Partial}, {"outcomeUncertain", native.OutcomeUncertain},
                                {"residualArtifactPossible", native.TargetResidualArtifactPossible}}},
                            {"approvals", {
                                {"nativeCallbackInvocations", {{"batch", native.BatchApprovals},
                                    {"files", native.FileApprovals}, {"publication", native.PublicationApprovals}}},
                                {"bridgeCallbackInvocations", {{"batch", context.BatchInvocations},
                                    {"files", context.FileCallbackInvocations},
                                    {"publication", context.PublicationInvocations}}},
                                {"bridgeGrants", {{"batch", context.BatchGrants},
                                    {"files", context.FileGrants}, {"publication", context.PublicationGrants}}},
                                {"failureKind", context.UserDenied ? "user_denial"
                                    : context.PromptDisplayFailed ? "prompt_display_failure"
                                    : context.CallbackException ? "bridge_callback_exception"
                                    : context.ViewRejected ? "approval_view_rejected" : "none"},
                                {"deniedAtPhase", context.UserDenied ? Json(context.FailedGate) : Json(nullptr)},
                                {"deniedFileIndex", context.UserDenied &&
                                    std::string_view(context.FailedGate) == "file"
                                        ? Json(context.NextFile) : Json(nullptr)},
                                {"deniedFileIndexBase", 0}}},
                            {"deferredScope", {{"creates", native.DeferredCreateCandidates},
                                {"informationalExtras", native.InformationalUnmanagedExtras},
                                {"deletesInferred", false}}},
                            {"resourceAccounting", {{"targetBytesReserved", native.TargetBytesReserved},
                                {"targetBytesRead", native.TargetBytesRead},
                                {"targetBytesWrittenReserved", native.TargetBytesWrittenReserved},
                                {"targetOperationBytesReserved", native.TargetOperationBytesReserved},
                                {"targetBytesWritten", native.TargetBytesWritten},
                                {"scanBytesReserved", native.ScanBytesReserved},
                                {"scanBytesRead", native.ScanBytesRead},
                                {"journalBytesReserved", native.JournalBytesReserved},
                                {"journalBytesRead", native.JournalBytesRead},
                                {"journalBytesWritten", native.JournalBytesWritten},
                                {"streamMetadataBytesReserved", native.StreamMetadataBytesReserved},
                                {"streamMetadataBytesRead", native.StreamMetadataBytesRead},
                                {"streamMetadataBytesReservationConsumed", native.StreamMetadataBytesReservationConsumed},
                                {"approvalMetadataBytesAccounted", native.ApprovalMetadataBytesAccounted},
                                {"resultMetadataBytesReserved", native.ResultMetadataBytesReserved},
                                {"peakNativeHandlesReserved", native.PeakNativeHandlesReserved}}},
                            {"stepsSourceCount", native.Steps.size()},
                            {"stepsReturned", steps.size()}, {"stepsOmitted", 0},
                            {"steps", std::move(steps)},
                            {"limitations", "No multi-file atomicity or directory-entry power-loss durability is promised. Historical records do not prove authorship. The v1 journal covers default-stream bytes only; ACLs, owner, timestamps, attributes and ADS are not preserved. No automatic rollback or historical cleanup is performed."},
                            {"authority", {{"executionAuthorityReturned", false},
                                {"nativeHandlesReturned", false}, {"reusableApprovalReturned", false}}}}},
                        {"output", {{"maxSerializedBytes", Details::MaxSchemaV1RecoveryJsonBytes},
                            {"serializedBytes", 0}}}};
                    std::size_t claimed = (std::numeric_limits<std::size_t>::max)();
                    std::string serialized;
                    for (int attempt = 0; attempt < 5; ++attempt)
                    {
                        document["output"]["serializedBytes"] = claimed;
                        serialized = document.dump(-1, ' ', false,
                            Json::error_handler_t::replace);
                        if (serialized.size() > (std::numeric_limits<std::size_t>::max)() -
                            RecoveryJsonPhysicalNewlineBytes)
                            throw std::length_error("serialized output size overflow");
                        const auto exact = serialized.size() + RecoveryJsonPhysicalNewlineBytes;
                        if (exact == claimed) break;
                        claimed = exact;
                    }
                    document["output"]["serializedBytes"] = serialized.size() +
                        RecoveryJsonPhysicalNewlineBytes;
                    serialized = document.dump(-1, ' ', false,
                        Json::error_handler_t::replace);
                    if (serialized.size() + RecoveryJsonPhysicalNewlineBytes >
                        Details::MaxSchemaV1RecoveryJsonBytes)
                        throw std::length_error("serialized output limit exceeded");
                    serialized.push_back('\n');
                    reportTransportAttempted = true;
                    reportWritten = Details::WriteGuardedCreationReportOnce(output,
                        serialized.data(), static_cast<std::streamsize>(serialized.size()));
                }
                catch (...)
                {
                    (void)emitFallback(&native, "result_projection_incomplete", operationVerified);
                    cliResult.Code = CliExitCode::PartialExecution;
                    return cliResult;
                }
                if (!reportWritten)
                {
                    cliResult.Code = CliExitCode::PartialExecution;
                    cliResult.Message.clear();
                }
                return cliResult;
                }
                catch (...)
                {
                    if (!reportTransportAttempted)
                        (void)emitFallback(&native, "result_projection_incomplete", operationVerified);
                    CliResult failed = Result(CliExitCode::PartialExecution);
                    failed.PlannedOperations = 1;
                    failed.CompletedOperations = operationVerified ? 1 : 0;
                    failed.FailedOperations = operationVerified ? 0 : 1;
                    return failed;
                }
            }

            if (parsed.Action == Operation::JournalRollback)
            {
                additionalFields["recoveryRollback"] = {
                    {"status", "not_started"},
                    {"journalVerified", false},
                    {"fingerprint", nullptr},
                    {"journalWritePerformed", false},
                    {"journalDeletePerformed", false},
                    {"requestedFile", parsed.JournalFile},
                    {"locator", {
                        {"kind", "designated_journal_directory"},
                        {"hint", "Reuse the same --journal-dir value supplied to journal-rollback."}}},
                    {"complete", false},
                    {"confirmedRestorations", 0},
                    {"possibleMutations", 0},
                    {"partial", false},
                    {"uncertain", false},
                    {"residualArtifactPossible", false},
                    {"diagnosticCode", nullptr},
                    {"entriesTotal", 0},
                    {"entriesReturned", 0},
                    {"entriesOmitted", 0},
                    {"outputTruncated", false},
                    {"entries", Json::array()}};
            }
            if (parsed.Help)
            {
                if (jsonMode)
                {
                    message = std::string(Usage);
                }
                else
                {
                    output << Usage;
                }
                return finish(Result(CliExitCode::Success, message));
            }
            if (parsed.Version)
            {
#ifndef BOOTSTRAPFORGE_CLI_VERSION
#define BOOTSTRAPFORGE_CLI_VERSION "0.0.0"
#endif
                if (jsonMode)
                {
                    message = std::string("BootstrapForgeCLI ") +
                        BOOTSTRAPFORGE_CLI_VERSION;
                }
                else
                {
                    output << "BootstrapForgeCLI " << BOOTSTRAPFORGE_CLI_VERSION << '\n';
                }
                return finish(Result(CliExitCode::Success, message));
            }

            if (parsed.Action == Operation::JournalInspect)
            {
                const auto inspection = Infrastructure::Generation::RecoveryJournalStore{}
                    .Inspect(parsed.Workspace, parsed.JournalDirectory,
                        parsed.JournalFile, parsed.RecoveryLimits);
                additionalFields["recoveryInspection"] =
                    MakeRecoveryInspectionFields(inspection);
                CliExitCode exitCode = CliExitCode::Success;
                switch (inspection.Status)
                {
                case Infrastructure::Generation::RecoveryJournalInspectionStatus::Complete:
                    break;
                case Infrastructure::Generation::RecoveryJournalInspectionStatus::Incomplete:
                    exitCode = CliExitCode::PartialExecution;
                    break;
                case Infrastructure::Generation::RecoveryJournalInspectionStatus::Blocked:
                case Infrastructure::Generation::RecoveryJournalInspectionStatus::UnsupportedPlatform:
                    exitCode = CliExitCode::FilesystemFailure;
                    break;
                }
                const std::string statusMessage = RecoveryStatusMessage(inspection.Status);
                if (inspection.Status !=
                    Infrastructure::Generation::RecoveryJournalInspectionStatus::Complete)
                {
                    const std::string code = SafeRecoveryDiagnosticCode(
                        inspection.DiagnosticCode);
                    humanError << "journal-inspect [" << code << "]: "
                        << statusMessage << '\n';
                }
                return finish(Result(exitCode, statusMessage));
            }

            if (parsed.Action == Operation::CreationRecoveryInspect)
            {
                const auto inspection = Infrastructure::Generation::RecoveryJournalStore{}
                    .InspectCreationRecovery(parsed.Workspace,
                        *parsed.CreationOperationId, parsed.CreationRecoveryLimits);
                additionalFields["creationRecoveryInspection"] =
                    MakeCreationRecoveryInspectionFields(
                        inspection, parsed.CreationRecoveryLimits);
                CliExitCode exitCode = CliExitCode::Success;
                switch (inspection.Status())
                {
                case Infrastructure::Generation::CreationRecoveryInspectionStatus::Complete:
                    break;
                case Infrastructure::Generation::CreationRecoveryInspectionStatus::Incomplete:
                    exitCode = CliExitCode::PartialExecution;
                    break;
                case Infrastructure::Generation::CreationRecoveryInspectionStatus::Blocked:
                case Infrastructure::Generation::CreationRecoveryInspectionStatus::UnsupportedPlatform:
                    exitCode = CliExitCode::FilesystemFailure;
                    break;
                }
                using Infrastructure::Generation::CreationRecoveryInspectionStatus;
                std::string statusMessage;
                switch (inspection.Status())
                {
                case CreationRecoveryInspectionStatus::Complete:
                    statusMessage = "Read-only creation recovery observation completed.";
                    break;
                case CreationRecoveryInspectionStatus::Incomplete:
                    statusMessage = "Creation recovery observation is incomplete under its bounded limits.";
                    break;
                case CreationRecoveryInspectionStatus::Blocked:
                    statusMessage = "Creation recovery evidence could not be safely inspected.";
                    break;
                case CreationRecoveryInspectionStatus::UnsupportedPlatform:
                    statusMessage = "Creation recovery inspection is unsupported on this platform.";
                    break;
                }
                if (inspection.Status() !=
                    CreationRecoveryInspectionStatus::Complete)
                {
                    humanError << "creation-recovery-inspect ["
                        << CreationReasonName(inspection.Reason()) << "]: "
                        << statusMessage << '\n';
                }
                return finish(Result(exitCode, statusMessage));
            }

            if (parsed.Action == Operation::ReconcilePreview)
            {
                auto report = BuildReconciliationCliReport(
                    parsed.Workspace, parsed.ManifestFile, parsed.SelectedCreatePath,
                    parsed.ReviewExistingFileUpdates, parsed.ExplicitScopeExclusions);
                additionalFields["reconciliationPreview"] = std::move(report.Fields);
                return finish(Result(report.ExitCode, std::move(report.Message)));
            }

            if (parsed.Action == Operation::ReconcileCreate)
            {
                using namespace Infrastructure::Generation;
                using Infrastructure::Reconciliation::LiveReconciliationStatus;
                approvalRequired = true;
                const std::string operationIdText =
                    std::to_string(*parsed.CreationOperationId);
                const auto expectedRaw = Domain::Types::Hash::FromHex(
                    *parsed.ExpectedManifestBlake3);
                const auto expectedC2 = Domain::Types::Hash::FromHex(
                    *parsed.ExpectedReconciliationBlake3);
                const auto expectedE2 = Domain::Types::Hash::FromHex(
                    *parsed.ExpectedCreationIntentBlake3);
                Json expectedIdentity = {
                    {"manifestBlake3", expectedRaw ? Json(expectedRaw->ToHex()) : Json(nullptr)},
                    {"reconciliationBlake3", expectedC2 ? Json(expectedC2->ToHex()) : Json(nullptr)},
                    {"creationIntentBlake3", expectedE2 ? Json(expectedE2->ToHex()) : Json(nullptr)}};

                if (!interactiveInput)
                {
                    const std::string failure =
                        "reconcile-create requires an interactive terminal; no manifest or workspace files were read.";
                    humanError << failure << '\n';
                    additionalFields["creationPreflight"] = {
                        {"status", "approval_required"},
                        {"reason", "interactive_terminal_required"},
                        {"storeCalled", false}, {"callbacksInvoked", 0},
                        {"expectedIdentity", std::move(expectedIdentity)},
                        {"manifestFileObservations", 0}, {"workspaceFullScans", 0}};
                    diagnostics.push_back(MakeDiagnostic(
                        "APPROVAL_REQUIRED", "warning",
                        "Interactive approval is required before manifest or workspace access."));
                    return finish(Result(CliExitCode::ApprovalRequired, failure));
                }

                auto report = BuildReconciliationCliReport(
                    parsed.Workspace, parsed.ManifestFile, parsed.SelectedCreatePath, false);
                const auto jsonStringOrNull = [](const Json& value,
                    std::string_view key) -> Json
                {
                    if (!value.is_object() || !value.contains(key) ||
                        !value[std::string(key)].is_string()) return nullptr;
                    return value[std::string(key)];
                };
                Json actualIdentity = {
                    {"manifestBlake3", jsonStringOrNull(
                        report.Fields.value("validatedManifest", Json::object()),
                        "rawManifestBlake3")},
                    {"reconciliationBlake3", jsonStringOrNull(
                        report.Fields.value("reviewedPreview", Json::object()),
                        "semanticFingerprint")},
                    {"creationIntentBlake3", jsonStringOrNull(
                        report.Fields.value("selectedCreationIntent", Json::object()),
                        "intentIdentity")}};

                const bool typedEvidenceReady = report.DesiredEvidence &&
                    report.DesiredEvidence->Status() ==
                        Application::Manifest::DesiredManifestValidationStatus::Ready &&
                    report.DesiredEvidence->Desired() != nullptr &&
                    report.ReviewedEvidence && report.ReviewedEvidence->IsValid() &&
                    report.ReviewedEvidence->Status() ==
                        Infrastructure::Reconciliation::ReconciliationPreviewStatus::Ready &&
                    report.LiveEvidence && report.LiveEvidence->Status() == LiveReconciliationStatus::Match &&
                    report.LiveEvidence->ScopeComparisonMatches() &&
                    report.LiveEvidence->ExactRawManifestProvenanceMatches() &&
                    report.SelectedIntent && report.SelectedIntent->Succeeded() &&
                    report.SelectedIntent->Intent && report.SelectedIntent->Intent->IsReady();
                bool expectedIdentityMatches = false;
                if (typedEvidenceReady && expectedRaw && expectedC2 && expectedE2)
                {
                    const Details::ExpectedReconciliationCreationIdentity expected{
                        expectedRaw, expectedC2, expectedE2, *parsed.SelectedCreatePath};
                    expectedIdentityMatches = Details::MatchesExpectedReconciliationCreationIdentity(
                        *report.SelectedIntent, expected);
                }
                const bool completeProjection = typedEvidenceReady &&
                    IsCompleteReviewableReconciliationProjection(report);
                if (report.ExitCode != CliExitCode::Success || !typedEvidenceReady ||
                    !expectedIdentityMatches || !completeProjection)
                {
                    std::string reason = "fresh_evidence_not_ready";
                    CliExitCode failureCode = report.ExitCode;
                    if (report.ExitCode == CliExitCode::Success && !typedEvidenceReady)
                    {
                        reason = "typed_evidence_unavailable";
                        failureCode = CliExitCode::FilesystemFailure;
                    }
                    else if (report.ExitCode == CliExitCode::Success && !expectedIdentityMatches)
                    {
                        reason = "expected_identity_mismatch";
                        failureCode = CliExitCode::PlanValidationFailure;
                    }
                    else if (typedEvidenceReady && expectedIdentityMatches &&
                        !completeProjection)
                    {
                        reason = "preview_projection_incomplete";
                        failureCode = CliExitCode::PartialExecution;
                    }
                    additionalFields["creationPreflight"] = {
                        {"status", "not_ready"}, {"reason", reason},
                        {"storeCalled", false}, {"callbacksInvoked", 0},
                        {"expectedIdentity", std::move(expectedIdentity)},
                        {"actualIdentity", std::move(actualIdentity)},
                        {"selectedRelativePath", *parsed.SelectedCreatePath},
                        {"manifestFileObservations",
                            report.DesiredEvidence ? Json(1) : Json(0)},
                        {"workspaceFullScans",
                            report.LiveEvidence ? Json(2) : Json(nullptr)},
                        {"initialPreviewExitCode", static_cast<int>(report.ExitCode)},
                        {"completeReviewableProjection", completeProjection}};
                    diagnostics.push_back(MakeDiagnostic(
                        reason == "expected_identity_mismatch"
                            ? "EXPECTED_IDENTITY_MISMATCH" : "RECONCILIATION_NOT_READY",
                        failureCode == CliExitCode::PartialExecution ? "warning" : "error",
                        reason == "expected_identity_mismatch"
                            ? "Fresh typed evidence did not match all three expected fingerprints and the exact selected path."
                            : "Fresh bounded validation, scan, C2/C3 comparison, E2 intent, or complete output projection was not ready."));
                    humanError << "reconcile-create preflight ["
                        << (reason == "expected_identity_mismatch"
                            ? "EXPECTED_IDENTITY_MISMATCH" : "RECONCILIATION_NOT_READY")
                        << "]: no Store approval or mutation was attempted.\n";
                    return finish(Result(failureCode,
                        reason == "expected_identity_mismatch"
                            ? "Fresh reviewed identities did not match the expected values."
                            : report.Message));
                }

                const auto& intent = *report.SelectedIntent->Intent;
                const auto rootDigest = RootIdentityDigest(intent.Binding().ReviewedRoot);
                if (!rootDigest)
                {
                    additionalFields["creationPreflight"] = {
                        {"status", "not_ready"}, {"reason", "root_identity_unavailable"},
                        {"storeCalled", false}, {"callbacksInvoked", 0},
                        {"expectedIdentity", std::move(expectedIdentity)},
                        {"actualIdentity", std::move(actualIdentity)}};
                    return finish(Result(CliExitCode::FilesystemFailure,
                        "The reviewed workspace root identity could not be bounded."));
                }

                GuardedFileCreationOperationLimits limits;
                ReconcileCreateApprovalContext context;
                context.Input = &input;
                context.Error = &humanError;
                context.Intent = &intent;
                context.OperationId = *parsed.CreationOperationId;
                context.SelectedPath = *parsed.SelectedCreatePath;
                context.Limits = &limits;
                context.CallbackInvocations = &guardedCreationCallbackInvocations;
                context.RawManifestHash = *expectedRaw;
                context.C2SemanticFingerprint = *expectedC2;
                context.E2IntentFingerprint = *expectedE2;
                context.WorkspaceRootIdentityDigest = rootDigest->ToHex();
                GuardedFileCreationApprovals approvals{
                    &ReconcileCreateApprovalCallback,
                    &ReconcileCreateApprovalCallback,
                    &ReconcileCreateApprovalCallback,
                    &ReconcileCreateApprovalCallback,
                    &ReconcileCreateApprovalCallback,
                    &ReconcileCreateApprovalCallback,
                    &context};
                const GuardedFileCreationRequest request{
                    *report.DesiredEvidence, *report.ReviewedEvidence,
                    parsed.Workspace, *parsed.SelectedCreatePath,
                    *parsed.CreationOperationId, limits, approvals};

                guardedCreationStoreInvoked = true;
                std::optional<GuardedFileCreationResult> creationHolder;
                try
                {
                    creationHolder.emplace(
                        RecoveryJournalStore{}.CreateRegularFileWithRecovery(request));
                }
                catch (...)
                {
                    (void)Details::WriteGuardedCreationFallback(output, nullptr,
                        *parsed.CreationOperationId, guardedCreationCallbackInvocations,
                        Details::GuardedCreationFallbackCause::StoreResultUnavailable,
                        false, true, context.ViewRejected, context.PromptDisplayFailed, false);
                    CliResult fallback = Result(CliExitCode::PartialExecution);
                    fallback.PlannedOperations = 1;
                    fallback.FailedOperations = 1;
                    return fallback;
                }
                const auto& creation = *creationHolder;
                const bool callbacksInvokedOnce = std::all_of(
                    guardedCreationCallbackInvocations.begin(),
                    guardedCreationCallbackInvocations.end(),
                    [](std::uint8_t value) { return value == 1; });
                const bool storeApprovalsInvokedOnce = std::all_of(
                    creation.ApprovalInvocations.begin(), creation.ApprovalInvocations.end(),
                    [](std::uint8_t value) { return value == 1; });
                const bool returnedIdentityMatches =
                    Details::GuardedCreationReturnedIdentityMatches(creation,
                        *parsed.CreationOperationId, *expectedRaw, *expectedC2, *expectedE2,
                        *parsed.SelectedCreatePath);
                const bool bridgeFailure = context.ViewRejected || context.PromptDisplayFailed ||
                    (creation.IsSuccessfulReport() && !returnedIdentityMatches);
                const bool bridgeSequenceVerified = !bridgeFailure &&
                    context.NextPhaseIndex == 6 && callbacksInvokedOnce &&
                    storeApprovalsInvokedOnce && returnedIdentityMatches;
                const CliExitCode code = GuardedCreationExitCode(
                    creation, bridgeSequenceVerified, bridgeFailure);
                const std::string_view messageView = GuardedCreationMessage(
                    creation, code, bridgeFailure);
                const bool confirmedChange = GuardedCreationHasConfirmedEffects(creation);
                const bool nativeOperationVerified = creation.IsSuccessfulReport() &&
                    bridgeSequenceVerified;
                CliResult cliResult;
                cliResult.Code = code;
                cliResult.PlannedOperations = 1;
                cliResult.CompletedOperations = nativeOperationVerified ? 1 : 0;
                cliResult.FailedOperations = nativeOperationVerified ? 0 : 1;
                cliResult.SkippedOperations = 0;
                bool projectionReady = false;
                std::string serialized;
                auto fallbackCause = Details::GuardedCreationFallbackCause::ProjectionFailed;

                try
                {
#ifndef BOOTSTRAPFORGE_CLI_VERSION
#define BOOTSTRAPFORGE_CLI_VERSION "0.0.0"
#endif
                    cliResult.Message.assign(messageView);
                    Json creationJson = GuardedCreationResultJson(creation,
                        operationIdText, *parsed.SelectedCreatePath,
                        expectedRaw, expectedC2, expectedE2, rootDigest->ToHex());
                    creationJson["bridgeSequenceVerified"] = bridgeSequenceVerified;
                    creationJson["bridgeViewRejected"] = context.ViewRejected;
                    creationJson["bridgeViewRejectionCode"] = context.ViewRejectionCode;
                    creationJson["approvalPromptDisplayFailed"] = context.PromptDisplayFailed;
                    creationJson["returnedIdentityMatches"] = returnedIdentityMatches;
                    creationJson["publicCallbackInvocations"] = Json::array();
                    for (const auto count : guardedCreationCallbackInvocations)
                        creationJson["publicCallbackInvocations"].push_back(count);
                    creationJson["publicStoreReportSucceeded"] = creation.IsSuccessfulReport();
                    Json document = {
                        {"schemaVersion", 1}, {"application", "BootstrapForge"},
                        {"applicationVersion", BOOTSTRAPFORGE_CLI_VERSION},
                        {"operation", "reconcile-create"},
                        {"status", StatusFor(code)}, {"exitCode", static_cast<int>(code)},
                        {"workspaceChanged", confirmedChange}, {"approvalRequired", true},
                        {"summary", { {"planned", 1},
                            {"completed", cliResult.CompletedOperations},
                            {"skipped", 0}, {"failed", cliResult.FailedOperations},
                            {"notExecuted", 0}}},
                        {"operations", Json::array()}, {"diagnostics", Json::array()},
                        {"message", cliResult.Message},
                        {"creationPreflight", {
                            {"status", "complete"}, {"storeCalled", true},
                            {"expectedIdentityMatched", true},
                            {"completeReviewableProjection", true},
                            {"manifestFileObservations", 1},
                            {"initialAndC3WorkspaceFullScans", 2}}},
                        {"creation", std::move(creationJson)},
                        {"output", { {"maxSerializedBytes", Details::MaxSchemaV1RecoveryJsonBytes},
                            {"serializedBytes", 0}}}};
                    std::size_t claimedBytes = (std::numeric_limits<std::size_t>::max)();
                    for (std::size_t attempt = 0; attempt < 5; ++attempt)
                    {
                        document["output"]["serializedBytes"] = claimedBytes;
                        serialized = document.dump(-1, ' ', false,
                            Json::error_handler_t::replace);
                        if (serialized.size() >
                            (std::numeric_limits<std::size_t>::max)() -
                                RecoveryJsonPhysicalNewlineBytes)
                            throw std::length_error("output size overflow");
                        const std::size_t exact = serialized.size() +
                            RecoveryJsonPhysicalNewlineBytes;
                        if (exact == claimedBytes) break;
                        claimedBytes = exact;
                    }
                    document["output"]["serializedBytes"] = serialized.size() +
                        RecoveryJsonPhysicalNewlineBytes;
                    serialized = document.dump(-1, ' ', false,
                        Json::error_handler_t::replace);
                    if (serialized.size() > MaxRecoveryJsonDocumentBytes)
                    {
                        fallbackCause = Details::GuardedCreationFallbackCause::OutputLimitExceeded;
                        cliResult.Code = CliExitCode::PartialExecution;
                        cliResult.Message.clear();
                    }
                    else
                    {
                        serialized.push_back('\n');
                        projectionReady = true;
                    }
                    if (!projectionReady &&
                        fallbackCause != Details::GuardedCreationFallbackCause::OutputLimitExceeded)
                        throw std::length_error("bounded result envelope exceeded output limit");
                }
                catch (...)
                {
                    projectionReady = false;
                    fallbackCause = Details::GuardedCreationFallbackCause::ProjectionFailed;
                    cliResult.Code = CliExitCode::PartialExecution;
                    cliResult.Message.clear();
                }
                if (!projectionReady)
                {
                    (void)Details::WriteGuardedCreationFallback(output, &creation,
                        *parsed.CreationOperationId, guardedCreationCallbackInvocations,
                        fallbackCause, nativeOperationVerified, true,
                        context.ViewRejected, context.PromptDisplayFailed,
                        returnedIdentityMatches);
                    return cliResult;
                }
                const bool reportTransportSucceeded = Details::WriteGuardedCreationReportOnce(
                    output, serialized.data(), static_cast<std::streamsize>(serialized.size()));
                if (!reportTransportSucceeded)
                {
                    // The stream may contain a prefix. Never append a second
                    // JSON document after a write or flush failure.
                    cliResult.Code = CliExitCode::PartialExecution;
                    cliResult.Message.clear();
                }
                return cliResult;
            }

            if (parsed.Action == Operation::JournalRollback)
            {
                using Infrastructure::Generation::RecoveryJournalRollbackAuthorizationRequest;
                using Infrastructure::Generation::RecoveryJournalRollbackEntryApprovalRequest;
                using Infrastructure::Generation::RecoveryJournalRollbackEntryStatus;
                using Infrastructure::Generation::RecoveryJournalRollbackStatus;

                CliResult result = Result(CliExitCode::Success);
                approvalRequired = true;
                if (!interactiveInput)
                {
                    const std::string failure =
                        "journal-rollback requires an interactive terminal; no files were changed.";
                    humanError << failure << '\n';
                    additionalFields["recoveryRollback"]["status"] = "approval_required";
                    additionalFields["recoveryRollback"]["diagnosticCode"] = "APPROVAL_REQUIRED";
                    diagnostics.push_back(MakeDiagnostic(
                        "APPROVAL_REQUIRED", "warning",
                        "Interactive approval is required before journal rollback."));
                    result.Code = CliExitCode::ApprovalRequired;
                    result.Message = failure;
                    return finish(result);
                }

                bool fingerprintMismatch = false;
                std::string observedFingerprint;
                const auto printCandidate = [&](std::ostream& stream,
                    const Infrastructure::Generation::RecoveryJournalRollbackCandidate& candidate,
                    std::size_t index)
                {
                    stream << "  [" << index + 1 << "] "
                        << SafeTerminalField(candidate.RelativePath, 2048) << '\n'
                        << "      current proposed: " << candidate.ExpectedProposedBlake3
                        << " (" << candidate.ExpectedProposedBytes << " bytes)\n"
                        << "      restore original: " << candidate.RestoreOriginalBlake3
                        << " (" << candidate.RestoreOriginalBytes << " bytes)\n";
                };
                const auto authorizeBatch = [&](const RecoveryJournalRollbackAuthorizationRequest& request)
                {
                    observedFingerprint = request.JournalFingerprint;
                    if (parsed.ExpectedJournalFingerprint &&
                        (*parsed.ExpectedJournalFingerprint != request.JournalFingerprint ||
                            request.JournalFingerprint.empty()))
                    {
                        fingerprintMismatch = true;
                        return false;
                    }

                    humanError << "\nPinned recovery journal: "
                        << SafeTerminalField(parsed.JournalFile, 255) << '\n'
                        << "Journal fingerprint (unkeyed BLAKE3): "
                        << request.JournalFingerprint << '\n'
                        << "Ordered proposed-to-original candidates: "
                        << request.Candidates.size() << '\n';
                    for (std::size_t index = 0; index < request.Candidates.size(); ++index)
                    {
                        printCandidate(humanError, request.Candidates[index], index);
                    }
                    return ReadYesNo(input, humanError,
                        "Authorize this exact rollback batch?");
                };
                const auto approveEntry = [&](const RecoveryJournalRollbackEntryApprovalRequest& request)
                {
                    humanError << "\nRestore candidate requires separate approval:\n";
                    printCandidate(humanError, request.Candidate, 0);
                    return ReadYesNo(input, humanError,
                        "Approve restoration of this file?");
                };

                const auto rollback = Infrastructure::Generation::RecoveryJournalStore{}
                    .Rollback(parsed.Workspace, parsed.JournalDirectory,
                        parsed.JournalFile, authorizeBatch, approveEntry);
                std::optional<std::string_view> statusOverride;
                if (fingerprintMismatch)
                {
                    statusOverride = std::string_view("fingerprint_mismatch");
                }
                additionalFields["recoveryRollback"] = MakeRecoveryRollbackFields(
                    rollback, parsed.JournalFile, statusOverride);
                result.PlannedOperations = rollback.Entries.size();
                for (const auto& entry : rollback.Entries)
                {
                    if (entry.Status == RecoveryJournalRollbackEntryStatus::NoOp ||
                        entry.Status == RecoveryJournalRollbackEntryStatus::Restored)
                    {
                        ++result.CompletedOperations;
                    }
                    else if (entry.Status == RecoveryJournalRollbackEntryStatus::Failed)
                    {
                        ++result.FailedOperations;
                    }
                    workspaceChanged = workspaceChanged || entry.MutationConfirmed;
                }
                if (fingerprintMismatch)
                {
                    auto& recovery = additionalFields["recoveryRollback"];
                    recovery["diagnosticCode"] = "JOURNAL_FINGERPRINT_MISMATCH";
                    recovery["expectedFingerprint"] = *parsed.ExpectedJournalFingerprint;
                    recovery["observedFingerprint"] = observedFingerprint.empty()
                        ? Json(nullptr) : Json(observedFingerprint);
                    const std::string failure =
                        "The pinned recovery journal does not match the reviewed fingerprint; rollback was blocked before approval.";
                    Json diagnostic = MakeDiagnostic(
                        "JOURNAL_FINGERPRINT_MISMATCH", "error", failure);
                    diagnostic["expectedFingerprint"] = *parsed.ExpectedJournalFingerprint;
                    diagnostic["observedFingerprint"] = observedFingerprint.empty()
                        ? Json(nullptr) : Json(observedFingerprint);
                    diagnostics.push_back(std::move(diagnostic));
                    humanError << "journal-rollback [JOURNAL_FINGERPRINT_MISMATCH]: "
                        << SafeTerminalField(failure) << '\n';
                    result.Code = CliExitCode::PlanValidationFailure;
                    result.Message = failure;
                }
                else
                {
                    if (rollback.Status == RecoveryJournalRollbackStatus::Completed)
                    {
                        result.Code = CliExitCode::Success;
                        result.Message = "Journal rollback completed; the journal was retained.";
                    }
                    else if (rollback.Status == RecoveryJournalRollbackStatus::Denied)
                    {
                        result.Code = CliExitCode::ApprovalDenied;
                        result.Message = "Journal rollback was denied; no target files were changed.";
                    }
                    else if (rollback.Status == RecoveryJournalRollbackStatus::Partial ||
                        rollback.Status == RecoveryJournalRollbackStatus::Uncertain)
                    {
                        result.Code = CliExitCode::PartialExecution;
                        result.Message = "Journal rollback stopped after a partial or uncertain result; inspect the retained journal and target files.";
                    }
                    else
                    {
                        result.Code = CliExitCode::FilesystemFailure;
                        result.Message = "Journal rollback was blocked or failed before a complete restoration.";
                    }

                    if (rollback.Status != RecoveryJournalRollbackStatus::Completed)
                    {
                        const std::string code = SafeRecoveryDiagnosticCode(
                            rollback.DiagnosticCode.empty()
                                ? "ROLLBACK_FAILED" : rollback.DiagnosticCode);
                        diagnostics.push_back(MakeDiagnostic(
                            code, "error", result.Message));
                        humanError << "journal-rollback [" << code << "]: "
                            << SafeTerminalField(result.Message, 4096) << '\n';
                    }
                }
                return finish(result);
            }

            if (IsInspection(parsed.Action))
            {
                using Details::ProfileStage;
                using Details::ProfileScope;
                using Details::ProfileClock;
                const auto nanoseconds = [](auto duration) {
                    return static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
                };
                std::optional<Details::InspectionProfile> profile;
                if (parsed.Inspection.Profile)
                {
                    profile.emplace();
                    profile->Add(ProfileStage::ArgumentSetup,
                        nanoseconds(ProfileClock::now() - profileStart));
                }
                Details::ProfileBinding binding(profile ? &*profile : nullptr);
                const auto completeInspection = [&](CliResult result, std::size_t bytes) {
                    CliResult finished;
                    {
                        ProfileScope scope(ProfileStage::Output);
                        finished = finish(std::move(result));
                    }
                    if (profile)
                    {
                        // Separate opt-in diagnostic channel: never change
                        // the inspected JSON schema or its output budget.
                        try
                        {
                            auto report = profile->Report(
                                nanoseconds(ProfileClock::now() - profileStart), bytes);
                            report["operation"] = parsed.ActionName;
                            report["exitCode"] = static_cast<int>(finished.Code);
                            error << report.dump() << '\n';
                        }
                        catch (...) {} // instrumentation is not authority or result evidence
                    }
                    return finished;
                };
                std::filesystem::path workspace;
                std::string workspaceError;
                bool resolved;
                {
                    ProfileScope scope(ProfileStage::WorkspaceResolution);
                    resolved = ResolveWorkspace(parsed.Workspace, workspace, workspaceError);
                }
                if (!resolved)
                {
                    diagnostics.push_back(MakeDiagnostic(
                        "WORKSPACE_UNAVAILABLE", "error", workspaceError));
                    return completeInspection(Result(
                        CliExitCode::FilesystemFailure, workspaceError), 0);
                }

                Details::WorkspaceInspectionResult inspection;
                if (parsed.Action == Operation::MixedInspect || parsed.Action == Operation::DevelopmentContext)
                {
                    if (!Infrastructure::Generation::WithPinnedInspectionWorkspace(workspace, [&] {
                        inspection = parsed.Action == Operation::MixedInspect
                            ? RunMixedInspection(parsed.Inspection, workspace, input)
                            : RunDevelopmentContext(parsed.Inspection, workspace, input);
                        return true;
                    }))
                    {
                        inspection.ExitCode = 7;
                        inspection.Message = "This inspection requires a pinnable local Windows workspace.";
                        inspection.Diagnostics.push_back(MakeDiagnostic(
                            parsed.Action == Operation::DevelopmentContext
                                ? "CONTEXT_WORKSPACE_UNAVAILABLE" : "MIXED_WORKSPACE_UNAVAILABLE",
                            "error", inspection.Message));
                    }
                }
                else inspection = Details::InspectWorkspace(parsed.Inspection, workspace);
                const auto bytes = inspection.ObservedReadBytes;
                diagnostics = std::move(inspection.Diagnostics);
                additionalFields = std::move(inspection.Fields);
                return completeInspection(Result(
                    static_cast<CliExitCode>(inspection.ExitCode),
                    inspection.Message), bytes);
            }

            approvalRequired = parsed.Action == Operation::Apply ||
                parsed.Action == Operation::DryRun;
            std::string source;
            std::string rawProposal;
            bool commandFromStandardInput = false;
            std::string inputError;
            CliExitCode inputFailureCode = CliExitCode::FilesystemFailure;
            if (!ReadCommand(parsed.CommandFile, input, source,
                    commandFromStandardInput, inputError, inputFailureCode,
                    parsed.AgentHandoff ? &rawProposal : nullptr))
            {
                humanError << SafeTerminalField(inputError, 4096) << '\n';
                diagnostics.push_back(MakeDiagnostic(
                    inputFailureCode == CliExitCode::CommandParsingFailure
                        ? "INVALID_UTF8_INPUT" : "COMMAND_INPUT_READ_FAILURE",
                    "error", inputError));
                return finish(Result(inputFailureCode, inputError));
            }

            Architecture::Grammar::Grammar grammar;
            Architecture::Diagnostics::DiagnosticEngine diagnosticEngine;
            Architecture::Parsing::GenerateCommandParser parser(
                grammar, diagnosticEngine, source);
            auto command = parser.Parse();
            if (!command || diagnosticEngine.HasErrors())
            {
                PrintDiagnostics(diagnosticEngine, source, humanError);
                if (diagnosticEngine.Diagnostics().Diagnostics().empty())
                {
                    humanError << "Command parsing failed.\n";
                }
                for (const auto& diagnostic : diagnosticEngine.Diagnostics().Diagnostics())
                {
                    const auto& location = diagnostic.Span().Begin();
                    diagnostics.push_back(MakeDiagnostic(
                        diagnostic.Code() == "UNSPECIFIED"
                            ? "COMMAND_SYNTAX_ERROR" : diagnostic.Code(),
                        diagnostic.IsWarning() ? "warning" : "error",
                        diagnostic.Message(), diagnostic.Path(),
                        location.IsValid() ? std::optional(location.Line) : std::nullopt,
                        location.IsValid() ? std::optional(location.Column) : std::nullopt));
                }
                return finish(Result(CliExitCode::CommandParsingFailure,
                    "Command parsing failed."));
            }

            Application::Generation::GenerationPlanner planner;
            auto plan = planner.Build(*command, diagnosticEngine);
            if (!plan || diagnosticEngine.HasErrors())
            {
                PrintDiagnostics(diagnosticEngine, source, humanError);
                if (diagnosticEngine.Diagnostics().Diagnostics().empty())
                {
                    humanError << "Generation plan validation failed.\n";
                }
                for (const auto& diagnostic : diagnosticEngine.Diagnostics().Diagnostics())
                {
                    const auto& location = diagnostic.Span().Begin();
                    diagnostics.push_back(MakeDiagnostic(
                        diagnostic.Code() == "UNSPECIFIED"
                            ? "PLAN_VALIDATION_FAILURE" : diagnostic.Code(),
                        diagnostic.IsWarning() ? "warning" : "error",
                        diagnostic.Message(), diagnostic.Path(),
                        location.IsValid() ? std::optional(location.Line) : std::nullopt,
                        location.IsValid() ? std::optional(location.Column) : std::nullopt));
                }
                return finish(Result(CliExitCode::PlanValidationFailure,
                    "Generation plan validation failed."));
            }

            plannedCount = plan->Entries().size();
            CliResult result;
            result.PlannedOperations = plannedCount;
            for (std::size_t index = 0; index < plan->Entries().size(); ++index)
            {
                const auto& entry = plan->Entries()[index];
                operations.push_back(MakePlanOperation(index + 1, entry, true));
            }
            if (parsed.Action == Operation::Validate)
            {
                humanOutput << "Validation successful.\n"
                    << "Workspace: "
                    << SafeTerminalField(PathToUtf8(parsed.Workspace)) << '\n'
                    << "Validated planned paths: " << plannedCount << '\n';
                return finish(result);
            }

            std::filesystem::path workspace;
            std::string workspaceError;
            if (!ResolveWorkspace(parsed.Workspace, workspace, workspaceError))
            {
                humanError << SafeTerminalField(workspaceError, 4096) << '\n';
                for (auto& operation : operations)
                {
                    operation["status"] = "not_executed";
                }
                diagnostics.push_back(MakeDiagnostic(
                        "WORKSPACE_UNAVAILABLE", "error",
                        journalApplyMode
                            ? "The workspace could not be safely opened."
                            : workspaceError));
                result.Code = CliExitCode::FilesystemFailure;
                    result.Message = journalApplyMode
                        ? "The workspace could not be safely opened."
                        : workspaceError;
                return finish(result);
            }

            Infrastructure::Generation::GenerationExecutor executor;
            Infrastructure::Generation::GenerationExecutor::ExistingEditReader reader;
            std::optional<std::size_t> candidateLimit;
            std::size_t remainingSourceBytes = 16u * 1024u * 1024u;
            if (parsed.AgentHandoff)
            {
                std::size_t declarations = 0;
                bool supported = !plan->Entries().empty() &&
                    plan->Entries().size() <= MaximumDelegatedReviewTargets;
                for (const auto& entry : plan->Entries())
                {
                    if (entry.Kind != Application::Generation::GenerationEntryKind::EditFile ||
                        !entry.ExpectedSourceFingerprint || entry.Edits.size() > 64 - declarations)
                    {
                        supported = false;
                        break;
                    }
                    declarations += entry.Edits.size();
                }
                if (!supported)
                {
                    diagnostics.push_back(MakeDiagnostic("AGENT_HANDOFF_EDIT_ONLY", "error",
                        "Agent handoff requires 1-32 guarded edits and at most 64 declarations."));
                    result.Code = CliExitCode::PlanValidationFailure;
                    return finish(result);
                }
                candidateLimit = 4u * 1024u * 1024u;
                reader = [&](const auto& path, auto& bytes, auto& detail)
                {
                    if (!Infrastructure::Generation::ReadPinnedEditSource(workspace, path,
                        std::min(*candidateLimit, remainingSourceBytes), bytes, detail))
                        return false;
                    remainingSourceBytes -= bytes.size();
                    return true;
                };
            }
            const auto preview = executor.Preview(*plan, workspace, reader, candidateLimit);
            if (parsed.Action != Operation::DryRun)
            {
                if (journalApplyMode)
                {
                    humanOutput << "Workspace: "
                        << SafeTerminalField(PathToUtf8(workspace)) << '\n'
                        << "Planned targeted edits: " << preview.Entries.size() << '\n';
                    for (const auto& entry : preview.Entries)
                    {
                        humanOutput << "[" << ActionName(entry.Action) << "] "
                            << SafeTerminalField(PathToUtf8(entry.RelativePath)) << '\n';
                    }
                }
                else
                {
                    PrintPreview(preview, workspace, humanOutput);
                }
            }
            operations = Json::array();
            std::size_t blockingConflicts = 0;
            for (std::size_t index = 0; index < preview.Entries.size(); ++index)
            {
                const auto* planned = index < plan->Entries().size()
                    ? &plan->Entries()[index] : nullptr;
                const auto& entry = preview.Entries[index];
                const std::size_t id = index + 1;
                Json operation = parsed.Action == Operation::DryRun
                    ? MakeDryRunOperation(id, planned, entry, parsed.SummaryOnly)
                    : MakePreviewOperation(id, planned, entry);
                if (journalApplyMode)
                {
                    operation = {
                        {"id", id},
                        {"type", planned != nullptr
                            ? OperationType(planned->Kind) : "conflict"},
                        {"path", PathToUtf8(entry.RelativePath)},
                        {"status", operation.value("status", std::string("planned"))},
                        {"approvalRequired", true},
                        {"approvalDecision", "not_requested"}};
                }
                if (entry.Action == Infrastructure::Generation::GenerationPreviewAction::Conflict)
                {
                    ++blockingConflicts;
                }
                if (parsed.Action == Operation::Apply)
                {
                    operation.erase("existingContent");
                    operation.erase("proposedContent");
                }
                operations.push_back(std::move(operation));
                if (entry.Action == Infrastructure::Generation::GenerationPreviewAction::Conflict)
                {
                    std::optional<std::size_t> line;
                    std::optional<std::size_t> column;
                    if (planned != nullptr && planned->Span.Begin().IsValid())
                    {
                        line = planned->Span.Begin().Line;
                        column = planned->Span.Begin().Column;
                    }
                    Json diagnostic = MakeDiagnostic(
                        entry.DiagnosticCode.empty()
                            ? "DESTINATION_PATH_CONFLICT" : entry.DiagnosticCode,
                        "error", journalApplyMode
                            ? "A destination could not be safely prepared."
                            : entry.Detail,
                        entry.RelativePath.empty()
                            ? std::nullopt
                            : std::optional(PathToUtf8(entry.RelativePath)),
                        line, column, id);
                    if (!journalApplyMode && planned != nullptr &&
                        planned->Kind == Application::Generation::GenerationEntryKind::EditFile)
                    {
                        if (entry.ExpectedSourceFingerprint &&
                            entry.ObservedSourceFingerprint)
                        {
                            diagnostic["expectedFingerprint"] =
                                *entry.ExpectedSourceFingerprint;
                            diagnostic["observedFingerprint"] =
                                *entry.ObservedSourceFingerprint;
                        }
                        const auto failedEdit = std::find_if(
                            entry.EditMatches.begin(), entry.EditMatches.end(),
                            [](const auto& match)
                            {
                                return match.Evaluated && !match.Applied;
                            });
                        if (failedEdit != entry.EditMatches.end())
                        {
                            diagnostic["editDeclarationId"] = failedEdit->DeclarationIndex;
                            diagnostic["matchCount"] = failedEdit->MatchCount;
                            diagnostic["matchedByteOffsets"] = failedEdit->MatchedByteOffsets;
                            if (failedEdit->Span.Begin().IsValid())
                            {
                                diagnostic["line"] = failedEdit->Span.Begin().Line;
                                diagnostic["column"] = failedEdit->Span.Begin().Column;
                            }
                        }
                    }
                    diagnostics.push_back(std::move(diagnostic));
                }
            }

            std::optional<std::string> observedPlanFingerprint;
            if (parsed.Action == Operation::DryRun ||
                (parsed.Action == Operation::Apply &&
                    parsed.ExpectedPlanFingerprint.has_value()))
            {
                observedPlanFingerprint = PlanFingerprint(*plan, preview, workspace);
            }

            if (parsed.Action == Operation::DryRun)
            {
                const bool valid = preview.WorkspaceValid &&
                    blockingConflicts == 0 &&
                    preview.Entries.size() == plan->Entries().size();
                dryRunPlan["fingerprint"] = observedPlanFingerprint
                    ? Json(*observedPlanFingerprint) : Json(nullptr);
                dryRunPlan["valid"] = valid;
                dryRunPlan["readyForApproval"] = valid;
                dryRunPlan["operationApprovalRequired"] =
                    preview.WorkspaceValid && preview.RequiresApproval();
                dryRunPlan["blockingConflicts"] = blockingConflicts;
                dryRunPlan["summaryOnly"] = parsed.SummaryOnly;
            }

            if (!preview.WorkspaceValid || preview.HasConflicts())
            {
                const std::string failure =
                    "Preview found workspace conflicts; no files were changed.";
                humanError << SafeTerminalField(failure) << '\n';
                approvalRequired = parsed.Action == Operation::Apply &&
                    preview.RequiresApproval();
                for (auto& operation : operations)
                {
                    if (operation.value("status", std::string{}) != "blocked")
                    {
                        operation["status"] = "not_executed";
                    }
                }
                result.Code = CliExitCode::FilesystemFailure;
                result.Message = "Preview found workspace conflicts.";
                return finish(result);
            }

            if (parsed.Action == Operation::Apply &&
                parsed.ExpectedPlanFingerprint)
            {
                if (!observedPlanFingerprint)
                {
                    const std::string failure =
                        "The current plan fingerprint is unavailable; apply was blocked.";
                    humanError << SafeTerminalField(failure) << '\n';
                    for (auto& operation : operations)
                    {
                        operation["status"] = "not_executed";
                    }
                    Json diagnostic = MakeDiagnostic(
                        "PLAN_FINGERPRINT_UNAVAILABLE", "error", failure);
                    diagnostic["expectedFingerprint"] =
                        *parsed.ExpectedPlanFingerprint;
                    diagnostic["observedFingerprint"] = nullptr;
                    diagnostics.push_back(std::move(diagnostic));
                    result.Code = CliExitCode::PlanValidationFailure;
                    result.Message = failure;
                    return finish(result);
                }

                if (*observedPlanFingerprint !=
                    *parsed.ExpectedPlanFingerprint)
                {
                    const std::string failure =
                        "The current plan does not match the expected fingerprint; apply was blocked.";
                    humanError << SafeTerminalField(failure) << '\n';
                    for (auto& operation : operations)
                    {
                        operation["status"] = "not_executed";
                    }
                    Json diagnostic = MakeDiagnostic(
                        "PLAN_FINGERPRINT_MISMATCH", "error", failure);
                    diagnostic["expectedFingerprint"] =
                        *parsed.ExpectedPlanFingerprint;
                    diagnostic["observedFingerprint"] =
                        *observedPlanFingerprint;
                    diagnostics.push_back(std::move(diagnostic));
                    result.Code = CliExitCode::PlanValidationFailure;
                    result.Message = failure;
                    return finish(result);
                }
            }

            if (journalApplyMode)
            {
                bool supported = !plan->Entries().empty() &&
                    preview.Entries.size() == plan->Entries().size();
                for (std::size_t index = 0; supported &&
                    index < plan->Entries().size(); ++index)
                {
                    const auto& planned = plan->Entries()[index];
                    const auto& observed = preview.Entries[index];
                    supported = planned.Kind ==
                            Application::Generation::GenerationEntryKind::EditFile &&
                        observed.Action == Infrastructure::Generation::GenerationPreviewAction::EditFileAction &&
                        observed.ExistingContent.has_value() &&
                        observed.ProposedContent.has_value();
                }
                if (!supported)
                {
                    for (auto& operation : operations)
                    {
                        operation["status"] = "not_executed";
                    }
                    const std::string failure =
                        "Journal-backed apply supports only existing targeted file edits with available source and proposed bytes.";
                    diagnostics.push_back(MakeDiagnostic(
                        "JOURNAL_APPLY_EDIT_ONLY", "error", failure));
                    result.Code = CliExitCode::PlanValidationFailure;
                    result.Message = failure;
                    return finish(result);
                }
            }

            if (parsed.Action == Operation::Preview)
            {
                approvalRequired = preview.RequiresApproval();
                humanOutput << "Preview complete; no files were changed.\n";
                if (approvalRequired)
                {
                    humanOutput << "One or more file changes require explicit approval during apply.\n";
                }
                return finish(result);
            }

            if (parsed.Action == Operation::DryRun)
            {
                if (parsed.AgentHandoff)
                {
                    DelegatedEditReview review{observedPlanFingerprint.value_or(""), {}};
                    Json targets = Json::array();
                    bool supported = preview.Entries.size() == plan->Entries().size();
                    for (std::size_t i = 0; supported && i < preview.Entries.size(); ++i)
                    {
                        const auto& entry = preview.Entries[i];
                        const auto& planned = plan->Entries()[i];
                        if (entry.Action != Infrastructure::Generation::GenerationPreviewAction::EditFileAction ||
                            !entry.ExistingContent || !entry.ProposedContent)
                        {
                            supported = false;
                            break;
                        }
                        const auto before = ContentFingerprint(*entry.ExistingContent);
                        const auto after = ContentFingerprint(*entry.ProposedContent);
                        if (before != *planned.ExpectedSourceFingerprint)
                        {
                            supported = false;
                            break;
                        }
                        const auto path = PathToUtf8(planned.RelativePath);
                        review.OrderedTargets.push_back({path, before, after});
                        targets.push_back({{"path", path}, {"originalBlake3", before}, {"proposedBlake3", after}});
                    }
                    Json handoff = {{"schemaVersion", 1}, {"operation", "edit"},
                        {"requestId", std::string(32, 'a')}, {"workspaceAlias", std::string(64, 'a')},
                        {"proposal", rawProposal}, {"proposalBlake3", ContentFingerprint(rawProposal)},
                        {"review", {{"planBlake3", review.PlanBlake3}, {"targets", targets}}}};
                    // Validate the exact wire representation, allowing space
                    // for maximum-length owner-selected identifiers.
                    if (!supported || CompareDelegatedEditReviews(review, review) !=
                            DelegatedEditReviewStatus::Ready ||
                        DecodeAgentEditRequest(handoff.dump()).Status != AgentRequestDecodeStatus::Ready)
                    {
                        dryRunPlan["readyForApproval"] = false;
                        diagnostics.push_back(MakeDiagnostic("AGENT_HANDOFF_UNAVAILABLE", "error",
                            "Reviewed operation cannot be represented as a bounded agent request."));
                        result.Code = CliExitCode::PlanValidationFailure;
                        return finish(result);
                    }
                    handoff["requestId"] = nullptr;
                    handoff["workspaceAlias"] = nullptr;
                    if (parsed.CompareReviewFile)
                    {
                        // A retained report is caller evidence only. Compare
                        // both its reviewed identities and its entire raw
                        // proposal template to the freshly generated template.
                        // No approval, request ID, or workspace enrollment
                        // can be supplied by this comparison.
                        std::string prior(MaximumDelegatedReviewBytes + 1, '\0');
                        std::ifstream file(PathFromUtf8(*parsed.CompareReviewFile), std::ios::binary);
                        std::string reason = "prior_report_unavailable";
                        bool matched = false;
                        if (file)
                        {
                            file.read(prior.data(), static_cast<std::streamsize>(prior.size()));
                            prior.resize(static_cast<std::size_t>(file.gcount()));
                            reason = "invalid_prior_report";
                            if (!file.bad() && !prior.empty() &&
                                prior.size() <= MaximumDelegatedReviewBytes &&
                                !prior.starts_with("\xef\xbb\xbf") &&
                                prior.find('\0') == std::string::npos)
                            {
                                const auto expected = ParseDelegatedEditReview(prior);
                                if (expected.Status == DelegatedEditReviewStatus::Ready)
                                {
                                    reason = "review_mismatch";
                                    try
                                    {
                                        const auto previous = nlohmann::json::parse(prior);
                                        // Compare values, not object field order.
                                        const nlohmann::json fresh = handoff;
                                        matched = CompareDelegatedEditReviews(expected.Review, review) ==
                                            DelegatedEditReviewStatus::Ready &&
                                            previous.at("agentHandoff") == fresh;
                                        if (matched) reason = "exact_match";
                                    }
                                    catch (const nlohmann::json::exception&)
                                    {
                                        reason = "invalid_prior_handoff";
                                    }
                                }
                            }
                        }
                        additionalFields["reviewComparison"] = {
                            {"format", "agent-review-comparison-v1"}, {"matched", matched},
                            {"reason", reason}, {"advisoryOnly", true},
                            {"requiresFreshApproval", true}};
                        if (!matched)
                        {
                            dryRunPlan["readyForApproval"] = false;
                            diagnostics.push_back(MakeDiagnostic("AGENT_REVIEW_COMPARISON_FAILED", "error",
                                "Retained review did not exactly match the fresh handoff."));
                            result.Code = CliExitCode::PlanValidationFailure;
                            return finish(result);
                        }
                    }
                    additionalFields["agentHandoff"] = std::move(handoff);
                }
                humanOutput << "Dry run complete; no files were changed.\n"
                    << "Plan fingerprint: " << dryRunPlan["fingerprint"].get<std::string>()
                    << '\n'
                    << "Planned paths: " << plannedCount << '\n'
                    << "Operation approvals required: "
                    << (dryRunPlan["operationApprovalRequired"].get<bool>() ? "yes" : "no")
                    << '\n';
                return finish(result);
            }

            approvalRequired = true;
            if (!interactiveInput || commandFromStandardInput)
            {
                const std::string failure =
                    "Apply requires an interactive terminal approval; no files were changed.";
                humanError << SafeTerminalField(failure) << '\n';
                for (auto& operation : operations)
                {
                    operation["status"] = "not_executed";
                }
                diagnostics.push_back(MakeDiagnostic(
                    "APPROVAL_REQUIRED", "warning",
                    "Interactive approval is required before applying this plan."));
                result.Code = CliExitCode::ApprovalRequired;
                result.Message = "Interactive approval is required to apply this plan.";
                return finish(result);
            }

            if (journalApplyMode)
            {
                using Infrastructure::Generation::RecoveryJournalBackedExecutionResult;
                using Infrastructure::Generation::RecoveryJournalExecutionStepStatus;
                using Infrastructure::Generation::RecoveryJournalRecord;
                const std::string batchPrompt =
                    "Apply " + std::to_string(plan->Entries().size()) +
                    " targeted edits to the reviewed workspace?";
                const bool previewShowsNoChanges = !preview.Entries.empty() &&
                    std::all_of(preview.Entries.begin(), preview.Entries.end(),
                        [](const auto& entry)
                        {
                            return entry.ExistingContent && entry.ProposedContent &&
                                *entry.ExistingContent == *entry.ProposedContent;
                        });
                const auto evidenceStillMatches = [&]() noexcept
                {
                    try { return !journalGuard || journalGuard(); }
                    catch (...) { return false; }
                };
                bool batchAsked = false;
                bool batchApproved = false;
                bool publicationAsked = false;
                bool publicationApproved = false;
                std::size_t changedFileApprovals = 0;
                std::size_t changedFileDenials = 0;
                std::map<std::string, std::string> editApprovalDecisions;

                if (previewShowsNoChanges)
                {
                    batchAsked = true;
                    batchApproved = ReadYesNo(input, humanError, batchPrompt) && evidenceStillMatches();
                    if (!batchApproved)
                    {
                        for (auto& operation : operations)
                        {
                            operation["status"] = "not_executed";
                            operation["approvalDecision"] = "denied";
                        }
                        additionalFields["recoveryJournal"]["approvals"]["batch"] = "denied";
                        diagnostics.push_back(MakeDiagnostic(
                            "APPROVAL_DENIED", "warning",
                            "The journal-backed edit batch was denied."));
                        result.Code = CliExitCode::ApprovalDenied;
                        result.Message = "Batch approval was denied; no files were changed.";
                        return finish(result);
                    }
                }

                const auto authorizeBatch = [&](
                    const std::filesystem::path&,
                    const std::vector<Infrastructure::Generation::GenerationPreparedEditSnapshot>& files)
                {
                    if (previewShowsNoChanges)
                    {
                        return true;
                    }
                    batchAsked = true;
                    batchApproved = ReadYesNo(input, humanError,
                        "Apply " + std::to_string(files.size()) +
                            " freshly validated file edits?") && evidenceStillMatches();
                    return batchApproved;
                };
                const auto authorizeEdit = [&](const std::filesystem::path& relative,
                    const std::string& existing, const std::string& proposed)
                {
                    const auto printApprovalContent = [&](
                        std::string_view label, std::string_view content)
                    {
                        constexpr std::size_t approvalPreviewLimit = 8 * 1024;
                        PrintContent(label, content, humanError,
                            ContentFingerprint(content), approvalPreviewLimit);
                    };
                    humanError << "\nTargeted edit: "
                        << SafeTerminalField(PathToUtf8(relative)) << '\n';
                    printApprovalContent("Original", existing);
                    printApprovalContent("Proposed", proposed);
                    const char choice = ReadChoice(input, humanError,
                        "Approve this file edit? [y=approve, n=stop batch]: ", "yn");
                    if (choice == 'y' && evidenceStillMatches())
                    {
                        ++changedFileApprovals;
                        editApprovalDecisions[PathKey(PathToUtf8(relative))] = "approved";
                        return Infrastructure::Generation::CollisionDecision::Replace;
                    }
                    ++changedFileDenials;
                    editApprovalDecisions[PathKey(PathToUtf8(relative))] = "denied";
                    return Infrastructure::Generation::CollisionDecision::Stop;
                };
                const auto authorizePublication = [&](const RecoveryJournalRecord& record)
                {
                    publicationAsked = true;
                    humanError << "\nRecovery journal: "
                        << SafeTerminalField(parsed.JournalFile, 255)
                        << " (" << record.Entries().size() << " entries)\n"
                        << "Journal fingerprint: " << record.IntegrityBlake3() << '\n';
                    publicationApproved = ReadYesNo(input, humanError,
                        "Publish this recovery journal before changing target files?") && evidenceStillMatches();
                    return publicationApproved;
                };

                Infrastructure::Generation::RecoveryJournalInspectionLimits limits;
                constexpr std::size_t maxRetainedSnapshotBytes =
                    64u * 1024u * 1024u;
                RecoveryJournalBackedExecutionResult execution =
                    Infrastructure::Generation::RecoveryJournalStore{}
                        .ExecuteEditBatchWithJournal(
                            *plan, preview, workspace, parsed.JournalDirectory,
                            parsed.JournalFile, maxRetainedSnapshotBytes,
                            authorizePublication, authorizeBatch, authorizeEdit, limits);

                result.CompletedOperations = 0;
                result.SkippedOperations = 0;
                result.FailedOperations = 0;
                std::size_t confirmedChanged = 0;
                std::size_t possibleMutations = 0;
                std::map<std::string,
                    const Infrastructure::Generation::RecoveryJournalExecutionStepResult*> steps;
                for (const auto& step : execution.Steps)
                {
                    steps[PathKey(step.RelativePath)] = &step;
                    if (step.Status == RecoveryJournalExecutionStepStatus::Completed ||
                        step.Status == RecoveryJournalExecutionStepStatus::NoOp)
                    {
                        ++result.CompletedOperations;
                    }
                    else if (step.Status == RecoveryJournalExecutionStepStatus::Failed)
                    {
                        if (step.DiagnosticCode != "EDIT_APPROVAL_DENIED" &&
                            step.DiagnosticCode != "EDIT_SKIPPED")
                        {
                            ++result.FailedOperations;
                        }
                    }
                    if (step.Changed)
                    {
                        ++confirmedChanged;
                    }
                    if (step.MutationPossible)
                    {
                        ++possibleMutations;
                    }
                }
                for (auto& operation : operations)
                {
                    const auto key = PathKey(operation.value("path", std::string{}));
                    if (const auto decision = editApprovalDecisions.find(key);
                        decision != editApprovalDecisions.end())
                    {
                        operation["approvalDecision"] = decision->second;
                    }
                    const auto found = steps.find(key);
                    if (found == steps.end())
                    {
                        operation["status"] = "not_executed";
                        continue;
                    }
                    const auto& step = *found->second;
                    switch (step.Status)
                    {
                    case RecoveryJournalExecutionStepStatus::NotExecuted:
                        operation["status"] = "not_executed";
                        break;
                    case RecoveryJournalExecutionStepStatus::NoOp:
                        operation["status"] = "no_op";
                        operation["approvalDecision"] = "not_required_no_op";
                        break;
                    case RecoveryJournalExecutionStepStatus::Completed:
                        operation["status"] = "completed";
                        break;
                    case RecoveryJournalExecutionStepStatus::Failed:
                        operation["status"] =
                                step.DiagnosticCode == "EDIT_APPROVAL_DENIED" ||
                                step.DiagnosticCode == "EDIT_SKIPPED"
                            ? "not_executed" : "failed";
                        break;
                    }
                    operation["changed"] = step.Changed;
                    operation["mutationPossible"] = step.MutationPossible;
                    operation["residualArtifactPossible"] = step.ResidualArtifactPossible;
                    if (!step.DiagnosticCode.empty())
                    {
                        operation["diagnostic"] = {{"code", step.DiagnosticCode}};
                        if (!step.Detail.empty())
                            operation["diagnostic"]["detail"] = SafeTerminalField(step.Detail, 512);
                    }
                }

                auto& journal = additionalFields["recoveryJournal"];
                journal["publication"]["verified"] = execution.JournalVerified;
                journal["publication"]["uncertain"] = execution.JournalPublicationUncertain;
                journal["publication"]["residualArtifactPossible"] =
                    execution.JournalResidualArtifactPossible;
                journal["fingerprint"] = execution.JournalFingerprint.empty()
                    ? Json(nullptr) : Json(execution.JournalFingerprint);
                if (execution.JournalPublished && execution.JournalVerified)
                {
                    journal["publication"]["state"] = "published_verified";
                }
                else if (execution.JournalPublicationUncertain)
                {
                    journal["publication"]["state"] = "uncertain";
                }
                else if (execution.JournalPublished)
                {
                    journal["publication"]["state"] = "published_unverified";
                }
                else if (execution.Completed && confirmedChanged == 0)
                {
                    journal["publication"]["state"] = "not_required_no_op";
                }
                journal["approvals"]["batch"] = !batchAsked
                    ? "not_requested" : (batchApproved ? "approved" : "denied");
                journal["approvals"]["changedFilesApproved"] = changedFileApprovals;
                journal["approvals"]["changedFilesDenied"] = changedFileDenials;
                journal["approvals"]["publication"] = !publicationAsked
                    ? "not_requested" : (publicationApproved ? "approved" : "denied");
                journal["targetOutcome"]["changed"] = confirmedChanged;
                journal["targetOutcome"]["mutationPossible"] = possibleMutations;
                journal["targetOutcome"]["residualArtifactPossible"] =
                    execution.TargetResidualArtifactPossible;
                journal["targetOutcome"]["partial"] = execution.Partial &&
                    (confirmedChanged != 0 || possibleMutations != 0);
                journal["targetOutcome"]["uncertain"] = possibleMutations != 0;

                if (!execution.JournalPath.empty())
                {
                    const auto relative = execution.JournalPath.lexically_normal()
                        .lexically_relative(workspace.lexically_normal());
                    bool safeRelative = !relative.empty() && !relative.is_absolute();
                    for (const auto& component : relative)
                    {
                        if (component == "..")
                        {
                            safeRelative = false;
                            break;
                        }
                    }
                    if (safeRelative)
                    {
                        journal["locator"]["kind"] = "workspace_relative";
                        journal["locator"]["workspaceRelativePath"] =
                            PathToUtf8(relative);
                        journal["locator"]["hint"] = nullptr;
                    }
                }

                workspaceChanged = execution.WorkspaceChanged;
                const bool approvalDenied = execution.DiagnosticCode ==
                        "BATCH_APPROVAL_DENIED" ||
                    execution.DiagnosticCode == "EDIT_APPROVAL_DENIED" ||
                    execution.DiagnosticCode == "EDIT_SKIPPED" ||
                    execution.DiagnosticCode == "PUBLICATION_DENIED";
                const bool uncertainOutcome = execution.OutcomeUncertain ||
                    execution.JournalPublicationUncertain || possibleMutations != 0;
                if (execution.Completed)
                {
                    result.Code = CliExitCode::Success;
                    result.Message = confirmedChanged == 0
                        ? "Journal-backed apply completed as a verified no-op; no journal or target file was written."
                        : "Journal-backed apply completed; the verified journal was retained.";
                }
                else if (approvalDenied)
                {
                    result.Code = CliExitCode::ApprovalDenied;
                    result.Message = "A required journal-backed apply approval was denied; target files were not changed.";
                }
                else if (execution.Partial || execution.WorkspaceChanged || uncertainOutcome)
                {
                    result.Code = CliExitCode::PartialExecution;
                    result.Message = "Journal-backed apply stopped with a partial or uncertain outcome; inspect the retained journal and target states.";
                }
                else
                {
                    result.Code = CliExitCode::FilesystemFailure;
                    result.Message = "Journal-backed apply failed before confirmed target completion.";
                }
                result.PlannedOperations = plan->Entries().size();
                if (!execution.DiagnosticCode.empty())
                {
                    diagnostics.push_back(MakeDiagnostic(
                        execution.DiagnosticCode,
                        execution.Completed ? "note" : (approvalDenied ? "warning" : "error"),
                        result.Message));
                }
                humanOutput << result.Message << '\n'
                    << "Confirmed target changes: " << confirmedChanged
                    << "; possible target mutations: " << possibleMutations << ".\n";
                if (!execution.DiagnosticCode.empty())
                {
                    humanOutput << "Diagnostic: "
                        << SafeTerminalField(execution.DiagnosticCode, 128) << '\n';
                    if (!execution.Detail.empty())
                        humanOutput << "Detail: " << SafeTerminalField(execution.Detail, 512) << '\n';
                }
                const std::string journalLocator =
                    journal["locator"]["workspaceRelativePath"].is_string()
                    ? journal["locator"]["workspaceRelativePath"].get<std::string>()
                    : parsed.JournalFile;
                if (execution.JournalPublished)
                {
                    humanOutput << "Recovery journal published"
                        << (execution.JournalVerified ? " and verified: " : " but not verified: ")
                        << SafeTerminalField(journalLocator, 2048) << '\n';
                    if (!execution.JournalFingerprint.empty())
                    {
                        humanOutput << "Journal fingerprint: "
                            << SafeTerminalField(execution.JournalFingerprint, 128) << '\n';
                    }
                }
                else if (execution.JournalPublicationUncertain)
                {
                    humanOutput << "Recovery journal publication is uncertain for "
                        << SafeTerminalField(parsed.JournalFile, 255)
                        << "; inspect the designated journal directory before retrying.\n";
                }
                else if (!(execution.Completed && confirmedChanged == 0))
                {
                    humanOutput << "Recovery journal was not published: "
                        << SafeTerminalField(parsed.JournalFile, 255)
                        << " in the designated --journal-dir.\n";
                }
                if (execution.JournalResidualArtifactPossible)
                {
                    humanOutput << "A recovery journal staging artifact may remain in the designated journal directory.\n";
                }
                if (execution.TargetResidualArtifactPossible)
                {
                    humanOutput << "A target staging artifact may remain; inspect the affected workspace paths.\n";
                }
                return finish(result);
            }

            if (!ReadYesNo(input, humanError,
                    "Apply " + std::to_string(plan->Entries().size()) +
                        " planned paths to " +
                            SafeTerminalField(PathToUtf8(workspace)) + "?"))
            {
                humanError << "Apply denied; no files were changed.\n";
                for (auto& operation : operations)
                {
                    operation["status"] = "not_executed";
                    operation["approvalDecision"] = "denied";
                }
                diagnostics.push_back(MakeDiagnostic(
                    "APPROVAL_DENIED", "warning",
                    "Overall apply approval was denied."));
                result.Code = CliExitCode::ApprovalDenied;
                result.Message = "Overall apply approval was denied.";
                return finish(result);
            }

            std::map<std::string, std::string> decisions;
            bool approvalDenied = false;
            const auto execution = executor.Execute(
                *plan,
                workspace,
                [&](const std::filesystem::path& relative,
                    const std::string& existing,
                    const std::string& proposed)
                {
                    const std::string key = PathKey(PathToUtf8(relative));
                    humanError << "\nFile already exists: "
                        << SafeTerminalField(PathToUtf8(relative)) << '\n';
                    PrintContent("Existing content", std::optional<std::string>(existing), humanError);
                    PrintContent("Proposed content", std::optional<std::string>(proposed), humanError);
                    const char choice = ReadChoice(input, humanError,
                        "Replace this file? [y=replace, s=skip, n=stop]: ", "ysn");
                    if (choice == 'y')
                    {
                        decisions[key] = "approved";
                        return Infrastructure::Generation::CollisionDecision::Replace;
                    }
                    if (choice == 's')
                    {
                        decisions[key] = "skipped";
                        return Infrastructure::Generation::CollisionDecision::Skip;
                    }
                    decisions[key] = "denied";
                    approvalDenied = true;
                    return Infrastructure::Generation::CollisionDecision::Stop;
                },
                [&](const std::filesystem::path& relative,
                    const std::string& cause)
                {
                    humanError << "Filesystem operation failed for "
                        << SafeTerminalField(PathToUtf8(relative)) << ": "
                        << SafeTerminalField(cause, 4096) << '\n';
                    const char choice = ReadChoice(input, humanError,
                        "Choose [r=retry, s=skip, n=stop]: ", "rsn");
                    return choice == 'r'
                        ? Infrastructure::Generation::FailureDecision::Retry
                        : (choice == 's'
                            ? Infrastructure::Generation::FailureDecision::Skip
                            : Infrastructure::Generation::FailureDecision::Stop);
                },
                [&](const std::filesystem::path& relative,
                    const std::string& existing)
                {
                    const std::string key = PathKey(PathToUtf8(relative));
                    humanError << "\nFile scheduled for removal: "
                        << SafeTerminalField(PathToUtf8(relative)) << '\n';
                    PrintContent("Current content", std::optional<std::string>(existing), humanError);
                    const char choice = ReadChoice(input, humanError,
                        "Remove this file? [y=remove, s=skip, n=stop]: ", "ysn");
                    if (choice == 'y')
                    {
                        decisions[key] = "approved";
                        return Infrastructure::Generation::RemovalDecision::Delete;
                    }
                    if (choice == 's')
                    {
                        decisions[key] = "skipped";
                        return Infrastructure::Generation::RemovalDecision::Skip;
                    }
                    decisions[key] = "denied";
                    approvalDenied = true;
                    return Infrastructure::Generation::RemovalDecision::Stop;
                },
                &preview);

            result.CompletedOperations = 0;
            result.SkippedOperations = 0;
            result.FailedOperations = 0;
            humanOutput << "\nExecution summary\n";
            std::map<std::string, const Infrastructure::Generation::GenerationStepResult*> steps;
            for (const auto& step : execution.Steps)
            {
                const std::string key = PathKey(PathToUtf8(step.RelativePath));
                steps[key] = &step;
                const char* label = step.Succeeded
                    ? (step.Skipped ? "SKIPPED" : "OK") : "FAILED";
                humanOutput << '[' << label << "] "
                    << SafeTerminalField(PathToUtf8(step.RelativePath));
                if (!step.Detail.empty())
                {
                    humanOutput << " — " << SafeTerminalField(step.Detail, 4096);
                }
                humanOutput << '\n';
                if (step.Succeeded && !step.Skipped)
                {
                    ++result.CompletedOperations;
                    workspaceChanged = workspaceChanged || step.Changed;
                }
                else if (step.Skipped)
                {
                    ++result.SkippedOperations;
                }
                else if (step.DiagnosticCode != "APPROVAL_DENIED")
                {
                    ++result.FailedOperations;
                }
            }
            humanOutput << "Total: " << execution.Steps.size()
                << ", completed: " << result.CompletedOperations
                << ", skipped: " << result.SkippedOperations
                << ", failed: " << result.FailedOperations << '\n';

            for (auto& operation : operations)
            {
                const std::string path = operation.value("path", std::string{});
                const std::string key = PathKey(path);
                if (const auto found = steps.find(key); found != steps.end())
                {
                    const auto& step = *found->second;
                    operation["status"] = step.DiagnosticCode == "APPROVAL_DENIED"
                        ? "not_executed"
                        : (step.Skipped
                            ? "skipped"
                            : (step.Succeeded ? "completed" : "failed"));
                    if (!step.DiagnosticCode.empty())
                    {
                        operation["diagnostic"] = {
                            {"code", step.DiagnosticCode},
                            {"message", step.Detail}};
                        const auto id = operation.value("id", std::size_t{});
                        diagnostics.push_back(MakeDiagnostic(
                            step.DiagnosticCode,
                            step.DiagnosticCode == "APPROVAL_DENIED" || step.Skipped
                                ? "warning" : "error",
                            step.Detail,
                            path, std::nullopt, std::nullopt, id));
                    }
                    else if (step.Skipped)
                    {
                        operation["diagnostic"] = {
                            {"code", "OPERATION_SKIPPED"},
                            {"message", step.Detail}};
                    }
                }
                else
                {
                    operation["status"] = "not_executed";
                }
                const auto decision = decisions.find(key);
                if (decision != decisions.end())
                {
                    operation["approvalDecision"] = decision->second;
                }
                else if (operation.value("approvalRequired", Json(false)) == Json(false))
                {
                    operation["approvalDecision"] = "approved";
                }
                if (operation.contains("approvalRequired") &&
                    operation["approvalRequired"].is_boolean() &&
                    operation["approvalRequired"].get<bool>() &&
                    !operation.contains("approvalDecision"))
                {
                    operation["approvalDecision"] = "not_requested";
                }
            }

            if (approvalDenied)
            {
                humanOutput << "Apply stopped after approval was denied.\n";
                result.Code = CliExitCode::ApprovalDenied;
                result.Message = "A file replacement or removal was denied.";
                diagnostics.push_back(MakeDiagnostic(
                    "APPROVAL_DENIED", "warning", result.Message));
            }
            else if (execution.Stopped || result.FailedOperations != 0 ||
                result.SkippedOperations != 0)
            {
                const bool hasPartialWork = result.CompletedOperations != 0 ||
                    result.SkippedOperations != 0;
                result.Code = hasPartialWork
                    ? CliExitCode::PartialExecution
                    : CliExitCode::FilesystemFailure;
                result.Message = hasPartialWork
                    ? "Execution stopped after partial completion."
                    : "Filesystem execution failed.";
                humanOutput << (hasPartialWork
                    ? "Execution partially completed.\n"
                    : "Execution failed; no operation completed.\n");
            }
            else
            {
                humanOutput << "Apply complete.\n";
            }
            return finish(result);
        }
        catch (const std::exception& exception)
        {
            if (operationName == "reconcile-create")
            {
                try
                {
                    humanError << (guardedCreationStoreInvoked
                        ? "reconcile-create Store call ended exceptionally; mutation state is conservatively uncertain.\n"
                        : "reconcile-create preflight failed with a bounded internal error; no Store call was made.\n");
                }
                catch (...) {}
                if (guardedCreationStoreInvoked)
                {
                    (void)Details::WriteGuardedCreationFallback(output, nullptr,
                        parsed.CreationOperationId.value_or(0),
                        guardedCreationCallbackInvocations,
                        Details::GuardedCreationFallbackCause::StoreResultUnavailable);
                    CliResult fallback;
                    fallback.Code = CliExitCode::PartialExecution;
                    fallback.PlannedOperations = 1;
                    fallback.FailedOperations = 1;
                    return fallback;
                }
                additionalFields["creationPreflight"] = {
                    {"status", "not_ready"}, {"reason", "bounded_internal_preflight_failure"},
                    {"storeCalled", false}, {"callbacksInvoked", 0}};
                diagnostics.push_back(MakeDiagnostic("RECONCILIATION_INTERNAL_FAILURE",
                    "error", "The guarded creation preflight could not be completed."));
                return finish(Result(CliExitCode::InternalFailure,
                    "The guarded creation preflight could not be completed."));
            }
            if (operationName == "reconcile-preview")
            {
                humanError << "Reconciliation preview failed with a bounded internal error.\n";
                diagnostics.push_back(MakeDiagnostic(
                    "RECONCILIATION_PREVIEW_INTERNAL_FAILURE", "error",
                    "The read-only reconciliation preview could not be completed."));
                return finish(Result(CliExitCode::InternalFailure,
                    "The read-only reconciliation preview could not be completed."));
            }
            humanError << "Unexpected internal failure: "
                << SafeTerminalField(exception.what(), 4096) << '\n';
            diagnostics.push_back(MakeDiagnostic(
                "INTERNAL_ERROR", "error", exception.what()));
            return finish(Result(CliExitCode::InternalFailure, exception.what()));
        }
        catch (...)
        {
            if (operationName == "reconcile-create")
            {
                try
                {
                    humanError << (guardedCreationStoreInvoked
                        ? "reconcile-create Store call ended exceptionally; mutation state is conservatively uncertain.\n"
                        : "reconcile-create preflight failed with a bounded internal error; no Store call was made.\n");
                }
                catch (...) {}
                if (guardedCreationStoreInvoked)
                {
                    (void)Details::WriteGuardedCreationFallback(output, nullptr,
                        parsed.CreationOperationId.value_or(0),
                        guardedCreationCallbackInvocations,
                        Details::GuardedCreationFallbackCause::StoreResultUnavailable);
                    CliResult fallback;
                    fallback.Code = CliExitCode::PartialExecution;
                    fallback.PlannedOperations = 1;
                    fallback.FailedOperations = 1;
                    return fallback;
                }
                additionalFields["creationPreflight"] = {
                    {"status", "not_ready"}, {"reason", "bounded_internal_preflight_failure"},
                    {"storeCalled", false}, {"callbacksInvoked", 0}};
                diagnostics.push_back(MakeDiagnostic("RECONCILIATION_INTERNAL_FAILURE",
                    "error", "The guarded creation preflight could not be completed."));
                return finish(Result(CliExitCode::InternalFailure,
                    "The guarded creation preflight could not be completed."));
            }
            if (operationName == "reconcile-preview")
            {
                humanError << "Reconciliation preview failed with a bounded internal error.\n";
                diagnostics.push_back(MakeDiagnostic(
                    "RECONCILIATION_PREVIEW_INTERNAL_FAILURE", "error",
                    "The read-only reconciliation preview could not be completed."));
                return finish(Result(CliExitCode::InternalFailure,
                    "The read-only reconciliation preview could not be completed."));
            }
            humanError << "Unexpected internal failure.\n";
            diagnostics.push_back(MakeDiagnostic(
                "INTERNAL_ERROR", "error", "Unexpected internal failure."));
            return finish(Result(CliExitCode::InternalFailure,
                "Unexpected internal failure."));
        }
    }
}
