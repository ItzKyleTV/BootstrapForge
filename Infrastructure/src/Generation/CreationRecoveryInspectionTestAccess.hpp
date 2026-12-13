#pragma once

#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    struct CreationRecoveryInspectionTestHooks final
    {
        // Runs after initial record/object observations and immediately before
        // final revalidation. It may mutate only the isolated fixture; it
        // cannot provide or replace any evidence used by the inspector.
        void (*AfterInitialObservationsBeforeFinalVerification)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
    };

    class CreationRecoveryInspectionTestAccess final
    {
    public:
        [[nodiscard]] static CreationRecoveryInspectionResult Inspect(
            const RecoveryJournalStore& store,
            const std::filesystem::path& workspaceRoot,
            std::uint64_t operationId,
            const CreationRecoveryInspectionLimits& limits,
            const CreationRecoveryInspectionTestHooks& hooks,
            void* context = nullptr);
    };
}
