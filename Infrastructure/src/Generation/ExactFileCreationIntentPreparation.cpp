#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include "CreationIntentCanonical.hpp"

#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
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
        using BootstrapForge::Domain::Types::Hash;

        constexpr std::uint64_t HardMaxDesiredFileBytes = 48ull * 1024 * 1024;
        constexpr std::size_t HardMaxPathBytes = 4'096;
        constexpr std::size_t HardMaxComponentBytes = 255;
        constexpr std::size_t HardMaxLogicalIdBytes = 256;
        constexpr std::size_t HardMaxPreviewEntries = 32'768;
        constexpr std::size_t HardMaxParentDirectories = 256;
        constexpr std::size_t HardMaxMetadataBytes = 24 * 1024 * 1024;
        constexpr std::size_t HardMaxCanonicalBytes = 32 * 1024 * 1024;
        constexpr std::string_view IntentIdentityDomain =
            "BootstrapForge/ExactRegularFileCreateIntent/v1";

        ExactFileCreationIntentPreparationResult Fail(
            ExactFileCreationIntentError code,
            ExactFileCreationIntentStatus status = ExactFileCreationIntentStatus::Blocked) noexcept
        {
            ExactFileCreationIntentPreparationResult result;
            result.Status = status;
            result.Failure = ExactFileCreationIntentFailure{ code };
            return result;
        }

        bool AddWithin(std::size_t& total, std::size_t amount, std::size_t limit) noexcept
        {
            if (total > limit || amount > limit - total) return false;
            total += amount;
            return true;
        }

        bool AddUnbounded(std::size_t& total, std::size_t amount) noexcept
        {
            if (amount > std::numeric_limits<std::size_t>::max() - total) return false;
            total += amount;
            return true;
        }

        class CanonicalHasher final
        {
        public:
            explicit CanonicalHasher(std::size_t maximum) noexcept
                : m_maximum(maximum)
            {
                blake3_hasher_init(&m_hasher);
            }

            bool U8(std::uint8_t value) noexcept { return Raw(&value, sizeof(value)); }

            bool U32(std::uint32_t value) noexcept
            {
                std::array<std::uint8_t, 4> encoded{};
                for (std::size_t index = 0; index < encoded.size(); ++index)
                    encoded[index] = static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
                return Raw(encoded.data(), encoded.size());
            }

            bool U64(std::uint64_t value) noexcept
            {
                std::array<std::uint8_t, 8> encoded{};
                for (std::size_t index = 0; index < encoded.size(); ++index)
                    encoded[index] = static_cast<std::uint8_t>((value >> (index * 8)) & 0xff);
                return Raw(encoded.data(), encoded.size());
            }

            bool String(std::string_view value) noexcept
            {
                return U64(static_cast<std::uint64_t>(value.size())) &&
                    Raw(value.data(), value.size());
            }

            bool HashValue(const Hash& value) noexcept
            {
                return U64(static_cast<std::uint64_t>(value.Bytes().size())) &&
                    Raw(value.Bytes().data(), value.Bytes().size());
            }

            [[nodiscard]] bool IsGood() const noexcept { return m_good; }
            [[nodiscard]] std::size_t Size() const noexcept { return m_size; }

            [[nodiscard]] Hash Finalize() noexcept
            {
                std::array<std::byte, Hash::Size> result{};
                blake3_hasher_finalize(&m_hasher,
                    reinterpret_cast<std::uint8_t*>(result.data()), result.size());
                return Hash(result);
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

        bool WriteScanLimits(CanonicalHasher& writer,
            const Filesystem::PhysicalSnapshotLimits& limits) noexcept
        {
            return writer.U64(limits.MaxEntries) &&
                writer.U64(limits.MaxDepth) &&
                writer.U64(limits.MaxPathBytes) &&
                writer.U64(limits.MaxFileBytes) &&
                writer.U64(limits.MaxAggregateBytes) &&
                writer.U64(limits.MaxDiagnostics);
        }

        bool WritePreviewLimits(CanonicalHasher& writer,
            const Reconciliation::ReconciliationPreviewLimits& limits) noexcept
        {
            return writer.U64(limits.MaxEntries) &&
                writer.U64(limits.MaxExcludedEntries) &&
                writer.U64(limits.MaxPathBytes) &&
                writer.U64(limits.MaxTotalPathBytes) &&
                writer.U64(limits.MaxRetainedTextBytes) &&
                writer.U64(limits.MaxFingerprintBytes) &&
                writer.U64(limits.MaxDiagnostics);
        }

        bool WriteIntentLimits(CanonicalHasher& writer,
            const ExactFileCreationIntentLimits& limits) noexcept
        {
            return writer.U64(limits.MaxPathBytes) &&
                writer.U64(limits.MaxComponentBytes) &&
                writer.U64(limits.MaxLogicalIdBytes) &&
                writer.U64(limits.MaxPreviewEntries) &&
                writer.U64(limits.MaxParentDirectories) &&
                writer.U64(limits.MaxDesiredFileBytes) &&
                writer.U64(limits.MaxMetadataBytes) &&
                writer.U64(limits.MaxCanonicalBytes);
        }

        bool WriteDesiredValidationLimits(CanonicalHasher& writer,
            const Application::Manifest::DesiredManifestValidationPolicy& limits) noexcept
        {
            return writer.U64(limits.MaxManifestBytes) &&
                writer.U32(limits.MaxResourcesAndRelationships) &&
                writer.U32(limits.MaxPathBytes) &&
                writer.U64(limits.MaxFileContentBytes) &&
                writer.U64(limits.MaxTotalContentBytes) &&
                writer.U32(limits.MaxNestingDepth) &&
                writer.U32(limits.MaxStructuralEvents) &&
                writer.U32(limits.MaxDiagnostics);
        }

        const Reconciliation::ReconciliationPreviewEntry* FindByFoldedPath(
            const std::vector<Reconciliation::ReconciliationPreviewEntry>& entries,
            std::string_view path) noexcept
        {
            const auto found = std::lower_bound(entries.begin(), entries.end(), path,
                [](const auto& entry, std::string_view sought)
                {
                    return Detail::CompareFolded(entry.RelativePath, sought) < 0;
                });
            if (found == entries.end() || Detail::CompareFolded(found->RelativePath, path) != 0)
                return nullptr;
            return &*found;
        }

        bool HasNoCurrentObject(const Reconciliation::ReconciliationPreviewState& state) noexcept
        {
            return !state.CurrentKind && !state.CurrentLogicalId && !state.CurrentPhysicalId &&
                !state.CurrentRawSizeBytes && !state.CurrentRawBlake3;
        }

        Domain::Types::Hash HashDesiredBytes(std::string_view content)
        {
            return Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(content.data(), content.size())));
        }

        bool MeasureMetadata(
            const Filesystem::PhysicalSnapshotRootIdentity& root,
            std::string_view relativePath,
            std::string_view logicalId,
            std::string_view c2Version,
            std::string_view scanPolicy,
            std::string_view desiredPolicyVersion,
            std::span<const std::pair<std::string_view, std::string_view>> parents,
            std::size_t limit,
            std::size_t& measured) noexcept
        {
            measured = 0;
            const std::array<std::size_t, 7> fields{
                root.Version.size(), root.CanonicalPath.size(), root.PhysicalId.size(),
                relativePath.size(), logicalId.size(), c2Version.size(), desiredPolicyVersion.size()};
            for (const auto size : fields)
                if (!AddWithin(measured, size, limit)) return false;
            if (!AddWithin(measured, scanPolicy.size(), limit)) return false;
            for (const auto& [path, physicalId] : parents)
            {
                if (!AddWithin(measured, path.size(), limit) ||
                    !AddWithin(measured, physicalId.size(), limit)) return false;
            }
            return true;
        }

        bool TryExactResourcePath(
            std::string_view resourcePath,
            std::string_view relativePath) noexcept
        {
            return resourcePath.size() == relativePath.size() + 1 &&
                resourcePath.front() == '/' &&
                resourcePath.substr(1) == relativePath;
        }

        bool TryFoldedResourcePath(
            std::string_view resourcePath,
            std::string_view relativePath) noexcept
        {
            return resourcePath.size() == relativePath.size() + 1 &&
                resourcePath.front() == '/' &&
                Detail::CompareFolded(resourcePath.substr(1), relativePath) == 0;
        }
    }

    Detail::CreationIntentCanonicalResult Detail::ComputeCreationIntentIdentity(
        const CreationIntentCanonicalFields& fields,
        std::size_t maximumBytes) noexcept
    {
        CreationIntentCanonicalResult result;
        if (fields.DesiredPolicy == nullptr || fields.Root == nullptr ||
            fields.ScanLimits == nullptr || fields.PreviewLimits == nullptr ||
            fields.IntentLimits == nullptr || fields.Parents.size() > HardMaxParentDirectories)
            return result;

        CanonicalHasher writer(maximumBytes);
        bool canonical = writer.String(IntentIdentityDomain) && writer.U32(1) && writer.U32(1) &&
            writer.U32(fields.ManifestVersion) && writer.U8(fields.HasExplicitRoot ? 1 : 0) &&
            writer.U8(fields.IsExplicitEmpty ? 1 : 0) && writer.HashValue(fields.RawManifestHash) &&
            writer.String(Application::Manifest::DesiredManifestValidationPolicyVersion) &&
            WriteDesiredValidationLimits(writer, *fields.DesiredPolicy) &&
            writer.HashValue(fields.C2Fingerprint) && writer.String(fields.C2FingerprintVersion) &&
            writer.String(fields.ScanPolicyVersion) && writer.String(fields.Root->Version) &&
            writer.String(fields.Root->CanonicalPath) && writer.String(fields.Root->PhysicalId) &&
            WriteScanLimits(writer, *fields.ScanLimits) &&
            WritePreviewLimits(writer, *fields.PreviewLimits) &&
            WriteIntentLimits(writer, *fields.IntentLimits) && writer.String(fields.RelativePath) &&
            writer.String(fields.LogicalId) && writer.U8(1) && writer.U8(1) && writer.U8(1) &&
            writer.U64(fields.DesiredSize) && writer.HashValue(fields.DesiredHash) &&
            writer.U64(static_cast<std::uint64_t>(fields.Parents.size()));
        for (const auto& parent : fields.Parents)
        {
            canonical = canonical && writer.String(parent.RelativePath) &&
                writer.String(parent.PhysicalId) && writer.U8(parent.Kind);
        }
        canonical = canonical && writer.U64(fields.Deferred.PreviewEntries) &&
            writer.U64(fields.Deferred.OtherCreateCandidates) &&
            writer.U64(fields.Deferred.DeferredUpdateCandidates) &&
            writer.U64(fields.Deferred.UnchangedEntries) &&
            writer.U64(fields.Deferred.InformationalUnmanagedExtras);
        if (!canonical || !writer.IsGood()) return result;
        result.Valid = true;
        result.Identity = writer.Finalize();
        result.EncodedBytes = writer.Size();
        return result;
    }

    PreparedExactFileCreationIntent::PreparedExactFileCreationIntent(
        PreparedExactFileCreationIntent&& other) noexcept
        : m_ready(std::exchange(other.m_ready, false)),
          m_intentIdentity(std::move(other.m_intentIdentity)),
          m_binding(std::move(other.m_binding)),
          m_limits(other.m_limits),
          m_relativePath(std::move(other.m_relativePath)),
          m_desiredLogicalId(std::move(other.m_desiredLogicalId)),
          m_desiredBytes(std::move(other.m_desiredBytes)),
          m_desiredBlake3(other.m_desiredBlake3),
          m_parentDirectories(std::move(other.m_parentDirectories)),
          m_deferredScope(other.m_deferredScope),
          m_metrics(other.m_metrics)
    {
        other.Invalidate();
    }

    PreparedExactFileCreationIntent& PreparedExactFileCreationIntent::operator=(
        PreparedExactFileCreationIntent&& other) noexcept
    {
        if (this != &other)
        {
            Invalidate();
            m_ready = std::exchange(other.m_ready, false);
            m_intentIdentity = std::move(other.m_intentIdentity);
            m_binding = std::move(other.m_binding);
            m_limits = other.m_limits;
            m_relativePath = std::move(other.m_relativePath);
            m_desiredLogicalId = std::move(other.m_desiredLogicalId);
            m_desiredBytes = std::move(other.m_desiredBytes);
            m_desiredBlake3 = other.m_desiredBlake3;
            m_parentDirectories = std::move(other.m_parentDirectories);
            m_deferredScope = other.m_deferredScope;
            m_metrics = other.m_metrics;
            other.Invalidate();
        }
        return *this;
    }

    bool PreparedExactFileCreationIntent::IsReady() const noexcept
    {
        return m_ready && m_intentIdentity.has_value() &&
            !m_relativePath.empty() && !m_desiredLogicalId.empty() &&
            m_binding.DesiredManifestVersion == 1 &&
            !m_binding.IsExplicitEmptyIntent &&
            m_binding.DesiredManifestPolicyVersion ==
                Application::Manifest::DesiredManifestValidationPolicyVersion &&
            m_binding.C2FingerprintVersion == Reconciliation::ReconciliationPreview::FingerprintVersion() &&
            m_binding.ScanPolicyVersion == Filesystem::PhysicalSnapshotPolicyVersion &&
            Detail::IsSafeRootIdentity(m_binding.ReviewedRoot) &&
            m_metrics.DesiredBytesRetained == m_desiredBytes.size() &&
            m_metrics.ParentDirectories == m_parentDirectories.size();
    }

    void PreparedExactFileCreationIntent::Invalidate() noexcept
    {
        m_ready = false;
        m_intentIdentity.reset();
        m_binding = {};
        m_limits = {};
        m_relativePath.clear();
        m_desiredLogicalId.clear();
        m_desiredBytes.clear();
        m_desiredBlake3 = {};
        m_parentDirectories.clear();
        m_deferredScope = {};
        m_metrics = {};
    }

    bool ExactFileCreationIntentPreparer::LimitsAreValid(
        const ExactFileCreationIntentLimits& limits) noexcept
    {
        return limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
            limits.MaxComponentBytes > 0 && limits.MaxComponentBytes <= HardMaxComponentBytes &&
            limits.MaxLogicalIdBytes > 0 && limits.MaxLogicalIdBytes <= HardMaxLogicalIdBytes &&
            limits.MaxPreviewEntries <= HardMaxPreviewEntries &&
            limits.MaxParentDirectories <= HardMaxParentDirectories &&
            limits.MaxDesiredFileBytes <= HardMaxDesiredFileBytes &&
            limits.MaxMetadataBytes <= HardMaxMetadataBytes &&
            limits.MaxCanonicalBytes <= HardMaxCanonicalBytes;
    }

    bool ExactFileCreationIntentPreparer::IsSafeSelectedRelativePath(
        std::string_view selectedRelativePath,
        const ExactFileCreationIntentLimits& limits) noexcept
    {
        if (!LimitsAreValid(limits)) return false;
        bool reserved = false;
        std::size_t componentCount = 0;
        const Filesystem::PhysicalSnapshotLimits scanLimits;
        const Reconciliation::ReconciliationPreviewLimits previewLimits;
        return Detail::IsSafeRelativePath(selectedRelativePath,
                limits.MaxPathBytes, limits.MaxComponentBytes, reserved, componentCount) &&
            selectedRelativePath.size() <= scanLimits.MaxPathBytes &&
            selectedRelativePath.size() <= previewLimits.MaxPathBytes &&
            componentCount <= scanLimits.MaxDepth;
    }

    // Keep the exception boundary around validation, hashing, and ownership
    // construction so no partial intent escapes on any allocation failure.
    ExactFileCreationIntentPreparationResult ExactFileCreationIntentPreparer::Prepare(
        const Application::Manifest::DesiredManifestValidationResult& desiredResult,
        const Reconciliation::ReconciliationPreview& reviewed,
        std::string_view selectedRelativePath,
        const ExactFileCreationIntentLimits& limits) const try
    {
        if (!LimitsAreValid(limits))
            return Fail(ExactFileCreationIntentError::InvalidLimits);

        const auto desiredStatus = desiredResult.Status();
        if (desiredStatus != Application::Manifest::DesiredManifestValidationStatus::Ready)
        {
            if (desiredStatus == Application::Manifest::DesiredManifestValidationStatus::Incomplete)
                return Fail(ExactFileCreationIntentError::DesiredEvidenceIncomplete,
                    ExactFileCreationIntentStatus::Incomplete);
            if (desiredStatus == Application::Manifest::DesiredManifestValidationStatus::Unsupported)
                return Fail(ExactFileCreationIntentError::DesiredEvidenceUnsupported,
                    ExactFileCreationIntentStatus::Unsupported);
            return Fail(ExactFileCreationIntentError::DesiredEvidenceNotReady);
        }
        const auto* desired = desiredResult.Desired();
        if (desired == nullptr || !desired->IsValid())
            return Fail(ExactFileCreationIntentError::DesiredEvidenceNotReady);
        if (desired->Version() != 1)
            return Fail(ExactFileCreationIntentError::UnsupportedManifestVersion,
                ExactFileCreationIntentStatus::Unsupported);
        if (!desired->Relationships().empty())
            return Fail(ExactFileCreationIntentError::RelationshipsUnsupported,
                ExactFileCreationIntentStatus::Unsupported);
        const bool actuallyEmpty = desired->Resources().empty() && desired->Relationships().empty();
        if (desired->IsExplicitEmptyIntent() != actuallyEmpty)
            return Fail(ExactFileCreationIntentError::DesiredEvidenceNotReady);
        if (actuallyEmpty)
            return Fail(ExactFileCreationIntentError::EmptyIntent);
        const std::size_t expectedResourceDeclarations = desired->Resources().size() +
            (desired->HasExplicitLogicalRoot() ? 1u : 0u);
        if (desiredResult.Metrics().ResourceDeclarations > 16'384 ||
            desiredResult.Metrics().ResourceDeclarations != expectedResourceDeclarations ||
            desiredResult.Metrics().RelationshipDeclarations != desired->Relationships().size() ||
            desiredResult.Metrics().DesiredContentBytesRetained !=
                desired->DesiredContentBytesRetained())
            return Fail(ExactFileCreationIntentError::DesiredEvidenceNotReady);

        const auto previewStatus = reviewed.Status();
        if (previewStatus != Reconciliation::ReconciliationPreviewStatus::Ready ||
            !reviewed.IsValid() || !reviewed.SemanticFingerprint())
        {
            if (previewStatus == Reconciliation::ReconciliationPreviewStatus::Incomplete)
                return Fail(ExactFileCreationIntentError::PreviewNotReady,
                    ExactFileCreationIntentStatus::Incomplete);
            if (previewStatus == Reconciliation::ReconciliationPreviewStatus::Unsupported)
                return Fail(ExactFileCreationIntentError::PreviewNotReady,
                    ExactFileCreationIntentStatus::Unsupported);
            return Fail(ExactFileCreationIntentError::PreviewNotReady);
        }

        if (reviewed.ScanPolicyVersion() != Filesystem::PhysicalSnapshotPolicyVersion)
            return Fail(ExactFileCreationIntentError::UnsupportedScanPolicy,
                ExactFileCreationIntentStatus::Unsupported);
        if (!Detail::IsSafeRootIdentity(reviewed.RootIdentity()))
            return Fail(ExactFileCreationIntentError::InvalidRootIdentity);
        if (!Filesystem::PhysicalFilesystemScanner::AreLimitsValid(reviewed.AppliedScanLimits()) ||
            !Reconciliation::ReconciliationPreviewBuilder::AreLimitsValid(
                reviewed.AppliedPreviewLimits()))
            return Fail(ExactFileCreationIntentError::InvalidAppliedLimits);
        if (!reviewed.RawManifestHash() ||
            *reviewed.RawManifestHash() != desired->RawManifestHash())
            return Fail(ExactFileCreationIntentError::RawManifestMismatch);

        const auto& entries = reviewed.Entries();
        if (entries.size() > limits.MaxPreviewEntries ||
            entries.size() > reviewed.AppliedPreviewLimits().MaxEntries)
            return Fail(ExactFileCreationIntentError::PreviewEntryLimitExceeded);
        if (reviewed.Metrics().EntriesProduced != entries.size() ||
            reviewed.Metrics().ScopeExclusions != reviewed.Exclusions().size() ||
            reviewed.Exclusions().size() > reviewed.AppliedPreviewLimits().MaxExcludedEntries ||
            reviewed.Metrics().RetainedTextBytes > reviewed.AppliedPreviewLimits().MaxRetainedTextBytes ||
            reviewed.Metrics().FingerprintBytesEncoded > reviewed.AppliedPreviewLimits().MaxFingerprintBytes)
            return Fail(ExactFileCreationIntentError::PreviewEvidenceInconsistent);

        bool reserved = false;
        std::size_t componentCount = 0;
        if (!Detail::IsSafeRelativePath(selectedRelativePath, limits.MaxPathBytes,
                limits.MaxComponentBytes, reserved, componentCount) ||
            selectedRelativePath.size() > reviewed.AppliedScanLimits().MaxPathBytes ||
            selectedRelativePath.size() > reviewed.AppliedPreviewLimits().MaxPathBytes)
            return Fail(ExactFileCreationIntentError::UnsafeSelectedPath);
        if (componentCount > reviewed.AppliedScanLimits().MaxDepth)
            return Fail(ExactFileCreationIntentError::UnsafeSelectedPath);

        const Application::Manifest::DesiredManifestResource* selectedResource = nullptr;
        bool selectedResourceCaseMismatch = false;
        for (const auto& resource : desired->Resources())
        {
            if (TryExactResourcePath(resource.Path, selectedRelativePath))
            {
                selectedResource = &resource;
                break;
            }
            if (TryFoldedResourcePath(resource.Path, selectedRelativePath))
                selectedResourceCaseMismatch = true;
        }
        if (selectedResource == nullptr)
        {
            return Fail(selectedResourceCaseMismatch
                    ? ExactFileCreationIntentError::SelectedPathCaseMismatch
                    : ExactFileCreationIntentError::SelectedResourceMissing);
        }
        if (selectedResource->Kind != Application::Manifest::ManifestResourceKind::File)
            return Fail(ExactFileCreationIntentError::SelectedResourceNotFile);
        if (selectedResource->Id.empty() || !Detail::IsValidUtf8(selectedResource->Id, true))
            return Fail(ExactFileCreationIntentError::SelectedDesiredStateMismatch);
        if (selectedResource->Id.size() > limits.MaxLogicalIdBytes)
            return Fail(ExactFileCreationIntentError::LogicalIdLimitExceeded);
        if (!selectedResource->Content || !selectedResource->RawContentHash)
            return Fail(ExactFileCreationIntentError::DesiredContentMissing);
        // The physical scan limit constrains observed source files. This
        // destination is not observed; proposed bytes have their own intent
        // limit and are not incorrectly capped by a scan-read budget.
        if (selectedResource->Content->size() > limits.MaxDesiredFileBytes)
            return Fail(ExactFileCreationIntentError::FileByteLimitExceeded);

        const auto desiredContentHash = HashDesiredBytes(*selectedResource->Content);
        if (desiredContentHash != *selectedResource->RawContentHash)
            return Fail(ExactFileCreationIntentError::DesiredContentHashMismatch);

        const Reconciliation::ReconciliationPreviewEntry* selectedEntry = nullptr;
        ExactFileCreationDeferredScope deferred;
        deferred.PreviewEntries = entries.size();
        std::string_view previousPath;
        for (const auto& entry : entries)
        {
            if (entry.RelativePath.empty() ||
                entry.RelativePath.size() > reviewed.AppliedPreviewLimits().MaxPathBytes ||
                (!previousPath.empty() &&
                    Detail::CompareFolded(previousPath, entry.RelativePath) >= 0))
                return Fail(ExactFileCreationIntentError::PreviewEvidenceInconsistent);
            previousPath = entry.RelativePath;
            switch (entry.Action)
            {
            case Reconciliation::ReconciliationPreviewAction::CreateCandidate:
                if (entry.RelativePath == selectedRelativePath)
                    selectedEntry = &entry;
                else
                    ++deferred.OtherCreateCandidates;
                break;
            case Reconciliation::ReconciliationPreviewAction::UpdateCandidate:
                ++deferred.DeferredUpdateCandidates;
                break;
            case Reconciliation::ReconciliationPreviewAction::Unchanged:
                ++deferred.UnchangedEntries;
                break;
            case Reconciliation::ReconciliationPreviewAction::UnmanagedExtra:
                ++deferred.InformationalUnmanagedExtras;
                break;
            case Reconciliation::ReconciliationPreviewAction::Conflict:
                return Fail(ExactFileCreationIntentError::PreviewEvidenceInconsistent);
            default:
                return Fail(ExactFileCreationIntentError::PreviewEvidenceInconsistent);
            }
        }
        if (selectedEntry == nullptr)
        {
            const auto* foldedEntry = FindByFoldedPath(entries, selectedRelativePath);
            if (foldedEntry != nullptr)
                return Fail(foldedEntry->RelativePath == selectedRelativePath
                    ? ExactFileCreationIntentError::SelectedPreviewEntryNotCreateCandidate
                    : ExactFileCreationIntentError::SelectedPathCaseMismatch);
            return Fail(ExactFileCreationIntentError::SelectedPreviewEntryMissing);
        }
        if (selectedEntry->Action != Reconciliation::ReconciliationPreviewAction::CreateCandidate ||
            selectedEntry->Reason != Reconciliation::ReconciliationPreviewReason::NotObservedInSnapshot ||
            selectedEntry->DestinationObservation !=
                Reconciliation::ReconciliationDestinationObservation::NotObservedInSnapshot ||
            selectedEntry->RelatedPath ||
            selectedEntry->State.DesiredKind != Application::Manifest::ManifestResourceKind::File ||
            selectedEntry->State.DesiredLogicalId != selectedResource->Id ||
            selectedEntry->State.DesiredIsImplicitDirectory ||
            selectedEntry->State.DesiredRawSizeBytes != selectedResource->Content->size() ||
            selectedEntry->State.DesiredRawBlake3 != selectedResource->RawContentHash ||
            !HasNoCurrentObject(selectedEntry->State))
            return Fail(ExactFileCreationIntentError::SelectedDesiredStateMismatch);

        const std::size_t parentCount = componentCount - 1;
        if (parentCount > limits.MaxParentDirectories ||
            parentCount > HardMaxParentDirectories)
            return Fail(ExactFileCreationIntentError::ParentLimitExceeded);

        std::array<std::string_view, HardMaxParentDirectories> parentPaths{};
        std::size_t componentStart = 0;
        for (std::size_t parentIndex = 0; parentIndex < parentCount; ++parentIndex)
        {
            const std::size_t slash = selectedRelativePath.find('/', componentStart);
            if (slash == std::string_view::npos)
                return Fail(ExactFileCreationIntentError::UnsafeSelectedPath);
            parentPaths[parentIndex] = selectedRelativePath.substr(0, slash);
            componentStart = slash + 1;
        }

        std::array<std::pair<std::string_view, std::string_view>, HardMaxParentDirectories>
            parentBindings{};
        std::array<const Reconciliation::ReconciliationPreviewEntry*, HardMaxParentDirectories>
            parentEntries{};
        std::size_t parentBindingCount = 0;
        for (std::size_t parentIndex = 0; parentIndex < parentCount; ++parentIndex)
        {
            const auto parentPath = parentPaths[parentIndex];
            const auto* parent = FindByFoldedPath(entries, parentPath);
            if (parent == nullptr)
                return Fail(ExactFileCreationIntentError::ParentNotObservedDirectory);
            if (parent->RelativePath != parentPath)
                return Fail(ExactFileCreationIntentError::ParentPathCaseMismatch);
            if (parent->Action != Reconciliation::ReconciliationPreviewAction::Unchanged ||
                parent->Reason != Reconciliation::ReconciliationPreviewReason::None ||
                parent->DestinationObservation !=
                    Reconciliation::ReconciliationDestinationObservation::NotApplicable ||
                parent->RelatedPath ||
                parent->State.DesiredKind != Application::Manifest::ManifestResourceKind::Directory ||
                parent->State.CurrentKind != Domain::Models::ResourceKind::Directory ||
                !parent->State.CurrentPhysicalId)
                return Fail(ExactFileCreationIntentError::ParentNotObservedDirectory);
            const auto& physicalId = *parent->State.CurrentPhysicalId;
            if (!Detail::IsPhysicalId(physicalId))
                return Fail(ExactFileCreationIntentError::ParentPhysicalIdentityInvalid);
            if (!Detail::SameVolume(physicalId, reviewed.RootIdentity().PhysicalId))
                return Fail(ExactFileCreationIntentError::ParentVolumeMismatch);
            if (physicalId == reviewed.RootIdentity().PhysicalId)
                return Fail(ExactFileCreationIntentError::DuplicateParentIdentity);
            for (std::size_t priorIndex = 0; priorIndex < parentBindingCount; ++priorIndex)
                if (parentBindings[priorIndex].second == physicalId)
                    return Fail(ExactFileCreationIntentError::DuplicateParentIdentity);
            parentBindings[parentBindingCount] = { parentPath, physicalId };
            parentEntries[parentBindingCount] = parent;
            ++parentBindingCount;
        }

        std::size_t metadataBytes = 0;
        if (!MeasureMetadata(reviewed.RootIdentity(), selectedRelativePath,
                selectedResource->Id, Reconciliation::ReconciliationPreview::FingerprintVersion(),
                reviewed.ScanPolicyVersion(),
                Application::Manifest::DesiredManifestValidationPolicyVersion,
                std::span(parentBindings.data(), parentBindingCount),
                limits.MaxMetadataBytes, metadataBytes))
            return Fail(ExactFileCreationIntentError::MetadataLimitExceeded);

        std::array<Detail::CreationIntentCanonicalParent, HardMaxParentDirectories> canonicalParents{};
        for (std::size_t index = 0; index < parentBindingCount; ++index)
        {
            canonicalParents[index] = {parentBindings[index].first, parentBindings[index].second,
                static_cast<std::uint8_t>(Domain::Models::ResourceKind::Directory)};
        }
        Detail::CreationIntentCanonicalFields canonicalFields;
        canonicalFields.ManifestVersion = desired->Version();
        canonicalFields.HasExplicitRoot = desired->HasExplicitLogicalRoot();
        canonicalFields.IsExplicitEmpty = desired->IsExplicitEmptyIntent();
        canonicalFields.RawManifestHash = desired->RawManifestHash();
        canonicalFields.DesiredPolicy = &desired->AppliedPolicy();
        canonicalFields.C2Fingerprint = *reviewed.SemanticFingerprint();
        canonicalFields.C2FingerprintVersion = Reconciliation::ReconciliationPreview::FingerprintVersion();
        canonicalFields.ScanPolicyVersion = reviewed.ScanPolicyVersion();
        canonicalFields.Root = &reviewed.RootIdentity();
        canonicalFields.ScanLimits = &reviewed.AppliedScanLimits();
        canonicalFields.PreviewLimits = &reviewed.AppliedPreviewLimits();
        canonicalFields.IntentLimits = &limits;
        canonicalFields.RelativePath = selectedRelativePath;
        canonicalFields.LogicalId = selectedResource->Id;
        canonicalFields.DesiredSize = static_cast<std::uint64_t>(selectedResource->Content->size());
        canonicalFields.DesiredHash = desiredContentHash;
        canonicalFields.Parents = std::span(canonicalParents.data(), parentBindingCount);
        canonicalFields.Deferred = deferred;
        const auto canonical = Detail::ComputeCreationIntentIdentity(
            canonicalFields, limits.MaxCanonicalBytes);
        if (!canonical.Valid)
            return Fail(ExactFileCreationIntentError::CanonicalIdentityLimitExceeded);

        PreparedExactFileCreationIntent intent;
        intent.m_binding.DesiredManifestVersion = desired->Version();
        intent.m_binding.HasExplicitLogicalRoot = desired->HasExplicitLogicalRoot();
        intent.m_binding.IsExplicitEmptyIntent = desired->IsExplicitEmptyIntent();
        intent.m_binding.RawManifestHash = desired->RawManifestHash();
        intent.m_binding.DesiredManifestPolicyVersion.assign(
            Application::Manifest::DesiredManifestValidationPolicyVersion);
        intent.m_binding.DesiredValidationLimits = desired->AppliedPolicy();
        intent.m_binding.C2SemanticFingerprint = *reviewed.SemanticFingerprint();
        intent.m_binding.C2FingerprintVersion.assign(
            Reconciliation::ReconciliationPreview::FingerprintVersion());
        intent.m_binding.ScanPolicyVersion.assign(reviewed.ScanPolicyVersion());
        intent.m_binding.ReviewedRoot = reviewed.RootIdentity();
        intent.m_binding.ScanLimits = reviewed.AppliedScanLimits();
        intent.m_binding.PreviewLimits = reviewed.AppliedPreviewLimits();
        intent.m_limits = limits;
        intent.m_relativePath.assign(selectedRelativePath);
        intent.m_desiredLogicalId.assign(selectedResource->Id);
        intent.m_desiredBytes.assign(*selectedResource->Content);
        intent.m_desiredBlake3 = desiredContentHash;
        intent.m_parentDirectories.reserve(parentBindingCount);
        for (std::size_t index = 0; index < parentBindingCount; ++index)
        {
            ExactFileCreationParentDirectory parent;
            parent.RelativePath.assign(parentBindings[index].first);
            parent.ObservedPhysicalId.assign(parentBindings[index].second);
            parent.Kind = Domain::Models::ResourceKind::Directory;
            intent.m_parentDirectories.push_back(std::move(parent));
        }
        intent.m_deferredScope = deferred;
        intent.m_metrics.PreviewEntriesExamined = entries.size();
        intent.m_metrics.ParentDirectories = parentBindingCount;
        intent.m_metrics.DesiredBytesHashed = selectedResource->Content->size();
        intent.m_metrics.DesiredBytesRetained = intent.m_desiredBytes.size();
        intent.m_metrics.MetadataBytes = metadataBytes;
        intent.m_metrics.CanonicalIdentityBytes = canonical.EncodedBytes;
        intent.m_intentIdentity = canonical.Identity;
        intent.m_ready = true;
        if (!intent.IsReady())
            return Fail(ExactFileCreationIntentError::PreviewEvidenceInconsistent);

        ExactFileCreationIntentPreparationResult result;
        result.Status = ExactFileCreationIntentStatus::Ready;
        result.Intent.emplace(std::move(intent));
        return result;
    }
    catch (const std::bad_alloc&)
    {
        return Fail(ExactFileCreationIntentError::AllocationFailure);
    }
    catch (...)
    {
        return Fail(ExactFileCreationIntentError::AllocationFailure);
    }
}
