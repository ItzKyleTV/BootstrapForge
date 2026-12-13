// WA15: advisory concurrency selection from matched native completion evidence.
// Never dispatch or change the existing sequential CTest contract.
namespace AdaptiveSchedule
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    using CaptureTransaction::UInt;
    struct Sample{Ref completion,execution,receipt;Json context,manifest,artifacts,inventory;double build=0,tests=0,total=0;unsigned parallel=0;};
    Sample Observe(const Path& root,const Ref& ref)
    {
        Reader reader{root};const auto m=Parse(Read(reader,ref,ManifestCap));
        Keys(m,{"format","execution","receipt","nextBaseline","nextCoordination"});
        Check(m.at("format")=="coordinated-build-completion-v1","schedule_completion_format");
        const auto verified=CoordinatedCompletion::Run(root,ref.path,ref.digest,"",true);
        Check(verified.at("status")=="completion_ready"&&verified.at("exitCode")==0&&
            verified.at("publicationStarted")==false&&verified.at("activeBaselineChanged")==false,"schedule_completion_refused");
        Sample s;s.completion=ref;s.execution=DecodeRef(m.at("execution"));s.receipt=DecodeRef(m.at("receipt"));
        s.manifest=Parse(Read(reader,s.execution,ManifestCap));
        const auto receipt=Parse(Read(reader,s.receipt,OutputCap),16,160000);
        s.parallel=UInt(s.manifest.at("parallel"),1,4);
        s.artifacts=receipt.at("testArtifacts");
        s.inventory=Parse(Read(reader,DecodeRef(s.manifest.at("testInventory")),ReportCap),16,160000);
        s.context=s.manifest;s.context.erase("parallel");
        s.context["configuration"]=receipt.at("configuration");
        s.context["liveSnapshotBlake3"]=receipt.at("liveSnapshotBlake3");
        s.context["testArtifacts"]=s.artifacts;
        for(const auto& stage:receipt.at("stages"))
        {
            const auto ms=stage.at("execution").at("wallMilliseconds").get<double>();
            Check(ms>=0&&ms<=120000,"schedule_duration");
            s.total+=ms;
            if(stage.at("name")=="default_build")s.build=ms;
            if(stage.at("name")=="all_registered_tests")s.tests=ms;
        }
        Check(s.build>0&&s.tests>0&&s.total<=120000,"schedule_duration");
        return s;
    }
    double Median(std::vector<double> a)
    {
        std::sort(a.begin(),a.end());const auto n=a.size();
        return n%2?a[n/2]:(a[n/2-1]+a[n/2])/2;
    }
    Json Run(const Path& root,const std::string& path,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(path,ManifestCap);
        Check(Hash(raw)==digest,"schedule_manifest_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","workspace","configuration","workload","candidateParallel","resources","pairs"});
        Check(m.at("format")=="adaptive-schedule-selection-v1"&&m.at("workspace")==Key(root),"schedule_workspace");
        const auto config=Text(m.at("configuration"),16);
        Check((config=="Release"||config=="Debug")&&m.at("workload")=="retained_same_input_builds","schedule_scope");
        const auto candidate=UInt(m.at("candidateParallel"),2,4);
        const auto& policy=m.at("resources");
        Keys(policy,{"maximumParallel","reservedLogicalProcessors","reservedMemoryMiB","memoryMiBPerSlot"});
        const auto cap=UInt(policy.at("maximumParallel"),1,4),reservedCpu=UInt(policy.at("reservedLogicalProcessors"),0,256),
            reservedMem=UInt(policy.at("reservedMemoryMiB"),0,1048576),perSlot=UInt(policy.at("memoryMiBPerSlot"),64,65536);
        const auto& pairs=m.at("pairs");
        Check(pairs.is_array()&&pairs.size()>=3&&pairs.size()<=4,"schedule_pair_bound");
        std::set<std::string> selectedPaths{Lower(path)},receipts,ids;
        Json context=nullptr,inventory=nullptr,baseManifest=nullptr,rows=Json::array();
        std::vector<double> bb,cb,bt,ct,ba,ca;
        unsigned wins=0;
        for(std::size_t i=0;i<pairs.size();++i)
        {
            const auto& p=pairs[i];Keys(p,{"id","first","baseline","candidate"});
            const auto id=Text(p.at("id"),64),first=Text(p.at("first"),16);
            Check(AgentTaskRunner::Identifier(id)&&ids.insert(Lower(id)).second&&first==(i%2==0?"baseline":"candidate"),"schedule_pair_order");
            const auto a=DecodeRef(p.at("baseline")),b=DecodeRef(p.at("candidate"));
            Check(selectedPaths.insert(Lower(a.path)).second&&selectedPaths.insert(Lower(b.path)).second,"schedule_alias");
            const auto base=Observe(root,a),trial=Observe(root,b);
            Check(base.parallel==1&&trial.parallel==candidate,"schedule_parallel_binding");
            Check(receipts.insert(base.receipt.digest).second&&receipts.insert(trial.receipt.digest).second,"schedule_duplicate_receipt");
            Check(base.context==trial.context&&base.context.at("configuration")==config,"schedule_context_mismatch");
            if(i==0){context=base.context;inventory=base.inventory;baseManifest=base.manifest;}
            else Check(context==base.context&&inventory==base.inventory,"schedule_context_mismatch");
            bb.push_back(base.build);cb.push_back(trial.build);bt.push_back(base.tests);ct.push_back(trial.tests);
            ba.push_back(base.total);ca.push_back(trial.total);if(trial.build<base.build)++wins;
            const auto evidence=[](const Sample& s){
                return Json{{"completion",RefJson(s.completion)},{"execution",RefJson(s.execution)},{"receipt",RefJson(s.receipt)},
                    {"parallel",s.parallel},{"buildMilliseconds",s.build},{"testMilliseconds",s.tests},{"stageMillisecondsSum",s.total}};
            };
            rows.push_back({{"id",id},{"declaredFirst",first},{"baseline",evidence(base)},{"candidate",evidence(trial)}});
        }
        Json serial=Json::array(),all=Json::array();
        for(const auto& t:inventory.at("tests"))
        {
            all.push_back(t.at("name"));
            for(const auto& p:t.at("properties"))
                if(p.at("name")=="RUN_SERIAL")
                {
                    Check(p.at("value").is_boolean(),"schedule_run_serial_shape");
                    if(p.at("value")==true)serial.push_back(t.at("name"));
                }
        }
        // No substitution of cached evidence on the final pass.
        Check(Hash(reader.Read(path,ManifestCap))==digest,"schedule_manifest_changed");
        for(const auto& row:rows)
            for(const auto arm:{"baseline","candidate"})
            {
                const auto s=Observe(root,DecodeRef(row.at(arm).at("completion")));
                Check(s.context==context&&RefJson(s.receipt)==row.at(arm).at("receipt")&&
                    s.build==row.at(arm).at("buildMilliseconds")&&s.total==row.at(arm).at("stageMillisecondsSum"),"schedule_evidence_changed");
            }
        Reader post{root};Check(post.Read(path,ManifestCap)==raw,"schedule_manifest_changed");
        SYSTEM_INFO sys{};GetSystemInfo(&sys);MEMORYSTATUSEX memory{};memory.dwLength=sizeof(memory);
        Check(sys.dwNumberOfProcessors>0&&GlobalMemoryStatusEx(&memory),"schedule_resources_unavailable");
        const auto cpu=static_cast<std::uint64_t>(sys.dwNumberOfProcessors),available=memory.ullAvailPhys/(1024*1024);
        const auto cpuBudget=cpu>reservedCpu?cpu-reservedCpu:0,memBudget=available>reservedMem?(available-reservedMem)/perSlot:0;
        const auto allowed=std::min({static_cast<std::uint64_t>(cap),cpuBudget,memBudget});
        const auto baseBuild=Median(bb),trialBuild=Median(cb),baseTotal=Median(ba),trialTotal=Median(ca);
        const double improvement=100*(baseBuild-trialBuild)/baseBuild;
        const bool measured=improvement>=15.0&&wins*5>=pairs.size()*4&&trialTotal<=baseTotal*1.05;
        const unsigned recommended=allowed==0?0:(allowed>=candidate&&measured?candidate:1);
        Json proposed=nullptr;
        if(recommended)
        {
            baseManifest["parallel"]=recommended;const auto bytes=baseManifest.dump();
            proposed={{"blake3",Hash(bytes)},{"bytes",bytes.size()},{"content",bytes}};
        }
        Json result={{"format","adaptive-schedule-result-v1"},{"status","advisory_schedule"},{"exitCode",0},{"workspace",Key(root)},
            {"selectionBlake3",digest},{"configuration",config},{"workload",m.at("workload")},{"contextBlake3",Hash(context.dump())},
            {"pairs",rows},{"measurements",{{"baselineBuildMedianMs",baseBuild},{"candidateBuildMedianMs",trialBuild},
                {"baselineTestMedianMs",Median(bt)},{"candidateTestMedianMs",Median(ct)},{"baselineStageSumMedianMs",baseTotal},
                {"candidateStageSumMedianMs",trialTotal},{"buildImprovementPercent",improvement},{"candidateBuildWins",wins},
                {"measurementGatePassed",measured}}},
            {"resources",{{"policy",policy},{"observedLogicalProcessors",cpu},{"observedAvailableMemoryMiB",available},
                {"cpuSlotBudget",cpuBudget},{"memorySlotBudget",memBudget},{"allowedParallel",allowed},{"actualPeakMemoryMeasured",false}}},
            {"recommendedBuildParallel",recommended?Json(recommended):Json(nullptr)},
            {"recommendationReason",!recommended?"resource_budget_exhausted":allowed<candidate?"candidate_exceeds_resource_budget":measured?"measured_candidate_passed":"retain_serial_build"},
            {"testParallel",1},{"registeredTests",all},{"runSerialTests",serial},{"defaultBuild",true},{"allRegisteredTests",true},
            {"proposedExecution",proposed},{"startBuildStateControlled",false},{"historicalExecutionAuthenticated",false},
            {"automaticDispatch",false},{"approvalAuthority",false},{"workspaceChanged",false},{"requiresFullQualification",true}};
        Check(result.dump().size()<=OutputCap,"schedule_output_bound");return result;
    }
}
