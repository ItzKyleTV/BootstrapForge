#pragma once

// Private, read-only projections used by the native Store inspector. These
// records are claims decoded from unauthenticated bytes; they are not native
// observations, authorship, approval, or execution authority.

#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>

#include <string>
#include <string_view>
#include <span>
#include <vector>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    struct CreationRecoveryParentClaim final
    {
        std::string RelativePath;
        std::string PhysicalId;
        std::uint8_t Kind = 0;
    };

    struct CreationRecoveryIntentProjection final
    {
        std::uint64_t OperationId = 0;
        std::uint32_t OperationKind = 0;
        std::string WorkspaceIdentity;
        std::string RootVersion;
        std::string RootPath;
        std::string RootPhysicalId;
        std::string JournalDirectoryPath;
        std::string JournalDirectoryPhysicalId;
        std::string IntentName;
        std::string StageJournalName;
        std::string StageLeaf;
        std::uint32_t ManifestVersion = 0;
        bool ExplicitRoot = false;
        bool ExplicitEmpty = false;
        Domain::Types::Hash RawManifestHash;
        std::string DesiredPolicyVersion;
        Application::Manifest::DesiredManifestValidationPolicy DesiredPolicy;
        Domain::Types::Hash C2Fingerprint;
        Domain::Types::Hash IntentIdentity;
        std::string C2Version;
        std::string ScanPolicy;
        Filesystem::PhysicalSnapshotLimits ScanLimits;
        Reconciliation::ReconciliationPreviewLimits PreviewLimits;
        ExactFileCreationIntentLimits IntentLimits;
        std::string RelativePath;
        std::string LogicalId;
        std::uint8_t Kind = 0;
        std::uint8_t Preimage = 0;
        std::uint8_t DestinationObservation = 0;
        std::uint64_t DesiredSize = 0;
        Domain::Types::Hash DesiredHash;
        // Internal non-owning view into the caller-owned encoded intent. It
        // is valid only while that exact immutable byte span remains alive.
        // Public reports never receive or retain this snapshot view.
        std::span<const std::byte> DesiredBytesView;
        std::vector<CreationRecoveryParentClaim> Parents;
        ExactFileCreationDeferredScope Deferred;
        Domain::Types::Hash PayloadIntegrityBlake3;
        Domain::Types::Hash FullEncodedBlake3;
    };

    struct CreationRecoveryStageProjection final
    {
        std::uint64_t OperationId = 0;
        std::uint32_t OperationKind = 0;
        Domain::Types::Hash IntentFullEncodedBlake3;
        std::string WorkspaceIdentity;
        std::string RootVersion;
        std::string RootPath;
        std::string RootPhysicalId;
        std::string JournalDirectoryPath;
        std::string JournalDirectoryPhysicalId;
        std::string IntentName;
        std::string StageJournalName;
        std::string StageLeaf;
        std::string RelativePath;
        Domain::Types::Hash IntentIdentity;
        std::uint64_t DesiredSize = 0;
        Domain::Types::Hash DesiredHash;
        std::string StagePhysicalId;
        std::uint64_t StageSize = 0;
        Domain::Types::Hash StageHash;
        Domain::Types::Hash PayloadIntegrityBlake3;
        Domain::Types::Hash FullEncodedBlake3;
    };

    struct CreationRecoveryArtifactLocators final
    {
        std::string JournalDirectoryPath;
        std::string IntentFileName;
        std::string StageJournalFileName;
        std::string StageLeafName;
    };

    // All functions below validate the complete codec record before returning
    // claims. Intent projection exposes the payload only as a non-owning span
    // tied to the encoded input lifetime; it never duplicates snapshot bytes.
    [[nodiscard]] bool ProjectCreationIntent(
        std::span<const std::byte> encoded,
        const CreationRecoveryLimits& limits,
        CreationRecoveryIntentProjection& projection,
        CreationRecoveryError& error) noexcept;

    [[nodiscard]] bool ProjectCreationStage(
        std::span<const std::byte> encoded,
        const CreationRecoveryLimits& limits,
        CreationRecoveryStageProjection& projection,
        CreationRecoveryError& error) noexcept;

    [[nodiscard]] bool ValidateEncodedCreationPair(
        std::span<const std::byte> intent,
        std::span<const std::byte> stage,
        const CreationRecoveryLimits& limits,
        Domain::Types::Hash& intentFullEncodedBlake3,
        Domain::Types::Hash& stageFullEncodedBlake3,
        CreationRecoveryError& error) noexcept;

    [[nodiscard]] bool CreationIntentBytesMatch(
        std::span<const std::byte> encodedIntent,
        std::span<const std::byte> candidateBytes,
        const CreationRecoveryLimits& limits,
        bool& matches,
        std::uint64_t& desiredSize,
        Domain::Types::Hash& desiredHash,
        Domain::Types::Hash& candidateHash,
        CreationRecoveryError& error) noexcept;

    // Measures the exact v1 stage-record encoding using only the known byte
    // length of its future physical-ID field. It does not invent or accept a
    // stage observation and performs no allocation or filesystem access.
    [[nodiscard]] bool MeasureCreationStageRecordEncodedBytes(
        std::span<const std::byte> encodedIntent,
        std::size_t stagePhysicalIdBytes,
        const CreationRecoveryLimits& limits,
        std::size_t& encodedBytes,
        CreationRecoveryError& error) noexcept;

    // Shared deterministic locator derivation. It does not inspect or create
    // any filesystem path and the returned names do not establish ownership.
    [[nodiscard]] bool DeriveCreationRecoveryArtifactLocators(
        std::string_view rootCanonicalPath,
        std::uint64_t operationId,
        CreationRecoveryArtifactLocators& locators) noexcept;
}
