#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace
{
    using Json = nlohmann::ordered_json;
    using Path = std::filesystem::path;
    namespace Gen = BootstrapForge::Infrastructure::Generation;
    constexpr std::size_t WireCap = 256*1024, TaskCap = 64, PathCap = 32,
        LogCap = 2*1024*1024, OutputCap = 1024*1024;
    struct Invalid { const char* Reason; };
    void Require(bool ok,const char* reason) { if (!ok) throw Invalid{reason}; }
    std::string Digest(std::string_view bytes)
    {
        const BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(bytes.data(),bytes.size()))).ToHex();
    }
    std::string Lower(std::string value)
    {
        for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        return value;
    }
    bool SafePath(std::string_view path)
    {
        if (path.empty() || path.size() > 512 || path.front() == '/' || path.back() == '/' ||
            path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /") != path.npos)
            return false;
        for (std::size_t i = 0; i < path.size();)
        {
            const auto end = path.find('/',i);
            const auto part = path.substr(i,end == path.npos ? path.size()-i : end-i);
            const auto key = Lower(std::string(part));
            const auto stem = key.substr(0,key.find('.'));
            if (part.empty() || part.front() == ' ' || part.back() == ' ' || part.back() == '.' ||
                key == ".git" || key == ".bootstrapforge" || stem == "con" || stem == "prn" ||
                stem == "aux" || stem == "nul" || (stem.size() == 4 &&
                    (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9'))
                return false;
            if (end == path.npos) break;
            i = end+1;
        }
        return true;
    }
    bool Name(std::string_view name)
    {
        return !name.empty() && name.size() <= 120 && name.front() != '-' && name.front() != '.' &&
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == name.npos;
    }
    bool Hex(std::string_view value)
    {
        return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == value.npos &&
            value.find_first_not_of('0') != value.npos;
    }
    std::string Text(const Json& object,std::string_view key)
    { return object.at(std::string(key)).get<std::string>(); }
    void Keys(const Json& object,std::initializer_list<std::string_view> keys)
    {
        Require(object.is_object() && object.size() == keys.size(),"object_shape");
        for (const auto& entry : object.items())
            Require(std::find(keys.begin(),keys.end(),entry.key()) != keys.end(),"unknown_key");
    }
    Json ParseWire(std::string_view bytes)
    {
        Require(!bytes.empty() && bytes.size() <= WireCap && !bytes.starts_with("\xef\xbb\xbf") &&
            bytes.find('\0') == bytes.npos,"wire_encoding_or_size");
        std::vector<std::set<std::string>> keys;
        std::size_t events = 0;
        return Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json& value) {
            Require(depth <= 10 && ++events <= 24000,"wire_parse_limit");
            if (event == Json::parse_event_t::object_start) keys.emplace_back();
            else if (event == Json::parse_event_t::object_end) keys.pop_back();
            else if (event == Json::parse_event_t::key)
                Require(keys.back().insert(value.get<std::string>()).second,"duplicate_key");
            return true;
        });
    }
    std::string Read(const Path& root,const std::string& relative,std::size_t cap)
    {
        Require(SafePath(relative),"unsafe_evidence_path");
        std::string bytes, detail;
        Require(Gen::ReadPinnedEditSource(root,Path(relative),cap,bytes,detail),"evidence_unavailable");
        return bytes;
    }
    bool Overlap(const std::string& a,const std::string& b)
    {
        const auto under = [](const std::string& parent,const std::string& child) {
            return child.size() > parent.size() && child.starts_with(parent) && child[parent.size()] == '/';
        };
        return a == b || under(a,b) || under(b,a);
    }
    struct Task
    {
        std::string Id, Agent, State, Proposal, Plan;
        std::vector<std::string> Paths;
        bool Active() const { return State == "active" || State == "reviewed"; }
    };
    struct Manifest
    {
        std::string Project, Previous, Fingerprint;
        std::uint64_t Revision = 0;
        std::map<std::string,Task> Tasks;
    };
    Manifest Load(const Path& root,const std::string& path)
    {
        const auto bytes = Read(root,path,WireCap);
        const auto wire = ParseWire(bytes);
        Keys(wire,{"schemaVersion","project","revision","previousBlake3","tasks"});
        Require(wire.at("schemaVersion").is_number_unsigned() && wire.at("schemaVersion") == 1 &&
            wire.at("revision").is_number_unsigned(),"manifest_version");
        Manifest m;
        m.Fingerprint = Digest(bytes); m.Project = Text(wire,"project");
        m.Revision = wire.at("revision").get<std::uint64_t>();
        Require(Name(m.Project) && m.Revision > 0,"manifest_identity");
        if (m.Revision == 1) Require(wire.at("previousBlake3").is_null(),"initial_previous");
        else { m.Previous = Text(wire,"previousBlake3"); Require(Hex(m.Previous),"previous_identity"); }
        const auto& tasks = wire.at("tasks");
        Require(tasks.is_array() && tasks.size() <= TaskCap,"task_count");
        for (const auto& row : tasks)
        {
            Keys(row,{"id","agent","state","paths","proposalBlake3","planBlake3"});
            Task t;
            t.Id = Text(row,"id"); t.Agent = Text(row,"agent"); t.State = Text(row,"state");
            Require(Name(t.Id) && Name(t.Agent),"task_identity");
            Require(t.State == "queued" || t.State == "active" || t.State == "reviewed" ||
                t.State == "closed" || t.State == "abandoned","task_state");
            const auto& paths = row.at("paths");
            Require(paths.is_array() && !paths.empty() && paths.size() <= PathCap,"assignment_count");
            std::set<std::string> seen;
            for (const auto& value : paths)
            {
                const auto p = value.get<std::string>();
                Require(SafePath(p),"unsafe_assignment");
                const auto key = Lower(p);
                for (const auto& other : seen) Require(!Overlap(key,other),"overlapping_task_paths");
                seen.insert(key); t.Paths.push_back(p);
            }
            std::sort(t.Paths.begin(),t.Paths.end());
            if (t.State == "reviewed" || t.State == "closed")
            {
                t.Proposal = Text(row,"proposalBlake3"); t.Plan = Text(row,"planBlake3");
                Require(Hex(t.Proposal) && Hex(t.Plan),"review_identity");
            }
            else Require(row.at("proposalBlake3").is_null() && row.at("planBlake3").is_null(),"unexpected_review");
            const auto key = Lower(t.Id);
            Require(m.Tasks.emplace(key,std::move(t)).second,"duplicate_task");
        }
        return m;
    }
    Json Conflicts(const Manifest& m)
    {
        struct Claim { std::string Path, Task; };
        std::vector<Claim> claims;
        for (const auto& [id,t] : m.Tasks)
            if (t.Active()) for (const auto& path : t.Paths) claims.push_back({Lower(path),id});
        Json conflicts = Json::array();
        std::size_t count = 0;
        for (std::size_t i = 0; i < claims.size(); ++i)
            for (std::size_t j = i+1; j < claims.size(); ++j)
                if (claims[i].Task != claims[j].Task && Overlap(claims[i].Path,claims[j].Path))
                {
                    ++count;
                    if (conflicts.size() < 64)
                        conflicts.push_back({{"firstTask",claims[i].Task},{"firstPath",claims[i].Path},
                            {"secondTask",claims[j].Task},{"secondPath",claims[j].Path}});
                }
        return {{"count",count},{"omitted",count-conflicts.size()},{"items",std::move(conflicts)}};
    }
    bool Transition(const Task& before,const Task& after)
    {
        if (before.Id != after.Id || before.Agent != after.Agent || before.Paths != after.Paths) return false;
        if (before.State == after.State)
            return before.Proposal == after.Proposal && before.Plan == after.Plan;
        if (before.State == "queued") return after.State == "active" || after.State == "abandoned";
        if (before.State == "active") return after.State == "reviewed" || after.State == "abandoned";
        if (before.State == "reviewed") return after.State == "closed" &&
            before.Proposal == after.Proposal && before.Plan == after.Plan;
        return false;
    }
    void ValidatePrevious(const Manifest& before,const Manifest& after)
    {
        Require(before.Project == after.Project && before.Fingerprint == after.Previous &&
            after.Revision > before.Revision && after.Revision-before.Revision == 1,"revision_mismatch");
        for (const auto& [id,task] : before.Tasks)
        {
            const auto next = after.Tasks.find(id);
            Require(next != after.Tasks.end() && Transition(task,next->second),"invalid_task_transition");
        }
        for (const auto& [id,task] : after.Tasks)
            if (!before.Tasks.contains(id)) Require(task.State == "queued","new_task_not_queued");
        Require(Conflicts(before).at("count") == 0,"previous_conflict");
    }
    Json Inspect(const Manifest& m,const Manifest* previous)
    {
        if (previous) ValidatePrevious(*previous,m);
        else if (m.Revision == 1)
            for (const auto& [id,t] : m.Tasks) Require(t.State == "queued","initial_task_not_queued");
        auto conflicts = Conflicts(m);
        const bool conflict = conflicts.at("count") != 0;
        Json tasks = Json::array();
        for (const auto& [id,t] : m.Tasks)
            tasks.push_back({{"id",t.Id},{"agent",t.Agent},{"state",t.State},{"paths",t.Paths},
                {"proposalBlake3",t.Proposal.empty()?Json(nullptr):Json(t.Proposal)},
                {"planBlake3",t.Plan.empty()?Json(nullptr):Json(t.Plan)}});
        const bool transitionChecked = previous || m.Revision == 1;
        return {{"format","agent-coordination-v1"},{"exitCode",conflict || !transitionChecked ? 8 : 0},
            {"status",conflict?"conflict":!transitionChecked?"history_unchecked":"observed"},
            {"project",m.Project},{"revision",m.Revision},{"manifestBlake3",m.Fingerprint},
            {"transitionChecked",transitionChecked},{"fullHistoryVerified",false},
            {"scopeKind","lexical_assignment_only"},{"physicalAliasesVerified",false},
            {"reviewEvidenceVerified",false},{"conflicts",std::move(conflicts)},{"tasks",std::move(tasks)},
            {"approvalAuthority",false},{"agentIdentityAuthenticated",false}};
    }
    std::vector<std::string> Names(const Json& array)
    {
        Require(array.is_array() && array.size() <= 128,"selection_count");
        std::vector<std::string> names;
        std::set<std::string> seen;
        for (const auto& entry : array)
        {
            const auto name = entry.get<std::string>();
            Require(Name(name) && seen.insert(name).second,"selection_name");
            names.push_back(name);
        }
        std::sort(names.begin(),names.end());
        return names;
    }
    std::string Tool(const Json& value,std::string_view expected)
    {
        Keys(value,{"path","blake3"});
        const auto path = Text(value,"path");
        Require(path.size() <= 1024 && path.find_first_of("\r\n\t\"") == path.npos &&
            path.find('\0') == path.npos && Path(path).is_absolute() &&
            Lower(Path(path).filename().string()) == expected && Hex(Text(value,"blake3")),"tool_identity");
        return path;
    }
    Json VerifyPlan(const Path& root,const Manifest& m,const Manifest* previous,
        const std::string& specPath,const std::string& receiptPath)
    {
        const auto coordination = Inspect(m,previous);
        Require(coordination.at("exitCode") == 0,"coordination_not_ready");
        const auto raw = Read(root,specPath,WireCap);
        const auto spec = ParseWire(raw);
        Keys(spec,{"schemaVersion","taskId","manifestBlake3","proposalBlake3","planBlake3",
            "configuration","selection","buildDirectory","cmake","ctest","targets","tests","selectionEvidence"});
        Require(spec.at("schemaVersion").is_number_unsigned() && spec.at("schemaVersion") == 1 &&
            Text(spec,"manifestBlake3") == m.Fingerprint,"verification_manifest_binding");
        const auto id = Text(spec,"taskId");
        const auto found = m.Tasks.find(Lower(id));
        Require(found != m.Tasks.end() && found->second.Id == id && found->second.State == "reviewed" &&
            Text(spec,"proposalBlake3") == found->second.Proposal &&
            Text(spec,"planBlake3") == found->second.Plan,"verification_task_binding");
        const auto cfg = Text(spec,"configuration"), selection = Text(spec,"selection"),
            build = Text(spec,"buildDirectory");
        Require((cfg == "Debug" || cfg == "Release") && SafePath(build),"build_scope");
        const auto cmake = Tool(spec.at("cmake"),"cmake.exe"), ctest = Tool(spec.at("ctest"),"ctest.exe");
        const auto targets = Names(spec.at("targets")), tests = Names(spec.at("tests"));
        Json selectionEvidence = nullptr;
        if (selection == "focused")
        {
            Require(!targets.empty() && !tests.empty(),"empty_focused_selection");
            const auto& ref = spec.at("selectionEvidence");
            Keys(ref,{"path","blake3"});
            const auto bytes = Read(root,Text(ref,"path"),WireCap);
            Require(Digest(bytes) == Text(ref,"blake3"),"selection_evidence_changed");
            const auto evidence = ParseWire(bytes);
            Require(Text(evidence,"buildPlanFormat") == "cmake-advisory-v1" &&
                Text(evidence,"selection") == "focused" && Text(evidence,"configuration") == cfg &&
                evidence.at("advisoryOnly") == true && evidence.at("requiresFullQualification") == true &&
                Names(evidence.at("buildTargets")) == targets && Names(evidence.at("tests")) == tests,
                "selection_evidence_mismatch");
            auto paths = evidence.at("changedPaths").get<std::vector<std::string>>();
            std::sort(paths.begin(),paths.end());
            Require(paths == found->second.Paths,"selection_assignment_mismatch");
            selectionEvidence = ref;
        }
        else Require(selection == "full" && targets.empty() && tests.empty() &&
            spec.at("selectionEvidence").is_null(),"invalid_full_selection");
        const auto planDigest = Digest(raw);
        Json buildArgs = Json::array({"--build",build,"--config",cfg});
        if (!targets.empty()) { buildArgs.push_back("--target"); for (const auto& name:targets) buildArgs.push_back(name); }
        Json testArgs = Json::array({"--test-dir",build,"-C",cfg,"--output-on-failure","--no-tests=error"});
        if (!tests.empty())
        {
            std::string regex = "^(";
            for (const auto& name : tests)
            {
                if (regex.size() > 2) regex += '|';
                for (char c : name) { if (c == '.') regex += '\\'; regex += c; }
            }
            regex += ")$"; testArgs.push_back("-R"); testArgs.push_back(regex);
        }
        Json report{{"format","agent-verification-plan-v1"},{"exitCode",0},{"status","planned"},
            {"taskId",id},{"verificationPlanBlake3",planDigest},{"selection",selection},{"configuration",cfg},
            {"workingDirectory",root.generic_string()},{"build",{{"executable",cmake},{"arguments",buildArgs},
                {"expectedExecutableBlake3",Text(spec.at("cmake"),"blake3")}}},
            {"test",{{"executable",ctest},{"arguments",testArgs},{"expectedExecutableBlake3",Text(spec.at("ctest"),"blake3")}}},
            {"expectedTests",tests},{"selectionEvidence",selectionEvidence},
            {"requiresFullQualification",true},{"reviewEvidenceVerified",false},
            {"toolIdentityVerified",false},{"buildTreeVerified",false},
            {"executionAuthorized",false},{"executionPerformed",false},{"approvalAuthority",false}};
        if (!receiptPath.empty())
        {
            const auto receiptRaw = Read(root,receiptPath,WireCap);
            const auto receipt = ParseWire(receiptRaw);
            Keys(receipt,{"schemaVersion","verificationPlanBlake3","buildExitCode","testExitCode","buildLog","testLog"});
            Require(receipt.at("schemaVersion").is_number_unsigned() && receipt.at("schemaVersion") == 1 &&
                Text(receipt,"verificationPlanBlake3") == planDigest,"receipt_plan_binding");
            const auto checkLog = [&](const Json& ref) {
                Keys(ref,{"path","blake3"});
                const auto path = Text(ref,"path"), expected = Text(ref,"blake3");
                Require(Hex(expected),"invalid_log_digest");
                const auto bytes = Read(root,path,LogCap);
                return Json{{"path",path},{"expectedBlake3",expected},{"observedBlake3",Digest(bytes)},
                    {"sizeBytes",bytes.size()},{"matched",Digest(bytes)==expected}};
            };
            const auto buildExit = receipt.at("buildExitCode");
            const auto testExit = receipt.at("testExitCode");
            Require(buildExit.is_number_integer() && (testExit.is_null() || testExit.is_number_integer()) &&
                (buildExit == 0 || testExit.is_null()),"receipt_outcome_shape");
            auto buildLog = checkLog(receipt.at("buildLog"));
            Json testLog = nullptr;
            if (testExit.is_null()) Require(receipt.at("testLog").is_null(),"unexpected_test_log");
            else
            {
                Require(Lower(Text(receipt.at("buildLog"),"path")) != Lower(Text(receipt.at("testLog"),"path")),
                    "duplicate_log");
                testLog = checkLog(receipt.at("testLog"));
            }
            const bool matched = buildLog.at("matched") == true && (testLog.is_null() || testLog.at("matched") == true);
            report["receipt"] = {{"receiptBlake3",Digest(receiptRaw)},{"reportedBuildExitCode",buildExit},
                {"reportedTestExitCode",testExit},{"buildLog",std::move(buildLog)},{"testLog",std::move(testLog)},
                {"logBytesMatched",matched},{"reportedOutcomeVerified",false}};
            report["status"] = matched?"receipt_observed":"receipt_changed";
            report["exitCode"] = matched?0:8;
        }
        return report;
    }
    std::string Ascii(std::wstring_view value)
    {
        Require(value.size() <= 512,"argument_size");
        std::string result;
        for (const auto c:value) { Require(c>=32 && c<=126,"argument_encoding"); result.push_back(static_cast<char>(c)); }
        return result;
    }
    int Emit(const Json& report)
    {
        const auto bytes = report.dump();
        Require(bytes.size() <= OutputCap,"output_limit");
        std::cout << bytes << '\n'; std::cout.flush();
        return std::cout ? report.at("exitCode").get<int>() : 7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if (_setmode(_fileno(stdout),_O_BINARY) == -1) return 7;
    try
    {
        Require(argc>=5 && argc<=11 && argc%2==1,"argument_count");
        Path root;
        std::map<std::wstring,std::string> args;
        for (int i=1;i<argc;i+=2)
        {
            const std::wstring option(argv[i]);
            if (option==L"--workspace") { Require(root.empty(),"duplicate_workspace"); root=Path(argv[i+1]); }
            else
            {
                Require(option==L"--manifest" || option==L"--previous" || option==L"--verification" ||
                    option==L"--receipt","unknown_argument");
                const auto path=Ascii(argv[i+1]);
                Require(SafePath(path) && args.emplace(option,path).second,"unsafe_or_duplicate_argument");
            }
        }
        Require(root.is_absolute() && args.contains(L"--manifest") &&
            (!args.contains(L"--receipt") || args.contains(L"--verification")),"required_arguments");
        std::set<std::string> distinct;
        for (const auto& [option,path]:args) Require(distinct.insert(Lower(path)).second,"duplicate_input_path");
        Json result;
        Require(Gen::WithPinnedInspectionWorkspace(root,[&] {
            const auto manifest=Load(root,args.at(L"--manifest"));
            const auto previous=args.contains(L"--previous")?Load(root,args.at(L"--previous")):Manifest{};
            const auto* prior=args.contains(L"--previous")?&previous:nullptr;
            result=args.contains(L"--verification")?VerifyPlan(root,manifest,prior,args.at(L"--verification"),
                args.contains(L"--receipt")?args.at(L"--receipt"):std::string{}):Inspect(manifest,prior);
            return true;
        }),"workspace_unavailable");
        return Emit(result);
    }
    catch (const Invalid& e) { return Emit({{"format","agent-coordination-v1"},{"exitCode",2},{"status","refused"},{"reason",e.Reason},{"approvalAuthority",false}}); }
    catch (const Json::exception&) { return Emit({{"format","agent-coordination-v1"},{"exitCode",2},{"status","refused"},{"reason","invalid_json"},{"approvalAuthority",false}}); }
    catch (...) { return Emit({{"format","agent-coordination-v1"},{"exitCode",7},{"status","failed"},{"reason","coordination_failure"},{"approvalAuthority",false}}); }
}
