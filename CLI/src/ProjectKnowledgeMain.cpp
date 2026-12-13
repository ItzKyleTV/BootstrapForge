#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace
{
    using Json = nlohmann::json;
    using Path = std::filesystem::path;
    namespace Gen = BootstrapForge::Infrastructure::Generation;
    constexpr std::size_t ManifestCap = 256*1024, FileCap = 2*1024*1024,
        ReadCap = 8*1024*1024, RecordCap = 64, ReferenceCap = 64;
    struct Invalid { const char* Reason; };
    void Require(bool ok, const char* reason) { if (!ok) throw Invalid{reason}; }
    std::string Digest(std::string_view bytes)
    {
        const BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(bytes.data(), bytes.size()))).ToHex();
    }
    std::string Lower(std::string value)
    {
        for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        return value;
    }
    bool Identifier(std::string_view value)
    {
        return !value.empty() && value.size() <= 80 &&
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_.") == value.npos &&
            value.front() != '.' && value.front() != '-';
    }
    bool SafePath(std::string_view value)
    {
        if (value.empty() || value.size() > 512 || value.front() == '/' || value.back() == '/' ||
            value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /") != value.npos)
            return false;
        for (std::size_t start = 0; start < value.size();)
        {
            const auto end = value.find('/', start);
            const auto part = value.substr(start, end == value.npos ? value.size()-start : end-start);
            const auto key = Lower(std::string(part));
            if (part.empty() || part.front() == ' ' || part.back() == ' ' || part.back() == '.' ||
                key == ".git" || key == ".bootstrapforge") return false;
            if (end == value.npos) break;
            start = end+1;
        }
        return true;
    }
    bool HexDigest(std::string_view value)
    {
        return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == value.npos;
    }
    bool Date(std::string_view value)
    {
        if (value.size() != 10 || value[4] != '-' || value[7] != '-') return false;
        for (std::size_t i = 0; i < value.size(); ++i)
            if (i != 4 && i != 7 && (value[i] < '0' || value[i] > '9')) return false;
        const auto number = [&](std::size_t start, std::size_t count) {
            unsigned n = 0; while (count--) n = n*10 + static_cast<unsigned>(value[start++]-'0');
            return n;
        };
        return std::chrono::year_month_day{std::chrono::year(static_cast<int>(number(0,4))),
            std::chrono::month(number(5,2)), std::chrono::day(number(8,2))}.ok() && number(0,4) > 0;
    }
    void Keys(const Json& object, std::initializer_list<std::string_view> allowed)
    {
        Require(object.is_object() && object.size() == allowed.size(), "record_shape");
        for (const auto& field : object.items())
            Require(std::find(allowed.begin(), allowed.end(), field.key()) != allowed.end(), "unknown_field");
    }
    std::string Text(const Json& value, std::size_t maximum)
    {
        const auto text = value.get<std::string>();
        Require(!text.empty() && text.size() <= maximum &&
            std::none_of(text.begin(), text.end(), [](unsigned char c) {return c < 32 || c == 127;}),
            "invalid_text");
        return text;
    }
    Json ParseWire(std::string_view bytes)
    {
        Require(!bytes.empty() && bytes.size() <= ManifestCap && !bytes.starts_with("\xef\xbb\xbf") &&
            bytes.find('\0') == bytes.npos, "manifest_encoding_or_size");
        std::vector<std::set<std::string>> keys;
        std::size_t events = 0;
        auto manifest = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
            Require(depth <= 8 && ++events <= 12000, "manifest_parse_bound");
            if (event == Json::parse_event_t::object_start) keys.emplace_back();
            else if (event == Json::parse_event_t::object_end) keys.pop_back();
            else if (event == Json::parse_event_t::key)
                Require(keys.back().insert(value.get<std::string>()).second, "duplicate_key");
            return true;
        });
        return manifest;
    }
    Json Parse(std::string_view bytes)
    {
        const auto manifest = ParseWire(bytes);
        Keys(manifest, {"schemaVersion", "project", "revision", "records"});
        Require(manifest.at("schemaVersion").is_number_unsigned() && manifest.at("schemaVersion") == 1,
            "unsupported_schema");
        Require(Identifier(Text(manifest.at("project"),80)) && manifest.at("revision").is_number_unsigned() &&
            manifest.at("revision").get<std::uint64_t>() > 0, "project_or_revision");
        const auto& records = manifest.at("records");
        Require(records.is_array() && !records.empty() && records.size() <= RecordCap, "record_count");
        std::set<std::string> ids, superseded;
        std::map<std::string,std::pair<std::string,std::string>> previous;
        std::map<std::string,std::string> paths;
        for (const auto& record : records)
        {
            if (record.contains("supersedes"))
                Keys(record, {"id", "kind", "statement", "origin", "recordedDate", "evidence", "supersedes"});
            else Keys(record, {"id", "kind", "statement", "origin", "recordedDate", "evidence"});
            const auto id = Text(record.at("id"),80);
            const auto kind = Text(record.at("kind"),32);
            const auto origin = Text(record.at("origin"),32);
            Require(Identifier(id) && ids.insert(id).second, "invalid_or_duplicate_id");
            Require(kind == "architecture" || kind == "convention" || kind == "decision" ||
                kind == "observation" || kind == "blocker" || kind == "next_task", "invalid_kind");
            Require(origin == "documented" || origin == "agent_observed", "invalid_origin");
            const auto date = Text(record.at("recordedDate"),10);
            Require(Date(date), "invalid_date");
            if (record.contains("supersedes"))
            {
                const auto prior = Text(record.at("supersedes"),80);
                const auto it = previous.find(prior);
                Require(manifest.at("revision") != 1 && it != previous.end() &&
                    it->second.first == kind && date >= it->second.second &&
                    superseded.insert(prior).second, "invalid_supersession");
            }
            previous.emplace(id,std::pair{kind,date});
            static_cast<void>(Text(record.at("statement"),2048));
            const auto& evidence = record.at("evidence");
            Require(evidence.is_array() && evidence.size() <= 4, "evidence_count");
            std::set<std::string> local;
            for (const auto& ref : evidence)
            {
                Keys(ref, {"path","blake3"});
                const auto path = Text(ref.at("path"),512);
                const auto digest = Text(ref.at("blake3"),64);
                Require(SafePath(path) && Lower(path) != "docs/agentknowledge.json" &&
                    HexDigest(digest), "invalid_evidence_reference");
                const auto key = Lower(path);
                Require(local.insert(key).second, "duplicate_record_reference");
                const auto [it, inserted] = paths.emplace(key,path);
                Require((inserted || it->second == path) && paths.size() <= ReferenceCap, "reference_alias_or_limit");
            }
        }
        return manifest;
    }
    Json Inspect(const Path& workspace, bool& allMatched)
    {
        std::string raw, detail;
        Require(Gen::ReadPinnedEditSource(workspace, Path(L"docs/AgentKnowledge.json"),
            ManifestCap, raw, detail), "manifest_unavailable");
        const auto manifest = Parse(raw);
        const auto manifestDigest = Digest(raw);
        std::map<std::string,Json> observations;
        std::size_t charged = 0, attempted = 0;
        Json rows = Json::array();
        std::set<std::string> superseded;
        for (const auto& record : manifest.at("records"))
            if (record.contains("supersedes"))
                superseded.insert(record.at("supersedes").get<std::string>());
        Json counts{{"matched",0},{"changed",0},{"unavailable",0},{"unreferenced",0}};
        for (const auto& record : manifest.at("records"))
        {
            Json refs = Json::array();
            bool changed = false, unavailable = false;
            for (const auto& ref : record.at("evidence"))
            {
                const auto path = ref.at("path").get<std::string>();
                auto it = observations.find(path);
                if (it == observations.end())
                {
                    Json observation{{"currentBlake3",nullptr},{"reason","read_budget"}};
                    const auto cap = std::min(FileCap, ReadCap-charged);
                    if (cap)
                    {
                        ++attempted;
                        std::string bytes, ignored;
                        if (Gen::ReadPinnedEditSource(workspace, Path(path), cap, bytes, ignored))
                        {
                            charged += bytes.size();
                            observation = {{"currentBlake3",Digest(bytes)},{"reason",nullptr}};
                        }
                        else { charged += cap; observation["reason"] = "evidence_unavailable"; }
                    }
                    it = observations.emplace(path,std::move(observation)).first;
                }
                auto row = ref;
                row["currentBlake3"] = it->second.at("currentBlake3");
                row["reason"] = it->second.at("reason");
                if (row.at("currentBlake3").is_null()) { row["state"] = "unavailable"; unavailable = true; }
                else if (row.at("currentBlake3") != row.at("blake3")) { row["state"] = "changed"; changed = true; }
                else row["state"] = "matched";
                refs.push_back(std::move(row));
            }
            const auto state = refs.empty() ? "unreferenced" : changed ? "changed" :
                unavailable ? "unavailable" : "matched";
            counts[state] = counts[state].get<std::size_t>()+1;
            auto row = record;
            row["evidence"] = std::move(refs);
            row["evidenceState"] = state;
            row["recordState"] = superseded.contains(record.at("id").get<std::string>()) ?
                "superseded" : "active";
            rows.push_back(std::move(row));
        }
        allMatched = counts["matched"] == rows.size();
        return {{"knowledgeFormat","project-knowledge-report-v1"},{"status","valid"},
            {"exitCode",allMatched?0:8},{"project",manifest.at("project")},{"revision",manifest.at("revision")},
            {"manifestBlake3",manifestDigest},{"manifestBytes",raw.size()},
            {"claimTruthVerified",false},{"originAuthenticated",false},{"atomicSnapshot",false},
            {"requiresFreshVerification",true},{"approvalAuthority",false},
            {"evidenceFilesAttempted",attempted},{"evidenceBytesCharged",charged},
            {"counts",counts},{"activeRecords",rows.size()-superseded.size()},
            {"supersededRecords",superseded.size()},{"records",std::move(rows)}};
    }
    Json PrepareRevision(const Path& workspace, const Json& request)
    {
        Keys(request, {"schemaVersion","expectedManifestBlake3","additions"});
        Require(request.at("schemaVersion").is_number_unsigned() &&
            request.at("schemaVersion") == 1, "unsupported_update_schema");
        const auto expected = Text(request.at("expectedManifestBlake3"),64);
        Require(HexDigest(expected), "invalid_expected_identity");
        const auto& additions = request.at("additions");
        Require(additions.is_array() && !additions.empty() && additions.size() <= 8, "addition_count");
        std::string raw, detail;
        Require(Gen::ReadPinnedEditSource(workspace, Path(L"docs/AgentKnowledge.json"),
            ManifestCap, raw, detail), "manifest_unavailable");
        const auto current = Digest(raw);
        Require(current == expected, "manifest_identity_mismatch");
        auto candidate = Parse(raw);
        const auto revision = candidate.at("revision").get<std::uint64_t>();
        Require(revision < std::numeric_limits<std::uint64_t>::max(), "revision_exhausted");
        const auto oldCount = candidate.at("records").size();
        candidate["revision"] = revision + 1;
        for (const auto& record : additions) candidate["records"].push_back(record);
        // Validate the complete successor, including preserved prefix,
        // unique IDs and single forward-only supersession chains.
        const auto proposed = candidate.dump(2) + "\n";
        static_cast<void>(Parse(proposed));
        std::map<std::string,std::string> observed;
        std::size_t charged = 0;
        for (const auto& record : additions)
        {
            const auto& evidence = record.at("evidence");
            Require(!evidence.empty(), "new_evidence_required");
            for (const auto& ref : evidence)
            {
                const auto path = ref.at("path").get<std::string>();
                auto it = observed.find(path);
                if (it == observed.end())
                {
                    const auto cap = std::min(FileCap, ReadCap-charged);
                    Require(cap != 0, "evidence_budget");
                    std::string bytes;
                    Require(Gen::ReadPinnedEditSource(workspace, Path(path),cap,bytes,detail),
                        "new_evidence_unavailable");
                    charged += bytes.size();
                    it = observed.emplace(path,Digest(bytes)).first;
                }
                Require(it->second == ref.at("blake3").get<std::string>(), "new_evidence_changed");
            }
        }
        // Raw literal delimiters are not escaped. Refuse ambiguous inputs
        // rather than synthesizing a different DSL interpretation.
        Require(raw.find("\"\"\"") == raw.npos && proposed.find("\"\"\"") == proposed.npos &&
            !raw.ends_with('"') && !proposed.ends_with('"'), "unsafe_proposal_literal");
        const auto proposal = "generate {\n    edit file(\"docs/AgentKnowledge.json\") expect blake3 = \"" +
            current + "\" {\n        replace = \"\"\"" + raw + "\"\"\" with = \"\"\"" +
            proposed + "\"\"\"\n    }\n}\n";
        return {{"knowledgeFormat","project-knowledge-transition-v1"},{"status","prepared"},
            {"exitCode",0},{"previousRevision",revision},{"proposedRevision",revision+1},
            {"originalBlake3",current},{"proposedBlake3",Digest(proposed)},
            {"proposalBlake3",Digest(proposal)},{"proposal",proposal},
            {"preservedRecords",oldCount},{"addedRecords",additions.size()},
            {"newEvidenceFiles",observed.size()},{"newEvidenceBytes",charged},
            {"workspaceChanged",false},{"approvalAuthority",false},
            {"requiresFreshGuardedReview",true},{"claimTruthVerified",false},{"atomicSnapshot",false}};
    }
    int Emit(Json report)
    {
        const auto code = report.at("exitCode").get<int>();
        const auto raw = report.dump(-1,' ',false,Json::error_handler_t::replace);
        if (raw.size() > 1024*1024)
        {
            std::cout << "{\"knowledgeFormat\":\"project-knowledge-report-v1\",\"status\":\"failed\","
                "\"exitCode\":7,\"reason\":\"output_bound\",\"approvalAuthority\":false}\n";
            return 7;
        }
        std::cout << raw << '\n';
        std::cout.flush();
        return std::cout ? code : 7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if (_setmode(_fileno(stdout),_O_BINARY) == -1) return 7;
    try
    {
        const bool prepare = argc == 4 && std::wstring_view(argv[3]) == L"--prepare-update";
        Require((argc == 3 || prepare) && std::wstring_view(argv[1]) == L"--workspace",
            "expected_workspace_argument");
        const Path workspace(argv[2]);
        Require(workspace.is_absolute(),"absolute_workspace_required");
        Json request, report;
        if (prepare)
        {
            Require(_setmode(_fileno(stdin),_O_BINARY) != -1,"stdin_binary_mode");
            std::string bytes(ManifestCap+1,'\0');
            std::cin.read(bytes.data(),static_cast<std::streamsize>(bytes.size()));
            bytes.resize(static_cast<std::size_t>(std::cin.gcount()));
            Require(!std::cin.bad(),"input_unavailable");
            request = ParseWire(bytes);
        }
        bool allMatched = false;
        Require(Gen::WithPinnedInspectionWorkspace(workspace,[&] {
            report = prepare ? PrepareRevision(workspace,request) : Inspect(workspace,allMatched);
            return true;
        }),"workspace_unavailable");
        return Emit(std::move(report));
    }
    catch (const Invalid& error)
    { return Emit({{"knowledgeFormat","project-knowledge-report-v1"},{"status","refused"},{"exitCode",2},{"reason",error.Reason},{"approvalAuthority",false}}); }
    catch (const Json::exception&)
    { return Emit({{"knowledgeFormat","project-knowledge-report-v1"},{"status","refused"},{"exitCode",2},{"reason","invalid_manifest_json"},{"approvalAuthority",false}}); }
    catch (...)
    { return Emit({{"knowledgeFormat","project-knowledge-report-v1"},{"status","failed"},{"exitCode",7},{"reason","knowledge_failure"},{"approvalAuthority",false}}); }
}
