#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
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
#include <limits>
#define NOMINMAX
#include <Windows.h>

namespace
{
    using Json = nlohmann::ordered_json;
    using Path = std::filesystem::path;
    namespace Gen = BootstrapForge::Infrastructure::Generation;
    constexpr std::size_t WireCap = 128*1024, FileCap = 2*1024*1024,
        ReadCap = 16*1024*1024, OutputCap = 256*1024, EvidenceCap = 48,
        RowCap = 32, DiagnosticCap = 64, LineCap = 8192;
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
    bool Name(std::string_view name)
    {
        return !name.empty() && name.size() <= 96 && name.front() != '.' && name.front() != '-' &&
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == name.npos;
    }
    bool Hex(std::string_view value)
    {
        return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == value.npos &&
            value.find_first_not_of('0') != value.npos;
    }
    bool SafePath(std::string_view path)
    {
        if (path.empty() || path.size() > 512 || path.front() == '/' || path.back() == '/' ||
            path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /") != path.npos)
            return false;
        for (std::size_t i=0;i<path.size();)
        {
            const auto end=path.find('/',i);
            const auto part=path.substr(i,end==path.npos?path.size()-i:end-i);
            const auto key=Lower(std::string(part)), stem=key.substr(0,key.find('.'));
            if (part.empty() || part.front()==' ' || part.back()==' ' || part.back()=='.' ||
                key==".git" || key==".bootstrapforge" || stem=="con" || stem=="prn" ||
                stem=="aux" || stem=="nul" || (stem.size()==4 &&
                    (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3]>='0' && stem[3]<='9'))
                return false;
            if (end==path.npos) break;
            i=end+1;
        }
        return true;
    }
    std::string Ascii(std::wstring_view value)
    {
        Require(value.size()<=512,"argument_size");
        std::string out;
        for (const auto c:value) { Require(c>=32 && c<=126,"argument_encoding"); out.push_back(static_cast<char>(c)); }
        return out;
    }
    std::string Text(const Json& j,std::string_view key,std::size_t cap=512)
    {
        auto value=j.at(std::string(key)).get<std::string>();
        Require(!value.empty() && value.size()<=cap && std::none_of(value.begin(),value.end(),
            [](unsigned char c){return c<32 || c==127;}),"invalid_text");
        return value;
    }
    void Keys(const Json& object,std::initializer_list<std::string_view> keys)
    {
        Require(object.is_object() && object.size()==keys.size(),"object_shape");
        for (const auto& entry:object.items())
            Require(std::find(keys.begin(),keys.end(),entry.key())!=keys.end(),"unknown_key");
    }
    Json ParseWire(std::string_view bytes)
    {
        Require(!bytes.empty() && bytes.size()<=WireCap && !bytes.starts_with("\xef\xbb\xbf") &&
            bytes.find('\0')==bytes.npos,"wire_encoding_or_size");
        std::vector<std::set<std::string>> keys;
        std::size_t events=0;
        return Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json& value){
            Require(depth<=10 && ++events<=16000,"wire_parse_limit");
            if (event==Json::parse_event_t::object_start) keys.emplace_back();
            else if (event==Json::parse_event_t::object_end) keys.pop_back();
            else if (event==Json::parse_event_t::key)
                Require(keys.back().insert(value.get<std::string>()).second,"duplicate_key");
            return true;
        });
    }
    std::string Read(const Path& root,const std::string& path,std::size_t cap)
    {
        Require(SafePath(path),"unsafe_path");
        std::string bytes,detail;
        Require(Gen::ReadPinnedEditSource(root,Path(path),cap,bytes,detail),"evidence_unavailable");
        return bytes;
    }
    // Strict UTF-8/UTF-16LE decoding. Keep original byte fingerprint separate.
    bool ValidUtf8(std::string_view s)
    {
        for (std::size_t i=0;i<s.size();)
        {
            const auto first=static_cast<unsigned char>(s[i++]);
            if (first==0) return false;
            if (first<0x80) continue;
            unsigned count=0,cp=0,min=0;
            if (first>=0xc2 && first<=0xdf) { count=1;cp=first&31;min=0x80; }
            else if (first>=0xe0 && first<=0xef) { count=2;cp=first&15;min=0x800; }
            else if (first>=0xf0 && first<=0xf4) { count=3;cp=first&7;min=0x10000; }
            else return false;
            if (s.size()-i<count) return false;
            while (count--)
            {
                const auto c=static_cast<unsigned char>(s[i++]);
                if ((c&0xc0)!=0x80) return false;
                cp=(cp<<6)|(c&63);
            }
            if (cp<min || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) return false;
        }
        return true;
    }
    void AppendUtf8(std::string& s,unsigned cp)
    {
        const auto put=[&](unsigned b){s.push_back(static_cast<char>(b));};
        if (cp<0x80) put(cp);
        else if (cp<0x800) { put(0xc0|(cp>>6));put(0x80|(cp&63)); }
        else if (cp<0x10000) { put(0xe0|(cp>>12));put(0x80|((cp>>6)&63));put(0x80|(cp&63)); }
        else { put(0xf0|(cp>>18));put(0x80|((cp>>12)&63));put(0x80|((cp>>6)&63));put(0x80|(cp&63)); }
    }
    std::string Decode(std::string_view bytes,std::string& encoding)
    {
        if (bytes.starts_with("\xff\xfe"))
        {
            encoding="utf16le_bom";
            Require(bytes.size()%2==0,"invalid_utf16");
            std::string out;
            out.reserve(bytes.size());
            const auto unit=[&](std::size_t i){
                return static_cast<unsigned>(static_cast<unsigned char>(bytes[i])) |
                    (static_cast<unsigned>(static_cast<unsigned char>(bytes[i+1]))<<8);
            };
            for (std::size_t i=2;i<bytes.size();i+=2)
            {
                unsigned cp=unit(i);
                if (cp>=0xd800 && cp<=0xdbff)
                {
                    Require(i+3<bytes.size(),"invalid_utf16");
                    const auto low=unit(i+2);
                    Require(low>=0xdc00 && low<=0xdfff,"invalid_utf16");
                    cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);i+=2;
                }
                else Require(cp!=0 && !(cp>=0xdc00 && cp<=0xdfff),"invalid_utf16");
                AppendUtf8(out,cp);
            }
            return out;
        }
        encoding=bytes.starts_with("\xef\xbb\xbf")?"utf8_bom":"utf8";
        if (encoding=="utf8_bom") bytes.remove_prefix(3);
        Require(ValidUtf8(bytes),"unsupported_log_encoding");
        return std::string(bytes);
    }
    std::string_view Trim(std::string_view s)
    {
        const auto start=s.find_first_not_of(" \t");
        if (start==s.npos) return {};
        s.remove_prefix(start);
        const auto end=s.find_last_not_of(" \t");
        return s.substr(0,end+1);
    }
    std::string_view TestStatus(std::string_view line)
    {
        // Recognize ordinary CTest progress rows, not arbitrary "Passed" text.
        line=Trim(line);
        const auto slash=line.find('/');
        const auto digit=[](char c){return c>='0' && c<='9';};
        if (slash==line.npos || slash==0 || !std::all_of(line.begin(),line.begin()+slash,digit)) return {};
        line.remove_prefix(slash+1);
        const auto space=line.find_first_not_of("0123456789");
        if (space==0 || space==line.npos) return {};
        line=Trim(line.substr(space));
        if (!line.starts_with("Test ")) return {};
        line.remove_prefix(5);line=Trim(line);
        if (!line.starts_with('#')) return {};
        line.remove_prefix(1);
        const auto colon=line.find(':');
        if (colon==line.npos || colon==0 || !std::all_of(line.begin(),line.begin()+colon,digit)) return {};
        line=line.substr(colon+1);
        const auto dots=line.rfind("...");
        if (dots==line.npos) return {};
        const auto status=Trim(line.substr(dots+3));
        if (status.starts_with("Passed ") || status=="Passed") return "test_pass_marker";
        if (status.starts_with("***Failed") || status.starts_with("Failed")) return "test_failure_marker";
        if (status.starts_with("***Timeout") || status.starts_with("Timeout")) return "test_timeout_marker";
        if (status.starts_with("***Not Run") || status.starts_with("Not Run")) return "test_not_run_marker";
        if (status.starts_with("***Exception") || status.starts_with("Exception")) return "test_exception_marker";
        if (status.starts_with("***")) return "test_other_failure_marker";
        return "test_unknown_marker";
    }
    std::string_view Classify(std::string_view line)
    {
        const auto test=TestStatus(line);
        if (!test.empty()) return test;
        const auto clean=Trim(line);
        // Native test assertions may be more informative than the enclosing
        // CTest failure marker; retain their actual line and fingerprint.
        if (clean.starts_with("[FAIL]") && (clean.size()==6 || clean[6]==' '))
            return "test_assertion_failure_marker";
        if (clean.starts_with("CMake Error") || clean.starts_with("FAILED:") ||
            line.find(": fatal error ")!=line.npos || line.find(": error ")!=line.npos ||
            clean.starts_with("fatal error ") || clean.starts_with("error "))
            return "build_error_marker";
        if (clean.starts_with("CMake Warning") || line.find(": warning ")!=line.npos ||
            clean.starts_with("warning ")) return "build_warning_marker";
        if (clean.starts_with("Errors while running CTest") ||
            clean.starts_with("The following tests FAILED:") || clean.starts_with("No tests were found"))
            return "ctest_failure_summary_marker";
        if (clean.find("% tests passed,")!=line.npos && clean.find("tests failed out of")!=line.npos)
            return "ctest_summary_marker";
        if (clean.starts_with("Total Test time (real)")) return "ctest_time_marker";
        if (clean=="Build succeeded." || clean=="Build FAILED.") return "build_summary_marker";
        return {};
    }
    std::string Preview(std::string_view line)
    {
        // Bound the UTF-8 preview without splitting a code point. Replace
        // terminal control bytes; the full decoded line fingerprint is retained.
        auto n=std::min<std::size_t>(line.size(),256);
        while (n<line.size() && n && (static_cast<unsigned char>(line[n])&0xc0)==0x80) --n;
        std::string out(line.substr(0,n));
        for (auto& c:out) if (static_cast<unsigned char>(c)<32 || c==127) c=' ';
        return out;
    }
    Json Diagnostics(const Path& root,const std::string& path,const std::string& expected)
    {
        const auto raw=Read(root,path,FileCap), digest=Digest(raw);
        std::string encoding;
        const auto source=Decode(raw,encoding);
        std::map<std::string,std::size_t> counts;
        Json serious=Json::array(),secondary=Json::array();
        std::size_t lines=0,oversize=0,unclassified=0,omitted=0;
        for (std::size_t begin=0;begin<source.size();)
        {
            const auto end=source.find_first_of("\r\n",begin);
            const auto stop=end==source.npos?source.size():end;
            const auto line=std::string_view(source).substr(begin,stop-begin);
            begin=stop;
            if (begin<source.size() && source[begin++]=='\r' && begin<source.size() && source[begin]=='\n') ++begin;
            ++lines;
            if (line.size()>LineCap) { ++oversize;continue; }
            const auto kind=Classify(line);
            if (kind.empty()) { ++unclassified;continue; }
            ++counts[std::string(kind)];
            if (kind=="test_pass_marker") continue;
            const bool high=kind=="build_error_marker" || kind=="ctest_failure_summary_marker" ||
                (kind.starts_with("test_") && kind!="test_pass_marker") ||
                (kind=="build_summary_marker" && Trim(line)=="Build FAILED.");
            auto& rows=high?serious:secondary;
            if (rows.size()>=DiagnosticCap) { ++omitted;continue; }
            rows.push_back({{"line",lines},{"kind",kind},{"decodedLineBlake3",Digest(line)},
                {"preview",Preview(line)},{"previewLimited",line.size()>256}});
        }
        for (auto& row:secondary)
        {
            if (serious.size()>=DiagnosticCap) { ++omitted;continue; }
            serious.push_back(std::move(row));
        }
        std::sort(serious.begin(),serious.end(),[](const Json& a,const Json& b){
            return a.at("line").get<std::size_t>()<b.at("line").get<std::size_t>();});
        const bool changed=!expected.empty() && expected!=digest;
        const bool limited=oversize || omitted;
        return {{"format","agent-diagnostics-v1"},{"exitCode",changed||limited?8:0},
            {"status",changed?"changed":limited?"limited":"observed"},
            {"path",path},{"logBlake3",digest},{"comparison",expected.empty()?"not_requested":changed?"changed":"matched"},
            {"encoding",encoding},{"sizeBytes",raw.size()},{"physicalLines",lines},{"unclassifiedLines",unclassified},
            {"oversizedLines",oversize},{"omittedDiagnosticRows",omitted},{"markerCounts",counts},
            {"diagnostics",std::move(serious)},{"referenceFormat","raw-log-blake3-and-decoded-physical-line-v1"},
            {"classifierComplete",false},{"reportedOutcomeVerified",false},{"rootCauseVerified",false},
            {"untrustedLogText",true},{"approvalAuthority",false}};
    }
    // One bounded, explicit review packet. All selectors are validated
    // before observing any log. Each attempt is independent, not atomic.
    Json ReviewDiagnostics(const Path& root,const std::string& path,const std::string& expected)
    {
        const auto raw=Read(root,path,WireCap), digest=Digest(raw);
        const auto doc=ParseWire(raw);
        Keys(doc,{"schemaVersion","task","logs"});
        Require(doc.at("schemaVersion").is_number_unsigned() &&
            doc.at("schemaVersion")==1,"review_schema");
        const auto task=Text(doc,"task",768);
        const auto& entries=doc.at("logs");
        Require(entries.is_array() && !entries.empty() && entries.size()<=4,"review_log_count");
        std::vector<std::pair<std::string,std::string>> selectors;
        std::set<std::string> seen;
        for (const auto& entry:entries)
        {
            Keys(entry,{"path","blake3"});
            const auto relative=Text(entry,"path"), hash=Text(entry,"blake3",64);
            Require(SafePath(relative) && Lower(relative)!=Lower(path) &&
                Hex(hash) && seen.insert(Lower(relative)).second,"review_log_identity");
            selectors.emplace_back(relative,hash);
        }
        Json rows=Json::array();
        std::size_t observed=0, refresh=0, unavailable=0;
        const bool manifestChanged=!expected.empty() && digest!=expected;
        for (const auto& [relative,hash]:selectors)
        {
            try
            {
                auto row=Diagnostics(root,relative,hash);
                row["expectedBlake3"]=hash;
                if (row.at("exitCode")==0) ++observed;
                else ++refresh;
                rows.push_back(std::move(row));
            }
            catch (const Invalid& e)
            {
                ++unavailable;
                rows.push_back({{"path",relative},{"expectedBlake3",hash},
                    {"status","unavailable"},{"reason",e.Reason},{"exitCode",8},
                    {"reportedOutcomeVerified",false},{"approvalAuthority",false}});
            }
        }
        const bool complete=!manifestChanged && !refresh && !unavailable;
        return {{"format","agent-diagnostic-review-v1"},{"exitCode",complete?0:8},
            {"status",complete?"observed":"refresh_required"},{"task",task},
            {"manifestPath",path},{"manifestBlake3",digest},
            {"comparison",expected.empty()?"not_requested":manifestChanged?"changed":"matched"},
            {"requested",selectors.size()},{"observed",observed},{"refreshRequired",refresh},
            {"unavailable",unavailable},{"logs",std::move(rows)},
            {"maxLogBytes",FileCap},{"maxLogCount",4},{"atomicSnapshot",false},
            {"untrustedRecordText",true},{"reportedOutcomeVerified",false},
            {"rootCauseVerified",false},{"automaticReview",false},
            {"approvalAuthority",false}};
    }
    Json RecoveryBytes(const Path& root,const std::string& path,const std::string& expected,
        const std::string& raw,const std::string& archivePath={},std::string_view archiveBytes={})
    {
        const auto digest=Digest(raw);
        const auto doc=ParseWire(raw);
        Keys(doc,{"schemaVersion","project","revision","currentTask","nextTasks","blockers","decisions","evidence"});
        Require(doc.at("schemaVersion").is_number_unsigned() && doc.at("schemaVersion")==1 &&
            doc.at("revision").is_number_unsigned() && doc.at("revision").get<std::uint64_t>()>0,"snapshot_version");
        const auto project=Text(doc,"project",96);
        Require(Name(project),"project_identity");
        const auto& refs=doc.at("evidence");
        Require(refs.is_array() && !refs.empty() && refs.size()<=EvidenceCap,"evidence_count");
        std::map<std::string,Json> observed;
        std::set<std::string> seenPaths;
        std::size_t charged=0,matched=0,changed=0,unavailable=0;
        for (const auto& ref:refs)
        {
            Keys(ref,{"id","path","blake3"});
            const auto id=Text(ref,"id",96), rel=Text(ref,"path"), wanted=Text(ref,"blake3",64);
            Require(Name(id) && Hex(wanted) && SafePath(rel) && Lower(rel)!=Lower(path) &&
                seenPaths.insert(Lower(rel)).second && !observed.contains(Lower(id)),"evidence_identity");
            Json row{{"id",id},{"path",rel},{"expectedBlake3",wanted},{"currentBlake3",nullptr},{"state","unavailable"}};
            const auto cap=std::min(FileCap,ReadCap-charged);
            std::string bytes,detail;
            const bool virtualArchive=!archivePath.empty()&&rel==archivePath;
            if (cap && (virtualArchive?(archiveBytes.size()<=cap?(bytes=std::string(archiveBytes),true):false):
                Gen::ReadPinnedEditSource(root,Path(rel),cap,bytes,detail)))
            {
                charged+=bytes.size();
                const auto current=Digest(bytes);
                row["currentBlake3"]=current;
                if (current==wanted) { row["state"]="matched";++matched; }
                else { row["state"]="changed";++changed; }
            }
            else { charged+=cap;++unavailable;row["state"]=cap?"unavailable":"read_budget"; }
            observed.emplace(Lower(id),std::move(row));
        }
        std::set<std::string> recordIds;
        const auto inspect=[&](const Json& row) {
            Keys(row,{"id","statement","evidenceIds"});
            const auto id=Text(row,"id",96), statement=Text(row,"statement",768);
            Require(Name(id) && recordIds.insert(Lower(id)).second,"duplicate_record");
            const auto& ids=row.at("evidenceIds");
            Require(ids.is_array() && ids.size()<=8,"record_reference_count");
            std::set<std::string> seen;
            bool all=true,anyChanged=false;
            for (const auto& value:ids)
            {
                const auto ref=value.get<std::string>();
                const auto key=Lower(ref);
                const auto it=observed.find(key);
                Require(it!=observed.end() && it->second.at("id")==ref && seen.insert(key).second,"unknown_record_reference");
                all=all && it->second.at("state")=="matched";
                anyChanged=anyChanged || it->second.at("state")=="changed";
            }
            return Json{{"id",id},{"statement",statement},{"evidenceIds",ids},
                {"evidenceState",ids.empty()?"unreferenced":all?"matched":anyChanged?"changed":"unavailable"}};
        };
        const auto current=inspect(doc.at("currentTask"));
        const auto group=[&](std::string_view field){
            const auto& rows=doc.at(std::string(field));
            Require(rows.is_array() && rows.size()<=RowCap,"record_count");
            Json result=Json::array();
            for (const auto& row:rows) result.push_back(inspect(row));
            return result;
        };
        const auto next=group("nextTasks"), blockers=group("blockers"), decisions=group("decisions");
        Json evidence=Json::array();
        for (auto& [id,row]:observed) evidence.push_back(std::move(row));
        const bool snapshotChanged=!expected.empty() && expected!=digest;
        const bool needsRefresh=changed || unavailable || snapshotChanged;
        return {{"format","agent-recovery-v1"},{"exitCode",needsRefresh?8:0},
            {"status",needsRefresh?"refresh_required":"observed"},{"project",project},{"revision",doc.at("revision")},
            {"snapshotPath",path},{"snapshotBlake3",digest},{"comparison",expected.empty()?"not_requested":snapshotChanged?"changed":"matched"},
            {"currentTask",current},{"nextTasks",next},{"blockers",blockers},{"decisions",decisions},
            {"evidence",std::move(evidence)},{"counts",{{"matched",matched},{"changed",changed},{"unavailable",unavailable}}},
            {"evidenceBytesCharged",charged},{"claimsVerified",false},{"snapshotOriginAuthenticated",false},
            {"atomicSnapshot",false},{"untrustedRecordText",true},{"freshTaskReviewRequired",true},
            {"automaticResume",false},{"approvalAuthority",false}};
    }
    Json Recovery(const Path& root,const std::string& path,const std::string& expected)
    {return RecoveryBytes(root,path,expected,Read(root,path,WireCap));}
#include "AgentRecoveryCheckpoint.hpp"
#include "AgentHandoff.hpp"
#include "ProjectWorkflowProfile.hpp"
    // Compact continuation view retains every task, blocker, decision and
    // evidence row. A matched row stores the common expected/current digest
    // once; changed and unavailable rows retain both original fields.
    Json ResumeView(Json report)
    {
        report["format"]="agent-resume-v1";
        report["matchedDigestFormat"]="common_blake3";
        for (auto& row:report.at("evidence"))
        {
            if (row.at("state")=="matched")
            {
                row["blake3"]=row.at("expectedBlake3");
                row.erase("expectedBlake3");
                row.erase("currentBlake3");
            }
        }
        return report;
    }
    int Emit(const Json& report)
    {
        const auto bytes=report.dump();
        Require(bytes.size()<=OutputCap,"output_limit");
        std::cout<<bytes<<'\n';std::cout.flush();
        return std::cout?report.at("exitCode").get<int>():7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if (_setmode(_fileno(stdout),_O_BINARY)==-1) return 7;
    try
    {
        if(argc>=2&&std::wstring_view(argv[1])==L"--inspect-project-profile")
        {
            Require(argc==9&&std::wstring_view(argv[3])==L"--workspace"&&
                std::wstring_view(argv[5])==L"--expect-blake3"&&
                std::wstring_view(argv[7])==L"--project-workspace","profile_arguments");
            const Path root(argv[4]),project(argv[8]);const auto selection=Ascii(argv[2]),digest=Ascii(argv[6]);
            Require(root.is_absolute()&&project.is_absolute()&&root==root.lexically_normal()&&
                project==project.lexically_normal()&&SafePath(selection)&&Hex(digest),"profile_arguments");
            Json result;
            Require(Gen::WithPinnedInspectionWorkspace(root,[&]{
                return Gen::WithPinnedInspectionWorkspace(project,[&]{
                    result=ProjectWorkflowProfile::Run(root,project,selection,digest);return true;
                });
            }),"profile_workspace_unavailable");
            return Emit(result);
        }
        if(argc>=2&&(std::wstring_view(argv[1])==L"--inspect-handoff"||
            std::wstring_view(argv[1])==L"--publish-handoff"))
        {
            const bool publish=std::wstring_view(argv[1])==L"--publish-handoff";
            Require(argc==(publish?11:7)&&std::wstring_view(argv[3])==L"--workspace","handoff_arguments");
            const Path root(argv[4]);const auto selected=Ascii(argv[2]);
            Require(root.is_absolute()&&root==root.lexically_normal(),"handoff_arguments");
            std::string digest,request;
            if(publish)
            {
                Require(std::wstring_view(argv[5])==L"--expect-blake3"&&
                    std::wstring_view(argv[7])==L"--expect-request"&&
                    std::wstring_view(argv[9])==L"--authorize-publication","handoff_arguments");
                digest=Ascii(argv[6]);request=Ascii(argv[8]);
                Require(Hex(digest)&&Hex(request)&&Ascii(argv[10])==digest,"handoff_authorization");
            }
            else
            {
                Require(std::wstring_view(argv[5])==L"--expect-request","handoff_arguments");
                request=Ascii(argv[6]);Require(Hex(selected)&&Hex(request),"handoff_identity");
            }
            Json result;
            Require(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=publish?AgentHandoff::Publish(root,selected,digest,request):
                    AgentHandoff::Inspect(root,selected,request);return true;
            }),"workspace_unavailable");
            return Emit(result);
        }
        if((argc==7&&std::wstring_view(argv[1])==L"--prepare-checkpoint")||
            (argc==11&&std::wstring_view(argv[1])==L"--publish-checkpoint"))
        {
            const bool publish=argc==11;
            Require(std::wstring_view(argv[3])==L"--workspace"&&std::wstring_view(argv[5])==L"--expect-blake3","checkpoint_arguments");
            const Path root(argv[4]);const auto selection=Ascii(argv[2]),digest=Ascii(argv[6]);
            Require(root.is_absolute()&&root==root.lexically_normal()&&SafePath(selection)&&Hex(digest),"checkpoint_arguments");
            std::string prepared;
            if(publish)
            {
                Require(std::wstring_view(argv[7])==L"--expect-preparation"&&std::wstring_view(argv[9])==L"--authorize-publication","checkpoint_arguments");
                prepared=Ascii(argv[8]);
                Require(Hex(prepared)&&Ascii(argv[10])==digest,"checkpoint_authorization");
            }
            Json result;
            Require(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=RecoveryCheckpoint::Run(root,selection,digest,publish,prepared);return true;
            }),"workspace_unavailable");
            return Emit(result);
        }
        Require((argc==5 || argc==7 || argc==9),"argument_count");
        Path root;
        std::string log,snapshot,review,expected;
        bool resume=false;
        for (int i=1;i<argc;i+=2)
        {
            const std::wstring_view option(argv[i]);
            if (option==L"--workspace") {Require(root.empty(),"duplicate_workspace");root=Path(argv[i+1]);}
            else if (option==L"--log") {Require(log.empty(),"duplicate_log");log=Ascii(argv[i+1]);}
            else if (option==L"--review") {Require(review.empty(),"duplicate_review");review=Ascii(argv[i+1]);}
            else if (option==L"--snapshot") {Require(snapshot.empty(),"duplicate_snapshot");snapshot=Ascii(argv[i+1]);}
            else if (option==L"--view") {Require(!resume && std::wstring_view(argv[i+1])==L"resume","invalid_view");resume=true;}
            else if (option==L"--expect-blake3") {Require(expected.empty(),"duplicate_expectation");expected=Ascii(argv[i+1]);Require(Hex(expected),"invalid_expectation");}
            else throw Invalid{"unknown_argument"};
        }
        Require(!resume || (log.empty() && review.empty()),"resume_requires_snapshot");
        if (resume && snapshot.empty()) snapshot="docs/AgentTaskState.json";
        const auto modeCount=static_cast<unsigned>(!log.empty())+
            static_cast<unsigned>(!snapshot.empty())+static_cast<unsigned>(!review.empty());
        Require(root.is_absolute() && modeCount==1 &&
            SafePath(!review.empty()?review:log.empty()?snapshot:log),"required_arguments");
        Json report;
        Require(Gen::WithPinnedInspectionWorkspace(root,[&] {
            report=!review.empty()?ReviewDiagnostics(root,review,expected):
                log.empty()?Recovery(root,snapshot,expected):Diagnostics(root,log,expected);
            return true;
        }),"workspace_unavailable");
        return Emit(resume?ResumeView(std::move(report)):std::move(report));
    }
    catch (const Invalid& e) { return Emit({{"format","agent-observation-v1"},{"exitCode",2},{"status","refused"},{"reason",e.Reason},{"approvalAuthority",false}}); }
    catch (const Json::exception&) { return Emit({{"format","agent-observation-v1"},{"exitCode",2},{"status","refused"},{"reason","invalid_json"},{"approvalAuthority",false}}); }
    catch (...) { return Emit({{"format","agent-observation-v1"},{"exitCode",7},{"status","failed"},{"reason","observation_failure"},{"approvalAuthority",false}}); }
}
