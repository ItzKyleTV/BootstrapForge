#pragma once

#include <BootstrapForge/Infrastructure/Generation/LiveExactDirectoryCreationBinding.hpp>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    struct LiveExactDirectoryCreationBindingTestHooks final
    {
        void (*AfterFreshScanBeforeNativeBinding)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
        void (*AfterFirstAbsenceProbeBeforeFinalCheck)(
            const std::filesystem::path& workspaceRoot,
            void* context) = nullptr;
    };

    // Private fixture seam. Hooks run only at actual scan/native boundaries and
    // can mutate isolated fixtures; they cannot replace C1/C2 or native facts.
    class LiveExactDirectoryCreationBindingTestAccess final
    {
    public:
        [[nodiscard]] static LiveExactDirectoryCreationBindingResult Prepare(
            const LiveExactDirectoryCreationBindingPreparer& preparer,
            const Application::Manifest::DesiredManifestValidationResult& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const std::filesystem::path& workspaceRoot,
            std::string_view selectedRelativePath,
            const LiveExactDirectoryCreationBindingLimits& limits,
            const LiveExactDirectoryCreationBindingTestHooks& hooks,
            void* context = nullptr);
    };
}
