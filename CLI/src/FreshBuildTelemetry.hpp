// WA22b: isolated fresh-tree experiment; never modifies an existing build.
namespace FreshBuildTelemetry
{
    using namespace CaptureTransaction;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& auth)
    {
        Check(digest==auth,"fresh_build_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"fresh_build_manifest");
        const auto m=Parse(raw);
        Keys(m,{"format","workspace","buildDirectory","configuration","cmakePath","cmakeBlake3","ctestPath","ctestBlake3","references","parallel","timeoutMilliseconds","resources"});
        Check(m.at("format")=="fresh-build-telemetry-v1"&&m.at("workspace")==Key(root),"fresh_build_scope");
        const auto build=Text(m.at("buildDirectory"),64),cfg=Text(m.at("configuration"),16);
        Check(build.starts_with("wa22-build-")&&ManagedCMake::Name(build)&&SafePath(build)&&
            (cfg=="Release"||cfg=="Debug"),"fresh_build_scope");
        const auto path=root/Path(build);
        const auto parallel=UInt(m.at("parallel"),1,4),timeout=UInt(m.at("timeoutMilliseconds"),1000,120000);
        const auto& policy=m.at("resources");
        Keys(policy,{"reservedLogicalProcessors","reservedMemoryMiB","memoryMiBPerSlot"});
        const auto rcpu=UInt(policy.at("reservedLogicalProcessors"),0,256),rmem=UInt(policy.at("reservedMemoryMiB"),0,1048576),
            slot=UInt(policy.at("memoryMiBPerSlot"),64,65536);
        const auto& refs=m.at("references");Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"fresh_build_reference_bound");
        std::set<std::string> seen{Lower(manifest)};
        std::vector<ChangeCoordination::Ref> pins;
        for(const auto& v:refs)
        {
            const auto ref=DecodeRef(v);
            Check(seen.insert(Lower(ref.path)).second&&!Lower(ref.path).starts_with(Lower(build)+"/"),"fresh_build_alias");
            (void)Read(reader,ref,ReportCap);pins.push_back(ref);
        }
        Check(seen.contains("cmakelists.txt"),"fresh_build_required_reference");
        const auto guard=[&]{
            Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"fresh_build_manifest_changed");
            for(const auto& ref:pins)(void)Read(post,ref,ReportCap);
        };
        Image cmake(Text(m.at("cmakePath")),Text(m.at("cmakeBlake3"),64),"cmake.exe"),
            ctest(Text(m.at("ctestPath")),Text(m.at("ctestBlake3"),64),"ctest.exe");
        Check(Hex(Text(m.at("cmakeBlake3"),64))&&Hex(Text(m.at("ctestBlake3"),64))&&
            Key(cmake.path.parent_path())==Key(ctest.path.parent_path()),"fresh_build_tool_scope");
        const auto resource=[&]{
            SYSTEM_INFO sys{};GetSystemInfo(&sys);MEMORYSTATUSEX mem{};mem.dwLength=sizeof(mem);
            Check(sys.dwNumberOfProcessors>0&&GlobalMemoryStatusEx(&mem),"fresh_build_resource");
            const auto cpu=static_cast<std::uint64_t>(sys.dwNumberOfProcessors),available=mem.ullAvailPhys/(1024*1024);
            return Json{{"logicalProcessors",cpu},{"availablePhysicalMiB",available},
                {"allowedParallel",std::min({std::uint64_t(4),cpu>rcpu?cpu-rcpu:0,available>rmem?(available-rmem)/slot:0})}};
        };
        guard();const auto before=resource();Check(before.at("allowedParallel").get<unsigned>()>=parallel,"fresh_build_resource_budget");
        // Atomic exclusive creation: never reuse, clean, replace or remove any tree.
        Check(CreateDirectoryW(path.c_str(),nullptr)!=FALSE,"fresh_build_destination_exists_or_unavailable");
        const auto start=Clock::now();Json stages=Json::array(),artifacts=nullptr,inventory=nullptr,failedProcess=nullptr,activeStage=nullptr;
        const auto stage=[&](const char* name,const Image& image,const std::vector<std::wstring>& args){
            activeStage=name;guard();const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
            Check(elapsed<timeout,"fresh_build_deadline");
            std::string log;Json metrics;
            const auto execution=ExecuteLiteral(root,image,args,static_cast<unsigned>(timeout-elapsed),&log,&metrics,&failedProcess);
            Check(log.size()<=64*1024,"fresh_build_log_bound");
            stages.push_back({{"name",name},{"execution",execution},{"telemetry",metrics},{"logHex",CoordinatedExecution::EncodeLog(log)}});
            Check(execution.at("rootExitCode")==0&&execution.at("jobTerminatedProcesses")==0,"fresh_build_stage_failed");return log;
        };
        const auto bp=path.wstring(),config=Path(cfg).wstring();
        Json buildResources=nullptr;std::string status="fresh_build_failed",reason;
        try
        {
            Check(Gen::WithPinnedInspectionWorkspace(path,[&]{
                stage("configure",cmake,{L"-S",root.wstring(),L"-B",bp,L"-G",L"Visual Studio 17 2022",L"-A",L"x64"});
                buildResources=resource();Check(buildResources.at("allowedParallel").get<unsigned>()>=parallel,"fresh_build_resource_budget");
                stage("default_build",cmake,{L"--build",bp,L"--config",config,L"--parallel",std::to_wstring(parallel),L"--",L"/nodeReuse:false"});
                const std::vector<std::wstring> list={L"--test-dir",bp,L"-C",config,L"--show-only=json-v1"};
                inventory=Parse(stage("inventory_before_tests",ctest,list),16,160000);
                const auto names=CoordinatedExecution::TestNames(inventory,cfg);
                const auto paths=CoordinatedExecution::ArtifactPaths(root,build,inventory);
                artifacts=CoordinatedExecution::Artifacts(root,paths);
                const auto log=stage("all_tests",ctest,{L"--test-dir",bp,L"-C",config,L"--parallel",L"1",L"--no-tests=error",L"--output-on-failure"});
                Check(CoordinatedExecution::Passed(log,names),"fresh_build_pass_rows");
                Check(Parse(stage("inventory_after_tests",ctest,list),16,160000)==inventory&&
                    CoordinatedExecution::Artifacts(root,paths)==artifacts,"fresh_build_test_context_changed");
                guard();return true;
            }),"fresh_build_workspace_unavailable");
            status="fresh_build_and_tests_observed";
        }
        catch(const Refusal& e){reason=e.reason;}
        catch(const Json::exception&){reason="fresh_build_invalid_stage_json";}
        Json out={{"format","fresh-build-telemetry-result-v1"},{"status",status},{"exitCode",reason.empty()?0:8},
            {"reason",reason.empty()?Json(nullptr):Json(reason)},{"manifestBlake3",digest},{"configuration",cfg},{"buildDirectory",build},
            {"parallel",parallel},{"testParallel",1},{"sourceReferences",refs},{"cmake",cmake.Identity()},{"ctest",ctest.Identity()},
            {"resourcesBefore",before},{"resourcesBeforeBuild",buildResources},{"resourcesAfter",resource()},{"resourcePolicy",policy},
            {"stages",stages},{"failedStage",reason.empty()?Json(nullptr):activeStage},{"failedProcess",failedProcess},
            {"inventory",inventory},{"artifacts",artifacts},{"exclusiveNewDirectoryCreated",true},
            {"allTestsPassed",reason.empty()},{"osColdCacheControlled",false},{"resourceReservationEnforced",false},
            {"completeInputCoverageVerified",false},{"executionAuthenticated",false},{"automaticPromotion",false},{"requiresFullQualification",true}};
        Check(out.dump().size()<=OutputCap,"fresh_build_output_bound");return out;
    }
}
