#pragma once

#include <array>
#include <algorithm>
#include <cstdio>
#include <ostream>
#include <string_view>

#include <BootstrapForge/CLI/BoundedJsonOutput.hpp>
#include "GuardedCreationCliReport.hpp"

namespace BootstrapForge::CLI::Details
{
    struct GuardedUpdateFallbackFacts final
    {
        bool NativeAvailable = false;
        bool FullyVerified = false;
        bool WorkspaceChanged = false;
        bool PossibleWorkspaceMutation = true;
        bool NativeOutcomeUncertain = false;
        std::string_view NativeStatus = "unknown";
        std::string_view NativeDiagnosticCode;
        std::string_view ReportFailure = "native_result_unavailable";
        std::string_view JournalFile;
        bool JournalPublished = false;
        bool JournalContentVerified = false;
        bool JournalPinnedAndVerified = false;
        bool JournalFinalVerificationAttempted = false;
        bool JournalFinalVerificationSucceeded = false;
        bool JournalPublicationUncertain = false;
        bool JournalResidualArtifactPossible = false;
        int JournalError = 0;
        bool TargetsFinalVerificationAttempted = false;
        bool TargetsFinalVerificationSucceeded = false;
        bool Partial = false;
        bool TargetResidualArtifactPossible = false;
        std::size_t StageCreatedSteps = 0;
        std::size_t StageCleanupVerifiedSteps = 0;
        std::size_t RenameAttemptedSteps = 0;
        std::size_t RenameSucceededSteps = 0;
        std::size_t InstalledBytesVerifiedSteps = 0;
        std::size_t ConfirmedStepMutations = 0;
        std::size_t PossibleStepMutations = 0;
        std::size_t ResidualStepArtifacts = 0;
        std::size_t StepsSourceCount = 0;
        bool StepsSourceCountKnown = false;
        std::size_t NativeBatchCallbacks = 0;
        std::size_t NativeFileCallbacks = 0;
        std::size_t NativePublicationCallbacks = 0;
        std::size_t BridgeBatchCallbacks = 0;
        std::size_t BridgeFileCallbacks = 0;
        std::size_t BridgePublicationCallbacks = 0;
        std::size_t BridgeBatchGrants = 0;
        std::size_t BridgeFileGrants = 0;
        std::size_t BridgePublicationGrants = 0;
        std::string_view DeniedPhase;
        std::string_view FailedGate = "none";
        std::string_view FailureKind = "report_projection_failure";
        bool DeniedFileIndexKnown = false;
        std::size_t DeniedFileIndex = 0;
    };

    inline bool WriteGuardedUpdateFallbackOnce(
        std::ostream& output,
        const GuardedUpdateFallbackFacts& facts) noexcept
    {
        const auto safeToken = [](std::string_view value, std::string_view fallback) noexcept
        {
            if (value.empty() || value.size() > 96) return fallback;
            for (const unsigned char ch : value)
                if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_')) return fallback;
            return value;
        };
        const auto countText = [](std::size_t value, bool known,
            std::array<char, 32>& storage) noexcept -> const char*
        {
            if (!known) return "null";
            const int size = std::snprintf(storage.data(), storage.size(), "%zu", value);
            return size > 0 && static_cast<std::size_t>(size) < storage.size()
                ? storage.data() : "null";
        };
        const auto boolText = [](bool value) noexcept { return value ? "true" : "false"; };
        const auto status = safeToken(facts.NativeStatus, "unknown");
        const auto failure = safeToken(facts.ReportFailure, "projection_incomplete");
        const auto failedGate = safeToken(facts.FailedGate, "internal_failure");
        const auto failureKind = safeToken(facts.FailureKind, "internal_failure");
        const auto diagnosticCode = safeToken(facts.NativeDiagnosticCode, "");
        const bool journalNameSafe = !facts.JournalFile.empty() && facts.JournalFile.size() <= 255 &&
            std::all_of(facts.JournalFile.begin(), facts.JournalFile.end(), [](unsigned char ch)
            {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
            });

        std::array<char, 32> stepsCount{};
        std::array<char, 32> stepsReturned{};
        std::array<char, 32> stepsOmitted{};
        std::array<char, 32> nativeBatch{};
        std::array<char, 32> nativeFiles{};
        std::array<char, 32> nativePublication{};
        std::array<char, 32> deniedIndex{};
        std::array<char, 32> stageCreated{};
        std::array<char, 32> stageCleanup{};
        std::array<char, 32> renameAttempted{};
        std::array<char, 32> renameSucceeded{};
        std::array<char, 32> installedVerified{};
        std::array<char, 32> confirmedMutations{};
        std::array<char, 32> possibleMutations{};
        std::array<char, 32> residualArtifacts{};
        std::array<char, 32> journalError{};
        const int journalErrorSize = std::snprintf(journalError.data(), journalError.size(),
            "%d", facts.JournalError);
        const char* journalErrorText = facts.NativeAvailable && journalErrorSize > 0 &&
            static_cast<std::size_t>(journalErrorSize) < journalError.size()
            ? journalError.data() : "null";
        const auto deniedPhase = facts.DeniedPhase == "batch" ? "\"batch\"" :
            facts.DeniedPhase == "file" ? "\"file\"" :
            facts.DeniedPhase == "publication" ? "\"publication\"" : "null";
#ifdef _WIN32
        constexpr std::size_t physicalNewlineBytes = 2;
#else
        constexpr std::size_t physicalNewlineBytes = 1;
#endif
        std::array<char, 8'192> buffer{};
        const auto format = [&](std::size_t claimedBytes) noexcept
        {
            return std::snprintf(buffer.data(), buffer.size(),
            "{\"schemaVersion\":1,\"operation\":\"reconcile-update\",\"status\":\"partial_completion\",\"exitCode\":8,"
            "\"workspaceChanged\":%s,\"workspaceChangeState\":\"%s\",\"possibleWorkspaceMutation\":%s,"
            "\"approvalRequired\":true,\"summary\":{\"planned\":1,\"completed\":%d,\"skipped\":0,\"failed\":%d,\"notExecuted\":0},"
            "\"updateExecution\":{\"reportCompleteness\":\"incomplete\",\"reportFailure\":\"%.*s\",\"nativeResultAvailable\":%s,"
            "\"nativeOperationVerified\":%s,"
            "\"nativeStatus\":\"%.*s\",\"nativeDiagnosticCode\":%s%.*s%s,"
            "\"journalFile\":%s%.*s%s,\"journalError\":%s,"
            "\"journalPublished\":%s,\"journalContentVerified\":%s,\"journalPinnedAndVerified\":%s,"
            "\"journalFinalVerificationAttempted\":%s,\"journalFinalVerificationSucceeded\":%s,"
            "\"journalPublicationUncertain\":%s,\"journalResidualArtifactPossible\":%s,"
            "\"targetsFinalVerificationAttempted\":%s,\"targetsFinalVerificationSucceeded\":%s,"
            "\"partial\":%s,\"targetResidualArtifactPossible\":%s,\"nativeOutcomeUncertain\":%s,"
            "\"stepProgress\":{\"stageCreated\":%s,\"stageCleanupVerified\":%s,\"renameAttempted\":%s,"
            "\"renameSucceeded\":%s,\"installedBytesVerified\":%s,\"confirmedMutations\":%s,"
            "\"possibleMutations\":%s,\"residualArtifacts\":%s},"
            "\"stepsSourceCount\":%s,\"stepsReturned\":%s,\"stepsOmitted\":%s,\"steps\":[],"
            "\"callbackAccounting\":{\"nativeInvocations\":{\"batch\":%s,\"files\":%s,\"publication\":%s},"
            "\"bridgeInvocations\":{\"batch\":%zu,\"files\":%zu,\"publication\":%zu},"
            "\"bridgeGrants\":{\"batch\":%zu,\"files\":%zu,\"publication\":%zu},"
            "\"deniedPhase\":%s,\"deniedFileIndex\":%s,\"deniedFileIndexBase\":0,\"failureKind\":\"%.*s\",\"failedGate\":\"%.*s\"},"
            "\"authority\":{\"executionAuthorityReturned\":false,\"nativeHandlesReturned\":false,\"reusableApprovalReturned\":false},"
            "\"output\":{\"maxSerializedBytes\":%zu,\"serializedBytes\":%zu}}}\n",
            facts.NativeAvailable ? (facts.WorkspaceChanged ? "true" : "false") : "null",
            !facts.NativeAvailable ? "unknown" : facts.WorkspaceChanged ? "confirmed" :
                facts.PossibleWorkspaceMutation ? "possible" : "none_observed",
            boolText(!facts.NativeAvailable || facts.PossibleWorkspaceMutation),
            facts.FullyVerified ? 1 : 0, facts.FullyVerified ? 0 : 1,
            static_cast<int>(failure.size()), failure.data(), boolText(facts.NativeAvailable),
            boolText(facts.FullyVerified),
            static_cast<int>(status.size()), status.data(),
            diagnosticCode.empty() ? "null" : "\"",
            static_cast<int>(diagnosticCode.size()), diagnosticCode.empty() ? "" : diagnosticCode.data(),
            diagnosticCode.empty() ? "" : "\"", journalNameSafe ? "\"" : "null",
            journalNameSafe ? static_cast<int>(facts.JournalFile.size()) : 0,
            journalNameSafe ? facts.JournalFile.data() : "", journalNameSafe ? "\"" : "",
            journalErrorText,
            facts.NativeAvailable ? boolText(facts.JournalPublished) : "null",
            facts.NativeAvailable ? boolText(facts.JournalContentVerified) : "null",
            facts.NativeAvailable ? boolText(facts.JournalPinnedAndVerified) : "null",
            facts.NativeAvailable ? boolText(facts.JournalFinalVerificationAttempted) : "null",
            facts.NativeAvailable ? boolText(facts.JournalFinalVerificationSucceeded) : "null",
            facts.NativeAvailable ? boolText(facts.JournalPublicationUncertain) : "null",
            facts.NativeAvailable ? boolText(facts.JournalResidualArtifactPossible) : "null",
            facts.NativeAvailable ? boolText(facts.TargetsFinalVerificationAttempted) : "null",
            facts.NativeAvailable ? boolText(facts.TargetsFinalVerificationSucceeded) : "null",
            facts.NativeAvailable ? boolText(facts.Partial) : "null",
            facts.NativeAvailable ? boolText(facts.TargetResidualArtifactPossible) : "null",
            facts.NativeAvailable ? boolText(facts.NativeOutcomeUncertain) : "null",
            countText(facts.StageCreatedSteps, facts.NativeAvailable, stageCreated),
            countText(facts.StageCleanupVerifiedSteps, facts.NativeAvailable, stageCleanup),
            countText(facts.RenameAttemptedSteps, facts.NativeAvailable, renameAttempted),
            countText(facts.RenameSucceededSteps, facts.NativeAvailable, renameSucceeded),
            countText(facts.InstalledBytesVerifiedSteps, facts.NativeAvailable, installedVerified),
            countText(facts.ConfirmedStepMutations, facts.NativeAvailable, confirmedMutations),
            countText(facts.PossibleStepMutations, facts.NativeAvailable, possibleMutations),
            countText(facts.ResidualStepArtifacts, facts.NativeAvailable, residualArtifacts),
            countText(facts.StepsSourceCount, facts.StepsSourceCountKnown, stepsCount),
            countText(0, true, stepsReturned),
            countText(facts.StepsSourceCount, facts.StepsSourceCountKnown, stepsOmitted),
            countText(facts.NativeBatchCallbacks, facts.NativeAvailable, nativeBatch),
            countText(facts.NativeFileCallbacks, facts.NativeAvailable, nativeFiles),
            countText(facts.NativePublicationCallbacks, facts.NativeAvailable, nativePublication),
            facts.BridgeBatchCallbacks, facts.BridgeFileCallbacks, facts.BridgePublicationCallbacks,
            facts.BridgeBatchGrants, facts.BridgeFileGrants, facts.BridgePublicationGrants,
            deniedPhase,
            countText(facts.DeniedFileIndex, facts.DeniedFileIndexKnown, deniedIndex),
            static_cast<int>(failureKind.size()), failureKind.data(),
            static_cast<int>(failedGate.size()), failedGate.data(),
            MaxSchemaV1RecoveryJsonBytes, claimedBytes);
        };
        std::size_t claimedBytes = 0;
        int written = 0;
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            written = format(claimedBytes);
            if (written <= 0 || static_cast<std::size_t>(written) >= buffer.size()) return false;
            const auto exactBytes = static_cast<std::size_t>(written) +
                physicalNewlineBytes - 1;
            if (exactBytes == claimedBytes) break;
            claimedBytes = exactBytes;
        }
        written = format(claimedBytes);
        if (written <= 0 || static_cast<std::size_t>(written) >= buffer.size() ||
            static_cast<std::size_t>(written) + physicalNewlineBytes - 1 != claimedBytes ||
            claimedBytes > MaxSchemaV1RecoveryJsonBytes) return false;
        return WriteGuardedCreationReportOnce(output, buffer.data(), written);
    }
}
