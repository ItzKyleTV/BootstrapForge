#pragma once

#include <BootstrapForge/Domain/Models/ArchitectureModel.hpp>
#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace BootstrapForge::Infrastructure::Filesystem
{
    inline constexpr std::string_view PhysicalSnapshotPolicyVersion =
        "bf-win-physical-scan-v1";
    inline constexpr std::string_view PhysicalSnapshotExplicitScopePolicyVersion =
        "bf-win-physical-scan-v1-explicit-scope";
    inline constexpr std::size_t PhysicalSnapshotMaxExplicitScopeExclusions = 128;

    enum class PhysicalSnapshotStatus
    {
        Complete,
        Incomplete,
        Blocked,
        UnsupportedPlatform
    };

    enum class PhysicalSnapshotDiagnosticCode
    {
        InvalidLimits,
        InvalidRoot,
        RootUnavailable,
        UnsupportedVolume,
        UnsafePath,
        ReparsePointExcluded,
        EntryLimitExceeded,
        DepthLimitExceeded,
        PathLimitExceeded,
        FileLimitExceeded,
        AggregateLimitExceeded,
        EnumerationFailed,
        ReadFailed,
        UnsupportedEntryKind,
        DuplicateNormalizedPath,
        DuplicatePhysicalIdentity,
        AmbiguousHardLink,
        ProtectedArtifactAlias,
        IdentityChanged,
        ProtectedScopeUnverifiable,
        AllocationFailure,
        ScopeExclusionNotFound
    };

    struct PhysicalSnapshotLimits final
    {
        // These are hard maxima as well as defaults. Callers may lower them,
        // but cannot use this API to request an unbounded observation.
        std::size_t MaxEntries = 16'384;
        std::size_t MaxDepth = 256;
        std::size_t MaxPathBytes = 4'096;
        std::uint64_t MaxFileBytes = 48ull * 1024 * 1024;
        std::uint64_t MaxAggregateBytes = 256ull * 1024 * 1024;
        std::size_t MaxDiagnostics = 128;
        // Exact existing relative paths excluded from this read-only scan.
        // Paths use canonical ASCII components separated by '/'.
        std::vector<std::string> ExplicitScopeExclusions;

        bool operator==(const PhysicalSnapshotLimits&) const = default;
    };

    [[nodiscard]]
    inline constexpr std::string_view PhysicalSnapshotPolicyVersionFor(
        const PhysicalSnapshotLimits& limits) noexcept
    {
        return limits.ExplicitScopeExclusions.empty()
            ? PhysicalSnapshotPolicyVersion
            : PhysicalSnapshotExplicitScopePolicyVersion;
    }

    struct PhysicalSnapshotRootIdentity final
    {
        std::string Version = "bf-win-root-v1";
        std::string CanonicalPath;
        std::string PhysicalId;
    };

    struct PhysicalSnapshotEvidence final
    {
        // Normalized workspace-relative UTF-8 path, using '/' separators.
        std::string RelativePath;
        Domain::Models::ResourceKind Kind =
            Domain::Models::ResourceKind::File;
        std::uint64_t RawSizeBytes = 0;
        // Present only for regular files. This is a raw-byte digest and is
        // deliberately separate from the logical ResourceId.
        std::optional<Domain::Types::Hash> RawBlake3;
        // Opaque, versioned volume/file identity; not a logical resource ID.
        std::string PhysicalId;
    };

    enum class PhysicalSnapshotExcludedKind
    {
        File,
        Directory,
        ReparsePoint,
        Other
    };

    enum class PhysicalSnapshotExclusionReason
    {
        VersionControl,
        InternalMetadata,
        RecoveryArtifact,
        ReparsePoint,
        ConfiguredScope
    };

    struct PhysicalSnapshotExcludedEvidence final
    {
        // A safe normalized relative path. If this is a directory, the path
        // and its descendants are outside the observation scope.
        std::string RelativePath;
        PhysicalSnapshotExcludedKind Kind = PhysicalSnapshotExcludedKind::Other;
        PhysicalSnapshotExclusionReason Reason =
            PhysicalSnapshotExclusionReason::InternalMetadata;
    };

    struct PhysicalSnapshotDiagnostic final
    {
        PhysicalSnapshotDiagnosticCode Code =
            PhysicalSnapshotDiagnosticCode::EnumerationFailed;
        // Empty when no safe relative locator is available.
        std::string RelativePath;
    };

    struct PhysicalSnapshotMetrics final
    {
        // Includes entries inspected in the workspace and the protected
        // journal metadata-only pass. Excluded entries count toward limits.
        std::size_t EntriesVisited = 0;
        std::size_t EntriesExcluded = 0;
        std::size_t ProtectedMetadataEntriesInspected = 0;
        std::size_t DirectoriesRevalidated = 0;
        std::size_t FilesRead = 0;
        std::uint64_t BytesRead = 0;
        std::uint64_t BytesRetained = 0;
        std::size_t DiagnosticsOmitted = 0;
        std::size_t ScopeExclusionsNotFound = 0;
    };

    struct PhysicalFilesystemSnapshot final
    {
        PhysicalSnapshotStatus Status = PhysicalSnapshotStatus::Blocked;
        // The scanner records the exact bounded policy requested for this
        // observation. This is descriptive evidence, not an unforgeable seal.
        std::string ScanPolicyVersion{ PhysicalSnapshotPolicyVersion };
        PhysicalSnapshotLimits AppliedLimits;
        Domain::Models::ArchitectureModel Model;
        PhysicalSnapshotRootIdentity Root;
        std::vector<PhysicalSnapshotEvidence> Evidence;
        // Bounded path/kind evidence for excluded scope roots. A future
        // reconciler must treat a requested path below an excluded directory
        // as unknown, never as an observed absence.
        std::vector<PhysicalSnapshotExcludedEvidence> ExcludedEvidence;
        std::vector<PhysicalSnapshotDiagnostic> Diagnostics;
        PhysicalSnapshotMetrics Metrics;

        // Relationships are intentionally outside this physical-only scan
        // scope; an empty model relationship list is not an observation that
        // the workspace has no relationships.
        bool RelationshipsOutOfScope = true;
    };
}
