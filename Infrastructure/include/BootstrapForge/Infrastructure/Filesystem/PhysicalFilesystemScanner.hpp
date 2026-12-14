#pragma once

#include <BootstrapForge/Contracts/Filesystem/IFilesystemScanner.hpp>

#include <BootstrapForge/Domain/Models/ArchitectureModel.hpp>
#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Filesystem
{
    class PhysicalFilesystemScanner final
        : public Contracts::Filesystem::IFilesystemScanner
    {
    public:

        [[nodiscard]]
        Domain::Models::ArchitectureModel Scan(
            const std::filesystem::path& root) const override;

        // Read-only, bounded observation API. The legacy Scan() contract is
        // retained for existing callers; only Complete results from this API
        // describe a complete observation within its documented scope.
        [[nodiscard]]
        PhysicalFilesystemSnapshot ScanDetailed(
            const std::filesystem::path& root,
            const PhysicalSnapshotLimits& limits = {}) const;

        [[nodiscard]]
        static constexpr std::string_view PolicyVersion() noexcept
        {
            return PhysicalSnapshotPolicyVersion;
        }

        [[nodiscard]]
        static bool AreLimitsValid(const PhysicalSnapshotLimits& limits) noexcept;

    private:

        [[nodiscard]]
        static std::optional<Domain::Models::ResourceKind>
            ToResourceKind(
                const std::filesystem::directory_entry& entry);

        [[nodiscard]]
        static std::filesystem::path
            RelationshipStore(
                const std::filesystem::path& root);

        [[nodiscard]]
        static Domain::Models::ArchitectureModel
            LoadRelationships(
                const std::filesystem::path& root,
                std::vector<Domain::Models::Resource> resources);
    };

} // namespace BootstrapForge::Infrastructure::Filesystem
