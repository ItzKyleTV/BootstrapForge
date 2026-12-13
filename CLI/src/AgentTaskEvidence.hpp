// WA-08b.1: typed read-only evidence adapters; no interactive approval synthesis.
namespace AgentTaskEvidence
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    namespace Cli=BootstrapForge::CLI;
    bool Supports(std::string_view op)
    {
        return op=="review_edit"||op=="verify_applied_edit"||op=="select_build"||op=="audit_benchmark";
    }
    bool Allowed(std::string_view op,std::string_view status)
    {
        if(op=="review_edit")return status=="ready_for_native_approval";
        if(op=="verify_applied_edit")return status=="journal_and_targets_matched";
        if(op=="select_build")return status=="focused"||status=="full";
        return op=="audit_benchmark"&&status=="validated";
    }
    struct Selection
    {
        Json manifest;
        std::vector<Ref> refs;
    };
    Selection Decode(std::string_view op,const std::string& raw)
    {
        Selection s{Parse(raw),{}};
        const auto& m=s.manifest;
        if(op=="review_edit"||op=="verify_applied_edit")
        {
            if(op=="review_edit")Keys(m,{"format","proposal","fullReview","compactReview"});
            else Keys(m,{"format","proposal","fullReview","compactReview","applyReceipt","journalFile","journalFingerprint"});
            Check(m.at("format")==(op=="review_edit"?"agent-task-edit-review-v1":"agent-task-applied-edit-v1"),"task_evidence_format");
            for(const auto key:{"proposal","fullReview","compactReview"})s.refs.push_back(DecodeRef(m.at(key)));
            if(op=="verify_applied_edit")
            {
                s.refs.push_back(DecodeRef(m.at("applyReceipt")));
                const auto journal=Text(m.at("journalFile"),128),hash=Text(m.at("journalFingerprint"),64);
                Check(SafePath(journal)&&journal.find('/')==journal.npos&&journal.ends_with(".bfjournal")&&Hex(hash),"task_journal_identity");
            }
        }
        else if(op=="select_build")
        {
            Keys(m,{"format","configuration","index","testInventory","changed"});
            Check(m.at("format")=="agent-task-build-selection-v1","task_evidence_format");
            Check(m.at("configuration")=="Release"||m.at("configuration")=="Debug","task_build_configuration");
            s.refs={DecodeRef(m.at("index")),DecodeRef(m.at("testInventory"))};
            const auto& changed=m.at("changed");
            Check(changed.is_array()&&!changed.empty()&&changed.size()<=16,"task_changed_bound");
            for(const auto& row:changed)s.refs.push_back(DecodeRef(row));
        }
        else
        {
            Keys(m,{"format","report","runnerPath","runnerBlake3"});
            Check(m.at("format")=="agent-task-benchmark-audit-v1","task_evidence_format");
            s.refs={DecodeRef(m.at("report"))};
            const auto path=Text(m.at("runnerPath")),hash=Text(m.at("runnerBlake3"),64);
            Check(LocalAbsolute(path)&&Lower(Path(path).filename().string())=="bootstrapforgeprojectbenchmark.exe"&&Hex(hash),"task_benchmark_runner");
        }
        std::set<std::string> seen;
        for(const auto& ref:s.refs)Check(seen.insert(Lower(ref.path)).second,"task_evidence_duplicate");
        return s;
    }
    struct EditReview
    {
        std::string proposal;
        Json full,compact,targets=Json::array();
        std::string plan;
    };
    EditReview Review(const Path& root,const Selection& s)
    {
        Reader reader{root};
        EditReview e;
        e.proposal=Read(reader,s.refs[0],ManifestCap);
        const auto fullBytes=Read(reader,s.refs[1],ReportCap),compactBytes=Read(reader,s.refs[2],ReportCap);
        e.full=Parse(fullBytes,24,160000);e.compact=Parse(compactBytes,24,160000);
        const auto compact=Cli::ParseDelegatedEditReview(compactBytes);
        Check(compact.Status==Cli::DelegatedEditReviewStatus::Ready,"task_edit_compact_review");
        Check(compact.Review.OrderedTargets.size()<=8,"task_edit_target_bound");
        e.plan=compact.Review.PlanBlake3;
        auto normalized=e.full;
        Check(normalized.at("plan").at("summaryOnly")==false&&normalized.at("operations").size()==compact.Review.OrderedTargets.size(),"task_edit_full_review");
        normalized["plan"]["summaryOnly"]=true;
        std::set<std::string> paths;
        std::size_t total=0;
        for(std::size_t i=0;i<compact.Review.OrderedTargets.size();++i)
        {
            const auto& t=compact.Review.OrderedTargets[i];
            Check(SafePath(t.Path)&&paths.insert(Lower(t.Path)).second,"task_edit_target_path");
            auto& op=normalized["operations"][i];
            const auto& co=e.compact.at("operations")[i];
            Check(op.at("path")==t.Path&&op.at("edit").at("originalBlake3")==t.OriginalBlake3&&
                op.at("edit").at("proposedBlake3")==t.ProposedBlake3,"task_edit_full_review");
            for(const auto key:{"existingContent","proposedContent"})
            {
                const auto& content=op.at(key);const auto& other=co.at(key);
                const auto bytes=content.at("value").get<std::string>();
                Check(bytes.size()<=ReportCap&&total+bytes.size()<=2*ReportCap,"task_edit_content_bound");
                total+=bytes.size();
                Check(content.at("availability")=="available"&&content.at("encoding")=="utf-8"&&
                    content.at("sizeBytes")==bytes.size()&&content.at("blake3")==Hash(bytes)&&
                    other.at("availability")=="available"&&other.at("sizeBytes")==bytes.size()&&
                    other.at("blake3")==Hash(bytes)&&other.at("payloadOmitted")==true&&!other.contains("value"),"task_edit_content_binding");
                // Compare all non-payload fields after canonicalizing only known transport fields.
                op[key]={{"availability","available"},{"sizeBytes",bytes.size()},{"blake3",Hash(bytes)}};
            }
            e.targets.push_back({{"path",t.Path},{"originalBlake3",t.OriginalBlake3},{"proposedBlake3",t.ProposedBlake3}});
        }
        auto compactNormalized=e.compact;
        for(auto& op:compactNormalized["operations"])
            for(const auto key:{"existingContent","proposedContent"})
            {
                const auto c=op.at(key);
                op[key]={{"availability","available"},{"sizeBytes",c.at("sizeBytes")},{"blake3",c.at("blake3")}};
            }
        Check(AdaptiveAgent::Equal(normalized,compactNormalized),"task_edit_reviews_differ");
        return e;
    }
    Json FreshReview(const Path& root,const Selection& s)
    {
        auto e=Review(root,s);
        for(bool compact:{false,true})
        {
            std::vector<std::string> args={"dry-run","--workspace",root.string(),"--command-file","-","--json"};
            if(compact)args.push_back("--summary-only");
            std::istringstream input(e.proposal);std::ostringstream output,error;
            const auto result=Cli::CliApplication{}.Run(args,input,output,error,false);
            Check(result.Succeeded()&&output.str().size()<=ReportCap,"task_native_review_refused");
            const auto observed=Parse(output.str(),24,160000);
            Check(AdaptiveAgent::Equal(observed,compact?e.compact:e.full),"task_native_review_changed");
        }
        return {{"format","agent-task-edit-review-result-v1"},{"status","ready_for_native_approval"},{"exitCode",0},
            {"workspace",Key(root)},{"proposal",RefJson(s.refs[0])},{"fullReview",RefJson(s.refs[1])},
            {"compactReview",RefJson(s.refs[2])},{"planBlake3",e.plan},{"targets",e.targets},
            {"nativeApprovalRequired",true},{"workspaceChanged",false},{"approvalAuthority",false}};
    }
    Json Applied(const Path& root,const Selection& s)
    {
        const auto e=Review(root,s);Reader reader{root};
        const auto a=Parse(Read(reader,s.refs[3],ReportCap),24,160000);
        const auto journal=Text(s.manifest.at("journalFile"),128),jh=Text(s.manifest.at("journalFingerprint"),64);
        const auto& p=a.at("recoveryJournal");const auto n=e.targets.size();
        Check(a.at("schemaVersion")==1&&a.at("application")=="BootstrapForge"&&a.at("operation")=="apply"&&
            a.at("status")=="success"&&a.at("exitCode")==0&&a.at("workspaceChanged")==true&&
            a.at("targetResultsComplete")==true&&a.at("targetResultsOmitted")==0&&a.at("outputTruncated")==false&&
            a.at("operations").size()==n&&p.at("requestedFile")==journal&&p.at("fingerprint")==jh&&
            p.at("publication").at("state")=="published_verified"&&p.at("publication").at("verified")==true&&
            p.at("publication").at("uncertain")==false&&p.at("publication").at("residualArtifactPossible")==false&&
            p.at("approvals").at("batch")=="approved"&&p.at("approvals").at("publication")=="approved"&&
            p.at("approvals").at("changedFilesApproved")==n&&p.at("approvals").at("changedFilesDenied")==0&&
            p.at("targetOutcome").at("changed")==n&&p.at("targetOutcome").at("uncertain")==false&&
            p.at("targetOutcome").at("partial")==false&&p.at("targetOutcome").at("mutationPossible")==0&&
            p.at("targetOutcome").at("residualArtifactPossible")==false,"task_apply_receipt");
        const auto dir=root/L".bootstrapforge"/L"journals";
        Gen::RecoveryJournalStore store;Gen::RecoveryJournalInspectionLimits limits;
        limits.Journal.MaxEntries=8;limits.Journal.MaxEncodedBytes=4*ReportCap;limits.Journal.MaxSnapshotBytes=ReportCap;
        limits.MaxEntries=8;limits.MaxFileBytes=ReportCap;limits.MaxAggregateBytes=2*ReportCap;limits.MaxJournalReadBytes=4*ReportCap;
        const auto record=store.Read(root,dir,journal,limits.Journal);
        Check(record.Succeeded()&&record.Record->IntegrityBlake3()==jh&&record.Record->Entries().size()==n,"task_journal_binding");
        const auto observed=store.Inspect(root,dir,journal,limits);
        Check(observed.IsComplete()&&observed.JournalFingerprint==jh&&observed.Entries.size()==n,"task_journal_observation");
        std::set<std::string> verified;
        for(std::size_t i=0;i<n;++i)
        {
            const auto& op=a.at("operations")[i];const auto& t=e.targets[i];const auto& full=e.full.at("operations")[i];
            const auto path=Text(t.at("path"),512);
            Check(op.at("id")==i+1&&op.at("type")=="edit_file"&&op.at("path")==path&&op.at("status")=="completed"&&
                op.at("approvalDecision")=="approved"&&op.at("changed")==true&&op.at("mutationPossible")==false&&
                op.at("residualArtifactPossible")==false,"task_apply_receipt");
            bool entryMatched=false,liveMatched=false;
            for(const auto& entry:record.Record->Entries())if(entry.RelativePath()==path)
            {
                Check(!entryMatched&&entry.OriginalBlake3()==t.at("originalBlake3").get<std::string>()&&entry.ProposedBlake3()==t.at("proposedBlake3").get<std::string>()&&
                    entry.OriginalBytes()==full.at("existingContent").at("value").get<std::string>()&&entry.ProposedBytes()==full.at("proposedContent").at("value").get<std::string>(),"task_journal_binding");
                entryMatched=true;
            }
            for(const auto& entry:observed.Entries)if(entry.RelativePath==path)
            {
                Check(!liveMatched&&entry.State==Gen::RecoveryJournalEntryState::Proposed,"task_journal_target_changed");
                liveMatched=true;
            }
            Check(entryMatched&&liveMatched&&verified.insert(Lower(path)).second,"task_journal_binding");
        }
        return {{"format","agent-task-applied-edit-result-v1"},{"status","journal_and_targets_matched"},{"exitCode",0},
            {"workspace",Key(root)},{"proposal",RefJson(s.refs[0])},{"fullReview",RefJson(s.refs[1])},
            {"compactReview",RefJson(s.refs[2])},{"applyReceipt",RefJson(s.refs[3])},{"journalFile",journal},
            {"journalFingerprint",jh},{"reviewedPlanBlake3",e.plan},{"targets",e.targets},
            {"historicalApprovalAuthenticated",false},{"historicalProposalExecutionProven",false},
            {"requiresFullQualification",true},{"workspaceChanged",false},{"approvalAuthority",false}};
    }
    Json Build(const Path& root,const Selection& s)
    {
        Details::WorkspaceInspectionRequest request;request.Operation="build-plan";request.Workspace=root;
        request.BuildIndex=s.refs[0].path;request.TestInventory=s.refs[1].path;
        request.BuildConfiguration=Text(s.manifest.at("configuration"),16);
        for(std::size_t i=2;i<s.refs.size();++i)request.BatchPaths.push_back(s.refs[i].path);
        const auto result=Details::PlanIncrementalBuild(request,root);
        Check(result.ExitCode==0&&result.Fields.at("advisoryOnly")==true&&result.Fields.at("requiresFullQualification")==true,"task_build_selection");
        return {{"format","agent-task-build-selection-result-v1"},{"status",result.Fields.at("selection")},{"exitCode",0},
            {"workspace",Key(root)},{"selection",result.Fields},{"observationComplete",result.ObservationComplete},
            {"approvalAuthority",false},{"buildExecuted",false}};
    }
    Json Benchmark(const Path& root,const Selection& s)
    {
        using namespace CaptureTransaction;
        Image image(Text(s.manifest.at("runnerPath")),Text(s.manifest.at("runnerBlake3"),64),"bootstrapforgeprojectbenchmark.exe");
        std::string log;
        const auto execution=ExecuteLiteral(root,image,{L"--inspect-report",Path(s.refs[0].path).wstring(),L"--workspace",root.wstring()},10000,&log);
        const auto result=Parse(log,16,100000);
        Check(execution.at("rootExitCode")==0&&execution.at("jobTerminatedProcesses")==0&&
            result.at("format")=="project-benchmark-audit-v1"&&result.at("status")=="validated"&&result.at("exitCode")==0&&
            result.at("report").at("path")==s.refs[0].path&&result.at("report").at("blake3")==s.refs[0].digest&&
            result.at("environmentVerified")==false&&result.at("approvalAuthority")==false,"task_benchmark_audit");
        return result;
    }
    Json Run(const Path& root,std::string_view op,const Selection& s)
    {
        if(op=="review_edit")return FreshReview(root,s);
        if(op=="verify_applied_edit")return Applied(root,s);
        if(op=="select_build")return Build(root,s);
        return Benchmark(root,s);
    }
}
