// ABA-02a: bounded syntax-only differential compiler probes. No source edits.
namespace IncludeProbe
{
    using namespace CaptureTransaction;
    bool Identifier(std::string_view s)
    {
        const auto first=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';};
        return !s.empty()&&s.size()<=128&&first(s.front())&&std::all_of(s.begin(),s.end(),[&](char c){return first(c)||(c>='0'&&c<='9');});
    }
    bool Define(std::string_view s)
    {
        const auto eq=s.find('=');if(!Identifier(s.substr(0,eq)))return false;
        return eq==s.npos||(eq+1<s.size()&&s.size()<=256&&s.substr(eq+1).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+-." )==s.npos);
    }
    bool EnvEmpty(const wchar_t* name)
    {
        SetLastError(ERROR_SUCCESS);const auto n=GetEnvironmentVariableW(name,nullptr,0);
        return n==0&&(GetLastError()==ERROR_ENVVAR_NOT_FOUND||GetLastError()==ERROR_SUCCESS);
    }
    std::vector<std::string> Lines(std::string_view text)
    {
        std::vector<std::string> out;
        while(!text.empty())
        {
            const auto end=text.find('\n');auto s=text.substr(0,end);if(!s.empty()&&s.back()=='\r')s.remove_suffix(1);
            out.emplace_back(s);if(end==text.npos)break;text.remove_prefix(end+1);
        }
        return out;
    }
    std::string Slashes(std::string s){std::replace(s.begin(),s.end(),'\\','/');return Lower(s);}
    bool Included(const std::string& log,const Path& p)
    {
        constexpr std::string_view prefix="Note: including file:";
        for(const auto& line:Lines(log))if(line.starts_with(prefix))
        {
            auto rest=std::string_view(line).substr(prefix.size());while(!rest.empty()&&rest.front()==' ')rest.remove_prefix(1);
            if(Slashes(std::string(rest))==Key(p))return true;
        }
        return false;
    }
    std::string Diagnostic(const std::string& log,const Path& source,const std::string& symbol)
    {
        const auto prefix=Key(source)+"(";
        for(const auto& line:Lines(log))
        {
            if(!Slashes(line).starts_with(prefix))continue;
            const auto close=line.find(')',prefix.size());
            if(close==line.npos||close==prefix.size())continue;
            const auto location=line.substr(prefix.size(),close-prefix.size());
            if(location.find_first_not_of("0123456789,")!=location.npos)continue;
            const auto suffix=line.substr(close+1);
            for(const auto code:{"C2065","C3861"})
                if(line.size()<=2048&&suffix.starts_with(std::string(": error ")+code+": '"+symbol+"':"))return line;
        }
        return {};
    }
#include "CompilerIncludeDiscovery.hpp"
    Json Run(const Path& root,const std::string& planPath,const std::string& digest,
        const std::string& source,const std::string& symbol,std::vector<std::string> candidates,bool discover=false,const Json* prior=nullptr,const Json* failedBinding=nullptr)
    {
        Check(SafePath(source)&&Source(source)&&Identifier(symbol)&&(discover?candidates.empty():!candidates.empty()&&candidates.size()<=8),"include_probe_arguments");
        Check(EnvEmpty(L"CL")&&EnvEmpty(L"_CL_"),"include_probe_environment");
        Reader reader{root};const auto raw=reader.Read(planPath,ManifestCap);Check(Hash(raw)==digest,"transaction_plan_digest");
        const auto p=Parse(raw);Keys(p,{"format","mode","index","inventory","buildDirectory","cmakePath","cmakeBlake3","compilerBlake3",
            "codemodel","targetReply","references","timeoutMilliseconds","parallel"});
        Check(p.at("format")=="msvc-capture-build-plan-v2"&&p.at("mode")=="incremental","include_probe_plan_scope");
        const auto build=Text(p.at("buildDirectory"),512);Check(SafePath(build),"transaction_build_path");
        const auto& inv=p.at("inventory");(void)Pinned(reader,inv);
        const auto ip=Text(inv.at("path"),512),ih=Text(inv.at("blake3"),64);
        const auto before=Capture(root,ip,ih);
        const auto target=Text(before.at("target"),128),config=Text(before.at("configuration"),16);
        Check(target.front()!='-'&&Lower(ip).starts_with(Lower(build)+"/bf-dependencies/"),"include_probe_context");
        const auto prefix=Lower(build)+"/.cmake/api/v1/reply/";
        const auto& idx=p.at("index");const auto& m=p.at("codemodel");const auto& t=p.at("targetReply");
        for(const auto* ref:{&idx,&m,&t})Check(Lower(Text(ref->at("path"),512)).starts_with(prefix),"transaction_reply_path");
        const auto indexPath=Text(idx.at("path"),512),modelPath=Text(m.at("path"),512);
        const auto leaf=IndexedModel(Parse(Pinned(reader,idx)),Text(p.at("cmakePath")));
        Check(modelPath==(Path(indexPath).parent_path()/Path(leaf)).generic_string(),"transaction_index_context");
        const auto model=Parse(Pinned(reader,m)),reply=Parse(Pinned(reader,t));
        Coverage(root,build,before,model,reply,Text(t.at("path"),512));
        const auto& refs=p.at("references");std::set<std::string> names;
        Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"transaction_reference_bound");
        for(const auto& ref:refs){(void)Pinned(reader,ref);Check(names.insert(Lower(Text(ref.at("path"),512))).second,"transaction_reference");}
        Check(names.contains("cmakelists.txt")&&names.contains(Lower(build)+"/cmakecache.txt"),"transaction_required_reference");
        (void)UInt(p.at("timeoutMilliseconds"),1000,120000);(void)UInt(p.at("parallel"),1,4);
        if(prior)
        {
            Check(prior->at("workspace")==Key(root)&&prior->at("captureBlake3")==Hash(before.dump())&&
                prior->at("target")==target&&prior->at("configuration")==config&&
                prior->at("selectedLocalInputBlake3")==before.at("localInputBlake3"),"include_revalidation_context_changed");
        }
        const auto sourceKey=Lower(source);
        Check(before.at("localInputBlake3").contains(sourceKey),"include_probe_source");
        const auto checkWatched=[&](const Json& observed){
            if(!failedBinding)return;
            Check(observed.is_object(),"investigation_input_shape");
            const auto& watched=failedBinding->at("watched");
            for(const auto& item:observed.items())
                Check(watched.contains(item.key())&&watched.at(item.key())==item.value(),"investigation_unwatched_input");
        };
        if(failedBinding)
        {
            Check(failedBinding->at("sourceBlake3")==before.at("localInputBlake3").at(sourceKey)&&
                failedBinding->at("configuration")==config&&failedBinding->at("project")==Lower(Text(before.at("project"),512)),
                "investigation_compiler_binding");
            checkWatched(before.at("localInputBlake3"));
        }
        const Json* group=nullptr;
        for(const auto& s:reply.at("sources"))if(Lower(Text(s.at("path"),512))==sourceKey&&s.contains("compileGroupIndex"))
        {
            Check(!group,"include_probe_source");group=&reply.at("compileGroups").at(UInt(s.at("compileGroupIndex"),0,127));
        }
        Check(group&&group->at("language")=="CXX","include_probe_source");
        Check(!group->contains("precompileHeaders")&&!group->contains("sysroot"),"include_probe_flags");
        std::vector<std::wstring> args={L"/nologo",L"/Zs",L"/FC",L"/diagnostics:classic",L"/showIncludes"};
        const auto add=[&](const std::string& value){args.push_back(Path(value).wstring());Check(args.size()<=128,"include_probe_flags");};
        const std::set<std::string> allowed={"/EHsc","/O2","/Od","/Ob0","/Ob1","/Ob2","/MD","/MDd","/MT","/MTd",
            "/W0","/W1","/W2","/W3","/W4","/WX","/permissive-","/Zc:__cplusplus","/RTC1","/Zi","/Z7",
            "/std:c++14","/std:c++17","/std:c++20","/std:c++latest","/fp:strict","/fp:precise"};
        bool capturePath=false;
        for(const auto& f:group->at("compileCommandFragments"))
        {
            const auto fragment=Text(f.at("fragment"));
            if(capturePath)
            {
                // CMake quotes absolute codemodel paths that contain spaces.
                const auto capturedDependencyPath=
                    fragment.size()>=2&&fragment.front()=='"'&&fragment.back()=='"'
                        ? fragment.substr(1,fragment.size()-2) : fragment;
                Check(LocalAbsolute(capturedDependencyPath)&&Key(Path(capturedDependencyPath))==Key(root/Path(ip).parent_path()),"include_probe_flags");
                capturePath=false;continue;
            }
            std::istringstream stream(fragment);std::string token;
            while(stream>>token)
            {
                if(token.front()=='-')token.front()='/';
                if(token=="/sourceDependencies"){Check(fragment==token,"include_probe_flags");capturePath=true;continue;}
                Check(allowed.contains(token)||(token.starts_with("/D")&&Define(std::string_view(token).substr(2))),"include_probe_flags");
                // Debug info flags are immaterial to syntax checking and may
                // request a PDB. Never forward output-producing options.
                if(token!="/Zi"&&token!="/Z7")add(token);
            }
        }
        Check(!capturePath,"include_probe_flags");
        if(group->contains("defines"))for(const auto& v:group->at("defines"))
        {const auto s=Text(v.at("define"),256);Check(Define(s),"include_probe_flags");add("/D"+s);}
        std::vector<std::string> includes;
        if(group->contains("includes"))for(const auto& v:group->at("includes"))
        {
            const auto s=Text(v.at("path"));const auto rel=LocalPath(s,Key(root));
            Check(!rel.empty()&&SafePath(rel)&&(!v.contains("isSystem")||v.at("isSystem")==false),"include_probe_include_scope");
            Check(Gen::WithPinnedInspectionWorkspace(root/Path(rel),[]{return true;}),"include_probe_include_scope");
            includes.push_back(rel);add("/I"+s);
        }
        Check(!includes.empty()&&includes.size()<=32,"include_probe_include_scope");
        const auto compilerPath=Text(before.at("compilerPathDeclaration")),compilerHash=Text(p.at("compilerBlake3"),64);
        Check(Hex(compilerHash),"transaction_image_digest");Image compiler(compilerPath,compilerHash,"cl.exe");
        Discovery discovery;
        if(discover)
        {
            discovery=Discover(root,includes,symbol);candidates=discovery.candidates;
            checkWatched(Json(discovery.hashes));
            if(prior)Check(prior->at("discovery").at("headerBlake3")==Json(discovery.hashes)&&
                prior->at("discovery").at("matches")==discovery.matches,"include_revalidation_headers_changed");
        }
        std::map<std::string,std::string> candidateHashes;Json choices=Json::array();
        for(const auto& candidate:candidates)
        {
            Check(SafePath(candidate)&&Header(candidate),"include_probe_candidate");
            const auto key=Lower(candidate);
            Check(candidateHashes.emplace(key,Hash(reader.Read(candidate,ReportCap))).second,"include_probe_candidate");
            std::set<std::string> spellings;
            for(const auto& inc:includes)if(key.starts_with(inc+"/"))spellings.insert(candidate.substr(inc.size()+1));
            Check(spellings.size()==1&&SafePath(*spellings.begin()),"include_probe_candidate_scope");
            choices.push_back({{"path",candidate},{"blake3",candidateHashes.at(key)},{"spelling",*spellings.begin()}});
        }
        const auto cwd=root/Path(Text(before.at("project"),512)).parent_path();
        const auto absolute=root/Path(source);
        const auto deadline=Clock::now()+std::chrono::seconds(60);
        std::set<std::string> observedLocalIncludes;
        Reader includeReader{root};
        const auto bindObservedIncludes=[&](const std::string& log){
            if(!failedBinding)return;
            constexpr std::string_view prefix="Note: including file:";
            const auto& watched=failedBinding->at("watched");
            std::size_t count=0;
            for(const auto& line:Lines(log))if(line.starts_with(prefix))
            {
                Check(++count<=4096,"investigation_include_observation_bound");
                auto rest=std::string_view(line).substr(prefix.size());
                while(!rest.empty()&&rest.front()==' ')rest.remove_prefix(1);
                const auto local=LocalPath(std::string(rest),Key(root));
                if(local.empty())continue;
                Check(watched.contains(local),"investigation_unwatched_include");
                if(observedLocalIncludes.insert(local).second)
                    Check(watched.at(local)==Hash(includeReader.Read(local,ReportCap)),"investigation_include_changed");
            }
        };
        const auto execute=[&](const std::string& spelling,std::string& log)
        {
            auto command=args;if(!spelling.empty())command.push_back(Path("/FI"+spelling).wstring());command.push_back(absolute.wstring());
            const auto remaining=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
            Check(remaining>=1000,"include_probe_budget");
            Json result;
            Check(Gen::WithPinnedInspectionWorkspace(cwd,[&]{result=ExecuteLiteral(cwd,compiler,command,static_cast<unsigned>(std::min<std::int64_t>(remaining,10000)),&log);return true;}),"include_probe_context");
            Check(result.at("jobTerminatedProcesses")==0,"include_probe_process");
            bindObservedIncludes(log);
            return result;
        };
        std::string log;const auto baseline=execute("",log);
        const auto diagnostic=Diagnostic(log,absolute,symbol);
        Check(baseline.at("rootExitCode")!=0&&!diagnostic.empty(),"include_probe_missing_symbol_not_reproduced");
        if(failedBinding)
        {
            const auto open=diagnostic.find('('),close=diagnostic.find(')',open);
            Check(open!=diagnostic.npos&&close!=diagnostic.npos,"investigation_reproduction");
            const auto location=diagnostic.substr(open+1,close-open-1);
            const auto expected=std::to_string(failedBinding->at("line").get<unsigned>());
            const auto code=Text(failedBinding->at("code"),5);
            unsigned errorLines=0;
            for(const auto& row:Lines(log))
            {
                const auto lower=Lower(row);
                if(lower.find("error ")!=lower.npos||lower.find("error:")!=lower.npos)++errorLines;
            }
            Check((location==expected||location.starts_with(expected+","))&&
                diagnostic.substr(close+1).starts_with(": error "+code+": ")&&errorLines==1,
                "investigation_reproduction");
        }
        Json trials=Json::array();unsigned passed=0;Json suggestion=nullptr;
        for(const auto& c:choices)
        {
            const auto path=Text(c.at("path"),512),spelling=Text(c.at("spelling"),512);
            const bool previouslyIncluded=Included(log,root/Path(path));std::string trialLog;
            const auto result=execute(spelling,trialLog);const bool observed=Included(trialLog,root/Path(path));
            const bool success=!previouslyIncluded&&observed&&result.at("rootExitCode")==0;
            trials.push_back({{"candidate",c},{"execution",result},{"candidatePreviouslyObserved",previouslyIncluded},{"candidateIncludeObserved",observed},{"syntaxPassed",success}});
            if(success){++passed;suggestion=c;}
        }
        Reader post{root};Check(Hash(post.Read(planPath,ManifestCap))==digest,"transaction_plan_changed");
        for(const auto* ref:{&inv,&idx,&m,&t})(void)Pinned(post,*ref);for(const auto& ref:refs)(void)Pinned(post,ref);
        Check(Capture(root,ip,ih)==before,"include_probe_inputs_changed");
        for(const auto& c:choices)Check(Hash(post.Read(Text(c.at("path"),512),ReportCap))==c.at("blake3").get<std::string>(),"include_probe_inputs_changed");
        if(passed!=1)suggestion=nullptr;
        Json result={{"format","msvc-include-probe-v1"},{"status",passed==1?"unique_tested_candidate":passed?"ambiguous":"no_candidate"},
            {"exitCode",0},{"planBlake3",digest},{"target",target},{"configuration",config},{"source",source},{"symbol",symbol},
            {"sourceBlake3",before.at("localInputBlake3").at(sourceKey)},{"selectedLocalInputBlake3",before.at("localInputBlake3")},{"compilerImage",compiler.Identity()},{"baseline",baseline},{"diagnostic",diagnostic},{"trials",trials},{"passedCandidates",passed},
            {"suggestion",suggestion},{"scope","syntax_only_forced_include_in_selected_reconstructed_codemodel_context"},
            {"candidateSearchComplete",false},{"sourceInsertionVerified",false},{"workspaceSourceEditsPerformed",false},{"completeSymbolOwnershipVerified",false},{"actualBuildContextVerified",false},
            {"requiresFullQualification",true},{"approvalAuthority",false}};
        if(discover)
        {
            const auto recheck=Discover(root,includes,symbol);
            Check(recheck.hashes==discovery.hashes&&recheck.matches==discovery.matches,"include_discovery_changed");
            result["format"]="msvc-include-discovery-v2";
            result["workspace"]=Key(root);result["captureBlake3"]=Hash(before.dump());
            result["discovery"]={{"scope","bounded_selected_local_include_roots_lexical_declarations"},{"headerBlake3",discovery.hashes},{"matches",discovery.matches}};
            result["preview"]=passed==1?Preview(root,source,Text(result.at("sourceBlake3"),64),suggestion):Json(nullptr);
        }
        if(failedBinding)result["failedBuildObservedLocalIncludes"]=observedLocalIncludes;
        Check(result.dump().size()<=OutputCap,"output_bound");return result;
    }
}
