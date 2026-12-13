#include <BootstrapForge/CLI/AgentProtectedHostConfiguration.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <set>
#include <span>
#include <utility>

namespace BootstrapForge::CLI
{
#ifdef _WIN32
    namespace
    {
        using Json = nlohmann::json;
        using Status = ProtectedHostConfigurationStatus;
        using Identity = Infrastructure::Generation::PinnedEditDirectories;
        struct Refusal { Status Value; };
        void Require(bool ok, Status status = Status::InvalidConfiguration)
        {
            if (!ok) throw Refusal{status};
        }
        void Keys(const Json& j, std::initializer_list<std::string_view> keys)
        {
            Require(j.is_object() && j.size() == keys.size(), Status::InvalidMessage);
            for (const auto key : keys)
                Require(j.contains(std::string(key)), Status::InvalidMessage);
        }
        bool Hex(std::string_view value)
        {
            return value.size() == 64 && value.find_first_not_of('0') != value.npos &&
                value.find_first_not_of("0123456789abcdef") == value.npos;
        }
        std::string Identifier(const Json& j)
        {
            auto value = j.get<std::string>();
            Require(!value.empty() && value.size() <= 64 &&
                value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == value.npos);
            return value;
        }
        std::filesystem::path LocalPath(const Json& j)
        {
            const auto value = j.get<std::string>();
            // Deliberately narrow local drive path syntax. No UNC, device,
            // relative, alias, ADS, Unicode or normalization fallback.
            Require(value.size() > 3 && value.size() <= 1024 &&
                value[0] >= 'A' && value[0] <= 'Z' && value[1] == ':' && value[2] == '/' &&
                value.back() != '/');
            for (std::size_t i = 3; i < value.size();)
            {
                const auto end = value.find('/', i);
                const auto component = std::string_view(value).substr(i,
                    end == value.npos ? value.size() - i : end - i);
                Require(!component.empty() && component.size() <= 255 && component.front() != ' ' &&
                    component.back() != ' ' && component.back() != '.' &&
                    component.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.- ") == component.npos);
                auto stem = std::string(component.substr(0, component.find('.')));
                std::transform(stem.begin(), stem.end(), stem.begin(),
                    [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; });
                // A space before an extension can still alias a DOS device.
                while (!stem.empty() && stem.back() == ' ') stem.pop_back();
                Require(stem != "con" && stem != "prn" && stem != "aux" && stem != "nul" &&
                    !(stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) &&
                        stem[3] >= '0' && stem[3] <= '9'));
                if (end == value.npos) break;
                i = end + 1;
            }
            auto path = std::filesystem::path(value).make_preferred();
            Require(path.is_absolute() && path.lexically_normal() == path);
            return path;
        }
        // A conservative lexical filter, not a replacement for native
        // same-volume, pinned physical strict-descendant qualification.
        bool StrictDescendant(const std::filesystem::path& root, const std::filesystem::path& child)
        {
            const auto fold = [](const std::filesystem::path& p) {
                auto value = p.generic_string();
                std::transform(value.begin(), value.end(), value.begin(),
                    [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; });
                return value;
            };
            return fold(child).starts_with(fold(root) + "/");
        }
        Identity DecodeIdentity(const Json& j)
        {
            Keys(j, {"workspaceBlake3", "directoryBlake3"});
            Identity result{j.at("workspaceBlake3").get<std::string>(),
                j.at("directoryBlake3").get<std::string>()};
            Require(Hex(result.WorkspaceIdentityBlake3) && Hex(result.JournalDirectoryIdentityBlake3));
            return result;
        }
        std::wstring SidText(const Json& j)
        {
            const auto value = j.get<std::string>();
            // Native QualifyAgentProtectedHost owns canonical SID validation.
            Require(value.size() > 2 && value.size() <= 184 && value.starts_with("S-") &&
                value.substr(2).find_first_not_of("0123456789-") == value.npos);
            return std::wstring(value.begin(), value.end());
        }
    }
#endif

    ProtectedHostConfigurationDecodeResult DecodeProtectedHostConfiguration(
        std::string_view bytes, std::string_view expectedBlake3)
    {
        using Status = ProtectedHostConfigurationStatus;
#ifndef _WIN32
        static_cast<void>(bytes);
        static_cast<void>(expectedBlake3);
        return {Status::UnsupportedPlatform, {}};
#else
        if (bytes.size() > MaximumProtectedHostConfigurationBytes)
            return {Status::LimitExceeded, {}};
        if (bytes.empty() || bytes.starts_with("\xef\xbb\xbf") || bytes.find('\0') != bytes.npos)
            return {Status::InvalidMessage, {}};
        try
        {
            Require(Hex(expectedBlake3), Status::FingerprintMismatch);
            const auto digest = Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
                std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
            Require(digest == expectedBlake3, Status::FingerprintMismatch);
            std::vector<std::set<std::string>> objects;
            std::size_t events = 0;
            const auto root = Json::parse(bytes.begin(), bytes.end(),
                [&](int depth, Json::parse_event_t event, Json& value) {
                    Require(depth <= 8 && ++events <= 8192, Status::LimitExceeded);
                    if (event == Json::parse_event_t::object_start) objects.emplace_back();
                    else if (event == Json::parse_event_t::object_end) objects.pop_back();
                    else if (event == Json::parse_event_t::key)
                        Require(objects.back().insert(value.get<std::string>()).second, Status::InvalidMessage);
                    return true;
                });
            Keys(root, {"schemaVersion", "ledger", "peers", "workspaces"});
            Require(root.at("schemaVersion").is_number_integer() && root.at("schemaVersion") == 1,
                Status::UnsupportedSchema);
            AgentProtectedHostConfiguration config;
            const auto& ledger = root.at("ledger");
            Keys(ledger, {"root", "recordsDirectory", "identity"});
            config.Ledger = {LocalPath(ledger.at("root")), LocalPath(ledger.at("recordsDirectory")),
                DecodeIdentity(ledger.at("identity")), true};
            Require(StrictDescendant(config.Ledger.Root, config.Ledger.RecordsDirectory));
            const auto& peers = root.at("peers");
            const auto& workspaces = root.at("workspaces");
            Require(peers.is_array() && workspaces.is_array(), Status::InvalidMessage);
            Require(peers.size() <= 16 && workspaces.size() <= 64, Status::LimitExceeded);
            Require(!peers.empty() && !workspaces.empty());
            std::set<std::string> principals, pipes, registered;
            std::set<std::wstring> sids;
            for (const auto& peer : peers)
            {
                Keys(peer, {"principal", "pipeSuffix", "accountSid"});
                AgentLocalPipeBinding entry{Identifier(peer.at("pipeSuffix")),
                    SidText(peer.at("accountSid")), Identifier(peer.at("principal"))};
                Require(principals.insert(entry.Principal).second &&
                    pipes.insert(entry.PipeSuffix).second && sids.insert(entry.AllowedUserSid).second);
                config.Peers.push_back(std::move(entry));
            }
            std::set<std::pair<std::string, std::string>> aliases;
            for (const auto& workspace : workspaces)
            {
                Keys(workspace, {"alias", "principal", "workspace", "journalDirectory", "identity"});
                AgentWorkspaceBinding entry{Identifier(workspace.at("alias")),
                    Identifier(workspace.at("principal")), LocalPath(workspace.at("workspace")),
                    LocalPath(workspace.at("journalDirectory")), DecodeIdentity(workspace.at("identity"))};
                Require(principals.contains(entry.Principal) &&
                    aliases.emplace(entry.Principal, entry.Alias).second &&
                    StrictDescendant(entry.Workspace, entry.JournalDirectory));
                registered.insert(entry.Principal);
                config.Workspaces.push_back(std::move(entry));
            }
            Require(registered == principals);
            return {Status::Ready, std::move(config)};
        }
        catch (const Refusal& e) { return {e.Value, {}}; }
        catch (...) { return {Status::InvalidMessage, {}}; }
#endif
    }
}
