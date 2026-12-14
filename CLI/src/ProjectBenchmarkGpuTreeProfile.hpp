// PB05b.2b: bounded live member observations; never a whole-job GPU total.
namespace GpuTreeProfile
{
    using namespace Protocol;
    constexpr unsigned MaxSelected=4,MaxPairs=7;
    constexpr std::size_t Cap=ReportAudit::WireCap;
    constexpr std::string_view Scope="selected_live_verified_job_members_single_intervals_not_job_total";
    struct Member
    {
        std::string selection;
        std::unique_ptr<GpuProfile::Sampler> sampler;
    };
    struct Sampler
    {
        HANDLE root,job;DWORD rootPid;
        Clock::time_point start;
        bool selected=false;
        double selectionMs=0;
        std::map<DWORD,Member> members;
        Sampler(HANDLE r,HANDLE j,DWORD p,Clock::time_point s):root(r),job(j),rootPid(p),start(s){}
        template<class Descendants> void Tick(const Descendants& descendants)
        {
            if(!selected)
            {
                if(Clock::now()-start<GpuProfile::Delay)return;
                selected=true;
                selectionMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
                unsigned count=0;
                const auto select=[&](DWORD pid,HANDLE h)
                {
                    BOOL member=FALSE;
                    const bool live=GetProcessId(h)==pid&&WaitForSingleObject(h,0)==WAIT_TIMEOUT&&IsProcessInJob(h,job,&member)&&member;
                    auto& entry=members[pid];
                    if(!live){entry.selection="not_live_at_selection";return;}
                    if(count==MaxSelected){entry.selection="selection_cap";return;}
                    entry.selection="selected";
                    entry.sampler=std::make_unique<GpuProfile::Sampler>(h,job,pid,start);++count;
                };
                select(rootPid,root);
                for(const auto& [pid,h]:descendants)select(pid,h->value);
            }
            // Selection is frozen. Each selected handle has its own query and interval.
            for(auto& [pid,m]:members)if(m.sampler)m.sampler->Tick();
        }
        template<class Descendants> Json Result(const Descendants& descendants) const
        {
            Json rows=Json::array();
            const auto add=[&](DWORD pid)
            {
                const auto i=members.find(pid);
                const auto state=!selected?"selection_not_reached":i==members.end()?"not_retained_at_selection":i->second.selection;
                Json obs=nullptr;
                if(i!=members.end()&&i->second.sampler)
                {
                    obs=i->second.sampler->Result();
                    if(obs.at("status")=="root_not_live")obs["status"]="member_not_live";
                }
                rows.push_back({{"ordinal",rows.size()},{"selection",state},{"observation",std::move(obs)}});
            };
            add(rootPid);for(const auto& [pid,h]:descendants)add(pid);
            return {{"selectionMilliseconds",selected?Json(selectionMs):Json(nullptr)},{"members",std::move(rows)}};
        }
    };
    struct Counts{unsigned members=0,selected=0,sampled=0,valid=0,cap=0,late=0,notLive=0,notReached=0;double cost=0;};
    Counts Validate(const Json& j,unsigned expected,double rootWall,double jobWall)
    {
        Keys(j,{"selectionMilliseconds","members"});
        const bool selected=!j.at("selectionMilliseconds").is_null();
        const double time=selected?ReportAudit::Number(j.at("selectionMilliseconds"),400,jobWall+0.001):0;
        const auto& rows=j.at("members");
        Check(rows.is_array()&&rows.size()>=1&&rows.size()<=64&&(!expected||rows.size()==expected),"gpu_tree_members");
        Counts c;c.members=static_cast<unsigned>(rows.size());
        for(unsigned i=0;i<rows.size();++i)
        {
            const auto& row=rows.at(i);
            Keys(row,{"ordinal","selection","observation"});
            Check(UInt(row.at("ordinal"),0,63)==i,"gpu_tree_ordinal");
            const auto state=Text(row.at("selection"),32);
            const auto& obs=row.at("observation");
            if(state=="selected")
            {
                Check(selected&&++c.selected<=MaxSelected&&obs.is_object(),"gpu_tree_selection");
                Check(i!=0||time<=rootWall+0.001,"gpu_tree_selection");
                Json o=obs;
                if(o.contains("status")&&o.at("status")=="member_not_live")o["status"]="root_not_live";
                else Check(!o.contains("status")||o.at("status")!="root_not_live","gpu_tree_member_status");
                GpuProfile::ValidateObservation(o,i?jobWall:rootWall);
                const auto prime=o.at("primeMilliseconds").get<double>(),final=o.at("finalMilliseconds").get<double>();
                Check((prime==0||prime>=time)&&(final==0||final>=time)&&prime<=jobWall+0.001&&final<=jobWall+0.001,"gpu_tree_interval");
                c.cost+=o.at("samplerMilliseconds").get<double>();
                if(o.at("status")=="sampled")++c.sampled;
                for(const auto& v:o.at("values"))if(v.at("status")=="observed")++c.valid;
            }
            else
            {
                Check(obs.is_null(),"gpu_tree_selection");
                if(state=="selection_not_reached"){Check(!selected,"gpu_tree_selection");++c.notReached;}
                else
                {
                    Check(selected,"gpu_tree_selection");
                    if(state=="not_live_at_selection")++c.notLive;
                    else if(state=="not_retained_at_selection"){Check(i!=0,"gpu_tree_selection");++c.late;}
                    else if(state=="selection_cap"){Check(i!=0,"gpu_tree_selection");++c.cap;}
                    else throw Refusal{"gpu_tree_selection"};
                }
            }
        }
        Check(!c.cap||c.selected==MaxSelected,"gpu_tree_selection");
        return c;
    }
    Json Summary(const Json& rows,const Json& report,const Json& cycle)
    {
        const auto n=static_cast<unsigned>(UInt(report.at("samplePairs"),3,MaxPairs));
        Check(rows.is_array()&&rows.size()==2*n+2,"gpu_tree_sample_count");
        const auto& cycleRows=cycle.at("observations");
        Check(cycleRows.size()==rows.size(),"gpu_tree_cycle_members");
        Json result=Json::object();
        for(unsigned arm=0;arm<2;++arm)
        {
            const auto label=arm?"candidate":"baseline";
            Counts sum;std::vector<double> costs;
            for(unsigned i=0;i<=n;++i)
            {
                const auto index=i==0?arm:2*i+((i%2==1)?arm:1-arm);
                const auto& row=rows.at(index);
                Keys(row,{"arm","trial","observation"});
                Check(row.at("arm")==label&&UInt(row.at("trial"),0,n)==i,"gpu_tree_sample_order");
                const auto& cycleMembers=cycleRows.at(index).at("observation").at("members");
                unsigned count=static_cast<unsigned>(cycleMembers.size());
                double rootWall=1e9,jobWall=1e9;
                if(i)
                {
                    const auto& sample=report.at("pairs").at(i-1).at(label);
                    Check(count==UInt(sample.at("observedProcessCount"),1,64),"gpu_tree_cycle_members");
                    rootWall=sample.at("rootObservedWallMilliseconds").get<double>();
                    jobWall=sample.at("wallMilliseconds").get<double>();
                }
                const auto c=Validate(row.at("observation"),count,rootWall,jobWall);
                if(!i)continue;
                sum.members+=c.members;sum.selected+=c.selected;sum.sampled+=c.sampled;sum.valid+=c.valid;
                sum.cap+=c.cap;sum.late+=c.late;sum.notLive+=c.notLive;sum.notReached+=c.notReached;costs.push_back(c.cost);
            }
            result[label]={{"retainedMemberTrials",sum.members},{"selectedMemberTrials",sum.selected},
                {"sampledMemberTrials",sum.sampled},{"observedCounterValues",sum.valid},{"selectionCapMemberTrials",sum.cap},
                {"notRetainedAtSelectionMemberTrials",sum.late},{"notLiveAtSelectionMemberTrials",sum.notLive},
                {"selectionNotReachedMemberTrials",sum.notReached},{"medianSamplerMilliseconds",ReportAudit::Middle(std::move(costs))}};
        }
        return result;
    }
    Json Wrap(const Json& cycle,const Json& rows)
    {
        const auto bytes=cycle.dump();(void)CycleProfile::Decode(bytes);
        const auto native=NativeProfile::Decode(cycle.at("nativeProfileBytes").get_ref<const std::string&>());
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        Json e={{"format","project-benchmark-gpu-members-profile-v1"},{"status",d.report.at("status")},{"exitCode",d.report.at("exitCode")},
            {"cycleProfileBytes",bytes},{"cycleProfileBlake3",Digest(bytes)},{"reportBlake3",d.envelope.at("reportBlake3")},
            {"scope",Scope},{"maxSelectedMembers",MaxSelected},{"observations",rows},{"summary",Summary(rows,d.report,cycle)},
            {"executionAuthenticated",false},{"environmentVerified",false},{"approvalAuthority",false}};
        (void)ReportAudit::ReadDocument(e.dump());return e;
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Check(SafePath(path),"profile_path");const auto raw=Read(root,path,Cap);const auto e=ReportAudit::ReadDocument(raw);
        Keys(e,{"format","status","exitCode","cycleProfileBytes","cycleProfileBlake3","reportBlake3","scope","maxSelectedMembers","observations","summary",
            "executionAuthenticated","environmentVerified","approvalAuthority"});
        Check(e.at("format")=="project-benchmark-gpu-members-profile-v1"&&Text(e.at("scope"),128)==Scope&&
            UInt(e.at("maxSelectedMembers"),MaxSelected,MaxSelected)==MaxSelected&&e.at("executionAuthenticated")==false&&
            e.at("environmentVerified")==false&&e.at("approvalAuthority")==false,"gpu_tree_format");
        Check(e.at("cycleProfileBytes").is_string(),"gpu_tree_profile_bytes");
        const auto& bytes=e.at("cycleProfileBytes").get_ref<const std::string&>();
        Check(Digest(bytes)==ReportAudit::Hash(e.at("cycleProfileBlake3")),"gpu_tree_profile_digest");
        const auto cycle=CycleProfile::Decode(bytes);
        const auto native=NativeProfile::Decode(cycle.at("nativeProfileBytes").get_ref<const std::string&>());
        const auto d=TreeProvenance::Decode(native.at("provenanceBytes").get_ref<const std::string&>());
        Check(e.at("reportBlake3")==d.envelope.at("reportBlake3")&&e.at("status")==d.report.at("status")&&e.at("exitCode")==d.report.at("exitCode"),"gpu_tree_binding");
        Check(Provenance::Equivalent(e.at("summary"),Summary(e.at("observations"),d.report,cycle)),"gpu_tree_summary_mismatch");
        return {{"format","project-benchmark-gpu-members-profile-audit-v1"},{"status","validated"},{"exitCode",0},{"path",path},
            {"profileBlake3",Digest(raw)},{"provenance",TreeProvenance::Evidence(d)},{"summary",e.at("summary")},
            {"scope","internal_consistency_only"},{"approvalAuthority",false}};
    }
}
