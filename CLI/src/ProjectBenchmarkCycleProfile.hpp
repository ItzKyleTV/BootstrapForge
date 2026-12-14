// PB05b.1: exact terminal process-cycle observations from retained job handles.
namespace CycleProfile
{
    using namespace Protocol;
    constexpr std::size_t Cap=8*1024*1024;
    Json Aggregate(const Json& members)
    {
        Check(members.is_array()&&!members.empty()&&members.size()<=64,"cycle_members");
        std::uint64_t sum=0;bool missing=false,overflow=false;
        for(const auto& m:members)
        {
            Keys(m,{"status","win32Error","cycles"});
            if(m.at("status")=="unavailable")
            {
                (void)UInt(m.at("win32Error"),1,UINT32_MAX);
                Check(m.at("cycles").is_null(),"cycle_unavailable_value");missing=true;
            }
            else
            {
                Check(m.at("status")=="observed","cycle_status");
                (void)UInt(m.at("win32Error"),0,0);
                const auto v=UInt(m.at("cycles"),0,UINT64_MAX);
                if(v>UINT64_MAX-sum)overflow=true;else sum+=v;
            }
        }
        return {{"status",missing?"unavailable":overflow?"overflow":"observed"},
            {"cycles",missing||overflow?Json(nullptr):Json(sum)}};
    }
    Json Observe(HANDLE root,const auto& descendants)
    {
        Json members=Json::array();
        double elapsed=0;
        const auto query=[&](HANDLE h)
        {
            ULONG64 cycles=0;const auto start=Clock::now();
            const bool ok=QueryProcessCycleTime(h,&cycles)!=0;
            const DWORD error=ok?0:GetLastError();
            elapsed+=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
            members.push_back({{"status",ok?"observed":"unavailable"},{"win32Error",error},
                {"cycles",ok?Json(static_cast<std::uint64_t>(cycles)):Json(nullptr)}});
        };
        query(root);for(const auto& [pid,h]:descendants)query(h->value);
        const auto total=Aggregate(members);
        return {{"members",std::move(members)},{"job",total},{"queryMicroseconds",elapsed}};
    }
    Json Summary(const Json& rows,const Json& report)
    {
        const auto n=static_cast<unsigned>(UInt(report.at("samplePairs"),3,21));
        Check(rows.is_array()&&rows.size()==2*n+2,"cycle_sample_count");
        Json summary=Json::object();
        for(unsigned arm=0;arm<2;++arm)
        {
            const auto label=arm?"candidate":"baseline";
            std::vector<std::uint64_t> root,job;std::vector<double> query;
            for(unsigned i=0;i<=n;++i)
            {
                const auto index=i==0?arm:2*i+((i%2==1)?arm:1-arm);
                const auto& row=rows.at(index);
                Keys(row,{"arm","trial","observation"});
                Check(row.at("arm")==label&&UInt(row.at("trial"),0,n)==i,"cycle_sample_order");
                const auto& o=row.at("observation");Keys(o,{"members","job","queryMicroseconds"});
                const auto& members=o.at("members");
                const auto total=Aggregate(members);
                Check(Provenance::Equivalent(total,o.at("job")),"cycle_aggregate_mismatch");
                const auto q=ReportAudit::Number(o.at("queryMicroseconds"),0,1e12);
                if(!i){Check(members.size()<=report.at("treeLimits").at("observedTotalProcessLimit").get<unsigned>(),"cycle_members");continue;}
                Check(members.size()==UInt(report.at("pairs").at(i-1).at(label).at("observedProcessCount"),1,64),"cycle_members");
                query.push_back(q);
                if(members[0].at("status")=="observed")root.push_back(members[0].at("cycles").get<std::uint64_t>());
                if(total.at("status")=="observed")job.push_back(total.at("cycles").get<std::uint64_t>());
            }
            const auto rc=root.size(),jc=job.size();
            summary[label]={{"rootObservedMeasuredSamples",rc},{"jobObservedMeasuredSamples",jc},
                {"rootMedianCycles",rc==n?Json(ReportAudit::Middle(std::move(root))):Json(nullptr)},
                {"jobMedianCycles",jc==n?Json(ReportAudit::Middle(std::move(job))):Json(nullptr)},
                {"medianQueryMicroseconds",ReportAudit::Middle(std::move(query))}};
        }
        return summary;
    }
    // Reuse exactly the same v1 I/O envelope validation, without admitting a
    // profiled run into unprofiled historical comparison.
    Json Wrap(const Json& native,const Json& rows)
    {
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        auto raw=native.dump();
        Json j={{"format","project-benchmark-cycle-profile-v1"},{"status",d.report.at("status")},{"exitCode",d.report.at("exitCode")},
            {"nativeProfileBytes",raw},{"nativeProfileBlake3",Digest(raw)},{"reportBlake3",d.envelope.at("reportBlake3")},
            {"scope","retained_job_member_lifetime_cycles_after_verified_exit"},{"provider","QueryProcessCycleTime"},
            {"observations",rows},{"summary",Summary(rows,d.report)},{"executionAuthenticated",false},{"environmentVerified",false},{"approvalAuthority",false}};
        const auto encoded=j.dump();Check(encoded.size()<=Cap,"cycle_profile_bound");(void)Parse(encoded,Cap);return j;
    }
    Json Decode(std::string_view raw)
    {
        auto j=Parse(raw,Cap);
        Keys(j,{"format","status","exitCode","nativeProfileBytes","nativeProfileBlake3","reportBlake3","scope","provider",
            "observations","summary","executionAuthenticated","environmentVerified","approvalAuthority"});
        Check(j.at("format")=="project-benchmark-cycle-profile-v1"&&j.at("scope")=="retained_job_member_lifetime_cycles_after_verified_exit"&&
            j.at("provider")=="QueryProcessCycleTime"&&j.at("executionAuthenticated")==false&&j.at("environmentVerified")==false&&
            j.at("approvalAuthority")==false,"cycle_profile_format");
        Check(j.at("nativeProfileBytes").is_string(),"cycle_profile_bytes");
        const auto& bytes=j.at("nativeProfileBytes").get_ref<const std::string&>();
        Check(Digest(bytes)==ReportAudit::Hash(j.at("nativeProfileBlake3")),"cycle_profile_digest");
        const auto native=NativeProfile::Decode(bytes);
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        Check(j.at("reportBlake3")==d.envelope.at("reportBlake3")&&j.at("status")==d.report.at("status")&&j.at("exitCode")==d.report.at("exitCode"),"cycle_profile_binding");
        Check(Provenance::Equivalent(j.at("summary"),Summary(j.at("observations"),d.report)),"cycle_summary_mismatch");
        return j;
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Check(SafePath(path),"profile_path");const auto raw=Read(root,path,Cap);
        const auto j=Decode(raw);
        const auto native=NativeProfile::Decode(j.at("nativeProfileBytes").get_ref<const std::string&>());
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        return {{"format","project-benchmark-cycle-profile-audit-v1"},{"status","validated"},{"exitCode",0},{"path",path},
            {"profileBlake3",Digest(raw)},{"provenance",TreeProvenance::Evidence(d)},{"summary",j.at("summary")},
            {"nativeSummary",native.at("summary")},{"scope","internal_consistency_only"},{"approvalAuthority",false}};
    }
}
