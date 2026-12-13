// ABA-05b.1: explicitly authorized, trusted existing CMake build directory.
// Default build plus all registered tests, never narrowing from advisory evidence.
namespace CoordinatedExecution
{
    using namespace CaptureTransaction;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    std::string CacheValue(const std::string& raw,const std::string& key)
    {
        std::istringstream in(raw);std::string line,result;unsigned n=0;
        while(std::getline(in,line))
        {
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            if(line.starts_with(key+"=")){result=line.substr(key.size()+1);++n;}
        }
        Check(n==1&&!result.empty(),"coordinated_execution_cache");return result;
    }
    std::set<std::string> TestNames(const Json& inventory,const std::string& config)
    {
        Check(inventory.at("kind")=="ctestInfo"&&inventory.at("version").at("major")==1,"coordinated_execution_tests");
        const auto& rows=inventory.at("tests");Check(rows.is_array()&&!rows.empty()&&rows.size()<=256,"coordinated_execution_tests");
        std::set<std::string> names;
        for(const auto& row:rows)
        {
            const auto name=Text(row.at("name"),128);
            Check(ManagedCMake::Name(name)&&names.insert(name).second&&row.at("config")==config&&
                row.at("command").is_array()&&!row.at("command").empty(),"coordinated_execution_tests");
            for(const auto& prop:row.at("properties"))
            {
                // These can allow success without ordinary execution.
                const auto p=Text(prop.at("name"),128);
                Check(p!="DISABLED"&&p!="SKIP_RETURN_CODE"&&p!="SKIP_REGULAR_EXPRESSION","coordinated_execution_test_skip_policy");
            }
        }
        return names;
    }
    bool Passed(const std::string& log,const std::set<std::string>& names)
    {
        // CTest's normal sequential console output, not arbitrary test output
        // authentication. Require one ordinary Passed row per named test.
        std::istringstream in(log);std::string line;std::set<std::string> found;unsigned summaries=0;
        const auto summary="100% tests passed, 0 tests failed out of "+std::to_string(names.size());
        while(std::getline(in,line))
        {
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            if(line==summary){++summaries;continue;}
            const auto first=line.find_first_not_of(' ');
            if(first==line.npos||line[first]<'0'||line[first]>'9')continue;
            const auto pos=line.find(" Test #",first);if(pos==line.npos)continue;
            const auto colon=line.find(": ",pos);if(colon==line.npos)return false;
            const auto end=line.find(' ',colon+2);if(end==line.npos)return false;
            const auto name=line.substr(colon+2,end-colon-2);
            if(!names.contains(name)||!found.insert(name).second||line.find(" Passed ",end)==line.npos)return false;
        }
        return summaries==1&&found==names;
    }
    constexpr std::size_t RetainedLogCap=256*1024;
    std::string EncodeLog(std::string_view raw)
    {
        constexpr char hex[]="0123456789abcdef";std::string out;out.reserve(raw.size()*2);
        for(unsigned char c:raw){out.push_back(hex[c>>4]);out.push_back(hex[c&15]);}return out;
    }
    std::set<std::string> ArtifactPaths(const Path& root,const std::string& build,const Json& inventory)
    {
        std::set<std::string> paths;
        for(const auto& row:inventory.at("tests"))
        {
            const auto& command=row.at("command");
            Check(command.size()==1,"completion_direct_test_required");
            const auto path=LocalPath(Text(command.at(0)),Key(root));
            Check(SafePath(path)&&path.starts_with(Lower(build)+"/")&&path.ends_with(".exe"),"completion_direct_test_required");
            paths.insert(path);Check(paths.size()<=32,"completion_artifact_bound");
        }
        return paths;
    }
    Json Artifacts(const Path& root,const std::set<std::string>& paths)
    {
        Reader reader{root};Json out=Json::array();
        for(const auto& p:paths)
        {
            const auto raw=reader.Read(p,ReportCap);Check(!raw.empty(),"completion_artifact_empty");
            out.push_back({{"path",p},{"bytes",raw.size()},{"blake3",Hash(raw)}});
        }
        return out;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorized,const std::function<void()>& guard={})
    {
        Check(digest==authorized,"coordinated_execution_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"coordinated_execution_manifest_digest");const auto m=Parse(raw);
        Keys(m,{"format","mode","request","reviewedPlan","buildDirectory","index","codemodel","testInventory",
            "cmakePath","cmakeBlake3","ctestPath","ctestBlake3","references","timeoutMilliseconds","parallel"});
        const bool retain=m.at("format")=="coordinated-build-execution-v2";
        Check((retain||m.at("format")=="coordinated-build-execution-v1")&&m.at("mode")=="default_build_all_tests","coordinated_execution_mode");
        const auto request=DecodeRef(m.at("request")),review=DecodeRef(m.at("reviewedPlan"));
        const auto plan=Parse(Read(reader,review,OutputCap),16,160000);
        Check(plan==CoordinatedBuild::Plan(root,request.path,request.digest),"coordinated_execution_review_stale");
        Check(plan.at("status")=="candidate_build_review"||plan.at("status")=="full_build_review","coordinated_execution_disposition");
        const auto config=Text(plan.at("configuration"),16),build=Text(m.at("buildDirectory"),512);
        Check(SafePath(build),"coordinated_execution_build");
        const auto index=DecodeRef(m.at("index")),model=DecodeRef(m.at("codemodel")),tests=DecodeRef(m.at("testInventory"));
        const auto cmakePath=Text(m.at("cmakePath")),ctestPath=Text(m.at("ctestPath"));
        const auto prefix=build+"/.cmake/api/v1/reply/";
        Check(index.path.starts_with(prefix)&&Path(index.path).parent_path()==Path(prefix.substr(0,prefix.size()-1))&&
            Path(index.path).filename().string().starts_with("index-")&&
            model.path==prefix+IndexedModel(Parse(Read(reader,index,ReportCap)),cmakePath),"coordinated_execution_index");
        const auto modelData=Parse(Read(reader,model,ReportCap));
        Check(modelData.at("kind")=="codemodel"&&modelData.at("version").at("major")==2&&
            Key(Path(Text(modelData.at("paths").at("source"))))==Key(root)&&
            Key(Path(Text(modelData.at("paths").at("build"))))==Key(root/Path(build)),"coordinated_execution_model");
        unsigned configurations=0;
        for(const auto& c:modelData.at("configurations"))if(c.at("name")==config)++configurations;
        Check(configurations==1,"coordinated_execution_configuration");
        const auto requestData=Parse(Read(reader,request,ManifestCap));
        if(!requestData.at("dependency").is_null())
        {
            const auto dependency=Parse(Read(reader,DecodeRef(requestData.at("dependency")),ManifestCap));
            if(!dependency.at("planner").is_null())
                Check(dependency.at("planner").at("buildIndex")==index.path&&dependency.at("planner").at("testInventory")==tests.path,
                    "coordinated_execution_context_mismatch");
        }
        for(const auto& ref:requestData.at("managed"))
        {
            const auto managed=Parse(Read(reader,DecodeRef(ref),ManifestCap));
            Check(managed.at("buildDirectory")==build&&managed.at("index")==m.at("index")&&managed.at("codemodel")==m.at("codemodel"),
                "coordinated_execution_context_mismatch");
        }
        const auto inventory=Parse(Read(reader,tests,ReportCap));const auto names=TestNames(inventory,config);
        const auto artifacts=retain?ArtifactPaths(root,build,inventory):std::set<std::string>{};
        const auto coord=DecodeRef(plan.at("coordination")),changeReport=DecodeRef(plan.at("changeReport"));
        const auto report=Parse(Read(reader,changeReport,OutputCap),16,160000);
        const auto snapshot=Parse(report.at("liveSnapshotBytes").get<std::string>(),16,160000);
        const auto scopeRef=DecodeRef(report.at("scope"));
        const auto scope=ChangeSnapshots::DecodeScope(Parse(snapshot.at("scopeBytes").get<std::string>()));
        for(const auto& path:{manifest,request.path,review.path,tests.path})ChangeCoordination::Outside(scope,path);
        // Reject watched build descendants, including outputs that may be created.
        for(const auto& watch:scope.roots)
        {
            const auto b=Lower(build),w=Lower(watch.path);
            Check(!(b==w||ChangeSnapshots::Descendant(w,b)||
                (watch.recursive&&ChangeSnapshots::Descendant(b,w)&&!ChangeSnapshots::Excluded(scope,build))),
                "coordinated_execution_build_watched");
        }
        const auto& extra=m.at("references");Check(extra.is_array()&&!extra.empty()&&extra.size()<=32,"coordinated_execution_reference_bound");
        std::map<std::string,std::string> refs;std::vector<ChangeCoordination::Ref> all{request,review,index,model,tests,coord,changeReport,scopeRef};
        for(const auto& v:extra)
        {
            const auto ref=DecodeRef(v);Check(!refs.contains(Lower(ref.path)),"coordinated_execution_duplicate");
            refs.emplace(Lower(ref.path),Read(reader,ref,ReportCap));all.push_back(ref);
        }
        Check(refs.contains("cmakelists.txt")&&refs.contains(Lower(build+"/CMakeCache.txt")),"coordinated_execution_required_reference");
        const auto& cache=refs.at(Lower(build+"/CMakeCache.txt"));
        Check(Key(Path(CacheValue(cache,"CMAKE_HOME_DIRECTORY:INTERNAL")))==Key(root)&&
            Key(Path(CacheValue(cache,"CMAKE_CACHEFILE_DIR:INTERNAL")))==Key(root/Path(build))&&
            Key(Path(CacheValue(cache,"CMAKE_COMMAND:INTERNAL")))==Key(Path(cmakePath))&&
            Key(Path(CacheValue(cache,"CMAKE_CTEST_COMMAND:INTERNAL")))==Key(Path(ctestPath))&&
            CacheValue(cache,"CMAKE_GENERATOR:INTERNAL")=="Visual Studio 17 2022","coordinated_execution_cache");
        const auto timeout=UInt(m.at("timeoutMilliseconds"),1000,120000),parallel=UInt(m.at("parallel"),1,4);
        const auto ch=Text(m.at("cmakeBlake3"),64),th=Text(m.at("ctestBlake3"),64);
        Check(Hex(ch)&&Hex(th),"transaction_image_digest");
        Image cmake(cmakePath,ch,"cmake.exe"),ctest(ctestPath,th,"ctest.exe");
        const auto check=[&]{
            if(guard)guard();
            Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"coordinated_execution_manifest_changed");
            for(const auto& ref:all)(void)Read(post,ref,OutputCap);
            Check(ChangeSnapshots::Snapshot(root,scopeRef.path,scopeRef.digest)==snapshot,"coordinated_execution_inputs_changed");
        };
        check();
        Json out={{"format","coordinated-build-execution-result-v1"},{"status","execution_failed"},{"exitCode",8},
            {"manifestBlake3",digest},{"reviewedPlan",m.at("reviewedPlan")},{"configuration",config},{"buildDirectory",build},
            {"mode","default_build_all_tests"},{"cmakeImage",cmake.Identity()},{"ctestImage",ctest.Identity()},
            {"stages",Json::array()},{"registeredTests",names.size()},{"ordinaryPassRowsVerified",false},
            {"selectedInputsMatchedAfter",false},{"defaultBuildAndRegisteredTestsPassed",false},
            {"requiresFullQualification",true},{"executionAuthenticated",false},{"approvalAuthority",false},{"baselineAdvanced",false}};
        if(retain)
        {
            out["format"]="coordinated-build-execution-result-v2";out["workspace"]=Key(root);
            out["liveSnapshotBlake3"]=plan.at("liveSnapshotBlake3");out["retainedLogs"]=Json::array();
            out["testArtifacts"]=nullptr;out["completionEvidenceReady"]=false;
        }
        std::size_t retainedBytes=0;Json builtArtifacts;
        const auto start=Clock::now();
        const auto stage=[&](const char* name,const Image& image,const std::vector<std::wstring>& args,std::string* log=nullptr){
            if(guard)guard();
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
            Check(elapsed<timeout,"coordinated_execution_deadline");
            out["activeStage"]=name;
            std::string localLog;
            auto* capture=retain?(log?log:&localLog):log;
            const auto result=ExecuteLiteral(root,image,args,static_cast<unsigned>(timeout-elapsed),capture);
            out["stages"].push_back({{"name",name},{"execution",result}});
            if(retain)
            {
                Check(capture->size()<=RetainedLogCap-retainedBytes,"completion_log_bound");
                retainedBytes+=capture->size();out["retainedLogs"].push_back({{"stage",name},{"hex",EncodeLog(*capture)}});
            }
            Check(result.at("rootExitCode")==0&&result.at("jobTerminatedProcesses")==0,"coordinated_execution_stage_failed");
        };
        const auto buildPath=(root/Path(build)).wstring(),cfg=Path(config).wstring();
        const std::vector<std::wstring> listArgs={L"--test-dir",buildPath,L"-C",cfg,L"--show-only=json-v1"};
        const auto list=[&](const char* name){
            std::string log;stage(name,ctest,listArgs,&log);Check(Parse(log,16,160000)==inventory,"coordinated_execution_test_inventory_changed");
        };
        try
        {
            Check(Gen::WithPinnedInspectionWorkspace(root/Path(build),[&]{
                list("inventory_before");check();
                stage("default_build",cmake,{L"--build",buildPath,L"--config",cfg,L"--parallel",std::to_wstring(parallel)});
                check();list("inventory_after_build");check();
                if(retain)builtArtifacts=Artifacts(root,artifacts);
                std::string log;stage("all_registered_tests",ctest,{L"--test-dir",buildPath,L"-C",cfg,L"--parallel",L"1",
                    L"--no-tests=error",L"--output-on-failure"},&log);
                Check(Passed(log,names),"coordinated_execution_pass_rows");
                out["ordinaryPassRowsVerified"]=true;check();list("inventory_after_tests");check();
                if(retain)
                {
                    Check(Artifacts(root,artifacts)==builtArtifacts,"completion_artifacts_changed");
                    out["testArtifacts"]=builtArtifacts;out["completionEvidenceReady"]=true;
                }
                out["selectedInputsMatchedAfter"]=true;
                return true;
            }),"coordinated_execution_build_unavailable");
            out["status"]="default_build_and_tests_passed";out["exitCode"]=0;out["defaultBuildAndRegisteredTestsPassed"]=true;
        }
        catch(const Refusal& e){out["reason"]=e.reason;out["failedStage"]=out.value("activeStage",Json(nullptr));out["timeoutCleanupConfirmed"]=std::string_view(e.reason)=="transaction_timeout";}
        catch(const Json::exception&){out["reason"]="coordinated_execution_invalid_stage_json";out["failedStage"]=out.value("activeStage",Json(nullptr));}
        out["activeStage"]=nullptr;
        Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
