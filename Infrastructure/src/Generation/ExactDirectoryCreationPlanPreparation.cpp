#include <BootstrapForge/Infrastructure/Generation/ExactDirectoryCreationPlanPreparation.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemScanner.hpp>

#include "GenerationPathValidation.hpp"

#include <blake3.h>

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <span>
#include <string_view>
#include <utility>

namespace BootstrapForge::Infrastructure::Generation
{
    namespace
    {
        using Application::Manifest::DesiredManifestResource;
        using Application::Manifest::ManifestResourceKind;
        using Domain::Types::Hash;
        using Reconciliation::ReconciliationPreviewAction;
        using Reconciliation::ReconciliationPreviewEntry;

        constexpr std::size_t HardMaxPathBytes = 4'096;
        constexpr std::size_t HardMaxComponentBytes = 255;
        constexpr std::size_t HardMaxPreviewEntries = 32'768;
        constexpr std::size_t HardMaxParentDirectories = 256;
        constexpr std::size_t HardMaxPlanEntries = 256;
        constexpr std::size_t HardMaxMetadataBytes = 1024 * 1024;
        constexpr std::size_t HardMaxCanonicalBytes = 1024 * 1024;
        constexpr std::string_view PlanIdentityDomain =
            "BootstrapForge/ExactDirectoryCreationPlan/v1";

        struct DesiredDirectoryView final
        {
            std::string_view Path;
            std::string_view LogicalId;
            ExactDirectoryCreationDesiredProvenance Provenance =
                ExactDirectoryCreationDesiredProvenance::ImplicitDirectory;
            bool HasLogicalId = false;
        };

        struct PlanEntryView final
        {
            std::string_view Path;
            std::string_view ParentPath;
            std::string_view LogicalId;
            std::string_view PhysicalId;
            std::string_view ParentPhysicalId;
            ExactDirectoryCreationDesiredProvenance Provenance =
                ExactDirectoryCreationDesiredProvenance::ImplicitDirectory;
            ExactDirectoryCreationPlanDisposition Disposition =
                ExactDirectoryCreationPlanDisposition::CreateCandidate;
            bool HasLogicalId = false;
            bool HasPhysicalId = false;
            bool HasParentPhysicalId = false;
        };

        ExactDirectoryCreationPlanPreparationResult Failure(
            ExactDirectoryCreationPlanError code,
            ExactDirectoryCreationPlanStatus status = ExactDirectoryCreationPlanStatus::Blocked,
            ExactDirectoryCreationPlanMetrics metrics = {}) noexcept
        {
            ExactDirectoryCreationPlanPreparationResult result;
            result.Status = status;
            result.Failure = ExactDirectoryCreationPlanFailure{ code };
            result.Metrics = metrics;
            return result;
        }

        bool AddWithin(std::size_t& total, std::size_t amount, std::size_t limit) noexcept
        {
            if (total > limit || amount > limit - total) return false;
            total += amount;
            return true;
        }

        class CanonicalWriter final
        {
        public:
            explicit CanonicalWriter(std::size_t maximum) noexcept : m_maximum(maximum)
            {
                blake3_hasher_init(&m_hasher);
            }

            bool U8(std::uint8_t value) noexcept { return Raw(&value, sizeof(value)); }

            bool U32(std::uint32_t value) noexcept
            {
                std::array<std::uint8_t, 4> bytes{};
                for (std::size_t index = 0; index < bytes.size(); ++index)
                    bytes[index] = static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
                return Raw(bytes.data(), bytes.size());
            }

            bool U64(std::uint64_t value) noexcept
            {
                std::array<std::uint8_t, 8> bytes{};
                for (std::size_t index = 0; index < bytes.size(); ++index)
                    bytes[index] = static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
                return Raw(bytes.data(), bytes.size());
            }

            bool Text(std::string_view value) noexcept
            {
                return U64(static_cast<std::uint64_t>(value.size())) &&
                    Raw(value.data(), value.size());
            }

            bool HashValue(const Hash& value) noexcept
            {
                return Raw(value.Bytes().data(), value.Bytes().size());
            }

            bool OptionalText(bool present, std::string_view value) noexcept
            {
                return U8(present ? 1 : 0) && (!present || Text(value));
            }

            [[nodiscard]] bool Good() const noexcept { return m_good; }
            [[nodiscard]] std::size_t Size() const noexcept { return m_size; }

            Hash Finish() noexcept
            {
                std::array<std::byte, Hash::Size> bytes{};
                blake3_hasher_finalize(&m_hasher,
                    reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size());
                return Hash(bytes);
            }

        private:
            bool Raw(const void* data, std::size_t size) noexcept
            {
                if (!m_good || !AddWithin(m_size, size, m_maximum))
                {
                    m_good = false;
                    return false;
                }
                if (size != 0) blake3_hasher_update(&m_hasher, data, size);
                return true;
            }

            blake3_hasher m_hasher{};
            std::size_t m_maximum = 0;
            std::size_t m_size = 0;
            bool m_good = true;
        };

        bool WriteDesiredPolicy(CanonicalWriter& writer,
            const Application::Manifest::DesiredManifestValidationPolicy& policy) noexcept
        {
            return writer.U64(policy.MaxManifestBytes) &&
                writer.U32(policy.MaxResourcesAndRelationships) &&
                writer.U32(policy.MaxPathBytes) &&
                writer.U64(policy.MaxFileContentBytes) &&
                writer.U64(policy.MaxTotalContentBytes) &&
                writer.U32(policy.MaxNestingDepth) &&
                writer.U32(policy.MaxStructuralEvents) &&
                writer.U32(policy.MaxDiagnostics);
        }

        bool WriteScanLimits(CanonicalWriter& writer,
            const Filesystem::PhysicalSnapshotLimits& limits) noexcept
        {
            return writer.U64(limits.MaxEntries) && writer.U64(limits.MaxDepth) &&
                writer.U64(limits.MaxPathBytes) && writer.U64(limits.MaxFileBytes) &&
                writer.U64(limits.MaxAggregateBytes) && writer.U64(limits.MaxDiagnostics);
        }

        bool WritePreviewLimits(CanonicalWriter& writer,
            const Reconciliation::ReconciliationPreviewLimits& limits) noexcept
        {
            return writer.U64(limits.MaxEntries) && writer.U64(limits.MaxExcludedEntries) &&
                writer.U64(limits.MaxPathBytes) && writer.U64(limits.MaxTotalPathBytes) &&
                writer.U64(limits.MaxRetainedTextBytes) && writer.U64(limits.MaxFingerprintBytes) &&
                writer.U64(limits.MaxDiagnostics);
        }

        bool WritePlanLimits(CanonicalWriter& writer,
            const ExactDirectoryCreationPlanLimits& limits) noexcept
        {
            return writer.U64(limits.MaxPathBytes) && writer.U64(limits.MaxComponentBytes) &&
                writer.U64(limits.MaxPreviewEntries) && writer.U64(limits.MaxParentDirectories) &&
                writer.U64(limits.MaxPlanEntries) && writer.U64(limits.MaxMetadataBytes) &&
                writer.U64(limits.MaxCanonicalBytes);
        }

        bool WritePlanIdentity(CanonicalWriter& writer,
            const Application::Manifest::ValidatedDesiredManifest& desired,
            const Reconciliation::ReconciliationPreview& reviewed,
            const ExactDirectoryCreationPlanLimits& limits,
            std::string_view selectedPath,
            std::span<const PlanEntryView> entries,
            const ExactDirectoryCreationDeferredScope& deferred) noexcept
        {
            const auto& root = reviewed.RootIdentity();
            return writer.Text(PlanIdentityDomain) && writer.U32(1) &&
                writer.U32(desired.Version()) &&
                writer.U8(desired.HasExplicitLogicalRoot() ? 1 : 0) &&
                writer.U8(desired.IsExplicitEmptyIntent() ? 1 : 0) &&
                writer.HashValue(desired.RawManifestHash()) &&
                writer.Text(Application::Manifest::DesiredManifestValidationPolicyVersion) &&
                WriteDesiredPolicy(writer, desired.AppliedPolicy()) &&
                writer.HashValue(*reviewed.SemanticFingerprint()) &&
                writer.Text(Reconciliation::ReconciliationPreview::FingerprintVersion()) &&
                writer.Text(reviewed.ScanPolicyVersion()) && writer.Text(root.Version) &&
                writer.Text(root.CanonicalPath) && writer.Text(root.PhysicalId) &&
                WriteScanLimits(writer, reviewed.AppliedScanLimits()) &&
                WritePreviewLimits(writer, reviewed.AppliedPreviewLimits()) &&
                WritePlanLimits(writer, limits) && writer.Text(selectedPath) &&
                writer.U8(static_cast<std::uint8_t>(ManifestResourceKind::Directory)) &&
                writer.U64(static_cast<std::uint64_t>(entries.size())) &&
                [&]() noexcept
                {
                    for (const auto& entry : entries)
                    {
                        if (!writer.Text(entry.Path) || !writer.Text(entry.ParentPath) ||
                            !writer.U8(static_cast<std::uint8_t>(entry.Provenance)) ||
                            !writer.OptionalText(entry.HasLogicalId, entry.LogicalId) ||
                            !writer.U8(static_cast<std::uint8_t>(entry.Disposition)) ||
                            !writer.U8(static_cast<std::uint8_t>(entry.Disposition ==
                                ExactDirectoryCreationPlanDisposition::AlreadyObservedDirectory
                                    ? ExactDirectoryCreationPreimageState::NotApplicable
                                    : ExactDirectoryCreationPreimageState::Absent)) ||
                            !writer.U8(static_cast<std::uint8_t>(entry.Disposition ==
                                ExactDirectoryCreationPlanDisposition::AlreadyObservedDirectory
                                    ? ExactDirectoryCreationSnapshotObservation::ObservedDirectory
                                    : ExactDirectoryCreationSnapshotObservation::NotObservedInSnapshot)) ||
                            !writer.OptionalText(entry.HasPhysicalId, entry.PhysicalId) ||
                            !writer.OptionalText(entry.HasParentPhysicalId, entry.ParentPhysicalId))
                            return false;
                    }
                    return true;
                }() &&
                writer.U64(deferred.PreviewEntries) && writer.U64(deferred.SelectedClosureEntries) &&
                writer.U64(deferred.DeferredDirectoryCreateCandidates) &&
                writer.U64(deferred.DeferredFileCreateCandidates) &&
                writer.U64(deferred.DeferredUpdateCandidates) &&
                writer.U64(deferred.DeferredUnchangedEntries) &&
                writer.U64(deferred.InformationalUnmanagedExtras) &&
                writer.U64(deferred.InformationalScopeExclusions);
        }

        const ReconciliationPreviewEntry* FindPreviewEntry(
            const std::vector<ReconciliationPreviewEntry>& entries,
            std::string_view path) noexcept
        {
            const auto found = std::lower_bound(entries.begin(), entries.end(), path,
                [](const ReconciliationPreviewEntry& entry, std::string_view sought)
                {
                    return Detail::CompareFolded(entry.RelativePath, sought) < 0;
                });
            if (found == entries.end() || Detail::CompareFolded(found->RelativePath, path) != 0)
                return nullptr;
            return &*found;
        }

        bool IsC2ReservedDevice(std::string_view component) noexcept
        {
            const auto dot = component.find('.');
            const auto stem = component.substr(0, dot);
            if (Detail::CompareFolded(stem, "con") == 0 ||
                Detail::CompareFolded(stem, "prn") == 0 ||
                Detail::CompareFolded(stem, "aux") == 0 ||
                Detail::CompareFolded(stem, "nul") == 0 ||
                Detail::CompareFolded(stem, "conin$") == 0 ||
                Detail::CompareFolded(stem, "conout$") == 0 ||
                Detail::CompareFolded(stem, "clock$") == 0)
                return true;
            return stem.size() == 4 &&
                (Detail::CompareFolded(stem.substr(0, 3), "com") == 0 ||
                    Detail::CompareFolded(stem.substr(0, 3), "lpt") == 0) &&
                stem[3] >= '1' && stem[3] <= '9';
        }

        // Mirrors the Ready C2 builder's path profile. The plan's caller-
        // lowered selected-path/component caps do not apply to deferred rows.
        bool IsSafeC2RelativePath(std::string_view path, std::size_t maxPathBytes,
            std::size_t& componentCount) noexcept
        {
            componentCount = 0;
            if (path.empty() || path.size() > maxPathBytes || path.front() == '/' ||
                path.back() == '/' || path.find('\\') != std::string_view::npos ||
                path.find(':') != std::string_view::npos)
                return false;
            std::size_t start = 0;
            while (start < path.size())
            {
                const auto slash = path.find('/', start);
                const auto stop = slash == std::string_view::npos ? path.size() : slash;
                const auto component = path.substr(start, stop - start);
                if (component.empty() || component.size() > HardMaxComponentBytes ||
                    component == "." || component == ".." ||
                    component.back() == '.' || component.back() == ' ' ||
                    IsC2ReservedDevice(component))
                    return false;
                for (const unsigned char character : component)
                    if (character >= 0x7f || character < 0x20 || character == '<' ||
                        character == '>' || character == '"' || character == '|' ||
                        character == '?' || character == '*' || character == '~')
                        return false;
                if (Detail::CompareFolded(component, ".git") == 0 ||
                    Detail::CompareFolded(component, ".bootstrapforge") == 0 ||
                    Detail::IsRecoveryArtifactComponent(component))
                    return false;
                ++componentCount;
                if (slash == std::string_view::npos) break;
                start = slash + 1;
            }
            return true;
        }

        bool HasNoCurrentObject(const Reconciliation::ReconciliationPreviewState& state) noexcept
        {
            return !state.CurrentKind && !state.CurrentLogicalId && !state.CurrentPhysicalId &&
                !state.CurrentRawSizeBytes && !state.CurrentRawBlake3;
        }

        bool HasNoDesiredObject(const Reconciliation::ReconciliationPreviewState& state) noexcept
        {
            return !state.DesiredKind && !state.DesiredLogicalId && !state.DesiredRawSizeBytes &&
                !state.DesiredRawBlake3 && !state.DesiredIsImplicitDirectory;
        }

        bool ResourcePathExact(std::string_view manifestPath, std::string_view relativePath) noexcept
        {
            return manifestPath.size() == relativePath.size() + 1 &&
                manifestPath.front() == '/' && manifestPath.substr(1) == relativePath;
        }

        bool ResourcePathFolded(std::string_view manifestPath, std::string_view relativePath) noexcept
        {
            return manifestPath.size() == relativePath.size() + 1 && manifestPath.front() == '/' &&
                Detail::CompareFolded(manifestPath.substr(1), relativePath) == 0;
        }

        bool ResourceIsDescendantExact(
            std::string_view manifestPath,
            std::string_view parentRelativePath) noexcept
        {
            return manifestPath.size() > parentRelativePath.size() + 2 &&
                manifestPath.front() == '/' && manifestPath[parentRelativePath.size() + 1] == '/' &&
                manifestPath.substr(1, parentRelativePath.size()) == parentRelativePath;
        }

        bool ResourceIsDescendantFolded(
            std::string_view manifestPath,
            std::string_view parentRelativePath) noexcept
        {
            return manifestPath.size() > parentRelativePath.size() + 2 &&
                manifestPath.front() == '/' && manifestPath[parentRelativePath.size() + 1] == '/' &&
                Detail::CompareFolded(manifestPath.substr(1, parentRelativePath.size()),
                    parentRelativePath) == 0;
        }

        bool HasCurrentObject(const Reconciliation::ReconciliationPreviewState& state) noexcept
        {
            return state.CurrentKind.has_value() || state.CurrentLogicalId.has_value() ||
                state.CurrentPhysicalId.has_value() || state.CurrentRawSizeBytes.has_value() ||
                state.CurrentRawBlake3.has_value();
        }

        bool ValidatePreviewEntryShape(const ReconciliationPreviewEntry& entry) noexcept
        {
            using Destination = Reconciliation::ReconciliationDestinationObservation;
            using Reason = Reconciliation::ReconciliationPreviewReason;
            const auto& state = entry.State;
            switch (entry.Action)
            {
            case ReconciliationPreviewAction::CreateCandidate:
                return entry.Reason == Reason::NotObservedInSnapshot &&
                    entry.DestinationObservation == Destination::NotObservedInSnapshot &&
                    !entry.RelatedPath && state.DesiredKind.has_value() &&
                    !HasCurrentObject(state) &&
                    ((*state.DesiredKind == ManifestResourceKind::Directory &&
                        !state.DesiredRawSizeBytes && !state.DesiredRawBlake3) ||
                     (*state.DesiredKind == ManifestResourceKind::File &&
                        state.DesiredLogicalId && state.DesiredRawSizeBytes && state.DesiredRawBlake3 &&
                        !state.DesiredIsImplicitDirectory));
            case ReconciliationPreviewAction::UpdateCandidate:
                return entry.Reason == Reason::FileContentDiffers &&
                    entry.DestinationObservation == Destination::NotApplicable &&
                    !entry.RelatedPath && state.DesiredKind == ManifestResourceKind::File &&
                    state.CurrentKind == Domain::Models::ResourceKind::File &&
                    state.DesiredLogicalId && state.DesiredRawSizeBytes && state.DesiredRawBlake3 &&
                    state.CurrentRawSizeBytes && state.CurrentRawBlake3 &&
                    (state.DesiredRawSizeBytes != state.CurrentRawSizeBytes ||
                        state.DesiredRawBlake3 != state.CurrentRawBlake3);
            case ReconciliationPreviewAction::Unchanged:
                if (entry.Reason != Reason::None ||
                    entry.DestinationObservation != Destination::NotApplicable || entry.RelatedPath ||
                    !state.DesiredKind || !state.CurrentKind) return false;
                if (*state.DesiredKind == ManifestResourceKind::Directory)
                    return *state.CurrentKind == Domain::Models::ResourceKind::Directory &&
                        state.CurrentPhysicalId.has_value();
                return *state.DesiredKind == ManifestResourceKind::File &&
                    *state.CurrentKind == Domain::Models::ResourceKind::File &&
                    state.DesiredLogicalId && state.DesiredRawSizeBytes && state.DesiredRawBlake3 &&
                    state.CurrentRawSizeBytes == state.DesiredRawSizeBytes &&
                    state.CurrentRawBlake3 == state.DesiredRawBlake3;
            case ReconciliationPreviewAction::UnmanagedExtra:
                return entry.Reason == Reason::None &&
                    entry.DestinationObservation == Destination::NotApplicable && !entry.RelatedPath &&
                    HasNoDesiredObject(state) && state.CurrentKind && state.CurrentPhysicalId;
            case ReconciliationPreviewAction::Conflict:
            default:
                return false;
            }
        }

        bool IsInClosure(std::string_view path, std::span<const std::string_view> closure) noexcept
        {
            return std::any_of(closure.begin(), closure.end(),
                [path](std::string_view candidate) { return path == candidate; });
        }

        bool MeasureBindingText(const Reconciliation::ReconciliationPreview& reviewed,
            std::size_t& bytes, std::size_t limit) noexcept
        {
            bytes = 0;
            const auto& root = reviewed.RootIdentity();
            return AddWithin(bytes, root.Version.size(), limit) &&
                AddWithin(bytes, root.CanonicalPath.size(), limit) &&
                AddWithin(bytes, root.PhysicalId.size(), limit) &&
                AddWithin(bytes, Application::Manifest::DesiredManifestValidationPolicyVersion.size(), limit) &&
                AddWithin(bytes, Reconciliation::ReconciliationPreview::FingerprintVersion().size(), limit) &&
                AddWithin(bytes, reviewed.ScanPolicyVersion().size(), limit);
        }

        bool MeasureEntryText(const PlanEntryView& entry,
            std::size_t& bytes, std::size_t limit) noexcept
        {
            return AddWithin(bytes, entry.Path.size(), limit) &&
                AddWithin(bytes, entry.ParentPath.size(), limit) &&
                (!entry.HasLogicalId || AddWithin(bytes, entry.LogicalId.size(), limit)) &&
                (!entry.HasPhysicalId || AddWithin(bytes, entry.PhysicalId.size(), limit)) &&
                (!entry.HasParentPhysicalId || AddWithin(bytes, entry.ParentPhysicalId.size(), limit));
        }

        ExactDirectoryCreationPlanBinding MakeBinding(
            const Application::Manifest::ValidatedDesiredManifest& desired,
            const Reconciliation::ReconciliationPreview& reviewed)
        {
            ExactDirectoryCreationPlanBinding binding;
            binding.DesiredManifestVersion = desired.Version();
            binding.HasExplicitLogicalRoot = desired.HasExplicitLogicalRoot();
            binding.IsExplicitEmptyIntent = desired.IsExplicitEmptyIntent();
            binding.RawManifestHash = desired.RawManifestHash();
            binding.DesiredManifestPolicyVersion.assign(
                Application::Manifest::DesiredManifestValidationPolicyVersion);
            binding.DesiredValidationLimits = desired.AppliedPolicy();
            binding.C2SemanticFingerprint = *reviewed.SemanticFingerprint();
            binding.C2FingerprintVersion.assign(Reconciliation::ReconciliationPreview::FingerprintVersion());
            binding.ScanPolicyVersion.assign(reviewed.ScanPolicyVersion());
            binding.ReviewedRoot = reviewed.RootIdentity();
            binding.ScanLimits = reviewed.AppliedScanLimits();
            binding.PreviewLimits = reviewed.AppliedPreviewLimits();
            return binding;
        }

        bool IsValidPhysicalId(std::string_view id, std::string_view rootId) noexcept
        {
            return Detail::IsPhysicalId(id) && Detail::SameVolume(id, rootId) && id != rootId;
        }
    }

    PreparedExactDirectoryCreationPlan::PreparedExactDirectoryCreationPlan(
        PreparedExactDirectoryCreationPlan&& other) noexcept
        : m_ready(std::exchange(other.m_ready, false)),
          m_planIdentity(other.m_planIdentity),
          m_binding(std::move(other.m_binding)),
          m_limits(other.m_limits),
          m_selectedRelativePath(std::move(other.m_selectedRelativePath)),
          m_entries(std::move(other.m_entries)),
          m_deferredScope(other.m_deferredScope),
          m_metrics(other.m_metrics)
    {
        other.Invalidate();
    }

    PreparedExactDirectoryCreationPlan& PreparedExactDirectoryCreationPlan::operator=(
        PreparedExactDirectoryCreationPlan&& other) noexcept
    {
        if (this != &other)
        {
            Invalidate();
            m_ready = std::exchange(other.m_ready, false);
            m_planIdentity = other.m_planIdentity;
            m_binding = std::move(other.m_binding);
            m_limits = other.m_limits;
            m_selectedRelativePath = std::move(other.m_selectedRelativePath);
            m_entries = std::move(other.m_entries);
            m_deferredScope = other.m_deferredScope;
            m_metrics = other.m_metrics;
            other.Invalidate();
        }
        return *this;
    }

    bool PreparedExactDirectoryCreationPlan::IsReady() const noexcept
    {
        const std::size_t entryCount = m_entries.size();
        const std::size_t dispositionCount = m_metrics.AlreadyObservedDirectories +
            m_metrics.CreateCandidates + m_metrics.DependentCreateCandidates;
        const std::size_t provenanceCount = m_metrics.ExplicitDirectories +
            m_metrics.ImplicitDirectories;
        return m_ready && !m_selectedRelativePath.empty() &&
            ExactDirectoryCreationPlanPreparer::LimitsAreValid(m_limits) &&
            m_binding.DesiredManifestVersion == 1 &&
            !m_binding.IsExplicitEmptyIntent &&
            m_binding.DesiredManifestPolicyVersion ==
                Application::Manifest::DesiredManifestValidationPolicyVersion &&
            m_binding.C2FingerprintVersion == Reconciliation::ReconciliationPreview::FingerprintVersion() &&
            m_binding.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            Filesystem::PhysicalFilesystemScanner::AreLimitsValid(m_binding.ScanLimits) &&
            Reconciliation::ReconciliationPreviewBuilder::AreLimitsValid(m_binding.PreviewLimits) &&
            !m_binding.RawManifestHash.IsEmpty() && !m_binding.C2SemanticFingerprint.IsEmpty() &&
            !m_binding.ReviewedRoot.CanonicalPath.empty() && !m_binding.ReviewedRoot.PhysicalId.empty() &&
            Detail::IsSafeRootIdentity(m_binding.ReviewedRoot) &&
            m_binding.DesiredValidationLimits.MaxPathBytes > 1 &&
            m_selectedRelativePath.size() < m_binding.DesiredValidationLimits.MaxPathBytes &&
            m_selectedRelativePath.size() <= m_binding.ScanLimits.MaxPathBytes &&
            m_selectedRelativePath.size() <= m_binding.PreviewLimits.MaxPathBytes &&
            entryCount <= m_limits.MaxPlanEntries &&
            entryCount <= m_limits.MaxParentDirectories + 1 &&
            entryCount <= m_binding.ScanLimits.MaxDepth &&
            entryCount <= m_binding.PreviewLimits.MaxEntries &&
            ExactDirectoryCreationPlanPreparer::IsSafeSelectedRelativePath(
                m_selectedRelativePath, m_limits) &&
            !m_planIdentity.IsEmpty() &&
            entryCount != 0 && entryCount == m_metrics.PlanEntries &&
            m_deferredScope.SelectedClosureEntries == entryCount &&
            m_deferredScope.PreviewEntries >= entryCount &&
            m_metrics.PreviewEntriesExamined == m_deferredScope.PreviewEntries &&
            m_deferredScope.PreviewEntries <= m_limits.MaxPreviewEntries &&
            m_deferredScope.PreviewEntries <= m_binding.PreviewLimits.MaxEntries &&
            provenanceCount == entryCount && dispositionCount == entryCount &&
            m_deferredScope.PreviewEntries - entryCount ==
                m_deferredScope.DeferredDirectoryCreateCandidates +
                m_deferredScope.DeferredFileCreateCandidates +
                m_deferredScope.DeferredUpdateCandidates +
                m_deferredScope.DeferredUnchangedEntries +
                m_deferredScope.InformationalUnmanagedExtras &&
            m_metrics.MetadataBytes <= m_limits.MaxMetadataBytes &&
            m_metrics.CanonicalIdentityBytes != 0 &&
            m_metrics.CanonicalIdentityBytes <= m_limits.MaxCanonicalBytes &&
            m_entries.back().RelativePath == m_selectedRelativePath &&
            (m_metrics.CreateCandidates + m_metrics.DependentCreateCandidates) > 0 &&
            !m_metrics.NativeIoPerformed;
    }

    void PreparedExactDirectoryCreationPlan::Invalidate() noexcept
    {
        m_ready = false;
        m_planIdentity = {};
        m_binding = {};
        m_limits = {};
        m_selectedRelativePath.clear();
        m_entries.clear();
        m_deferredScope = {};
        m_metrics = {};
    }

    ExactDirectoryCreationNoOp::ExactDirectoryCreationNoOp(
        ExactDirectoryCreationNoOp&& other) noexcept
        : m_valid(std::exchange(other.m_valid, false)),
          m_binding(std::move(other.m_binding)),
          m_limits(other.m_limits),
          m_selectedRelativePath(std::move(other.m_selectedRelativePath)),
          m_observedPhysicalId(std::move(other.m_observedPhysicalId)),
          m_desiredProvenance(other.m_desiredProvenance),
          m_desiredLogicalId(std::move(other.m_desiredLogicalId)),
          m_deferredScope(other.m_deferredScope)
    {
        other.Invalidate();
    }

    ExactDirectoryCreationNoOp& ExactDirectoryCreationNoOp::operator=(
        ExactDirectoryCreationNoOp&& other) noexcept
    {
        if (this != &other)
        {
            Invalidate();
            m_valid = std::exchange(other.m_valid, false);
            m_binding = std::move(other.m_binding);
            m_limits = other.m_limits;
            m_selectedRelativePath = std::move(other.m_selectedRelativePath);
            m_observedPhysicalId = std::move(other.m_observedPhysicalId);
            m_desiredProvenance = other.m_desiredProvenance;
            m_desiredLogicalId = std::move(other.m_desiredLogicalId);
            m_deferredScope = other.m_deferredScope;
            other.Invalidate();
        }
        return *this;
    }

    bool ExactDirectoryCreationNoOp::IsValid() const noexcept
    {
        return m_valid && ExactDirectoryCreationPlanPreparer::LimitsAreValid(m_limits) &&
            !m_selectedRelativePath.empty() &&
            !m_observedPhysicalId.empty() && !m_binding.C2SemanticFingerprint.IsEmpty() &&
            m_binding.DesiredManifestVersion == 1 &&
            !m_binding.RawManifestHash.IsEmpty() &&
            m_binding.DesiredManifestPolicyVersion ==
                Application::Manifest::DesiredManifestValidationPolicyVersion &&
            m_binding.C2FingerprintVersion == Reconciliation::ReconciliationPreview::FingerprintVersion() &&
            m_binding.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            Detail::IsSafeRootIdentity(m_binding.ReviewedRoot) &&
            ExactDirectoryCreationPlanPreparer::IsSafeSelectedRelativePath(
                m_selectedRelativePath, m_limits) &&
            ((m_desiredProvenance == ExactDirectoryCreationDesiredProvenance::ExplicitDirectory &&
                m_desiredLogicalId && !m_desiredLogicalId->empty()) ||
             (m_desiredProvenance == ExactDirectoryCreationDesiredProvenance::ImplicitDirectory &&
                !m_desiredLogicalId)) &&
            m_deferredScope.PreviewEntries >= m_deferredScope.SelectedClosureEntries &&
            m_deferredScope.SelectedClosureEntries > 0 &&
            m_deferredScope.PreviewEntries - m_deferredScope.SelectedClosureEntries ==
                m_deferredScope.DeferredDirectoryCreateCandidates +
                m_deferredScope.DeferredFileCreateCandidates +
                m_deferredScope.DeferredUpdateCandidates + m_deferredScope.DeferredUnchangedEntries +
                m_deferredScope.InformationalUnmanagedExtras &&
            IsValidPhysicalId(m_observedPhysicalId, m_binding.ReviewedRoot.PhysicalId);
    }

    void ExactDirectoryCreationNoOp::Invalidate() noexcept
    {
        m_valid = false;
        m_binding = {};
        m_limits = {};
        m_selectedRelativePath.clear();
        m_observedPhysicalId.clear();
        m_desiredProvenance = ExactDirectoryCreationDesiredProvenance::ImplicitDirectory;
        m_desiredLogicalId.reset();
        m_deferredScope = {};
    }

    bool ExactDirectoryCreationPlanPreparer::LimitsAreValid(
        const ExactDirectoryCreationPlanLimits& limits) noexcept
    {
        return limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
            limits.MaxComponentBytes > 0 && limits.MaxComponentBytes <= HardMaxComponentBytes &&
            limits.MaxPreviewEntries <= HardMaxPreviewEntries &&
            limits.MaxParentDirectories <= HardMaxParentDirectories &&
            limits.MaxPlanEntries <= HardMaxPlanEntries &&
            limits.MaxMetadataBytes <= HardMaxMetadataBytes &&
            limits.MaxCanonicalBytes <= HardMaxCanonicalBytes;
    }

    bool ExactDirectoryCreationPlanPreparer::IsSafeSelectedRelativePath(
        std::string_view selectedRelativePath,
        const ExactDirectoryCreationPlanLimits& limits) noexcept
    {
        if (!LimitsAreValid(limits)) return false;
        bool reserved = false;
        std::size_t components = 0;
        const Filesystem::PhysicalSnapshotLimits scanLimits;
        const Reconciliation::ReconciliationPreviewLimits previewLimits;
        return Detail::IsSafeRelativePath(selectedRelativePath, limits.MaxPathBytes,
                limits.MaxComponentBytes, reserved, components) &&
            selectedRelativePath.size() <= scanLimits.MaxPathBytes &&
            selectedRelativePath.size() <= previewLimits.MaxPathBytes &&
            components <= scanLimits.MaxDepth;
    }

    ExactDirectoryCreationPlanPreparationResult ExactDirectoryCreationPlanPreparer::Prepare(
        const Application::Manifest::DesiredManifestValidationResult& desiredResult,
        const Reconciliation::ReconciliationPreview& reviewed,
        std::string_view selectedRelativePath,
        const ExactDirectoryCreationPlanLimits& limits) const
    {
        ExactDirectoryCreationPlanPreparationResult outcome;
        try
        {
            const auto fail = [&](ExactDirectoryCreationPlanError error,
                ExactDirectoryCreationPlanStatus status = ExactDirectoryCreationPlanStatus::Blocked)
            {
                outcome.Status = status;
                outcome.Failure = ExactDirectoryCreationPlanFailure{ error };
                outcome.Plan.reset();
                outcome.NoOp.reset();
                return std::move(outcome);
            };

            if (!LimitsAreValid(limits))
                return fail(ExactDirectoryCreationPlanError::InvalidLimits);

            const auto desiredStatus = desiredResult.Status();
            if (desiredStatus != Application::Manifest::DesiredManifestValidationStatus::Ready)
            {
                if (desiredStatus == Application::Manifest::DesiredManifestValidationStatus::Incomplete)
                    return fail(ExactDirectoryCreationPlanError::DesiredEvidenceIncomplete,
                        ExactDirectoryCreationPlanStatus::Incomplete);
                if (desiredStatus == Application::Manifest::DesiredManifestValidationStatus::Unsupported)
                    return fail(ExactDirectoryCreationPlanError::DesiredEvidenceUnsupported,
                        ExactDirectoryCreationPlanStatus::Unsupported);
                return fail(ExactDirectoryCreationPlanError::DesiredEvidenceNotReady);
            }
            const auto* desired = desiredResult.Desired();
            if (desired == nullptr || !desired->IsValid())
                return fail(ExactDirectoryCreationPlanError::DesiredEvidenceNotReady);
            if (desired->Version() != 1)
                return fail(ExactDirectoryCreationPlanError::UnsupportedManifestVersion,
                    ExactDirectoryCreationPlanStatus::Unsupported);
            if (!desired->Relationships().empty())
                return fail(ExactDirectoryCreationPlanError::RelationshipsUnsupported,
                    ExactDirectoryCreationPlanStatus::Unsupported);
            const bool actuallyEmpty = desired->Resources().empty() && desired->Relationships().empty();
            if (desired->IsExplicitEmptyIntent() != actuallyEmpty)
                return fail(ExactDirectoryCreationPlanError::DesiredEvidenceNotReady);
            if (actuallyEmpty)
                return fail(ExactDirectoryCreationPlanError::EmptyIntent);
            const std::size_t expectedDeclarations = desired->Resources().size() +
                (desired->HasExplicitLogicalRoot() ? 1u : 0u);
            if (static_cast<std::uint64_t>(expectedDeclarations) >
                    desired->AppliedPolicy().MaxResourcesAndRelationships ||
                desired->DesiredContentBytesRetained() > desired->AppliedPolicy().MaxTotalContentBytes ||
                desiredResult.Metrics().ResourceDeclarations != expectedDeclarations ||
                desiredResult.Metrics().RelationshipDeclarations != desired->Relationships().size() ||
                desiredResult.Metrics().DesiredContentBytesRetained != desired->DesiredContentBytesRetained())
                return fail(ExactDirectoryCreationPlanError::DesiredEvidenceNotReady);

            const auto previewStatus = reviewed.Status();
            if (previewStatus != Reconciliation::ReconciliationPreviewStatus::Ready ||
                !reviewed.IsValid() || !reviewed.SemanticFingerprint())
            {
                if (previewStatus == Reconciliation::ReconciliationPreviewStatus::Incomplete)
                    return fail(ExactDirectoryCreationPlanError::PreviewNotReady,
                        ExactDirectoryCreationPlanStatus::Incomplete);
                if (previewStatus == Reconciliation::ReconciliationPreviewStatus::Unsupported)
                    return fail(ExactDirectoryCreationPlanError::PreviewNotReady,
                        ExactDirectoryCreationPlanStatus::Unsupported);
                return fail(ExactDirectoryCreationPlanError::PreviewNotReady);
            }
            if (reviewed.ScanPolicyVersion() != Filesystem::PhysicalSnapshotPolicyVersion)
                return fail(ExactDirectoryCreationPlanError::UnsupportedScanPolicy,
                    ExactDirectoryCreationPlanStatus::Unsupported);
            if (!Detail::IsSafeRootIdentity(reviewed.RootIdentity()))
                return fail(ExactDirectoryCreationPlanError::InvalidRootIdentity);
            if (!Filesystem::PhysicalFilesystemScanner::AreLimitsValid(reviewed.AppliedScanLimits()) ||
                !Reconciliation::ReconciliationPreviewBuilder::AreLimitsValid(
                    reviewed.AppliedPreviewLimits()))
                return fail(ExactDirectoryCreationPlanError::InvalidAppliedLimits);
            if (!reviewed.RawManifestHash() ||
                *reviewed.RawManifestHash() != desired->RawManifestHash())
                return fail(ExactDirectoryCreationPlanError::RawManifestMismatch);
            if (desired->RawManifestHash().IsEmpty() || reviewed.SemanticFingerprint()->IsEmpty())
                return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
            const auto& desiredPolicy = desired->AppliedPolicy();
            if (desiredPolicy.MaxPathBytes == 0 || desiredPolicy.MaxPathBytes > HardMaxPathBytes)
                return fail(ExactDirectoryCreationPlanError::InvalidAppliedLimits);

            const auto& entries = reviewed.Entries();
            if (entries.empty() || entries.size() > limits.MaxPreviewEntries ||
                entries.size() > reviewed.AppliedPreviewLimits().MaxEntries)
            {
                return fail(ExactDirectoryCreationPlanError::PreviewEntryLimitExceeded);
            }
            if (reviewed.Metrics().EntriesProduced != entries.size() ||
                reviewed.Metrics().ScopeExclusions != reviewed.Exclusions().size() ||
                reviewed.Exclusions().size() > reviewed.AppliedPreviewLimits().MaxExcludedEntries ||
                reviewed.Metrics().RetainedTextBytes > reviewed.AppliedPreviewLimits().MaxRetainedTextBytes ||
                reviewed.Metrics().FingerprintBytesEncoded > reviewed.AppliedPreviewLimits().MaxFingerprintBytes)
                return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);

            if (!IsSafeSelectedRelativePath(selectedRelativePath, limits) ||
                selectedRelativePath.size() + 1 > desiredPolicy.MaxPathBytes ||
                selectedRelativePath.size() > reviewed.AppliedScanLimits().MaxPathBytes ||
                selectedRelativePath.size() > reviewed.AppliedPreviewLimits().MaxPathBytes)
                return fail(ExactDirectoryCreationPlanError::UnsafeSelectedPath);

            std::array<std::string_view, HardMaxPlanEntries> closure{};
            std::size_t closureCount = 0;
            std::size_t componentStart = 0;
            for (;;)
            {
                const auto slash = selectedRelativePath.find('/', componentStart);
                const auto stop = slash == std::string_view::npos ? selectedRelativePath.size() : slash;
                if (closureCount >= closure.size())
                    return fail(ExactDirectoryCreationPlanError::PlanEntryLimitExceeded);
                closure[closureCount++] = selectedRelativePath.substr(0, stop);
                if (slash == std::string_view::npos) break;
                componentStart = slash + 1;
            }
            const std::size_t parentCount = closureCount - 1;
            if (parentCount > limits.MaxParentDirectories)
                return fail(ExactDirectoryCreationPlanError::ParentLimitExceeded);
            if (closureCount > reviewed.AppliedScanLimits().MaxDepth)
                return fail(ExactDirectoryCreationPlanError::SelectedClosureDepthLimitExceeded);
            if (closureCount > limits.MaxPlanEntries)
                return fail(ExactDirectoryCreationPlanError::PlanEntryLimitExceeded);

            std::array<DesiredDirectoryView, HardMaxPlanEntries> desiredDirectories{};
            for (std::size_t index = 0; index < closureCount; ++index)
            {
                const auto path = closure[index];
                const DesiredManifestResource* explicitResource = nullptr;
                bool foldedExplicit = false;
                bool descendantExact = false;
                bool descendantCaseMismatch = false;
                for (const auto& resource : desired->Resources())
                {
                    if (resource.Path.size() > desiredPolicy.MaxPathBytes ||
                        resource.Path.size() < 2 || resource.Path.front() != '/')
                        return fail(ExactDirectoryCreationPlanError::DesiredPathEvidenceInconsistent);
                    if (ResourcePathExact(resource.Path, path)) explicitResource = &resource;
                    else if (ResourcePathFolded(resource.Path, path)) foldedExplicit = true;
                    if (ResourceIsDescendantExact(resource.Path, path)) descendantExact = true;
                    else if (ResourceIsDescendantFolded(resource.Path, path)) descendantCaseMismatch = true;
                }
                if (foldedExplicit || descendantCaseMismatch)
                    return fail(ExactDirectoryCreationPlanError::SelectedPathCaseMismatch);
                if (explicitResource != nullptr)
                {
                    if (explicitResource->Kind != ManifestResourceKind::Directory)
                    {
                        if (index + 1 == closureCount)
                            return fail(ExactDirectoryCreationPlanError::SelectedResourceNotDirectory);
                        return fail(ExactDirectoryCreationPlanError::DesiredPathEvidenceInconsistent);
                    }
                    if (explicitResource->Id.empty() || !Detail::IsValidUtf8(explicitResource->Id, true))
                        return fail(ExactDirectoryCreationPlanError::DesiredPathEvidenceInconsistent);
                    desiredDirectories[index] = { path, explicitResource->Id,
                        ExactDirectoryCreationDesiredProvenance::ExplicitDirectory, true };
                }
                else
                {
                    if (!descendantExact)
                    {
                        if (index + 1 == closureCount)
                            return fail(ExactDirectoryCreationPlanError::SelectedDirectoryNotDeclaredOrImplicit);
                        return fail(ExactDirectoryCreationPlanError::DesiredPathEvidenceInconsistent);
                    }
                    desiredDirectories[index] = { path, {},
                        ExactDirectoryCreationDesiredProvenance::ImplicitDirectory, false };
                }
            }

            std::array<const ReconciliationPreviewEntry*, HardMaxPlanEntries> closureEntries{};
            std::array<PlanEntryView, HardMaxPlanEntries> planViews{};
            std::array<std::string_view, HardMaxPlanEntries> existingIds{};
            std::size_t existingIdCount = 0;
            bool missingParentSeen = false;
            bool allExisting = true;
            for (std::size_t index = 0; index < closureCount; ++index)
            {
                const auto path = closure[index];
                const auto* entry = FindPreviewEntry(entries, path);
                if (entry == nullptr)
                    return fail(index + 1 == closureCount
                            ? ExactDirectoryCreationPlanError::SelectedPreviewEntryMissing
                            : ExactDirectoryCreationPlanError::ParentPreviewEntryMissing);
                if (entry->RelativePath != path)
                    return fail(index + 1 == closureCount
                            ? ExactDirectoryCreationPlanError::SelectedPathCaseMismatch
                            : ExactDirectoryCreationPlanError::ParentPathCaseMismatch);
                if (entry->RelativePath.size() > reviewed.AppliedPreviewLimits().MaxPathBytes ||
                    !ValidatePreviewEntryShape(*entry) || !entry->State.DesiredKind ||
                    *entry->State.DesiredKind != ManifestResourceKind::Directory ||
                    entry->State.DesiredLogicalId.has_value() != desiredDirectories[index].HasLogicalId ||
                    (desiredDirectories[index].HasLogicalId &&
                        *entry->State.DesiredLogicalId != desiredDirectories[index].LogicalId) ||
                    entry->State.DesiredIsImplicitDirectory !=
                        (desiredDirectories[index].Provenance ==
                            ExactDirectoryCreationDesiredProvenance::ImplicitDirectory))
                    return fail(ExactDirectoryCreationPlanError::PreviewEntryStateMismatch);

                PlanEntryView& view = planViews[index];
                view.Path = path;
                view.ParentPath = index == 0 ? std::string_view{} : closure[index - 1];
                view.LogicalId = desiredDirectories[index].LogicalId;
                view.HasLogicalId = desiredDirectories[index].HasLogicalId;
                view.Provenance = desiredDirectories[index].Provenance;
                if (index == 0)
                {
                    view.ParentPhysicalId = reviewed.RootIdentity().PhysicalId;
                    view.HasParentPhysicalId = true;
                }
                else if (!missingParentSeen)
                {
                    // The parent identity comes from the preceding C2 row.
                    if (closureEntries[index - 1] == nullptr ||
                        !closureEntries[index - 1]->State.CurrentPhysicalId)
                        return fail(ExactDirectoryCreationPlanError::ParentPhysicalIdentityInvalid);
                    view.ParentPhysicalId = *closureEntries[index - 1]->State.CurrentPhysicalId;
                    view.HasParentPhysicalId = true;
                }

                if (entry->Action == ReconciliationPreviewAction::Unchanged)
                {
                    if (missingParentSeen || !entry->State.CurrentPhysicalId ||
                        !IsValidPhysicalId(*entry->State.CurrentPhysicalId,
                            reviewed.RootIdentity().PhysicalId))
                        return fail(ExactDirectoryCreationPlanError::ParentNotObservedDirectory);
                    const auto physicalId = std::string_view(*entry->State.CurrentPhysicalId);
                    for (std::size_t prior = 0; prior < existingIdCount; ++prior)
                        if (existingIds[prior] == physicalId)
                            return fail(ExactDirectoryCreationPlanError::DuplicateParentIdentity);
                    existingIds[existingIdCount++] = physicalId;
                    view.PhysicalId = physicalId;
                    view.HasPhysicalId = true;
                    view.Disposition = ExactDirectoryCreationPlanDisposition::AlreadyObservedDirectory;
                }
                else if (entry->Action == ReconciliationPreviewAction::CreateCandidate)
                {
                    allExisting = false;
                    if (HasCurrentObject(entry->State))
                        return fail(ExactDirectoryCreationPlanError::PreviewEntryStateMismatch);
                    view.Disposition = missingParentSeen
                        ? ExactDirectoryCreationPlanDisposition::DependentCreateCandidate
                        : ExactDirectoryCreationPlanDisposition::CreateCandidate;
                    missingParentSeen = true;
                }
                else
                {
                    return fail(ExactDirectoryCreationPlanError::PreviewEntryStateMismatch);
                }
                if (index != 0 && !missingParentSeen)
                {
                    const auto& parentEntry = *closureEntries[index - 1];
                    if (!parentEntry.State.CurrentPhysicalId ||
                        !view.HasParentPhysicalId ||
                        view.ParentPhysicalId != *parentEntry.State.CurrentPhysicalId)
                        return fail(ExactDirectoryCreationPlanError::ParentPhysicalIdentityInvalid);
                }
                closureEntries[index] = entry;
            }

            ExactDirectoryCreationDeferredScope deferred;
            deferred.PreviewEntries = entries.size();
            deferred.SelectedClosureEntries = closureCount;
            deferred.InformationalScopeExclusions = reviewed.Exclusions().size();
            std::size_t previewPathBytes = 0;
            std::string_view previousPath;
            for (const auto& entry : entries)
            {
                ++outcome.Metrics.PreviewEntriesExamined;
                std::size_t pathComponents = 0;
                if (entry.RelativePath.empty() ||
                    !IsSafeC2RelativePath(entry.RelativePath,
                        reviewed.AppliedPreviewLimits().MaxPathBytes, pathComponents))
                {
                    // Reject malformed evidence under the source C2 path
                    // profile, independent of selected-plan path caps.
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                }
                if (HasCurrentObject(entry.State) &&
                    (entry.RelativePath.size() > reviewed.AppliedScanLimits().MaxPathBytes ||
                        pathComponents > reviewed.AppliedScanLimits().MaxDepth))
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                if (!previousPath.empty() && Detail::CompareFolded(previousPath, entry.RelativePath) >= 0)
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                previousPath = entry.RelativePath;
                if (!ValidatePreviewEntryShape(entry))
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                if (!AddWithin(previewPathBytes, entry.RelativePath.size(),
                        reviewed.AppliedPreviewLimits().MaxTotalPathBytes))
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                if (IsInClosure(entry.RelativePath,
                        std::span<const std::string_view>(closure.data(), closureCount))) continue;

                switch (entry.Action)
                {
                case ReconciliationPreviewAction::CreateCandidate:
                    if (*entry.State.DesiredKind == ManifestResourceKind::Directory)
                        ++deferred.DeferredDirectoryCreateCandidates;
                    else
                        ++deferred.DeferredFileCreateCandidates;
                    break;
                case ReconciliationPreviewAction::UpdateCandidate:
                    ++deferred.DeferredUpdateCandidates;
                    break;
                case ReconciliationPreviewAction::Unchanged:
                    ++deferred.DeferredUnchangedEntries;
                    break;
                case ReconciliationPreviewAction::UnmanagedExtra:
                    ++deferred.InformationalUnmanagedExtras;
                    break;
                case ReconciliationPreviewAction::Conflict:
                default:
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                }
            }
            if (deferred.SelectedClosureEntries > deferred.PreviewEntries ||
                deferred.PreviewEntries - deferred.SelectedClosureEntries !=
                    deferred.DeferredDirectoryCreateCandidates + deferred.DeferredFileCreateCandidates +
                    deferred.DeferredUpdateCandidates + deferred.DeferredUnchangedEntries +
                    deferred.InformationalUnmanagedExtras)
                return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);

            if (allExisting)
            {
                const auto& selectedEntry = *closureEntries[closureCount - 1];
                if (!selectedEntry.State.CurrentPhysicalId)
                    return fail(ExactDirectoryCreationPlanError::ParentPhysicalIdentityInvalid);
                std::size_t noOpMetadata = 0;
                if (!MeasureBindingText(reviewed, noOpMetadata, limits.MaxMetadataBytes) ||
                    !AddWithin(noOpMetadata, selectedRelativePath.size(), limits.MaxMetadataBytes) ||
                    !AddWithin(noOpMetadata, selectedEntry.State.CurrentPhysicalId->size(),
                        limits.MaxMetadataBytes) ||
                    (desiredDirectories[closureCount - 1].HasLogicalId &&
                        !AddWithin(noOpMetadata,
                            desiredDirectories[closureCount - 1].LogicalId.size(),
                            limits.MaxMetadataBytes)))
                    return fail(ExactDirectoryCreationPlanError::MetadataLimitExceeded);
                ExactDirectoryCreationNoOp noOp;
                noOp.m_binding = MakeBinding(*desired, reviewed);
                noOp.m_limits = limits;
                noOp.m_selectedRelativePath.assign(selectedRelativePath);
                noOp.m_observedPhysicalId.assign(*selectedEntry.State.CurrentPhysicalId);
                noOp.m_desiredProvenance = desiredDirectories[closureCount - 1].Provenance;
                if (desiredDirectories[closureCount - 1].HasLogicalId)
                    noOp.m_desiredLogicalId.emplace(desiredDirectories[closureCount - 1].LogicalId);
                noOp.m_deferredScope = deferred;
                noOp.m_valid = true;
                if (!noOp.IsValid())
                    return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);
                outcome.Status = ExactDirectoryCreationPlanStatus::NotRequired;
                outcome.NoOp.emplace(std::move(noOp));
                // A no-op retains only the selected path and its observed
                // identity/provenance, not a copy of the full closure.
                outcome.Metrics.PlanEntries = 0;
                outcome.Metrics.AlreadyObservedDirectories = 0;
                outcome.Metrics.MetadataBytes = noOpMetadata;
                return outcome;
            }

            std::size_t metadataBytes = 0;
            if (!MeasureBindingText(reviewed, metadataBytes, limits.MaxMetadataBytes))
                return fail(ExactDirectoryCreationPlanError::MetadataLimitExceeded);
            if (!AddWithin(metadataBytes, selectedRelativePath.size(), limits.MaxMetadataBytes))
                return fail(ExactDirectoryCreationPlanError::MetadataLimitExceeded);
            for (std::size_t index = 0; index < closureCount; ++index)
                if (!MeasureEntryText(planViews[index], metadataBytes, limits.MaxMetadataBytes))
                    return fail(ExactDirectoryCreationPlanError::MetadataLimitExceeded);

            CanonicalWriter canonical(limits.MaxCanonicalBytes);
            if (!WritePlanIdentity(canonical, *desired, reviewed, limits, selectedRelativePath,
                    std::span<const PlanEntryView>(planViews.data(), closureCount), deferred) ||
                !canonical.Good())
                return fail(ExactDirectoryCreationPlanError::CanonicalIdentityLimitExceeded);

            PreparedExactDirectoryCreationPlan plan;
            plan.m_binding = MakeBinding(*desired, reviewed);
            plan.m_limits = limits;
            plan.m_selectedRelativePath.assign(selectedRelativePath);
            plan.m_entries.reserve(closureCount);
            for (std::size_t index = 0; index < closureCount; ++index)
            {
                const auto& view = planViews[index];
                ExactDirectoryCreationPlanEntry entry;
                entry.RelativePath.assign(view.Path);
                entry.ParentRelativePath.assign(view.ParentPath);
                entry.DesiredProvenance = view.Provenance;
                if (view.HasLogicalId) entry.DesiredLogicalId.emplace(view.LogicalId);
                entry.Disposition = view.Disposition;
                if (view.Disposition == ExactDirectoryCreationPlanDisposition::AlreadyObservedDirectory)
                {
                    entry.RequiredPreimage = ExactDirectoryCreationPreimageState::NotApplicable;
                    entry.SnapshotObservation = ExactDirectoryCreationSnapshotObservation::ObservedDirectory;
                    entry.ObservedPhysicalId.emplace(view.PhysicalId);
                }
                else
                {
                    entry.RequiredPreimage = ExactDirectoryCreationPreimageState::Absent;
                    entry.SnapshotObservation = ExactDirectoryCreationSnapshotObservation::NotObservedInSnapshot;
                }
                if (view.HasParentPhysicalId) entry.ObservedParentPhysicalId.emplace(view.ParentPhysicalId);
                plan.m_entries.push_back(std::move(entry));
            }
            plan.m_planIdentity = canonical.Finish();
            plan.m_deferredScope = deferred;
            plan.m_metrics.PreviewEntriesExamined = outcome.Metrics.PreviewEntriesExamined;
            plan.m_metrics.PlanEntries = closureCount;
            plan.m_metrics.MetadataBytes = metadataBytes;
            plan.m_metrics.CanonicalIdentityBytes = canonical.Size();
            for (std::size_t index = 0; index < closureCount; ++index)
            {
                if (planViews[index].Provenance ==
                    ExactDirectoryCreationDesiredProvenance::ExplicitDirectory)
                    ++plan.m_metrics.ExplicitDirectories;
                else
                    ++plan.m_metrics.ImplicitDirectories;
                if (planViews[index].Disposition ==
                    ExactDirectoryCreationPlanDisposition::AlreadyObservedDirectory)
                    ++plan.m_metrics.AlreadyObservedDirectories;
                else if (planViews[index].Disposition ==
                    ExactDirectoryCreationPlanDisposition::DependentCreateCandidate)
                    ++plan.m_metrics.DependentCreateCandidates;
                else
                    ++plan.m_metrics.CreateCandidates;
            }
            plan.m_ready = true;
            if (!plan.IsReady())
                return fail(ExactDirectoryCreationPlanError::PreviewEvidenceInconsistent);

            outcome.Status = ExactDirectoryCreationPlanStatus::Ready;
            outcome.Metrics = plan.m_metrics;
            outcome.Plan.emplace(std::move(plan));
            return outcome;
        }
        catch (const std::bad_alloc&)
        {
            return Failure(ExactDirectoryCreationPlanError::AllocationFailure,
                ExactDirectoryCreationPlanStatus::Incomplete, outcome.Metrics);
        }
        catch (...)
        {
            return Failure(ExactDirectoryCreationPlanError::AllocationFailure,
                ExactDirectoryCreationPlanStatus::Incomplete, outcome.Metrics);
        }
    }
}
