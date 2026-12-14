// ABA-06a: advisory classification of a retained failed build, never an edit or launch.
namespace FailureDiagnostics
{
    using namespace CaptureTransaction;
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    using ChangeCoordination::RefJson;
    struct Context
    {
        Json snapshot;
        Ref scope;
        std::string config,build;
        std::vector<Ref> refs;
    };
    Context Bind(const Path& root,Reader& reader,const Json& e,const Json& r,bool managed)
    {
        Context c;
        if(managed)
        {
            const auto m=DecodeRef(e.at("managed")),rr=DecodeRef(e.at("reconciliation")),before=DecodeRef(e.at("beforeEdit"));
            c.scope=DecodeRef(e.at("scope"));c.refs={m,rr,before};
            const auto p=Parse(Read(reader,m,ManifestCap)),report=Parse(Read(reader,rr,OutputCap),16,160000);
            c.config=Text(p.at("configuration"),16);c.build=Text(p.at("buildDirectory"),512);
            const auto fragment=DecodeRef(p.at("fragment"));
            Check(p.at("format")=="managed-cmake-sources-v1"&&report.at("format")=="managed-cmake-reconciliation-v1"&&
                report.at("status")=="proposal_ready"&&report.at("manifestBlake3")==m.digest&&report.at("workspace")==Key(root)&&
                report.at("configuration")==c.config&&report.at("target")==p.at("target")&&report.at("fragment")==fragment.path&&
                r.at("target")==p.at("target")&&r.at("journalFingerprint")==e.at("journalFingerprint"),"diagnostic_context");
            const auto journal=Text(e.at("journalFile"),128),jh=Text(e.at("journalFingerprint"),64);
            Check(SafePath(journal)&&journal.find('/')==journal.npos&&journal.ends_with(".bfjournal")&&Hex(jh),"diagnostic_journal");
            Gen::RecoveryJournalStore store;Gen::RecoveryJournalInspectionLimits limits;
            limits.Journal.MaxEntries=1;limits.Journal.MaxEncodedBytes=2*ReportCap;limits.Journal.MaxSnapshotBytes=ReportCap;
            limits.MaxEntries=1;limits.MaxFileBytes=ReportCap;limits.MaxAggregateBytes=ReportCap;limits.MaxJournalReadBytes=2*ReportCap;
            const auto dir=root/L".bootstrapforge"/L"journals";
            const auto record=store.Read(root,dir,journal,limits.Journal);
            Check(record.Succeeded()&&record.Record->IntegrityBlake3()==jh&&record.Record->Entries().size()==1,"diagnostic_journal");
            const auto& entry=record.Record->Entries().front();const auto& preview=report.at("preview");
            Check(entry.RelativePath()==fragment.path&&entry.OriginalBlake3()==fragment.digest&&
                preview.at("originalBlake3")==fragment.digest&&preview.at("proposedBlake3")==entry.ProposedBlake3()&&
                preview.at("proposedContent")==entry.ProposedBytes(),"diagnostic_journal_binding");
            const auto observed=store.Inspect(root,dir,journal,limits);
            Check(observed.IsComplete()&&observed.JournalFingerprint==jh&&observed.Entries.size()==1&&
                observed.Entries.front().RelativePath==fragment.path&&observed.Entries.front().State==Gen::RecoveryJournalEntryState::Proposed,
                "diagnostic_journal_state");
            c.snapshot=Parse(Read(reader,before,OutputCap),16,160000);
            const auto rows=ChangeSnapshots::Validate(c.snapshot,root);
            Check(rows.contains(Lower(fragment.path))&&rows.at(Lower(fragment.path)).at("path")==fragment.path&&
                rows.at(Lower(fragment.path)).at("blake3")==fragment.digest&&
                rows.at(Lower(fragment.path)).at("bytes")==entry.OriginalBytes().size(),"diagnostic_snapshot_binding");
            for(auto& row:c.snapshot["files"])if(row.at("path")==fragment.path)
            {row["bytes"]=entry.ProposedBytes().size();row["blake3"]=entry.ProposedBlake3();}
            Check(r.at("postEditSnapshotBytes")==c.snapshot.dump()&&r.at("postEditSnapshotBlake3")==Hash(c.snapshot.dump()),"diagnostic_snapshot_binding");
            const auto& refs=p.at("references");Check(refs.is_array()&&refs.size()<=32,"diagnostic_reference_bound");
            for(const auto& x:refs){auto ref=DecodeRef(x);if(Lower(ref.path)!=Lower(c.build+"/CMakeCache.txt"))c.refs.push_back(ref);}
        }
        else
        {
            const auto review=DecodeRef(e.at("reviewedPlan")),request=DecodeRef(e.at("request"));
            const auto p=Parse(Read(reader,review,OutputCap),16,160000),req=Parse(Read(reader,request,ManifestCap));
            const auto change=DecodeRef(p.at("changeReport")),coord=DecodeRef(p.at("coordination"));
            const auto report=Parse(Read(reader,change,OutputCap),16,160000);
            c.config=Text(p.at("configuration"),16);c.build=Text(e.at("buildDirectory"),512);
            Check(p.at("format")=="coordinated-build-plan-v1"&&req.at("format")=="coordinated-build-request-v1"&&
                p.at("manifestBlake3")==request.digest&&p.at("workspace")==Key(root)&&req.at("configuration")==c.config&&
                req.at("coordination")==p.at("coordination")&&req.at("changeReport")==p.at("changeReport")&&
                r.at("reviewedPlan")==e.at("reviewedPlan")&&r.at("buildDirectory")==c.build&&
                r.at("mode")=="default_build_all_tests"&&e.at("mode")=="default_build_all_tests","diagnostic_context");
            const auto raw=report.at("liveSnapshotBytes").get<std::string>();
            Check(p.at("liveSnapshotBlake3")==Hash(raw)&&r.at("liveSnapshotBlake3")==Hash(raw),"diagnostic_snapshot_binding");
            c.snapshot=Parse(raw,16,160000);c.scope=DecodeRef(report.at("scope"));
            c.refs={review,request,change,coord};
            const auto& refs=e.at("references");Check(refs.is_array()&&refs.size()<=32,"diagnostic_reference_bound");
            for(const auto& x:refs)c.refs.push_back(DecodeRef(x));
            c.refs.push_back(DecodeRef(e.at("index")));c.refs.push_back(DecodeRef(e.at("codemodel")));
        }
        Check((c.config=="Debug"||c.config=="Release")&&r.at("configuration")==c.config&&SafePath(c.build),"diagnostic_context");
        (void)ChangeSnapshots::Validate(c.snapshot,root);
        Check(c.snapshot.at("scopeBlake3")==c.scope.digest&&c.snapshot.at("scopeBytes")==Read(reader,c.scope,ManifestCap),"diagnostic_scope");
        return c;
    }
    unsigned Number(std::string_view s)
    {
        if(s.empty()||s.size()>7||s.find_first_not_of("0123456789")!=s.npos)return 0;
        unsigned n=0;for(char ch:s)n=n*10+static_cast<unsigned>(ch-'0');return n;
    }
    bool Token(std::string_view line,std::string_view symbol)
    {
        const auto ident=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_';};
        for(std::size_t i=line.find(symbol);i!=line.npos;i=line.find(symbol,i+1))
            if((i==0||!ident(line[i-1]))&&(i+symbol.size()==line.size()||!ident(line[i+symbol.size()])))return true;
        return false;
    }
    Json Classify(const Path& root,const Context& c,const std::string& log)
    {
        const auto rows=ChangeSnapshots::Validate(c.snapshot,root);
        Reader reader{root};Json diagnostics=Json::array();unsigned errors=0,unsupported=0,physical=0;
        for(const auto& raw:IncludeProbe::Lines(log))
        {
            ++physical;
            const auto lower=Lower(raw);
            if(lower.find("error ")==lower.npos&&lower.find("error:")==lower.npos)continue;
            Check(++errors<=128,"diagnostic_count_bound");
            if(raw.size()>2048||std::any_of(raw.begin(),raw.end(),[](unsigned char ch){return ch<32||ch>126;}))
            {++unsupported;continue;}
            auto line=std::string_view(raw);const auto start=line.find_first_not_of(' ');
            if(start==line.npos){++unsupported;continue;}line.remove_prefix(start);
            const auto marker=line.find("): error "),open=line.find('(');
            if(marker==line.npos||open==line.npos||open>=marker){++unsupported;continue;}
            const auto location=line.substr(open+1,marker-open-1);const auto comma=location.find(',');
            const auto number=Number(location.substr(0,comma));
            const auto column=comma==location.npos?0:Number(location.substr(comma+1));
            if(!number||(comma!=location.npos&&!column)){++unsupported;continue;}
            const auto path=std::string(line.substr(0,open));
            if(!LocalAbsolute(path)){++unsupported;continue;}
            const auto local=LocalPath(path,Key(root));
            if(local.empty()||!rows.contains(local)||(!Source(local)&&!Header(local))){++unsupported;continue;}
            const auto message=line.substr(marker+9);const auto colon=message.find(": ");
            if(colon==message.npos){++unsupported;continue;}
            const auto code=std::string(message.substr(0,colon));
            if(code.size()!=5||code[0]!='C'||Number(std::string_view(code).substr(1))==0){++unsupported;continue;}
            const auto& row=rows.at(local);const auto source=Text(row.at("path"),512);
            const auto bytes=reader.Read(source,ReportCap);
            Check(row.at("blake3")==Hash(bytes)&&row.at("bytes")==bytes.size(),"diagnostic_source_changed");
            const auto lines=IncludeProbe::Lines(bytes);
            if(number>lines.size()){++unsupported;continue;}
            auto desc=message.substr(colon+2);std::string symbol;
            if((code=="C2065"||code=="C3861")&&desc.starts_with("'"))
            {
                const auto end=desc.find('\'',1);
                if(end!=desc.npos&&IncludeProbe::Identifier(desc.substr(1,end-1))&&
                    desc.substr(end+1).starts_with(code=="C2065"?": undeclared identifier":": identifier not found")&&
                    Token(lines[number-1],desc.substr(1,end-1)))symbol=std::string(desc.substr(1,end-1));
            }
            diagnostics.push_back({{"logLine",physical},{"logLineBlake3",Hash(raw)},{"source",source},{"sourceBlake3",row.at("blake3")},
                {"line",number},{"column",column},{"code",code},{"classification",symbol.empty()?"unsupported_compiler_error":"missing_identifier"},
                {"symbol",symbol.empty()?Json(nullptr):Json(symbol)}});
        }
        Json candidate=nullptr;
        if(errors==1&&unsupported==0&&diagnostics.size()==1&&!diagnostics[0].at("symbol").is_null()&&
            Source(diagnostics[0].at("source").get<std::string>()))
        {
            const auto& row=diagnostics[0];
            candidate={{"kind","investigate_include_candidates"},{"source",row.at("source")},{"sourceBlake3",row.at("sourceBlake3")},
                {"symbol",row.at("symbol")},{"requiresFreshCompilerReproduction",true},{"requiresSelectedTargetContext",true}};
        }
        return {{"errorLines",errors},{"unsupportedLines",unsupported},{"diagnostics",diagnostics},{"candidate",candidate}};
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"diagnostic_manifest_digest");
        const auto m=Parse(raw);Keys(m,{"format","execution","receipt"});
        Check(m.at("format")=="failed-build-diagnostics-v1","diagnostic_manifest_format");
        const auto execution=DecodeRef(m.at("execution")),receipt=DecodeRef(m.at("receipt"));
        const auto e=Parse(Read(reader,execution,ManifestCap)),r=Parse(Read(reader,receipt,OutputCap),16,160000);
        const bool managed=e.at("format")=="managed-cmake-execution-v2";
        Check((managed||e.at("format")=="coordinated-build-execution-v2")&&
            r.at("format")== (managed?"managed-cmake-execution-result-v2":"coordinated-build-execution-result-v2")&&
            r.at("workspace")==Key(root)&&r.at("manifestBlake3")==execution.digest&&r.at("status")=="execution_failed"&&r.at("exitCode")==8&&
            r.at("failedStage")=="default_build"&&r.at("reason")==(managed?"managed_execution_stage_failed":"coordinated_execution_stage_failed")&&
            r.at("activeStage").is_null()&&r.at("completionEvidenceReady")==false&&r.at("executionAuthenticated")==false&&
            r.at("approvalAuthority")==false&&r.at("baselineAdvanced")==false,"diagnostic_failed_build_required");
        const auto c=Bind(root,reader,e,r,managed);
        const auto inventoryRef=DecodeRef(e.at("testInventory"));const auto inventory=Parse(Read(reader,inventoryRef,ReportCap));
        const auto sequence=managed?std::vector<std::string>{"configure","inventory_after_configure","default_build"}:
            std::vector<std::string>{"inventory_before","default_build"};
        const auto& stages=r.at("stages");const auto& logs=r.at("retainedLogs");
        Check(stages.is_array()&&logs.is_array()&&stages.size()==sequence.size()&&logs.size()==sequence.size(),"diagnostic_stages");
        std::size_t total=0;std::string failed;
        for(std::size_t i=0;i<sequence.size();++i)
        {
            const auto& stage=stages.at(i);const auto& retained=logs.at(i);
            Keys(stage,{"name","execution"});Keys(retained,{"stage","hex"});
            Check(stage.at("name")==sequence[i]&&retained.at("stage")==sequence[i],"diagnostic_stages");
            const auto& x=stage.at("execution");const auto log=CoordinatedCompletion::DecodeLog(retained.at("hex"),total);
            Keys(x,{"rootExitCode","jobQuiescent","jobProcessCount","jobTerminatedProcesses","wallMilliseconds",
                "combinedLogBytes","combinedLogBlake3","diagnosticTail","allDescendantExitCodesVerified"});
            const bool last=i+1==sequence.size();
            Check(x.at("rootExitCode").is_number_integer()&&(last?x.at("rootExitCode")!=0:x.at("rootExitCode")==0)&&
                x.at("jobQuiescent")==true&&x.at("jobTerminatedProcesses")==0&&UInt(x.at("jobProcessCount"),1,256)>=1&&
                x.at("combinedLogBytes")==log.size()&&x.at("combinedLogBlake3")==Hash(log)&&
                x.at("allDescendantExitCodesVerified")==false,"diagnostic_log_binding");
            auto tail=log.substr(log.size()>8192?log.size()-8192:0);
            for(auto& ch:tail)if(static_cast<unsigned char>(ch)>126||(ch<32&&ch!='\n'&&ch!='\r'&&ch!='\t'))ch='?';
            Check(x.at("diagnosticTail")==tail,"diagnostic_log_tail");
            if(sequence[i].starts_with("inventory_"))Check(Parse(log,16,160000)==inventory,"diagnostic_inventory");
            if(last)failed=log;
        }
        const auto verify=[&]{
            Reader fresh{root};Check(Hash(fresh.Read(manifest,ManifestCap))==digest,"diagnostic_manifest_changed");
            for(const auto& ref:{execution,receipt,inventoryRef})(void)Read(fresh,ref,OutputCap);
            for(const auto& ref:c.refs)(void)Read(fresh,ref,OutputCap);
            Check(ChangeSnapshots::Snapshot(root,c.scope.path,c.scope.digest)==c.snapshot,"diagnostic_inputs_changed");
        };
        verify();
        auto out=Classify(root,c,failed);verify();
        out["format"]="failed-build-diagnostics-result-v1";out["status"]=out.at("candidate").is_null()?"no_correction_candidate":"candidate_for_investigation";
        out["exitCode"]=0;out["workspace"]=Key(root);out["configuration"]=c.config;out["manifestBlake3"]=digest;
        out["execution"]=RefJson(execution);out["receipt"]=RefJson(receipt);out["snapshotBlake3"]=Hash(c.snapshot.dump());
        out["failedLogBlake3"]=Hash(failed);out["selectedInputsMatched"]=true;out["executionAuthenticated"]=false;
        out["approvalAuthority"]=false;out["executionAuthority"]=false;out["workspaceChanged"]=false;out["requiresFullQualification"]=true;
        Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
