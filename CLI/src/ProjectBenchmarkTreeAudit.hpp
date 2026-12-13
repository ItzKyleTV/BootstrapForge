// Separate raw tree/build audit. Never admitted by structured baseline APIs.
namespace TreeAudit
{
    using namespace Protocol;
    using namespace ReportAudit;
    constexpr std::string_view Scope="job_tree; wall to observed zero active processes; CPU aggregate job user+kernel; job peak committed bytes; root memory separate";
    constexpr std::array<const char*,4> Counters={"rootPeakWorkingSetBytes","rootPeakCommitBytes","jobPeakCommitBytes","observedProcessCount"};
    void Validate(const Json& j)
    {
        Check(j.is_object()&&j.contains("format"),"tree_report_format");
        const bool build=j.at("format")=="project-benchmark-build-tree-v1";
        const bool clean=j.at("format")=="project-benchmark-clean-tree-v1";
        Check(clean||build||j.at("format")=="project-benchmark-tree-v1","tree_report_format");
        // Normalize only the two extra build keys for exact common shape checking.
        auto common=j;
        if(build||clean){Equal(common.erase(build?"buildContract":"cleanPlan")==1);Equal(common.erase("buildEvidence")==1);}
        Keys(common,{"format","status","exitCode","label","configuration","workspace","arguments","baseline","candidate",
            "samplePairs","warmupsPerArm","timeoutMilliseconds","captureLimitBytesPerSample","correctness","declaredDeadlineBudgetMilliseconds",
            "metricsScope","hostLogicalProcessors","summary","pairs","approvalAuthority","sandbox","treeLimits"});
        Equal(Text(j.at("metricsScope"),512)==Scope);
        (void)Text(j.at("label"),128);auto cfg=Text(j.at("configuration"),16);
        Equal(cfg=="Release"||cfg=="Debug");Equal(LocalAbsolute(Path(Wide(Text(j.at("workspace"),4096)))));
        Identity(j.at("baseline"));Identity(j.at("candidate"));
        (void)UInt(j.at("hostLogicalProcessors"),1,65535);
        const auto n=UInt(j.at("samplePairs"),3,21),timeout=UInt(j.at("timeoutMilliseconds"),100,120000);
        Equal(n%2==1&&(2*n+2)*timeout<=600000&&UInt(j.at("declaredDeadlineBudgetMilliseconds"),1,600000)==(2*n+2)*timeout);
        Equal(UInt(j.at("warmupsPerArm"),1,1)==1&&UInt(j.at("captureLimitBytesPerSample"),CaptureCap,CaptureCap)==CaptureCap);
        const auto& args=j.at("arguments");Equal(args.is_array()&&args.size()<=32);
        for(auto arm:{"baseline","candidate"})
        {
            auto command=Quote(Wide(Text(j.at(arm).at("path"),4096)));
            for(const auto& a:args){Equal(a.is_string());command+=L' ';command+=Quote(Wide(a.get<std::string>()));}
            Equal(command.size()<32767);
        }
        const auto& lim=j.at("treeLimits");
        Keys(lim,{"activeProcessLimit","observedTotalProcessLimit","totalLimitEnforcement","exitObservation"});
        const auto active=UInt(lim.at("activeProcessLimit"),2,16),total=UInt(lim.at("observedTotalProcessLimit"),active,64);
        Equal(lim.at("totalLimitEnforcement")=="polled_not_hard"&&lim.at("exitObservation")=="all_admitted_processes_retained_zero_exit");
        const auto& correctness=j.at("correctness");
        if(clean)
        {
            Keys(correctness,{"method","equivalent"});
            Equal(correctness.at("method")=="fresh_flat_inputs_and_declared_artifact_oracles_all_observed_zero_exit");
            const auto& p=j.at("cleanPlan");
            Keys(p,{"path","blake3","bytes","workloadBlake3","observations"});
            const auto path=Text(p.at("path"),128);Equal(p.at("bytes").is_string());
            const auto raw=p.at("bytes").get<std::string>();auto plan=CleanBuild::Validate(path,raw,static_cast<unsigned>(n));
            Equal(plan.hash==Hash(p.at("blake3"))&&CleanBuild::WorkloadHash(plan)==Hash(p.at("workloadBlake3")));
            Equal(plan.data.at("arguments")==args&&j.at("buildEvidence")=="exact_flat_directory_preflight_before_after_each_launch_and_final_observation");
            const auto& observations=p.at("observations");
            Equal(observations.is_object()&&observations.size()==2*n+2);
            for(const auto& arm:plan.dirs)for(const auto& name:arm)
            {
                Equal(observations.contains(name));const auto& files=observations.at(name);
                Equal(files.is_object()&&files.size()==plan.data.at("inputs").size()+plan.data.at("artifacts").size());
                std::uint64_t bytes=0;
                for(auto key:{"inputs","artifacts"})for(const auto& f:plan.data.at(key))
                {
                    const auto leaf=f.at("path").get<std::string>();Equal(files.contains(leaf));
                    const auto& observed=files.at(leaf);Keys(observed,{"bytes","blake3","checkedBlake3"});
                    bytes+=UInt(observed.at("bytes"),0,ReferenceBytes);Equal(bytes<=ReferenceBytes);
                    const auto full=Hash(observed.at("blake3")),checked=Hash(observed.at("checkedBlake3"));
                    Equal(checked==f.at("blake3").get<std::string>()&&(f.contains("kind")||full==checked));
                }
            }
        }
        else if(build)
        {
            Keys(correctness,{"method","equivalent"});
            Equal(correctness.at("method")=="declared_input_and_artifact_hashes_before_after_all_observed_zero_exit");
            const auto& c=j.at("buildContract");
            Keys(c,{"path","blake3","contract","canonicalBlake3"});
            const auto path=Text(c.at("path"),512);Equal(SafePath(path));(void)Hash(c.at("blake3"));
            (void)BuildBenchmark::Validate(c.at("contract"),path);
            Equal(c.at("canonicalBlake3")==Digest(nlohmann::json::parse(c.at("contract").dump()).dump()));
            Equal(c.at("contract").at("arguments")==args);
            Equal(j.contains("buildEvidence")&&j.at("buildEvidence")=="matched_before_after_each_launch_not_continuously_pinned");
        }
        else
        {
            Keys(correctness,{"method","stdoutBlake3","stdoutBytes","equivalent"});
            Equal(correctness.at("method")=="exact_nonempty_stdout_blake3_and_length_all_observed_zero_exit");
            (void)Hash(correctness.at("stdoutBlake3"));(void)UInt(correctness.at("stdoutBytes"),1,CaptureCap);
        }
        Equal(correctness.at("equivalent")==true);
        const auto& pairs=j.at("pairs");Equal(pairs.is_array()&&pairs.size()==n);
        unsigned slower=0;
        const auto& summary=j.at("summary");
        Keys(summary,{"baselineMedianWallMilliseconds","candidateMedianWallMilliseconds","wallChangePercent",
            "baselineMedianCpuMilliseconds","candidateMedianCpuMilliseconds","slowerPairs","regressionMetric","regressionThresholdPercent","regressionDetected",
            "baselineMedianRootPeakWorkingSetBytes","candidateMedianRootPeakWorkingSetBytes","baselineMedianRootPeakCommitBytes","candidateMedianRootPeakCommitBytes",
            "baselineMedianJobPeakCommitBytes","candidateMedianJobPeakCommitBytes","baselineMedianObservedProcessCount","candidateMedianObservedProcessCount"});
        std::array<double,2> medians{};
        for(unsigned arm=0;arm<2;++arm)
        {
            const std::string name=arm?"candidate":"baseline";std::vector<double> walls,cpus;
            std::array<std::vector<std::uint64_t>,4> counts;
            for(std::size_t i=0;i<n;++i)
            {
                const auto& pair=pairs[i];Keys(pair,{"order","baseline","candidate"});
                Equal(pair.at("order")== (i%2==0?"baseline-first":"candidate-first"));
                const auto& s=pair.at(name);
                Keys(s,{"wallMilliseconds","userCpuMilliseconds","kernelCpuMilliseconds","cpuMilliseconds","rootPeakWorkingSetBytes",
                    "rootPeakCommitBytes","jobPeakCommitBytes","observedProcessCount","rootObservedWallMilliseconds",
                    "stdoutBytes","stderrBytes","stdoutBlake3","stderrBlake3","exitCode"});
                const auto wall=Number(s.at("wallMilliseconds"),0,1e12),root=Number(s.at("rootObservedWallMilliseconds"),0,1e12);
                Equal(root<=wall);walls.push_back(wall);
                const auto cpu=Number(s.at("userCpuMilliseconds"),0,1e12)+Number(s.at("kernelCpuMilliseconds"),0,1e12);
                SameNumber(s.at("cpuMilliseconds"),cpu);cpus.push_back(cpu);
                for(std::size_t k=0;k<Counters.size();++k)counts[k].push_back(UInt(s.at(Counters[k]),k==3?1:0,k==3?total:UINT64_MAX));
                Equal(counts[1].back()<=counts[2].back());
                const auto out=UInt(s.at("stdoutBytes"),(build||clean)?0:1,CaptureCap),err=UInt(s.at("stderrBytes"),0,CaptureCap);
                Equal(out+err<=CaptureCap);(void)Hash(s.at("stdoutBlake3"));(void)Hash(s.at("stderrBlake3"));
                if(!out)Equal(s.at("stdoutBlake3")==Digest(""));
                if(!err)Equal(s.at("stderrBlake3")==Digest(""));
                if(!build&&!clean)Equal(s.at("stdoutBlake3")==correctness.at("stdoutBlake3")&&s.at("stdoutBytes")==correctness.at("stdoutBytes"));
                Equal(UInt(s.at("exitCode"),0,0)==0);
                if(arm&&wall>Number(pair.at("baseline").at("wallMilliseconds"),0,1e12))++slower;
            }
            medians[arm]=Middle(walls);SameNumber(summary.at(name+"MedianWallMilliseconds"),medians[arm]);
            SameNumber(summary.at(name+"MedianCpuMilliseconds"),Middle(cpus));
            for(std::size_t k=0;k<Counters.size();++k)
            {
                std::string suffix=Counters[k];suffix[0]=static_cast<char>(suffix[0]-'a'+'A');
                Equal(UInt(summary.at(name+"Median"+suffix),0,UINT64_MAX)==Middle(counts[k]));
            }
        }
        Equal(medians[0]>0);const auto change=(medians[1]/medians[0]-1)*100;
        SameNumber(summary.at("wallChangePercent"),change);
        const auto threshold=UInt(summary.at("regressionThresholdPercent"),1,100);
        const bool regression=change>=threshold&&slower*100>=n*80;
        Equal(UInt(summary.at("slowerPairs"),0,n)==slower&&summary.at("regressionMetric")=="wallMilliseconds"&&summary.at("regressionDetected")==regression);
        Flags(j,regression);
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Document d(root,path);Validate(d.data);
        return {{"format","project-benchmark-tree-audit-v1"},{"status","validated"},{"exitCode",0},{"report",d.Evidence()},
            {"metricsScope",d.data.at("metricsScope")},{"scope","internal_consistency_only_not_execution_attestation"},{"environmentVerified",false},{"approvalAuthority",false}};
    }
    Measurement Metric(const Json& j,const std::string& name)
    {
        Measurement m;m.samples=Json::array();
        if(name=="wallMilliseconds"||name=="cpuMilliseconds"||name=="rootObservedWallMilliseconds"){m.kind="number";m.unit="ms";}
        else if(std::find(Counters.begin(),Counters.end(),name)!=Counters.end()){m.kind="uint64";m.unit=name=="observedProcessCount"?"count":"bytes";}
        else throw Refusal{"report_metric_not_found"};
        for(const auto& p:j.at("pairs"))m.samples.push_back(p.at("candidate").at(name));
        if(m.kind=="uint64"){std::vector<std::uint64_t> v;for(const auto& s:m.samples)v.push_back(s.get<std::uint64_t>());m.median=Middle(v);}
        else{std::vector<double> v;for(const auto& s:m.samples)v.push_back(s.get<double>());m.median=Middle(v);}
        return m;
    }
    Json Compare(const Path& root,const std::string& prior,const std::string& later,const std::string& name,const std::string& direction,unsigned threshold)
    {
        Document a(root,prior),b(root,later);Validate(a.data);Validate(b.data);
        const auto& x=a.data;const auto& y=b.data;
        for(auto key:{"format","label","configuration","workspace","arguments","treeLimits","metricsScope","hostLogicalProcessors","correctness","samplePairs","timeoutMilliseconds"})
            Check(x.at(key)==y.at(key),"tree_report_incompatible");
        if(x.contains("cleanPlan"))Check(x.at("cleanPlan").at("workloadBlake3")==y.at("cleanPlan").at("workloadBlake3"),"tree_report_incompatible");
        if(x.contains("buildContract"))Check(x.at("buildContract").at("canonicalBlake3")==y.at("buildContract").at("canonicalBlake3"),"tree_report_incompatible");
        const auto m=Metric(x,name),n=Metric(y,name);const auto c=CompareMeasurements(m,n,direction,threshold);
        const bool trigger=c.at("thresholdExceeded").get<bool>();
        return {{"format","project-benchmark-tree-comparison-v1"},{"status",trigger?"threshold_exceeded":"compared"},{"exitCode",trigger?8:0},
            {"priorReport",a.Evidence()},{"laterReport",b.Evidence()},{"metric",name},{"kind",m.kind},{"unit",m.unit},
            {"preferredDirection",direction},{"thresholdPercent",threshold},{"priorMedian",m.median},{"laterMedian",n.median},
            {"priorSamples",m.samples},{"laterSamples",n.samples},{"comparison",c},{"environmentVerified",false},{"environmentAcknowledged",true},{"approvalAuthority",false}};
    }
}
