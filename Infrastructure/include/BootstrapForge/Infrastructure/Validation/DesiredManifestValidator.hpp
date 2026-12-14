#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace BootstrapForge::Infrastructure::Validation
{
    struct DesiredManifestValidationLimits final
    {
        std::uint64_t MaxManifestBytes = 64ull * 1024 * 1024;
        std::uint32_t MaxResourcesAndRelationships = 16'384;
        std::uint32_t MaxPathBytes = 4'096;
        std::uint64_t MaxFileContentBytes = 48ull * 1024 * 1024;
        std::uint64_t MaxTotalContentBytes = 256ull * 1024 * 1024;
        std::uint32_t MaxNestingDepth = 16;
        std::uint32_t MaxStructuralEvents = 262'144;
        std::uint32_t MaxDiagnostics = 32;
    };

    class DesiredManifestValidator final
    {
    public:
        DesiredManifestValidator() = default;

        // Validates caller-owned, already available bytes without copying the
        // complete JSON input. The caller owns any file-opening guarantees.
        [[nodiscard]] Application::Manifest::DesiredManifestValidationResult
        ValidateBytes(
            std::string_view utf8Json,
            const DesiredManifestValidationLimits& limits = {}) const;

        // Reads one existing regular manifest from an absolute local fixed
        // Windows volume, refusing reparse traversal and recovery artifacts.
        // This adapter is unsupported on platforms without equivalent checks.
        [[nodiscard]] Application::Manifest::DesiredManifestValidationResult
        ValidateFile(
            const std::filesystem::path& manifestPath,
            const DesiredManifestValidationLimits& limits = {}) const;

    private:
        // Own the concrete implementation so the exposed identity fields are
        // always BLAKE3 and cannot be changed by an injected hasher.
        Cryptography::Hashing::Blake3Hasher m_hasher;
    };
}
