#include <BootstrapForge/Infrastructure/Reconciliation/LiveReconciliationPreview.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <string_view>
#include <utility>

namespace BootstrapForge::Infrastructure::Reconciliation
{
    struct LiveReconciliationPreviewAccess final
    {
        static LiveReconciliationMetrics& Metrics(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_metrics; }
        static bool& ScopeMatches(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_scopeComparisonMatches; }
        static bool& RawMatches(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_rawManifestMatches; }
        static std::optional<LiveReconciliationIdentity>& ObservedIdentity(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_observedIdentity; }
        static std::vector<LiveReconciliationPathEvidence>& Paths(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_pathEvidence; }
        static std::vector<LiveReconciliationDiagnostic>& Diagnostics(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_diagnostics; }
        static std::vector<LiveReconciliationExclusionEvidence>& Exclusions(LiveReconciliationPreviewResult& result) noexcept
        { return result.m_exclusionEvidence; }
    };

    namespace
    {
        constexpr std::size_t HardMaxEvidenceEntries = 8'192;
        constexpr std::size_t HardMaxPathBytes = 4'096;
        constexpr std::size_t HardMaxRetainedTextBytes = 4 * 1024 * 1024;
        constexpr std::size_t HardMaxDiagnostics = 32;

        bool AddWithin(std::size_t current, std::size_t addition, std::size_t maximum) noexcept
        {
            return current <= maximum && addition <= maximum - current;
        }

        std::size_t SaturatingAdd(std::size_t left, std::size_t right) noexcept
        {
            return right > std::numeric_limits<std::size_t>::max() - left
                ? std::numeric_limits<std::size_t>::max() : left + right;
        }

        bool IsValid(const LiveReconciliationLimits& limits) noexcept
        {
            return Filesystem::PhysicalFilesystemScanner::AreLimitsValid(limits.Physical) &&
                ReconciliationPreviewBuilder::AreLimitsValid(limits.Preview) &&
                limits.MaxEvidenceEntries <= HardMaxEvidenceEntries &&
                limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
                limits.MaxRetainedTextBytes <= HardMaxRetainedTextBytes &&
                limits.MaxDiagnostics <= HardMaxDiagnostics;
        }

        bool Equal(const Filesystem::PhysicalSnapshotLimits& left,
            const Filesystem::PhysicalSnapshotLimits& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries && left.MaxDepth == right.MaxDepth &&
                left.MaxPathBytes == right.MaxPathBytes && left.MaxFileBytes == right.MaxFileBytes &&
                left.MaxAggregateBytes == right.MaxAggregateBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics &&
                left.ExplicitScopeExclusions == right.ExplicitScopeExclusions;
        }

        bool Equal(const ReconciliationPreviewLimits& left,
            const ReconciliationPreviewLimits& right) noexcept
        {
            return left.MaxEntries == right.MaxEntries &&
                left.MaxExcludedEntries == right.MaxExcludedEntries &&
                left.MaxPathBytes == right.MaxPathBytes &&
                left.MaxTotalPathBytes == right.MaxTotalPathBytes &&
                left.MaxRetainedTextBytes == right.MaxRetainedTextBytes &&
                left.MaxFingerprintBytes == right.MaxFingerprintBytes &&
                left.MaxDiagnostics == right.MaxDiagnostics;
        }

        bool SameRoot(const Filesystem::PhysicalSnapshotRootIdentity& left,
            const Filesystem::PhysicalSnapshotRootIdentity& right) noexcept
        {
            return left.Version == right.Version && left.CanonicalPath == right.CanonicalPath &&
                left.PhysicalId == right.PhysicalId;
        }

        int CompareFolded(std::string_view left, std::string_view right) noexcept
        {
            const std::size_t common = std::min(left.size(), right.size());
            for (std::size_t index = 0; index < common; ++index)
            {
                char a = left[index];
                char b = right[index];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                if (a < b) return -1;
                if (a > b) return 1;
            }
            if (left.size() < right.size()) return -1;
            if (left.size() > right.size()) return 1;
            return 0;
        }

        LiveReconciliationEntrySummary Summarize(const ReconciliationPreviewEntry& entry)
        {
            LiveReconciliationEntrySummary summary;
            summary.RelativePath = entry.RelativePath;
            summary.Action = entry.Action;
            summary.Reason = entry.Reason;
            summary.RelatedPath = entry.RelatedPath;
            summary.DesiredKind = entry.State.DesiredKind;
            summary.DesiredLogicalId = entry.State.DesiredLogicalId;
            summary.DesiredRawSizeBytes = entry.State.DesiredRawSizeBytes;
            summary.DesiredRawBlake3 = entry.State.DesiredRawBlake3;
            summary.DesiredIsImplicitDirectory = entry.State.DesiredIsImplicitDirectory;
            summary.CurrentKind = entry.State.CurrentKind;
            summary.CurrentLogicalId = entry.State.CurrentLogicalId;
            summary.CurrentPhysicalId = entry.State.CurrentPhysicalId;
            summary.CurrentRawSizeBytes = entry.State.CurrentRawSizeBytes;
            summary.CurrentRawBlake3 = entry.State.CurrentRawBlake3;
            // C2's destination observation is based on scan scope only; C3
            // performs no child-path alias or native absence probe.
            summary.NativeDestinationAvailabilityVerified = false;
            return summary;
        }

        bool SameEntry(const ReconciliationPreviewEntry& left,
            const ReconciliationPreviewEntry& right) noexcept
        {
            const auto& a = left.State;
            const auto& b = right.State;
            return left.RelativePath == right.RelativePath && left.RelatedPath == right.RelatedPath &&
                left.Action == right.Action && left.Reason == right.Reason &&
                left.DestinationObservation == right.DestinationObservation &&
                a.DesiredKind == b.DesiredKind && a.DesiredLogicalId == b.DesiredLogicalId &&
                a.DesiredIsImplicitDirectory == b.DesiredIsImplicitDirectory &&
                a.DesiredRawSizeBytes == b.DesiredRawSizeBytes &&
                a.DesiredRawBlake3 == b.DesiredRawBlake3 && a.CurrentKind == b.CurrentKind &&
                a.CurrentLogicalId == b.CurrentLogicalId && a.CurrentPhysicalId == b.CurrentPhysicalId &&
                a.CurrentRawSizeBytes == b.CurrentRawSizeBytes && a.CurrentRawBlake3 == b.CurrentRawBlake3;
        }

        std::size_t SummaryTextBytes(const ReconciliationPreviewEntry* entry) noexcept
        {
            if (!entry) return 0;
            std::size_t bytes = entry->RelativePath.size();
            if (entry->RelatedPath) bytes = SaturatingAdd(bytes, entry->RelatedPath->size());
            if (entry->State.DesiredLogicalId)
                bytes = SaturatingAdd(bytes, entry->State.DesiredLogicalId->size());
            if (entry->State.CurrentPhysicalId)
                bytes = SaturatingAdd(bytes, entry->State.CurrentPhysicalId->size());
            return bytes;
        }

        LiveReconciliationIdentity Identity(const ReconciliationPreview& preview)
        {
            LiveReconciliationIdentity identity;
            identity.FingerprintVersion = std::string(ReconciliationPreview::FingerprintVersion());
            identity.SemanticFingerprint = preview.SemanticFingerprint();
            identity.RawManifestHash = preview.RawManifestHash();
            identity.Root = preview.RootIdentity();
            identity.ScanPolicyVersion = std::string(preview.ScanPolicyVersion());
            identity.PhysicalLimits = preview.AppliedScanLimits();
            identity.PreviewLimits = preview.AppliedPreviewLimits();
            return identity;
        }

        void AddDiagnostic(LiveReconciliationPreviewResult& result,
            const LiveReconciliationLimits& limits, LiveReconciliationReason reason,
            std::string_view path = {},
            std::optional<ReconciliationPreviewDiagnosticCode> previewCode = std::nullopt) noexcept
        {
            auto& metrics = LiveReconciliationPreviewAccess::Metrics(result);
            auto& diagnostics = LiveReconciliationPreviewAccess::Diagnostics(result);
            if (diagnostics.size() >= limits.MaxDiagnostics || path.size() > limits.MaxPathBytes ||
                !AddWithin(metrics.RetainedTextBytes, path.size(), limits.MaxRetainedTextBytes))
            {
                ++metrics.DiagnosticsOmitted;
                return;
            }
            try
            {
                diagnostics.push_back({ reason, std::string(path), previewCode });
                metrics.RetainedTextBytes += path.size();
            }
            catch (...)
            {
                ++metrics.DiagnosticsOmitted;
            }
        }

        LiveReconciliationStatus ScanStatus(Filesystem::PhysicalSnapshotStatus status) noexcept
        {
            switch (status)
            {
            case Filesystem::PhysicalSnapshotStatus::Complete: return LiveReconciliationStatus::Match;
            case Filesystem::PhysicalSnapshotStatus::Incomplete: return LiveReconciliationStatus::Incomplete;
            case Filesystem::PhysicalSnapshotStatus::Blocked: return LiveReconciliationStatus::Blocked;
            case Filesystem::PhysicalSnapshotStatus::UnsupportedPlatform: return LiveReconciliationStatus::Unsupported;
            }
            return LiveReconciliationStatus::Blocked;
        }

        LiveReconciliationStatus PreviewStatus(ReconciliationPreviewStatus status) noexcept
        {
            switch (status)
            {
            case ReconciliationPreviewStatus::Ready: return LiveReconciliationStatus::Match;
            case ReconciliationPreviewStatus::Blocked: return LiveReconciliationStatus::Blocked;
            case ReconciliationPreviewStatus::Incomplete: return LiveReconciliationStatus::Incomplete;
            case ReconciliationPreviewStatus::Unsupported: return LiveReconciliationStatus::Unsupported;
            }
            return LiveReconciliationStatus::Blocked;
        }

        LiveReconciliationExclusionSummary Summarize(
            const ReconciliationPreviewExclusion& exclusion)
        {
            return { exclusion.RelativePath, exclusion.Kind, exclusion.Reason };
        }

        bool SameExclusion(const ReconciliationPreviewExclusion& left,
            const ReconciliationPreviewExclusion& right) noexcept
        {
            return left.RelativePath == right.RelativePath && left.Kind == right.Kind &&
                left.Reason == right.Reason;
        }

        void InvalidateComparison(LiveReconciliationPreviewResult& result) noexcept
        {
            auto& metrics = LiveReconciliationPreviewAccess::Metrics(result);
            LiveReconciliationPreviewAccess::ScopeMatches(result) = false;
            LiveReconciliationPreviewAccess::RawMatches(result) = false;
            LiveReconciliationPreviewAccess::ObservedIdentity(result).reset();
            LiveReconciliationPreviewAccess::Paths(result).clear();
            LiveReconciliationPreviewAccess::Exclusions(result).clear();
            metrics.PathEvidenceReturned = 0;
            metrics.ExclusionEvidenceReturned = 0;
            metrics.RetainedTextBytes = 0;
            for (const auto& diagnostic : LiveReconciliationPreviewAccess::Diagnostics(result))
                metrics.RetainedTextBytes = SaturatingAdd(
                    metrics.RetainedTextBytes, diagnostic.RelativePath.size());
        }
    }

    LiveReconciliationPreviewResult::LiveReconciliationPreviewResult(
        LiveReconciliationPreviewResult&& other) noexcept
        : m_status(other.m_status),
          m_scopeComparisonMatches(other.m_scopeComparisonMatches),
          m_rawManifestMatches(other.m_rawManifestMatches),
          m_reviewedIdentity(std::move(other.m_reviewedIdentity)),
          m_observedIdentity(std::move(other.m_observedIdentity)),
          m_pathEvidence(std::move(other.m_pathEvidence)),
          m_exclusionEvidence(std::move(other.m_exclusionEvidence)),
          m_diagnostics(std::move(other.m_diagnostics)),
          m_metrics(other.m_metrics)
    {
        other.m_status = LiveReconciliationStatus::Blocked;
        other.m_scopeComparisonMatches = false;
        other.m_rawManifestMatches = false;
        other.m_reviewedIdentity.reset();
        other.m_observedIdentity.reset();
        other.m_pathEvidence.clear();
        other.m_exclusionEvidence.clear();
        other.m_diagnostics.clear();
        other.m_metrics = {};
    }

    LiveReconciliationPreviewResult& LiveReconciliationPreviewResult::operator=(
        LiveReconciliationPreviewResult&& other) noexcept
    {
        if (this == &other) return *this;
        m_status = other.m_status;
        m_scopeComparisonMatches = other.m_scopeComparisonMatches;
        m_rawManifestMatches = other.m_rawManifestMatches;
        m_reviewedIdentity = std::move(other.m_reviewedIdentity);
        m_observedIdentity = std::move(other.m_observedIdentity);
        m_pathEvidence = std::move(other.m_pathEvidence);
        m_exclusionEvidence = std::move(other.m_exclusionEvidence);
        m_diagnostics = std::move(other.m_diagnostics);
        m_metrics = other.m_metrics;
        other.m_status = LiveReconciliationStatus::Blocked;
        other.m_scopeComparisonMatches = false;
        other.m_rawManifestMatches = false;
        other.m_reviewedIdentity.reset();
        other.m_observedIdentity.reset();
        other.m_pathEvidence.clear();
        other.m_exclusionEvidence.clear();
        other.m_diagnostics.clear();
        other.m_metrics = {};
        return *this;
    }

    LiveReconciliationPreviewResult LiveReconciliationPreviewBuilder::Revalidate(
        const Application::Manifest::DesiredManifestValidationResult& desired,
        const ReconciliationPreview& reviewed,
        const std::filesystem::path& workspaceRoot) const
    {
        LiveReconciliationLimits limits;
        if (reviewed.IsValid() && reviewed.Status() == ReconciliationPreviewStatus::Ready &&
            Filesystem::PhysicalFilesystemScanner::AreLimitsValid(reviewed.AppliedScanLimits()) &&
            ReconciliationPreviewBuilder::AreLimitsValid(reviewed.AppliedPreviewLimits()))
        {
            limits.Physical = reviewed.AppliedScanLimits();
            limits.Preview = reviewed.AppliedPreviewLimits();
        }
        return Revalidate(desired, reviewed, workspaceRoot, limits);
    }

    LiveReconciliationPreviewResult LiveReconciliationPreviewBuilder::Revalidate(
        const Application::Manifest::DesiredManifestValidationResult& desired,
        const ReconciliationPreview& reviewed,
        const std::filesystem::path& workspaceRoot,
        const LiveReconciliationLimits& limits) const
    {
        LiveReconciliationPreviewResult result(LiveReconciliationStatus::Blocked);
        try
        {
            if (!IsValid(limits))
            {
                AddDiagnostic(result, limits, LiveReconciliationReason::InvalidLimits);
                return result;
            }
            if (desired.Status() != Application::Manifest::DesiredManifestValidationStatus::Ready ||
                desired.Desired() == nullptr)
            {
                result.m_status = desired.Status() == Application::Manifest::DesiredManifestValidationStatus::Unsupported
                    ? LiveReconciliationStatus::Unsupported
                    : desired.Status() == Application::Manifest::DesiredManifestValidationStatus::Incomplete
                        ? LiveReconciliationStatus::Incomplete : LiveReconciliationStatus::Blocked;
                AddDiagnostic(result, limits, LiveReconciliationReason::DesiredEvidenceNotReady);
                return result;
            }
            if (!reviewed.IsValid() || reviewed.Status() != ReconciliationPreviewStatus::Ready)
            {
                result.m_status = reviewed.Status() == ReconciliationPreviewStatus::Unsupported
                    ? LiveReconciliationStatus::Unsupported
                    : reviewed.Status() == ReconciliationPreviewStatus::Incomplete
                        ? LiveReconciliationStatus::Incomplete : LiveReconciliationStatus::Blocked;
                AddDiagnostic(result, limits, LiveReconciliationReason::ReviewedPreviewNotReady);
                return result;
            }
            if (!reviewed.SemanticFingerprint() || !reviewed.RawManifestHash() ||
                reviewed.RootIdentity().PhysicalId.empty() || reviewed.RootIdentity().CanonicalPath.empty() ||
                reviewed.ScanPolicyVersion().empty() ||
                !Filesystem::PhysicalFilesystemScanner::AreLimitsValid(reviewed.AppliedScanLimits()) ||
                !ReconciliationPreviewBuilder::AreLimitsValid(reviewed.AppliedPreviewLimits()))
            {
                result.m_status = LiveReconciliationStatus::Unverifiable;
                AddDiagnostic(result, limits, LiveReconciliationReason::ReviewedIdentityUnavailable);
                return result;
            }
            result.m_reviewedIdentity = Identity(reviewed);
            if (reviewed.ScanPolicyVersion() !=
                Filesystem::PhysicalSnapshotPolicyVersionFor(reviewed.AppliedScanLimits()))
            {
                result.m_status = LiveReconciliationStatus::Unverifiable;
                AddDiagnostic(result, limits, LiveReconciliationReason::ReviewedIdentityUnavailable);
                return result;
            }

            Filesystem::PhysicalFilesystemSnapshot snapshot =
                Filesystem::PhysicalFilesystemScanner{}.ScanDetailed(workspaceRoot, limits.Physical);
            result.m_metrics.PhysicalScan = snapshot.Metrics;
            result.m_metrics.UpstreamDiagnosticsOmitted = snapshot.Metrics.DiagnosticsOmitted;
            if (snapshot.Status != Filesystem::PhysicalSnapshotStatus::Complete)
            {
                result.m_status = ScanStatus(snapshot.Status);
                const auto reason = snapshot.Status == Filesystem::PhysicalSnapshotStatus::UnsupportedPlatform
                    ? LiveReconciliationReason::UnsupportedPlatform
                    : snapshot.Status == Filesystem::PhysicalSnapshotStatus::Incomplete
                        ? LiveReconciliationReason::PhysicalScanIncomplete
                        : LiveReconciliationReason::PhysicalScanBlocked;
                AddDiagnostic(result, limits, reason);
                for (const auto& diagnostic : snapshot.Diagnostics)
                    AddDiagnostic(result, limits, reason, diagnostic.RelativePath);
                return result;
            }

            ReconciliationPreview observed =
                ReconciliationPreviewBuilder{}.Build(desired, snapshot, limits.Preview);
            result.m_metrics.RebuiltPreview = observed.Metrics();
            result.m_metrics.UpstreamDiagnosticsOmitted = SaturatingAdd(
                result.m_metrics.UpstreamDiagnosticsOmitted, observed.Metrics().DiagnosticsOmitted);
            if (!observed.IsValid() || observed.Status() != ReconciliationPreviewStatus::Ready ||
                !observed.SemanticFingerprint() || !observed.RawManifestHash())
            {
                result.m_status = PreviewStatus(observed.Status());
                AddDiagnostic(result, limits, LiveReconciliationReason::RebuiltPreviewNotReady);
                for (const auto& diagnostic : observed.Diagnostics())
                    AddDiagnostic(result, limits, LiveReconciliationReason::RebuiltPreviewNotReady,
                        diagnostic.RelativePath, diagnostic.Code);
                return result;
            }

            result.m_observedIdentity = Identity(observed);
            const bool sameRoot = SameRoot(reviewed.RootIdentity(), observed.RootIdentity());
            const bool sameScanPolicy = reviewed.ScanPolicyVersion() == observed.ScanPolicyVersion() &&
                Equal(reviewed.AppliedScanLimits(), observed.AppliedScanLimits());
            const bool samePreviewPolicy = Equal(reviewed.AppliedPreviewLimits(), observed.AppliedPreviewLimits());
            const bool sameSemantic = reviewed.SemanticFingerprint() == observed.SemanticFingerprint();
            result.m_rawManifestMatches = reviewed.RawManifestHash() == observed.RawManifestHash();
            result.m_scopeComparisonMatches = sameRoot && sameScanPolicy && samePreviewPolicy && sameSemantic;
            if (!sameRoot) AddDiagnostic(result, limits, LiveReconciliationReason::RootIdentityChanged);
            if (!sameScanPolicy) AddDiagnostic(result, limits, LiveReconciliationReason::ScanPolicyChanged);
            if (!samePreviewPolicy) AddDiagnostic(result, limits, LiveReconciliationReason::PreviewPolicyChanged);
            if (!sameSemantic) AddDiagnostic(result, limits, LiveReconciliationReason::SemanticPreviewChanged);
            if (!result.m_rawManifestMatches)
                AddDiagnostic(result, limits, LiveReconciliationReason::RawManifestProvenanceChanged);

            const auto& before = reviewed.Entries();
            const auto& after = observed.Entries();
            const auto& beforeExclusions = reviewed.Exclusions();
            const auto& afterExclusions = observed.Exclusions();
            result.m_metrics.ReviewedEntries = before.size();
            result.m_metrics.ObservedEntries = after.size();
            result.m_metrics.ReviewedExclusions = beforeExclusions.size();
            result.m_metrics.ObservedExclusions = afterExclusions.size();
            std::size_t left = 0;
            std::size_t right = 0;
            while (left < before.size() || right < after.size())
            {
                const ReconciliationPreviewEntry* oldEntry = nullptr;
                const ReconciliationPreviewEntry* newEntry = nullptr;
                int order = 0;
                if (left == before.size()) order = 1;
                else if (right == after.size()) order = -1;
                else order = CompareFolded(before[left].RelativePath, after[right].RelativePath);
                if (order <= 0 && left < before.size()) oldEntry = &before[left++];
                if (order >= 0 && right < after.size()) newEntry = &after[right++];
                ++result.m_metrics.ComparedPaths;

                const bool changed = oldEntry == nullptr || newEntry == nullptr || !SameEntry(*oldEntry, *newEntry);
                if (newEntry && newEntry->Action == ReconciliationPreviewAction::CreateCandidate)
                    ++result.m_metrics.UnresolvedCreateCandidates;
                if (newEntry && newEntry->Action == ReconciliationPreviewAction::UpdateCandidate)
                    ++result.m_metrics.InformationalUpdateCandidates;
                const bool informationalCandidate = newEntry &&
                    (newEntry->Action == ReconciliationPreviewAction::CreateCandidate ||
                        newEntry->Action == ReconciliationPreviewAction::UpdateCandidate);
                if (!changed && !informationalCandidate) continue;

                LiveReconciliationPathEvidence evidence;
                const std::string_view evidencePath = newEntry
                    ? std::string_view(newEntry->RelativePath) : std::string_view(oldEntry->RelativePath);
                std::size_t cost = evidencePath.size();
                const std::size_t oldSummaryBytes = SummaryTextBytes(oldEntry);
                const std::size_t newSummaryBytes = SummaryTextBytes(newEntry);
                bool fitsText = AddWithin(cost, oldSummaryBytes, limits.MaxRetainedTextBytes);
                if (fitsText) cost += oldSummaryBytes;
                fitsText = fitsText && AddWithin(cost, newSummaryBytes, limits.MaxRetainedTextBytes);
                if (fitsText) cost += newSummaryBytes;
                if (evidencePath.size() > limits.MaxPathBytes ||
                    (oldEntry && oldEntry->RelativePath.size() > limits.MaxPathBytes) ||
                    (newEntry && newEntry->RelativePath.size() > limits.MaxPathBytes) ||
                    (oldEntry && oldEntry->RelatedPath && oldEntry->RelatedPath->size() > limits.MaxPathBytes) ||
                    (newEntry && newEntry->RelatedPath && newEntry->RelatedPath->size() > limits.MaxPathBytes) ||
                    result.m_pathEvidence.size() + result.m_exclusionEvidence.size() >= limits.MaxEvidenceEntries ||
                    !fitsText ||
                    !AddWithin(result.m_metrics.RetainedTextBytes, cost, limits.MaxRetainedTextBytes))
                {
                    ++result.m_metrics.PathEvidenceOmitted;
                    continue;
                }
                evidence.RelativePath.assign(evidencePath);
                evidence.Changed = changed;
                if (oldEntry) evidence.Reviewed = Summarize(*oldEntry);
                if (newEntry) evidence.Observed = Summarize(*newEntry);
                result.m_pathEvidence.push_back(std::move(evidence));
                result.m_metrics.RetainedTextBytes += cost;
                result.m_metrics.PathEvidenceReturned = result.m_pathEvidence.size();
            }

            // Exclusions are part of the observed scope. Report only changed
            // safe locators and typed reasons; no protected bytes are read or
            // copied into this result.
            left = 0;
            right = 0;
            while (left < beforeExclusions.size() || right < afterExclusions.size())
            {
                const ReconciliationPreviewExclusion* oldItem = nullptr;
                const ReconciliationPreviewExclusion* newItem = nullptr;
                int order = 0;
                if (left == beforeExclusions.size()) order = 1;
                else if (right == afterExclusions.size()) order = -1;
                else order = CompareFolded(beforeExclusions[left].RelativePath,
                    afterExclusions[right].RelativePath);
                if (order <= 0 && left < beforeExclusions.size()) oldItem = &beforeExclusions[left++];
                if (order >= 0 && right < afterExclusions.size()) newItem = &afterExclusions[right++];
                const bool changed = oldItem == nullptr || newItem == nullptr ||
                    !SameExclusion(*oldItem, *newItem);
                if (!changed) continue;
                const std::string_view evidencePath = newItem
                    ? std::string_view(newItem->RelativePath) : std::string_view(oldItem->RelativePath);
                std::size_t cost = evidencePath.size();
                if (oldItem) cost = SaturatingAdd(cost, oldItem->RelativePath.size());
                if (newItem) cost = SaturatingAdd(cost, newItem->RelativePath.size());
                if ((oldItem && oldItem->RelativePath.size() > limits.MaxPathBytes) ||
                    (newItem && newItem->RelativePath.size() > limits.MaxPathBytes) ||
                    result.m_pathEvidence.size() + result.m_exclusionEvidence.size() >= limits.MaxEvidenceEntries ||
                    !AddWithin(result.m_metrics.RetainedTextBytes, cost, limits.MaxRetainedTextBytes))
                {
                    ++result.m_metrics.ExclusionEvidenceOmitted;
                    continue;
                }
                LiveReconciliationExclusionEvidence evidence;
                evidence.RelativePath.assign(evidencePath);
                evidence.Changed = true;
                if (oldItem) evidence.Reviewed = Summarize(*oldItem);
                if (newItem) evidence.Observed = Summarize(*newItem);
                result.m_exclusionEvidence.push_back(std::move(evidence));
                result.m_metrics.RetainedTextBytes += cost;
                result.m_metrics.ExclusionEvidenceReturned = result.m_exclusionEvidence.size();
            }
            result.m_status = result.m_scopeComparisonMatches && result.m_rawManifestMatches
                ? LiveReconciliationStatus::Match : LiveReconciliationStatus::Changed;
            return result;
        }
        catch (const std::bad_alloc&)
        {
            InvalidateComparison(result);
            result.m_status = LiveReconciliationStatus::Incomplete;
            AddDiagnostic(result, limits, LiveReconciliationReason::AllocationFailure);
            return result;
        }
        catch (...)
        {
            InvalidateComparison(result);
            result.m_status = LiveReconciliationStatus::Unverifiable;
            AddDiagnostic(result, limits, LiveReconciliationReason::UnexpectedFailure);
            return result;
        }
    }
}
