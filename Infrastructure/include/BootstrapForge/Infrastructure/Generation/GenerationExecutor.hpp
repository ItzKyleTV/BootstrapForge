#pragma once

#include <BootstrapForge/Application/Generation/GenerationPlan.hpp>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation
{
    enum class CollisionDecision
    {
        Replace,
        Skip,
        Stop
    };

    enum class FailureDecision
    {
        Retry,
        Skip,
        Stop
    };

    enum class RemovalDecision
    {
        Delete,
        Skip,
        Stop
    };

    struct GenerationStepResult
    {
        std::filesystem::path RelativePath;
        bool Succeeded = false;
        bool Skipped = false;
        std::string Detail;
        std::string DiagnosticCode;
        bool Changed = false;
    };

    struct GenerationExecutionReport
    {
        std::vector<GenerationStepResult> Steps;
        bool Stopped = false;
    };

    enum class GenerationPreviewAction
    {
        CreateDirectoryAction,
        ReuseDirectory,
        CreateFileAction,
        ReplaceFileAction,
        EditFileAction,
        RemoveFile,
        Conflict
    };

    // Stable destination classification for read-only plan inspection. This is
    // intentionally separate from localized/detail diagnostic text so callers
    // can make deterministic decisions and fingerprints.
    enum class GenerationDestinationState
    {
        NotApplicable,
        Missing,
        EmptyFile,
        NonemptyFile,
        ExistingDirectory,
        Unreadable,
        InvalidEntry,
        ProhibitedEntry
    };

    struct GenerationEditMatch
    {
        Application::Generation::GenerationEditKind Kind =
            Application::Generation::GenerationEditKind::Replace;
        std::size_t DeclarationIndex = 0;
        std::size_t MatchCount = 0;
        std::vector<std::size_t> MatchedByteOffsets;
        bool Evaluated = false;
        bool Applied = false;
        Architecture::Parsing::SourceSpan Span;
    };

    struct GenerationPreviewEntry
    {
        std::filesystem::path RelativePath;
        GenerationPreviewAction Action = GenerationPreviewAction::Conflict;
        GenerationDestinationState DestinationState =
            GenerationDestinationState::InvalidEntry;
        std::optional<std::string> ExistingContent;
        std::optional<std::string> ProposedContent;
        std::vector<GenerationEditMatch> EditMatches;
        std::string Detail;
        std::string DiagnosticCode;
        std::optional<std::string> ExpectedSourceFingerprint;
        std::optional<std::string> ObservedSourceFingerprint;
    };

    struct GenerationPreviewReport
    {
        std::vector<GenerationPreviewEntry> Entries;
        bool WorkspaceValid = false;

        [[nodiscard]]
        bool HasConflicts() const noexcept;

        [[nodiscard]]
        bool RequiresApproval() const noexcept;
    };

    enum class GenerationEditPreparationErrorCode
    {
        EmptyBatch,
        InvalidWorkspace,
        BlockedPreview,
        EntryCountMismatch,
        UnsupportedOperation,
        EntryPathMismatch,
        EntryActionMismatch,
        InvalidRelativePath,
        SnapshotUnavailable,
        SourcePreconditionMismatch,
        DuplicateDestination,
        SnapshotByteLimitExceeded,
        EditContentMismatch
    };

    struct GenerationPreparedEditSnapshot
    {
        std::filesystem::path RelativePath;
        std::string OriginalContent;
        std::string ProposedContent;
        std::string OriginalBlake3;
        std::string ProposedBlake3;
    };

    struct GenerationEditPreparationFailure
    {
        GenerationEditPreparationErrorCode Code =
            GenerationEditPreparationErrorCode::EmptyBatch;
        std::optional<std::size_t> EntryIndex;
        std::filesystem::path RelativePath;
        std::string Message;
    };

    // Read-only owned snapshots derived from a caller-provided plan and its
    // already obtained preview. Readiness is an observation only: it grants no
    // approval, freshness lock, or atomic execution guarantee.
    struct GenerationEditBatchPreparation
    {
        bool Ready = false;
        std::size_t SnapshotByteLimit = 0;
        std::size_t RetainedSnapshotBytes = 0;
        std::vector<GenerationPreparedEditSnapshot> Files;
        std::optional<GenerationEditPreparationFailure> Failure;
    };

    enum class GenerationEditBatchStepStatus
    {
        NotExecuted,
        Completed,
        Failed
    };

    struct GenerationEditBatchStepResult
    {
        std::filesystem::path RelativePath;
        GenerationEditBatchStepStatus Status =
            GenerationEditBatchStepStatus::NotExecuted;
        std::string DiagnosticCode;
        std::string Detail;
        bool Changed = false;
    };

    struct GenerationEditBatchExecutionReport
    {
        bool Completed = false;
        bool Stopped = false;
        bool WorkspaceChanged = false;
        bool Partial = false;
        std::string DiagnosticCode;
        std::string Detail;
        std::optional<GenerationEditPreparationFailure> PreparationFailure;
        std::vector<GenerationEditBatchStepResult> Steps;
    };

    class GenerationExecutor final
    {
    public:

        using CollisionHandler = std::function<CollisionDecision(
            const std::filesystem::path&,
            const std::string&,
            const std::string&)>;

        using FailureHandler = std::function<FailureDecision(
            const std::filesystem::path&,
            const std::string&)>;

        using RemovalHandler = std::function<RemovalDecision(
            const std::filesystem::path&,
            const std::string&)>;

        using EditBatchAuthorizationHandler = std::function<bool(
            const std::filesystem::path&,
            const std::vector<GenerationPreparedEditSnapshot>&)>;

        // Optional trusted reader for existing edits only. No pathname-based
        // source read fallback is allowed when the reader is supplied.
        using ExistingEditReader = std::function<bool(const std::filesystem::path&,
            std::string&, std::string&)>;

        [[nodiscard]]
        GenerationPreviewReport Preview(
            const Application::Generation::GenerationPlan& plan,
            const std::filesystem::path& workspaceRoot,
            const ExistingEditReader& reader = {},
            std::optional<std::size_t> maxCandidateBytes = std::nullopt) const;

        [[nodiscard]]
        GenerationEditBatchPreparation PrepareEditBatch(
            const Application::Generation::GenerationPlan& plan,
            const GenerationPreviewReport& preview,
            std::size_t maxRetainedSnapshotBytes) const;

        // Applies only existing-file edit batches. It re-prepares the supplied
        // plan/preview internally, obtains explicit batch and per-file approval,
        // and revalidates all sources before the first write. Multi-file writes
        // can still partially complete if a later guarded replacement fails.
        [[nodiscard]]
        GenerationEditBatchExecutionReport ExecuteEditBatch(
            const Application::Generation::GenerationPlan& plan,
            const GenerationPreviewReport& preview,
            const std::filesystem::path& workspaceRoot,
            std::size_t maxRetainedSnapshotBytes,
            const EditBatchAuthorizationHandler& authorizeBatch,
            const CollisionHandler& authorizeEdit) const;

        [[nodiscard]]
        GenerationExecutionReport Execute(
            const Application::Generation::GenerationPlan& plan,
            const std::filesystem::path& workspaceRoot,
            const CollisionHandler& onCollision,
            const FailureHandler& onFailure,
            const RemovalHandler& onRemoval = {},
            const GenerationPreviewReport* validatedPreview = nullptr) const;
    };
}
