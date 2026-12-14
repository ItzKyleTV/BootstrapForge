#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <BootstrapForge/Domain/Models/Resource.hpp>
#include <BootstrapForge/Domain/Models/ResourceKind.hpp>
#include <BootstrapForge/Domain/Types/Name.hpp>
#include <BootstrapForge/Domain/Types/Path.hpp>
#include <BootstrapForge/Domain/Types/ResourceId.hpp>
#include <BootstrapForge/Domain/Values/FileContent.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace BootstrapForge::Infrastructure::Reconciliation
{
    struct ReconciliationPreviewAccess final
    {
        static ReconciliationPreviewStatus& Status(ReconciliationPreview& result) noexcept { return result.m_status; }
        static std::vector<ReconciliationPreviewEntry>& Entries(ReconciliationPreview& result) noexcept { return result.m_entries; }
        static std::vector<ReconciliationPreviewExclusion>& Exclusions(ReconciliationPreview& result) noexcept { return result.m_exclusions; }
        static std::vector<ReconciliationPreviewDiagnostic>& Diagnostics(ReconciliationPreview& result) noexcept { return result.m_diagnostics; }
        static ReconciliationPreviewMetrics& Metrics(ReconciliationPreview& result) noexcept { return result.m_metrics; }
        static std::optional<Domain::Types::Hash>& Fingerprint(ReconciliationPreview& result) noexcept { return result.m_semanticFingerprint; }
        static Filesystem::PhysicalSnapshotRootIdentity& Root(ReconciliationPreview& result) noexcept { return result.m_rootIdentity; }
        static std::string& ScanPolicy(ReconciliationPreview& result) noexcept { return result.m_scanPolicyVersion; }
        static Filesystem::PhysicalSnapshotLimits& ScanLimits(ReconciliationPreview& result) noexcept { return result.m_appliedScanLimits; }
        static ReconciliationPreviewLimits& PreviewLimits(ReconciliationPreview& result) noexcept { return result.m_appliedPreviewLimits; }
    };

    namespace
    {
        using Application::Manifest::DesiredManifestResource;
        using Application::Manifest::DesiredManifestValidationStatus;
        using Application::Manifest::ManifestResourceKind;
        using Domain::Models::Resource;
        using Domain::Models::ResourceKind;
        using Domain::Types::Hash;
        using Filesystem::PhysicalFilesystemSnapshot;
        using Filesystem::PhysicalSnapshotEvidence;
        using Filesystem::PhysicalSnapshotExcludedEvidence;

        constexpr std::size_t HardMaxSourceEntries = 16'384;
        constexpr std::size_t HardMaxPreviewEntries = 32'768;
        constexpr std::size_t HardMaxExcludedEntries = 16'384;
        constexpr std::size_t HardMaxPathBytes = 4'096;
        constexpr std::size_t HardMaxPathPayloadBytes = 16 * 1024 * 1024;
        constexpr std::size_t HardMaxRetainedTextBytes = 32 * 1024 * 1024;
        constexpr std::size_t HardMaxFingerprintBytes = 32 * 1024 * 1024;
        constexpr std::size_t HardMaxDiagnostics = 32;
        constexpr std::uint64_t HardMaxFileBytes = 48ull * 1024 * 1024;
        constexpr std::uint64_t HardMaxTotalBytes = 256ull * 1024 * 1024;
        constexpr std::string_view PhysicalIdPrefix = "bf-win-fileid-v1:";
        constexpr std::string_view ScopeVersion = "bf-physical-scope-v1";

        template<typename T>
        bool AddWithin(T current, T addition, T maximum) noexcept
        {
            return current <= maximum && addition <= maximum - current;
        }

        std::size_t RelativePathDepth(std::string_view path) noexcept
        {
            if (path.empty()) return 0;
            return 1 + static_cast<std::size_t>(std::count(path.begin(), path.end(), '/'));
        }

        bool LimitsAreValid(const ReconciliationPreviewLimits& limits) noexcept
        {
            return limits.MaxEntries > 0 && limits.MaxEntries <= HardMaxPreviewEntries &&
                limits.MaxExcludedEntries <= HardMaxExcludedEntries &&
                limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
                limits.MaxTotalPathBytes > 0 && limits.MaxTotalPathBytes <= HardMaxPathPayloadBytes &&
                limits.MaxRetainedTextBytes > 0 && limits.MaxRetainedTextBytes <= HardMaxRetainedTextBytes &&
                limits.MaxFingerprintBytes > 0 && limits.MaxFingerprintBytes <= HardMaxFingerprintBytes &&
                limits.MaxDiagnostics <= HardMaxDiagnostics;
        }

        void CountOmitted(ReconciliationPreviewMetrics& metrics) noexcept
        {
            if (metrics.DiagnosticsOmitted != (std::numeric_limits<std::size_t>::max)())
                ++metrics.DiagnosticsOmitted;
        }

        void AddDiagnostic(
            ReconciliationPreview& result,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreviewDiagnosticCode code,
            std::string_view path = {}) noexcept
        {
            auto& metrics = ReconciliationPreviewAccess::Metrics(result);
            auto& diagnostics = ReconciliationPreviewAccess::Diagnostics(result);
            if (diagnostics.size() >= std::min(limits.MaxDiagnostics, HardMaxDiagnostics))
            {
                CountOmitted(metrics);
                return;
            }
            try
            {
                const std::size_t maximumPath = std::min(limits.MaxPathBytes, HardMaxPathBytes);
                const std::size_t maximumText = std::min(
                    limits.MaxRetainedTextBytes, HardMaxRetainedTextBytes);
                if (path.size() > maximumPath ||
                    !AddWithin(metrics.RetainedTextBytes, path.size(), maximumText))
                {
                    CountOmitted(metrics);
                    return;
                }
                ReconciliationPreviewDiagnostic diagnostic;
                diagnostic.Code = code;
                diagnostic.RelativePath.assign(path);
                diagnostics.push_back(std::move(diagnostic));
                metrics.RetainedTextBytes += path.size();
            }
            catch (...)
            {
                CountOmitted(metrics);
            }
        }

        void SetFailure(
            ReconciliationPreview& result,
            ReconciliationPreviewStatus status,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreviewDiagnosticCode code,
            std::string_view path = {}) noexcept
        {
            // Structural contradictions take precedence over softer status
            // labels so a conflict can never be reported as merely incomplete.
            if (status == ReconciliationPreviewStatus::Blocked ||
                result.Status() == ReconciliationPreviewStatus::Ready)
            {
                ReconciliationPreviewAccess::Status(result) = status;
            }
            AddDiagnostic(result, limits, code, path);
        }

        std::string FoldAscii(std::string_view value)
        {
            std::string folded(value);
            for (char& character : folded)
            {
                if (character >= 'A' && character <= 'Z')
                    character = static_cast<char>(character - 'A' + 'a');
            }
            return folded;
        }

        bool IsValidUtf8(std::string_view value, bool rejectControls) noexcept
        {
            std::size_t index = 0;
            while (index < value.size())
            {
                const auto first = static_cast<unsigned char>(value[index]);
                std::uint32_t scalar = 0;
                std::size_t count = 0;
                if (first <= 0x7f)
                {
                    scalar = first;
                    count = 1;
                }
                else if (first >= 0xc2 && first <= 0xdf)
                {
                    scalar = first & 0x1f;
                    count = 2;
                }
                else if (first >= 0xe0 && first <= 0xef)
                {
                    scalar = first & 0x0f;
                    count = 3;
                }
                else if (first >= 0xf0 && first <= 0xf4)
                {
                    scalar = first & 0x07;
                    count = 4;
                }
                else
                {
                    return false;
                }
                if (count > value.size() - index) return false;
                for (std::size_t part = 1; part < count; ++part)
                {
                    const auto continuation = static_cast<unsigned char>(value[index + part]);
                    if ((continuation & 0xc0) != 0x80) return false;
                    scalar = (scalar << 6) | (continuation & 0x3f);
                }
                if ((count == 2 && scalar < 0x80) || (count == 3 && scalar < 0x800) ||
                    (count == 4 && scalar < 0x10000) || scalar > 0x10ffff ||
                    (scalar >= 0xd800 && scalar <= 0xdfff))
                {
                    return false;
                }
                if (rejectControls && (scalar < 0x20 || (scalar >= 0x7f && scalar <= 0x9f)))
                    return false;
                index += count;
            }
            return true;
        }

        bool IsReservedDevice(std::string_view component)
        {
            const std::size_t dot = component.find('.');
            const std::string stem = FoldAscii(component.substr(0, dot));
            if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                stem == "conin$" || stem == "conout$" || stem == "clock$") return true;
            return stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem[3] >= '1' && stem[3] <= '9';
        }

        bool IsRecoveryComponent(std::string_view component)
        {
            const std::string folded = FoldAscii(component);
            if (folded.ends_with(".bfjournal")) return true;
            constexpr std::string_view prefix = ".bf-journal-stage-";
            if (!folded.starts_with(prefix) || !folded.ends_with(".tmp")) return false;
            const std::size_t stop = folded.size() - 4;
            const std::size_t split = folded.find('-', prefix.size());
            if (split == std::string::npos || split == prefix.size() || split + 1 >= stop)
                return false;
            for (std::size_t index = prefix.size(); index < stop; ++index)
            {
                if (index == split) continue;
                if (folded[index] < '0' || folded[index] > '9') return false;
            }
            return true;
        }

        bool IsReservedComponent(std::string_view component)
        {
            const std::string folded = FoldAscii(component);
            return folded == ".git" || folded == ".bootstrapforge" || IsRecoveryComponent(component);
        }

        struct PathResult final
        {
            bool Valid = false;
            bool NonAscii = false;
            bool Reserved = false;
            std::string Folded;
        };

        PathResult CheckPath(std::string_view path, std::size_t maximum, bool allowReserved)
        {
            PathResult result;
            if (path.empty() || path.size() > maximum || path.front() == '/' || path.back() == '/' ||
                path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos)
                return result;
            std::size_t start = 0;
            while (start < path.size())
            {
                const std::size_t slash = path.find('/', start);
                const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
                const std::string_view component = path.substr(start, stop - start);
                if (component.empty() || component.size() > 255 || component == "." || component == ".." ||
                    component.back() == '.' || component.back() == ' ' || IsReservedDevice(component))
                    return result;
                for (const unsigned char character : component)
                {
                    if (character >= 0x7f)
                    {
                        result.NonAscii = true;
                        return result;
                    }
                    if (character < 0x20 || character == '<' || character == '>' || character == '"' ||
                        character == '|' || character == '?' || character == '*' || character == '~')
                        return result;
                }
                if (!allowReserved && IsReservedComponent(component))
                {
                    result.Reserved = true;
                    return result;
                }
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            result.Valid = true;
            result.Folded = FoldAscii(path);
            return result;
        }

        bool IsPhysicalId(std::string_view value) noexcept
        {
            if (value.size() != PhysicalIdPrefix.size() + 49 ||
                !value.starts_with(PhysicalIdPrefix)) return false;
            const std::size_t colon = PhysicalIdPrefix.size() + 16;
            if (value[colon] != ':') return false;
            for (std::size_t index = PhysicalIdPrefix.size(); index < value.size(); ++index)
            {
                if (index == colon) continue;
                const char character = value[index];
                if (!((character >= '0' && character <= '9') ||
                    (character >= 'a' && character <= 'f'))) return false;
            }
            return true;
        }

        bool SamePhysicalVolume(std::string_view left, std::string_view right) noexcept
        {
            return IsPhysicalId(left) && IsPhysicalId(right) &&
                left.substr(PhysicalIdPrefix.size(), 16) ==
                    right.substr(PhysicalIdPrefix.size(), 16);
        }

        bool IsReservedRootComponent(std::string_view component)
        {
            if (IsReservedDevice(component)) return true;
            const std::size_t dot = component.find('.');
            const std::string stem = FoldAscii(component.substr(0, dot));
            if (stem.size() == 5 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem.substr(3) == "\xc2\xb9") return true;
            if (stem.size() == 5 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem.substr(3) == "\xc2\xb2") return true;
            if (stem.size() == 5 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem.substr(3) == "\xc2\xb3") return true;
            return false;
        }

        bool IsRootPath(std::string_view value)
        {
            if (value.size() < 7 || value.size() > 32'768 ||
                value.substr(0, 4) != "\\\\?\\" || value[5] != ':' || value[6] != '\\' ||
                !((value[4] >= 'A' && value[4] <= 'Z') || (value[4] >= 'a' && value[4] <= 'z')) ||
                !IsValidUtf8(value, true) || value.find('/') != std::string_view::npos ||
                (value.size() > 7 && value.back() == '\\')) return false;
            std::size_t start = 7;
            while (start < value.size())
            {
                const std::size_t separator = value.find('\\', start);
                const std::size_t stop = separator == std::string_view::npos ? value.size() : separator;
                const std::string_view component = value.substr(start, stop - start);
                if (component.empty() || component == "." || component == ".." ||
                    component.back() == '.' || component.back() == ' ' ||
                    component.find_first_of("<>\"|?*") != std::string_view::npos ||
                    component.find(':') != std::string_view::npos || IsReservedRootComponent(component) ||
                    IsReservedComponent(component))
                    return false;
                if (separator == std::string_view::npos) break;
                start = separator + 1;
            }
            return true;
        }

        bool IsSafeIdentifier(std::string_view value) noexcept
        {
            return !value.empty() && value.size() <= 256 && IsValidUtf8(value, true);
        }

        bool HasComponent(std::string_view path, std::string_view expected)
        {
            std::size_t start = 0;
            while (start < path.size())
            {
                const std::size_t slash = path.find('/', start);
                const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
                if (FoldAscii(path.substr(start, stop - start)) == expected) return true;
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            return false;
        }

        bool HasProperComponentAncestor(std::string_view path, std::string_view expected)
        {
            std::size_t start = 0;
            while (start < path.size())
            {
                const std::size_t slash = path.find('/', start);
                if (slash == std::string_view::npos) return false;
                if (FoldAscii(path.substr(start, slash - start)) == expected) return true;
                start = slash + 1;
            }
            return false;
        }

        bool HasAdjacentComponents(
            std::string_view path,
            std::string_view firstExpected,
            std::string_view secondExpected)
        {
            std::size_t start = 0;
            std::string_view previous;
            while (start < path.size())
            {
                const std::size_t slash = path.find('/', start);
                const std::size_t stop = slash == std::string_view::npos ? path.size() : slash;
                const std::string_view component = path.substr(start, stop - start);
                if (!previous.empty() && FoldAscii(previous) == firstExpected &&
                    FoldAscii(component) == secondExpected) return true;
                previous = component;
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            return false;
        }

        bool IsUnderJournalTree(std::string_view path)
        {
            return HasAdjacentComponents(path, ".bootstrapforge", "journals");
        }

        bool IsBootstrapForgeRoot(std::string_view path)
        {
            return !path.empty() &&
                FoldAscii(path.substr(path.find_last_of('/') == std::string_view::npos
                    ? 0 : path.find_last_of('/') + 1)) == ".bootstrapforge";
        }

        bool IsProtectedMetadataEntry(const PhysicalSnapshotExcludedEvidence& evidence)
        {
            return HasProperComponentAncestor(evidence.RelativePath, ".bootstrapforge") ||
                IsUnderJournalTree(evidence.RelativePath);
        }

        bool IsProtectedListedDirectory(const PhysicalSnapshotExcludedEvidence& evidence)
        {
            if (evidence.Kind != Filesystem::PhysicalSnapshotExcludedKind::Directory) return false;
            return (evidence.Reason == Filesystem::PhysicalSnapshotExclusionReason::InternalMetadata &&
                    IsBootstrapForgeRoot(evidence.RelativePath)) ||
                (evidence.Reason == Filesystem::PhysicalSnapshotExclusionReason::RecoveryArtifact &&
                    IsUnderJournalTree(evidence.RelativePath));
        }

        bool IsExcludedReasonConsistent(
            const PhysicalSnapshotExcludedEvidence& evidence,
            const Filesystem::PhysicalSnapshotLimits& scanLimits)
        {
            switch (evidence.Reason)
            {
            case Filesystem::PhysicalSnapshotExclusionReason::VersionControl:
                return HasComponent(evidence.RelativePath, ".git");
            case Filesystem::PhysicalSnapshotExclusionReason::InternalMetadata:
                return HasComponent(evidence.RelativePath, ".bootstrapforge");
            case Filesystem::PhysicalSnapshotExclusionReason::RecoveryArtifact:
            {
                if (IsUnderJournalTree(evidence.RelativePath)) return true;
                std::size_t start = 0;
                while (start < evidence.RelativePath.size())
                {
                    const std::size_t slash = evidence.RelativePath.find('/', start);
                    const std::size_t stop = slash == std::string::npos
                        ? evidence.RelativePath.size() : slash;
                    if (IsRecoveryComponent(std::string_view(evidence.RelativePath).substr(start, stop - start)))
                        return true;
                    if (slash == std::string::npos) break;
                    start = slash + 1;
                }
                return false;
            }
            case Filesystem::PhysicalSnapshotExclusionReason::ReparsePoint:
                return evidence.Kind == Filesystem::PhysicalSnapshotExcludedKind::ReparsePoint;
            case Filesystem::PhysicalSnapshotExclusionReason::ConfiguredScope:
                return evidence.Kind != Filesystem::PhysicalSnapshotExcludedKind::ReparsePoint &&
                    std::any_of(scanLimits.ExplicitScopeExclusions.begin(),
                        scanLimits.ExplicitScopeExclusions.end(),
                        [&](const std::string& path)
                        {
                            return FoldAscii(path) == FoldAscii(evidence.RelativePath);
                        });
            }
            return false;
        }

        bool IsDescendantFolded(std::string_view child, std::string_view parent) noexcept
        {
            return child.size() > parent.size() && child.starts_with(parent) &&
                child[parent.size()] == '/';
        }

        bool SamePathSpelling(std::string_view left, std::string_view right) noexcept
        {
            return left == right;
        }

        bool IsValidPreviewStatus(DesiredManifestValidationStatus status) noexcept
        {
            return status == DesiredManifestValidationStatus::Ready;
        }

        bool IsKnownModelKind(ResourceKind kind) noexcept
        {
            return kind == ResourceKind::Directory || kind == ResourceKind::File ||
                kind == ResourceKind::SymbolicLink;
        }

        bool IsKnownExcludedKind(Filesystem::PhysicalSnapshotExcludedKind kind) noexcept
        {
            return kind == Filesystem::PhysicalSnapshotExcludedKind::File ||
                kind == Filesystem::PhysicalSnapshotExcludedKind::Directory ||
                kind == Filesystem::PhysicalSnapshotExcludedKind::ReparsePoint ||
                kind == Filesystem::PhysicalSnapshotExcludedKind::Other;
        }

        bool IsKnownExcludedReason(Filesystem::PhysicalSnapshotExclusionReason reason) noexcept
        {
            return reason == Filesystem::PhysicalSnapshotExclusionReason::VersionControl ||
                reason == Filesystem::PhysicalSnapshotExclusionReason::InternalMetadata ||
                reason == Filesystem::PhysicalSnapshotExclusionReason::RecoveryArtifact ||
                reason == Filesystem::PhysicalSnapshotExclusionReason::ReparsePoint ||
                reason == Filesystem::PhysicalSnapshotExclusionReason::ConfiguredScope;
        }

        bool IsKnownDiagnosticCode(Filesystem::PhysicalSnapshotDiagnosticCode code) noexcept
        {
            return code >= Filesystem::PhysicalSnapshotDiagnosticCode::InvalidLimits &&
                code <= Filesystem::PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound;
        }

        struct DesiredNode final
        {
            std::string Path;
            ManifestResourceKind Kind = ManifestResourceKind::Directory;
            const DesiredManifestResource* Resource = nullptr;
            bool Implicit = false;
        };

        struct PhysicalNode final
        {
            const PhysicalSnapshotEvidence* Evidence = nullptr;
            const Resource* Model = nullptr;
        };

        struct PathMaps final
        {
            std::map<std::string, DesiredNode, std::less<>> Desired;
            std::map<std::string, PhysicalNode, std::less<>> Physical;
            std::map<std::string, const PhysicalSnapshotExcludedEvidence*, std::less<>> Excluded;
            std::size_t PathPayloadBytes = 0;
            std::uint64_t DesiredContentBytes = 0;
            std::uint64_t PhysicalContentBytes = 0;
            std::size_t PhysicalFileCount = 0;
            std::size_t PhysicalDirectoryCount = 0;
        };

        bool AddPathPayload(PathMaps& maps, std::size_t size, const ReconciliationPreviewLimits& limits)
        {
            if (!AddWithin(maps.PathPayloadBytes, size, limits.MaxTotalPathBytes)) return false;
            maps.PathPayloadBytes += size;
            return true;
        }

        bool AddDesiredNode(
            PathMaps& maps,
            std::string_view path,
            ManifestResourceKind kind,
            const DesiredManifestResource* resource,
            bool implicit,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result)
        {
            const PathResult checked = CheckPath(path, limits.MaxPathBytes, false);
            if (!checked.Valid)
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    checked.NonAscii ? ReconciliationPreviewDiagnosticCode::NonAsciiPath
                        : checked.Reserved ? ReconciliationPreviewDiagnosticCode::InvalidPath
                            : ReconciliationPreviewDiagnosticCode::InvalidPath,
                    path);
                return false;
            }
            auto found = maps.Desired.find(checked.Folded);
            if (found != maps.Desired.end())
            {
                if (!SamePathSpelling(found->second.Path, path))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::CaseCollision, path);
                    return false;
                }
                if (found->second.Kind != kind)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ResourceKindConflict, path);
                    return false;
                }
                if (!implicit)
                {
                    if (found->second.Resource != nullptr)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, path);
                        return false;
                    }
                    found->second.Resource = resource;
                    found->second.Implicit = false;
                }
                return true;
            }
            if (maps.Desired.size() >= limits.MaxEntries ||
                !AddPathPayload(maps, path.size(), limits))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    maps.Desired.size() >= limits.MaxEntries
                        ? ReconciliationPreviewDiagnosticCode::EntryLimitExceeded
                        : ReconciliationPreviewDiagnosticCode::PathBudgetExceeded,
                    path);
                return false;
            }
            maps.Desired.emplace(checked.Folded,
                DesiredNode{ std::string(path), kind, resource, implicit });
            return true;
        }

        bool AddDesiredPathWithParents(
            PathMaps& maps,
            const DesiredManifestResource& resource,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result)
        {
            const auto path = std::string_view(resource.Path).substr(1);
            std::size_t slash = path.find('/');
            while (slash != std::string_view::npos)
            {
                if (!AddDesiredNode(maps, path.substr(0, slash), ManifestResourceKind::Directory,
                    nullptr, true, limits, result)) return false;
                slash = path.find('/', slash + 1);
            }
            return AddDesiredNode(maps, path, resource.Kind, &resource, false, limits, result);
        }

        bool ValidateDesired(
            const Application::Manifest::ValidatedDesiredManifest& desired,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result,
            PathMaps& maps)
        {
            if (!desired.IsValid() || desired.Version() != 1 || !desired.Relationships().empty() ||
                desired.Resources().size() > HardMaxSourceEntries)
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::UnsupportedDesiredState);
                return false;
            }
            if (desired.HasExplicitLogicalRoot())
            {
                // The validated DTO deliberately omits the root from resource
                // operations; this is the expected representation.
            }
            std::set<std::string, std::less<>> ids;
            std::vector<const DesiredManifestResource*> ordered;
            ordered.reserve(desired.Resources().size());
            std::uint64_t contentBytes = 0;
            for (const auto& resource : desired.Resources())
            {
                ordered.push_back(&resource);
                if (!IsSafeIdentifier(resource.Id) || !ids.emplace(resource.Id).second)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, resource.Path);
                    return false;
                }
                if (resource.Path.size() < 2 || resource.Path.front() != '/')
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidPath, resource.Path);
                    return false;
                }
                const std::string_view relative(resource.Path.data() + 1, resource.Path.size() - 1);
                const PathResult checked = CheckPath(relative, limits.MaxPathBytes, false);
                if (!checked.Valid)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        checked.NonAscii ? ReconciliationPreviewDiagnosticCode::NonAsciiPath
                            : ReconciliationPreviewDiagnosticCode::InvalidPath,
                        relative);
                    return false;
                }
                if (resource.Kind == ManifestResourceKind::Directory)
                {
                    if (resource.Content || resource.RawContentHash)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                        return false;
                    }
                }
                else if (resource.Kind == ManifestResourceKind::File)
                {
                    if (!resource.Content || !resource.RawContentHash ||
                        resource.Content->size() > HardMaxFileBytes ||
                        !AddWithin(contentBytes, static_cast<std::uint64_t>(resource.Content->size()), HardMaxTotalBytes))
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                        return false;
                    }
                    const auto bytes = std::as_bytes(std::span(resource.Content->data(), resource.Content->size()));
                    Cryptography::Hashing::Blake3Hasher hasher;
                    if (hasher.Compute(bytes) != *resource.RawContentHash)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                        return false;
                    }
                    contentBytes += static_cast<std::uint64_t>(resource.Content->size());
                }
                else
                {
                    SetFailure(result, ReconciliationPreviewStatus::Unsupported, limits,
                        ReconciliationPreviewDiagnosticCode::UnsupportedDesiredState, relative);
                    return false;
                }
            }
            if (contentBytes != desired.DesiredContentBytesRetained())
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch);
                return false;
            }
            std::sort(ordered.begin(), ordered.end(), [](const auto* left, const auto* right)
            {
                if (left->Path != right->Path) return left->Path < right->Path;
                return left->Id < right->Id;
            });
            for (const auto* resource : ordered)
            {
                if (!AddPathPayload(maps, resource->Path.size(), limits))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::PathBudgetExceeded, resource->Path);
                    return false;
                }
                if (!AddDesiredPathWithParents(maps, *resource, limits, result)) return false;
            }
            auto& metrics = ReconciliationPreviewAccess::Metrics(result);
            metrics.DesiredResources = desired.Resources().size();
            metrics.ImplicitDirectories = static_cast<std::size_t>(std::count_if(
                maps.Desired.begin(), maps.Desired.end(), [](const auto& item) { return item.second.Implicit; }));
            maps.DesiredContentBytes = contentBytes;
            return true;
        }

        bool ValidateSnapshot(
            const PhysicalFilesystemSnapshot& snapshot,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result,
            PathMaps& maps)
        {
            if (snapshot.ExcludedEvidence.size() > limits.MaxExcludedEntries)
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::EntryLimitExceeded);
                return false;
            }
            if (snapshot.ScanPolicyVersion !=
                    Filesystem::PhysicalSnapshotPolicyVersionFor(snapshot.AppliedLimits) ||
                !Filesystem::PhysicalFilesystemScanner::AreLimitsValid(snapshot.AppliedLimits))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    snapshot.ScanPolicyVersion !=
                        Filesystem::PhysicalSnapshotPolicyVersionFor(snapshot.AppliedLimits)
                        ? ReconciliationPreviewDiagnosticCode::UnsupportedScanPolicy
                        : ReconciliationPreviewDiagnosticCode::InvalidScanLimits);
                return false;
            }
            if (!snapshot.RelationshipsOutOfScope || !snapshot.Model.Relationships().empty() ||
                snapshot.Evidence.size() > HardMaxSourceEntries ||
                snapshot.ExcludedEvidence.size() > HardMaxSourceEntries ||
                snapshot.Diagnostics.size() > 128 || snapshot.Metrics.EntriesVisited > HardMaxSourceEntries ||
                snapshot.Metrics.EntriesExcluded > snapshot.Metrics.EntriesVisited ||
                snapshot.Metrics.ProtectedMetadataEntriesInspected > snapshot.Metrics.EntriesVisited ||
                snapshot.Metrics.FilesRead > snapshot.Metrics.EntriesVisited ||
                snapshot.Metrics.BytesRead > HardMaxTotalBytes ||
                snapshot.Metrics.BytesRetained > snapshot.Metrics.BytesRead ||
                snapshot.Metrics.DiagnosticsOmitted > HardMaxSourceEntries ||
                snapshot.Metrics.ScopeExclusionsNotFound >
                    snapshot.AppliedLimits.ExplicitScopeExclusions.size() ||
                (snapshot.Metrics.ScopeExclusionsNotFound != 0 &&
                    snapshot.Status != Filesystem::PhysicalSnapshotStatus::Incomplete) ||
                snapshot.Evidence.size() > snapshot.Metrics.EntriesVisited ||
                snapshot.ExcludedEvidence.size() > snapshot.Metrics.EntriesExcluded ||
                snapshot.Metrics.DirectoriesRevalidated < 2 ||
                snapshot.Metrics.EntriesVisited > snapshot.AppliedLimits.MaxEntries ||
                snapshot.Metrics.BytesRead > snapshot.AppliedLimits.MaxAggregateBytes ||
                snapshot.Diagnostics.size() > snapshot.AppliedLimits.MaxDiagnostics ||
                snapshot.Metrics.EntriesVisited !=
                    snapshot.Evidence.size() + snapshot.ExcludedEvidence.size() ||
                snapshot.Metrics.EntriesExcluded != snapshot.ExcludedEvidence.size())
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics);
                return false;
            }
            for (const auto& diagnostic : snapshot.Diagnostics)
            {
                const bool reparseDiagnostic =
                    diagnostic.Code == Filesystem::PhysicalSnapshotDiagnosticCode::ReparsePointExcluded;
                const bool missingScopeDiagnostic =
                    diagnostic.Code == Filesystem::PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound;
                const bool exactConfiguredScope = std::find(
                    snapshot.AppliedLimits.ExplicitScopeExclusions.begin(),
                    snapshot.AppliedLimits.ExplicitScopeExclusions.end(),
                    diagnostic.RelativePath) !=
                    snapshot.AppliedLimits.ExplicitScopeExclusions.end();
                if (!IsKnownDiagnosticCode(diagnostic.Code) ||
                    (!reparseDiagnostic && !missingScopeDiagnostic) ||
                    (missingScopeDiagnostic && !exactConfiguredScope) ||
                    diagnostic.RelativePath.empty() ||
                    diagnostic.RelativePath.size() > snapshot.AppliedLimits.MaxPathBytes ||
                    RelativePathDepth(diagnostic.RelativePath) > snapshot.AppliedLimits.MaxDepth ||
                    !CheckPath(diagnostic.RelativePath, limits.MaxPathBytes, true).Valid)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics,
                        diagnostic.RelativePath);
                    return false;
                }
            }
            if (snapshot.Root.Version != "bf-win-root-v1" ||
                !IsRootPath(snapshot.Root.CanonicalPath) || !IsPhysicalId(snapshot.Root.PhysicalId))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::InvalidRootIdentity);
                return false;
            }
            if (!AddPathPayload(maps, snapshot.Root.CanonicalPath.size(), limits) ||
                !AddPathPayload(maps, snapshot.Root.PhysicalId.size(), limits) ||
                !AddPathPayload(maps, snapshot.Root.Version.size(), limits))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::PathBudgetExceeded);
                return false;
            }
            auto& outputMetrics = ReconciliationPreviewAccess::Metrics(result);
            std::size_t rootTextBytes = snapshot.Root.CanonicalPath.size();
            if (!AddWithin(rootTextBytes, snapshot.Root.PhysicalId.size(), limits.MaxRetainedTextBytes) ||
                !AddWithin(rootTextBytes + snapshot.Root.PhysicalId.size(),
                    snapshot.Root.Version.size(), limits.MaxRetainedTextBytes))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded);
                return false;
            }
            rootTextBytes += snapshot.Root.PhysicalId.size() + snapshot.Root.Version.size();
            outputMetrics.RetainedTextBytes = rootTextBytes;
            ReconciliationPreviewAccess::Root(result) = snapshot.Root;

            std::set<std::string, std::less<>> physicalIds;
            physicalIds.emplace(snapshot.Root.PhysicalId);
            for (const auto& evidence : snapshot.Evidence)
            {
                const PathResult checked = CheckPath(evidence.RelativePath, limits.MaxPathBytes, false);
                if (!checked.Valid || evidence.RelativePath.size() > snapshot.AppliedLimits.MaxPathBytes ||
                    RelativePathDepth(evidence.RelativePath) > snapshot.AppliedLimits.MaxDepth)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        checked.NonAscii ? ReconciliationPreviewDiagnosticCode::NonAsciiPath
                            : ReconciliationPreviewDiagnosticCode::InvalidPath,
                        evidence.RelativePath);
                    return false;
                }
                if (!SamePhysicalVolume(evidence.PhysicalId, snapshot.Root.PhysicalId) ||
                    !physicalIds.emplace(evidence.PhysicalId).second)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::DuplicatePhysicalIdentity,
                        evidence.RelativePath);
                    return false;
                }
                if (!AddPathPayload(maps, evidence.RelativePath.size(), limits) ||
                    !AddPathPayload(maps, evidence.PhysicalId.size(), limits))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::PathBudgetExceeded,
                        evidence.RelativePath);
                    return false;
                }
                if (evidence.Kind == ResourceKind::File)
                {
                    if (!evidence.RawBlake3 || evidence.RawSizeBytes > HardMaxFileBytes ||
                        evidence.RawSizeBytes > snapshot.AppliedLimits.MaxFileBytes ||
                        !AddWithin(maps.PhysicalContentBytes, evidence.RawSizeBytes, HardMaxTotalBytes))
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch,
                            evidence.RelativePath);
                        return false;
                    }
                    maps.PhysicalContentBytes += evidence.RawSizeBytes;
                    ++maps.PhysicalFileCount;
                }
                else if (evidence.Kind == ResourceKind::Directory)
                {
                    if (evidence.RawSizeBytes != 0 || evidence.RawBlake3)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch,
                            evidence.RelativePath);
                        return false;
                    }
                    ++maps.PhysicalDirectoryCount;
                }
                else
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::UnsupportedDesiredState,
                        evidence.RelativePath);
                    return false;
                }
                if (!maps.Physical.emplace(checked.Folded, PhysicalNode{ &evidence, nullptr }).second)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::CaseCollision,
                        evidence.RelativePath);
                    return false;
                }
            }
            for (const auto& evidence : snapshot.ExcludedEvidence)
            {
                if (evidence.RelativePath.size() > snapshot.AppliedLimits.MaxPathBytes ||
                    RelativePathDepth(evidence.RelativePath) > snapshot.AppliedLimits.MaxDepth)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics,
                        evidence.RelativePath);
                    return false;
                }
            }
            for (const auto& [foldedPath, node] : maps.Physical)
            {
                std::size_t slash = foldedPath.find('/');
                while (slash != std::string::npos)
                {
                    const std::string prefix = foldedPath.substr(0, slash);
                    const auto ancestor = maps.Physical.find(prefix);
                    if (ancestor == maps.Physical.end() || ancestor->second.Evidence == nullptr)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics,
                            node.Evidence->RelativePath);
                        return false;
                    }
                    if (ancestor->second.Evidence->Kind != ResourceKind::Directory)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ResourceKindConflict,
                            node.Evidence->RelativePath);
                        return false;
                    }
                    if (ancestor->second.Evidence->RelativePath !=
                        std::string_view(node.Evidence->RelativePath).substr(0, slash))
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::CaseCollision,
                            node.Evidence->RelativePath);
                        return false;
                    }
                    slash = foldedPath.find('/', slash + 1);
                }
                const auto descendant = maps.Physical.lower_bound(foldedPath + "/");
                if (node.Evidence->Kind != ResourceKind::Directory &&
                    descendant != maps.Physical.end() && IsDescendantFolded(descendant->first, foldedPath))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ResourceKindConflict,
                        node.Evidence->RelativePath);
                    return false;
                }
            }
            if (snapshot.Model.Resources().size() != snapshot.Evidence.size() ||
                snapshot.Metrics.FilesRead != maps.PhysicalFileCount ||
                snapshot.Metrics.BytesRead != maps.PhysicalContentBytes ||
                snapshot.Metrics.BytesRetained != maps.PhysicalContentBytes)
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics);
                return false;
            }

            Cryptography::Hashing::Blake3Hasher hasher;
            for (const auto& model : snapshot.Model.Resources())
            {
                if (!IsKnownModelKind(model.Kind()) || model.Kind() == ResourceKind::SymbolicLink)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::UnsupportedDesiredState);
                    return false;
                }
                if (model.Target())
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch);
                    return false;
                }
                if (model.Path().Value().native().size() > limits.MaxPathBytes + 1 ||
                    model.Name().Value().size() > 255)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidPath);
                    return false;
                }
                const std::string modelPath = model.Path().ToString();
                if (modelPath.size() < 2 || modelPath.front() != '/')
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch);
                    return false;
                }
                const std::string relative = modelPath.substr(1);
                const PathResult checked = CheckPath(relative, limits.MaxPathBytes, false);
                if (!checked.Valid)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        checked.NonAscii ? ReconciliationPreviewDiagnosticCode::NonAsciiPath
                            : ReconciliationPreviewDiagnosticCode::InvalidPath,
                        relative);
                    return false;
                }
                const auto found = maps.Physical.find(checked.Folded);
                if (found == maps.Physical.end() || found->second.Evidence == nullptr ||
                    found->second.Evidence->RelativePath != relative ||
                    found->second.Evidence->Kind != model.Kind() || model.Id().IsEmpty() ||
                    found->second.Model != nullptr)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                    return false;
                }
                const std::size_t slash = relative.find_last_of('/');
                const std::string_view leaf(relative.data() +
                    (slash == std::string::npos ? 0 : slash + 1),
                    relative.size() - (slash == std::string::npos ? 0 : slash + 1));
                if (model.Name().Value() != leaf)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                    return false;
                }
                if (model.Kind() == ResourceKind::File)
                {
                    if (!model.Content() || model.Content()->Value().size() != found->second.Evidence->RawSizeBytes)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                        return false;
                    }
                    const auto raw = std::as_bytes(std::span(
                        model.Content()->Value().data(), model.Content()->Value().size()));
                    if (hasher.Compute(raw) != *found->second.Evidence->RawBlake3)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                        return false;
                    }
                }
                else if (model.Content())
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                    return false;
                }
                const std::string canonical = Resource(
                    Domain::Types::ResourceId{}, model.Name(), model.Path(), model.Kind()).IdentityCanonical();
                const auto canonicalBytes = std::as_bytes(std::span(canonical.data(), canonical.size()));
                if (hasher.Compute(canonicalBytes) != model.Id().Value())
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch, relative);
                    return false;
                }
                found->second.Model = &model;
            }

            for (const auto& [foldedPath, node] : maps.Physical)
            {
                static_cast<void>(foldedPath);
                if (node.Model == nullptr)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch,
                        node.Evidence->RelativePath);
                    return false;
                }
            }

            for (const auto& excluded : snapshot.ExcludedEvidence)
            {
                const PathResult checked = CheckPath(excluded.RelativePath, limits.MaxPathBytes, true);
                if (!checked.Valid || !IsKnownExcludedKind(excluded.Kind) ||
                    !IsKnownExcludedReason(excluded.Reason) ||
                    !IsExcludedReasonConsistent(excluded, snapshot.AppliedLimits))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        checked.NonAscii ? ReconciliationPreviewDiagnosticCode::NonAsciiPath
                            : ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                        excluded.RelativePath);
                    return false;
                }
                if (!AddPathPayload(maps, excluded.RelativePath.size(), limits))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::PathBudgetExceeded,
                        excluded.RelativePath);
                    return false;
                }
                if (!maps.Excluded.emplace(checked.Folded, &excluded).second)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::CaseCollision,
                        excluded.RelativePath);
                    return false;
                }
                if (maps.Physical.contains(checked.Folded))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                        excluded.RelativePath);
                    return false;
                }
            }

            std::size_t protectedEntries = 0;
            std::size_t listedDirectories = maps.PhysicalDirectoryCount + 1; // Included directories and root.
            std::size_t reparseEntries = 0;
            for (const auto& [foldedPath, excluded] : maps.Excluded)
            {
                static_cast<void>(foldedPath);
                if (IsProtectedMetadataEntry(*excluded)) ++protectedEntries;
                if (IsProtectedListedDirectory(*excluded)) ++listedDirectories;
                if (excluded->Reason == Filesystem::PhysicalSnapshotExclusionReason::ReparsePoint)
                    ++reparseEntries;

                std::size_t slash = excluded->RelativePath.find('/');
                while (slash != std::string::npos)
                {
                    const std::string_view prefix(excluded->RelativePath.data(), slash);
                    const std::string foldedPrefix = FoldAscii(prefix);
                    const auto physicalParent = maps.Physical.find(foldedPrefix);
                    const auto excludedParent = maps.Excluded.find(foldedPrefix);
                    if (physicalParent != maps.Physical.end())
                    {
                        const auto& parent = *physicalParent->second.Evidence;
                        if (parent.RelativePath != prefix || parent.Kind != ResourceKind::Directory)
                        {
                            SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                                ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                                excluded->RelativePath);
                            return false;
                        }
                    }
                    else if (excludedParent != maps.Excluded.end())
                    {
                        const auto& parent = *excludedParent->second;
                        const bool directMetadataChild =
                            parent.Reason == Filesystem::PhysicalSnapshotExclusionReason::InternalMetadata &&
                            parent.Kind == Filesystem::PhysicalSnapshotExcludedKind::Directory &&
                            IsBootstrapForgeRoot(parent.RelativePath);
                        const bool journalDescendant =
                            parent.Kind == Filesystem::PhysicalSnapshotExcludedKind::Directory &&
                            IsUnderJournalTree(parent.RelativePath);
                        if (parent.RelativePath != prefix ||
                            !IsKnownExcludedKind(parent.Kind) ||
                            parent.Kind != Filesystem::PhysicalSnapshotExcludedKind::Directory ||
                            (!directMetadataChild && !journalDescendant))
                        {
                            SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                                ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                                excluded->RelativePath);
                            return false;
                        }
                    }
                    else
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                            excluded->RelativePath);
                        return false;
                    }
                    slash = excluded->RelativePath.find('/', slash + 1);
                }
            }

            std::set<std::string, std::less<>> diagnosticPaths;
            std::size_t reportedReparseDiagnostics = 0;
            std::size_t reportedMissingScopeDiagnostics = 0;
            for (const auto& diagnostic : snapshot.Diagnostics)
            {
                const std::string foldedPath = FoldAscii(diagnostic.RelativePath);
                const auto found = maps.Excluded.find(foldedPath);
                const bool reparseDiagnostic =
                    diagnostic.Code == Filesystem::PhysicalSnapshotDiagnosticCode::ReparsePointExcluded;
                const bool missingScopeDiagnostic =
                    diagnostic.Code == Filesystem::PhysicalSnapshotDiagnosticCode::ScopeExclusionNotFound;
                if (reparseDiagnostic)
                {
                    if (found == maps.Excluded.end() ||
                        found->second->RelativePath != diagnostic.RelativePath ||
                        found->second->Reason != Filesystem::PhysicalSnapshotExclusionReason::ReparsePoint)
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics,
                            diagnostic.RelativePath);
                        return false;
                    }
                    ++reportedReparseDiagnostics;
                }
                else if (missingScopeDiagnostic)
                {
                    const bool configured = std::find(
                        snapshot.AppliedLimits.ExplicitScopeExclusions.begin(),
                        snapshot.AppliedLimits.ExplicitScopeExclusions.end(),
                        diagnostic.RelativePath) !=
                        snapshot.AppliedLimits.ExplicitScopeExclusions.end();
                    if (!configured || found != maps.Excluded.end() ||
                        maps.Physical.contains(foldedPath))
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics,
                            diagnostic.RelativePath);
                        return false;
                    }
                    ++reportedMissingScopeDiagnostics;
                }
                if (!diagnosticPaths.emplace(diagnostic.RelativePath).second)
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics,
                        diagnostic.RelativePath);
                    return false;
                }
            }

            std::size_t unmatchedConfiguredScopes = 0;
            for (const auto& configuredScope :
                snapshot.AppliedLimits.ExplicitScopeExclusions)
            {
                const std::string foldedPath = FoldAscii(configuredScope);
                if (maps.Physical.contains(foldedPath))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                        configuredScope);
                    return false;
                }
                const auto excluded = maps.Excluded.find(foldedPath);
                if (excluded == maps.Excluded.end())
                {
                    ++unmatchedConfiguredScopes;
                    continue;
                }
                const auto reason = excluded->second->Reason;
                if (reason != Filesystem::PhysicalSnapshotExclusionReason::ConfiguredScope &&
                    !(reason == Filesystem::PhysicalSnapshotExclusionReason::ReparsePoint &&
                        excluded->second->Kind ==
                            Filesystem::PhysicalSnapshotExcludedKind::ReparsePoint))
                {
                    SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                        ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                        configuredScope);
                    return false;
                }
            }

            const std::size_t knownMissingScopes =
                snapshot.Metrics.ScopeExclusionsNotFound;
            const bool missingScopeMetricsConsistent =
                (knownMissingScopes == 0 && reportedMissingScopeDiagnostics == 0) ||
                (knownMissingScopes != 0 &&
                    knownMissingScopes == unmatchedConfiguredScopes);
            const bool completeScopeEvidenceConsistent =
                snapshot.Status != Filesystem::PhysicalSnapshotStatus::Complete ||
                unmatchedConfiguredScopes == 0;
            const std::size_t expectedDiagnosticCount =
                reparseEntries + knownMissingScopes;
            if (snapshot.Metrics.ProtectedMetadataEntriesInspected != protectedEntries ||
                listedDirectories > (std::numeric_limits<std::size_t>::max)() / 2 ||
                snapshot.Metrics.DirectoriesRevalidated != listedDirectories * 2 ||
                reportedReparseDiagnostics > reparseEntries ||
                reportedMissingScopeDiagnostics > knownMissingScopes ||
                !missingScopeMetricsConsistent || !completeScopeEvidenceConsistent ||
                snapshot.Diagnostics.size() > expectedDiagnosticCount ||
                snapshot.Metrics.DiagnosticsOmitted !=
                    expectedDiagnosticCount - snapshot.Diagnostics.size())
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::InvalidSnapshotMetrics);
                return false;
            }

            // Every excluded path is unknown at that path and below it,
            // regardless of whether the scanner described it as a file,
            // directory, reparse point, or another unsupported kind.
            for (const auto& [foldedPath, node] : maps.Physical)
            {
                std::size_t slash = foldedPath.find('/');
                while (slash != std::string::npos)
                {
                    const auto excluded = maps.Excluded.find(foldedPath.substr(0, slash));
                    if (excluded != maps.Excluded.end())
                    {
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::InvalidExcludedEvidence,
                            node.Evidence->RelativePath);
                        return false;
                    }
                    slash = foldedPath.find('/', slash + 1);
                }
            }

            // Every excluded path is unknown at that path and below it,
            // regardless of whether the scanner described it as a file,
            // directory, reparse point, or another unsupported kind.

            auto& metrics = ReconciliationPreviewAccess::Metrics(result);
            metrics.ObservedResources = maps.Physical.size();
            metrics.ScopeExclusions = maps.Excluded.size();
            return true;
        }

        const PhysicalSnapshotExcludedEvidence* FindDesiredExclusionConflict(
            const std::map<std::string, const PhysicalSnapshotExcludedEvidence*, std::less<>>& excluded,
            std::string_view foldedPath)
        {
            const auto exact = excluded.find(foldedPath);
            if (exact != excluded.end()) return exact->second;
            std::size_t slash = foldedPath.find('/');
            while (slash != std::string_view::npos)
            {
                const auto ancestor = excluded.find(std::string(foldedPath.substr(0, slash)));
                if (ancestor != excluded.end()) return ancestor->second;
                slash = foldedPath.find('/', slash + 1);
            }
            auto descendant = excluded.lower_bound(std::string(foldedPath) + "/");
            if (descendant != excluded.end() && IsDescendantFolded(descendant->first, foldedPath))
                return descendant->second;
            return nullptr;
        }

        std::string_view Leaf(std::string_view path) noexcept
        {
            const std::size_t slash = path.find_last_of('/');
            return slash == std::string_view::npos ? path : path.substr(slash + 1);
        }

        bool AddRetainedText(
            ReconciliationPreview& result,
            const ReconciliationPreviewLimits& limits,
            std::size_t amount,
            std::string_view path)
        {
            auto& metrics = ReconciliationPreviewAccess::Metrics(result);
            if (!AddWithin(metrics.RetainedTextBytes, amount, limits.MaxRetainedTextBytes))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded, path);
                return false;
            }
            metrics.RetainedTextBytes += amount;
            return true;
        }

        ReconciliationPreviewState DesiredState(const DesiredNode& node)
        {
            ReconciliationPreviewState state;
            state.DesiredKind = node.Kind;
            state.DesiredIsImplicitDirectory = node.Implicit;
            if (node.Resource != nullptr)
            {
                state.DesiredLogicalId = node.Resource->Id;
                if (node.Kind == ManifestResourceKind::File)
                {
                    state.DesiredRawSizeBytes = static_cast<std::uint64_t>(node.Resource->Content->size());
                    state.DesiredRawBlake3 = node.Resource->RawContentHash;
                }
            }
            return state;
        }

        ReconciliationPreviewState CurrentState(const PhysicalNode& node)
        {
            ReconciliationPreviewState state;
            state.CurrentKind = node.Evidence->Kind;
            state.CurrentLogicalId = node.Model->Id().Value();
            state.CurrentPhysicalId = node.Evidence->PhysicalId;
            state.CurrentRawSizeBytes = node.Evidence->RawSizeBytes;
            state.CurrentRawBlake3 = node.Evidence->RawBlake3;
            return state;
        }

        bool AddEntry(
            ReconciliationPreview& result,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreviewEntry entry)
        {
            auto& entries = ReconciliationPreviewAccess::Entries(result);
            std::size_t bytes = entry.RelativePath.size();
            if (entry.RelatedPath && !AddWithin(bytes, entry.RelatedPath->size(), limits.MaxRetainedTextBytes))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded, entry.RelativePath);
                return false;
            }
            if (entry.RelatedPath) bytes += entry.RelatedPath->size();
            if (entry.State.DesiredLogicalId &&
                !AddWithin(bytes, entry.State.DesiredLogicalId->size(), limits.MaxRetainedTextBytes))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded, entry.RelativePath);
                return false;
            }
            if (entry.State.DesiredLogicalId) bytes += entry.State.DesiredLogicalId->size();
            if (entry.State.CurrentPhysicalId &&
                !AddWithin(bytes, entry.State.CurrentPhysicalId->size(), limits.MaxRetainedTextBytes))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded, entry.RelativePath);
                return false;
            }
            if (entry.State.CurrentPhysicalId) bytes += entry.State.CurrentPhysicalId->size();
            auto& metrics = ReconciliationPreviewAccess::Metrics(result);
            if (entries.size() >= limits.MaxEntries ||
                !AddWithin(metrics.RetainedTextBytes, bytes, limits.MaxRetainedTextBytes))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    entries.size() >= limits.MaxEntries
                        ? ReconciliationPreviewDiagnosticCode::EntryLimitExceeded
                        : ReconciliationPreviewDiagnosticCode::OutputBudgetExceeded,
                    entry.RelativePath);
                return false;
            }
            metrics.RetainedTextBytes += bytes;
            entries.push_back(std::move(entry));
            metrics.EntriesProduced = entries.size();
            return true;
        }

        bool BuildEntries(
            const PathMaps& maps,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result)
        {
            auto desired = maps.Desired.begin();
            auto physical = maps.Physical.begin();
            std::map<std::string, std::string, std::less<>> conflictedDesiredDirectories;
            while (desired != maps.Desired.end() || physical != maps.Physical.end())
            {
                std::string key;
                const DesiredNode* desiredNode = nullptr;
                const PhysicalNode* physicalNode = nullptr;
                if (physical == maps.Physical.end() ||
                    (desired != maps.Desired.end() && desired->first < physical->first))
                {
                    key = desired->first;
                    desiredNode = &desired->second;
                    ++desired;
                }
                else if (desired == maps.Desired.end() || physical->first < desired->first)
                {
                    key = physical->first;
                    physicalNode = &physical->second;
                    ++physical;
                }
                else
                {
                    key = desired->first;
                    desiredNode = &desired->second;
                    physicalNode = &physical->second;
                    ++desired;
                    ++physical;
                }

                ReconciliationPreviewEntry entry;
                if (desiredNode != nullptr && physicalNode != nullptr)
                {
                    entry.RelativePath = desiredNode->Path;
                    entry.State = DesiredState(*desiredNode);
                    const auto current = CurrentState(*physicalNode);
                    entry.State.CurrentKind = current.CurrentKind;
                    entry.State.CurrentLogicalId = current.CurrentLogicalId;
                    entry.State.CurrentPhysicalId = current.CurrentPhysicalId;
                    entry.State.CurrentRawSizeBytes = current.CurrentRawSizeBytes;
                    entry.State.CurrentRawBlake3 = current.CurrentRawBlake3;
                    const auto* excluded = FindDesiredExclusionConflict(maps.Excluded, key);
                    const std::string* conflictingAncestor = nullptr;
                    std::size_t ancestorSlash = key.find('/');
                    while (ancestorSlash != std::string::npos)
                    {
                        const auto ancestor = conflictedDesiredDirectories.find(key.substr(0, ancestorSlash));
                        if (ancestor != conflictedDesiredDirectories.end())
                        {
                            conflictingAncestor = &ancestor->second;
                            break;
                        }
                        ancestorSlash = key.find('/', ancestorSlash + 1);
                    }
                    if (conflictingAncestor != nullptr)
                    {
                        entry.Action = ReconciliationPreviewAction::Conflict;
                        entry.Reason = ReconciliationPreviewReason::AncestorPathConflict;
                        entry.RelatedPath = *conflictingAncestor;
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::AncestorPathConflict,
                            desiredNode->Path);
                    }
                    else if (excluded != nullptr)
                    {
                        entry.Action = ReconciliationPreviewAction::Conflict;
                        entry.Reason = ReconciliationPreviewReason::ExcludedScopeOverlap;
                        entry.RelatedPath = excluded->RelativePath;
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ExcludedScopeConflict,
                            desiredNode->Path);
                    }
                    else if (desiredNode->Path != physicalNode->Evidence->RelativePath)
                    {
                        entry.Action = ReconciliationPreviewAction::Conflict;
                        entry.Reason = ReconciliationPreviewReason::CaseOnlyPathCollision;
                        entry.RelatedPath = physicalNode->Evidence->RelativePath;
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::CaseCollision,
                            desiredNode->Path);
                    }
                    else if ((desiredNode->Kind == ManifestResourceKind::Directory &&
                                physicalNode->Evidence->Kind != ResourceKind::Directory) ||
                        (desiredNode->Kind == ManifestResourceKind::File &&
                            physicalNode->Evidence->Kind != ResourceKind::File))
                    {
                        entry.Action = ReconciliationPreviewAction::Conflict;
                        entry.Reason = ReconciliationPreviewReason::ResourceKindMismatch;
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ResourceKindConflict,
                            desiredNode->Path);
                    }
                    else if (desiredNode->Kind == ManifestResourceKind::File &&
                        (desiredNode->Resource->RawContentHash != physicalNode->Evidence->RawBlake3 ||
                            desiredNode->Resource->Content->size() != physicalNode->Evidence->RawSizeBytes))
                    {
                        entry.Action = ReconciliationPreviewAction::UpdateCandidate;
                        entry.Reason = ReconciliationPreviewReason::FileContentDiffers;
                    }
                    else
                    {
                        entry.Action = ReconciliationPreviewAction::Unchanged;
                    }
                }
                else if (desiredNode != nullptr)
                {
                    entry.RelativePath = desiredNode->Path;
                    entry.State = DesiredState(*desiredNode);
                    const auto* excluded = FindDesiredExclusionConflict(
                        maps.Excluded, key);
                    const std::string* conflictingAncestor = nullptr;
                    std::size_t ancestorSlash = key.find('/');
                    while (ancestorSlash != std::string::npos)
                    {
                        const auto ancestor = conflictedDesiredDirectories.find(key.substr(0, ancestorSlash));
                        if (ancestor != conflictedDesiredDirectories.end())
                        {
                            conflictingAncestor = &ancestor->second;
                            break;
                        }
                        ancestorSlash = key.find('/', ancestorSlash + 1);
                    }
                    if (conflictingAncestor != nullptr)
                    {
                        entry.Action = ReconciliationPreviewAction::Conflict;
                        entry.Reason = ReconciliationPreviewReason::AncestorPathConflict;
                        entry.RelatedPath = *conflictingAncestor;
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::AncestorPathConflict,
                            desiredNode->Path);
                    }
                    else if (excluded != nullptr)
                    {
                        entry.Action = ReconciliationPreviewAction::Conflict;
                        entry.Reason = ReconciliationPreviewReason::ExcludedScopeOverlap;
                        entry.RelatedPath = excluded->RelativePath;
                        SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                            ReconciliationPreviewDiagnosticCode::ExcludedScopeConflict,
                            desiredNode->Path);
                    }
                    else
                    {
                        entry.Action = ReconciliationPreviewAction::CreateCandidate;
                        entry.Reason = ReconciliationPreviewReason::NotObservedInSnapshot;
                        entry.DestinationObservation =
                            ReconciliationDestinationObservation::NotObservedInSnapshot;
                    }
                }
                else
                {
                    entry.RelativePath = physicalNode->Evidence->RelativePath;
                    entry.State = CurrentState(*physicalNode);
                    entry.Action = ReconciliationPreviewAction::UnmanagedExtra;
                    entry.Reason = ReconciliationPreviewReason::None;
                }
                if (desiredNode != nullptr && desiredNode->Kind == ManifestResourceKind::Directory &&
                    entry.Action == ReconciliationPreviewAction::Conflict)
                {
                    conflictedDesiredDirectories.emplace(key, desiredNode->Path);
                }
                if (!AddEntry(result, limits, std::move(entry))) return false;
            }
            return true;
        }

        bool AddExclusions(
            const std::map<std::string, const PhysicalSnapshotExcludedEvidence*, std::less<>>& excluded,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result)
        {
            if (excluded.size() > limits.MaxExcludedEntries)
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::EntryLimitExceeded);
                return false;
            }
            auto& output = ReconciliationPreviewAccess::Exclusions(result);
            output.reserve(excluded.size());
            for (const auto& [folded, evidence] : excluded)
            {
                static_cast<void>(folded);
                if (!AddRetainedText(result, limits, evidence->RelativePath.size(), evidence->RelativePath))
                    return false;
                output.push_back({ evidence->RelativePath, evidence->Kind, evidence->Reason });
            }
            return true;
        }

        class CanonicalWriter final
        {
        public:
            explicit CanonicalWriter(std::size_t maximum) : m_maximum(maximum) {}

            bool U8(std::uint8_t value) { return Raw(&value, sizeof(value)); }
            bool U32(std::uint32_t value)
            {
                std::array<std::byte, 4> bytes{};
                for (std::size_t index = 0; index < bytes.size(); ++index)
                    bytes[index] = static_cast<std::byte>((value >> (index * 8)) & 0xff);
                return Raw(bytes.data(), bytes.size());
            }
            bool U64(std::uint64_t value)
            {
                std::array<std::byte, 8> bytes{};
                for (std::size_t index = 0; index < bytes.size(); ++index)
                    bytes[index] = static_cast<std::byte>((value >> (index * 8)) & 0xff);
                return Raw(bytes.data(), bytes.size());
            }
            bool Text(std::string_view value)
            {
                return U64(static_cast<std::uint64_t>(value.size())) && Raw(value.data(), value.size());
            }
            bool HashValue(const Hash& value) { return Raw(value.Bytes().data(), value.Bytes().size()); }
            bool OptionalHash(const std::optional<Hash>& value)
            {
                return U8(value.has_value() ? 1 : 0) && (!value || HashValue(*value));
            }
            bool OptionalText(const std::optional<std::string>& value)
            {
                return U8(value.has_value() ? 1 : 0) && (!value || Text(*value));
            }
            [[nodiscard]] std::size_t Size() const noexcept { return m_bytes.size(); }
            [[nodiscard]] std::span<const std::byte> Bytes() const noexcept { return m_bytes; }

        private:
            bool Raw(const void* pointer, std::size_t size)
            {
                if (!AddWithin(m_bytes.size(), size, m_maximum)) return false;
                const auto* bytes = static_cast<const std::byte*>(pointer);
                m_bytes.insert(m_bytes.end(), bytes, bytes + size);
                return true;
            }
            std::size_t m_maximum;
            std::vector<std::byte> m_bytes;
        };

        bool WriteState(CanonicalWriter& writer, const ReconciliationPreviewState& state)
        {
            if (!writer.U8(state.DesiredKind.has_value()) ||
                (state.DesiredKind && !writer.U8(static_cast<std::uint8_t>(*state.DesiredKind))) ||
                !writer.OptionalText(state.DesiredLogicalId) ||
                !writer.U8(state.DesiredIsImplicitDirectory) ||
                !writer.U8(state.DesiredRawSizeBytes.has_value()) ||
                (state.DesiredRawSizeBytes && !writer.U64(*state.DesiredRawSizeBytes)) ||
                !writer.OptionalHash(state.DesiredRawBlake3) ||
                !writer.U8(state.CurrentKind.has_value()) ||
                (state.CurrentKind && !writer.U8(static_cast<std::uint8_t>(*state.CurrentKind))) ||
                !writer.U8(state.CurrentLogicalId.has_value()) ||
                (state.CurrentLogicalId && !writer.HashValue(*state.CurrentLogicalId)) ||
                !writer.OptionalText(state.CurrentPhysicalId) ||
                !writer.U8(state.CurrentRawSizeBytes.has_value()) ||
                (state.CurrentRawSizeBytes && !writer.U64(*state.CurrentRawSizeBytes)) ||
                !writer.OptionalHash(state.CurrentRawBlake3)) return false;
            return true;
        }

        bool EncodeFingerprint(
            const Application::Manifest::ValidatedDesiredManifest& desired,
            const PhysicalFilesystemSnapshot& snapshot,
            const PathMaps& maps,
            const ReconciliationPreviewLimits& limits,
            ReconciliationPreview& result)
        {
            CanonicalWriter writer(limits.MaxFingerprintBytes);
            const auto text = [&](std::string_view value) { return writer.Text(value); };
            bool okay = text("BootstrapForge/ReconciliationPreview") &&
                writer.U32(2) && text(ScopeVersion) && text(snapshot.ScanPolicyVersion) &&
                writer.U64(snapshot.AppliedLimits.MaxEntries) &&
                writer.U64(snapshot.AppliedLimits.MaxDepth) &&
                writer.U64(snapshot.AppliedLimits.MaxPathBytes) &&
                writer.U64(snapshot.AppliedLimits.MaxFileBytes) &&
                writer.U64(snapshot.AppliedLimits.MaxAggregateBytes) &&
                writer.U64(snapshot.AppliedLimits.MaxDiagnostics) &&
                text(snapshot.Root.Version) && text(snapshot.Root.CanonicalPath) &&
                text(snapshot.Root.PhysicalId) &&
                writer.U64(limits.MaxEntries) && writer.U64(limits.MaxExcludedEntries) &&
                writer.U64(limits.MaxPathBytes) && writer.U64(limits.MaxTotalPathBytes) &&
                writer.U64(limits.MaxRetainedTextBytes) && writer.U64(limits.MaxFingerprintBytes) &&
                writer.U64(limits.MaxDiagnostics) &&
                writer.U32(desired.Version()) && writer.U8(desired.HasExplicitLogicalRoot()) &&
                writer.U8(desired.IsExplicitEmptyIntent()) &&
                writer.U64(maps.Desired.size());
            for (const auto& [folded, node] : maps.Desired)
            {
                static_cast<void>(folded);
                okay = okay && text(node.Path) && writer.U8(static_cast<std::uint8_t>(node.Kind)) &&
                    writer.U8(node.Implicit) && writer.U8(node.Resource != nullptr) &&
                    (!node.Resource || text(node.Resource->Id));
                const bool hasContent = node.Resource != nullptr && node.Kind == ManifestResourceKind::File;
                okay = okay && writer.U8(hasContent);
                if (hasContent)
                {
                    okay = okay && writer.U64(node.Resource->Content->size()) &&
                        writer.OptionalHash(node.Resource->RawContentHash);
                }
                if (!okay) break;
            }
            okay = okay && writer.U64(maps.Physical.size());
            for (const auto& [folded, node] : maps.Physical)
            {
                static_cast<void>(folded);
                okay = okay && text(node.Evidence->RelativePath) &&
                    writer.U8(static_cast<std::uint8_t>(node.Evidence->Kind)) &&
                    writer.U64(node.Evidence->RawSizeBytes) &&
                    writer.OptionalHash(node.Evidence->RawBlake3) &&
                    text(node.Evidence->PhysicalId) && writer.HashValue(node.Model->Id().Value());
                if (!okay) break;
            }
            okay = okay && writer.U8(snapshot.RelationshipsOutOfScope) &&
                writer.U64(maps.Excluded.size());
            for (const auto& [folded, evidence] : maps.Excluded)
            {
                static_cast<void>(folded);
                okay = okay && text(evidence->RelativePath) &&
                    writer.U8(static_cast<std::uint8_t>(evidence->Kind)) &&
                    writer.U8(static_cast<std::uint8_t>(evidence->Reason));
                if (!okay) break;
            }
            okay = okay && writer.U8(static_cast<std::uint8_t>(ReconciliationPreviewStatus::Ready)) &&
                writer.U8(0) && writer.U8(0) && writer.U8(0) &&
                writer.U64(result.Entries().size());
            for (const auto& entry : result.Entries())
            {
                okay = okay && text(entry.RelativePath) && writer.OptionalText(entry.RelatedPath) &&
                    writer.U8(static_cast<std::uint8_t>(entry.Action)) &&
                    writer.U8(static_cast<std::uint8_t>(entry.Reason)) &&
                    writer.U8(static_cast<std::uint8_t>(entry.DestinationObservation)) &&
                    WriteState(writer, entry.State);
                if (!okay) break;
            }
            if (!okay)
            {
                auto& metrics = ReconciliationPreviewAccess::Metrics(result);
                metrics.FingerprintBytesEncoded = writer.Size();
                return false;
            }
            auto& metrics = ReconciliationPreviewAccess::Metrics(result);
            metrics.FingerprintBytesEncoded = writer.Size();
            Cryptography::Hashing::Blake3Hasher hasher;
            ReconciliationPreviewAccess::Fingerprint(result) = hasher.Compute(writer.Bytes());
            return true;
        }

        ReconciliationPreviewStatus FromDesiredStatus(DesiredManifestValidationStatus status) noexcept
        {
            switch (status)
            {
            case DesiredManifestValidationStatus::Ready: return ReconciliationPreviewStatus::Blocked;
            case DesiredManifestValidationStatus::Blocked: return ReconciliationPreviewStatus::Blocked;
            case DesiredManifestValidationStatus::Incomplete: return ReconciliationPreviewStatus::Incomplete;
            case DesiredManifestValidationStatus::Unsupported: return ReconciliationPreviewStatus::Unsupported;
            }
            return ReconciliationPreviewStatus::Blocked;
        }
    }

    ReconciliationPreview::ReconciliationPreview(ReconciliationPreview&& other) noexcept
        : m_status(std::exchange(other.m_status, ReconciliationPreviewStatus::Blocked)),
          m_valid(std::exchange(other.m_valid, false)),
          m_entries(std::move(other.m_entries)),
          m_exclusions(std::move(other.m_exclusions)),
          m_diagnostics(std::move(other.m_diagnostics)),
          m_metrics(std::exchange(other.m_metrics, {})),
          m_semanticFingerprint(std::move(other.m_semanticFingerprint)),
          m_rawManifestHash(std::move(other.m_rawManifestHash)),
          m_rootIdentity(std::move(other.m_rootIdentity)),
          m_scanPolicyVersion(std::move(other.m_scanPolicyVersion)),
          m_appliedScanLimits(std::exchange(other.m_appliedScanLimits, {})),
          m_appliedPreviewLimits(std::exchange(other.m_appliedPreviewLimits, {}))
    {
        other.m_semanticFingerprint.reset();
        other.m_rawManifestHash.reset();
        other.m_scanPolicyVersion.clear();
    }

    ReconciliationPreview& ReconciliationPreview::operator=(ReconciliationPreview&& other) noexcept
    {
        if (this != &other)
        {
            m_status = std::exchange(other.m_status, ReconciliationPreviewStatus::Blocked);
            m_valid = std::exchange(other.m_valid, false);
            m_entries = std::move(other.m_entries);
            m_exclusions = std::move(other.m_exclusions);
            m_diagnostics = std::move(other.m_diagnostics);
            m_metrics = std::exchange(other.m_metrics, {});
            m_semanticFingerprint = std::move(other.m_semanticFingerprint);
            m_rawManifestHash = std::move(other.m_rawManifestHash);
            m_rootIdentity = std::move(other.m_rootIdentity);
            m_scanPolicyVersion = std::move(other.m_scanPolicyVersion);
            m_appliedScanLimits = std::exchange(other.m_appliedScanLimits, {});
            m_appliedPreviewLimits = std::exchange(other.m_appliedPreviewLimits, {});
            other.m_semanticFingerprint.reset();
            other.m_rawManifestHash.reset();
            other.m_scanPolicyVersion.clear();
        }
        return *this;
    }

    ReconciliationPreviewStatus ReconciliationPreview::Status() const noexcept
    {
        return m_valid ? m_status : ReconciliationPreviewStatus::Blocked;
    }

    bool ReconciliationPreview::IsValid() const noexcept { return m_valid; }
    const std::vector<ReconciliationPreviewEntry>& ReconciliationPreview::Entries() const noexcept { return m_entries; }
    const std::vector<ReconciliationPreviewExclusion>& ReconciliationPreview::Exclusions() const noexcept { return m_exclusions; }
    const std::vector<ReconciliationPreviewDiagnostic>& ReconciliationPreview::Diagnostics() const noexcept { return m_diagnostics; }
    const ReconciliationPreviewMetrics& ReconciliationPreview::Metrics() const noexcept { return m_metrics; }
    const std::optional<Hash>& ReconciliationPreview::SemanticFingerprint() const noexcept { return m_semanticFingerprint; }
    const std::optional<Hash>& ReconciliationPreview::RawManifestHash() const noexcept { return m_rawManifestHash; }
    const Filesystem::PhysicalSnapshotRootIdentity& ReconciliationPreview::RootIdentity() const noexcept { return m_rootIdentity; }
    std::string_view ReconciliationPreview::ScanPolicyVersion() const noexcept { return m_scanPolicyVersion; }
    const Filesystem::PhysicalSnapshotLimits& ReconciliationPreview::AppliedScanLimits() const noexcept { return m_appliedScanLimits; }
    const ReconciliationPreviewLimits& ReconciliationPreview::AppliedPreviewLimits() const noexcept { return m_appliedPreviewLimits; }

    bool ReconciliationPreviewBuilder::AreLimitsValid(const ReconciliationPreviewLimits& limits) noexcept
    {
        return LimitsAreValid(limits);
    }

    ReconciliationPreview ReconciliationPreviewBuilder::Build(
        const Application::Manifest::DesiredManifestValidationResult& desiredResult,
        const PhysicalFilesystemSnapshot& snapshot,
        const ReconciliationPreviewLimits& limits) const
    {
        ReconciliationPreview result(ReconciliationPreviewStatus::Blocked);
        try
        {
            if (!LimitsAreValid(limits))
            {
                AddDiagnostic(result, limits, ReconciliationPreviewDiagnosticCode::InvalidLimits);
                return result;
            }
            if (!IsValidPreviewStatus(desiredResult.Status()) || desiredResult.Desired() == nullptr)
            {
                result.m_status = FromDesiredStatus(desiredResult.Status());
                AddDiagnostic(result, limits,
                    desiredResult.Status() == DesiredManifestValidationStatus::Unsupported
                        ? ReconciliationPreviewDiagnosticCode::UnsupportedDesiredState
                        : ReconciliationPreviewDiagnosticCode::DesiredEvidenceNotReady);
                return result;
            }
            result.m_rawManifestHash = desiredResult.Desired()->RawManifestHash();
            result.m_scanPolicyVersion = snapshot.ScanPolicyVersion;
            result.m_appliedScanLimits = snapshot.AppliedLimits;
            result.m_appliedPreviewLimits = limits;
            if (snapshot.Status != Filesystem::PhysicalSnapshotStatus::Complete)
            {
                result.m_status = snapshot.Status == Filesystem::PhysicalSnapshotStatus::Incomplete
                    ? ReconciliationPreviewStatus::Incomplete
                    : snapshot.Status == Filesystem::PhysicalSnapshotStatus::UnsupportedPlatform
                        ? ReconciliationPreviewStatus::Unsupported
                        : ReconciliationPreviewStatus::Blocked;
                AddDiagnostic(result, limits, ReconciliationPreviewDiagnosticCode::SnapshotNotComplete);
                return result;
            }

            // The input gates have passed. Any structural or semantic failure
            // below will downgrade this optimistic candidate to Blocked.
            result.m_status = ReconciliationPreviewStatus::Ready;
            PathMaps maps;
            if (!ValidateDesired(*desiredResult.Desired(), limits, result, maps) ||
                !ValidateSnapshot(snapshot, limits, result, maps)) return result;
            if (!BuildEntries(maps, limits, result) || !AddExclusions(maps.Excluded, limits, result))
                return result;

            // A Ready preview is an informational interpretation of supplied
            // evidence. The public snapshot DTO has no unforgeable scanner seal
            // and this operation performs no new filesystem observation.
            if (result.m_status == ReconciliationPreviewStatus::Blocked ||
                result.m_status == ReconciliationPreviewStatus::Incomplete ||
                result.m_status == ReconciliationPreviewStatus::Unsupported)
                return result;
            result.m_status = ReconciliationPreviewStatus::Ready;
            if (!EncodeFingerprint(*desiredResult.Desired(), snapshot, maps, limits, result))
            {
                SetFailure(result, ReconciliationPreviewStatus::Blocked, limits,
                    ReconciliationPreviewDiagnosticCode::FingerprintBudgetExceeded);
                result.m_semanticFingerprint.reset();
            }
            return result;
        }
        catch (const std::bad_alloc&)
        {
            result.m_status = ReconciliationPreviewStatus::Incomplete;
            result.m_semanticFingerprint.reset();
            AddDiagnostic(result, limits, ReconciliationPreviewDiagnosticCode::AllocationFailure);
            return result;
        }
        catch (...)
        {
            result.m_status = ReconciliationPreviewStatus::Blocked;
            result.m_semanticFingerprint.reset();
            AddDiagnostic(result, limits, ReconciliationPreviewDiagnosticCode::ModelEvidenceMismatch);
            return result;
        }
    }
}
