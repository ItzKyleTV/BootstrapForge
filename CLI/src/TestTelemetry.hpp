// WA22a: explicit independent all-tests experiment, not a replacement
// for the coordinated serial qualification contract.
namespace TestTelemetry
{
    using namespace CaptureTransaction;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorization)
    {
        Check(digest==authorization,"test_telemetry_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"test_telemetry_manifest");
        const auto m=Parse(raw);
        Keys(m,{"format","workspace","buildDirectory","configuration","inventory","ctestPath","ctestBlake3","references","parallel","timeoutMilliseconds","resources"});
        Check(m.at("format")=="test-telemetry-selection-v1"&&m.at("workspace")==Key(root),"test_telemetry_scope");
        const auto build=Text(m.at("buildDirectory"),512),config=Text(m.at("configuration"),16);
        Check(SafePath(build)&&(config=="Release"||config=="Debug"),"test_telemetry_scope");
        const auto parallel=UInt(m.at("parallel"),1,4),timeout=UInt(m.at("timeoutMilliseconds"),1000,120000);
        const auto& policy=m.at("resources");Keys(policy,{"reservedLogicalProcessors","reservedMemoryMiB","memoryMiBPerSlot"});
        const auto reservedCpu=UInt(policy.at("reservedLogicalProcessors"),0,256),reservedMem=UInt(policy.at("reservedMemoryMiB"),0,1048576),
            perSlot=UInt(policy.at("memoryMiBPerSlot"),64,65536);
        const auto inv=DecodeRef(m.at("inventory"));
        const auto inventory=Parse(Read(reader,inv,ReportCap),16,160000);
        const auto names=CoordinatedExecution::TestNames(inventory,config);
        for(const auto& row:inventory.at("tests"))
            for(const auto& p:row.at("properties"))
                Check(p.at("name")!="RESOURCE_GROUPS"&&p.at("name")!="PROCESSORS_AFFINITY","test_telemetry_unsupported_property");
        const auto paths=CoordinatedExecution::ArtifactPaths(root,build,inventory);
        const auto artifacts=CoordinatedExecution::Artifacts(root,paths);
        const auto& refs=m.at("references");
        Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"test_telemetry_reference_bound");
        std::set<std::string> selected{Lower(manifest),Lower(inv.path)};
        std::vector<ChangeCoordination::Ref> pinned;
        std::string cache;
        for(const auto& v:refs)
        {
            const auto ref=DecodeRef(v);Check(selected.insert(Lower(ref.path)).second,"test_telemetry_alias");
            const auto bytes=Read(reader,ref,ReportCap);
            if(Lower(ref.path)==Lower(build+"/CMakeCache.txt"))cache=bytes;
            pinned.push_back(ref);
        }
        Check(selected.contains("cmakelists.txt")&&!cache.empty(),"test_telemetry_required_reference");
        const auto ctestPath=Text(m.at("ctestPath")),ctestHash=Text(m.at("ctestBlake3"),64);
        Check(Hex(ctestHash)&&Key(Path(CoordinatedExecution::CacheValue(cache,"CMAKE_HOME_DIRECTORY:INTERNAL")))==Key(root)&&
            Key(Path(CoordinatedExecution::CacheValue(cache,"CMAKE_CACHEFILE_DIR:INTERNAL")))==Key(root/Path(build))&&
            Key(Path(CoordinatedExecution::CacheValue(cache,"CMAKE_CTEST_COMMAND:INTERNAL")))==Key(Path(ctestPath)),"test_telemetry_cache");
        Image ctest(ctestPath,ctestHash,"ctest.exe");
        const auto guard=[&]{
            Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"test_telemetry_manifest_changed");
            Check(Parse(Read(post,inv,ReportCap),16,160000)==inventory,"test_telemetry_inventory_changed");
            for(const auto& ref:pinned)(void)Read(post,ref,ReportCap);
            Check(CoordinatedExecution::Artifacts(root,paths)==artifacts,"test_telemetry_artifacts_changed");
        };
        const auto resource=[&]{
            SYSTEM_INFO sys{};GetSystemInfo(&sys);MEMORYSTATUSEX mem{};mem.dwLength=sizeof(mem);
            Check(sys.dwNumberOfProcessors>0&&GlobalMemoryStatusEx(&mem),"test_telemetry_resource");
            const auto cpu=static_cast<std::uint64_t>(sys.dwNumberOfProcessors),available=mem.ullAvailPhys/(1024*1024);
            const auto cb=cpu>reservedCpu?cpu-reservedCpu:0,mb=available>reservedMem?(available-reservedMem)/perSlot:0;
            return Json{{"logicalProcessors",cpu},{"availablePhysicalMiB",available},{"allowedParallel",std::min({std::uint64_t(4),cb,mb})}};
        };
        const auto start=Clock::now();
        const auto remaining=[&]{
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
            Check(elapsed<timeout,"test_telemetry_deadline");return static_cast<unsigned>(timeout-elapsed);
        };
        const auto bp=(root/Path(build)).wstring(),cfg=Path(config).wstring();
        Json stages=Json::array(),before=nullptr,after=nullptr;
        const auto stage=[&](const char* name,const std::vector<std::wstring>& args){
            std::string log;Json metrics;
            const auto execution=ExecuteLiteral(root,ctest,args,remaining(),&log,&metrics);
            Check(log.size()<=64*1024,"test_telemetry_log_bound");
            stages.push_back({{"name",name},{"execution",execution},{"telemetry",metrics},{"logHex",CoordinatedExecution::EncodeLog(log)}});
            Check(execution.at("rootExitCode")==0&&execution.at("jobTerminatedProcesses")==0,"test_telemetry_stage_failed");
            return log;
        };
        guard();
        Check(Gen::WithPinnedInspectionWorkspace(root/Path(build),[&]{
            const std::vector<std::wstring> list={L"--test-dir",bp,L"-C",cfg,L"--show-only=json-v1"};
            Check(Parse(stage("inventory_before",list),16,160000)==inventory,"test_telemetry_inventory_changed");
            guard();before=resource();
            Check(before.at("allowedParallel").get<unsigned>()>=parallel,"test_telemetry_resource_budget");
            const auto log=stage("all_tests",{L"--test-dir",bp,L"-C",cfg,L"--parallel",std::to_wstring(parallel),L"--no-tests=error",L"--output-on-failure"});
            after=resource();Check(CoordinatedExecution::Passed(log,names),"test_telemetry_pass_rows");
            guard();Check(Parse(stage("inventory_after",list),16,160000)==inventory,"test_telemetry_inventory_changed");guard();return true;
        }),"test_telemetry_build_unavailable");
        Json out={{"format","test-telemetry-result-v1"},{"status","all_tests_observed"},{"exitCode",0},{"manifestBlake3",digest},
            {"configuration",config},{"parallel",parallel},{"registeredTests",names.size()},{"artifacts",artifacts},{"ctest",ctest.Identity()},
            {"resourcesBefore",before},{"resourcesAfter",after},{"stages",stages},{"resourcePolicy",policy},
            {"allTestsPassed",true},{"resourceReservationEnforced",false},{"executionAuthenticated",false},{"automaticPromotion",false},
            {"approvalAuthority",false},{"requiresFullQualification",true}};
        Check(out.dump().size()<=OutputCap,"test_telemetry_output_bound");return out;
    }
}
