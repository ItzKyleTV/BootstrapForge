// ABA-01a: observed MSVC transitive includes and advisory CMake planner bridge.
// Does not execute a compiler/build, resolve symbols or establish graph freshness.
#define NOMINMAX
#include <Windows.h>
#include <array>
#include <chrono>
#include "BuildSelection.hpp"
#include <BootstrapForge/CLI/CliApplication.hpp>
#include <BootstrapForge/CLI/DelegatedEditReview.hpp>
#include "CppSymbolCandidates.hpp"
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace
{
    using Json=nlohmann::ordered_json;
    using Path=std::filesystem::path;
    namespace Gen=BootstrapForge::Infrastructure::Generation;
    namespace Details=BootstrapForge::CLI::Details;
    constexpr std::size_t ManifestCap=128*1024,ReportCap=1024*1024,TotalCap=16*1024*1024,OutputCap=1024*1024;
    struct Refusal{const char* reason;};
    void Check(bool ok,const char* reason){if(!ok)throw Refusal{reason};}
    std::string Lower(std::string s){for(auto& c:s)if(c>='A'&&c<='Z')c+= 'a'-'A';return s;}
    std::string Key(const Path& p){const auto s=p.generic_u8string();return Lower(std::string(s.begin(),s.end()));}
    std::string Ascii(std::wstring_view w)
    {
        Check(!w.empty()&&w.size()<=1024,"argument_bound");std::string s;
        for(auto c:w){Check(c>=32&&c<=126,"argument_encoding");s.push_back(static_cast<char>(c));}return s;
    }
    std::string Text(const Json& j,std::size_t cap=1024)
    {
        Check(j.is_string(),"string_required");auto s=j.get<std::string>();
        Check(!s.empty()&&s.size()<=cap&&std::all_of(s.begin(),s.end(),[](unsigned char c){return c>=32&&c<=126;}),"text_bound");return s;
    }
    bool SafePath(std::string_view s)
    {
        if(s.empty()||s.size()>512||s.front()=='/'||s.back()=='/'||
            s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /")!=s.npos)return false;
        for(std::size_t i=0;i<s.size();)
        {
            auto end=s.find('/',i);auto p=s.substr(i,end==s.npos?s.size()-i:end-i);auto k=Lower(std::string(p)),stem=k.substr(0,k.find('.'));
            if(p.empty()||p.front()==' '||p.back()==' '||p.back()=='.'||k==".git"||k==".bootstrapforge"||
                stem=="con"||stem=="prn"||stem=="aux"||stem=="nul"||(stem.size()==4&&(stem.starts_with("com")||stem.starts_with("lpt"))&&stem[3]>='0'&&stem[3]<='9'))return false;
            if(end==s.npos)break;i=end+1;
        }
        return true;
    }
    bool LocalAbsolute(std::string_view s)
    {
        return s.size()>=3&&s.size()<=1024&&((s[0]>='a'&&s[0]<='z')||(s[0]>='A'&&s[0]<='Z'))&&s[1]==':'&&(s[2]=='/'||s[2]=='\\')&&
            s.find(':',2)==s.npos&&s.find_first_of("*?\"<>|")==s.npos;
    }
    bool Source(std::string_view s){const auto ext=Lower(Path(s).extension().string());return ext==".c"||ext==".cc"||ext==".cpp"||ext==".cxx";}
    bool Header(std::string_view s){const auto ext=Lower(Path(s).extension().string());return ext==".h"||ext==".hpp"||ext==".hh"||ext==".hxx"||ext==".inl"||ext==".ipp";}
    bool Hex(std::string_view s){return s.size()==64&&s.find_first_not_of("0123456789abcdef")==s.npos&&s.find_first_not_of('0')!=s.npos;}
#include "WorkflowMetrics.hpp"
    std::string Hash(std::string_view s)
    {
        const auto profile=WorkflowMetrics::active;
        const auto start=profile?WorkflowMetrics::Clock::now():WorkflowMetrics::Clock::time_point{};
        auto hash=BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(std::as_bytes(std::span(s.data(),s.size()))).ToHex();
        if(profile)WorkflowMetrics::Sample::Add(profile->hashes,s.size(),WorkflowMetrics::Ns(start));
        return hash;
    }
    void Keys(const Json& j,std::initializer_list<std::string_view> keys)
    {
        Check(j.is_object()&&j.size()==keys.size(),"object_shape");
        for(const auto& f:j.items())Check(std::find(keys.begin(),keys.end(),f.key())!=keys.end(),"unknown_key");
    }
    Json Parse(std::string_view raw,int maxDepth=8,std::size_t maxEvents=40000)
    {
        Check(!raw.empty()&&!raw.starts_with("\xef\xbb\xbf")&&raw.find('\0')==raw.npos,"wire_encoding");
        std::vector<std::set<std::string>> keys;std::size_t events=0;
        return Json::parse(raw,[&](int depth,Json::parse_event_t event,Json& value){
            Check(depth<=maxDepth&&++events<=maxEvents,"parse_bound");
            if(event==Json::parse_event_t::object_start)keys.emplace_back();
            else if(event==Json::parse_event_t::object_end)keys.pop_back();
            else if(event==Json::parse_event_t::key)Check(keys.back().insert(value.get<std::string>()).second,"duplicate_key");
            return true;});
    }
    struct Reader
    {
        const Path& root;std::size_t bytes=0;
        std::string Read(std::string_view rel,std::size_t cap)
        {
            Check(SafePath(rel)&&bytes<TotalCap,"evidence_path_or_budget");
            const auto profile=WorkflowMetrics::active;
            const auto start=profile?WorkflowMetrics::Clock::now():WorkflowMetrics::Clock::time_point{};
            std::string raw,detail;
            Check(Gen::ReadPinnedEditSource(root,Path(rel),std::min(cap,TotalCap-bytes),raw,detail),"evidence_unavailable");
            bytes+=raw.size();
            if(profile)profile->Read(rel,raw.size(),WorkflowMetrics::Ns(start),false);
            return raw;
        }
    };
    // External paths are classified lexically and never opened. Refuse aliases
    // with traversal, dot/trailing-space components or non-DOS paths.
    std::string LocalPath(const std::string& input,const std::string& root)
    {
        Check(LocalAbsolute(input),"compiler_path");
        const Path p(input);
        for(const auto& part:p.relative_path())
        {
            const auto s=part.string();
            Check(!s.empty()&&s!="."&&s!=".."&&s.back()!='.'&&s.back()!=' ',"compiler_path");
        }
        const auto k=Key(p);
        if(!k.starts_with(root+"/"))return {};
        const auto relative=k.substr(root.size()+1);
        Check(SafePath(relative),"compiler_local_path");
        return relative;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& expected,const std::vector<std::string>& changes)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==expected,"manifest_digest");const auto m=Parse(raw);
        Keys(m,{"format","configuration","units","planner"});
        Check(m.at("format")=="msvc-dependency-selection-v1","manifest_format");
        const auto configuration=Text(m.at("configuration"),64);
        Check(configuration=="Debug"||configuration=="Release","configuration");
        const auto& units=m.at("units");Check(units.is_array()&&!units.empty()&&units.size()<=128,"unit_bound");
        std::set<std::string> unitNames,reportNames,affected;
        std::map<std::string,std::set<std::string>> reverse;
        Json observations=Json::array();
        std::size_t localEdges=0,externalEdges=0;
        for(const auto& row:units)
        {
            Keys(row,{"source","report","blake3"});
            const auto source=Text(row.at("source"),512),report=Text(row.at("report"),512),digest=Text(row.at("blake3"),64);
            const auto key=Lower(source);
            Check(SafePath(source)&&Source(source)&&unitNames.insert(key).second&&SafePath(report)&&
                Lower(report)!=Lower(manifest)&&Lower(report).ends_with(".json")&&reportNames.insert(Lower(report)).second&&Hex(digest),"unit_identity");
            const auto bytes=reader.Read(report,ReportCap);Check(Hash(bytes)==digest,"compiler_report_digest");
            const auto j=Parse(bytes);Keys(j,{"Version","Data"});
            Check(j.at("Version")=="1.2","compiler_report_version");const auto& data=j.at("Data");
            Keys(data,{"Source","ProvidedModule","Includes","ImportedModules","ImportedHeaderUnits"});
            Check(data.at("ProvidedModule")==""&&data.at("ImportedModules")==Json::array()&&data.at("ImportedHeaderUnits")==Json::array(),"unsupported_module_dependency");
            Check(LocalPath(Text(data.at("Source")),Key(root))==key,"compiler_source_mismatch");
            const auto& inc=data.at("Includes");Check(inc.is_array()&&inc.size()<=4096,"include_bound");
            std::set<std::string> local,all;std::size_t external=0;
            for(const auto& v:inc)
            {
                const auto path=Text(v);const auto full=Key(Path(path));
                Check(all.insert(full).second,"duplicate_compiler_include");
                const auto rel=LocalPath(path,Key(root));
                if(rel.empty())++external;
                else{Check(rel!=key,"self_include");local.insert(rel);reverse[rel].insert(key);}
            }
            localEdges+=local.size();externalEdges+=external;Check(localEdges+externalEdges<=32768,"edge_bound");
            observations.push_back({{"source",key},{"report",report},{"reportBlake3",digest},{"localIncludes",local},{"externalIncludeCount",external}});
        }
        Json causes=Json::array();bool allMapped=true;
        std::set<std::string> distinct;
        for(const auto& path:changes)
        {
            const auto key=Lower(path);Check(SafePath(path)&&distinct.insert(key).second,"changed_path");
            std::set<std::string> owners;
            if(Source(key)&&unitNames.contains(key))owners.insert(key);
            if(Header(key)&&reverse.contains(key))owners=reverse.at(key);
            if(owners.empty())allMapped=false;
            affected.insert(owners.begin(),owners.end());causes.push_back({{"path",path},{"observedConsumers",owners}});
        }
        Json plan=nullptr;
        const auto& p=m.at("planner");
        if(!p.is_null())
        {
            Keys(p,{"buildIndex","testInventory"});
            const auto idx=Text(p.at("buildIndex"),512),tests=Text(p.at("testInventory"),512);
            Check(SafePath(idx)&&SafePath(tests),"planner_path");
            if(allMapped&&!affected.empty()&&affected.size()<=16)
            {
                Details::WorkspaceInspectionRequest request;
                request.Workspace=root;request.BatchPaths.assign(affected.begin(),affected.end());
                request.BuildIndex=idx;request.TestInventory=tests;request.BuildConfiguration=configuration;
                // Existing planner remains advisory; this is not authority to skip
                // unobserved translation units or full qualification.
                plan=Details::PlanIncrementalBuild(request,root).Fields;
            }
        }
        Json out={{"format","compiler-dependency-observation-v1"},{"status","observed"},{"exitCode",0},
            {"workspace",Key(root)},{"configuration",configuration},{"manifestBlake3",expected},
            {"scope","caller_selected_msvc_1_2_transitive_include_reports"},{"units",observations},
            {"localEdges",localEdges},{"externalEdges",externalEdges},{"evidenceBytes",reader.bytes},
            {"changedPaths",causes},{"observedAffectedSources",affected},{"allChangedPathsMapped",allMapped},
            {"candidateBuildPlan",plan},{"requiresFullQualification",true},{"freshnessVerified",false},{"coverageVerified",false},
            {"symbolResolution",false},{"approvalAuthority",false},{"workspaceChanged",false}};
        Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
#include "CompilerDependencyCapture.hpp"
#include "CompilerDependencyTransaction.hpp"
#include "CompilerDependencyPrepare.hpp"
#include "CompilerDependencyAudit.hpp"
#include "CompilerIncludeProbe.hpp"
#include "CompilerIncludeRevalidate.hpp"
#include "ManagedCMakeSources.hpp"
#include "ManagedCMakePrepare.hpp"
#include "WorkspaceChangeSnapshots.hpp"
#include "WorkspaceChangeCoordination.hpp"
#include "CoordinatedBuildPlan.hpp"
#include "CoordinatedBuildExecution.hpp"
#include "CoordinatedBuildCompletion.hpp"
#include "CoordinatedBuildPrepare.hpp"
#include "AdaptiveAgentLifecycle.hpp"
#include "AdaptiveAgentDispatch.hpp"
#include "AgentTaskEvidence.hpp"
#include "AgentTaskExecution.hpp"
#include "AgentTaskRunner.hpp"
#include "AgentTaskObservation.hpp"
#include "AgentQualification.hpp"
#include "AgentQualificationPackage.hpp"
#include "AgentEditPreparation.hpp"
#include "MaintenancePreparation.hpp"
#include "IncludeMaintenance.hpp"
#include "PersistentSourceIndex.hpp"
#include "ContextCatalog.hpp"
#include "BuildArtifactAudit.hpp"
#include "DebugArtifactIdentity.hpp"
#include "AgentWorkPackage.hpp"
#include "WorkflowProfile.hpp"
#include "AdaptiveSchedule.hpp"
#include "TestTelemetry.hpp"
#include "FreshBuildTelemetry.hpp"
#include "ManagedCMakeExecution.hpp"
#include "ManagedCMakeCompletion.hpp"
#include "CompilerFailureDiagnostics.hpp"
#include "CompilerFailureInvestigation.hpp"
#include "CompilerFailureCorrection.hpp"
    int Emit(const Json& j){std::cout<<j.dump()<<'\n';return std::cout?j.at("exitCode").get<int>():7;}
}
int wmain(int argc,wchar_t** argv)
{
    if(_setmode(_fileno(stdout),_O_BINARY)==-1)return 7;
    try
    {
        if((argc==8&&std::wstring_view(argv[1])==L"--prepare-failed-correction")||
            (argc==10&&std::wstring_view(argv[1])==L"--execute-failed-correction"))
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            const auto approval=argc==10?Ascii(argv[9]):std::string();
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&
                (argc==8||(std::wstring_view(argv[8])==L"--authorize-execution"&&Hex(approval))),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=argc==8?FailureCorrection::Prepare(root,manifest,digest):FailureCorrection::Run(root,manifest,digest,approval);return true;
            }),"workspace_unavailable");
            return Emit(result);
        }
        if((argc==8&&std::wstring_view(argv[1])==L"--investigate-failed-build")||
            (argc==12&&std::wstring_view(argv[1])==L"--revalidate-failed-build"))
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            const auto prior=argc==12?Ascii(argv[9]):std::string(),hash=argc==12?Ascii(argv[11]):std::string();
            Check(argc==8||(std::wstring_view(argv[8])==L"--report"&&std::wstring_view(argv[10])==L"--expect-report"&&
                SafePath(prior)&&Hex(hash)),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=FailureInvestigation::Run(root,manifest,digest,prior,hash);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--diagnose-failed-build")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=FailureDiagnostics::Run(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--complete-managed-cmake")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-completion","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),approval=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(approval),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ManagedCompletion::Run(root,manifest,digest,approval);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--execute-managed-cmake")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-execution","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),approval=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(approval),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ManagedExecution::Run(root,manifest,digest,approval);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--complete-coordinated-build")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-completion","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),approval=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(approval),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CoordinatedCompletion::Run(root,manifest,digest,approval);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--execute-coordinated-build")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-execution","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),approval=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(approval),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CoordinatedExecution::Run(root,manifest,digest,approval);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if((argc==10&&std::wstring_view(argv[1])==L"--run-observed-agent-task")||
            (argc==14&&std::wstring_view(argv[1])==L"--observe-agent-task"))
        {
            const bool execute=argc==10;
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);
            const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;
            if(execute)
            {
                Check(std::wstring_view(argv[8])==L"--authorize-observation"&&Hex(Ascii(argv[9])),"arguments");
                Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AgentTaskObservation::Execute(root,manifest,digest,Ascii(argv[9]));return true;}),"workspace_unavailable");
            }
            else
            {
                Check(std::wstring_view(argv[8])==L"--cursor"&&std::wstring_view(argv[10])==L"--wait-ms"&&
                    std::wstring_view(argv[12])==L"--mode","arguments");
                const auto cursor=Ascii(argv[9]),waitText=Ascii(argv[11]),mode=Ascii(argv[13]);
                Check(waitText.size()<=4&&waitText.find_first_not_of("0123456789")==waitText.npos&&(mode=="summary"||mode=="full"||mode=="output"),"arguments");
                const auto wait=std::stoul(waitText);Check(wait<=2000,"observation_wait_bound");
                Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AgentTaskObservation::Observe(root,manifest,digest,cursor,static_cast<unsigned>(wait),mode);return true;}),"workspace_unavailable");
            }
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--run-fresh-build-telemetry")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-build","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),auth=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(auth),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=FreshBuildTelemetry::Run(root,manifest,digest,auth);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--run-test-telemetry")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-tests","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),auth=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(auth),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=TestTelemetry::Run(root,manifest,digest,auth);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--advise-schedule")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AdaptiveSchedule::Run(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--compare-evidence-reuse")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=WorkflowProfile::CompareReuse(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--profile-workflow")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=WorkflowProfile::Run(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if((argc==10||argc==12)&&(std::wstring_view(argv[1])==L"--prepare-work-package"||
            std::wstring_view(argv[1])==L"--verify-work-package"))
        {
            const bool verify=std::wstring_view(argv[1])==L"--verify-work-package";
            Check(argc==10||(!verify&&std::wstring_view(argv[10])==L"--read-policy"&&
                (std::wstring_view(argv[11])==L"fresh"||std::wstring_view(argv[11])==L"reuse")),"arguments");
            const bool reuseBytes=argc==10||std::wstring_view(argv[11])==L"reuse";
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&
                std::wstring_view(argv[8])==(verify?L"--expect-package":L"--mode"),"arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),value=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&
                (verify?Hex(value):(value=="full"||value=="summary")),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=AgentWorkPackage::Run(root,manifest,digest,!verify&&value=="full",verify?value:std::string(),reuseBytes);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--prepare-include-maintenance")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=IncludeMaintenance::Run(root,manifest,digest,mode=="full");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&(std::wstring_view(argv[1])==L"--prepare-maintenance"||std::wstring_view(argv[1])==L"--prepare-mixed-maintenance"))
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=MaintenancePreparation::Run(root,manifest,digest,mode=="full",std::wstring_view(argv[1])==L"--prepare-mixed-maintenance");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--verify-debug-identity")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=DebugArtifactIdentity::Run(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--audit-build-artifacts")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=BuildArtifactAudit::Run(root,manifest,digest,mode=="full");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--prepare-context-catalog")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ContextCatalog::Run(root,manifest,digest,mode=="full");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if((argc==10||argc==12)&&std::wstring_view(argv[1])==L"--prepare-source-index")
        {
            Check(argc==10||(std::wstring_view(argv[10])==L"--read-policy"&&
                (std::wstring_view(argv[11])==L"fresh"||std::wstring_view(argv[11])==L"reuse")),"arguments");
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=PersistentSourceIndex::Run(root,manifest,digest,mode=="full",argc==10||std::wstring_view(argv[11])==L"reuse");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--prepare-agent-edit")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AgentEditPreparation::Run(root,manifest,digest,mode=="full");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&(std::wstring_view(argv[1])==L"--prepare-qualification"||
            std::wstring_view(argv[1])==L"--prepare-qualification-package"))
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--mode","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&(mode=="full"||mode=="summary"),"arguments");
            const bool package=std::wstring_view(argv[1])==L"--prepare-qualification-package";
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{
                result=package?AgentQualificationPackage::Run(root,manifest,digest,mode=="full"):
                    AgentQualification::Run(root,manifest,digest,mode=="full");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==10&&std::wstring_view(argv[1])==L"--run-agent-task")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-task","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);
            const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),approval=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(approval),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AgentTaskRunner::Run(root,manifest,digest,approval);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==12&&std::wstring_view(argv[1])==L"--dispatch-adaptive-agent")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--authorize-dispatch"&&
                std::wstring_view(argv[10])==L"--authorize-native","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);
            const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]),approval=Ascii(argv[9]),native=Ascii(argv[11]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest)&&Hex(approval)&&Hex(native),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AdaptiveDispatch::Run(root,manifest,digest,approval,native);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--observe-adaptive-agent")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=AdaptiveAgent::Step(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--prepare-coordinated-build")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CoordinatedPrepare::Prepare(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--plan-coordinated-build")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CoordinatedBuild::Plan(root,manifest,digest);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if((argc==8||argc==10)&&std::wstring_view(argv[1])==L"--coordinate-changes")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),digest=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(digest),"arguments");
            const auto next=argc==10?Ascii(argv[9]):std::string();
            Check(argc==8||(std::wstring_view(argv[8])==L"--next-observation"&&SafePath(next)),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ChangeCoordination::Poll(root,manifest,digest,next);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--snapshot-changes")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--scope"&&
                std::wstring_view(argv[6])==L"--expect-scope","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto scope=Ascii(argv[5]),hash=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(scope)&&Hex(hash),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ChangeSnapshots::Snapshot(root,scope,hash);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==12&&std::wstring_view(argv[1])==L"--diff-changes")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--before"&&
                std::wstring_view(argv[6])==L"--expect-before"&&std::wstring_view(argv[8])==L"--after"&&
                std::wstring_view(argv[10])==L"--expect-after","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto before=Ascii(argv[5]),bh=Ascii(argv[7]),after=Ascii(argv[9]),ah=Ascii(argv[11]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(before)&&SafePath(after)&&Hex(bh)&&Hex(ah),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ChangeSnapshots::Diff(root,before,bh,after,ah);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc>=14&&argc<=78&&argc%2==0&&std::wstring_view(argv[1])==L"--prepare-cmake")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--build-directory"&&
                std::wstring_view(argv[6])==L"--index"&&std::wstring_view(argv[8])==L"--target"&&
                std::wstring_view(argv[10])==L"--configuration"&&std::wstring_view(argv[12])==L"--source-root","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto build=Ascii(argv[5]),index=Ascii(argv[7]),
                target=Ascii(argv[9]),config=Ascii(argv[11]),sourceRoot=Ascii(argv[13]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(index),"arguments");
            std::vector<std::string> refs;
            for(int i=14;i<argc;i+=2){Check(std::wstring_view(argv[i])==L"--reference","arguments");refs.push_back(Ascii(argv[i+1]));}
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ManagedCMake::Prepare(root,build,index,target,config,sourceRoot,refs);return true;}),"workspace_unavailable");
            std::cout<<result.dump()<<'\n';return std::cout?0:7;
        }
        if(argc==12&&std::wstring_view(argv[1])==L"--revalidate-cmake")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest"&&std::wstring_view(argv[8])==L"--report"&&
                std::wstring_view(argv[10])==L"--expect-report","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),mh=Ascii(argv[7]),report=Ascii(argv[9]),rh=Ascii(argv[11]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&SafePath(report)&&Hex(mh)&&Hex(rh),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ManagedCMake::Revalidate(root,manifest,mh,report,rh);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--reconcile-cmake")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--manifest"&&
                std::wstring_view(argv[6])==L"--expect-manifest","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto manifest=Ascii(argv[5]),expected=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(expected),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=ManagedCMake::Run(root,manifest,expected);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==12&&std::wstring_view(argv[1])==L"--revalidate-includes")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--plan"&&
                std::wstring_view(argv[6])==L"--expect-plan"&&std::wstring_view(argv[8])==L"--report"&&
                std::wstring_view(argv[10])==L"--expect-report","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto plan=Ascii(argv[5]),ph=Ascii(argv[7]),report=Ascii(argv[9]),rh=Ascii(argv[11]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(plan)&&SafePath(report)&&Hex(ph)&&Hex(rh),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=IncludeProbe::Revalidate(root,plan,ph,report,rh);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if((argc>=14&&argc<=28&&argc%2==0&&std::wstring_view(argv[1])==L"--probe-includes")||
            (argc==12&&std::wstring_view(argv[1])==L"--discover-includes"))
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--plan"&&
                std::wstring_view(argv[6])==L"--expect-plan"&&std::wstring_view(argv[8])==L"--source"&&
                std::wstring_view(argv[10])==L"--symbol","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto path=Ascii(argv[5]),expected=Ascii(argv[7]);
            const auto source=Ascii(argv[9]),symbol=Ascii(argv[11]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(path)&&Hex(expected),"arguments");
            std::vector<std::string> candidates;
            for(int i=12;i<argc;i+=2){Check(std::wstring_view(argv[i])==L"--candidate","arguments");candidates.push_back(Ascii(argv[i+1]));}
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=IncludeProbe::Run(root,path,expected,source,symbol,candidates,std::wstring_view(argv[1])==L"--discover-includes");return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc>=14&&argc<=74&&argc%2==0&&std::wstring_view(argv[1])==L"--prepare-capture")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--inventory"&&
                std::wstring_view(argv[6])==L"--index"&&std::wstring_view(argv[8])==L"--mode"&&
                std::wstring_view(argv[10])==L"--timeout-ms"&&std::wstring_view(argv[12])==L"--parallel","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto inv=Ascii(argv[5]),index=Ascii(argv[7]),mode=Ascii(argv[9]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(inv)&&SafePath(index),"arguments");
            std::vector<std::string> refs;
            for(int i=14;i<argc;i+=2){Check(std::wstring_view(argv[i])==L"--reference","arguments");refs.push_back(Ascii(argv[i+1]));}
            const auto timeout=CaptureTransaction::Number(argv[11],1000,120000),parallel=CaptureTransaction::Number(argv[13],1,4);
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CaptureTransaction::Prepare(root,inv,index,mode,timeout,parallel,refs);return true;}),"workspace_unavailable");
            std::cout<<result.dump()<<'\n';return std::cout?0:7;
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--audit-capture-transaction")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--report"&&
                std::wstring_view(argv[6])==L"--expect-report","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto path=Ascii(argv[5]),expected=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(path)&&Hex(expected),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CaptureTransaction::Audit(root,path,expected);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&std::wstring_view(argv[1])==L"--build-capture")
        {
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==L"--plan"&&
                std::wstring_view(argv[6])==L"--expect-plan","arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto path=Ascii(argv[5]),expected=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(path)&&Hex(expected),"arguments");
            Json result;Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=CaptureTransaction::Run(root,path,expected);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        if(argc==8&&(std::wstring_view(argv[1])==L"--observe-capture"||std::wstring_view(argv[1])==L"--check-capture"))
        {
            const bool check=std::wstring_view(argv[1])==L"--check-capture";
            Check(std::wstring_view(argv[2])==L"--workspace"&&std::wstring_view(argv[4])==(check?L"--snapshot":L"--inventory")&&
                std::wstring_view(argv[6])==(check?L"--expect-snapshot":L"--expect-inventory"),"arguments");
            const auto rootText=Ascii(argv[3]);const Path root(rootText);const auto path=Ascii(argv[5]),expected=Ascii(argv[7]);
            Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(path)&&Hex(expected),"arguments");
            Json result;
            Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=check?CheckCapture(root,path,expected):Capture(root,path,expected);return true;}),"workspace_unavailable");
            return Emit(result);
        }
        Check(argc>=9&&argc<=39&&argc%2==1&&std::wstring_view(argv[1])==L"--workspace"&&
            std::wstring_view(argv[3])==L"--manifest"&&std::wstring_view(argv[5])==L"--expect-manifest","arguments");
        const auto rootText=Ascii(argv[2]);const Path root(rootText);const auto manifest=Ascii(argv[4]),expected=Ascii(argv[6]);
        Check(LocalAbsolute(rootText)&&root==root.lexically_normal()&&SafePath(manifest)&&Hex(expected),"arguments");
        std::vector<std::string> changes;
        for(int i=7;i<argc;i+=2){Check(std::wstring_view(argv[i])==L"--changed","arguments");changes.push_back(Ascii(argv[i+1]));}
        Check(changes.size()<=16,"changed_bound");Json result;
        Check(Gen::WithPinnedInspectionWorkspace(root,[&]{result=Run(root,manifest,expected,changes);return true;}),"workspace_unavailable");
        return Emit(result);
    }
    catch(const Refusal& e){return Emit({{"format","compiler-dependency-observation-v1"},{"status","refused"},{"exitCode",2},{"reason",e.reason},{"requiresFullQualification",true},{"approvalAuthority",false}});}
    catch(const Json::exception&){return Emit({{"format","compiler-dependency-observation-v1"},{"status","refused"},{"exitCode",2},{"reason","invalid_json"},{"requiresFullQualification",true},{"approvalAuthority",false}});}
    catch(...){return Emit({{"format","compiler-dependency-observation-v1"},{"status","failed"},{"exitCode",7},{"reason","observation_failure"},{"requiresFullQualification",true},{"approvalAuthority",false}});}
}
