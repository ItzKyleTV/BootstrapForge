#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Deserialization/JsonManifestDeserializer.hpp>
#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>
#include <BootstrapForge/Tests/TestSupport.hpp>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace
{
    using namespace BootstrapForge;
    using Application::Manifest::DesiredManifestDiagnosticCode;
    using Application::Manifest::DesiredManifestValidationStatus;
    using Infrastructure::Validation::DesiredManifestValidationLimits;
    using Infrastructure::Validation::DesiredManifestValidator;
    using Infrastructure::Cryptography::Hashing::Blake3Hasher;

    const std::string EmptyManifest =
        R"json({"version":1,"resources":[],"relationships":[]})json";

    class TemporaryDirectory final
    {
    public:
        TemporaryDirectory()
        {
            static std::atomic<unsigned long long> counter{0};
            for (;;)
            {
                m_path = std::filesystem::temp_directory_path() /
                    ("BootstrapForge-DesiredManifest-" + std::to_string(counter.fetch_add(1)));
                std::error_code error;
                if (std::filesystem::create_directory(m_path, error)) break;
                if (error && error != std::errc::file_exists)
                    throw std::runtime_error("could not create unique manifest validation fixture");
            }
        }
        ~TemporaryDirectory()
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_path, ignored);
        }
        const std::filesystem::path& Path() const noexcept { return m_path; }
    private:
        std::filesystem::path m_path;
    };

    std::string FileResource(std::string_view id, std::string_view path, std::string_view contentJson)
    {
        return "{\"id\":\"" + std::string(id) + "\",\"path\":\"" +
            std::string(path) + "\",\"kind\":\"file\",\"content\":" +
            std::string(contentJson) + "}";
    }

    std::string DirectoryResource(std::string_view id, std::string_view path)
    {
        return "{\"id\":\"" + std::string(id) + "\",\"path\":\"" +
            std::string(path) + "\",\"kind\":\"directory\"}";
    }

    std::string Manifest(std::string resources, std::string relationships = "[]", std::string_view version = "1")
    {
        return "{\"version\":" + std::string(version) + ",\"resources\":[" +
            std::move(resources) + "],\"relationships\":" + std::move(relationships) + "}";
    }

    Domain::Types::Hash HashText(const Blake3Hasher& hasher, std::string_view text)
    {
        return hasher.Compute(std::as_bytes(std::span(text.data(), text.size())));
    }

    bool HasCode(const Application::Manifest::DesiredManifestValidationResult& result,
        DesiredManifestDiagnosticCode code)
    {
        for (const auto& diagnostic : result.Diagnostics())
            if (diagnostic.Code == code) return true;
        return false;
    }

    const Application::Manifest::DesiredManifestDiagnostic* FindDiagnostic(
        const Application::Manifest::DesiredManifestValidationResult& result,
        DesiredManifestDiagnosticCode code)
    {
        for (const auto& diagnostic : result.Diagnostics())
            if (diagnostic.Code == code) return &diagnostic;
        return nullptr;
    }

    auto Validate(std::string_view json, const DesiredManifestValidationLimits& limits = {})
    {
        static const DesiredManifestValidator validator;
        return validator.ValidateBytes(json, limits);
    }

    void WriteBytes(const std::filesystem::path& path, std::string_view contents)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        Tests::Require(output.good(), "manifest input fixture should be written");
    }

    std::string ReadBytes(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }

    void TestReadyEvidenceRootAndRawHashes()
    {
        const std::string content = "line\r\n\xce\xbb";
        const std::string first = Manifest(
            FileResource("z-id", "/src/z.txt", R"json("line\r\n\u03bb")json") + "," +
            DirectoryResource("src-id", "/src") + "," +
            FileResource("a-id", "/a.txt", R"json("")json"));
        const auto result = Validate(first);
        Tests::Require(result.Status() == DesiredManifestValidationStatus::Ready && result.Desired() != nullptr,
            "a valid version-1 manifest should produce immutable validated evidence");
        const auto& desired = *result.Desired();
        Tests::Require(!desired.HasExplicitLogicalRoot() && desired.Resources().size() == 3,
            "an omitted root is an implicit logical workspace root, not a resource operation");
        Tests::Require(!desired.IsExplicitEmptyIntent(),
            "a non-empty validated manifest must not be marked as explicit empty intent");
        Tests::Require(desired.Resources()[0].Path == "/a.txt" && desired.Resources()[1].Path == "/src" &&
            desired.Resources()[2].Path == "/src/z.txt",
            "resources should be ordered by their normalized logical path");
        Tests::Require(desired.Resources()[2].Content == std::optional<std::string>(content),
            "JSON escapes should decode to the exact UTF-8 target file bytes");
        static const Blake3Hasher hasher;
        Tests::Require(desired.Resources()[2].RawContentHash == std::optional<Domain::Types::Hash>(HashText(hasher, content)),
            "target raw-byte hash should be separate evidence from the logical resource ID");
        Tests::Require(desired.RawManifestHash() == HashText(hasher, first),
            "raw manifest identity should hash exact input bytes");
        Tests::Require(desired.Resources()[2].Id == "z-id" &&
            desired.Resources()[2].RawContentHash != std::optional<Domain::Types::Hash>(HashText(hasher, "z-id")),
            "logical ID text and raw content identity must remain distinct");
        Tests::Require(result.Metrics().InputBytesValidated == first.size() &&
            result.Metrics().DesiredContentBytesRetained == content.size() &&
            desired.DesiredContentBytesRetained() == content.size(),
            "input and retained content byte metrics should be exact");

        const std::string reversed = Manifest(
            FileResource("a-id", "/a.txt", R"json("")json") + "," +
            FileResource("z-id", "/src/z.txt", R"json("line\r\n\u03bb")json") + "," +
            DirectoryResource("src-id", "/src"));
        const auto reordered = Validate(reversed);
        Tests::Require(reordered.Status() == DesiredManifestValidationStatus::Ready &&
            reordered.Desired()->Resources()[0].Path == desired.Resources()[0].Path &&
            reordered.Desired()->Resources()[2].Path == desired.Resources()[2].Path,
            "reordering JSON resources should preserve deterministic evidence order");
        Tests::Require(reordered.Desired()->RawManifestHash() != desired.RawManifestHash(),
            "raw manifest hash should retain exact source-format identity, including ordering");

        const auto explicitRoot = Validate(Manifest(
            DirectoryResource("root-id", "/") + "," + DirectoryResource("src-id", "/src")));
        Tests::Require(explicitRoot.Status() == DesiredManifestValidationStatus::Ready &&
            explicitRoot.Desired()->HasExplicitLogicalRoot() && explicitRoot.Desired()->Resources().size() == 1,
            "an optional explicit directory root should be evidence only and never a create/delete resource");

        const auto empty = Validate(EmptyManifest);
        Tests::Require(empty.Status() == DesiredManifestValidationStatus::Ready &&
            empty.Desired()->IsExplicitEmptyIntent() && empty.Desired()->Resources().empty(),
            "explicit empty arrays should be distinguishable from missing desired input");

        const auto rootFile = Validate(Manifest(FileResource("root-file", "/", R"json("x")json")));
        Tests::Require(rootFile.Status() == DesiredManifestValidationStatus::Blocked &&
            HasCode(rootFile, DesiredManifestDiagnosticCode::InvalidSchema),
            "the logical root is directory-only and cannot be accepted as a file resource");

        const auto escapedNul = Validate(Manifest(FileResource("nul-content", "/binary", R"json("\u0000")json")));
        const std::string nulByte(1, '\0');
        Tests::Require(escapedNul.Status() == DesiredManifestValidationStatus::Ready &&
            escapedNul.Desired()->Resources()[0].Content == std::optional<std::string>(nulByte) &&
            escapedNul.Desired()->Resources()[0].RawContentHash ==
                std::optional<Domain::Types::Hash>(HashText(hasher, nulByte)),
            "escaped NUL is valid string content and must retain its exact byte hash");

        auto movableEvidence = Validate(EmptyManifest);
        auto movedEvidence = std::move(movableEvidence);
        Tests::Require(movedEvidence.Status() == DesiredManifestValidationStatus::Ready &&
            movedEvidence.Desired() != nullptr &&
            movableEvidence.Status() == DesiredManifestValidationStatus::Blocked &&
            movableEvidence.Desired() == nullptr,
            "moving validated evidence must invalidate the moved-from result as ready evidence");
    }

    void TestStrictSchemaAndDuplicateKeys()
    {
        Tests::Require(Validate(R"json({"version":1,"version":1,"resources":[],"relationships":[]})json").Status() ==
            DesiredManifestValidationStatus::Blocked &&
            HasCode(Validate(R"json({"version":1,"version":1,"resources":[],"relationships":[]})json"),
                DesiredManifestDiagnosticCode::DuplicateJsonKey),
            "duplicate root JSON keys must be rejected before any last-key-wins behavior");
        Tests::Require(Validate(Manifest(DirectoryResource("x", "/x"), "[]", "2")).Status() ==
            DesiredManifestValidationStatus::Unsupported,
            "unsupported manifest versions must remain explicitly non-ready");
        Tests::Require(Validate(R"json({"version":1,"resources":[]})json").Status() ==
            DesiredManifestValidationStatus::Blocked,
            "missing relationships must not be silently interpreted as an empty list");
        Tests::Require(Validate(R"json({"version":1,"resources":[],"relationships":[],"extra":true})json").Status() ==
            DesiredManifestValidationStatus::Blocked,
            "unknown fields must be rejected by the strict version-1 boundary");
        Tests::Require(Validate(Manifest(
            R"json({"id":"x","id":"y","path":"/x","kind":"directory"})json")).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "duplicate fields inside resource objects must be rejected");
        std::string invalidUtf8 = EmptyManifest;
        invalidUtf8.push_back(static_cast<char>(0xff));
        Tests::Require(Validate(invalidUtf8).Status() == DesiredManifestValidationStatus::Blocked,
            "invalid UTF-8 or trailing non-JSON bytes must be rejected");
        std::string rawNul = EmptyManifest;
        rawNul.push_back('\0');
        rawNul += "trailing";
        const auto rawNulResult = Validate(rawNul);
        Tests::Require(rawNulResult.Status() == DesiredManifestValidationStatus::Blocked &&
            HasCode(rawNulResult, DesiredManifestDiagnosticCode::InvalidJson),
            "raw NUL and trailing bytes must not be accepted as a valid JSON prefix");
        Tests::Require(Validate(EmptyManifest + " trailing").Status() == DesiredManifestValidationStatus::Blocked,
            "non-whitespace trailing bytes after the JSON document must be rejected");
        const auto escapedNulContent = Validate(Manifest(FileResource("nul", "/binary", R"json("\u0000")json")));
        Tests::Require(escapedNulContent.Status() == DesiredManifestValidationStatus::Ready &&
            escapedNulContent.Desired()->Resources()[0].Content->size() == 1 &&
            escapedNulContent.Desired()->Resources()[0].Content->front() == '\0',
            "an escaped NUL within a JSON content string must remain valid exact content bytes");
        Tests::Require(Validate("{\"version\":1,\"resources\":[").Status() == DesiredManifestValidationStatus::Blocked,
            "malformed JSON must not produce desired evidence");
    }

    void TestPortablePathProfileAndConflicts()
    {
        const std::vector<std::string> invalidPaths = {
            "/../escape", "/a/./b", "/a//b", "/a/", "C:/drive", "/a\\b", "/a:stream",
            "/CON", "/con.txt", "/folder/CONIN$", "/CLOCK$", "/COM1.log", "/name.",
            "/.git/config", "/.BOOTSTRAPFORGE/state", "/safe/data.bfjournal",
            "/.bf-journal-stage-12-34.tmp", "/non-ascii-\xce\xbb", "/PROGRA~1/file"
        };
        for (const auto& path : invalidPaths)
        {
            const auto result = Validate(Manifest(DirectoryResource("bad", path)));
            Tests::Require(result.Status() == DesiredManifestValidationStatus::Blocked && result.Desired() == nullptr,
                "traversal, alias-prone, reserved, or non-ASCII paths must be blocked: " + path);
        }
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/Src") + "," + DirectoryResource("b", "/src"))).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "case-folded duplicate destinations must be rejected");
        Tests::Require(Validate(Manifest(FileResource("file", "/node", R"json("")json") + "," +
            FileResource("child", "/node/child", R"json("")json"))).Status() == DesiredManifestValidationStatus::Blocked,
            "file/ancestor conflicts must be rejected independent of input order");
        Tests::Require(Validate(Manifest(FileResource("child", "/node/child", R"json("")json") + "," +
            FileResource("parent", "/node", R"json("")json"))).Status() == DesiredManifestValidationStatus::Blocked,
            "reverse-ordered file/ancestor conflicts must also be rejected");
        Tests::Require(Validate(Manifest(DirectoryResource("same", "/one") + "," +
            DirectoryResource("same", "/two"))).Status() == DesiredManifestValidationStatus::Blocked,
            "duplicate logical resource IDs must be rejected even when paths differ");
        Tests::Require(Validate(Manifest(FileResource("child", "/implicit/child", R"json("")json"))).Status() ==
            DesiredManifestValidationStatus::Ready,
            "undeclared parents are explicitly implicit and do not become desired entries");
        Tests::Require(Validate(Manifest(DirectoryResource("parent", "/node") + "," +
            FileResource("child", "/node/child", R"json("")json"))).Status() == DesiredManifestValidationStatus::Ready,
            "an explicitly declared directory may parent a resource");
        Tests::Require(Validate(Manifest(
            FileResource("a", "/Src/a", R"json("")json") + "," +
            FileResource("b", "/src/b", R"json("")json"))).Status() == DesiredManifestValidationStatus::Blocked,
            "shared implicit directory prefixes must use consistent ASCII case spelling");
        Tests::Require(Validate(Manifest(
            DirectoryResource("parent", "/Src") + "," +
            FileResource("child", "/src/a", R"json("")json"))).Status() == DesiredManifestValidationStatus::Blocked,
            "explicit and implicit declarations must agree on shared prefix spelling");
        Tests::Require(Validate(Manifest(
            FileResource("a", "/src/a", R"json("")json") + "," +
            FileResource("b", "/src/b", R"json("")json"))).Status() == DesiredManifestValidationStatus::Ready,
            "consistent shared directory prefix spelling must remain valid");
    }

    void TestResourceKindsAndContentFields()
    {
        Tests::Require(Validate(Manifest(R"json({"id":"f","path":"/file","kind":"file"})json")).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "a file with a missing content field must not be treated as empty content");
        Tests::Require(Validate(Manifest(
            R"json({"id":"d","path":"/dir","kind":"directory","content":"x"})json")).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "directory content is invalid");
        Tests::Require(Validate(Manifest(
            R"json({"id":"l","path":"/link","kind":"symbolic-link","target":"../outside"})json")).Status() ==
            DesiredManifestValidationStatus::Unsupported,
            "well-formed symbolic links must be explicitly unsupported, not silently dropped");
        Tests::Require(Validate(Manifest(
            R"json({"id":"l","path":"/link","kind":"symbolic-link"})json")).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "a symbolic link missing its required target is malformed");
        Tests::Require(Validate(Manifest(
            R"json({"id":"u","path":"/unknown","kind":"socket"})json")).Status() ==
            DesiredManifestValidationStatus::Unsupported,
            "unknown resource kinds must remain explicitly unsupported");
    }

    void TestRelationshipValidationAndUnsupportedBoundary()
    {
        const std::string resources = DirectoryResource("a", "/a") + "," + DirectoryResource("b", "/b");
        const std::string validRelation = R"json([{"id":"edge","source":"a","target":"b"}])json";
        const auto valid = Validate(Manifest(resources, validRelation));
        Tests::Require(valid.Status() == DesiredManifestValidationStatus::Unsupported && valid.Desired() == nullptr &&
            HasCode(valid, DesiredManifestDiagnosticCode::UnsupportedRelationship),
            "valid endpoint references should be checked, then relationships remain non-ready in this slice");
        Tests::Require(Validate(Manifest(resources,
            R"json([{"id":"edge","source":"a","target":"missing"}])json")).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "unknown relationship endpoints must be rejected");
        Tests::Require(Validate(Manifest(resources,
            R"json([{"id":"edge","source":"a","target":"b"},{"id":"edge","source":"b","target":"a"}])json")).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "duplicate relationship IDs must be rejected");
        DesiredManifestValidationLimits combinedCount;
        combinedCount.MaxResourcesAndRelationships = 2;
        Tests::Require(Validate(Manifest(resources, validRelation), combinedCount).Status() ==
            DesiredManifestValidationStatus::Blocked,
            "one shared count bound must cover resources plus relationships");
    }

    void TestLimitsAndExactBoundaries()
    {
        const std::string oneFile = Manifest(FileResource("f", "/f", R"json("abc")json"));
        DesiredManifestValidationLimits exactInput;
        exactInput.MaxManifestBytes = oneFile.size();
        Tests::Require(Validate(oneFile, exactInput).Status() == DesiredManifestValidationStatus::Ready,
            "input exactly at the byte cap should be accepted");
        exactInput.MaxManifestBytes = oneFile.size() - 1;
        Tests::Require(Validate(oneFile, exactInput).Status() == DesiredManifestValidationStatus::Blocked &&
            HasCode(Validate(oneFile, exactInput), DesiredManifestDiagnosticCode::InputTooLarge),
            "input one byte over the configured cap should be rejected before parsing");

        DesiredManifestValidationLimits contentCap;
        contentCap.MaxFileContentBytes = 3;
        contentCap.MaxTotalContentBytes = 3;
        Tests::Require(Validate(oneFile, contentCap).Status() == DesiredManifestValidationStatus::Ready,
            "file content exactly at per-file and aggregate caps should be accepted");
        contentCap.MaxFileContentBytes = 2;
        Tests::Require(Validate(oneFile, contentCap).Status() == DesiredManifestValidationStatus::Blocked &&
            HasCode(Validate(oneFile, contentCap), DesiredManifestDiagnosticCode::ContentLimitExceeded),
            "file content beyond its per-file cap should be rejected");

        const std::string twoFiles = Manifest(
            FileResource("first", "/first", R"json("ab")json") + "," +
            FileResource("second", "/second", R"json("cd")json"));
        DesiredManifestValidationLimits aggregateCap;
        aggregateCap.MaxFileContentBytes = 2;
        aggregateCap.MaxTotalContentBytes = 4;
        Tests::Require(Validate(twoFiles, aggregateCap).Status() == DesiredManifestValidationStatus::Ready,
            "aggregate desired bytes exactly at the cap should be accepted");
        aggregateCap.MaxTotalContentBytes = 3;
        Tests::Require(Validate(twoFiles, aggregateCap).Status() == DesiredManifestValidationStatus::Blocked &&
            HasCode(Validate(twoFiles, aggregateCap), DesiredManifestDiagnosticCode::ContentLimitExceeded),
            "aggregate desired bytes beyond the cap should be rejected overflow-safely");

        DesiredManifestValidationLimits countCap;
        countCap.MaxResourcesAndRelationships = 1;
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/a")), countCap).Status() == DesiredManifestValidationStatus::Ready,
            "resource declaration exactly at the count cap should be accepted");
        countCap.MaxResourcesAndRelationships = 0;
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/a")), countCap).Status() == DesiredManifestValidationStatus::Blocked,
            "resource count beyond a zero-entry cap should be blocked");

        DesiredManifestValidationLimits pathCap;
        pathCap.MaxPathBytes = 2;
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/a")), pathCap).Status() == DesiredManifestValidationStatus::Ready,
            "path exactly at the byte cap should be accepted");
        pathCap.MaxPathBytes = 1;
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/a")), pathCap).Status() == DesiredManifestValidationStatus::Blocked,
            "path beyond the byte cap should be rejected");

        const auto baseline = Validate(oneFile);
        DesiredManifestValidationLimits eventCap;
        eventCap.MaxStructuralEvents = baseline.Metrics().StructuralEvents;
        Tests::Require(Validate(oneFile, eventCap).Status() == DesiredManifestValidationStatus::Ready,
            "structural events exactly at the cap should be accepted");
        --eventCap.MaxStructuralEvents;
        Tests::Require(Validate(oneFile, eventCap).Status() == DesiredManifestValidationStatus::Blocked &&
            HasCode(Validate(oneFile, eventCap), DesiredManifestDiagnosticCode::StructuralLimitExceeded),
            "structural event overflow should fail closed");

        DesiredManifestValidationLimits depthCap;
        depthCap.MaxNestingDepth = 2;
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/a")), depthCap).Status() == DesiredManifestValidationStatus::Blocked,
            "nesting beyond the configured limit must be rejected");
        depthCap.MaxNestingDepth = 3;
        Tests::Require(Validate(Manifest(DirectoryResource("a", "/a")), depthCap).Status() == DesiredManifestValidationStatus::Ready,
            "the normal manifest structure should fit the exact container-depth boundary");
        depthCap.MaxNestingDepth = 1;
        Tests::Require(Validate(EmptyManifest, depthCap).Status() == DesiredManifestValidationStatus::Blocked,
            "empty arrays must still count against the configured JSON nesting limit");
        depthCap.MaxNestingDepth = 2;
        Tests::Require(Validate(EmptyManifest, depthCap).Status() == DesiredManifestValidationStatus::Ready,
            "the empty version-1 schema must fit its exact two-container nesting depth");

        DesiredManifestValidationLimits noDiagnostics;
        noDiagnostics.MaxDiagnostics = 0;
        const auto noDiagnosticResult = Validate("{", noDiagnostics);
        Tests::Require(noDiagnosticResult.Status() == DesiredManifestValidationStatus::Blocked &&
            noDiagnosticResult.Diagnostics().empty() && noDiagnosticResult.Metrics().DiagnosticsOmitted == 1,
            "zero diagnostic capacity should preserve blocked status and count omitted diagnostics");
        DesiredManifestValidationLimits invalidNoDiagnostics;
        invalidNoDiagnostics.MaxPathBytes = 0;
        invalidNoDiagnostics.MaxDiagnostics = 0;
        const auto invalidLimits = Validate(EmptyManifest, invalidNoDiagnostics);
        Tests::Require(invalidLimits.Status() == DesiredManifestValidationStatus::Blocked &&
            invalidLimits.Diagnostics().empty() && invalidLimits.Metrics().DiagnosticsOmitted == 1,
            "invalid limits must respect zero diagnostic capacity and count omission");
        DesiredManifestValidationLimits tooLargeNoDiagnostics;
        tooLargeNoDiagnostics.MaxManifestBytes = EmptyManifest.size() - 1;
        tooLargeNoDiagnostics.MaxDiagnostics = 0;
        const auto overLimit = Validate(EmptyManifest, tooLargeNoDiagnostics);
        Tests::Require(overLimit.Status() == DesiredManifestValidationStatus::Blocked &&
            overLimit.Diagnostics().empty() && overLimit.Metrics().DiagnosticsOmitted == 1,
            "oversized input diagnostics must respect caller capacity");
        DesiredManifestValidationLimits noPathDiagnostics;
        noPathDiagnostics.MaxPathBytes = 0;
        const auto noPathResult = Validate(EmptyManifest, noPathDiagnostics);
        Tests::Require(noPathResult.Status() == DesiredManifestValidationStatus::Blocked &&
            noPathResult.Diagnostics().size() == 1 && noPathResult.Diagnostics()[0].Path.empty(),
            "diagnostic path length must respect the configured path limit even when limits are invalid");
        DesiredManifestValidationLimits pathLimited;
        pathLimited.MaxPathBytes = 4;
        const auto pathError = Validate(Manifest(R"json({"id":"f","path":"/f","kind":"file"})json"), pathLimited);
        const auto* boundedPathDiagnostic = FindDiagnostic(pathError, DesiredManifestDiagnosticCode::InvalidSchema);
        Tests::Require(boundedPathDiagnostic != nullptr && boundedPathDiagnostic->Path == "/f",
            "fixture should produce a path-bearing schema diagnostic");
        for (const auto& diagnostic : pathError.Diagnostics())
            Tests::Require(diagnostic.Path.size() <= pathLimited.MaxPathBytes,
                "diagnostic paths must never exceed the caller's configured path-byte bound");
    }

    void TestLegacyDeserializerCompatibility()
    {
        const std::string legacy = R"json({"version":1,"resources":[{"id":"x","path":"/x","kind":"directory"}]})json";
        Infrastructure::Deserialization::JsonManifestDeserializer legacyDeserializer;
        const auto manifest = legacyDeserializer.Deserialize(legacy);
        Tests::Require(manifest.Resources.size() == 1 && manifest.Relationships.empty(),
            "legacy deserialization must continue accepting its previous optional-field behavior");
        Tests::Require(Validate(legacy).Status() == DesiredManifestValidationStatus::Blocked,
            "the new strict gate must reject the same missing relationships field without changing legacy behavior");
    }

    void TestBoundedFileAdapter()
    {
        TemporaryDirectory workspace;
        const auto manifestPath = workspace.Path() / "desired" / "bootstrapforge.json";
        WriteBytes(manifestPath, EmptyManifest);
        Blake3Hasher hasher;
        DesiredManifestValidator validator;
        const auto loaded = validator.ValidateFile(manifestPath);
#ifdef _WIN32
        Tests::Require(loaded.Status() == DesiredManifestValidationStatus::Ready && loaded.Desired() != nullptr,
            "verified bounded file adapter should read an ordinary local manifest");
        Tests::Require(loaded.Metrics().InputBytesRead == EmptyManifest.size() &&
            loaded.Metrics().InputBytesValidated == EmptyManifest.size(),
            "file adapter should report exact bytes read and passed to validation");
        Tests::Require(loaded.Desired()->RawManifestHash() == HashText(hasher, EmptyManifest),
            "file adapter should preserve exact raw source identity");

        WriteBytes(workspace.Path() / "oversized.json", EmptyManifest);
        DesiredManifestValidationLimits inputLimit;
        inputLimit.MaxManifestBytes = EmptyManifest.size() - 1;
        const auto oversized = validator.ValidateFile(workspace.Path() / "oversized.json", inputLimit);
        Tests::Require(oversized.Status() == DesiredManifestValidationStatus::Blocked &&
            oversized.Metrics().InputBytesRead == 0 && HasCode(oversized, DesiredManifestDiagnosticCode::InputTooLarge),
            "file-size metadata should reject an oversized manifest before reading or allocating its body");

        std::error_code linkError;
        std::filesystem::create_symlink(manifestPath, workspace.Path() / "manifest-link.json", linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Manifest input symlink case: " << linkError.message() << '\n';
        }
        else
        {
            const auto linked = validator.ValidateFile(workspace.Path() / "manifest-link.json");
            Tests::Require(linked.Status() == DesiredManifestValidationStatus::Blocked ||
                linked.Status() == DesiredManifestValidationStatus::Incomplete,
                "reparse/symlink manifest inputs must fail closed");
            Tests::Require(linked.Metrics().InputBytesRead == 0,
                "reparse-point manifest inputs must be refused before any content read");
        }

        const auto parentAlias = workspace.Path() / "manifest-parent-link";
        linkError.clear();
        std::filesystem::create_directory_symlink(manifestPath.parent_path(), parentAlias, linkError);
        if (linkError)
        {
            std::cout << "[SKIP] Manifest parent symlink case: " << linkError.message() << '\n';
        }
        else
        {
            const auto linkedParent = validator.ValidateFile(parentAlias / manifestPath.filename());
            Tests::Require(linkedParent.Status() == DesiredManifestValidationStatus::Blocked ||
                linkedParent.Status() == DesiredManifestValidationStatus::Incomplete,
                "reparse-point ancestor directories must fail closed");
            Tests::Require(linkedParent.Metrics().InputBytesRead == 0,
                "reparse-point ancestors must be refused before any content read");
        }

        const auto hardlink = workspace.Path() / "manifest-hardlink.json";
        std::error_code hardlinkError;
        std::filesystem::create_hard_link(manifestPath, hardlink, hardlinkError);
        if (hardlinkError)
        {
            std::cout << "[SKIP] Manifest hardlink alias case: " << hardlinkError.message() << '\n';
        }
        else
        {
            const auto aliased = validator.ValidateFile(hardlink);
            Tests::Require(aliased.Status() == DesiredManifestValidationStatus::Blocked &&
                aliased.Metrics().InputBytesRead == 0,
                "multiply linked manifest inputs must be refused before reading content");
        }

        const DWORD shortPathLength = GetShortPathNameW(manifestPath.c_str(), nullptr, 0);
        if (shortPathLength == 0 || shortPathLength >= 32'768)
        {
            std::cout << "[SKIP] Manifest DOS short-name alias case: this filesystem did not provide a short path\n";
        }
        else
        {
            std::vector<wchar_t> shortPathBuffer(static_cast<std::size_t>(shortPathLength) + 1, L'\0');
            const DWORD shortPathWritten = GetShortPathNameW(manifestPath.c_str(), shortPathBuffer.data(),
                static_cast<DWORD>(shortPathBuffer.size()));
            if (shortPathWritten == 0 || static_cast<std::size_t>(shortPathWritten) >= shortPathBuffer.size())
            {
                std::cout << "[SKIP] Manifest DOS short-name alias case: short-path lookup was unavailable\n";
            }
            else
            {
                const std::filesystem::path shortPath(std::wstring(shortPathBuffer.data(), shortPathWritten));
                if (CompareStringOrdinal(shortPath.c_str(), static_cast<int>(shortPath.native().size()),
                    manifestPath.c_str(), static_cast<int>(manifestPath.native().size()), TRUE) == CSTR_EQUAL)
                {
                    std::cout << "[SKIP] Manifest DOS short-name alias case: 8.3 names are unavailable on this volume\n";
                }
                else
                {
                    const auto shortAliased = validator.ValidateFile(shortPath);
                    Tests::Require((shortAliased.Status() == DesiredManifestValidationStatus::Blocked ||
                        shortAliased.Status() == DesiredManifestValidationStatus::Incomplete) &&
                        shortAliased.Metrics().InputBytesRead == 0,
                        "a canonical DOS short-name alias must fail closed before reading manifest bytes");
                }
            }
        }

        const auto protectedPath = validator.ValidateFile(workspace.Path() / ".bootstrapforge" /
            "journals" / "synthetic.bfjournal");
        Tests::Require(protectedPath.Status() == DesiredManifestValidationStatus::Blocked &&
            protectedPath.Metrics().InputBytesRead == 0,
            "protected recovery namespaces must be refused before any file bytes are read");

        const auto superscriptDevice = validator.ValidateFile(
            workspace.Path() / std::filesystem::path(L"COM\u00b9") / L"manifest.json");
        Tests::Require(superscriptDevice.Status() == DesiredManifestValidationStatus::Blocked &&
            superscriptDevice.Metrics().InputBytesRead == 0,
            "superscript-digit COM/LPT device aliases must be rejected before traversal or reading");

        const auto offlinePath = workspace.Path() / "offline.json";
        WriteBytes(offlinePath, EmptyManifest);
        const DWORD originalAttributes = GetFileAttributesW(offlinePath.c_str());
        if (originalAttributes != INVALID_FILE_ATTRIBUTES &&
            SetFileAttributesW(offlinePath.c_str(), originalAttributes | FILE_ATTRIBUTE_OFFLINE))
        {
            const auto offline = validator.ValidateFile(offlinePath);
            const bool restored = SetFileAttributesW(offlinePath.c_str(), originalAttributes) != FALSE;
            Tests::Require(restored, "offline test fixture attributes should be restored");
            Tests::Require(offline.Status() == DesiredManifestValidationStatus::Blocked &&
                offline.Metrics().InputBytesRead == 0,
                "offline or recall-marked manifest inputs must be refused before reading content");
        }
        else
        {
            std::cout << "[SKIP] Manifest offline-attribute case: filesystem did not allow setting FILE_ATTRIBUTE_OFFLINE\n";
        }
        const auto traversed = validator.ValidateFile(
            workspace.Path() / "desired" / ".." / "desired" / "bootstrapforge.json");
        Tests::Require(traversed.Status() == DesiredManifestValidationStatus::Blocked,
            "file adapter must reject explicit parent traversal instead of normalizing it away");

        const auto nulPath = workspace.Path() / "raw-nul.json";
        std::string nulDocument = EmptyManifest;
        nulDocument.push_back('\0');
        nulDocument += "junk";
        WriteBytes(nulPath, nulDocument);
        const auto nulFile = validator.ValidateFile(nulPath);
        const auto* nulDiagnostic = FindDiagnostic(nulFile,
            DesiredManifestDiagnosticCode::InvalidJson);
        std::error_code nulSizeError;
        const auto nulFileSize = std::filesystem::file_size(nulPath, nulSizeError);
        const bool nulFixtureAccepted =
            nulFile.Status() == DesiredManifestValidationStatus::Blocked &&
            nulFile.Metrics().InputBytesRead == nulDocument.size() &&
            nulDiagnostic != nullptr && !nulSizeError && nulFileSize == nulDocument.size();
        std::string nulFailure = "raw-NUL file validation mismatch: status=" +
            std::to_string(static_cast<unsigned int>(nulFile.Status())) +
            ", bytesRead=" + std::to_string(nulFile.Metrics().InputBytesRead) +
            ", expectedBytes=" + std::to_string(nulDocument.size()) +
            ", fileSize=" + (nulSizeError ? std::string("unavailable")
                                            : std::to_string(nulFileSize)) +
            ", diagnosticCount=" + std::to_string(nulFile.Diagnostics().size()) +
            ", invalidJsonDiagnostic=" + (nulDiagnostic == nullptr ? "absent" : "present") +
            (nulSizeError ? ", fileSizeError=" + nulSizeError.message() : std::string{});
        for (std::size_t index = 0;
            index < nulFile.Diagnostics().size() && index < 8; ++index)
        {
            const auto& diagnostic = nulFile.Diagnostics()[index];
            nulFailure += ", diagnostic[" + std::to_string(index) + "]Code=" +
                std::to_string(static_cast<unsigned int>(diagnostic.Code)) +
                ", message=";
            for (std::size_t character = 0;
                character < diagnostic.Message.size() && character < 128; ++character)
            {
                const auto byte = static_cast<unsigned char>(diagnostic.Message[character]);
                nulFailure.push_back(byte >= 0x20 && byte <= 0x7e
                    ? static_cast<char>(byte) : '?');
            }
        }
        Tests::Require(nulFixtureAccepted, nulFailure);

        DesiredManifestValidationLimits noDiagnostics;
        noDiagnostics.MaxPathBytes = 0;
        noDiagnostics.MaxDiagnostics = 0;
        const auto invalidLimitsFile = validator.ValidateFile(manifestPath, noDiagnostics);
        Tests::Require(invalidLimitsFile.Status() == DesiredManifestValidationStatus::Blocked &&
            invalidLimitsFile.Diagnostics().empty() && invalidLimitsFile.Metrics().DiagnosticsOmitted == 1,
            "file validation's invalid-limit path must obey zero diagnostic capacity");
        noDiagnostics.MaxPathBytes = 4'096;
        const auto unavailable = validator.ValidateFile(workspace.Path() / "missing.json", noDiagnostics);
        Tests::Require(unavailable.Status() == DesiredManifestValidationStatus::Incomplete &&
            unavailable.Diagnostics().empty() && unavailable.Metrics().DiagnosticsOmitted == 1,
            "file-adapter early failures must obey zero diagnostic capacity");
        Tests::Require(ReadBytes(manifestPath) == EmptyManifest,
            "manifest validation must not mutate its input file");
#else
        Tests::Require(loaded.Status() == DesiredManifestValidationStatus::Unsupported,
            "file adapter must explicitly report unsupported on platforms without verified handle traversal");
#endif
    }
}

int main()
{
    std::cout << "BootstrapForge desired manifest validation tests\n";
    try
    {
        TestReadyEvidenceRootAndRawHashes();
        std::cout << "[PASS] Ready evidence, logical root, deterministic order, raw hashes\n";
        TestStrictSchemaAndDuplicateKeys();
        std::cout << "[PASS] Strict JSON schema, UTF-8, duplicate keys, required fields\n";
        TestPortablePathProfileAndConflicts();
        std::cout << "[PASS] Portable normalized path profile and conflicts\n";
        TestResourceKindsAndContentFields();
        std::cout << "[PASS] Resource kind/content validation and unsupported symbols\n";
        TestRelationshipValidationAndUnsupportedBoundary();
        std::cout << "[PASS] Relationship IDs/endpoints and explicit unsupported status\n";
        TestLimitsAndExactBoundaries();
        std::cout << "[PASS] Input/content/count/path/depth/event/diagnostic bounds\n";
        TestLegacyDeserializerCompatibility();
        std::cout << "[PASS] Legacy deserializer compatibility\n";
        TestBoundedFileAdapter();
        std::cout << "[PASS] Bounded verified file adapter and no mutation\n";
        std::cout << "All desired manifest validation tests passed.\n";
        return EXIT_SUCCESS;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[FAIL] " << exception.what() << '\n';
        return EXIT_FAILURE;
    }
}
