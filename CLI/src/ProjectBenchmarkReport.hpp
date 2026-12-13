// PB-02c: offline validation of untrusted report data, not execution attestation.
// Included within the runner's private namespace after its protocol helpers.
namespace ReportAudit
{
    using namespace Protocol;
    constexpr std::size_t WireCap=2*1024*1024;
    constexpr std::string_view Scope="single_root_process; wall is launch attempt to observed root exit, excludes final pipe drain and hashing; CPU is user+kernel; peakCommit is OS peak pagefile charge";
    void Equal(bool value){Check(value,"report_inconsistent");}
    std::string Hash(const Json& j){auto s=Text(j,64);Check(Hex(s),"report_digest");return s;}
    double Number(const Json& j,double low,double high)
    {
        Check(j.is_number(),"report_numeric_type");
        const auto x=j.get<double>();
        Check(std::isfinite(x)&&x>=low&&x<=high,"report_numeric_range");return x;
    }
    void SameNumber(const Json& j,double expected)
    {
        const auto x=Number(j,-1e18,1e18);
        // The same binary64 calculation, allowing a tiny serialization/FP roundoff.
        Equal(std::abs(x-expected)<=8*std::numeric_limits<double>::epsilon()*std::max(std::abs(x),std::abs(expected)));
    }
    template<class T> T Middle(std::vector<T> v){std::sort(v.begin(),v.end());return v[v.size()/2];}
    Json ReadDocument(std::string_view raw)
    {
        Check(!raw.empty()&&raw.size()<=WireCap&&!raw.starts_with("\xef\xbb\xbf")&&raw.find('\0')==raw.npos,"report_wire_bound");
        std::vector<std::set<std::string>> keys;std::size_t events=0;
        try
        {
            return Json::parse(raw,[&](int depth,Json::parse_event_t event,Json& value)
            {
                Check(depth<=16&&++events<=100000,"report_parse_bound");
                if(event==Json::parse_event_t::object_start)keys.emplace_back();
                else if(event==Json::parse_event_t::object_end)keys.pop_back();
                else if(event==Json::parse_event_t::key)Check(!keys.empty()&&keys.back().insert(value.get<std::string>()).second,"protocol_duplicate_key");
                return true;
            });
        }
        catch(const Json::exception&){throw Refusal{"protocol_invalid_json"};}
    }
    void Identity(const Json& j)
    {
        Keys(j,{"path","blake3","bytes"});
        auto p=Path(Wide(Text(j.at("path"),4096)));
        Check(LocalAbsolute(p)&&_wcsicmp(p.extension().c_str(),L".exe")==0,"report_image_path");
        (void)Hash(j.at("blake3"));(void)UInt(j.at("bytes"),1,ImageCap);
    }
    void Flags(const Json& j,bool regression)
    {
        Equal(j.at("approvalAuthority")==false&&j.at("sandbox")==false);
        Equal(j.at("status")== (regression?"regression_detected":"qualified"));
        Equal(UInt(j.at("exitCode"),0,8)==(regression?8u:0u));
    }
    struct Arm
    {
        std::vector<double> wall,cpu,peak;
        std::vector<Json> declared;
    };
    void Sample(const Json& j,const std::vector<Metric>& schema,Arm& arm)
    {
        Keys(j,{"wallMilliseconds","userCpuMilliseconds","kernelCpuMilliseconds","cpuMilliseconds","peakWorkingSetBytes","peakCommitBytes",
            "stdoutBytes","stderrBytes","stdoutBlake3","stderrBlake3","exitCode","declaredMetrics"});
        // Polling may overrun the deadline during the final iteration; no hard elapsed bound is claimed.
        arm.wall.push_back(Number(j.at("wallMilliseconds"),0,1e12));
        const auto user=Number(j.at("userCpuMilliseconds"),0,1e12),kernel=Number(j.at("kernelCpuMilliseconds"),0,1e12);
        arm.cpu.push_back(user+kernel);SameNumber(j.at("cpuMilliseconds"),user+kernel);
        arm.peak.push_back(static_cast<double>(UInt(j.at("peakWorkingSetBytes"),0,UINT64_MAX)));
        (void)UInt(j.at("peakCommitBytes"),0,UINT64_MAX);
        const auto out=UInt(j.at("stdoutBytes"),1,ResultCap),err=UInt(j.at("stderrBytes"),0,CaptureCap);
        Equal(out+err<=CaptureCap);(void)Hash(j.at("stdoutBlake3"));(void)Hash(j.at("stderrBlake3"));
        if(err==0)Equal(j.at("stderrBlake3")==Digest(""));
        Equal(UInt(j.at("exitCode"),0,0)==0);
        const auto& m=j.at("declaredMetrics");
        Check(m.is_object()&&m.size()==schema.size(),"report_metric_shape");
        for(const auto& metric:schema)
        {
            Check(m.contains(metric.name),"report_metric_shape");
            if(metric.kind=="uint64")(void)UInt(m.at(metric.name),0,UINT64_MAX);
            else (void)Number(m.at(metric.name),0,1e15);
        }
        arm.declared.push_back(m);

    }
    struct ValidatedCase
    {
        std::string id,hash;
        std::uint64_t launches,deadline,reservation;
        bool regression;
        const Json* report;
    };
    ValidatedCase Case(const Json& j)
    {
        Keys(j,{"format","status","exitCode","label","configuration","workspace","arguments","baseline","candidate",
            "samplePairs","warmupsPerArm","timeoutMilliseconds","captureLimitBytesPerSample","correctness","declaredDeadlineBudgetMilliseconds",
            "metricsScope","hostLogicalProcessors","summary","pairs","approvalAuthority","sandbox","workload","declaredMetricSummary"});
        Equal(j.at("format")=="project-benchmark-structured-v1"&&Text(j.at("metricsScope"),512)==Scope);
        const auto configuration=Text(j.at("configuration"),16);Equal(configuration=="Debug"||configuration=="Release");
        Equal(LocalAbsolute(Path(Wide(Text(j.at("workspace"),4096)))));
        Identity(j.at("baseline"));Identity(j.at("candidate"));
        (void)UInt(j.at("hostLogicalProcessors"),1,65535);
        const auto n=UInt(j.at("samplePairs"),3,21),timeout=UInt(j.at("timeoutMilliseconds"),100,120000);
        const auto launches=2*n+2,deadline=launches*timeout;
        Equal(n%2==1&&deadline<=600000&&UInt(j.at("warmupsPerArm"),1,1)==1&&UInt(j.at("captureLimitBytesPerSample"),CaptureCap,CaptureCap)==CaptureCap);
        Equal(UInt(j.at("declaredDeadlineBudgetMilliseconds"),1,600000)==deadline);
        const auto& w=j.at("workload");
        Keys(w,{"manifestPath","manifestBlake3","caseId","caseBlake3","contract","referenceObservation","metricProvenance"});
        Equal(w.at("referenceObservation")=="matched_before_and_after_not_held_pinned_during_runs"&&w.at("metricProvenance")=="declared_by_workload_not_independently_measured");
        const auto path=Text(w.at("manifestPath"),512),id=Text(w.at("caseId"),64),hash=Hash(w.at("caseBlake3"));
        Equal(SafePath(path)&&Id(id));(void)Hash(w.at("manifestBlake3"));
        const auto& contract=w.at("contract");
        Keys(contract,{"configuration","toolchain","references","case","arguments","metrics"});
        Equal(Digest(nlohmann::json::parse(contract.dump()).dump())==hash);
        Equal(contract.at("configuration")==configuration);(void)Text(contract.at("toolchain"),128);
        (void)References(contract.at("references"),path);
        const auto schema=Schema(contract.at("metrics"));
        const auto& c=contract.at("case");
        Keys(c,{"id","label","parameters","expectedCorrectness","samples","timeoutMilliseconds","regressionPercent"});
        Equal(c.at("id")==id&&Text(c.at("label"),128)==Text(j.at("label"),128)&&UInt(c.at("samples"),3,21)==n&&UInt(c.at("timeoutMilliseconds"),100,120000)==timeout);
        const auto threshold=UInt(c.at("regressionPercent"),1,100);
        const auto oracle=Text(c.at("expectedCorrectness"),4096);
        const auto& params=c.at("parameters");
        Check(params.is_object()&&params.size()<=ParameterCap,"report_parameter_shape");
        for(const auto& p:params.items()){Equal(Id(p.key()));(void)Parameter(p.value());}
        const auto& args=contract.at("arguments");
        Equal(args.is_array()&&args.size()<=32&&args==j.at("arguments"));
        std::vector<std::wstring> wideArgs;for(const auto& a:args)wideArgs.push_back(Wide(Text(a,1024)));
        for(auto name:{"baseline","candidate"})
        {
            auto cmd=Quote(Wide(Text(j.at(name).at("path"),4096)));
            for(const auto& a:wideArgs){cmd+=L' ';cmd+=Quote(a);}
            Equal(cmd.size()<32767);
        }
        const auto& correctness=j.at("correctness");
        Keys(correctness,{"method","expectedCorrectness","equivalent"});
        Equal(correctness.at("method")=="exact_declared_correctness_string_and_zero_exit"&&correctness.at("expectedCorrectness")==oracle&&correctness.at("equivalent")==true);
        const auto& pairs=j.at("pairs");Equal(pairs.is_array()&&pairs.size()==n);
        Arm a,b;unsigned slower=0;
        for(std::size_t i=0;i<pairs.size();++i)
        {
            const auto& p=pairs[i];Keys(p,{"order","baseline","candidate"});
            Equal(p.at("order")== (i%2==0?"baseline-first":"candidate-first"));
            Sample(p.at("baseline"),schema,a);
            Sample(p.at("candidate"),schema,b);
            if(b.wall.back()>a.wall.back())++slower;
        }
        const auto before=Middle(a.wall),after=Middle(b.wall);
        Equal(before>0);
        const auto change=(after/before-1)*100;
        Check(std::isfinite(change),"report_numeric_range");
        const bool regression=change>=threshold&&slower*100>=n*80;
        Flags(j,regression);
        const auto& s=j.at("summary");
        Keys(s,{"baselineMedianWallMilliseconds","candidateMedianWallMilliseconds","wallChangePercent","baselineMedianCpuMilliseconds",
            "candidateMedianCpuMilliseconds","baselineMedianPeakWorkingSetBytes","candidateMedianPeakWorkingSetBytes","slowerPairs","regressionMetric","regressionThresholdPercent","regressionDetected"});
        SameNumber(s.at("baselineMedianWallMilliseconds"),before);SameNumber(s.at("candidateMedianWallMilliseconds"),after);
        SameNumber(s.at("wallChangePercent"),change);
        SameNumber(s.at("baselineMedianCpuMilliseconds"),Middle(a.cpu));SameNumber(s.at("candidateMedianCpuMilliseconds"),Middle(b.cpu));
        SameNumber(s.at("baselineMedianPeakWorkingSetBytes"),Middle(a.peak));SameNumber(s.at("candidateMedianPeakWorkingSetBytes"),Middle(b.peak));
        Equal(UInt(s.at("slowerPairs"),0,n)==slower&&s.at("regressionMetric")=="wallMilliseconds"&&UInt(s.at("regressionThresholdPercent"),1,100)==threshold&&s.at("regressionDetected")==regression);
        const auto& metrics=j.at("declaredMetricSummary");
        Equal(metrics.is_object()&&metrics.size()==schema.size());
        for(const auto& m:schema)
        {
            Equal(metrics.contains(m.name));const auto& row=metrics.at(m.name);
            Keys(row,{"kind","unit","baselineMedian","candidateMedian"});
            Equal(row.at("kind")==m.kind&&row.at("unit")==m.unit);
            if(m.kind=="uint64")
            {
                std::vector<std::uint64_t> x,y;
                for(std::size_t i=0;i<n;++i){x.push_back(a.declared[i].at(m.name).get<std::uint64_t>());y.push_back(b.declared[i].at(m.name).get<std::uint64_t>());}
                Equal(UInt(row.at("baselineMedian"),0,UINT64_MAX)==Middle(x)&&UInt(row.at("candidateMedian"),0,UINT64_MAX)==Middle(y));
            }
            else
            {
                std::vector<double> x,y;
                for(std::size_t i=0;i<n;++i){x.push_back(a.declared[i].at(m.name).get<double>());y.push_back(b.declared[i].at(m.name).get<double>());}
                SameNumber(row.at("baselineMedian"),Middle(x));SameNumber(row.at("candidateMedian"),Middle(y));
            }
        }
        const auto reservation=32768ULL+3ULL*contract.dump().size()+8192ULL*n;
        return {id,hash,launches,deadline,reservation,regression,&j};
    }
    std::vector<ValidatedCase> Validate(const Json& j)
    {
        Check(j.is_object()&&j.contains("format"),"report_format");
        if(j.at("format")=="project-benchmark-structured-v1")return {Case(j)};
        Check(j.at("format")=="project-benchmark-sweep-v1","report_format");
        Keys(j,{"format","status","exitCode","caseCount","declaredChildLaunches","declaredDeadlineBudgetMilliseconds","declaredCaptureBudgetBytes",
            "declaredReportBudgetBytes","manifestBlake3","baseline","candidate","cases","approvalAuthority","sandbox"});
        Identity(j.at("baseline"));Identity(j.at("candidate"));(void)Hash(j.at("manifestBlake3"));
        const auto n=UInt(j.at("caseCount"),2,8);
        const auto& cases=j.at("cases");Equal(cases.is_array()&&cases.size()==n);
        std::uint64_t launches=0,deadline=0,budget=8192;bool regression=false;
        std::set<std::string> ids;std::vector<ValidatedCase> result;
        for(const auto& c:cases)
        {
            auto v=Case(c);Equal(ids.insert(v.id).second);
            Equal(c.at("baseline")==j.at("baseline")&&c.at("candidate")==j.at("candidate")&&c.at("workload").at("manifestBlake3")==j.at("manifestBlake3"));
            // Shared catalog fields must agree, independent of the selected case.
            const auto& first=cases[0];const auto& w=c.at("workload");const auto& f=first.at("workload");
            Equal(c.at("workspace")==first.at("workspace")&&c.at("configuration")==first.at("configuration")&&c.at("hostLogicalProcessors")==first.at("hostLogicalProcessors")&&w.at("manifestPath")==f.at("manifestPath"));
            for(auto key:{"toolchain","references","metrics"})Equal(w.at("contract").at(key)==f.at("contract").at(key));
            launches+=v.launches;deadline+=v.deadline;budget+=v.reservation;regression|=v.regression;
            Equal(c.dump().size()<=v.reservation);result.push_back(std::move(v));
        }
        Equal(UInt(j.at("declaredChildLaunches"),1,128)==launches&&UInt(j.at("declaredDeadlineBudgetMilliseconds"),1,600000)==deadline);
        Equal(UInt(j.at("declaredCaptureBudgetBytes"),1,128ULL*CaptureCap)==launches*CaptureCap&&UInt(j.at("declaredReportBudgetBytes"),1,WireCap)==budget&&j.dump().size()<=budget);
        Flags(j,regression);return result;
    }
    struct Document
    {
        Json data;std::string digest,path;std::size_t bytes;
        Document(const Path& root,std::string p):path(std::move(p))
        {
            Check(SafePath(path),"report_path");
            const auto raw=Read(root,path,WireCap);bytes=raw.size();digest=Digest(raw);data=ReadDocument(raw);
        }
        // Internal retained byte snapshot, never a pathname fallback.
        Document(std::string p,std::string_view raw,std::nullptr_t):data(ReadDocument(raw)),digest(Digest(raw)),path(std::move(p)),bytes(raw.size()){}
        Json Evidence() const{return {{"path",path},{"blake3",digest},{"bytes",bytes},{"format",data.at("format")}};}
    };
    const Json& Select(const std::vector<ValidatedCase>& v,std::string_view id)
    {
        for(const auto& c:v)if(c.id==id)return *c.report;
        throw Refusal{"report_case_not_found"};
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Document doc(root,path);const auto cases=Validate(doc.data);
        Json rows=Json::array();for(const auto& c:cases)rows.push_back({{"id",c.id},{"caseBlake3",c.hash},{"regressionDetected",c.regression},{"declaredChildLaunches",c.launches}});
        return {{"format","project-benchmark-audit-v1"},{"status","validated"},{"exitCode",0},{"report",doc.Evidence()},
            {"cases",rows},{"scope","internal_consistency_only_not_execution_attestation"},{"environmentVerified",false},{"approvalAuthority",false}};
    }
    struct Measurement
    {
        std::string kind,unit;
        Json median,samples;
    };
    Measurement CandidateMetric(const Json& c,const std::string& name,bool process)
    {
        Measurement m;
        m.samples=Json::array();
        if(process)
        {
            if(name=="wallMilliseconds"||name=="cpuMilliseconds"){m.kind="number";m.unit="ms";}
            else if(name=="peakWorkingSetBytes"||name=="peakCommitBytes"){m.kind="uint64";m.unit="bytes";}
            else throw Refusal{"report_metric_not_found"};
        }
        else
        {
            const auto& metrics=c.at("declaredMetricSummary");
            Check(metrics.contains(name),"report_metric_not_found");
            const auto& row=metrics.at(name);
            m.kind=row.at("kind").get<std::string>();m.unit=row.at("unit").get<std::string>();
        }
        for(const auto& pair:c.at("pairs"))
        {
            const auto& arm=pair.at("candidate");
            m.samples.push_back(process?arm.at(name):arm.at("declaredMetrics").at(name));
        }
        // Always recompute from validated raw samples, including process byte
        // counters whose historical envelope summarized them as binary64.
        if(m.kind=="uint64")
        {
            std::vector<std::uint64_t> values;
            for(const auto& v:m.samples)values.push_back(v.get<std::uint64_t>());
            m.median=Middle(values);
        }
        else
        {
            std::vector<double> values;
            for(const auto& v:m.samples)values.push_back(v.get<double>());
            m.median=Middle(values);
        }
        return m;
    }
    void RequireCompatible(const Json& x,const Json& y)
    {
        Check(x.at("workload").at("caseBlake3")==y.at("workload").at("caseBlake3")&&
            x.at("configuration")==y.at("configuration")&&x.at("metricsScope")==y.at("metricsScope")&&
            x.at("hostLogicalProcessors")==y.at("hostLogicalProcessors")&&x.at("workspace")==y.at("workspace"),
            "report_incompatible");
    }
    Json CompareMeasurements(const Measurement& m,const Measurement& n,const std::string& direction,unsigned threshold)
    {
        Equal(m.kind==n.kind&&m.unit==n.unit);
        Check((direction=="lower"||direction=="higher")&&threshold>=1&&threshold<=100,"report_options");
        const bool lower=direction=="lower";Json delta,percent=nullptr;bool adverse=false,trigger=false;
        const auto& old=m.median;const auto& now=n.median;
        if(m.kind=="uint64")
        {
            const auto p=old.get<std::uint64_t>(),q=now.get<std::uint64_t>();
            const auto magnitude=p<=q?q-p:p-q;adverse=lower?q>p:q<p;
            // ceil(p*threshold/100), computed without overflowing uint64.
            const auto minimum=(p/100)*threshold+((p%100)*threshold+99)/100;
            trigger=adverse&&magnitude>=minimum;
            delta={{"direction",q==p?"unchanged":q>p?"increase":"decrease"},{"magnitude",magnitude}};
            // No rounded percentage for exact counters. The gate uses integer arithmetic.
        }
        else
        {
            const auto p=old.get<double>(),q=now.get<double>();const auto magnitude=std::abs(q-p);
            adverse=lower?q>p:q<p;
            trigger=adverse&&(p==0||magnitude>=p*(threshold/100.0));
            if(p!=0&&std::isfinite((q/p-1)*100))percent=(q/p-1)*100;
            delta={{"direction",q==p?"unchanged":q>p?"increase":"decrease"},{"magnitude",magnitude}};
        }
        return {{"delta",delta},{"approximatePercentChange",percent},{"adverseChange",adverse},{"thresholdExceeded",trigger}};
    }
    Json CompareDocuments(const Document& a,const Document& b,const std::string& id,
        const std::string& metric,const std::string& direction,unsigned threshold,bool process)
    {
        const auto av=Validate(a.data),bv=Validate(b.data);
        const auto& x=Select(av,id);const auto& y=Select(bv,id);
        RequireCompatible(x,y);
        const auto m=CandidateMetric(x,metric,process),n=CandidateMetric(y,metric,process);
        const auto c=CompareMeasurements(m,n,direction,threshold);
        const bool trigger=c.at("thresholdExceeded").get<bool>();
        return {{"format","project-benchmark-comparison-v1"},{"status",trigger?"threshold_exceeded":"compared"},{"exitCode",trigger?8:0},
            {"priorReport",a.Evidence()},{"laterReport",b.Evidence()},{"caseId",id},{"caseBlake3",x.at("workload").at("caseBlake3")},
            {"priorCandidate",x.at("candidate")},{"laterCandidate",y.at("candidate")},{"metric",metric},{"metricSource",process?"process":"declared"},{"kind",m.kind},{"unit",m.unit},
            {"preferredDirection",direction},{"thresholdPercent",threshold},{"priorMedian",m.median},{"laterMedian",n.median},{"delta",c.at("delta")},
            {"approximatePercentChange",c.at("approximatePercentChange")},{"adverseChange",c.at("adverseChange")},{"thresholdExceeded",trigger},{"priorSamples",m.samples},{"laterSamples",n.samples},
            {"scope","candidate_arm_median_comparison_only_not_statistical_significance"},{"environmentVerified",false},
            {"environmentAcknowledged",true},{"historicalRunnerIdentityRecorded",false},{"approvalAuthority",false}};
    }
    Json Compare(const Path& root,const std::string& prior,const std::string& later,const std::string& id,
        const std::string& metric,const std::string& direction,unsigned threshold,bool process)
    {
        Document a(root,prior),b(root,later);
        return CompareDocuments(a,b,id,metric,direction,threshold,process);
    }
}
