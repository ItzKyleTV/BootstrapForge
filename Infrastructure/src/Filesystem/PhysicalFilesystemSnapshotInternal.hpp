#pragma once

#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>

#include <filesystem>
#include <span>
#include <string_view>

namespace BootstrapForge::Infrastructure::Filesystem::Detail
{
    struct PinnedDirectoryView final
    {
        // Normalized workspace-relative UTF-8 path; empty denotes the root.
        std::string_view RelativePath;
        void* Handle = nullptr;
        bool AllowsConcurrentWrite = false;
    };

    // Private continuation support for a live creation session. The supplied
    // file and directory handles must be the same in-call pins. The scanner
    // still enumerates and opens the stage entry and verifies the exact object.
    // Read/write sharing is permitted only for the verified writable target
    // parent and conventional journal directory; no delete sharing or caller
    // selectable skip list is introduced.
    [[nodiscard]] PhysicalFilesystemSnapshot ScanDetailedWithPinnedStageArtifact(
        const std::filesystem::path& root,
        const PhysicalSnapshotLimits& limits,
        std::wstring_view relativePath,
        void* pinnedFileHandle,
        std::span<const PinnedDirectoryView> pinnedDirectories);
}
