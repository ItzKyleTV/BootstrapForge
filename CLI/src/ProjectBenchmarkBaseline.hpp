// PB-03a: append-only cooperative local baseline history, not protected authority.
namespace Baselines
{
    using namespace Protocol;
    constexpr unsigned RecordLimit=16;
    constexpr std::size_t RecordCap=2*ReportAudit::WireCap+65536,TotalCap=32*1024*1024;
    std::string Leaf(unsigned n){return "revision-"+std::to_string(n)+".json";}
    struct Entry
    {
        std::string digest;
        Json record;
    };
    struct History
    {
        std::vector<Entry> entries;
        std::size_t bytes=0;
        std::string Head() const{return entries.empty()?"none":entries.back().digest;}
    };
    Json RunnerObservation()
    {
        std::array<wchar_t,32768> path{};
        const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
        Check(n>0&&n<path.size(),"baseline_runner_identity_unavailable");
        Image image{Path(std::wstring(path.data(),n))};
        return image.Identity();
    }
    Json CaseEvidence(const Json& c)
    {
        const auto& w=c.at("workload");
        return {{"caseId",w.at("caseId")},{"caseBlake3",w.at("caseBlake3")},{"candidate",c.at("candidate")},
            {"configuration",c.at("configuration")},{"workspace",c.at("workspace")},
            {"hostLogicalProcessors",c.at("hostLogicalProcessors")},{"metricsScope",c.at("metricsScope")},
            {"declaredMetricSchema",w.at("contract").at("metrics")}};
    }
    Json RecordDocument(const Json& record)
    {
        const auto& raw=record.at("reportBytes");
        Check(raw.is_string(),"baseline_report_bytes");
        const auto& bytes=raw.get_ref<const std::string&>();
        Check(Digest(bytes)==record.at("reportBlake3").get<std::string>(),"baseline_report_digest");
        if(record.at("format")=="project-benchmark-baseline-record-v2")
        {
            auto d=Provenance::Decode(bytes);
            Check(record.at("provenance")==Provenance::Evidence(d),"baseline_provenance_binding");
            return std::move(d.report);
        }
        Check(bytes.size()<=ReportAudit::WireCap,"baseline_report_digest");
        return ReportAudit::ReadDocument(bytes);
    }
    void ValidateRecord(const Json& record,unsigned revision,const std::string& predecessor)
    {
        Check(record.is_object()&&record.contains("format"),"baseline_format");
        const bool bound=record.at("format")=="project-benchmark-baseline-record-v2";
        if(bound)Keys(record,{"format","revision","predecessor","sourceReportPath","reportBlake3","reportBytes","selection",
            "admissionRunner","policy","environmentVerified","historicalRunnerIdentityRecorded","provenance"});
        else Keys(record,{"format","revision","predecessor","sourceReportPath","reportBlake3","reportBytes","selection",
            "admissionRunner","policy","environmentVerified","historicalRunnerIdentityRecorded"});
        Check((bound||record.at("format")=="project-benchmark-baseline-record-v1")&&UInt(record.at("revision"),1,RecordLimit)==revision&&
            record.at("predecessor")==predecessor,"baseline_chain_mismatch");
        Check(SafePath(Text(record.at("sourceReportPath"),512)),"baseline_source_path");
        (void)ReportAudit::Hash(record.at("reportBlake3"));ReportAudit::Identity(record.at("admissionRunner"));
        Check(record.at("policy")=="explicit_candidate_qualified_only_unverified_environment_accepted"&&
            record.at("environmentVerified")==false&&record.at("historicalRunnerIdentityRecorded")==bound,"baseline_policy");
        auto doc=RecordDocument(record);
        const auto cases=ReportAudit::Validate(doc);
        const auto& selection=record.at("selection");
        Check(selection.is_object()&&selection.contains("caseId"),"baseline_selection");
        const auto& c=ReportAudit::Select(cases,Text(selection.at("caseId"),64));
        Check(c.at("status")=="qualified"&&selection==CaseEvidence(c),"baseline_selection");
    }
    template<class Validator> History ReadRecords(const Path& dir,Validator validate)
    {
        // Dedicated store: reject unknown names, gaps, and pending artifacts;
        // never silently ignore a damaged newer revision.
        std::set<std::string> names;
        std::error_code ec;
        std::filesystem::directory_iterator it(dir,ec),end;
        Check(!ec,"baseline_directory_read");
        for(;it!=end;it.increment(ec))
        {
            Check(!ec&&names.size()<RecordLimit,"baseline_directory_bound");
            const auto name=Utf8(it->path().filename().wstring());
            bool known=false;for(unsigned n=1;n<=RecordLimit;++n)known|=name==Leaf(n);
            Check(known&&names.insert(name).second,"baseline_unexpected_entry");
        }
        Check(!ec,"baseline_directory_read");
        History h;
        for(unsigned n=1;n<=names.size();++n)
        {
            const auto leaf=Leaf(n);Check(names.contains(leaf),"baseline_history_gap");
            Check(h.bytes<TotalCap,"baseline_storage_bound");
            auto raw=Read(dir,leaf,std::min(RecordCap,TotalCap-h.bytes));
            h.bytes+=raw.size();
            // Record wrapper contains one bounded JSON string, not a nested parsed report.
            auto j=Protocol::Parse(raw,RecordCap);
            validate(j,n,h);
            h.entries.push_back({Digest(raw),std::move(j)});
        }
        return h;
    }
    History ReadHistory(const Path& dir)
    {
        return ReadRecords(dir,[](const Json& j,unsigned n,const History& h)
        {
            ValidateRecord(j,n,h.Head());
            if(!h.entries.empty())Check(j.at("selection").at("caseBlake3")==h.entries.back().record.at("selection").at("caseBlake3")&&
                j.at("selection").at("workspace")==h.entries.back().record.at("selection").at("workspace")&&
                j.at("selection").at("hostLogicalProcessors")==h.entries.back().record.at("selection").at("hostLogicalProcessors"),"baseline_incompatible");
            if(!h.entries.empty()&&h.entries.back().record.contains("provenance"))
                Check(j.contains("provenance")&&Provenance::Equivalent(j.at("provenance").at("host"),h.entries.back().record.at("provenance").at("host")),"baseline_provenance_incompatible");
        });
    }
    template<class F> Json WithStore(const Path& root,const std::string& store,F action)
    {
        Check(SafePath(store)&&store.find('/')==store.npos&&store.size()<=64,"baseline_store_path");
        const auto dir=root/Path(store);
        Json result;
        // Existing native ancestor pinning rejects alias/reparse paths. No
        // implicit directory creation. All path operations occur in callback.
        Check(Gen::WithPinnedInspectionWorkspace(dir,[&](){result=action(dir);return true;}),"baseline_store_unavailable");
        return result;
    }
    Json Summary(const History& h)
    {
        Json entries=Json::array();
        for(const auto& e:h.entries)
        {
            const auto& r=e.record;
            entries.push_back({{"revision",r.at("revision")},{"recordBlake3",e.digest},{"predecessor",r.at("predecessor")},
                {"reportBlake3",r.at("reportBlake3")},{"selection",r.at("selection")},{"admissionRunner",r.at("admissionRunner")}});
            if(r.contains("provenance"))entries.back()["provenance"]=r.at("provenance");
        }
        return {{"format","project-benchmark-baseline-history-v1"},{"status","listed"},{"exitCode",0},{"head",h.Head()},
            {"recordCount",h.entries.size()},{"storedBytes",h.bytes},{"records",entries},{"environmentVerified",false},{"approvalAuthority",false}};
    }
    Json List(const Path& root,const std::string& store)
    {
        return WithStore(root,store,[&](const Path& dir){return Summary(ReadHistory(dir));});
    }
    bool SingleRegular(HANDLE h)
    {
        BY_HANDLE_FILE_INFORMATION i{};
        return GetFileType(h)==FILE_TYPE_DISK&&GetFileInformationByHandle(h,&i)&&i.nNumberOfLinks==1&&
            !(i.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
    }
    // Stage with CREATE_NEW, flush and verify bytes, then rename the open
    // file by handle without replacement. On uncertain failure retain the
    // stage or installed record; no implicit cleanup/recovery.
    void Publish(const Path& dir,unsigned revision,std::string_view bytes)
    {
        const auto final=dir/Path(Leaf(revision)),stage=dir/Path(Leaf(revision)+".pending");
        const auto target=final.wstring();
        std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO)+(target.size()+1)*sizeof(wchar_t),std::byte{0});
        auto* rename=reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        rename->ReplaceIfExists=FALSE;rename->RootDirectory=nullptr;
        rename->FileNameLength=static_cast<DWORD>(target.size()*sizeof(wchar_t));
        std::copy(target.begin(),target.end(),rename->FileName);
        rename->FileName[target.size()]=L'\0';
        std::string observed(bytes.size(),'\0');
        Handle file(CreateFileW(stage.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH,nullptr));
        Check(file.Valid(),"baseline_stage_collision_or_unavailable");
        Check(SingleRegular(file.value),"baseline_publication_uncertain");
        DWORD count=0;LARGE_INTEGER zero{};
        Check(WriteFile(file.value,bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr)&&count==bytes.size()&&
            FlushFileBuffers(file.value)&&SetFilePointerEx(file.value,zero,nullptr,FILE_BEGIN),"baseline_publication_uncertain");
        count=0;
        Check(ReadFile(file.value,observed.data(),static_cast<DWORD>(observed.size()),&count,nullptr)&&
            count==observed.size()&&observed==bytes&&SingleRegular(file.value),"baseline_publication_uncertain");
        Check(SetFileInformationByHandle(file.value,FileRenameInfo,rename,static_cast<DWORD>(buffer.size()))!=0,"baseline_publication_uncertain");
        Check(FlushFileBuffers(file.value)!=0,"baseline_publication_uncertain");
        file.Reset();
        try{Check(Read(dir,Leaf(revision),RecordCap)==bytes,"baseline_publication_uncertain");}
        catch(...){throw Refusal{"baseline_publication_uncertain"};}
    }
    Json Promote(const Path& root,const std::string& store,const std::string& source,const std::string& id,
        const std::string& expectedHead,const std::string& expectedReport,bool bound=false)
    {
        Check(SafePath(source)&&Id(id)&&(expectedHead=="none"||Hex(expectedHead))&&Hex(expectedReport),"baseline_options");
        Check(Lower(source).find(Lower(store)+"/")!=0,"baseline_source_in_store");
        const auto raw=Read(root,source,bound?Provenance::EnvelopeCap:ReportAudit::WireCap);
        Check(Digest(raw)==expectedReport,"baseline_source_changed");
        Json provenance,doc;
        if(bound){auto d=Provenance::Decode(raw);provenance=Provenance::Evidence(d);doc=std::move(d.report);}
        else doc=ReportAudit::ReadDocument(raw);
        const auto cases=ReportAudit::Validate(doc);
        const auto& c=ReportAudit::Select(cases,id);
        Check(c.at("status")=="qualified","baseline_regression_refused");
        const auto selection=CaseEvidence(c);
        auto runner=RunnerObservation();
        return WithStore(root,store,[&](const Path& dir)
        {
            auto h=ReadHistory(dir);
            Check(h.Head()==expectedHead,"baseline_stale_head");
            Check(h.entries.size()<RecordLimit,"baseline_record_limit");
            if(!h.entries.empty())
            {
                const auto& prior=h.entries.back().record;
                for(auto key:{"caseBlake3","workspace","hostLogicalProcessors"})
                    Check(prior.at("selection").at(key)==selection.at(key),"baseline_incompatible");
                Check(prior.at("reportBlake3")!=expectedReport,"baseline_duplicate_report");
                if(prior.contains("provenance")&&bound)
                    Check(prior.at("provenance").at("reportBlake3")!=provenance.at("reportBlake3"),"baseline_duplicate_inner_report");
                if(prior.contains("provenance"))
                    Check(bound&&Provenance::Equivalent(prior.at("provenance").at("host"),provenance.at("host")),"baseline_provenance_incompatible");
            }
            const auto revision=static_cast<unsigned>(h.entries.size()+1);
            Json record={{"format","project-benchmark-baseline-record-v1"},{"revision",revision},{"predecessor",expectedHead},
                {"sourceReportPath",source},{"reportBlake3",expectedReport},{"reportBytes",raw},{"selection",selection},
                {"admissionRunner",runner},{"policy","explicit_candidate_qualified_only_unverified_environment_accepted"},
                {"environmentVerified",false},{"historicalRunnerIdentityRecorded",false}};
            if(bound)
            {
                record["format"]="project-benchmark-baseline-record-v2";
                record["historicalRunnerIdentityRecorded"]=true;
                record["provenance"]=provenance;
            }
            const auto encoded=record.dump(),digest=Digest(encoded);
            Check(encoded.size()<=RecordCap&&encoded.size()<=TotalCap-h.bytes,"baseline_storage_bound");
            ValidateRecord(record,revision,expectedHead);
            // Allocate result before publishing; no ordinary allocation-dependent
            // success construction after publication. Verification may still fail.
            Json result={{"format","project-benchmark-baseline-promotion-v1"},{"status","promoted"},{"exitCode",0},
                {"revision",revision},{"head",digest},{"predecessor",expectedHead},{"reportBlake3",expectedReport},
                {"selection",selection},{"environmentVerified",false},{"approvalAuthority",false}};
            if(bound)result["provenance"]=provenance;
            Publish(dir,revision,encoded);
            return result;
        });
    }
    Json Compare(const Path& root,const std::string& store,const std::string& later,const std::string& expectedHead,
        const std::string& metric,const std::string& direction,unsigned threshold,bool process,bool bound=false)
    {
        Check(Hex(expectedHead),"baseline_options");
        Check(SafePath(later),"report_path");
        const auto raw=Read(root,later,bound?Provenance::EnvelopeCap:ReportAudit::WireCap);
        std::optional<Provenance::Decoded> d;
        if(bound)d=Provenance::Decode(raw);
        ReportAudit::Document b(later,bound?std::string_view(d->reportBytes):std::string_view(raw),nullptr);
        return WithStore(root,store,[&](const Path& dir)
        {
            const auto h=ReadHistory(dir);
            Check(!h.entries.empty()&&h.Head()==expectedHead,"baseline_stale_head");
            const auto& record=h.entries.back().record;
            const bool priorBound=record.contains("provenance");
            Check(!priorBound||bound,"baseline_provenance_required");
            std::optional<Provenance::Decoded> p;
            const auto& retained=record.at("reportBytes").get_ref<const std::string&>();
            if(priorBound)p=Provenance::Decode(retained);
            if(priorBound)Check(Provenance::Equivalent(p->envelope.at("host"),d->envelope.at("host")),"baseline_provenance_incompatible");
            ReportAudit::Document a(store+"/"+Leaf(static_cast<unsigned>(h.entries.size())),
                priorBound?std::string_view(p->reportBytes):std::string_view(retained),nullptr);
            auto result=ReportAudit::CompareDocuments(a,b,record.at("selection").at("caseId").get<std::string>(),metric,direction,threshold,process);
            result["baselineRecordBlake3"]=h.Head();
            result["baselineRevision"]=h.entries.size();
            result["priorReport"]["path"]=record.at("sourceReportPath");
            result["priorReport"]["retainedIn"]=a.path;
            if(priorBound||bound)
            {
                result["historicalRunnerIdentityRecorded"]=priorBound&&bound;
                result["recordedHostFieldsMatch"]=priorBound&&bound;
                result["recordedRunnerImagesMatch"]=priorBound&&bound&&Provenance::Equivalent(p->envelope.at("runnerImage"),d->envelope.at("runnerImage"));
                if(priorBound)result["priorProvenance"]=Provenance::Evidence(*p);
                if(bound){result["laterProvenance"]=Provenance::Evidence(*d);result["laterEnvelopeBlake3"]=Digest(raw);}
            }
            return result;
        });
    }
}