// PB05a: opt-in terminal OS accounting, separate from benchmark timing.
namespace NativeProfile
{
    using namespace Protocol;
    constexpr std::array<const char*,6> Names={"readOperations","writeOperations","otherOperations","readBytes","writeBytes","otherBytes"};
    constexpr std::size_t Cap=4*1024*1024;
    Json Observe(HANDLE job,unsigned members)
    {
        JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION info{};
        const auto start=Clock::now();
        const bool ok=QueryInformationJobObject(job,JobObjectBasicAndIoAccountingInformation,&info,sizeof(info),nullptr)!=0;
        const DWORD error=ok?0:GetLastError();
        const auto elapsed=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
        if(!ok)return {{"status","unavailable"},{"win32Error",error},{"queryMicroseconds",elapsed},{"counters",nullptr}};
        Check(info.BasicInfo.ActiveProcesses==0&&info.BasicInfo.TotalProcesses==members,"profile_job_accounting_mismatch");
        const auto& io=info.IoInfo;
        return {{"status","observed"},{"win32Error",0u},{"queryMicroseconds",elapsed},
            {"counters",{{Names[0],io.ReadOperationCount},{Names[1],io.WriteOperationCount},{Names[2],io.OtherOperationCount},
                {Names[3],io.ReadTransferCount},{Names[4],io.WriteTransferCount},{Names[5],io.OtherTransferCount}}}};
    }
    void ValidateObservation(const Json& j)
    {
        Keys(j,{"status","win32Error","queryMicroseconds","counters"});
        (void)ReportAudit::Number(j.at("queryMicroseconds"),0,1e12);
        if(j.at("status")=="unavailable")
        {
            (void)UInt(j.at("win32Error"),1,UINT32_MAX);
            Check(j.at("counters").is_null(),"profile_unavailable_counters");return;
        }
        Check(j.at("status")=="observed","profile_observation_status");
        (void)UInt(j.at("win32Error"),0,0);
        const auto& c=j.at("counters");
        Check(c.is_object()&&c.size()==Names.size(),"profile_counter_schema");
        for(auto name:Names){Check(c.contains(name),"profile_counter_schema");(void)UInt(c.at(name),0,UINT64_MAX);}
    }
    Json Summarize(const Json& rows,unsigned n)
    {
        Check(rows.is_array()&&rows.size()==2*n+2,"profile_sample_count");
        Json summary=Json::object();
        for(unsigned arm=0;arm<2;++arm)
        {
            const auto label=arm?"candidate":"baseline";
            std::array<std::vector<std::uint64_t>,6> values;
            std::vector<double> query;unsigned unavailable=0;
            for(unsigned i=0;i<=n;++i)
            {
                // warmups baseline then candidate; measured pair order alternates.
                const auto index=i==0?arm:2*i+((i%2==1)?arm:1-arm);
                const auto& row=rows.at(index);
                Keys(row,{"arm","trial","observation"});
                Check(row.at("arm")==label&&UInt(row.at("trial"),0,n)==i,"profile_sample_order");
                const auto& j=row.at("observation");ValidateObservation(j);
                if(!i)continue;
                query.push_back(j.at("queryMicroseconds").get<double>());
                if(j.at("status")=="unavailable"){++unavailable;continue;}
                for(std::size_t k=0;k<Names.size();++k)values[k].push_back(j.at("counters").at(Names[k]).get<std::uint64_t>());
            }
            Json medians=nullptr;
            if(!unavailable)
            {
                medians=Json::object();
                for(std::size_t k=0;k<Names.size();++k)medians[Names[k]]=ReportAudit::Middle(std::move(values[k]));
            }
            summary[label]={{"observedMeasuredSamples",n-unavailable},{"unavailableMeasuredSamples",unavailable},
                {"medianQueryMicroseconds",ReportAudit::Middle(std::move(query))},{"counterMedians",medians}};
        }
        return summary;
    }
    Json Wrap(const Json& provenance,const Json& rows)
    {
        const auto raw=provenance.dump();
        const auto d=TreeProvenance::Decode(raw);
        const auto n=static_cast<unsigned>(UInt(d.report.at("samplePairs"),3,21));
        Json e={{"format","project-benchmark-native-profile-v1"},{"status",d.report.at("status")},{"exitCode",d.report.at("exitCode")},
            {"provenanceBytes",raw},{"provenanceBlake3",Digest(raw)},{"reportBlake3",d.envelope.at("reportBlake3")},
            {"scope","job_object_lifetime_io_accounting_after_verified_exit"},{"provider","QueryInformationJobObject/JobObjectBasicAndIoAccountingInformation"},
            {"counterUnit","operations_or_transfer_bytes_not_physical_disk_io"},{"observations",rows},{"summary",Summarize(rows,n)},
            {"executionAuthenticated",false},{"environmentVerified",false},{"approvalAuthority",false}};
        Check(e.dump().size()<=Cap,"profile_bound");return e;
    }
    Json Decode(std::string_view raw)
    {
        auto e=Parse(raw,Cap);
        Keys(e,{"format","status","exitCode","provenanceBytes","provenanceBlake3","reportBlake3","scope","provider","counterUnit",
            "observations","summary","executionAuthenticated","environmentVerified","approvalAuthority"});
        Check(e.at("format")=="project-benchmark-native-profile-v1"&&e.at("scope")=="job_object_lifetime_io_accounting_after_verified_exit"&&
            e.at("provider")=="QueryInformationJobObject/JobObjectBasicAndIoAccountingInformation"&&
            e.at("counterUnit")=="operations_or_transfer_bytes_not_physical_disk_io"&&e.at("executionAuthenticated")==false&&
            e.at("environmentVerified")==false&&e.at("approvalAuthority")==false,"profile_format");
        Check(e.at("provenanceBytes").is_string(),"profile_provenance_bytes");
        const auto& p=e.at("provenanceBytes").get_ref<const std::string&>();
        Check(Digest(p)==ReportAudit::Hash(e.at("provenanceBlake3")),"profile_provenance_digest");
        const auto d=TreeProvenance::Decode(p);
        Check(e.at("reportBlake3")==d.envelope.at("reportBlake3")&&e.at("status")==d.report.at("status")&&e.at("exitCode")==d.report.at("exitCode"),"profile_binding");
        const auto n=static_cast<unsigned>(UInt(d.report.at("samplePairs"),3,21));
        Check(Provenance::Equivalent(e.at("summary"),Summarize(e.at("observations"),n)),"profile_summary_mismatch");
        return e;
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Check(SafePath(path),"profile_path");const auto raw=Read(root,path,Cap);
        const auto e=Decode(raw);
        const auto d=TreeProvenance::Decode(e.at("provenanceBytes").get_ref<const std::string&>());
        return {{"format","project-benchmark-native-profile-audit-v1"},{"status","validated"},{"exitCode",0},{"path",path},
            {"profileBlake3",Digest(raw)},{"provenance",TreeProvenance::Evidence(d)},{"summary",e.at("summary")},
            {"scope","internal_consistency_only"},{"approvalAuthority",false}};
    }
}
