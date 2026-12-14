#pragma once

#include <BootstrapForge/Infrastructure/Generation/GuardedFileCreationContract.hpp>

#include <array>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ostream>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    using Infrastructure::Generation::GuardedFileCreationResult;

    inline bool SameCreationCodecLimits(
        const Infrastructure::Generation::CreationRecoveryLimits& left,
        const Infrastructure::Generation::CreationRecoveryLimits& right) noexcept
    {
        return left.MaxRecordBytes == right.MaxRecordBytes &&
            left.MaxDesiredBytes == right.MaxDesiredBytes &&
            left.MaxPairBytes == right.MaxPairBytes &&
            left.MaxMetadataBytes == right.MaxMetadataBytes &&
            left.MaxPathBytes == right.MaxPathBytes &&
            left.MaxComponentBytes == right.MaxComponentBytes &&
            left.MaxParents == right.MaxParents;
    }

    inline bool SameCreationDeferredScope(
        const Infrastructure::Generation::ExactFileCreationDeferredScope& left,
        const Infrastructure::Generation::ExactFileCreationDeferredScope& right) noexcept
    {
        return left.PreviewEntries == right.PreviewEntries &&
            left.OtherCreateCandidates == right.OtherCreateCandidates &&
            left.DeferredUpdateCandidates == right.DeferredUpdateCandidates &&
            left.UnchangedEntries == right.UnchangedEntries &&
            left.InformationalUnmanagedExtras == right.InformationalUnmanagedExtras;
    }

    // This private scalar snapshot checks the stable approval facts without
    // retaining borrowed encoded-record or desired-byte spans.
    struct GuardedCreationApprovalEvidenceSnapshot final
    {
        bool IntentCaptured = false;
        bool StageCaptured = false;
        std::size_t IntentEncodedSize = 0;
        Domain::Types::Hash IntentPayloadHash;
        Domain::Types::Hash IntentFullHash;
        Infrastructure::Generation::ExactFileCreationDeferredScope DeferredScope;
        std::array<char, 256> StagePhysicalId{};
        std::size_t StagePhysicalIdLength = 0;
        std::uint64_t StageSize = 0;
        Domain::Types::Hash StageContentHash;
        std::size_t StageRecordEncodedSize = 0;
        Domain::Types::Hash StageRecordPayloadHash;
        Domain::Types::Hash StageRecordFullHash;

        [[nodiscard]] bool Observe(
            const Infrastructure::Generation::GuardedFileCreationApprovalView& view) noexcept
        {
            using Phase = Infrastructure::Generation::GuardedFileCreationApprovalPhase;
            if (!view.IntentRecord.Available || view.IntentRecord.ExactEncodedBytes.empty() ||
                !view.IntentRecord.PayloadIntegrityBlake3 ||
                view.IntentRecord.PayloadIntegrityBlake3->IsEmpty() ||
                !view.IntentRecord.FullEncodedBlake3 ||
                view.IntentRecord.FullEncodedBlake3->IsEmpty())
                return false;
            if (!IntentCaptured)
            {
                IntentCaptured = true;
                IntentEncodedSize = view.IntentRecord.ExactEncodedBytes.size();
                IntentPayloadHash = *view.IntentRecord.PayloadIntegrityBlake3;
                IntentFullHash = *view.IntentRecord.FullEncodedBlake3;
                DeferredScope = view.DeferredScope;
            }
            else if (IntentEncodedSize != view.IntentRecord.ExactEncodedBytes.size() ||
                IntentPayloadHash != *view.IntentRecord.PayloadIntegrityBlake3 ||
                IntentFullHash != *view.IntentRecord.FullEncodedBlake3 ||
                !SameCreationDeferredScope(DeferredScope, view.DeferredScope))
                return false;

            const bool stagePhase = view.Phase == Phase::StageBoundRecordPublication ||
                view.Phase == Phase::DestinationInstallation;
            if (stagePhase != view.TargetStage.Available ||
                stagePhase != view.StageBoundRecord.Available)
                return false;
            if (!stagePhase) return !StageCaptured;

            if (view.TargetStage.PhysicalId.empty() || view.TargetStage.PhysicalId.size() >
                    StagePhysicalId.size() || !view.TargetStage.ExactBlake3 ||
                view.TargetStage.ExactBlake3->IsEmpty() ||
                view.StageBoundRecord.ExactEncodedBytes.empty() ||
                !view.StageBoundRecord.PayloadIntegrityBlake3 ||
                view.StageBoundRecord.PayloadIntegrityBlake3->IsEmpty() ||
                !view.StageBoundRecord.FullEncodedBlake3 ||
                view.StageBoundRecord.FullEncodedBlake3->IsEmpty())
                return false;
            if (!StageCaptured)
            {
                StageCaptured = true;
                StagePhysicalIdLength = view.TargetStage.PhysicalId.size();
                std::copy(view.TargetStage.PhysicalId.begin(), view.TargetStage.PhysicalId.end(),
                    StagePhysicalId.begin());
                StageSize = view.TargetStage.ExactSizeBytes;
                StageContentHash = *view.TargetStage.ExactBlake3;
                StageRecordEncodedSize = view.StageBoundRecord.ExactEncodedBytes.size();
                StageRecordPayloadHash = *view.StageBoundRecord.PayloadIntegrityBlake3;
                StageRecordFullHash = *view.StageBoundRecord.FullEncodedBlake3;
                return true;
            }
            return StagePhysicalIdLength == view.TargetStage.PhysicalId.size() &&
                std::equal(view.TargetStage.PhysicalId.begin(), view.TargetStage.PhysicalId.end(),
                    StagePhysicalId.begin()) && StageSize == view.TargetStage.ExactSizeBytes &&
                StageContentHash == *view.TargetStage.ExactBlake3 &&
                StageRecordEncodedSize == view.StageBoundRecord.ExactEncodedBytes.size() &&
                StageRecordPayloadHash == *view.StageBoundRecord.PayloadIntegrityBlake3 &&
                StageRecordFullHash == *view.StageBoundRecord.FullEncodedBlake3;
        }
    };

    enum class GuardedCreationFallbackCause : std::uint8_t
    {
        ProjectionFailed,
        OutputLimitExceeded,
        StoreResultUnavailable
    };

    inline const char* GuardedCreationStatusToken(
        Infrastructure::Generation::GuardedFileCreationStatus value) noexcept
    {
        using Value = Infrastructure::Generation::GuardedFileCreationStatus;
        switch (value)
        {
        case Value::Completed: return "completed";
        case Value::Denied: return "denied";
        case Value::Changed: return "changed";
        case Value::Incomplete: return "incomplete";
        case Value::Blocked: return "blocked";
        case Value::Failed: return "failed";
        case Value::Partial: return "partial";
        case Value::Uncertain: return "uncertain";
        case Value::Unsupported: return "unsupported";
        }
        return "invalid_status";
    }

    inline const char* GuardedCreationReasonToken(
        Infrastructure::Generation::GuardedFileCreationReason value) noexcept
    {
        using Value = Infrastructure::Generation::GuardedFileCreationReason;
        switch (value)
        {
        case Value::None: return "none";
        case Value::InvalidInput: return "invalid_input";
        case Value::InvalidLimits: return "invalid_limits";
        case Value::MissingApproval: return "missing_approval";
        case Value::ApprovalDenied: return "approval_denied";
        case Value::ApprovalCallbackFailed: return "approval_callback_failed";
        case Value::UnsupportedPlatform: return "unsupported_platform";
        case Value::DesiredEvidenceNotReady: return "desired_evidence_not_ready";
        case Value::ReviewedPreviewNotReady: return "reviewed_preview_not_ready";
        case Value::UnsafePath: return "unsafe_path";
        case Value::DestinationPresentOrAliased: return "destination_present_or_aliased";
        case Value::ParentIdentityChanged: return "parent_identity_changed";
        case Value::ScopeChanged: return "scope_changed";
        case Value::JournalCollision: return "journal_collision";
        case Value::JournalPublicationFailed: return "journal_publication_failed";
        case Value::StagePreparationFailed: return "stage_preparation_failed";
        case Value::StageRecordPublicationFailed: return "stage_record_publication_failed";
        case Value::InstallationFailed: return "installation_failed";
        case Value::FinalVerificationFailed: return "final_verification_failed";
        case Value::AllocationFailure: return "allocation_failure";
        case Value::NativeObservationUnverifiable: return "native_observation_unverifiable";
        case Value::UnexpectedFailure: return "unexpected_failure";
        case Value::LimitExceeded: return "limit_exceeded";
        case Value::ReentrantCall: return "reentrant_call";
        }
        return "invalid_reason";
    }

    inline const char* GuardedCreationFailurePhaseToken(
        Infrastructure::Generation::GuardedFileCreationFailurePhase value) noexcept
    {
        using Value = Infrastructure::Generation::GuardedFileCreationFailurePhase;
        switch (value)
        {
        case Value::None: return "none";
        case Value::InputPreflight: return "input_preflight";
        case Value::InitialBinding: return "initial_binding";
        case Value::BatchApproval: return "batch_approval";
        case Value::SelectedFileApproval: return "selected_file_approval";
        case Value::ProtocolApproval: return "protocol_approval";
        case Value::IntentPublicationApproval: return "intent_publication_approval";
        case Value::IntentPublication: return "intent_publication";
        case Value::TargetStagePreparation: return "target_stage_preparation";
        case Value::StageBoundPublicationApproval: return "stage_bound_publication_approval";
        case Value::StageBoundPublication: return "stage_bound_publication";
        case Value::InstallationApproval: return "installation_approval";
        case Value::DestinationInstallation: return "destination_installation";
        case Value::FinalVerification: return "final_verification";
        case Value::ResultConstruction: return "result_construction";
        case Value::PostApprovalInputRevalidation: return "post_approval_input_revalidation";
        case Value::PostApprovalScopeScan: return "post_approval_scope_scan";
        case Value::PostStageScopeVerification: return "post_stage_scope_verification";
        case Value::PreInstallInputRevalidation: return "pre_install_input_revalidation";
        case Value::PreInstallScopeScan: return "pre_install_scope_scan";
        case Value::PostStageInputRevalidation: return "post_stage_input_revalidation";
        }
        return "invalid_failure_phase";
    }

    inline const char* GuardedApprovalPhaseToken(
        Infrastructure::Generation::GuardedFileCreationApprovalPhase value) noexcept
    {
        using Value = Infrastructure::Generation::GuardedFileCreationApprovalPhase;
        switch (value)
        {
        case Value::Batch: return "batch";
        case Value::SelectedFile: return "selected_file";
        case Value::Protocol: return "protocol";
        case Value::IntentRecordPublication: return "intent_record_publication";
        case Value::StageBoundRecordPublication: return "stage_bound_record_publication";
        case Value::DestinationInstallation: return "destination_installation";
        }
        return "invalid_phase";
    }

    inline const char* GuardedStageNameObservationToken(
        Infrastructure::Generation::GuardedFileCreationStageNameObservation value) noexcept
    {
        using Value = Infrastructure::Generation::GuardedFileCreationStageNameObservation;
        switch (value)
        {
        case Value::NotAttempted: return "not_attempted";
        case Value::VerifiedAbsent: return "verified_absent";
        case Value::OccupiedOrCollision: return "occupied_or_collision";
        case Value::Unverifiable: return "unverifiable";
        }
        return "invalid_observation";
    }

    inline bool GuardedCreationHasConfirmedEffects(
        const GuardedFileCreationResult& result) noexcept
    {
        return result.IntentRecord.TemporaryCreated || result.IntentRecord.RenameSucceeded ||
            result.TargetStage.Created || result.StageBoundRecord.TemporaryCreated ||
            result.StageBoundRecord.RenameSucceeded || result.Installation.RenameSucceeded;
    }

    inline bool GuardedCreationHasPossibleEffects(
        const GuardedFileCreationResult& result) noexcept
    {
        return result.OutcomeUncertain || result.Installation.OutcomeUncertain ||
            result.Installation.MutationPossible || result.IntentRecord.PublicationUncertain ||
            result.StageBoundRecord.PublicationUncertain ||
            result.IntentRecord.TemporaryResidualPossible ||
            result.StageBoundRecord.TemporaryResidualPossible ||
            result.TargetStage.OwnedStageAtStageNamePossible ||
            result.JournalTemporaryResidualArtifactPossible;
    }

    inline const char* GuardedCreationOutcomeMessage(
        const GuardedFileCreationResult& result,
        bool successful,
        bool approvalDenied,
        bool partial,
        bool bridgeFailure) noexcept
    {
        const bool confirmedEffects = GuardedCreationHasConfirmedEffects(result);
        const bool possibleEffects = GuardedCreationHasPossibleEffects(result);
        if (successful)
            return "Creation completed and final verification matched; recovery records were retained.";
        if (approvalDenied)
            return "Creation approval was denied before any workspace artifact was created.";
        if (bridgeFailure)
        {
            if (confirmedEffects && possibleEffects)
                return "The CLI approval/report check failed; confirmed workspace effects remain, and any possible effects are uncertain.";
            if (confirmedEffects)
                return "The CLI approval/report check failed after confirmed workspace effects.";
            if (possibleEffects)
                return "The CLI approval/report check failed before any effect was confirmed; workspace effects may be uncertain.";
            return "The CLI approval/report check failed before workspace effects were observed.";
        }
        if (result.Status == Infrastructure::Generation::GuardedFileCreationStatus::Denied)
            return "Creation stopped after approval was denied; any previously created recovery evidence or stage was retained.";
        if (partial)
        {
            if (confirmedEffects && possibleEffects)
                return "Creation stopped after confirmed workspace effects; additional effects are uncertain. Inspect retained recovery records and workspace manually.";
            if (confirmedEffects)
                return "Creation stopped after confirmed workspace effects. Inspect retained recovery records and workspace manually.";
            if (possibleEffects)
                return "Creation stopped with possible but unconfirmed workspace effects. Inspect retained recovery records and workspace manually.";
            return "Creation stopped before any workspace effects were observed or reported.";
        }
        return "Creation was blocked or failed before a complete verified result.";
    }

    inline bool GuardedCreationReturnedIdentityMatches(
        const GuardedFileCreationResult& result,
        std::uint64_t operationId,
        const Domain::Types::Hash& rawManifest,
        const Domain::Types::Hash& c2Fingerprint,
        const Domain::Types::Hash& e2Intent,
        std::string_view selectedPath) noexcept
    {
        return !rawManifest.IsEmpty() && !c2Fingerprint.IsEmpty() && !e2Intent.IsEmpty() &&
            result.OperationId == operationId && result.RawManifestHash &&
            !result.RawManifestHash->IsEmpty() &&
            *result.RawManifestHash == rawManifest && result.C2SemanticFingerprint &&
            !result.C2SemanticFingerprint->IsEmpty() &&
            *result.C2SemanticFingerprint == c2Fingerprint && result.E2IntentIdentity &&
            !result.E2IntentIdentity->IsEmpty() &&
            *result.E2IntentIdentity == e2Intent && result.Locators.Available &&
            result.Locators.SelectedRelativePath == selectedPath;
    }

    inline bool WriteGuardedCreationReportOnce(
        std::ostream& output,
        const char* bytes,
        std::streamsize count) noexcept
    {
        bool succeeded = true;
        try
        {
            output.write(bytes, count);
        }
        catch (...)
        {
            succeeded = false;
        }
        try
        {
            output.flush();
        }
        catch (...)
        {
            succeeded = false;
        }
        return succeeded && output.good();
    }

    // Emits exactly one bounded, allocation-free JSON record. If native result
    // construction itself failed, facts that cannot be known are null and the
    // possible-mutation state is explicitly unknown. A failed output stream is
    // not retried: it may already contain a partial record.
    inline bool WriteGuardedCreationFallback(
        std::ostream& output,
        const GuardedFileCreationResult* result,
        std::uint64_t operationId,
        const std::array<std::uint8_t, 6>& callbackInvocations,
        GuardedCreationFallbackCause cause,
        bool verifiedCompletion = false,
        bool bridgeFactsAvailable = false,
        bool bridgeViewRejected = false,
        bool promptDisplayFailed = false,
        bool returnedIdentityMatches = false) noexcept
    {
        const char* causeName = "projection_failed";
        if (cause == GuardedCreationFallbackCause::OutputLimitExceeded)
            causeName = "output_limit_exceeded";
        else if (cause == GuardedCreationFallbackCause::StoreResultUnavailable)
            causeName = "store_result_unavailable";

        std::array<char, 8'192> buffer{};
        int length = 0;
        if (result == nullptr)
        {
            length = std::snprintf(buffer.data(), buffer.size(),
                "{\"schemaVersion\":1,\"operation\":\"reconcile-create\","
                "\"status\":\"partial_completion\",\"exitCode\":8,"
                "\"workspaceChanged\":null,\"workspaceChangeState\":\"unknown\","
                "\"approvalRequired\":true,\"summary\":{\"planned\":1,\"completed\":0,"
                "\"skipped\":0,\"failed\":1,\"notExecuted\":0},"
                "\"creation\":{\"reportCompleteness\":\"incomplete\","
                "\"reportFailure\":\"%s\",\"operationId\":\"%llu\","
                "\"nativeResultAvailable\":false,\"nativeStatus\":null,\"reason\":null,"
                "\"failurePhase\":null,\"deniedAtPhase\":null,"
                "\"confirmedWorkspaceMutation\":null,\"possibleWorkspaceMutation\":true,"
                "\"nativeOutcomeUncertain\":null,\"outcomeUncertain\":true,"
                "\"approvalBridge\":{"
                "\"factsAvailable\":%s,\"viewRejected\":%s,"
                "\"promptDisplayFailed\":%s,\"returnedIdentityMatches\":%s},"
                "\"approvals\":[%u,%u,%u,%u,%u,%u],"
                "\"authority\":{\"executionAuthorityReturned\":false,"
                "\"nativeHandlesReturned\":false,\"reusableApprovalReturned\":false}}}\n",
                causeName, static_cast<unsigned long long>(operationId),
                bridgeFactsAvailable ? "true" : "false",
                bridgeFactsAvailable ? (bridgeViewRejected ? "true" : "false") : "null",
                bridgeFactsAvailable ? (promptDisplayFailed ? "true" : "false") : "null",
                "null",
                static_cast<unsigned int>(callbackInvocations[0]),
                static_cast<unsigned int>(callbackInvocations[1]),
                static_cast<unsigned int>(callbackInvocations[2]),
                static_cast<unsigned int>(callbackInvocations[3]),
                static_cast<unsigned int>(callbackInvocations[4]),
                static_cast<unsigned int>(callbackInvocations[5]));
        }
        else
        {
            const auto boolean = [](bool value) noexcept
            { return value ? "true" : "false"; };
            const bool confirmed = GuardedCreationHasConfirmedEffects(*result);
            const bool possible = GuardedCreationHasPossibleEffects(*result);
            const char* denied = result->DeniedAtPhase
                ? GuardedApprovalPhaseToken(*result->DeniedAtPhase) : "";
            length = std::snprintf(buffer.data(), buffer.size(),
                "{\"schemaVersion\":1,\"operation\":\"reconcile-create\","
                "\"status\":\"partial_completion\",\"exitCode\":8,"
                "\"workspaceChanged\":%s,\"workspaceChangeState\":\"%s\","
                "\"approvalRequired\":true,\"summary\":{\"planned\":1,\"completed\":%u,"
                "\"skipped\":0,\"failed\":%u,\"notExecuted\":0},"
                "\"creation\":{\"reportCompleteness\":\"incomplete\","
                "\"reportFailure\":\"%s\",\"operationId\":\"%llu\","
                "\"nativeResultAvailable\":true,\"nativeStatus\":\"%s\","
                "\"reason\":\"%s\",\"failurePhase\":\"%s\","
                "\"deniedAtPhase\":\"%s\",\"confirmedWorkspaceMutation\":%s,"
                "\"possibleWorkspaceMutation\":%s,\"nativeOutcomeUncertain\":%s,"
                "\"outcomeUncertain\":%s,"
                "\"approvalBridge\":{\"factsAvailable\":%s,"
                "\"viewRejected\":%s,\"promptDisplayFailed\":%s,"
                "\"returnedIdentityMatches\":%s},"
                "\"approvals\":[%u,%u,%u,%u,%u,%u],"
                "\"intentRecord\":{\"temporaryCreated\":%s,\"writeStarted\":%s,"
                "\"flushed\":%s,\"temporaryBytesVerified\":%s,"
                "\"renameAttempted\":%s,\"renameSucceeded\":%s,"
                "\"publishedBytesVerified\":%s,\"pinned\":%s,"
                "\"finalVerificationAttempted\":%s,\"finalVerificationSucceeded\":%s,"
                "\"temporaryResidualPossible\":%s,\"publicationUncertain\":%s},"
                "\"targetStage\":{\"createAttempted\":%s,\"created\":%s,"
                "\"writeStarted\":%s,\"flushed\":%s,\"initialBytesVerified\":%s,"
                "\"pinned\":%s,\"finalVerificationAttempted\":%s,"
                "\"finalVerificationSucceeded\":%s,\"ownedStageAtStageNamePossible\":%s,"
                "\"formerStageNameFinalObservation\":\"%s\"},"
                "\"stageBoundRecord\":{\"temporaryCreated\":%s,\"writeStarted\":%s,"
                "\"flushed\":%s,\"temporaryBytesVerified\":%s,"
                "\"renameAttempted\":%s,\"renameSucceeded\":%s,"
                "\"publishedBytesVerified\":%s,\"pinned\":%s,"
                "\"finalVerificationAttempted\":%s,\"finalVerificationSucceeded\":%s,"
                "\"temporaryResidualPossible\":%s,\"publicationUncertain\":%s},"
                "\"installation\":{\"attempted\":%s,\"renameSucceeded\":%s,"
                "\"destinationBytesVerified\":%s,\"destinationFinalContentVerified\":%s,"
                "\"finalVerificationAttempted\":%s,\"finalVerificationSucceeded\":%s,"
                "\"mutationPossible\":%s,\"outcomeUncertain\":%s},"
                "\"verification\":{\"postStageScopeScanAttempted\":%s,"
                "\"postStageScopeScanMatched\":%s,\"preInstallScopeScanAttempted\":%s,"
                "\"preInstallScopeScanMatched\":%s,\"finalNamesAndChainsAttempted\":%s,"
                "\"finalNamesAndChainsSucceeded\":%s,\"nativeHandlesReleased\":%s},"
                "\"journalTemporaryResidualPossible\":%s,"
                "\"authority\":{\"executionAuthorityReturned\":false,"
                "\"nativeHandlesReturned\":false,\"reusableApprovalReturned\":false}}}\n",
                boolean(confirmed), confirmed ? "confirmed" :
                    (possible ? "possible" : "none_observed"),
                static_cast<unsigned int>(verifiedCompletion ? 1 : 0),
                static_cast<unsigned int>(verifiedCompletion ? 0 : 1), causeName,
                static_cast<unsigned long long>(operationId),
                GuardedCreationStatusToken(result->Status),
                GuardedCreationReasonToken(result->Reason),
                GuardedCreationFailurePhaseToken(result->FailurePhase),
                result->DeniedAtPhase ? denied : "none",
                boolean(confirmed), boolean(possible), boolean(result->OutcomeUncertain),
                boolean(result->OutcomeUncertain || result->Installation.OutcomeUncertain ||
                    result->IntentRecord.PublicationUncertain ||
                    result->StageBoundRecord.PublicationUncertain),
                bridgeFactsAvailable ? "true" : "false",
                bridgeFactsAvailable ? boolean(bridgeViewRejected) : "null",
                bridgeFactsAvailable ? boolean(promptDisplayFailed) : "null",
                bridgeFactsAvailable ? boolean(returnedIdentityMatches) : "null",
                static_cast<unsigned int>(callbackInvocations[0]),
                static_cast<unsigned int>(callbackInvocations[1]),
                static_cast<unsigned int>(callbackInvocations[2]),
                static_cast<unsigned int>(callbackInvocations[3]),
                static_cast<unsigned int>(callbackInvocations[4]),
                static_cast<unsigned int>(callbackInvocations[5]),
                boolean(result->IntentRecord.TemporaryCreated), boolean(result->IntentRecord.WriteStarted),
                boolean(result->IntentRecord.Flushed), boolean(result->IntentRecord.TemporaryBytesVerified),
                boolean(result->IntentRecord.RenameAttempted), boolean(result->IntentRecord.RenameSucceeded),
                boolean(result->IntentRecord.PublishedBytesVerified), boolean(result->IntentRecord.Pinned),
                boolean(result->IntentRecord.FinalVerificationAttempted), boolean(result->IntentRecord.FinalVerificationSucceeded),
                boolean(result->IntentRecord.TemporaryResidualPossible), boolean(result->IntentRecord.PublicationUncertain),
                boolean(result->TargetStage.CreateAttempted), boolean(result->TargetStage.Created),
                boolean(result->TargetStage.WriteStarted), boolean(result->TargetStage.Flushed),
                boolean(result->TargetStage.InitialBytesVerified), boolean(result->TargetStage.Pinned),
                boolean(result->TargetStage.FinalVerificationAttempted), boolean(result->TargetStage.FinalVerificationSucceeded),
                boolean(result->TargetStage.OwnedStageAtStageNamePossible),
                GuardedStageNameObservationToken(result->FormerStageNameAtFinal),
                boolean(result->StageBoundRecord.TemporaryCreated), boolean(result->StageBoundRecord.WriteStarted),
                boolean(result->StageBoundRecord.Flushed), boolean(result->StageBoundRecord.TemporaryBytesVerified),
                boolean(result->StageBoundRecord.RenameAttempted), boolean(result->StageBoundRecord.RenameSucceeded),
                boolean(result->StageBoundRecord.PublishedBytesVerified), boolean(result->StageBoundRecord.Pinned),
                boolean(result->StageBoundRecord.FinalVerificationAttempted), boolean(result->StageBoundRecord.FinalVerificationSucceeded),
                boolean(result->StageBoundRecord.TemporaryResidualPossible), boolean(result->StageBoundRecord.PublicationUncertain),
                boolean(result->Installation.Attempted), boolean(result->Installation.RenameSucceeded),
                boolean(result->Installation.DestinationBytesVerified),
                boolean(result->Installation.DestinationFinalContentVerified),
                boolean(result->Installation.FinalVerificationAttempted),
                boolean(result->Installation.FinalVerificationSucceeded),
                boolean(result->Installation.MutationPossible), boolean(result->Installation.OutcomeUncertain),
                boolean(result->PostStageScopeScanAttempted), boolean(result->PostStageScopeScanMatched),
                boolean(result->PreInstallScopeScanAttempted), boolean(result->PreInstallScopeScanMatched),
                boolean(result->FinalNamesAndChainsVerificationAttempted),
                boolean(result->FinalNamesAndChainsVerificationSucceeded), boolean(result->NativeHandlesReleased),
                boolean(result->JournalTemporaryResidualArtifactPossible));
            if (length <= 0 || static_cast<std::size_t>(length) >= buffer.size())
                return false;
        }

        if (length <= 0 || static_cast<std::size_t>(length) >= buffer.size())
            return false;
        return WriteGuardedCreationReportOnce(
            output, buffer.data(), static_cast<std::streamsize>(length));
    }
}
