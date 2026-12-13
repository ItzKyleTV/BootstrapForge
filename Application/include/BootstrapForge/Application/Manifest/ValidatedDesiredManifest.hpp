#pragma once

#include <BootstrapForge/Application/Manifest/ManifestResourceKind.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace BootstrapForge::Infrastructure::Validation
{
    class DesiredManifestValidator;
}

namespace BootstrapForge::Application::Manifest
{
    inline constexpr std::string_view DesiredManifestValidationPolicyVersion =
        "bf-desired-manifest-v1";

    // Immutable evidence of the caller-selected validator bounds that
    // produced a Ready manifest. This keeps Application independent of the
    // Infrastructure validator's limits type.
    struct DesiredManifestValidationPolicy final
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

    struct DesiredManifestResource final
    {
        std::string Id;
        std::string Path;
        ManifestResourceKind Kind = ManifestResourceKind::Directory;
        std::optional<std::string> Content;
        std::optional<Domain::Types::Hash> RawContentHash;
    };

    struct DesiredManifestRelationship final
    {
        std::string Id;
        std::string Source;
        std::string Target;
    };

    class ValidatedDesiredManifest final
    {
    public:
        ValidatedDesiredManifest(const ValidatedDesiredManifest&) = delete;
        ValidatedDesiredManifest& operator=(const ValidatedDesiredManifest&) = delete;

        ValidatedDesiredManifest(ValidatedDesiredManifest&& other) noexcept
            : m_version(std::exchange(other.m_version, 0)),
              m_hasExplicitLogicalRoot(std::exchange(other.m_hasExplicitLogicalRoot, false)),
              m_isExplicitEmptyIntent(std::exchange(other.m_isExplicitEmptyIntent, false)),
              m_rawManifestHash(std::exchange(other.m_rawManifestHash, Domain::Types::Hash{})),
              m_resources(std::move(other.m_resources)),
              m_relationships(std::move(other.m_relationships)),
              m_desiredContentBytesRetained(std::exchange(other.m_desiredContentBytesRetained, 0)),
              m_appliedPolicy(std::exchange(other.m_appliedPolicy, {})),
              m_valid(std::exchange(other.m_valid, false))
        {
        }

        ValidatedDesiredManifest& operator=(ValidatedDesiredManifest&& other) noexcept
        {
            if (this != &other)
            {
                m_version = std::exchange(other.m_version, 0);
                m_hasExplicitLogicalRoot = std::exchange(other.m_hasExplicitLogicalRoot, false);
                m_isExplicitEmptyIntent = std::exchange(other.m_isExplicitEmptyIntent, false);
                m_rawManifestHash = std::exchange(other.m_rawManifestHash, Domain::Types::Hash{});
                m_resources = std::move(other.m_resources);
                m_relationships = std::move(other.m_relationships);
                m_desiredContentBytesRetained = std::exchange(other.m_desiredContentBytesRetained, 0);
                m_appliedPolicy = std::exchange(other.m_appliedPolicy, {});
                m_valid = std::exchange(other.m_valid, false);
            }
            return *this;
        }

        [[nodiscard]] bool IsValid() const noexcept { return m_valid; }
        [[nodiscard]] std::uint32_t Version() const noexcept { return m_version; }
        [[nodiscard]] bool HasExplicitLogicalRoot() const noexcept { return m_hasExplicitLogicalRoot; }
        [[nodiscard]] bool IsExplicitEmptyIntent() const noexcept { return m_isExplicitEmptyIntent; }
        [[nodiscard]] const Domain::Types::Hash& RawManifestHash() const noexcept { return m_rawManifestHash; }
        [[nodiscard]] const std::vector<DesiredManifestResource>& Resources() const noexcept { return m_resources; }
        [[nodiscard]] const std::vector<DesiredManifestRelationship>& Relationships() const noexcept { return m_relationships; }
        [[nodiscard]] std::uint64_t DesiredContentBytesRetained() const noexcept { return m_desiredContentBytesRetained; }
        [[nodiscard]] const DesiredManifestValidationPolicy& AppliedPolicy() const noexcept
        { return m_appliedPolicy; }

    private:
        friend class Infrastructure::Validation::DesiredManifestValidator;

        ValidatedDesiredManifest(
            std::uint32_t version,
            bool hasExplicitLogicalRoot,
            bool isExplicitEmptyIntent,
            Domain::Types::Hash rawManifestHash,
            std::vector<DesiredManifestResource> resources,
            std::vector<DesiredManifestRelationship> relationships,
            std::uint64_t desiredContentBytesRetained,
            DesiredManifestValidationPolicy appliedPolicy)
            : m_version(version),
              m_hasExplicitLogicalRoot(hasExplicitLogicalRoot),
              m_isExplicitEmptyIntent(isExplicitEmptyIntent),
              m_rawManifestHash(rawManifestHash),
              m_resources(std::move(resources)),
              m_relationships(std::move(relationships)),
              m_desiredContentBytesRetained(desiredContentBytesRetained),
              m_appliedPolicy(appliedPolicy)
        {
        }

        std::uint32_t m_version = 1;
        bool m_hasExplicitLogicalRoot = false;
        bool m_isExplicitEmptyIntent = false;
        Domain::Types::Hash m_rawManifestHash;
        std::vector<DesiredManifestResource> m_resources;
        std::vector<DesiredManifestRelationship> m_relationships;
        std::uint64_t m_desiredContentBytesRetained = 0;
        DesiredManifestValidationPolicy m_appliedPolicy;
        bool m_valid = true;
    };

    enum class DesiredManifestValidationStatus
    {
        Ready,
        Blocked,
        Incomplete,
        Unsupported
    };

    enum class DesiredManifestDiagnosticCode
    {
        InvalidLimits,
        InputTooLarge,
        InputUnavailable,
        UnsafeInputPath,
        UnsupportedPlatform,
        UnstableInput,
        InvalidJson,
        DuplicateJsonKey,
        InvalidSchema,
        MissingField,
        UnsupportedVersion,
        StructuralLimitExceeded,
        ResourceLimitExceeded,
        NestingLimitExceeded,
        InvalidIdentifier,
        DuplicateIdentifier,
        InvalidPath,
        ReservedPath,
        DuplicatePath,
        PathConflict,
        ContentLimitExceeded,
        UnsupportedKind,
        UnsupportedRelationship,
        UnknownRelationshipEndpoint
    };

    struct DesiredManifestDiagnostic final
    {
        DesiredManifestDiagnosticCode Code = DesiredManifestDiagnosticCode::InvalidJson;
        std::string Path;
        std::string Message;
    };

    struct DesiredManifestValidationMetrics final
    {
        // ValidateBytes observes caller-owned bytes; ValidateFile additionally
        // reports the exact number actually read from its verified file handle.
        std::uint64_t InputBytesValidated = 0;
        std::uint64_t InputBytesRead = 0;
        std::uint64_t DesiredContentBytesRetained = 0;
        std::uint32_t ResourceDeclarations = 0;
        std::uint32_t RelationshipDeclarations = 0;
        std::uint32_t StructuralEvents = 0;
        std::uint32_t DiagnosticsOmitted = 0;
    };

    class DesiredManifestValidationResult final
    {
    public:
        // A result can be rewrapped by downstream orchestration, but a valid
        // Desired value can only originate from DesiredManifestValidator.
        DesiredManifestValidationResult(
            DesiredManifestValidationStatus status,
            std::optional<ValidatedDesiredManifest> desired,
            DesiredManifestValidationMetrics metrics,
            std::vector<DesiredManifestDiagnostic> diagnostics)
            : m_status(status),
              m_desired(std::move(desired)),
              m_metrics(metrics),
              m_diagnostics(std::move(diagnostics))
        {
        }

        [[nodiscard]] DesiredManifestValidationStatus Status() const noexcept
        {
            if (m_status == DesiredManifestValidationStatus::Ready &&
                (!m_desired.has_value() || !m_desired->IsValid()))
            {
                return DesiredManifestValidationStatus::Blocked;
            }
            return m_status;
        }
        [[nodiscard]] const ValidatedDesiredManifest* Desired() const noexcept
        {
            return m_status == DesiredManifestValidationStatus::Ready &&
                m_desired.has_value() && m_desired->IsValid() ? &*m_desired : nullptr;
        }
        [[nodiscard]] const DesiredManifestValidationMetrics& Metrics() const noexcept { return m_metrics; }
        [[nodiscard]] const std::vector<DesiredManifestDiagnostic>& Diagnostics() const noexcept { return m_diagnostics; }

    private:
        friend class Infrastructure::Validation::DesiredManifestValidator;

        DesiredManifestValidationStatus m_status = DesiredManifestValidationStatus::Blocked;
        std::optional<ValidatedDesiredManifest> m_desired;
        DesiredManifestValidationMetrics m_metrics;
        std::vector<DesiredManifestDiagnostic> m_diagnostics;
    };
}
