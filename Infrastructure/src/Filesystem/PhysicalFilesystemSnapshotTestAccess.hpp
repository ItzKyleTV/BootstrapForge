#pragma once

#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>

#include <cstdint>
#include <filesystem>

// Internal test-only access. This header lives under Infrastructure/src and is
// included only by the focused snapshot test target; the public scanner API is
// unchanged.
namespace BootstrapForge::Infrastructure::Filesystem::Detail
{
    struct PhysicalSnapshotTestHooks final
    {
        // Return false to deterministically stop after a successful read chunk.
        bool (*AfterReadChunk)(
            const std::filesystem::path& file,
            std::uint64_t cumulativeBytes,
            void* context) = nullptr;

        // Runs after all file reads and before final directory/file revalidation.
        void (*BeforeFinalValidation)(
            const std::filesystem::path& root,
            void* context) = nullptr;
    };

    PhysicalFilesystemSnapshot ScanDetailedWithTestHooks(
        const std::filesystem::path& root,
        const PhysicalSnapshotLimits& limits,
        const PhysicalSnapshotTestHooks& hooks,
        void* context);
}
