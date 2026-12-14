#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Filesystem/PhysicalFilesystemSnapshot.hpp>
#include <BootstrapForge/Infrastructure/Generation/CreationRecoveryCodec.hpp>
#include "../../Infrastructure/src/Generation/CreationRecoveryCodecInternal.hpp"
#include <BootstrapForge/Infrastructure/Generation/ExactFileCreationIntentPreparation.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalCodec.hpp>
#include <BootstrapForge/Infrastructure/Reconciliation/ReconciliationPreview.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include <BootstrapForge/Domain/Models/ArchitectureModel.hpp>
#include <BootstrapForge/Domain/Models/Resource.hpp>
#include <BootstrapForge/Domain/Types/Name.hpp>
#include <BootstrapForge/Domain/Types/Path.hpp>
#include <BootstrapForge/Domain/Types/ResourceId.hpp>
#include <BootstrapForge/Domain/Values/FileContent.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using namespace BootstrapForge;
    using Domain::Types::Hash;
    using Infrastructure::Generation::CreationRecoveryCodec;
    using Infrastructure::Generation::CreationRecoveryError;
    using Infrastructure::Generation::CreationRecoveryLimits;
    using Infrastructure::Generation::CreationRecoveryStageObservation;

    void Require(bool value, std::string_view message)
    {
        if (!value) throw std::runtime_error(std::string(message));
    }

    Hash HashBytes(std::span<const std::byte> bytes)
    { return Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(bytes); }
    Hash HashText(std::string_view bytes)
    { return HashBytes(std::as_bytes(std::span(bytes.data(), bytes.size()))); }

    std::string PhysicalId(std::size_t value)
    {
        constexpr std::string_view hex = "0123456789abcdef";
        std::string tail(32, '0');
        for (std::size_t i = 0; i < 8; ++i)
            tail[31 - i] = hex[(value >> (i * 4)) & 0xf];
        return "bf-win-fileid-v1:0000000000000001:" + tail;
    }

    std::string ManifestBytes(std::string content, bool nested = false, bool pretty = false)
    {
        nlohmann::json root;
        root["version"] = 1;
        root["resources"] = nlohmann::json::array();
        if (nested)
            root["resources"].push_back({{"id", "source-dir"}, {"path", "/src"}, {"kind", "directory"}});
        if (nested)
            root["resources"].push_back({{"id", "deep-dir"}, {"path", "/src/deep"}, {"kind", "directory"}});
        root["resources"].push_back({{"id", "selected-file"},
            {"path", nested ? "/src/deep/new.bin" : "/new.bin"},
            {"kind", "file"}, {"content", std::move(content)}});
        root["relationships"] = nlohmann::json::array();
        return root.dump(pretty ? 2 : -1);
    }

    Infrastructure::Filesystem::PhysicalFilesystemSnapshot Snapshot(bool nested,
        std::string rootPath = R"(\\?\C:\BF011E4A-fixture)")
    {
        using namespace Infrastructure::Filesystem;
        using Domain::Models::ArchitectureModel;
        using Domain::Models::Resource;
        using Domain::Models::ResourceKind;
        using Domain::Types::Name;
        using Domain::Types::Path;
        using Domain::Types::ResourceId;
        using Domain::Values::FileContent;
        PhysicalFilesystemSnapshot snapshot;
        snapshot.Status = PhysicalSnapshotStatus::Complete;
        snapshot.AppliedLimits = {};
        snapshot.Root = {"bf-win-root-v1", std::move(rootPath), PhysicalId(1)};
        snapshot.RelationshipsOutOfScope = true;
        std::vector<Resource> resources;
        std::size_t directories = 1;
        std::size_t next = 2;
        auto addDirectory = [&](std::string path, std::string id)
        {
            const std::filesystem::path p("/" + path);
            Resource seed(ResourceId{}, Name(p.filename().string()), Path(p), ResourceKind::Directory, std::nullopt);
            const Hash logical = HashText(seed.IdentityCanonical());
            resources.emplace_back(ResourceId(logical), Name(p.filename().string()), Path(p), ResourceKind::Directory, std::nullopt);
            PhysicalSnapshotEvidence e; e.RelativePath = std::move(path); e.Kind = ResourceKind::Directory; e.PhysicalId = std::move(id);
            snapshot.Evidence.push_back(std::move(e)); ++directories;
        };
        if (nested)
        {
            addDirectory("src", PhysicalId(next++));
            addDirectory("src/deep", PhysicalId(next++));
        }
        snapshot.Model = ArchitectureModel(std::move(resources), {});
        snapshot.Metrics.EntriesVisited = snapshot.Evidence.size();
        snapshot.Metrics.DirectoriesRevalidated = directories * 2;
        return snapshot;
    }

    struct Fixture final
    {
        Application::Manifest::DesiredManifestValidationResult Desired;
        Infrastructure::Reconciliation::ReconciliationPreview Preview;
        Infrastructure::Generation::PreparedExactFileCreationIntent Intent;

        Fixture(std::string content, bool nested = false,
            Infrastructure::Generation::ExactFileCreationIntentLimits limits = {}, bool pretty = false,
            std::string rootPath = R"(\\?\C:\BF011E4A-fixture)")
            : Desired(Infrastructure::Validation::DesiredManifestValidator{}.ValidateBytes(ManifestBytes(content, nested, pretty))),
              Preview(Infrastructure::Reconciliation::ReconciliationPreviewBuilder{}.Build(Desired, Snapshot(nested, std::move(rootPath)))),
              Intent(PrepareIntent(nested, limits))
        {}

        Infrastructure::Generation::PreparedExactFileCreationIntent PrepareIntent(
            bool nested, const Infrastructure::Generation::ExactFileCreationIntentLimits& limits)
        {
            auto result = Infrastructure::Generation::ExactFileCreationIntentPreparer{}.Prepare(
                Desired, Preview, nested ? "src/deep/new.bin" : "new.bin", limits);
            Require(result.Succeeded(), "the pure E2 fixture should be ready");
            return std::move(*result.Intent);
        }
    };

    std::vector<std::byte> Copy(std::span<const std::byte> bytes)
    { return {bytes.begin(), bytes.end()}; }

    void AppendU8(std::vector<std::byte>& out, std::uint8_t value)
    { out.push_back(static_cast<std::byte>(value)); }
    void AppendU32(std::vector<std::byte>& out, std::uint32_t value)
    { for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::byte>((value >> (i * 8)) & 0xff)); }
    void AppendU64(std::vector<std::byte>& out, std::uint64_t value)
    { for (unsigned i = 0; i < 8; ++i) out.push_back(static_cast<std::byte>((value >> (i * 8)) & 0xff)); }
    void AppendString(std::vector<std::byte>& out, std::string_view value)
    {
        AppendU64(out, value.size());
        const auto bytes = std::as_bytes(std::span(value.data(), value.size()));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    void AppendHashValue(std::vector<std::byte>& out, const Hash& value)
    {
        AppendU64(out, Hash::Size);
        out.insert(out.end(), value.Bytes().begin(), value.Bytes().end());
    }

    Hash OriginalE2CanonicalFingerprint(const Infrastructure::Generation::PreparedExactFileCreationIntent& intent,
        const Infrastructure::Generation::ExactFileCreationDeferredScope* deferredOverride = nullptr,
        const Application::Manifest::DesiredManifestValidationPolicy* policyOverride = nullptr)
    {
        std::vector<std::byte> bytes;
        const auto& binding = intent.Binding();
        const auto& desiredPolicy = policyOverride == nullptr ? binding.DesiredValidationLimits : *policyOverride;
        const auto& root = binding.ReviewedRoot;
        const auto& scan = binding.ScanLimits;
        const auto& preview = binding.PreviewLimits;
        const auto& e2 = intent.Limits();
        AppendString(bytes, "BootstrapForge/ExactRegularFileCreateIntent/v1");
        AppendU32(bytes, 1); AppendU32(bytes, 1);
        AppendU32(bytes, binding.DesiredManifestVersion);
        AppendU8(bytes, binding.HasExplicitLogicalRoot ? 1 : 0);
        AppendU8(bytes, binding.IsExplicitEmptyIntent ? 1 : 0);
        AppendHashValue(bytes, binding.RawManifestHash);
        AppendString(bytes, Application::Manifest::DesiredManifestValidationPolicyVersion);
        AppendU64(bytes, desiredPolicy.MaxManifestBytes);
        AppendU32(bytes, desiredPolicy.MaxResourcesAndRelationships);
        AppendU32(bytes, desiredPolicy.MaxPathBytes);
        AppendU64(bytes, desiredPolicy.MaxFileContentBytes);
        AppendU64(bytes, desiredPolicy.MaxTotalContentBytes);
        AppendU32(bytes, desiredPolicy.MaxNestingDepth);
        AppendU32(bytes, desiredPolicy.MaxStructuralEvents);
        AppendU32(bytes, desiredPolicy.MaxDiagnostics);
        AppendHashValue(bytes, binding.C2SemanticFingerprint);
        AppendString(bytes, binding.C2FingerprintVersion);
        AppendString(bytes, binding.ScanPolicyVersion);
        AppendString(bytes, root.Version); AppendString(bytes, root.CanonicalPath); AppendString(bytes, root.PhysicalId);
        AppendU64(bytes, scan.MaxEntries); AppendU64(bytes, scan.MaxDepth); AppendU64(bytes, scan.MaxPathBytes);
        AppendU64(bytes, scan.MaxFileBytes); AppendU64(bytes, scan.MaxAggregateBytes); AppendU64(bytes, scan.MaxDiagnostics);
        AppendU64(bytes, preview.MaxEntries); AppendU64(bytes, preview.MaxExcludedEntries); AppendU64(bytes, preview.MaxPathBytes);
        AppendU64(bytes, preview.MaxTotalPathBytes); AppendU64(bytes, preview.MaxRetainedTextBytes);
        AppendU64(bytes, preview.MaxFingerprintBytes); AppendU64(bytes, preview.MaxDiagnostics);
        AppendU64(bytes, e2.MaxPathBytes); AppendU64(bytes, e2.MaxComponentBytes); AppendU64(bytes, e2.MaxLogicalIdBytes);
        AppendU64(bytes, e2.MaxPreviewEntries); AppendU64(bytes, e2.MaxParentDirectories); AppendU64(bytes, e2.MaxDesiredFileBytes);
        AppendU64(bytes, e2.MaxMetadataBytes); AppendU64(bytes, e2.MaxCanonicalBytes);
        AppendString(bytes, intent.RelativePath()); AppendString(bytes, intent.DesiredLogicalId());
        AppendU8(bytes, 1); AppendU8(bytes, 1); AppendU8(bytes, 1);
        AppendU64(bytes, intent.DesiredSize()); AppendHashValue(bytes, intent.DesiredBlake3());
        AppendU64(bytes, intent.ParentDirectories().size());
        for (const auto& parent : intent.ParentDirectories())
        {
            AppendString(bytes, parent.RelativePath); AppendString(bytes, parent.ObservedPhysicalId); AppendU8(bytes, 0);
        }
        const auto& deferred = deferredOverride == nullptr ? intent.DeferredScope() : *deferredOverride;
        AppendU64(bytes, deferred.PreviewEntries); AppendU64(bytes, deferred.OtherCreateCandidates);
        AppendU64(bytes, deferred.DeferredUpdateCandidates); AppendU64(bytes, deferred.UnchangedEntries);
        AppendU64(bytes, deferred.InformationalUnmanagedExtras);
        return HashBytes(bytes);
    }

    void RefreshPayloadDigest(std::vector<std::byte>& bytes)
    {
        Require(bytes.size() >= CreationRecoveryCodec::HeaderBytes + CreationRecoveryCodec::TrailerBytes,
            "test record has a complete framing area");
        const auto payloadSizeOffset = 16u;
        std::uint64_t payloadSize = 0;
        for (unsigned int i = 0; i < 8; ++i)
            payloadSize |= static_cast<std::uint64_t>(std::to_integer<unsigned int>(bytes[payloadSizeOffset + i])) << (i * 8);
        Require(payloadSize == bytes.size() - CreationRecoveryCodec::HeaderBytes - CreationRecoveryCodec::TrailerBytes,
            "test record payload size is canonical");
        const auto payload = std::span<const std::byte>(bytes).subspan(CreationRecoveryCodec::HeaderBytes,
            static_cast<std::size_t>(payloadSize));
        const auto hash = HashBytes(payload);
        std::copy(hash.Bytes().begin(), hash.Bytes().end(), bytes.end() - CreationRecoveryCodec::TrailerBytes);
    }

    std::size_t FindText(const std::vector<std::byte>& bytes, std::string_view text)
    {
        const auto needle = std::as_bytes(std::span(text.data(), text.size()));
        const auto found = std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end());
        Require(found != bytes.end(), "test bytes contain the requested field");
        return static_cast<std::size_t>(std::distance(bytes.begin(), found));
    }

    std::size_t FindBytes(const std::vector<std::byte>& bytes, std::span<const std::byte> needle)
    {
        const auto found = std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end());
        Require(found != bytes.end(), "test bytes contain the requested byte field");
        return static_cast<std::size_t>(std::distance(bytes.begin(), found));
    }

    void StoreU64(std::vector<std::byte>& bytes, std::size_t offset, std::uint64_t value)
    {
        Require(offset <= bytes.size() && sizeof(value) <= bytes.size() - offset,
            "test u64 field lies within the encoded record");
        for (unsigned int i = 0; i < 8; ++i)
            bytes[offset + i] = static_cast<std::byte>((value >> (i * 8)) & 0xff);
    }

    void StoreU32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value)
    {
        Require(offset <= bytes.size() && sizeof(value) <= bytes.size() - offset,
            "test u32 field lies within the encoded record");
        for (unsigned int i = 0; i < 4; ++i)
            bytes[offset + i] = static_cast<std::byte>((value >> (i * 8)) & 0xff);
    }

    void SkipEncodedString(const std::vector<std::byte>& bytes, std::size_t& offset)
    {
        Require(offset <= bytes.size() && 8 <= bytes.size() - offset,
            "test string length prefix lies within the encoded record");
        std::uint64_t length = 0;
        for (unsigned int i = 0; i < 8; ++i)
            length |= static_cast<std::uint64_t>(std::to_integer<unsigned int>(bytes[offset + i])) << (i * 8);
        offset += 8;
        Require(length <= bytes.size() - offset, "test string payload lies within the encoded record");
        offset += static_cast<std::size_t>(length);
    }

    bool ContainsBytes(std::span<const std::byte> haystack, std::span<const std::byte> needle)
    {
        return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end()) != haystack.end();
    }

    void TestIntentRoundTripAndExactRawBytes()
    {
        const std::string binary("\0new\0x", 6);
        Fixture fixture(binary);
        CreationRecoveryCodec codec;
        auto first = codec.PrepareIntent(fixture.Intent, 42, PhysicalId(90));
        const auto second = codec.PrepareIntent(fixture.Intent, 42, PhysicalId(90));
        Require(first.Succeeded() && second.Succeeded(), "intent record preparation succeeds");
        Require(OriginalE2CanonicalFingerprint(fixture.Intent) == fixture.Intent.IntentIdentity().value(),
            "shared canonical writer preserves the established E2 semantic identity bytes");
        Require(first.Record->EncodedBytes().size() == second.Record->EncodedBytes().size() &&
            std::equal(first.Record->EncodedBytes().begin(), first.Record->EncodedBytes().end(), second.Record->EncodedBytes().begin()),
            "identical explicit inputs encode deterministically");
        Require(first.Record->IsExecutionAuthority() == false, "intent record is not execution authority");
        Require(first.Record->EncodedBytes().size() == 1'089,
            "format-v1 intent fixture keeps its encoded layout size stable");
        Require(first.Record->FullEncodedBlake3().ToHex() == "62b2b86e5f8109986d7e2c6670cddcf605e2117f5c476d4ea0020fbf2d9312c7",
            "format-v1 intent fixture keeps its full encoded digest stable");
        const auto encoded = first.Record->EncodedBytes();
        Require(encoded[12] == std::byte{1} && encoded[13] == std::byte{0} &&
            encoded[14] == std::byte{0} && encoded[15] == std::byte{0},
            "intent phase header and reserved fields match the documented layout");
        Require(first.Record->PayloadIntegrityBlake3() != first.Record->FullEncodedBlake3(),
            "payload integrity and full encoded fingerprints are distinct values");
        const auto payload = encoded.subspan(CreationRecoveryCodec::HeaderBytes,
            encoded.size() - CreationRecoveryCodec::HeaderBytes - CreationRecoveryCodec::TrailerBytes);
        Require(HashBytes(payload) == first.Record->PayloadIntegrityBlake3() &&
            HashBytes(encoded) == first.Record->FullEncodedBlake3(),
            "payload and complete-record fingerprints cover their documented byte ranges");
        Require(ContainsBytes(encoded, std::as_bytes(std::span(binary.data(), binary.size()))),
            "exact NUL-containing desired bytes are preserved without text conversion");
        const auto decoded = codec.DecodeIntent(first.Record->EncodedBytes());
        Require(decoded.Succeeded(), "intent record decodes");
        Require(decoded.Record->FullEncodedBlake3() == first.Record->FullEncodedBlake3() &&
            decoded.Record->IntentIdentity() == fixture.Intent.IntentIdentity().value(),
            "decoded record retains full and semantic identities");
        Require(std::equal(decoded.Record->EncodedBytes().begin(), decoded.Record->EncodedBytes().end(),
            encoded.begin(), encoded.end()),
            "decoded round trip retains exact canonical bytes");
        auto moved = std::move(*first.Record);
        Require(moved.IsReady() && !first.Record->IsReady(), "moving an intent record invalidates its source");
        moved = std::move(moved);
        Require(moved.IsReady(), "self move assignment preserves an intent record");
    }

    void TestEmptyContentAndPairedStageRecord()
    {
        Fixture fixture("");
        CreationRecoveryCodec codec;
        const auto intent = codec.PrepareIntent(fixture.Intent, 7, PhysicalId(90));
        Require(intent.Succeeded(), "zero-byte desired file remains distinct from absent preimage");
        const auto stageId = PhysicalId(91);
        const CreationRecoveryStageObservation observation{stageId, 0, HashText("")};
        const auto stage = codec.PrepareStageRecord(*intent.Record, observation);
        Require(stage.Succeeded() && !stage.Record->IsPairedEvidence(),
            "stage record is created as unpaired claimed evidence");
        std::size_t measuredStageBytes = 0;
        CreationRecoveryError measureError = CreationRecoveryError::InvalidIntent;
        Require(Infrastructure::Generation::Detail::MeasureCreationStageRecordEncodedBytes(
                intent.Record->EncodedBytes(), stageId.size(), {},
                measuredStageBytes, measureError) &&
            measuredStageBytes == stage.Record->EncodedBytes().size(),
            "prospective phase-two measurement must exactly match the codec without fabricating a stage identity");
        Require(stage.Record->EncodedBytes().size() == 771 &&
            stage.Record->FullEncodedBlake3().ToHex() ==
                "bcfe44d504857b7fe813d0fc2265729fa0c34fd14c2ce0edfdf75383046e8654",
            "format-v1 stage fixture keeps its encoded layout and full digest stable");
        Require(stage.Record->IntentFullEncodedBlake3() == intent.Record->FullEncodedBlake3(),
            "stage record links the exact full intent encoding");
        const auto decodedStage = codec.DecodeStageRecord(stage.Record->EncodedBytes());
        Require(decodedStage.Succeeded() && !decodedStage.Record->IsPairedEvidence(),
            "standalone stage decoding does not establish a pair");
        Require(std::equal(decodedStage.Record->EncodedBytes().begin(), decodedStage.Record->EncodedBytes().end(),
            stage.Record->EncodedBytes().begin(), stage.Record->EncodedBytes().end()),
            "stage record round trip preserves exact canonical bytes");
        Require(codec.DecodeIntent(stage.Record->EncodedBytes()).Failure->Code == CreationRecoveryError::UnsupportedPhase,
            "intent decoder rejects the stage-bound phase");
        Require(codec.DecodeStageRecord(intent.Record->EncodedBytes()).Failure->Code == CreationRecoveryError::UnsupportedPhase,
            "stage decoder rejects the intent phase");
        auto pair = codec.ValidatePair(*intent.Record, *decodedStage.Record);
        Require(pair.Succeeded() && !pair.Pair->IsExecutionAuthority(),
            "matching intent and stage records validate as non-authoritative paired evidence");
        auto movedPair = std::move(*pair.Pair);
        Require(movedPair.IsReady() && !pair.Pair->IsReady(), "moving a validated pair invalidates its source");
    }

    void TestNestedParentsAndPairMismatch()
    {
        Fixture fixture(std::string("a\0b", 3), true);
        CreationRecoveryCodec codec;
        const auto intent = codec.PrepareIntent(fixture.Intent, 99, PhysicalId(90));
        Require(intent.Succeeded(), "nested parent intent is prepared");
        const auto stage = codec.PrepareStageRecord(*intent.Record,
            {PhysicalId(91), 3, HashText(std::string_view("a\0b", 3))});
        Require(stage.Succeeded() && codec.ValidatePair(*intent.Record, *stage.Record).Succeeded(),
            "ordered nested parent context pairs with stage observation");
        const auto anotherIntent = codec.PrepareIntent(fixture.Intent, 100, PhysicalId(90));
        Require(anotherIntent.Succeeded() &&
            !codec.ValidatePair(*anotherIntent.Record, *stage.Record).Succeeded(),
            "different operation nonce cannot pair with the stage record");
        Require(!codec.PrepareStageRecord(*intent.Record, {PhysicalId(2), 3, HashText(std::string_view("a\0b", 3))}).Succeeded(),
            "stage identity cannot alias a retained parent identity");
        Require(!codec.PrepareStageRecord(*intent.Record, {PhysicalId(92), 2, HashText(std::string_view("a\0b", 3))}).Succeeded(),
            "stage size must match the exact desired size");
        Require(!codec.PrepareStageRecord(*intent.Record, {PhysicalId(92), 3, HashText("different")}).Succeeded(),
            "stage hash must match the exact desired bytes");
        const std::string wrongVolume = "bf-win-fileid-v1:0000000000000002:0000000000000000000000000000005c";
        Require(!codec.PrepareStageRecord(*intent.Record, {wrongVolume, 3, HashText(std::string_view("a\0b", 3))}).Succeeded(),
            "stage identity must remain on the bound volume");

        const auto goodStage = codec.PrepareStageRecord(*intent.Record,
            {PhysicalId(92), 3, HashText(std::string_view("a\0b", 3))});
        auto changedLink = Copy(goodStage.Record->EncodedBytes());
        changedLink[CreationRecoveryCodec::HeaderBytes + 8 + 4] ^= std::byte{1};
        RefreshPayloadDigest(changedLink);
        const auto unpairedStage = codec.DecodeStageRecord(changedLink);
        Require(unpairedStage.Succeeded() && !codec.ValidatePair(*intent.Record, *unpairedStage.Record).Succeeded(),
            "stage record with a changed full-intent link cannot pair even with refreshed payload integrity");
        auto changedPath = Copy(goodStage.Record->EncodedBytes());
        const auto pathOffset = FindText(changedPath, "src/deep/new.bin");
        changedPath[pathOffset + 9] = static_cast<std::byte>('o');
        RefreshPayloadDigest(changedPath);
        const auto pathStage = codec.DecodeStageRecord(changedPath);
        Require(pathStage.Succeeded() && !codec.ValidatePair(*intent.Record, *pathStage.Record).Succeeded(),
            "a valid but differently scoped destination cannot pair");

        auto aliasedJournalDirectory = Copy(goodStage.Record->EncodedBytes());
        const auto journalIdOffset = FindText(aliasedJournalDirectory, PhysicalId(90));
        const auto rootId = PhysicalId(1);
        const auto rootIdBytes = std::as_bytes(std::span(rootId.data(), rootId.size()));
        std::copy(rootIdBytes.begin(), rootIdBytes.end(), aliasedJournalDirectory.begin() +
            static_cast<std::ptrdiff_t>(journalIdOffset));
        RefreshPayloadDigest(aliasedJournalDirectory);
        Require(codec.DecodeStageRecord(aliasedJournalDirectory).Failure->Code == CreationRecoveryError::InvalidPathOrIdentity,
            "standalone stage record rejects a journal directory identity aliased to the root");

        CreationRecoveryLimits exactParents;
        exactParents.MaxParents = 2;
        Require(codec.DecodeStageRecord(goodStage.Record->EncodedBytes(), exactParents).Succeeded(),
            "standalone stage accepts the exact path-derived parent count");
        --exactParents.MaxParents;
        Require(codec.DecodeStageRecord(goodStage.Record->EncodedBytes(), exactParents).Failure->Code ==
                CreationRecoveryError::ParentLimitExceeded,
            "standalone stage enforces the path-derived parent cap");
    }

    void TestStrictFramingAndSemanticRevalidation()
    {
        Fixture fixture("payload");
        CreationRecoveryCodec codec;
        const auto intent = codec.PrepareIntent(fixture.Intent, 123, PhysicalId(90));
        Require(intent.Succeeded(), "fixture intent prepared");
        const auto bytes = Copy(intent.Record->EncodedBytes());
        Require(!codec.DecodeIntent(std::span<const std::byte>(bytes).first(bytes.size() - 1)).Succeeded(),
            "truncated record rejected");
        auto trailing = bytes; trailing.push_back(std::byte{0});
        Require(!codec.DecodeIntent(trailing).Succeeded(), "trailing byte rejected");
        auto unknownVersion = bytes; unknownVersion[8] = std::byte{2};
        Require(codec.DecodeIntent(unknownVersion).Failure->Code == CreationRecoveryError::UnsupportedVersion,
            "unknown version rejected");
        auto unknownPhase = bytes; unknownPhase[12] = std::byte{9};
        Require(codec.DecodeIntent(unknownPhase).Failure->Code == CreationRecoveryError::UnsupportedPhase,
            "unknown phase rejected");
        auto flags = bytes; flags[13] = std::byte{1};
        Require(codec.DecodeIntent(flags).Failure->Code == CreationRecoveryError::InvalidFlags,
            "nonzero reserved flags rejected");
        auto oversizedLength = bytes;
        for (unsigned i = 0; i < 8; ++i) oversizedLength[16 + i] = std::byte{0xff};
        Require(codec.DecodeIntent(oversizedLength).Failure->Code == CreationRecoveryError::Truncated,
            "overflowing payload length is rejected before allocation");
        auto invalidOperation = bytes;
        invalidOperation[CreationRecoveryCodec::HeaderBytes + 8] = std::byte{2};
        RefreshPayloadDigest(invalidOperation);
        Require(!codec.DecodeIntent(invalidOperation).Succeeded(), "unsupported operation kind rejected");
        auto invalidLocator = bytes;
        const auto locatorOffset = FindText(invalidLocator, "create-intent-123.bfjournal");
        invalidLocator[locatorOffset] = static_cast<std::byte>('x');
        RefreshPayloadDigest(invalidLocator);
        Require(!codec.DecodeIntent(invalidLocator).Succeeded(), "non-derived artifact locator rejected");
        auto v1Magic = bytes;
        constexpr std::array<std::byte, 8> oldMagic{
            static_cast<std::byte>('B'), static_cast<std::byte>('F'), static_cast<std::byte>('R'),
            static_cast<std::byte>('J'), static_cast<std::byte>('N'), static_cast<std::byte>('L'),
            static_cast<std::byte>('\r'), static_cast<std::byte>('\n')};
        std::copy(oldMagic.begin(), oldMagic.end(), v1Magic.begin());
        Require(!codec.DecodeIntent(v1Magic).Succeeded(), "v1 magic is not interpreted as creation intent");

        Fixture nested("content", true);
        auto nestedIntent = codec.PrepareIntent(nested.Intent, 124, PhysicalId(90));
        Require(nestedIntent.Succeeded() && nested.Intent.DeferredScope().UnchangedEntries >= 2,
            "nested fixture provides observed parent entries for semantic validation");
        auto semanticallyAltered = Copy(nestedIntent.Record->EncodedBytes());
        auto malformedDeferred = nested.Intent.DeferredScope();
        --malformedDeferred.UnchangedEntries;
        const auto reboundIdentity = OriginalE2CanonicalFingerprint(nested.Intent, &malformedDeferred);
        const auto oldIdentityOffset = FindBytes(semanticallyAltered,
            nested.Intent.IntentIdentity()->Bytes());
        std::copy(reboundIdentity.Bytes().begin(), reboundIdentity.Bytes().end(),
            semanticallyAltered.begin() + static_cast<std::ptrdiff_t>(oldIdentityOffset));
        const std::size_t deferredStart = semanticallyAltered.size() - CreationRecoveryCodec::TrailerBytes - 5 * 8;
        StoreU64(semanticallyAltered, deferredStart + 3 * 8, malformedDeferred.UnchangedEntries);
        RefreshPayloadDigest(semanticallyAltered);
        Require(codec.DecodeIntent(semanticallyAltered).Failure->Code == CreationRecoveryError::InvalidField,
            "malformed deferred counts fail after payload integrity and E2 semantic identity are recomputed");

        auto shortManifestPath = Copy(nestedIntent.Record->EncodedBytes());
        std::size_t policyOffset = CreationRecoveryCodec::HeaderBytes + 8 + 4;
        for (unsigned int field = 0; field < 9; ++field) SkipEncodedString(shortManifestPath, policyOffset);
        policyOffset += 4 + 2 + Hash::Size;
        SkipEncodedString(shortManifestPath, policyOffset);
        policyOffset += 8 + 4;
        auto tooShortPolicy = nested.Intent.Binding().DesiredValidationLimits;
        tooShortPolicy.MaxPathBytes = static_cast<std::uint32_t>(nested.Intent.RelativePath().size());
        StoreU32(shortManifestPath, policyOffset, tooShortPolicy.MaxPathBytes);
        const auto shortPolicyIdentity = OriginalE2CanonicalFingerprint(nested.Intent, nullptr, &tooShortPolicy);
        const auto pathIdentityOffset = FindBytes(shortManifestPath, nested.Intent.IntentIdentity()->Bytes());
        std::copy(shortPolicyIdentity.Bytes().begin(), shortPolicyIdentity.Bytes().end(),
            shortManifestPath.begin() + static_cast<std::ptrdiff_t>(pathIdentityOffset));
        RefreshPayloadDigest(shortManifestPath);
        Require(codec.DecodeIntent(shortManifestPath).Failure->Code == CreationRecoveryError::InvalidPathOrIdentity,
            "selected leading-slash manifest path must fit the recorded desired-policy path cap");
        auto corrupted = bytes; corrupted[CreationRecoveryCodec::HeaderBytes] ^= std::byte{1};
        Require(codec.DecodeIntent(corrupted).Failure->Code == CreationRecoveryError::IntegrityMismatch,
            "payload corruption without a refreshed trailer is rejected");
    }

    void TestBoundariesAndMoveInvalidation()
    {
        Fixture fixture("123456");
        CreationRecoveryCodec codec;
        CreationRecoveryLimits exact;
        exact.MaxDesiredBytes = 6;
        auto ready = codec.PrepareIntent(fixture.Intent, 5, PhysicalId(90), exact);
        Require(ready.Succeeded(), "desired-content cap accepts exact size");
        auto shortDesired = exact; shortDesired.MaxDesiredBytes = 5;
        Require(codec.PrepareIntent(fixture.Intent, 5, PhysicalId(90), shortDesired).Failure->Code ==
            CreationRecoveryError::DesiredLimitExceeded, "desired-content cap rejects one-under limit");
        auto exactRecordCap = exact; exactRecordCap.MaxRecordBytes = ready.Record->EncodedBytes().size();
        Require(codec.DecodeIntent(ready.Record->EncodedBytes(), exactRecordCap).Succeeded(),
            "encoded record cap accepts exact byte length");
        --exactRecordCap.MaxRecordBytes;
        Require(codec.DecodeIntent(ready.Record->EncodedBytes(), exactRecordCap).Failure->Code ==
            CreationRecoveryError::RecordLimitExceeded, "encoded record cap rejects one-under limit");

        auto exactIntentPairCap = exact;
        exactIntentPairCap.MaxPairBytes = ready.Record->EncodedBytes().size();
        Require(codec.PrepareIntent(fixture.Intent, 5, PhysicalId(90), exactIntentPairCap).Succeeded() &&
            codec.DecodeIntent(ready.Record->EncodedBytes(), exactIntentPairCap).Succeeded(),
            "intent preparation and standalone decode accept an exact individual pair-cap boundary");
        --exactIntentPairCap.MaxPairBytes;
        Require(codec.PrepareIntent(fixture.Intent, 5, PhysicalId(90), exactIntentPairCap).Failure->Code ==
                CreationRecoveryError::PairLimitExceeded &&
            codec.DecodeIntent(ready.Record->EncodedBytes(), exactIntentPairCap).Failure->Code ==
                CreationRecoveryError::PairLimitExceeded,
            "intent preparation and decode reject records larger than the pair cap");

        const auto stage = codec.PrepareStageRecord(*ready.Record, {PhysicalId(91), 6, HashText("123456")});
        Require(stage.Succeeded(), "stage fixture prepared");
        auto exactStagePairCap = exact;
        exactStagePairCap.MaxPairBytes = stage.Record->EncodedBytes().size();
        Require(codec.DecodeStageRecord(stage.Record->EncodedBytes(), exactStagePairCap).Succeeded(),
            "standalone stage decode accepts an exact individual pair-cap boundary");
        --exactStagePairCap.MaxPairBytes;
        Require(codec.DecodeStageRecord(stage.Record->EncodedBytes(), exactStagePairCap).Failure->Code ==
                CreationRecoveryError::PairLimitExceeded,
            "standalone stage decode rejects a record larger than the pair cap");

        auto preparationPairCap = exact;
        preparationPairCap.MaxPairBytes = ready.Record->EncodedBytes().size() + stage.Record->EncodedBytes().size();
        Require(codec.PrepareStageRecord(*ready.Record, {PhysicalId(91), 6, HashText("123456")},
                preparationPairCap).Succeeded(),
            "stage preparation accepts an exact combined pair-cap boundary");
        --preparationPairCap.MaxPairBytes;
        Require(codec.PrepareStageRecord(*ready.Record, {PhysicalId(91), 6, HashText("123456")},
                preparationPairCap).Failure->Code == CreationRecoveryError::PairLimitExceeded,
            "stage preparation preserves the specific combined pair-limit failure");

        auto verificationLimit = exact;
        verificationLimit.MaxRecordBytes = ready.Record->EncodedBytes().size() - 1;
        Require(codec.PrepareStageRecord(*ready.Record, {PhysicalId(91), 6, HashText("123456")},
                verificationLimit).Failure->Code == CreationRecoveryError::RecordLimitExceeded &&
            codec.ValidatePair(*ready.Record, *stage.Record, verificationLimit).Failure->Code ==
                CreationRecoveryError::RecordLimitExceeded,
            "stage preparation and pair validation preserve underlying record-limit diagnostics");
        auto pairLimit = exact; pairLimit.MaxPairBytes = ready.Record->EncodedBytes().size() + stage.Record->EncodedBytes().size();
        Require(codec.ValidatePair(*ready.Record, *stage.Record, pairLimit).Succeeded(),
            "pair cap accepts exact combined encoding size");
        --pairLimit.MaxPairBytes;
        Require(codec.ValidatePair(*ready.Record, *stage.Record, pairLimit).Failure->Code ==
            CreationRecoveryError::PairLimitExceeded, "pair cap rejects one-under combined encoding size");
        auto metadata = exact; metadata.MaxMetadataBytes = 1;
        Require(!codec.PrepareIntent(fixture.Intent, 5, PhysicalId(90), metadata).Succeeded(),
            "metadata cap rejects the bounded path and identity fields");
        auto moved = std::move(*ready.Record);
        Require(moved.IsReady() && !ready.Record->IsReady(), "record move invalidates source readiness");
    }

    void TestExactMetadataPathAndParentCapsAndRawProvenance()
    {
        Fixture plain("same content");
        Fixture pretty("same content", false, {}, true);
        Require(plain.Preview.SemanticFingerprint() == pretty.Preview.SemanticFingerprint(),
            "formatting-only manifest changes retain C2 semantic identity");
        Require(plain.Desired.Desired()->RawManifestHash() != pretty.Desired.Desired()->RawManifestHash(),
            "formatting-only manifest changes alter exact raw provenance");
        CreationRecoveryCodec codec;
        const auto plainRecord = codec.PrepareIntent(plain.Intent, 5, PhysicalId(90));
        const auto prettyRecord = codec.PrepareIntent(pretty.Intent, 5, PhysicalId(90));
        Require(plainRecord.Succeeded() && prettyRecord.Succeeded() &&
            plainRecord.Record->FullEncodedBlake3() != prettyRecord.Record->FullEncodedBlake3(),
            "creation record binds raw provenance separately from semantic identity");

        const auto& intent = plain.Intent;
        const auto& binding = intent.Binding();
        const auto& physicalId = binding.ReviewedRoot.PhysicalId;
        const auto journalDirectory = binding.ReviewedRoot.CanonicalPath + "\\.bootstrapforge\\journals";
        const auto workspace = std::string("bf-win-workspace-v1|vol=") + physicalId.substr(17, 16) +
            "|file=" + physicalId.substr(34, 32) + "|path=" + binding.ReviewedRoot.CanonicalPath;
        const auto intentName = std::string("create-intent-5.bfjournal");
        const auto stageName = std::string("create-stage-5.bfjournal");
        const auto stageLeaf = std::string(".bf-journal-stage-5-0.tmp");
        const std::size_t metadataBytes = workspace.size() + binding.ReviewedRoot.Version.size() +
            binding.ReviewedRoot.CanonicalPath.size() + binding.ReviewedRoot.PhysicalId.size() +
            journalDirectory.size() + PhysicalId(90).size() + intentName.size() + stageName.size() + stageLeaf.size() +
            binding.DesiredManifestPolicyVersion.size() + binding.C2FingerprintVersion.size() +
            binding.ScanPolicyVersion.size() + intent.RelativePath().size() + intent.DesiredLogicalId().size();
        auto metadataExact = CreationRecoveryLimits{};
        metadataExact.MaxMetadataBytes = metadataBytes;
        Require(codec.PrepareIntent(intent, 5, PhysicalId(90), metadataExact).Succeeded(),
            "metadata cap accepts exact retained text total");
        --metadataExact.MaxMetadataBytes;
        Require(codec.PrepareIntent(intent, 5, PhysicalId(90), metadataExact).Failure->Code ==
            CreationRecoveryError::MetadataLimitExceeded,
            "metadata cap rejects one-under retained text total");

        std::size_t e2MetadataBytes = binding.ReviewedRoot.Version.size() +
            binding.ReviewedRoot.CanonicalPath.size() + binding.ReviewedRoot.PhysicalId.size() +
            intent.RelativePath().size() + intent.DesiredLogicalId().size() +
            binding.C2FingerprintVersion.size() + binding.DesiredManifestPolicyVersion.size() +
            binding.ScanPolicyVersion.size();
        for (const auto& parent : intent.ParentDirectories())
            e2MetadataBytes += parent.RelativePath.size() + parent.ObservedPhysicalId.size();
        auto e2ExactLimits = intent.Limits();
        e2ExactLimits.MaxMetadataBytes = e2MetadataBytes;
        Fixture e2Exact("same content", false, e2ExactLimits);
        const auto& exactIntent = e2Exact.Intent;
        const auto& exactBinding = exactIntent.Binding();
        const auto exactPhysicalId = exactBinding.ReviewedRoot.PhysicalId;
        const auto exactWorkspace = std::string("bf-win-workspace-v1|vol=") + exactPhysicalId.substr(17, 16) +
            "|file=" + exactPhysicalId.substr(34, 32) + "|path=" + exactBinding.ReviewedRoot.CanonicalPath;
        const auto exactJournalPath = exactBinding.ReviewedRoot.CanonicalPath + "\\.bootstrapforge\\journals";
        const auto exactIntentName = std::string("create-intent-5.bfjournal");
        const auto exactStageName = std::string("create-stage-5.bfjournal");
        const auto exactStageLeaf = std::string(".bf-journal-stage-5-0.tmp");
        const std::size_t codecMetadataBytes = e2MetadataBytes + exactWorkspace.size() + exactJournalPath.size() +
            PhysicalId(90).size() + exactIntentName.size() + exactStageName.size() + exactStageLeaf.size();
        CreationRecoveryLimits separateMetadataCaps;
        separateMetadataCaps.MaxMetadataBytes = codecMetadataBytes;
        Require(codec.PrepareIntent(exactIntent, 5, PhysicalId(90), separateMetadataCaps).Succeeded(),
            "E2 metadata at its exact cap fits an independently exact codec metadata cap");
        --separateMetadataCaps.MaxMetadataBytes;
        Require(codec.PrepareIntent(exactIntent, 5, PhysicalId(90), separateMetadataCaps).Failure->Code ==
                CreationRecoveryError::MetadataLimitExceeded,
            "codec retained metadata cap independently rejects one-under total");
        auto e2OneUnder = e2ExactLimits;
        --e2OneUnder.MaxMetadataBytes;
        const auto e2CapFailure = Infrastructure::Generation::ExactFileCreationIntentPreparer{}.Prepare(
            e2Exact.Desired, e2Exact.Preview, "new.bin", e2OneUnder);
        Require(e2CapFailure.Failure->Code ==
                Infrastructure::Generation::ExactFileCreationIntentError::MetadataLimitExceeded,
            "E2's independently measured metadata cap still rejects one-under");

        auto pathExact = CreationRecoveryLimits{}; pathExact.MaxPathBytes = intent.RelativePath().size();
        Require(codec.PrepareIntent(intent, 5, PhysicalId(90), pathExact).Succeeded(),
            "path cap accepts exact selected path length");
        --pathExact.MaxPathBytes;
        Require(!codec.PrepareIntent(intent, 5, PhysicalId(90), pathExact).Succeeded(),
            "path cap rejects one-under selected path length");

        Fixture nested("x", true);
        auto parentsExact = CreationRecoveryLimits{}; parentsExact.MaxParents = 2;
        Require(codec.PrepareIntent(nested.Intent, 5, PhysicalId(90), parentsExact).Succeeded(),
            "parent cap accepts exact retained parent count");
        --parentsExact.MaxParents;
        Require(!codec.PrepareIntent(nested.Intent, 5, PhysicalId(90), parentsExact).Succeeded(),
            "parent cap rejects one-under retained parent count");

        Fixture driveRoot("root path", false, {}, false, R"(\\?\C:\)");
        const auto driveRootRecord = codec.PrepareIntent(driveRoot.Intent, 5, PhysicalId(90));
        Require(driveRootRecord.Succeeded(), "pure drive-root identity fixture is valid");
        const std::string expectedDriveJournal = R"(\\?\C:\.bootstrapforge\journals)";
        const auto driveRootBytes = Copy(driveRootRecord.Record->EncodedBytes());
        Require(FindText(driveRootBytes, expectedDriveJournal) < driveRootBytes.size(),
            "derived journal path uses one separator after a drive-root path");
        auto invalidHardCap = CreationRecoveryLimits{};
        invalidHardCap.MaxRecordBytes += 1;
        Require(!CreationRecoveryCodec::LimitsAreValid(invalidHardCap),
            "caller cannot raise the hard record-size cap");

        const auto v1Rejects = Infrastructure::Generation::RecoveryJournalCodec::Decode(plainRecord.Record->EncodedBytes());
        Require(!v1Rejects.Succeeded(), "the legacy v1 replacement decoder rejects the creation format");
    }

    void TestCheckedReadOnlyProjectionAndSharedLocators()
    {
        using Infrastructure::Generation::Detail::CreationRecoveryIntentProjection;
        using Infrastructure::Generation::Detail::CreationRecoveryStageProjection;
        using Infrastructure::Generation::Detail::CreationRecoveryArtifactLocators;
        using Infrastructure::Generation::Detail::ProjectCreationIntent;
        using Infrastructure::Generation::Detail::ProjectCreationStage;
        using Infrastructure::Generation::Detail::ValidateEncodedCreationPair;
        using Infrastructure::Generation::Detail::CreationIntentBytesMatch;
        using Infrastructure::Generation::Detail::DeriveCreationRecoveryArtifactLocators;

        const std::string binary("a\0b", 3);
        Fixture fixture(binary, true);
        CreationRecoveryCodec codec;
        auto intent = codec.PrepareIntent(fixture.Intent, 700, PhysicalId(90));
        Require(intent.Succeeded(), "projection fixture intent is prepared");
        auto stage = codec.PrepareStageRecord(*intent.Record,
            {PhysicalId(91), binary.size(), HashText(std::string_view(binary.data(), binary.size()))});
        Require(stage.Succeeded(), "projection fixture stage record is prepared");

        CreationRecoveryIntentProjection intentProjection;
        CreationRecoveryError error{};
        Require(ProjectCreationIntent(intent.Record->EncodedBytes(), {}, intentProjection, error),
            "checked intent projection accepts an exact valid record");
        Require(intentProjection.OperationId == 700 &&
            intentProjection.RelativePath == "src/deep/new.bin" &&
            intentProjection.Parents.size() == 2 &&
            intentProjection.DesiredSize == binary.size() &&
            intentProjection.DesiredHash == HashText(std::string_view(binary.data(), binary.size())) &&
            intentProjection.FullEncodedBlake3 == intent.Record->FullEncodedBlake3() &&
            intentProjection.PayloadIntegrityBlake3 == intent.Record->PayloadIntegrityBlake3(),
            "projection exposes bounded checked claims and keeps payload/full hashes distinct");

        CreationRecoveryStageProjection stageProjection;
        Require(ProjectCreationStage(stage.Record->EncodedBytes(), {}, stageProjection, error) &&
            stageProjection.StagePhysicalId == PhysicalId(91) &&
            stageProjection.IntentFullEncodedBlake3 == intentProjection.FullEncodedBlake3,
            "stage projection preserves its stage claim and exact intent link");

        Hash intentFull, stageFull;
        Require(ValidateEncodedCreationPair(intent.Record->EncodedBytes(),
                stage.Record->EncodedBytes(), {}, intentFull, stageFull, error) &&
            intentFull == intent.Record->FullEncodedBlake3() &&
            stageFull == stage.Record->FullEncodedBlake3(),
            "encoded pair validation reuses the same checked cross-link rules without record copies");

        bool matches = false;
        std::uint64_t desiredSize = 0;
        Hash desiredHash, candidateHash;
        const auto binarySpan = std::as_bytes(std::span(binary.data(), binary.size()));
        Require(CreationIntentBytesMatch(intent.Record->EncodedBytes(), binarySpan, {},
                matches, desiredSize, desiredHash, candidateHash, error) && matches &&
            desiredSize == binary.size() && desiredHash == candidateHash,
            "desired bytes are compared exactly against the validated record without projection copies");
        std::string changed("a\0c", 3);
        const auto changedSpan = std::as_bytes(std::span(changed.data(), changed.size()));
        Require(CreationIntentBytesMatch(intent.Record->EncodedBytes(), changedSpan, {},
                matches, desiredSize, desiredHash, candidateHash, error) && !matches &&
            desiredHash != candidateHash,
            "same-length binary divergence remains distinct in exact and hash comparison");

        Fixture smallFixture("x");
        auto smallIntent = codec.PrepareIntent(smallFixture.Intent, 701, PhysicalId(90));
        CreationRecoveryLimits oneByteCap;
        oneByteCap.MaxDesiredBytes = 1;
        std::string tooLargeCandidate("xx");
        const auto tooLargeSpan = std::as_bytes(std::span(
            tooLargeCandidate.data(), tooLargeCandidate.size()));
        Require(!CreationIntentBytesMatch(smallIntent.Record->EncodedBytes(), tooLargeSpan,
                oneByteCap, matches, desiredSize, desiredHash, candidateHash, error) &&
            error == CreationRecoveryError::DesiredLimitExceeded && !matches && desiredSize == 0 &&
            desiredHash.IsEmpty() && candidateHash.IsEmpty(),
            "candidate hashing refuses oversized input and clears all partial output claims");

        CreationRecoveryArtifactLocators locators;
        Require(DeriveCreationRecoveryArtifactLocators(
                fixture.Intent.Binding().ReviewedRoot.CanonicalPath, 700, locators) &&
            locators.JournalDirectoryPath == intentProjection.JournalDirectoryPath &&
            locators.IntentFileName == "create-intent-700.bfjournal" &&
            locators.StageJournalFileName == "create-stage-700.bfjournal" &&
            locators.StageLeafName == ".bf-journal-stage-700-0.tmp",
            "the private locator helper matches the codec's canonical record locators");
        Require(DeriveCreationRecoveryArtifactLocators(R"(\\?\C:\)", 701, locators) &&
            locators.JournalDirectoryPath == R"(\\?\C:\.bootstrapforge\journals)",
            "drive-root locator joining must not duplicate its separator");
        locators.IntentFileName = "stale";
        Require(!DeriveCreationRecoveryArtifactLocators(R"(C:\unverified\..\root)", 702, locators) &&
            locators.IntentFileName.empty() && locators.JournalDirectoryPath.empty(),
            "locator derivation must reject unverified noncanonical path text and clear output");

        auto tampered = Copy(intent.Record->EncodedBytes());
        tampered[CreationRecoveryCodec::HeaderBytes] ^= std::byte{1};
        CreationRecoveryIntentProjection rejected;
        Require(!ProjectCreationIntent(tampered, {}, rejected, error) &&
            rejected.OperationId == 0 && error == CreationRecoveryError::IntegrityMismatch,
            "projection rejects malformed bytes and returns no partial claims");
        auto shortPair = CreationRecoveryLimits{};
        shortPair.MaxPairBytes = intent.Record->EncodedBytes().size();
        intentFull = HashText("stale intent output");
        stageFull = HashText("stale stage output");
        Require(!ValidateEncodedCreationPair(intent.Record->EncodedBytes(),
                stage.Record->EncodedBytes(), shortPair, intentFull, stageFull, error) &&
            error == CreationRecoveryError::PairLimitExceeded &&
            intentFull.IsEmpty() && stageFull.IsEmpty(),
            "encoded pair projection enforces caps and clears partial fingerprints on failure");
    }
}

int main()
{
    try
    {
        TestIntentRoundTripAndExactRawBytes();
        std::cout << "[PASS] Deterministic intent round trip and binary bytes\n";
        TestEmptyContentAndPairedStageRecord();
        std::cout << "[PASS] Zero-byte intent and paired stage evidence\n";
        TestNestedParentsAndPairMismatch();
        std::cout << "[PASS] Nested parents and operation linkage\n";
        TestStrictFramingAndSemanticRevalidation();
        std::cout << "[PASS] Strict framing, integrity, and semantic validation\n";
        TestBoundariesAndMoveInvalidation();
        std::cout << "[PASS] Exact byte caps and move invalidation\n";
        TestExactMetadataPathAndParentCapsAndRawProvenance();
        std::cout << "[PASS] Metadata/path/parent limits and raw provenance\n";
        TestCheckedReadOnlyProjectionAndSharedLocators();
        std::cout << "[PASS] Checked read-only projection and shared locators\n";
        std::cout << "All creation recovery codec tests passed.\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& e)
    {
        std::cerr << "[FAIL] " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
