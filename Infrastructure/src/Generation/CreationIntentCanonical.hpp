#pragma once

#include <BootstrapForge/Application/Manifest/ValidatedDesiredManifest.hpp>
#include <BootstrapForge/Domain/Types/Hash.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace BootstrapForge::Infrastructure::Generation::Detail
{
    struct CreationIntentCanonicalParent final
    {
        std::string_view RelativePath;
        std::string_view PhysicalId;
        std::uint8_t Kind = 0;
    };

    struct CreationIntentCanonicalFields final
    {
        std::uint32_t ManifestVersion = 0;
        bool HasExplicitRoot = false;
        bool IsExplicitEmpty = false;
        Domain::Types::Hash RawManifestHash;
        const Application::Manifest::DesiredManifestValidationPolicy* DesiredPolicy = nullptr;
        Domain::Types::Hash C2Fingerprint;
        std::string_view C2FingerprintVersion;
        std::string_view ScanPolicyVersion;
        const Filesystem::PhysicalSnapshotRootIdentity* Root = nullptr;
        const Filesystem::PhysicalSnapshotLimits* ScanLimits = nullptr;
        const Reconciliation::ReconciliationPreviewLimits* PreviewLimits = nullptr;
        const ExactFileCreationIntentLimits* IntentLimits = nullptr;
        std::string_view RelativePath;
        std::string_view LogicalId;
        std::uint64_t DesiredSize = 0;
        Domain::Types::Hash DesiredHash;
        std::span<const CreationIntentCanonicalParent> Parents;
        ExactFileCreationDeferredScope Deferred;
    };

    struct CreationIntentCanonicalResult final
    {
        bool Valid = false;
        Domain::Types::Hash Identity;
        std::size_t EncodedBytes = 0;
    };

    [[nodiscard]] CreationIntentCanonicalResult ComputeCreationIntentIdentity(
        const CreationIntentCanonicalFields& fields,
        std::size_t maximumBytes) noexcept;
}
