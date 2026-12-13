#include "BuildSelection.hpp"
#include "InspectionProfile.hpp"
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>

#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <algorithm>
#include <map>
#include <deque>
#include <span>
#include <vector>
#include <set>
#include <stdexcept>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    namespace
    {
        using Json = nlohmann::ordered_json;
        using Path = std::filesystem::path;
        struct Refusal { const char* Reason; };
        void Require(bool condition, const char* reason)
        {
            if (!condition) throw Refusal{reason};
        }
        Path FromUtf8(std::string_view text)
        {
            return Path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
        }
        std::string Key(const Path& path)
        {
            const auto bytes = path.lexically_normal().generic_u8string();
            std::string key(bytes.begin(), bytes.end());
#ifdef _WIN32
            for (auto& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
#endif
            return key;
        }
        bool SafeRelative(std::string_view name)
        {
            if (name.empty() || name.size() > 1024 || name.front() == '/' ||
                name.back() == '/' || name.find('\\') != name.npos) return false;
            for (auto c : name)
                if (static_cast<unsigned char>(c) < 32 || c == ':' || c == '"' || c == '\x7f')
                    return false;
            const auto path = FromUtf8(name);
            if (path.is_absolute() || path.has_root_name()) return false;
            for (const auto& part : path)
                if (part.empty() || part == "." || part == ".." || Key(part) == ".git" ||
                    Key(part) == ".bootstrapforge") return false;
            return name.find("//") == name.npos;
        }
        std::string Fingerprint(std::string_view bytes)
        {
            ProfileScope profile(ProfileStage::Hashing, bytes.size());
            const Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
            return hasher.Compute(std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
        }
        bool SafeName(std::string_view name)
        {
            return !name.empty() && name.size() <= 160 &&
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == name.npos &&
                name.front() != '-';
        }
        bool SourceExtension(const Path& path)
        {
            const auto ext = Key(path.extension());
            return ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".c";
        }
        bool Under(const std::string& parent, const std::string& child)
        {
            return child.starts_with(parent + "/");
        }
        bool Utility(std::string_view type)
        {
            return type == "UTILITY" || type == "INTERFACE_LIBRARY";
        }
        bool KnownTargetType(std::string_view type)
        {
            return type == "EXECUTABLE" || type == "STATIC_LIBRARY" ||
                type == "SHARED_LIBRARY" || type == "MODULE_LIBRARY" ||
                type == "OBJECT_LIBRARY" || type == "INTERFACE_LIBRARY" || type == "UTILITY";
        }
        struct Target
        {
            std::string Name, Type;
            std::set<std::string> Sources, Dependencies;
        };
        struct Test
        {
            std::string Name;
            std::set<std::string> Targets, Depends;
            bool RunSerial = false;
        };
        struct EvidenceReader
        {
            const Path& Workspace;
            std::size_t Limit;
            std::size_t Charged = 0, Files = 0;
            std::map<std::string, std::string> Identities;
            std::string Identity() const
            {
                // Canonical sorted path/hash pairs, serialized as JSON to
                // avoid ambiguous delimiters. Not a trust or freshness proof.
                return Fingerprint(Json(Identities).dump());
            }
            Json Read(std::string_view relative)
            {
                Require(SafeRelative(relative), "unsafe_evidence_path");
                Require(Files < 256 && Charged < Limit, "evidence_budget");
                const auto cap = std::min<std::size_t>(4u * 1024u * 1024u, Limit - Charged);
                std::string bytes, detail;
                ++Files;
                if (!Infrastructure::Generation::ReadPinnedEditSource(
                    Workspace, FromUtf8(relative), cap, bytes, detail))
                {
                    Charged += cap;
                    throw Refusal{"evidence_unavailable"};
                }
                Charged += bytes.size();
                Require(Identities.emplace(Key(FromUtf8(relative)), Fingerprint(bytes)).second,
                    "duplicate_evidence_reference");
                std::vector<std::set<std::string>> keys;
                std::size_t events = 0;
                return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
                    Require(depth <= 32 && ++events <= 250000, "evidence_parse_limit");
                    if (event == Json::parse_event_t::object_start) keys.emplace_back();
                    else if (event == Json::parse_event_t::object_end) keys.pop_back();
                    else if (event == Json::parse_event_t::key)
                        Require(keys.back().insert(value.get<std::string>()).second, "duplicate_evidence_key");
                    return true;
                });
            }
        };
        std::string ReplyRelative(const Path& parent, const Json& leaf)
        {
            const auto name = leaf.get<std::string>();
            Require(SafeName(name) && name.ends_with(".json"), "unsafe_reply_reference");
            const auto utf = (parent / FromUtf8(name)).generic_u8string();
            return std::string(utf.begin(), utf.end());
        }
    }

    WorkspaceInspectionResult PlanIncrementalBuild(const WorkspaceInspectionRequest& request,
        const Path& workspace)
    {
        WorkspaceInspectionResult result;
        EvidenceReader reader{workspace, std::min<std::size_t>(request.MaxTotalBytes, 32u * 1024u * 1024u), 0, 0, {}};
        const auto fallback = [&](const char* reason) {
            result.Fields = {{"buildPlanFormat", "cmake-advisory-v1"},
                {"selection", "full"}, {"reason", reason}, {"advisoryOnly", true},
                {"requiresFullQualification", true}, {"evidenceTrusted", false},
                {"freshConfigurationRequired", true},
                {"evidenceFilesRead", reader.Files}, {"evidenceBytesCharged", reader.Charged}};
            result.ObservedReadBytes = reader.Charged;
            result.ObservationComplete = false;
            return result;
        };
        try
        {
            Require(request.BatchPaths.size() >= 1 && request.BatchPaths.size() <= 16,
                "invalid_changed_paths");
            std::set<std::string> changed;
            for (const auto& path : request.BatchPaths)
            {
                Require(SafeRelative(path) && SourceExtension(FromUtf8(path)),
                    "non_translation_unit_change");
                Require(changed.insert(Key(workspace / FromUtf8(path))).second,
                    "duplicate_changed_path");
            }
            Require(SafeRelative(request.BuildIndex) && SafeRelative(request.TestInventory) &&
                SafeName(request.BuildConfiguration), "invalid_evidence_selection");
            const auto reply = FromUtf8(request.BuildIndex).parent_path();
            const auto index = reader.Read(request.BuildIndex);
            std::string modelFile;
            Require(index.at("objects").is_array() && index.at("objects").size() <= 32,
                "unsupported_index");
            for (const auto& object : index.at("objects"))
                if (object.at("kind") == "codemodel" && object.at("version").at("major") == 2)
                {
                    Require(modelFile.empty(), "ambiguous_codemodel");
                    modelFile = ReplyRelative(reply, object.at("jsonFile"));
                }
            Require(!modelFile.empty(), "missing_codemodel");
            const auto model = reader.Read(modelFile);
            Require(model.at("kind") == "codemodel" && model.at("version").at("major") == 2,
                "unsupported_codemodel");
            const auto sourceRoot = Key(FromUtf8(model.at("paths").at("source").get<std::string>()));
            const auto buildRoot = FromUtf8(model.at("paths").at("build").get<std::string>());
            Require(sourceRoot == Key(workspace) && buildRoot.is_absolute() &&
                Under(sourceRoot, Key(buildRoot)) &&
                Key(workspace / reply) == Key(buildRoot / ".cmake/api/v1/reply"),
                "codemodel_workspace_mismatch");
            const Json* config = nullptr;
            for (const auto& candidate : model.at("configurations"))
                if (candidate.at("name") == request.BuildConfiguration)
                {
                    Require(!config, "ambiguous_configuration");
                    config = &candidate;
                }
            Require(config && config->at("targets").is_array() &&
                config->at("targets").size() <= 200, "configuration_unavailable");
            std::map<std::string, Target> targets;
            std::map<std::string, std::string> artifactOwners;
            std::size_t externalExecutableArtifacts = 0;
            std::set<std::string> names;
            for (const auto& reference : config->at("targets"))
            {
                const auto object = reader.Read(ReplyRelative(reply, reference.at("jsonFile")));
                const auto id = reference.at("id").get<std::string>();
                Target target{object.at("name").get<std::string>(), object.at("type").get<std::string>(), {}, {}};
                Require(id.size() <= 512 && object.at("id") == id &&
                    object.at("name") == reference.at("name") && SafeName(target.Name) &&
                    !id.empty() && KnownTargetType(target.Type),
                    "invalid_target");
                if (!Utility(target.Type))
                    Require(names.insert(target.Name).second, "ambiguous_target_name");
                for (const auto& dep : object.value("dependencies", Json::array()))
                    target.Dependencies.insert(dep.at("id").get<std::string>());
                for (const auto& source : object.value("sources", Json::array()))
                {
                    if (!source.contains("compileGroupIndex") || source.value("isGenerated", false)) continue;
                    const auto path = FromUtf8(source.at("path").get<std::string>());
                    target.Sources.insert(Key(path.is_absolute() ? path : workspace / path));
                }
                if (target.Type == "EXECUTABLE")
                    for (const auto& artifact : object.value("artifacts", Json::array()))
                    {
                        const auto path = FromUtf8(artifact.at("path").get<std::string>());
                        if (Key(path.extension()) != ".exe") continue;
                        const auto key = Key(path.is_absolute() ? path : buildRoot / path);
                        // Deployed products (e.g. the root launcher) may
                        // legitimately live elsewhere. Retain their target
                        // edges but never map outside-build test commands.
                        if (!Under(Key(buildRoot), key))
                        {
                            ++externalExecutableArtifacts;
                            continue;
                        }
                        Require(artifactOwners.emplace(key, id).second, "ambiguous_executable");
                    }
                Require(targets.emplace(id, std::move(target)).second, "duplicate_target");
            }
            for (const auto& [id, target] : targets)
                for (const auto& dep : target.Dependencies)
                    Require(targets.contains(dep), "missing_dependency");
            std::set<std::string> affected, owned;
            Json sourceOwners = Json::array();
            std::deque<std::string> pending;
            for (const auto& relative : request.BatchPaths)
            {
                const auto source = Key(workspace / FromUtf8(relative));
                std::set<std::string> owners;
                for (const auto& [id, target] : targets)
                    if (target.Sources.contains(source) && !Utility(target.Type))
                    {
                        if (affected.insert(id).second) pending.push_back(id);
                        owned.insert(source);
                        owners.insert(target.Name);
                    }
                sourceOwners.push_back({{"path", relative}, {"targets", owners}});
            }
            Require(owned == changed, "unmapped_source");
            const auto directOwners = affected;
            // Traverse bounded reverse adjacency once. Utility targets
            // remain excluded, but interface targets propagate effects.
            std::map<std::string, std::vector<std::string>> reverse;
            for (const auto& [id, target] : targets)
                if (target.Type != "UTILITY")
                    for (const auto& dependency : target.Dependencies)
                        reverse[dependency].push_back(id);
            while (!pending.empty())
            {
                const auto current = std::move(pending.front()); pending.pop_front();
                for (const auto& dependent : reverse[current])
                    if (affected.insert(dependent).second) pending.push_back(dependent);
            }
            std::set<std::string> affectedProducts;
            Json affectedEvidence = Json::array();
            for (const auto& id : affected)
            {
                const auto& target = targets.at(id);
                std::set<std::string> causes;
                for (const auto& dep : target.Dependencies)
                    if (affected.contains(dep)) causes.insert(targets.at(dep).Name);
                affectedEvidence.push_back({{"target", target.Name},
                    {"directSourceOwner", directOwners.contains(id)}, {"affectedDependencies", causes}});
                if (!Utility(target.Type)) affectedProducts.insert(target.Name);
            }
            const auto inventory = reader.Read(request.TestInventory);
            Require(inventory.at("kind") == "ctestInfo" && inventory.at("version").at("major") == 1 &&
                inventory.at("tests").is_array() && !inventory.at("tests").empty() &&
                inventory.at("tests").size() <= 1000, "unsupported_test_inventory");
            std::vector<Test> tests;
            std::set<std::string> testNames;
            for (const auto& item : inventory.at("tests"))
            {
                Test test{item.at("name").get<std::string>(), {}, {}};
                std::set<std::string> propertyNames;
                Require(SafeName(test.Name) && testNames.insert(test.Name).second, "invalid_test_name");
                const auto& command = item.at("command");
                Require(command.is_array() && !command.empty() && command.size() <= 64,
                    "unmapped_test_command");
                for (const auto& property : item.value("properties", Json::array()))
                {
                    const auto name = property.at("name").get<std::string>();
                    Require(propertyNames.insert(name).second, "duplicate_test_property");
                    // CTest DEPENDS is ordering evidence, not a fixture
                    // setup guarantee. Other execution semantics fall back.
                    Require(name == "WORKING_DIRECTORY" || name == "TIMEOUT" ||
                        name == "LABELS" || name == "PROCESSORS" || name == "DEPENDS" ||
                        name == "RUN_SERIAL",
                        "unsupported_test_property");
                    if (name == "RUN_SERIAL")
                    {
                        Require(property.at("value").is_boolean(), "invalid_run_serial");
                        test.RunSerial = property.at("value").get<bool>();
                    }
                    if (name == "DEPENDS")
                    {
                        const auto& values = property.at("value");
                        Require(values.is_array() && values.size() <= 64, "unsupported_test_dependency");
                        for (const auto& value : values)
                        {
                            const auto dependency = value.get<std::string>();
                            Require(SafeName(dependency) && dependency != test.Name &&
                                test.Depends.insert(dependency).second, "invalid_test_dependency");
                        }
                    }
                    if (name == "WORKING_DIRECTORY")
                        Require(Under(Key(buildRoot), Key(FromUtf8(property.at("value").get<std::string>()))) ||
                            Key(buildRoot) == Key(FromUtf8(property.at("value").get<std::string>())),
                            "test_configuration_mismatch");
                }
                const auto executable = Key(FromUtf8(command[0].get<std::string>()));
                const auto direct = artifactOwners.find(executable);
                if (direct != artifactOwners.end())
                {
                    Require(command.size() == 1, "unsupported_test_argument");
                    test.Targets.insert(direct->second);
                }
                else
                {
                    Require(Key(FromUtf8(command[0].get<std::string>()).filename()) == "cmake.exe",
                        "unmapped_test_command");
                    bool script = false;
                    std::set<std::string> definitions;
                    for (std::size_t i = 1; i < command.size(); ++i)
                    {
                        const auto arg = command[i].get<std::string>();
                        if (arg == "-P")
                        {
                            Require(i + 2 == command.size(), "unsupported_test_script");
                            const auto path = Key(FromUtf8(command[++i].get<std::string>()));
                            Require(Under(sourceRoot, path) && path.ends_with(".cmake"),
                                "unsupported_test_script");
                            script = true;
                        }
                        else
                        {
                            Require(arg.starts_with("-D"), "unsupported_test_argument");
                            const auto eq = arg.find('=');
                            Require(eq != arg.npos, "unsupported_test_argument");
                            const auto name = arg.substr(2, eq-2);
                            Require(SafeName(name) && definitions.insert(name).second,
                                "duplicate_or_invalid_test_definition");
                            const auto rawValue = arg.substr(eq+1);
                            if (name == "CONFIGURATION")
                            {
                                Require(rawValue == request.BuildConfiguration, "test_configuration_mismatch");
                                continue;
                            }
                            const auto value = Key(FromUtf8(rawValue));
                            const auto owner = artifactOwners.find(value);
                            if (name == "TEST_ROOT")
                                Require(Under(Key(buildRoot), value), "unmapped_test_argument");
                            else if (owner != artifactOwners.end()) test.Targets.insert(owner->second);
                            else throw Refusal{"unmapped_test_argument"};
                        }
                    }
                    Require(script, "unsupported_test_script");
                }
                Require(!test.Targets.empty(), "unmapped_test_command");
                tests.push_back(std::move(test));
            }
            std::map<std::string, std::set<std::string>> testNeighbors, testDependents;
            std::map<std::string, std::size_t> indegree;
            std::size_t dependencyEdges = 0;
            for (const auto& test : tests)
            {
                indegree[test.Name] = test.Depends.size();
                for (const auto& dep : test.Depends)
                {
                    Require(testNames.contains(dep), "missing_test_dependency");
                    ++dependencyEdges;
                    testNeighbors[test.Name].insert(dep);
                    testNeighbors[dep].insert(test.Name);
                    testDependents[dep].insert(test.Name);
                }
            }
            // Reject cyclic ordering evidence before recommending anything.
            std::deque<std::string> ready;
            for (const auto& [name, count] : indegree)
                if (!count) ready.push_back(name);
            std::size_t visited = 0;
            while (!ready.empty())
            {
                auto name = std::move(ready.front()); ready.pop_front();
                ++visited;
                for (const auto& dependent : testDependents[name])
                    if (--indegree[dependent] == 0) ready.push_back(dependent);
            }
            Require(visited == tests.size(), "cyclic_test_dependencies");

            std::set<std::string> selectedTests, buildTargets, testBuildTargets;
            std::map<std::string, std::set<std::string>> directTestCauses;
            for (const auto& test : tests)
                for (const auto& id : test.Targets)
                    if (affected.contains(id))
                    {
                        directTestCauses[test.Name].insert(targets.at(id).Name);
                        if (selectedTests.insert(test.Name).second) pending.push_back(test.Name);
                    }
            Require(!selectedTests.empty(), "no_affected_tests");
            const auto directTestCount = selectedTests.size();
            // Include both prerequisites and dependents of selected tests.
            // This conservative connected closure retains explicit ordering
            // relationships without pretending to discover runtime inputs.
            while (!pending.empty())
            {
                auto name = std::move(pending.front()); pending.pop_front();
                for (const auto& related : testNeighbors[name])
                    if (selectedTests.insert(related).second) pending.push_back(related);
            }
            Json testEvidence = Json::array();
            std::set<std::string> serialTests;
            for (const auto& test : tests)
                if (selectedTests.contains(test.Name))
                {
                    if (test.RunSerial) serialTests.insert(test.Name);
                    std::set<std::string> mapped, related;
                    for (const auto& id : test.Targets)
                    {
                        const auto& name = targets.at(id).Name;
                        mapped.insert(name);
                        buildTargets.insert(name);
                        testBuildTargets.insert(name);
                    }
                    for (const auto& name : testNeighbors[test.Name])
                        if (selectedTests.contains(name)) related.insert(name);
                    testEvidence.push_back({{"test", test.Name}, {"mappedTargets", mapped},
                        {"directAffectedTargets", directTestCauses[test.Name]},
                        {"orderingRelatedTests", related}});
                }
            buildTargets.insert(affectedProducts.begin(), affectedProducts.end());
            result.Fields = {{"buildPlanFormat", "cmake-advisory-v1"},
                {"selection", "focused"}, {"configuration", request.BuildConfiguration},
                {"advisoryOnly", true}, {"requiresFullQualification", true},
                {"evidenceTrusted", false}, {"freshConfigurationRequired", true},
                {"changedPaths", request.BatchPaths}, {"buildTargets", buildTargets},
                {"testBuildTargets", testBuildTargets}, {"tests", selectedTests},
                {"registeredTestCount", tests.size()}, {"directlyAffectedTestCount", directTestCount},
                {"orderingExpandedTestCount", selectedTests.size() - directTestCount},
                {"testDependencyEdges", dependencyEdges},
                {"selectedRunSerialTests", serialTests},
                {"externalExecutableArtifactsExcluded", externalExecutableArtifacts},
                {"selectionEvidence", {{"sourceOwners", sourceOwners},
                    {"affectedTargets", affectedEvidence}, {"selectedTests", testEvidence}}},
                {"evidenceIdentityFormat", "sorted-relative-path-blake3-v1"},
                {"evidenceBlake3", reader.Identity()},
                {"evidenceFilesRead", reader.Files}, {"evidenceBytesCharged", reader.Charged}};
            if (result.Fields.dump().size() + 1536 > request.MaxOutputBytes)
                return fallback("output_budget");
            result.ObservationComplete = true;
            result.ObservedReadBytes = reader.Charged;
            return result;
        }
        catch (const Refusal& refusal) { return fallback(refusal.Reason); }
        catch (...) { return fallback("invalid_evidence"); }
    }
}
