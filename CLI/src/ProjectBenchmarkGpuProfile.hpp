// PB05b.2a: bounded, root-only local PDH GPU observations.
// No wildcard value collection or unrelated process attribution.
namespace GpuProfile
{
    using namespace Protocol;
    constexpr std::size_t Cap=8*1024*1024;
    constexpr unsigned MaxCounters=64;
    constexpr auto Delay=std::chrono::milliseconds(400);
    bool Instance(std::string_view s,bool engine)
    {
        if(s.empty()||s.size()>160||!s.starts_with("luid_0x"))return false;
        const auto hex=[](unsigned char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F');};
        s.remove_prefix(7);
        if(s.size()<8||!std::all_of(s.begin(),s.begin()+8,hex))return false;
        s.remove_prefix(8);
        if(!s.starts_with("_0x"))return false;s.remove_prefix(3);
        if(s.size()<8||!std::all_of(s.begin(),s.begin()+8,hex))return false;
        s.remove_prefix(8);
        if(!s.starts_with("_phys_"))return false;s.remove_prefix(6);
        const auto decimal=[&]()
        {
            std::size_t n=0;while(n<s.size()&&s[n]>='0'&&s[n]<='9')++n;
            if(!n||n>10||(n>1&&s.front()=='0'))return false;
            s.remove_prefix(n);return true;
        };
        if(!decimal())return false;
        if(!engine)return s.empty();
        if(!s.starts_with("_eng_"))return false;s.remove_prefix(5);
        if(!decimal()||!s.starts_with("_engtype_"))return false;s.remove_prefix(9);
        return !s.empty()&&std::all_of(s.begin(),s.end(),[](unsigned char c){
            return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_';});
    }
    struct Counter
    {
        PDH_HCOUNTER handle=nullptr;
        std::string kind,instance;
    };
    struct Sampler
    {
        HANDLE root,job;DWORD pid;
        Clock::time_point start,primeEnd{};
        PDH_HQUERY query=nullptr;
        std::vector<Counter> counters;
        Json discovery=Json::array(),values=Json::array();
        std::string status="not_sampled";
        unsigned stage=0;
        std::uint32_t providerStatus=0;
        double overhead=0,primeMs=0,finalMs=0;
        Sampler(HANDLE r,HANDLE j,DWORD p,Clock::time_point s):root(r),job(j),pid(p),start(s){}
        ~Sampler(){if(query)PdhCloseQuery(query);}
        Sampler(const Sampler&)=delete;Sampler& operator=(const Sampler&)=delete;
        bool Live() const
        {
            BOOL member=FALSE;
            return GetProcessId(root)==pid&&WaitForSingleObject(root,0)==WAIT_TIMEOUT&&IsProcessInJob(root,job,&member)&&member;
        }
        double Now() const{return std::chrono::duration<double,std::milli>(Clock::now()-start).count();}
        void Discover(const wchar_t* object,const wchar_t* metric,const char* kind)
        {
            DWORD nc=0,ni=0;
            auto rc=PdhEnumObjectItemsW(nullptr,nullptr,object,nullptr,&nc,nullptr,&ni,PERF_DETAIL_WIZARD,0);
            const auto prefix=L"pid_"+std::to_wstring(pid)+L"_";
            unsigned matched=0,added=0;std::string state="unavailable";
            if(rc==PDH_MORE_DATA&&nc&&ni&&nc<=16384&&ni<=262144)
            {
                std::vector<wchar_t> cb(nc),ib(ni);
                rc=PdhEnumObjectItemsW(nullptr,nullptr,object,cb.data(),&nc,ib.data(),&ni,PERF_DETAIL_WIZARD,0);
                if(rc==ERROR_SUCCESS&&ni<=ib.size())
                {
                    std::set<std::wstring> selected;bool malformed=false;
                    for(std::size_t pos=0;pos<ni&&ib[pos];)
                    {
                        const auto it=std::find(ib.begin()+pos,ib.begin()+ni,L'\0');
                        if(it==ib.begin()+ni){malformed=true;break;}
                        std::wstring name(ib.begin()+pos,it);pos+=name.size()+1;
                        if(!name.starts_with(prefix))continue;
                        const auto suffix=Utf8(name.substr(prefix.size()));
                        if(!Instance(suffix,std::string_view(kind)=="engine")||!selected.insert(name).second){malformed=true;break;}
                        if(selected.size()>MaxCounters){malformed=true;break;}
                    }
                    matched=static_cast<unsigned>(selected.size());
                    if(malformed||matched>MaxCounters-counters.size())state="bounded_refusal";
                    else
                    {
                        state=matched?"discovered":"no_matching_instance";
                        for(const auto& name:selected)
                        {
                            const auto path=std::wstring(L"\\")+object+L"("+name+L")\\"+metric;
                            PDH_HCOUNTER counter=nullptr;
                            const auto a=PdhAddEnglishCounterW(query,path.c_str(),0,&counter);
                            if(a!=ERROR_SUCCESS){rc=a;state="partial_add_failure";continue;}
                            counters.push_back({counter,kind,Utf8(name.substr(prefix.size()))});++added;
                        }
                    }
                }
            }
            else if(rc==PDH_MORE_DATA)state="bounded_refusal";
            discovery.push_back({{"kind",kind},{"status",state},{"providerStatus",static_cast<std::uint32_t>(rc)},{"matched",matched},{"added",added}});
        }
        void Tick()
        {
            if(stage==2)return;
            if(!Live()){status="root_not_live";stage=2;return;}
            if(stage==0&&Clock::now()-start<Delay)return;
            if(stage==1&&Clock::now()-primeEnd<Delay)return;
            const auto begin=Clock::now();
            const auto finish=[&](){overhead+=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();};
            if(stage==0)
            {
                auto rc=PdhOpenQueryW(nullptr,0,&query);
                if(rc!=ERROR_SUCCESS){providerStatus=static_cast<std::uint32_t>(rc);status="provider_unavailable";stage=2;finish();return;}
                Discover(L"GPU Engine",L"Utilization Percentage","engine");
                Discover(L"GPU Process Memory",L"Dedicated Usage","dedicated");
                // Shared usage is independently attributed; no summation across adapters.
                Discover(L"GPU Process Memory",L"Shared Usage","shared");
                if(!Live()){status="root_not_live";stage=2;finish();return;}
                if(counters.empty()){status="no_counters";stage=2;finish();return;}
                rc=PdhCollectQueryData(query);
                if(rc!=ERROR_SUCCESS){providerStatus=static_cast<std::uint32_t>(rc);status="prime_failed";stage=2;finish();return;}
                primeEnd=Clock::now();primeMs=Now();stage=1;finish();return;
            }
            auto rc=PdhCollectQueryData(query);finalMs=Now();
            if(rc!=ERROR_SUCCESS){providerStatus=static_cast<std::uint32_t>(rc);status="collect_failed";stage=2;finish();return;}
            for(const auto& c:counters)
            {
                PDH_FMT_COUNTERVALUE v{};const bool engine=c.kind=="engine";
                const auto code=PdhGetFormattedCounterValue(c.handle,engine?(PDH_FMT_DOUBLE|PDH_FMT_NOCAP100):PDH_FMT_LARGE,nullptr,&v);
                const bool ok=code==ERROR_SUCCESS&&(v.CStatus==PDH_CSTATUS_VALID_DATA||v.CStatus==PDH_CSTATUS_NEW_DATA)&&
                    (engine?(std::isfinite(v.doubleValue)&&v.doubleValue>=0&&v.doubleValue<=100):v.largeValue>=0);
                values.push_back({{"kind",c.kind},{"instance",c.instance},{"status",ok?"observed":"unavailable"},
                    {"providerStatus",static_cast<std::uint32_t>(code)},{"counterStatus",static_cast<std::uint32_t>(v.CStatus)},
                    {"value",ok?(engine?Json(v.doubleValue):Json(static_cast<std::uint64_t>(v.largeValue))):Json(nullptr)}});
            }
            if(!Live()){values=Json::array();status="root_not_live";}else status="sampled";
            stage=2;finish();
        }
        Json Result() const
        {
            return {{"status",stage==1?"insufficient_live_interval":status},{"providerStatus",providerStatus},
                {"primeMilliseconds",primeMs},{"finalMilliseconds",finalMs},{"samplerMilliseconds",overhead},
                {"discovery",discovery},{"values",values}};
        }
    };
    void ValidateObservation(const Json& j,double rootWall)
    {
        Keys(j,{"status","providerStatus","primeMilliseconds","finalMilliseconds","samplerMilliseconds","discovery","values"});
        const auto status=Text(j.at("status"),64);
        Check(status=="not_sampled"||status=="root_not_live"||status=="provider_unavailable"||status=="no_counters"||
            status=="prime_failed"||status=="collect_failed"||status=="insufficient_live_interval"||status=="sampled","gpu_status");
        const auto provider=UInt(j.at("providerStatus"),0,UINT32_MAX);
        const auto prime=ReportAudit::Number(j.at("primeMilliseconds"),0,1e9),final=ReportAudit::Number(j.at("finalMilliseconds"),0,1e9);
        (void)ReportAudit::Number(j.at("samplerMilliseconds"),0,1e9);
        const auto& d=j.at("discovery");Check(d.is_array()&&d.size()<=3,"gpu_discovery");
        unsigned added=0;const std::array<std::string_view,3> kinds={"engine","dedicated","shared"};
        for(unsigned i=0;i<d.size();++i)
        {
            const auto& row=d.at(i);Keys(row,{"kind","status","providerStatus","matched","added"});
            Check(Text(row.at("kind"),16)==kinds[i],"gpu_discovery");
            const auto s=Text(row.at("status"),64);
            Check(s=="unavailable"||s=="bounded_refusal"||s=="discovered"||s=="no_matching_instance"||s=="partial_add_failure","gpu_discovery");
            (void)UInt(row.at("providerStatus"),0,UINT32_MAX);
            const auto count=UInt(row.at("matched"),0,MaxCounters+1),a=UInt(row.at("added"),0,MaxCounters);
            Check(a<=count&&a<=MaxCounters-added,"gpu_discovery");
            if(s=="discovered")Check(count>0&&a==count,"gpu_discovery");
            else if(s=="partial_add_failure")Check(count>0&&a<count,"gpu_discovery");
            else Check(a==0,"gpu_discovery");
            if(s=="no_matching_instance")Check(count==0,"gpu_discovery");
            added+=static_cast<unsigned>(a);
        }
        const auto& values=j.at("values");Check(values.is_array()&&values.size()<=MaxCounters,"gpu_values");
        const bool apiFailure=status=="provider_unavailable"||status=="prime_failed"||status=="collect_failed";
        Check(apiFailure?(provider!=0):(provider==0),"gpu_status");
        if(status!="sampled")
        {
            Check(values.empty(),"gpu_values");
            if(status=="not_sampled")Check(d.empty()&&prime==0&&final==0,"gpu_interval");
            if(status=="insufficient_live_interval")Check(d.size()==3&&added>0&&prime>=400&&final==0,"gpu_interval");
            if(status=="no_counters")Check(d.size()==3&&added==0&&prime==0&&final==0,"gpu_interval");
            return;
        }
        Check(d.size()==3,"gpu_discovery");
        Check(prime>=400&&final-prime>=399.99&&final<=rootWall+0.001&&values.size()==added&&added>0,"gpu_interval");
        std::set<std::pair<std::string,std::string>> seen;
        std::map<std::string,unsigned> counts;
        for(const auto& v:values)
        {
            Keys(v,{"kind","instance","status","providerStatus","counterStatus","value"});
            const auto kind=Text(v.at("kind"),16),name=Text(v.at("instance"),160);
            Check((kind=="engine"||kind=="dedicated"||kind=="shared")&&Instance(name,kind=="engine")&&seen.emplace(kind,name).second,"gpu_counter_identity");
            ++counts[kind];const auto code=UInt(v.at("providerStatus"),0,UINT32_MAX),cs=UInt(v.at("counterStatus"),0,UINT32_MAX);
            if(v.at("status")=="observed")
            {
                Check(code==0&&(cs==PDH_CSTATUS_VALID_DATA||cs==PDH_CSTATUS_NEW_DATA),"gpu_counter_status");
                if(kind=="engine")(void)ReportAudit::Number(v.at("value"),0,100);else(void)UInt(v.at("value"),0,INT64_MAX);
            }
            else Check(v.at("status")=="unavailable"&&v.at("value").is_null(),"gpu_counter_status");
        }
        for(const auto& row:d)Check(counts[row.at("kind").get<std::string>()]==row.at("added").get<unsigned>(),"gpu_discovery");
    }
    Json Summary(const Json& rows,const Json& report)
    {
        const auto n=static_cast<unsigned>(UInt(report.at("samplePairs"),3,21));
        Check(rows.is_array()&&rows.size()==2*n+2,"gpu_sample_count");
        Json summary=Json::object();
        for(unsigned arm=0;arm<2;++arm)
        {
            const auto label=arm?"candidate":"baseline";unsigned sampled=0,observed=0;
            std::vector<double> cost;
            struct Series{std::vector<std::uint64_t> integer;std::vector<double> number;};
            std::map<std::pair<std::string,std::string>,Series> series;
            for(unsigned i=0;i<=n;++i)
            {
                const auto index=i==0?arm:2*i+((i%2==1)?arm:1-arm);const auto& row=rows.at(index);
                Keys(row,{"arm","trial","observation"});Check(row.at("arm")==label&&UInt(row.at("trial"),0,n)==i,"gpu_sample_order");
                const auto& o=row.at("observation");
                ValidateObservation(o,i?report.at("pairs").at(i-1).at(label).at("rootObservedWallMilliseconds").get<double>():1e9);
                if(i){cost.push_back(o.at("samplerMilliseconds").get<double>());if(o.at("status")=="sampled")++sampled;
                    for(const auto& v:o.at("values"))
                    {
                        const auto kind=v.at("kind").get<std::string>(),instance=v.at("instance").get<std::string>();
                        auto& entry=series[{kind,instance}];Check(series.size()<=256,"gpu_series_bound");
                        if(v.at("status")=="observed")
                        {
                            ++observed;
                            if(kind=="engine")entry.number.push_back(v.at("value").get<double>());
                            else entry.integer.push_back(v.at("value").get<std::uint64_t>());
                        }
                    }
                }
            }
            Json perInstance=Json::array();
            for(auto& [id,entry]:series)
            {
                const bool engine=id.first=="engine";
                const auto count=engine?entry.number.size():entry.integer.size();
                Json median=nullptr;
                if(count==n)median=engine?Json(ReportAudit::Middle(std::move(entry.number))):Json(ReportAudit::Middle(std::move(entry.integer)));
                perInstance.push_back({{"kind",id.first},{"instance",id.second},{"unit",engine?"percent":"bytes"},
                    {"observedMeasuredSamples",count},{"missingMeasuredSamples",n-count},{"median",std::move(median)}});
            }
            summary[label]={{"sampledMeasuredTrials",sampled},{"unsampledMeasuredTrials",n-sampled},{"observedCounterValues",observed},
                {"perInstance",std::move(perInstance)},
                {"medianSamplerMilliseconds",ReportAudit::Middle(std::move(cost))}};
        }
        return summary;
    }
    Json Wrap(const Json& cycle,const Json& rows)
    {
        const auto bytes=cycle.dump();(void)CycleProfile::Decode(bytes);
        const auto native=NativeProfile::Decode(cycle.at("nativeProfileBytes").get_ref<const std::string&>());
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        Json e={{"format","project-benchmark-gpu-root-profile-v1"},{"status",d.report.at("status")},{"exitCode",d.report.at("exitCode")},
            {"cycleProfileBytes",bytes},{"cycleProfileBlake3",Digest(bytes)},{"reportBlake3",d.envelope.at("reportBlake3")},
            {"scope","live_verified_root_only_single_pdh_interval_not_job_total"},{"observations",rows},{"summary",Summary(rows,d.report)},
            {"executionAuthenticated",false},{"environmentVerified",false},{"approvalAuthority",false}};
        const auto wire=e.dump();Check(wire.size()<=Cap,"gpu_profile_bound");(void)Parse(wire,Cap);return e;
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Check(SafePath(path),"profile_path");const auto raw=Read(root,path,Cap);const auto e=Parse(raw,Cap);
        Keys(e,{"format","status","exitCode","cycleProfileBytes","cycleProfileBlake3","reportBlake3","scope","observations","summary",
            "executionAuthenticated","environmentVerified","approvalAuthority"});
        Check(e.at("format")=="project-benchmark-gpu-root-profile-v1"&&e.at("scope")=="live_verified_root_only_single_pdh_interval_not_job_total"&&
            e.at("executionAuthenticated")==false&&e.at("environmentVerified")==false&&e.at("approvalAuthority")==false,"gpu_profile_format");
        Check(e.at("cycleProfileBytes").is_string(),"gpu_profile_bytes");
        const auto& bytes=e.at("cycleProfileBytes").get_ref<const std::string&>();
        Check(Digest(bytes)==ReportAudit::Hash(e.at("cycleProfileBlake3")),"gpu_profile_digest");
        const auto cycle=CycleProfile::Decode(bytes);
        const auto native=NativeProfile::Decode(cycle.at("nativeProfileBytes").get_ref<const std::string&>());
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        Check(e.at("reportBlake3")==d.envelope.at("reportBlake3")&&e.at("status")==d.report.at("status")&&e.at("exitCode")==d.report.at("exitCode"),"gpu_profile_binding");
        Check(Provenance::Equivalent(e.at("summary"),Summary(e.at("observations"),d.report)),"gpu_summary_mismatch");
        return {{"format","project-benchmark-gpu-root-profile-audit-v1"},{"status","validated"},{"exitCode",0},{"path",path},
            {"profileBlake3",Digest(raw)},{"provenance",TreeProvenance::Evidence(d)},{"summary",e.at("summary")},
            {"scope","internal_consistency_only"},{"approvalAuthority",false}};
    }
}
