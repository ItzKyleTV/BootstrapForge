#include <BootstrapForge/Infrastructure/Validation/DesiredManifestValidator.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace BootstrapForge::Infrastructure::Validation
{
    namespace
    {
        using Application::Manifest::DesiredManifestDiagnostic;
        using Application::Manifest::DesiredManifestDiagnosticCode;
        using Application::Manifest::DesiredManifestResource;
        using Application::Manifest::DesiredManifestRelationship;
        using Application::Manifest::DesiredManifestValidationMetrics;
        using Application::Manifest::DesiredManifestValidationStatus;
        using Application::Manifest::ManifestResourceKind;
        using Application::Manifest::ValidatedDesiredManifest;
        using Application::Manifest::DesiredManifestValidationResult;
        using Domain::Types::Hash;
        using Json = nlohmann::json;

        constexpr std::uint64_t HardMaxManifestBytes = 64ull * 1024 * 1024;
        constexpr std::uint32_t HardMaxEntries = 16'384;
        constexpr std::uint32_t HardMaxPathBytes = 4'096;
        constexpr std::uint64_t HardMaxFileContentBytes = 48ull * 1024 * 1024;
        constexpr std::uint64_t HardMaxTotalContentBytes = 256ull * 1024 * 1024;
        constexpr std::uint32_t HardMaxNestingDepth = 16;
        constexpr std::uint32_t HardMaxStructuralEvents = 262'144;
        constexpr std::uint32_t HardMaxDiagnostics = 32;
        constexpr std::uint32_t HardMaxPathPrefixNodes = 65'536;
        constexpr std::size_t MaxIdentifierBytes = 256;
        constexpr std::size_t MaxPathComponentBytes = 255;
        constexpr std::size_t MaxFieldNameBytes = 32;

        bool LimitsAreValid(const DesiredManifestValidationLimits& limits) noexcept
        {
            return limits.MaxManifestBytes > 0 && limits.MaxManifestBytes <= HardMaxManifestBytes &&
                limits.MaxResourcesAndRelationships <= HardMaxEntries &&
                limits.MaxPathBytes > 0 && limits.MaxPathBytes <= HardMaxPathBytes &&
                limits.MaxFileContentBytes <= HardMaxFileContentBytes &&
                limits.MaxTotalContentBytes <= HardMaxTotalContentBytes &&
                limits.MaxNestingDepth > 0 && limits.MaxNestingDepth <= HardMaxNestingDepth &&
                limits.MaxStructuralEvents > 0 && limits.MaxStructuralEvents <= HardMaxStructuralEvents &&
                limits.MaxDiagnostics <= HardMaxDiagnostics;
        }

        bool AddWithin(std::uint64_t current, std::uint64_t addition, std::uint64_t maximum) noexcept
        {
            return current <= maximum && addition <= maximum - current;
        }

        std::string FoldAscii(std::string_view value)
        {
            std::string result(value);
            for (char& character : result)
            {
                if (character >= 'A' && character <= 'Z')
                {
                    character = static_cast<char>(character - 'A' + 'a');
                }
            }
            return result;
        }

        bool IsSafeIdentifier(std::string_view value) noexcept
        {
            if (value.empty() || value.size() > MaxIdentifierBytes)
            {
                return false;
            }
            for (std::size_t index = 0; index < value.size(); ++index)
            {
                const auto byte = static_cast<unsigned char>(value[index]);
                if (byte < 0x20 || byte == 0x7f ||
                    (byte == 0xc2 && index + 1 < value.size() &&
                        static_cast<unsigned char>(value[index + 1]) >= 0x80 &&
                        static_cast<unsigned char>(value[index + 1]) <= 0x9f))
                {
                    return false;
                }
            }
            return true;
        }

        bool IsReservedDevice(std::string_view component)
        {
            const std::size_t dot = component.find('.');
            std::string stem = FoldAscii(component.substr(0, dot));
            while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.'))
            {
                stem.pop_back();
            }
            if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
                stem == "conin$" || stem == "conout$" || stem == "clock$")
            {
                return true;
            }
            return stem.size() == 4 &&
                (stem.starts_with("com") || stem.starts_with("lpt")) &&
                stem[3] >= '1' && stem[3] <= '9';
        }

        bool IsJournalStage(std::string_view component)
        {
            constexpr std::string_view prefix = ".bf-journal-stage-";
            const std::string folded = FoldAscii(component);
            if (!folded.starts_with(prefix) || !folded.ends_with(".tmp"))
            {
                return false;
            }
            const std::size_t bodyEnd = folded.size() - 4;
            const std::size_t separator = folded.find('-', prefix.size());
            if (separator == std::string::npos || separator == prefix.size() ||
                separator + 1 >= bodyEnd)
            {
                return false;
            }
            for (std::size_t index = prefix.size(); index < bodyEnd; ++index)
            {
                if (index == separator)
                {
                    continue;
                }
                if (folded[index] < '0' || folded[index] > '9')
                {
                    return false;
                }
            }
            return true;
        }

        bool IsReservedManifestComponent(std::string_view component)
        {
            const std::string folded = FoldAscii(component);
            return folded == ".git" || folded == ".bootstrapforge" ||
                folded.ends_with(".bfjournal") || IsJournalStage(component);
        }

        struct PathCheck final
        {
            bool Valid = false;
            bool Reserved = false;
            std::string Normalized;
            std::string Folded;
        };

        PathCheck CheckManifestPath(std::string_view path, std::uint32_t maximumBytes)
        {
            PathCheck result;
            if (path.empty() || path.size() > maximumBytes || path.front() != '/')
            {
                return result;
            }
            if (path == "/")
            {
                result.Valid = true;
                result.Normalized = "/";
                result.Folded = "/";
                return result;
            }
            if (path.back() == '/' || path.find('\\') != std::string_view::npos ||
                path.find(':') != std::string_view::npos || path.starts_with("//"))
            {
                return result;
            }

            std::size_t begin = 1;
            while (begin < path.size())
            {
                const std::size_t end = path.find('/', begin);
                const std::size_t componentEnd = end == std::string_view::npos ? path.size() : end;
                const auto component = path.substr(begin, componentEnd - begin);
                if (component.empty() || component.size() > MaxPathComponentBytes ||
                    component == "." || component == ".." ||
                    component.back() == '.' || component.back() == ' ' ||
                    IsReservedDevice(component))
                {
                    return result;
                }
                for (const unsigned char character : component)
                {
                    if (character < 0x20 || character >= 0x7f || character == '<' ||
                        character == '>' || character == '"' || character == '|' ||
                        character == '?' || character == '*' || character == '~')
                    {
                        return result;
                    }
                }
                if (IsReservedManifestComponent(component))
                {
                    result.Reserved = true;
                    return result;
                }
                if (end == std::string_view::npos)
                {
                    break;
                }
                begin = end + 1;
            }

            result.Valid = true;
            result.Normalized.assign(path);
            result.Folded = FoldAscii(path);
            return result;
        }

        struct ParsedManifest final
        {
            bool Failed = false;
            bool Unsupported = false;
            bool HasExplicitRoot = false;
            bool VersionSeen = false;
            std::uint32_t Version = 1;
            Hash RawManifestHash;
            std::vector<DesiredManifestResource> Resources;
            std::vector<DesiredManifestRelationship> Relationships;
            DesiredManifestValidationMetrics Metrics;
            std::vector<DesiredManifestDiagnostic> Diagnostics;
        };

        void CountOmittedDiagnostic(DesiredManifestValidationMetrics& metrics) noexcept
        {
            if (metrics.DiagnosticsOmitted != (std::numeric_limits<std::uint32_t>::max)())
            {
                ++metrics.DiagnosticsOmitted;
            }
        }

        void AppendBoundedDiagnostic(
            std::vector<DesiredManifestDiagnostic>& diagnostics,
            DesiredManifestValidationMetrics& metrics,
            const DesiredManifestValidationLimits& limits,
            DesiredManifestDiagnosticCode code,
            std::string_view path,
            std::string_view message) noexcept
        {
            const std::size_t cap = std::min<std::size_t>(limits.MaxDiagnostics, HardMaxDiagnostics);
            if (diagnostics.size() >= cap)
            {
                CountOmittedDiagnostic(metrics);
                return;
            }
            try
            {
                DesiredManifestDiagnostic diagnostic;
                const std::size_t pathCap = std::min<std::size_t>(limits.MaxPathBytes, HardMaxPathBytes);
                diagnostic.Path.assign(path.substr(0, pathCap));
                diagnostic.Code = code;
                diagnostic.Message.assign(message.substr(0, 192));
                diagnostics.emplace_back(std::move(diagnostic));
            }
            catch (...)
            {
                CountOmittedDiagnostic(metrics);
            }
        }

        class ManifestSax final : public nlohmann::json_sax<Json>
        {
        public:
            ManifestSax(
                ParsedManifest& output,
                const DesiredManifestValidationLimits& limits,
                const Cryptography::Hashing::Blake3Hasher& hasher)
                : m_output(output), m_limits(limits), m_hasher(hasher)
            {
            }

            bool null() override { return InvalidValue(); }
            bool boolean(bool) override { return InvalidValue(); }
            bool number_integer(number_integer_t) override { return InvalidValue(); }
            bool number_float(number_float_t, const string_t&) override { return InvalidValue(); }
            bool binary(binary_t&) override { return InvalidValue(); }

            bool number_unsigned(number_unsigned_t value) override
            {
                if (!CountEvent()) return false;
                if (m_frames.empty() || m_frames.back().Type != FrameType::RootObject ||
                    m_frames.back().CurrentKey != "version")
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "A JSON value has the wrong type for its manifest field.");
                }
                m_frames.back().CurrentKey.clear();
                m_output.VersionSeen = true;
                if (value != 1)
                {
                    m_output.Unsupported = true;
                    Add(DesiredManifestDiagnosticCode::UnsupportedVersion, {}, "Only desired manifest version 1 is supported.");
                }
                return true;
            }

            bool string(string_t& value) override
            {
                if (!CountEvent()) return false;
                if (m_frames.empty())
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "A JSON string appeared outside a supported manifest field.");
                }
                Frame& frame = m_frames.back();
                const std::string field = std::move(frame.CurrentKey);
                frame.CurrentKey.clear();

                if (frame.Type == FrameType::ResourceObject)
                {
                    return ReadResourceString(field, value);
                }
                if (frame.Type == FrameType::RelationshipObject)
                {
                    return ReadRelationshipString(field, value);
                }
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "A JSON string appeared outside a supported manifest field.");
            }

            bool start_object(std::size_t elements) override
            {
                if (!CountEvent()) return false;
                if (m_frames.size() >= m_limits.MaxNestingDepth)
                {
                    return Fail(DesiredManifestDiagnosticCode::NestingLimitExceeded, {}, "Manifest JSON exceeds the nesting-depth limit.");
                }
                if (m_frames.empty())
                {
                    if (m_rootStarted || Exceeds(elements, 3))
                    {
                        return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Manifest root must be one JSON object with supported fields.");
                    }
                    m_rootStarted = true;
                    m_frames.emplace_back(FrameType::RootObject);
                    return true;
                }
                if (m_frames.back().Type == FrameType::ResourcesArray)
                {
                    if (Exceeds(elements, 5) || !CountDeclaration(true)) return false;
                    m_frames.emplace_back(FrameType::ResourceObject);
                    return true;
                }
                if (m_frames.back().Type == FrameType::RelationshipsArray)
                {
                    if (Exceeds(elements, 3) || !CountDeclaration(false)) return false;
                    m_frames.emplace_back(FrameType::RelationshipObject);
                    return true;
                }
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Nested objects are not allowed in this manifest field.");
            }

            bool key(string_t& value) override
            {
                if (!CountEvent()) return false;
                if (m_frames.empty())
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Object key appeared outside an object.");
                }
                Frame& frame = m_frames.back();
                if (frame.Type != FrameType::RootObject && frame.Type != FrameType::ResourceObject &&
                    frame.Type != FrameType::RelationshipObject)
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Object keys are not allowed in arrays.");
                }
                if (value.size() > MaxFieldNameBytes)
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Manifest field name exceeds its bound.");
                }
                const std::string_view keyView(value);
                if (!IsAllowedField(frame.Type, keyView))
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Manifest contains an unknown field.");
                }
                if (!frame.SeenFields.emplace(value).second)
                {
                    return Fail(DesiredManifestDiagnosticCode::DuplicateJsonKey, {}, "Manifest objects cannot contain duplicate fields.");
                }
                frame.CurrentKey = std::move(value);
                return true;
            }

            bool end_object() override
            {
                if (!CountEvent() || m_frames.empty()) return false;
                if (m_frames.back().Type == FrameType::ResourceObject)
                {
                    ResourceBuilder builder = std::move(m_frames.back().Resource);
                    m_frames.pop_back();
                    return FinishResource(std::move(builder));
                }
                if (m_frames.back().Type == FrameType::RelationshipObject)
                {
                    RelationshipBuilder builder = std::move(m_frames.back().Relationship);
                    m_frames.pop_back();
                    return FinishRelationship(std::move(builder));
                }
                if (m_frames.back().Type == FrameType::RootObject)
                {
                    const Frame& root = m_frames.back();
                    if (!root.SeenFields.contains("version") || !root.SeenFields.contains("resources") ||
                        !root.SeenFields.contains("relationships") || !m_resourcesArraySeen ||
                        !m_relationshipsArraySeen || !m_output.VersionSeen)
                    {
                        return Fail(DesiredManifestDiagnosticCode::MissingField, {}, "Manifest requires version, resources, and relationships fields.");
                    }
                    m_frames.pop_back();
                    m_rootEnded = true;
                    return true;
                }
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Unexpected JSON object terminator.");
            }

            bool start_array(std::size_t elements) override
            {
                if (!CountEvent()) return false;
                if (m_frames.empty() || m_frames.back().Type != FrameType::RootObject)
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Arrays are supported only for root manifest collections.");
                }
                if (m_frames.size() >= m_limits.MaxNestingDepth)
                {
                    return Fail(DesiredManifestDiagnosticCode::NestingLimitExceeded, {}, "Manifest JSON exceeds the nesting-depth limit.");
                }
                Frame& root = m_frames.back();
                const std::string field = std::move(root.CurrentKey);
                root.CurrentKey.clear();
                if (field == "resources")
                {
                    if (m_resourcesArraySeen || Exceeds(elements, m_limits.MaxResourcesAndRelationships))
                    {
                        return Fail(DesiredManifestDiagnosticCode::ResourceLimitExceeded, {}, "Manifest resource and relationship count exceeds its limit.");
                    }
                    m_resourcesArraySeen = true;
                    m_frames.emplace_back(FrameType::ResourcesArray);
                    return true;
                }
                if (field == "relationships")
                {
                    if (m_relationshipsArraySeen || Exceeds(elements, m_limits.MaxResourcesAndRelationships))
                    {
                        return Fail(DesiredManifestDiagnosticCode::ResourceLimitExceeded, {}, "Manifest resource and relationship count exceeds its limit.");
                    }
                    m_relationshipsArraySeen = true;
                    m_frames.emplace_back(FrameType::RelationshipsArray);
                    return true;
                }
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Only resources and relationships may be arrays.");
            }

            bool end_array() override
            {
                if (!CountEvent() || m_frames.empty()) return false;
                if (m_frames.back().Type != FrameType::ResourcesArray &&
                    m_frames.back().Type != FrameType::RelationshipsArray)
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Unexpected JSON array terminator.");
                }
                m_frames.pop_back();
                return true;
            }

            bool parse_error(
                std::size_t,
                const std::string&,
                const nlohmann::detail::exception&) override
            {
                if (!m_output.Failed)
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidJson, {}, "Manifest is not strict valid UTF-8 JSON.");
                }
                return false;
            }

            [[nodiscard]] bool IsFailed() const noexcept { return m_output.Failed; }
            [[nodiscard]] bool RootEnded() const noexcept { return m_rootEnded; }
            [[nodiscard]] std::uint64_t ContentBytes() const noexcept { return m_contentBytes; }
            [[nodiscard]] bool HasExplicitRoot() const noexcept { return m_output.HasExplicitRoot; }
            [[nodiscard]] std::vector<DesiredManifestResource> TakeResources() { return std::move(m_output.Resources); }
            [[nodiscard]] std::vector<DesiredManifestRelationship> TakeRelationships() { return std::move(m_output.Relationships); }

            bool ValidatePostParse()
            {
                if (!m_rootEnded || !m_frames.empty())
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidJson, {}, "Manifest JSON ended before the root object was complete.");
                }
                for (const auto& relationship : m_output.Relationships)
                {
                    if (!m_resourceIds.contains(relationship.Source) || !m_resourceIds.contains(relationship.Target))
                    {
                        return Fail(DesiredManifestDiagnosticCode::UnknownRelationshipEndpoint, {}, "Relationship refers to an unknown resource identifier.");
                    }
                }
                struct PrefixNode final
                {
                    std::map<std::string, std::size_t, std::less<>> Children;
                    std::string Spelling;
                    std::optional<ManifestResourceKind> DeclaredKind;
                };

                std::uint32_t prefixCount = 0;
                constexpr std::uint32_t MaxPathComponents = HardMaxPathPrefixNodes - 1;
                for (const auto& [foldedPath, declaration] : m_pathKinds)
                {
                    static_cast<void>(foldedPath);
                    if (declaration.OriginalPath == "/") continue;
                    std::uint32_t components = 1;
                    for (std::size_t i = 1; i < declaration.OriginalPath.size(); ++i)
                    {
                        if (declaration.OriginalPath[i] == '/') ++components;
                    }
                    if (prefixCount > MaxPathComponents ||
                        components > MaxPathComponents - prefixCount)
                    {
                        return Fail(DesiredManifestDiagnosticCode::ResourceLimitExceeded, declaration.OriginalPath,
                            "Manifest exceeds the bounded path-prefix index limit.");
                    }
                    prefixCount += components;
                }

                // The trie stores each unique path component prefix once. A
                // hard node cap prevents deep paths from multiplying allocation.
                std::vector<PrefixNode> prefixNodes;
                prefixNodes.reserve(static_cast<std::size_t>(prefixCount) + 1);
                prefixNodes.emplace_back();
                for (const auto& [foldedPath, declaration] : m_pathKinds)
                {
                    static_cast<void>(foldedPath);
                    if (declaration.OriginalPath == "/") continue;
                    std::size_t nodeIndex = 0;
                    std::size_t begin = 1;
                    while (begin < declaration.OriginalPath.size())
                    {
                        if (prefixNodes[nodeIndex].DeclaredKind == ManifestResourceKind::File)
                        {
                            return Fail(DesiredManifestDiagnosticCode::PathConflict, declaration.OriginalPath,
                                "A file path cannot also be an ancestor directory.");
                        }
                        const std::size_t end = declaration.OriginalPath.find('/', begin);
                        const std::size_t componentEnd = end == std::string::npos
                            ? declaration.OriginalPath.size() : end;
                        const std::string_view component(
                            declaration.OriginalPath.data() + begin, componentEnd - begin);
                        const std::string foldedComponent = FoldAscii(component);
                        auto found = prefixNodes[nodeIndex].Children.find(foldedComponent);
                        if (found == prefixNodes[nodeIndex].Children.end())
                        {
                            const std::size_t childIndex = prefixNodes.size();
                            if (childIndex >= HardMaxPathPrefixNodes)
                            {
                                return Fail(DesiredManifestDiagnosticCode::ResourceLimitExceeded,
                                    declaration.OriginalPath, "Manifest exceeds the bounded path-prefix index limit.");
                            }
                            prefixNodes[nodeIndex].Children.emplace(foldedComponent, childIndex);
                            prefixNodes.emplace_back();
                            prefixNodes[childIndex].Spelling.assign(component);
                            nodeIndex = childIndex;
                        }
                        else
                        {
                            nodeIndex = found->second;
                            if (prefixNodes[nodeIndex].Spelling != component)
                            {
                                return Fail(DesiredManifestDiagnosticCode::PathConflict,
                                    declaration.OriginalPath,
                                    "Paths use inconsistent ASCII case spelling in a shared directory prefix.");
                            }
                        }
                        if (end == std::string::npos) break;
                        begin = end + 1;
                    }
                    PrefixNode& finalNode = prefixNodes[nodeIndex];
                    if (declaration.Kind == ManifestResourceKind::File && !finalNode.Children.empty())
                    {
                        return Fail(DesiredManifestDiagnosticCode::PathConflict, declaration.OriginalPath,
                            "A file path cannot also be an ancestor directory.");
                    }
                    finalNode.DeclaredKind = declaration.Kind;
                }
                if (!m_output.Relationships.empty())
                {
                    m_output.Unsupported = true;
                    Add(DesiredManifestDiagnosticCode::UnsupportedRelationship, {}, "Relationship execution is outside this validation milestone.");
                }
                std::sort(m_output.Resources.begin(), m_output.Resources.end(),
                    [](const auto& left, const auto& right) { return left.Path < right.Path; });
                std::sort(m_output.Relationships.begin(), m_output.Relationships.end(),
                    [](const auto& left, const auto& right)
                    {
                        if (left.Id != right.Id) return left.Id < right.Id;
                        if (left.Source != right.Source) return left.Source < right.Source;
                        return left.Target < right.Target;
                    });
                return true;
            }

        private:
            enum class FrameType { RootObject, ResourcesArray, ResourceObject, RelationshipsArray, RelationshipObject };

            struct ResourceBuilder final
            {
                std::string Id;
                std::string Path;
                std::string Kind;
                std::optional<std::string> Content;
                std::optional<std::string> Target;
                bool HasId = false;
                bool HasPath = false;
                bool HasKind = false;
            };

            struct PathDeclaration final
            {
                ManifestResourceKind Kind = ManifestResourceKind::Directory;
                std::string OriginalPath;
            };

            struct RelationshipBuilder final
            {
                DesiredManifestRelationship Value;
                bool HasId = false;
                bool HasSource = false;
                bool HasTarget = false;
            };

            struct Frame final
            {
                explicit Frame(FrameType type) : Type(type) {}
                FrameType Type;
                std::string CurrentKey;
                std::set<std::string, std::less<>> SeenFields;
                ResourceBuilder Resource;
                RelationshipBuilder Relationship;
            };

            bool CountEvent()
            {
                if (m_output.Metrics.StructuralEvents >= m_limits.MaxStructuralEvents)
                {
                    return Fail(DesiredManifestDiagnosticCode::StructuralLimitExceeded, {}, "Manifest exceeds the structural-event limit.");
                }
                ++m_output.Metrics.StructuralEvents;
                return true;
            }

            static bool Exceeds(std::size_t value, std::uint32_t limit) noexcept
            {
                return value != (std::numeric_limits<std::size_t>::max)() && value > limit;
            }

            bool CountDeclaration(bool resource)
            {
                std::uint32_t& count = resource ? m_output.Metrics.ResourceDeclarations : m_output.Metrics.RelationshipDeclarations;
                if (m_totalDeclarations >= m_limits.MaxResourcesAndRelationships)
                {
                    return Fail(DesiredManifestDiagnosticCode::ResourceLimitExceeded, {}, "Manifest resource and relationship count exceeds its limit.");
                }
                ++m_totalDeclarations;
                ++count;
                return true;
            }

            bool Fail(DesiredManifestDiagnosticCode code, std::string_view path, std::string message)
            {
                m_output.Failed = true;
                Add(code, path, std::move(message));
                return false;
            }

            void Add(DesiredManifestDiagnosticCode code, std::string_view path, std::string message)
            {
                AppendBoundedDiagnostic(m_output.Diagnostics, m_output.Metrics, m_limits,
                    code, path, message);
            }

            bool InvalidValue()
            {
                if (!CountEvent()) return false;
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Manifest field has an unsupported JSON value type.");
            }

            static bool IsAllowedField(FrameType type, std::string_view field)
            {
                if (type == FrameType::RootObject)
                    return field == "version" || field == "resources" || field == "relationships";
                if (type == FrameType::ResourceObject)
                    return field == "id" || field == "path" || field == "kind" || field == "content" || field == "target";
                if (type == FrameType::RelationshipObject)
                    return field == "id" || field == "source" || field == "target";
                return false;
            }

            bool SetIdentifier(std::string& output, std::string& value, std::string_view path)
            {
                if (!IsSafeIdentifier(value))
                {
                    return Fail(DesiredManifestDiagnosticCode::InvalidIdentifier, path, "Identifier is empty, oversized, or contains control characters.");
                }
                output = std::move(value);
                return true;
            }

            bool ReadResourceString(const std::string& field, std::string& value)
            {
                ResourceBuilder& resource = m_frames.back().Resource;
                if (field == "id")
                {
                    if (!SetIdentifier(resource.Id, value, resource.Path)) return false;
                    resource.HasId = true;
                    return true;
                }
                if (field == "path")
                {
                    const PathCheck checked = CheckManifestPath(value, m_limits.MaxPathBytes);
                    if (checked.Reserved)
                        return Fail(DesiredManifestDiagnosticCode::ReservedPath, {}, "Desired path uses a reserved metadata or recovery namespace.");
                    if (!checked.Valid)
                        return Fail(DesiredManifestDiagnosticCode::InvalidPath, {}, "Desired path is not in the supported normalized ASCII path profile.");
                    resource.Path = std::move(value);
                    resource.HasPath = true;
                    return true;
                }
                if (field == "kind")
                {
                    if (value.empty() || value.size() > 32)
                        return Fail(DesiredManifestDiagnosticCode::InvalidSchema, resource.Path, "Resource kind must be a bounded string.");
                    resource.Kind = std::move(value);
                    resource.HasKind = true;
                    return true;
                }
                if (field == "content")
                {
                    if (value.size() > m_limits.MaxFileContentBytes ||
                        !AddWithin(m_contentBytes, static_cast<std::uint64_t>(value.size()), m_limits.MaxTotalContentBytes))
                    {
                        return Fail(DesiredManifestDiagnosticCode::ContentLimitExceeded, resource.Path, "Desired file content exceeds a configured byte limit.");
                    }
                    m_contentBytes += static_cast<std::uint64_t>(value.size());
                    resource.Content = std::move(value);
                    return true;
                }
                if (field == "target")
                {
                    if (value.empty() || value.size() > m_limits.MaxPathBytes || !IsSafeIdentifier(value))
                        return Fail(DesiredManifestDiagnosticCode::InvalidSchema, resource.Path, "Symbolic-link target is empty, oversized, or contains control characters.");
                    resource.Target = std::move(value);
                    return true;
                }
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, resource.Path, "Resource field is unsupported.");
            }

            bool ReadRelationshipString(const std::string& field, std::string& value)
            {
                RelationshipBuilder& relationship = m_frames.back().Relationship;
                if (field == "id")
                {
                    if (!SetIdentifier(relationship.Value.Id, value, {})) return false;
                    relationship.HasId = true;
                    return true;
                }
                if (field == "source")
                {
                    if (!SetIdentifier(relationship.Value.Source, value, {})) return false;
                    relationship.HasSource = true;
                    return true;
                }
                if (field == "target")
                {
                    if (!SetIdentifier(relationship.Value.Target, value, {})) return false;
                    relationship.HasTarget = true;
                    return true;
                }
                return Fail(DesiredManifestDiagnosticCode::InvalidSchema, {}, "Relationship field is unsupported.");
            }

            bool FinishResource(ResourceBuilder resource)
            {
                if (!resource.HasId || !resource.HasPath || !resource.HasKind)
                    return Fail(DesiredManifestDiagnosticCode::MissingField, resource.Path, "Resource requires id, path, and kind fields.");
                if (!m_resourceIds.emplace(resource.Id).second)
                    return Fail(DesiredManifestDiagnosticCode::DuplicateIdentifier, resource.Path, "Resource identifiers must be unique.");

                const PathCheck checked = CheckManifestPath(resource.Path, m_limits.MaxPathBytes);
                if (!checked.Valid)
                    return Fail(checked.Reserved ? DesiredManifestDiagnosticCode::ReservedPath : DesiredManifestDiagnosticCode::InvalidPath,
                        {}, "Resource path is reserved or invalid.");
                if (resource.Path == "/" && resource.Kind != "directory")
                    return Fail(DesiredManifestDiagnosticCode::InvalidSchema, "/", "The logical root may only be declared as a directory.");
                if (!m_pathKinds.emplace(checked.Folded,
                    PathDeclaration{ ManifestResourceKind::Directory, resource.Path }).second)
                    return Fail(DesiredManifestDiagnosticCode::DuplicatePath, resource.Path, "Desired paths must be unique under ASCII case folding.");

                if (resource.Kind == "directory")
                {
                    if (resource.Content.has_value() || resource.Target.has_value())
                        return Fail(DesiredManifestDiagnosticCode::InvalidSchema, resource.Path, "Directory resources cannot contain content or a target.");
                    m_pathKinds[checked.Folded].Kind = ManifestResourceKind::Directory;
                    if (resource.Path == "/")
                    {
                        if (m_output.HasExplicitRoot)
                            return Fail(DesiredManifestDiagnosticCode::DuplicatePath, "/", "The logical root may be declared only once.");
                        m_output.HasExplicitRoot = true;
                        return true;
                    }
                    m_output.Resources.push_back({ std::move(resource.Id), std::move(resource.Path),
                        ManifestResourceKind::Directory, std::nullopt, std::nullopt });
                    return true;
                }
                if (resource.Kind == "file")
                {
                    if (!resource.Content.has_value() || resource.Target.has_value())
                        return Fail(DesiredManifestDiagnosticCode::InvalidSchema, resource.Path, "File resources require content and cannot contain a target.");
                    m_pathKinds[checked.Folded].Kind = ManifestResourceKind::File;
                    const auto bytes = std::as_bytes(std::span(resource.Content->data(), resource.Content->size()));
                    const Hash contentHash = m_hasher.Compute(bytes);
                    m_output.Resources.push_back({ std::move(resource.Id), std::move(resource.Path),
                        ManifestResourceKind::File, std::move(resource.Content), contentHash });
                    return true;
                }
                if (resource.Kind == "symbolic-link")
                {
                    if (!resource.Target.has_value() || resource.Content.has_value())
                        return Fail(DesiredManifestDiagnosticCode::InvalidSchema, resource.Path, "Symbolic links require a target and cannot contain file content.");
                    m_pathKinds[checked.Folded].Kind = ManifestResourceKind::SymbolicLink;
                    m_output.Unsupported = true;
                    Add(DesiredManifestDiagnosticCode::UnsupportedKind, resource.Path, "Symbolic-link resources are not supported by this validation milestone.");
                    return true;
                }
                m_output.Unsupported = true;
                Add(DesiredManifestDiagnosticCode::UnsupportedKind, resource.Path, "Resource kind is not supported by this validation milestone.");
                return true;
            }

            bool FinishRelationship(RelationshipBuilder relationship)
            {
                if (!relationship.HasId || !relationship.HasSource || !relationship.HasTarget)
                    return Fail(DesiredManifestDiagnosticCode::MissingField, {}, "Relationship requires id, source, and target fields.");
                if (!m_relationshipIds.emplace(relationship.Value.Id).second)
                    return Fail(DesiredManifestDiagnosticCode::DuplicateIdentifier, {}, "Relationship identifiers must be unique.");
                m_output.Relationships.push_back(std::move(relationship.Value));
                return true;
            }

            ParsedManifest& m_output;
            const DesiredManifestValidationLimits& m_limits;
            const Cryptography::Hashing::Blake3Hasher& m_hasher;
            std::vector<Frame> m_frames;
            std::unordered_set<std::string> m_resourceIds;
            std::unordered_set<std::string> m_relationshipIds;
            std::map<std::string, PathDeclaration, std::less<>> m_pathKinds;
            std::uint32_t m_totalDeclarations = 0;
            std::uint64_t m_contentBytes = 0;
            bool m_rootStarted = false;
            bool m_rootEnded = false;
            bool m_resourcesArraySeen = false;
            bool m_relationshipsArraySeen = false;
        };

        DesiredManifestValidationResult MakeResult(
            DesiredManifestValidationStatus status,
            std::optional<ValidatedDesiredManifest> desired,
            DesiredManifestValidationMetrics metrics,
            std::vector<DesiredManifestDiagnostic> diagnostics)
        {
            return DesiredManifestValidationResult(status, std::move(desired), metrics, std::move(diagnostics));
        }

        DesiredManifestValidationResult MakeFailureResult(
            DesiredManifestValidationStatus status,
            DesiredManifestDiagnosticCode code,
            std::string_view message,
            const DesiredManifestValidationLimits& limits,
            DesiredManifestValidationMetrics metrics)
        {
            std::vector<DesiredManifestDiagnostic> diagnostics;
            AppendBoundedDiagnostic(diagnostics, metrics, limits, code, {}, message);
            return MakeResult(status, std::nullopt, metrics, std::move(diagnostics));
        }

        struct FileReadResult final
        {
            DesiredManifestValidationStatus Status = DesiredManifestValidationStatus::Blocked;
            DesiredManifestDiagnosticCode Code = DesiredManifestDiagnosticCode::InputUnavailable;
            std::string Message = "Manifest input could not be read safely.";
            std::string Bytes;
            std::uint64_t BytesRead = 0;
        };

#ifdef _WIN32
        class FileHandle final
        {
        public:
            FileHandle() = default;
            explicit FileHandle(HANDLE value) noexcept : m_value(value) {}
            ~FileHandle() { Reset(); }
            FileHandle(const FileHandle&) = delete;
            FileHandle& operator=(const FileHandle&) = delete;
            FileHandle(FileHandle&& other) noexcept : m_value(other.Release()) {}
            FileHandle& operator=(FileHandle&& other) noexcept
            {
                if (this != &other) { Reset(); m_value = other.Release(); }
                return *this;
            }
            [[nodiscard]] HANDLE Get() const noexcept { return m_value; }
            [[nodiscard]] bool Valid() const noexcept { return m_value != INVALID_HANDLE_VALUE && m_value != nullptr; }
            HANDLE Release() noexcept { HANDLE value = m_value; m_value = INVALID_HANDLE_VALUE; return value; }
            void Reset(HANDLE value = INVALID_HANDLE_VALUE) noexcept
            {
                if (Valid()) CloseHandle(m_value);
                m_value = value;
            }
        private:
            HANDLE m_value = INVALID_HANDLE_VALUE;
        };

        struct NativeFileState final
        {
            FILE_ID_INFO Identity{};
            FILE_STANDARD_INFO Standard{};
            FILE_BASIC_INFO Basic{};
            FILE_ATTRIBUTE_TAG_INFO Attributes{};
            std::wstring FinalPath;
        };

        bool GetFinalPath(HANDLE handle, std::wstring& result)
        {
            std::vector<wchar_t> buffer(512);
            for (int attempt = 0; attempt < 8; ++attempt)
            {
                const DWORD count = GetFinalPathNameByHandleW(handle, buffer.data(),
                    static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
                if (count == 0) return false;
                if (count < buffer.size()) { result.assign(buffer.data(), count); return true; }
                if (count >= 32'768) return false;
                buffer.resize(static_cast<std::size_t>(count) + 1);
            }
            return false;
        }

        bool QueryNativeState(HANDLE handle, NativeFileState& state)
        {
            return GetFileInformationByHandleEx(handle, FileIdInfo, &state.Identity, sizeof(state.Identity)) &&
                GetFileInformationByHandleEx(handle, FileStandardInfo, &state.Standard, sizeof(state.Standard)) &&
                GetFileInformationByHandleEx(handle, FileBasicInfo, &state.Basic, sizeof(state.Basic)) &&
                GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &state.Attributes, sizeof(state.Attributes)) &&
                GetFinalPath(handle, state.FinalPath);
        }

        bool SameNativeState(const NativeFileState& left, const NativeFileState& right)
        {
            return left.Identity.VolumeSerialNumber == right.Identity.VolumeSerialNumber &&
                std::equal(std::begin(left.Identity.FileId.Identifier), std::end(left.Identity.FileId.Identifier),
                    std::begin(right.Identity.FileId.Identifier)) &&
                left.Standard.EndOfFile.QuadPart == right.Standard.EndOfFile.QuadPart &&
                left.Standard.NumberOfLinks == right.Standard.NumberOfLinks &&
                left.Standard.Directory == right.Standard.Directory &&
                left.Basic.LastWriteTime.QuadPart == right.Basic.LastWriteTime.QuadPart &&
                left.Basic.ChangeTime.QuadPart == right.Basic.ChangeTime.QuadPart &&
                left.Attributes.FileAttributes == right.Attributes.FileAttributes &&
                left.Attributes.ReparseTag == right.Attributes.ReparseTag &&
                CompareStringOrdinal(left.FinalPath.c_str(), static_cast<int>(left.FinalPath.size()),
                    right.FinalPath.c_str(), static_cast<int>(right.FinalPath.size()), TRUE) == CSTR_EQUAL;
        }

        std::wstring ExpectedExtendedPath(const std::filesystem::path& path)
        {
            std::wstring value = path.lexically_normal().native();
            if (value.size() >= 2 && value[0] == L'\\' && value[1] == L'\\') return {};
            return L"\\\\?\\" + value;
        }

        bool IsProtectedInputComponent(std::wstring_view component)
        {
            std::wstring folded(component);
            for (auto& character : folded)
                if (character >= L'A' && character <= L'Z') character = static_cast<wchar_t>(character - L'A' + L'a');
            if (folded == L".git" || folded == L".bootstrapforge" ||
                (folded.size() >= 10 && folded.ends_with(L".bfjournal"))) return true;
            constexpr std::wstring_view prefix = L".bf-journal-stage-";
            if (!folded.starts_with(prefix) || !folded.ends_with(L".tmp")) return false;
            const std::size_t end = folded.size() - 4;
            const std::size_t separator = folded.find(L'-', prefix.size());
            if (separator == std::wstring::npos || separator == prefix.size() || separator + 1 >= end) return false;
            for (std::size_t i = prefix.size(); i < end; ++i)
                if (i != separator && (folded[i] < L'0' || folded[i] > L'9')) return false;
            return true;
        }

        bool SafeNativeComponent(std::wstring_view component)
        {
            if (component.empty() || component == L"." || component == L".." ||
                component.back() == L'.' || component.back() == L' ' || IsProtectedInputComponent(component)) return false;
            for (const wchar_t value : component)
                if (value < 0x20 || value == L':' || value == L'<' || value == L'>' || value == L'"' ||
                    value == L'|' || value == L'?' || value == L'*' || value == L'\\' || value == L'/') return false;
            std::wstring stem(component.substr(0, component.find(L'.')));
            while (!stem.empty() && (stem.back() == L' ' || stem.back() == L'.')) stem.pop_back();
            for (auto& character : stem)
                if (character >= L'a' && character <= L'z') character = static_cast<wchar_t>(character - L'a' + L'A');
            if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
                stem == L"CONIN$" || stem == L"CONOUT$" || stem == L"CLOCK$") return false;
            if (stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")))
            {
                const wchar_t digit = stem[3];
                return !((digit >= L'1' && digit <= L'9') || digit == 0x00b9 ||
                    digit == 0x00b2 || digit == 0x00b3);
            }
            return true;
        }

        FileReadResult ReadManifestFile(const std::filesystem::path& inputPath, std::uint64_t maximumBytes)
        {
            FileReadResult result;
            try
            {
            const auto inputRootName = inputPath.root_name().native();
            if (!inputPath.is_absolute() || inputPath.has_root_name() == false ||
                inputRootName.size() != 2 || inputRootName[1] != L':' ||
                !((inputRootName[0] >= L'A' && inputRootName[0] <= L'Z') ||
                    (inputRootName[0] >= L'a' && inputRootName[0] <= L'z')) ||
                !inputPath.has_root_directory())
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest path must be an absolute local drive path.";
                return result;
            }
            const auto native = inputPath.native();
            if (native.starts_with(L"\\\\") || native.starts_with(L"\\.\\") ||
                native.find(L':', 2) != std::wstring::npos || native.find(L'\0') != std::wstring::npos)
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest path uses a device, UNC, or alternate-stream namespace.";
                return result;
            }
            for (const auto& part : inputPath.relative_path())
            {
                const std::wstring component = part.native();
                if (component == L"." || component == L"..")
                {
                    result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                    result.Message = "Manifest path cannot contain dot or parent traversal components.";
                    return result;
                }
            }
            const std::filesystem::path normalized = inputPath.lexically_normal();
            if (normalized.native().size() > 32'768 || normalized.root_name().native().size() != 2)
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest path exceeds the supported local path bound.";
                return result;
            }
            std::vector<std::wstring> components;
            const auto relative = normalized.relative_path();
            for (const auto& part : relative)
            {
                const std::wstring component = part.native();
                if (!SafeNativeComponent(component))
                {
                    result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                    result.Message = "Manifest path contains traversal, an alias-prone component, or a protected recovery artifact.";
                    return result;
                }
                components.push_back(component);
            }
            if (components.empty())
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest path must name a regular file.";
                return result;
            }

            std::filesystem::path root = normalized.root_path();
            if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED)
            {
                result.Code = DesiredManifestDiagnosticCode::UnsupportedPlatform;
                result.Status = DesiredManifestValidationStatus::Unsupported;
                result.Message = "Manifest file adapter supports only a local fixed Windows volume.";
                return result;
            }

            constexpr DWORD directoryAccess = FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
            constexpr DWORD fileAccess = GENERIC_READ | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
            constexpr DWORD restrictiveShare = FILE_SHARE_READ;
            constexpr DWORD openFlags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS;
            auto open = [](const std::filesystem::path& path, DWORD access, DWORD flags) -> FileHandle
            {
                return FileHandle(CreateFileW(path.c_str(), access, restrictiveShare,
                    nullptr, OPEN_EXISTING, flags, nullptr));
            };
            std::vector<FileHandle> pinnedDirectories;
            std::vector<NativeFileState> directoryStates;
            FileHandle rootHandle = open(root, directoryAccess, openFlags);
            if (!rootHandle.Valid())
            {
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest root directory could not be safely pinned.";
                return result;
            }
            NativeFileState rootState;
            if (!QueryNativeState(rootHandle.Get(), rootState))
            {
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest root directory identity could not be queried.";
                return result;
            }
            const std::wstring expectedRoot = ExpectedExtendedPath(root);
            if (!rootState.Standard.Directory ||
                (rootState.Attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                (rootState.Attributes.FileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
                    FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_VIRTUAL)) != 0 ||
                rootState.Identity.VolumeSerialNumber == 0 ||
                CompareStringOrdinal(rootState.FinalPath.c_str(), static_cast<int>(rootState.FinalPath.size()),
                    expectedRoot.c_str(), static_cast<int>(expectedRoot.size()), TRUE) != CSTR_EQUAL)
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest root is not a verified ordinary directory.";
                return result;
            }
            pinnedDirectories.push_back(std::move(rootHandle));
            directoryStates.push_back(std::move(rootState));

            std::filesystem::path prefix = root;
            for (std::size_t index = 0; index + 1 < components.size(); ++index)
            {
                prefix /= components[index];
                FileHandle directory = open(prefix, directoryAccess, openFlags);
                NativeFileState state;
                if (!directory.Valid())
                {
                    result.Status = DesiredManifestValidationStatus::Incomplete;
                    result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                    result.Message = "Manifest ancestor directory could not be safely opened.";
                    return result;
                }
                if (!QueryNativeState(directory.Get(), state))
                {
                    result.Status = DesiredManifestValidationStatus::Incomplete;
                    result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                    result.Message = "Manifest ancestor directory identity could not be queried.";
                    return result;
                }
                const std::wstring expectedDirectory = ExpectedExtendedPath(prefix);
                if (!state.Standard.Directory ||
                    (state.Attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                    (state.Attributes.FileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
                        FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_VIRTUAL)) != 0 ||
                    state.Identity.VolumeSerialNumber != directoryStates.front().Identity.VolumeSerialNumber ||
                    CompareStringOrdinal(state.FinalPath.c_str(), static_cast<int>(state.FinalPath.size()),
                        expectedDirectory.c_str(), static_cast<int>(expectedDirectory.size()), TRUE) != CSTR_EQUAL)
                {
                    result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                    result.Message = "Manifest ancestor is not a verified ordinary directory.";
                    return result;
                }
                directoryStates.push_back(std::move(state));
                pinnedDirectories.push_back(std::move(directory));
            }

            FileHandle file = open(normalized, fileAccess, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN);
            NativeFileState before;
            if (!file.Valid())
            {
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest file could not be safely opened.";
                return result;
            }
            if (GetFileType(file.Get()) != FILE_TYPE_DISK)
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest input is not an ordinary disk file.";
                return result;
            }
            if (!QueryNativeState(file.Get(), before))
            {
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest file identity could not be queried.";
                return result;
            }
            const std::wstring expectedFile = ExpectedExtendedPath(normalized);
            if (before.Standard.Directory || before.Standard.EndOfFile.QuadPart < 0 ||
                before.Identity.VolumeSerialNumber != directoryStates.front().Identity.VolumeSerialNumber ||
                before.Standard.NumberOfLinks != 1 ||
                (before.Attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
                (before.Attributes.FileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
                    FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_VIRTUAL)) != 0 ||
                CompareStringOrdinal(before.FinalPath.c_str(), static_cast<int>(before.FinalPath.size()),
                    expectedFile.c_str(), static_cast<int>(expectedFile.size()), TRUE) != CSTR_EQUAL)
            {
                result.Code = DesiredManifestDiagnosticCode::UnsafeInputPath;
                result.Message = "Manifest must be a uniquely linked ordinary file inside verified directories.";
                return result;
            }
            const auto fileSize = static_cast<std::uint64_t>(before.Standard.EndOfFile.QuadPart);
            if (fileSize > maximumBytes)
            {
                result.Code = DesiredManifestDiagnosticCode::InputTooLarge;
                result.Message = "Manifest file exceeds the configured raw-byte limit.";
                return result;
            }
            if (fileSize > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)()))
            {
                result.Code = DesiredManifestDiagnosticCode::InputTooLarge;
                result.Message = "Manifest file exceeds the host address-space bound.";
                return result;
            }

            try
            {
                result.Bytes.resize(static_cast<std::size_t>(fileSize));
            }
            catch (const std::bad_alloc&)
            {
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest input buffer could not be allocated within the configured bound.";
                return result;
            }
            while (result.BytesRead < fileSize)
            {
                const std::size_t remaining = static_cast<std::size_t>(fileSize - result.BytesRead);
                const DWORD request = static_cast<DWORD>(std::min<std::size_t>(remaining, 64 * 1024));
                DWORD read = 0;
                if (!ReadFile(file.Get(), result.Bytes.data() + result.BytesRead, request, &read, nullptr) || read == 0)
                {
                    if (read > 0) result.BytesRead += read;
                    result.Bytes.clear();
                    result.Status = DesiredManifestValidationStatus::Incomplete;
                    result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                    result.Message = "Manifest file read stopped before the verified file size.";
                    return result;
                }
                result.BytesRead += read;
            }

            NativeFileState after;
            if (!QueryNativeState(file.Get(), after) || !SameNativeState(before, after))
            {
                result.Bytes.clear();
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::UnstableInput;
                result.Message = "Manifest file identity or metadata changed while being read.";
                return result;
            }
            for (std::size_t i = 0; i < pinnedDirectories.size(); ++i)
            {
                NativeFileState state;
                if (!QueryNativeState(pinnedDirectories[i].Get(), state) || !SameNativeState(directoryStates[i], state))
                {
                    result.Bytes.clear();
                    result.Status = DesiredManifestValidationStatus::Incomplete;
                    result.Code = DesiredManifestDiagnosticCode::UnstableInput;
                    result.Message = "Manifest ancestor identity changed while the file was read.";
                    return result;
                }
            }
            result.Status = DesiredManifestValidationStatus::Ready;
            return result;
            }
            catch (const std::bad_alloc&)
            {
                result.Bytes.clear();
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest input could not be retained within configured bounds.";
                return result;
            }
            catch (...)
            {
                result.Bytes.clear();
                result.Status = DesiredManifestValidationStatus::Incomplete;
                result.Code = DesiredManifestDiagnosticCode::InputUnavailable;
                result.Message = "Manifest input verification failed without exposing operating-system details.";
                return result;
            }
        }
#else
        FileReadResult ReadManifestFile(const std::filesystem::path&, std::uint64_t)
        {
            FileReadResult result;
            result.Status = DesiredManifestValidationStatus::Unsupported;
            result.Code = DesiredManifestDiagnosticCode::UnsupportedPlatform;
            result.Message = "Safe manifest file reading is unsupported on this platform.";
            return result;
        }
#endif
    }

    Application::Manifest::DesiredManifestValidationResult
    DesiredManifestValidator::ValidateBytes(
        std::string_view utf8Json,
        const DesiredManifestValidationLimits& limits) const
    {
        DesiredManifestValidationMetrics metrics;
        metrics.InputBytesValidated = static_cast<std::uint64_t>(utf8Json.size());
        ParsedManifest parsed;
        parsed.Metrics = metrics;
        if (!LimitsAreValid(limits))
        {
            return MakeFailureResult(DesiredManifestValidationStatus::Blocked,
                DesiredManifestDiagnosticCode::InvalidLimits,
                "Desired manifest limits are invalid or exceed the implementation hard maximum.", limits, metrics);
        }
        if (utf8Json.size() > limits.MaxManifestBytes)
        {
            return MakeFailureResult(DesiredManifestValidationStatus::Blocked,
                DesiredManifestDiagnosticCode::InputTooLarge,
                "Manifest exceeds the configured raw-byte limit.", limits, metrics);
        }

        try
        {
            if (utf8Json.find('\0') != std::string_view::npos)
            {
                AppendBoundedDiagnostic(parsed.Diagnostics, parsed.Metrics, limits,
                    DesiredManifestDiagnosticCode::InvalidJson, {},
                    "Manifest contains a raw NUL byte outside the JSON text representation.");
                return MakeResult(DesiredManifestValidationStatus::Blocked, std::nullopt,
                    parsed.Metrics, std::move(parsed.Diagnostics));
            }
            const auto rawBytes = std::as_bytes(std::span(utf8Json.data(), utf8Json.size()));
            parsed.RawManifestHash = m_hasher.Compute(rawBytes);
            ManifestSax sax(parsed, limits, m_hasher);
            const bool parsedOk = Json::sax_parse(utf8Json.begin(), utf8Json.end(), &sax,
                Json::input_format_t::json, true, false);
            if (!parsedOk || sax.IsFailed() || !sax.ValidatePostParse())
            {
                parsed.Metrics.DesiredContentBytesRetained = 0;
                return MakeResult(DesiredManifestValidationStatus::Blocked, std::nullopt,
                    parsed.Metrics, std::move(parsed.Diagnostics));
            }

            if (parsed.Unsupported)
            {
                parsed.Metrics.DesiredContentBytesRetained = 0;
                return MakeResult(DesiredManifestValidationStatus::Unsupported, std::nullopt,
                    parsed.Metrics, std::move(parsed.Diagnostics));
            }

            auto resources = sax.TakeResources();
            auto relationships = sax.TakeRelationships();
            const std::uint64_t retained = sax.ContentBytes();
            parsed.Metrics.DesiredContentBytesRetained = retained;
            const bool isExplicitEmptyIntent = resources.empty() && relationships.empty();
            ValidatedDesiredManifest desired(
                parsed.Version,
                sax.HasExplicitRoot(),
                isExplicitEmptyIntent,
                parsed.RawManifestHash,
                std::move(resources),
                std::move(relationships),
                retained,
                Application::Manifest::DesiredManifestValidationPolicy{
                    limits.MaxManifestBytes,
                    limits.MaxResourcesAndRelationships,
                    limits.MaxPathBytes,
                    limits.MaxFileContentBytes,
                    limits.MaxTotalContentBytes,
                    limits.MaxNestingDepth,
                    limits.MaxStructuralEvents,
                    limits.MaxDiagnostics});
            return MakeResult(DesiredManifestValidationStatus::Ready,
                std::optional<ValidatedDesiredManifest>(std::move(desired)),
                parsed.Metrics, std::move(parsed.Diagnostics));
        }
        catch (const std::bad_alloc&)
        {
            parsed.Metrics.DesiredContentBytesRetained = 0;
            AppendBoundedDiagnostic(parsed.Diagnostics, parsed.Metrics, limits,
                DesiredManifestDiagnosticCode::StructuralLimitExceeded, {},
                "Manifest validation could not allocate within the bounded input limits.");
            return MakeResult(DesiredManifestValidationStatus::Blocked, std::nullopt,
                parsed.Metrics, std::move(parsed.Diagnostics));
        }
        catch (...)
        {
            parsed.Metrics.DesiredContentBytesRetained = 0;
            AppendBoundedDiagnostic(parsed.Diagnostics, parsed.Metrics, limits,
                DesiredManifestDiagnosticCode::InvalidJson, {},
                "Manifest validation failed without exposing parser or input details.");
            return MakeResult(DesiredManifestValidationStatus::Blocked, std::nullopt,
                parsed.Metrics, std::move(parsed.Diagnostics));
        }
    }

    Application::Manifest::DesiredManifestValidationResult
    DesiredManifestValidator::ValidateFile(
        const std::filesystem::path& manifestPath,
        const DesiredManifestValidationLimits& limits) const
    {
        DesiredManifestValidationMetrics metrics;
        try
        {
        if (!LimitsAreValid(limits))
        {
            return MakeFailureResult(DesiredManifestValidationStatus::Blocked,
                DesiredManifestDiagnosticCode::InvalidLimits,
                "Desired manifest limits are invalid or exceed the implementation hard maximum.", limits, metrics);
        }
        FileReadResult read = ReadManifestFile(manifestPath, limits.MaxManifestBytes);
        if (read.Status != DesiredManifestValidationStatus::Ready)
        {
            metrics.InputBytesRead = read.BytesRead;
            return MakeFailureResult(read.Status, read.Code, read.Message, limits, metrics);
        }
        auto result = ValidateBytes(read.Bytes, limits);
        result.m_metrics.InputBytesRead = read.BytesRead;
        return result;
        }
        catch (const std::bad_alloc&)
        {
            return MakeFailureResult(DesiredManifestValidationStatus::Incomplete,
                DesiredManifestDiagnosticCode::InputUnavailable,
                "Manifest file validation could not allocate within configured bounds.", limits, metrics);
        }
        catch (...)
        {
            return MakeFailureResult(DesiredManifestValidationStatus::Incomplete,
                DesiredManifestDiagnosticCode::InputUnavailable,
                "Manifest file validation failed without exposing operating-system details.", limits, metrics);
        }
    }
}
