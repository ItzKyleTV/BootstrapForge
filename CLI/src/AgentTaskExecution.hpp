// WA-08b.2: final-stage execution adapters; explicit authorization and
// real console approval for edits. Existing native engines retain authority.
namespace AgentTaskExecution
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    using AgentTaskEvidence::Selection;
    namespace Cli=BootstrapForge::CLI;
    bool Supports(std::string_view op){return op=="apply_edit"||op=="run_benchmark";}
    bool Allowed(std::string_view op,std::string_view status)
    {return op=="apply_edit"?status=="edit_applied":op=="run_benchmark"&&status=="qualified";}
    bool Interactive()
    {
        DWORD mode=0;
        const auto input=GetStdHandle(STD_INPUT_HANDLE),error=GetStdHandle(STD_ERROR_HANDLE);
        return input&&input!=INVALID_HANDLE_VALUE&&error&&error!=INVALID_HANDLE_VALUE&&
            GetConsoleMode(input,&mode)&&GetConsoleMode(error,&mode);
    }
    std::pair<std::string,std::string> ImageRef(const Json& j)
    {
        Keys(j,{"path","blake3"});
        const auto path=Text(j.at("path")),hash=Text(j.at("blake3"),64);
        Check(LocalAbsolute(path)&&Lower(Path(path).extension().string())==".exe"&&Hex(hash),"task_execution_image");
        return {path,hash};
    }
    Selection Decode(Reader& reader,std::string_view op,const std::string& raw)
    {
        Selection s{Parse(raw),{}};
        const auto& m=s.manifest;
        if(op=="apply_edit")
        {
            Keys(m,{"format","proposal","fullReview","compactReview","journalFile","planBlake3"});
            Check(m.at("format")=="agent-task-edit-execution-v1","task_execution_format");
            for(const auto k:{"proposal","fullReview","compactReview"})s.refs.push_back(DecodeRef(m.at(k)));
            const auto journal=Text(m.at("journalFile"),128),plan=Text(m.at("planBlake3"),64);
            Check(SafePath(journal)&&journal.find('/')==journal.npos&&journal.ends_with(".bfjournal")&&Hex(plan),"task_edit_execution_identity");
        }
        else
        {
            Keys(m,{"format","catalog","runner","baseline","candidate","case","timeoutMilliseconds"});
            Check(m.at("format")=="agent-task-benchmark-execution-v1","task_execution_format");
            const auto [runner,hash]=ImageRef(m.at("runner"));
            Check(Lower(Path(runner).filename().string())=="bootstrapforgeprojectbenchmark.exe","task_benchmark_runner");
            (void)ImageRef(m.at("baseline"));(void)ImageRef(m.at("candidate"));
            const auto selected=Text(m.at("case"),64);
            Check(selected.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==selected.npos,"task_benchmark_case");
            const auto timeout=CaptureTransaction::UInt(m.at("timeoutMilliseconds"),1000,120000);
            s.refs.push_back(DecodeRef(m.at("catalog")));
            const auto catalog=Parse(Read(reader,s.refs[0],65536));
            Keys(catalog,{"format","configuration","toolchain","references","argumentTemplate","metrics","cases"});
            Check(catalog.at("format")=="project-benchmark-catalog-v1","task_benchmark_catalog");
            const auto& refs=catalog.at("references");
            Check(refs.is_array()&&!refs.empty()&&refs.size()<=8,"task_benchmark_references");
            for(const auto& ref:refs)
            {
                Keys(ref,{"path","blake3","role"});
                s.refs.push_back(DecodeRef(Json{{"path",ref.at("path")},{"blake3",ref.at("blake3")}}));
            }
            const auto& cases=catalog.at("cases");
            Check(cases.is_array()&&!cases.empty()&&cases.size()<=32,"task_benchmark_cases");
            unsigned found=0;
            for(const auto& c:cases)if(c.at("id")==selected)
            {
                ++found;
                const auto samples=CaptureTransaction::UInt(c.at("samples"),3,21),
                    sampleTimeout=CaptureTransaction::UInt(c.at("timeoutMilliseconds"),100,120000);
                Check(samples%2==1&&static_cast<std::uint64_t>(2*samples+2)*sampleTimeout+1000<=timeout,"task_benchmark_deadline_budget");
            }
            Check(found==1,"task_benchmark_case");
        }
        std::set<std::string> seen;
        for(const auto& ref:s.refs)Check(seen.insert(Lower(ref.path)).second,"task_evidence_duplicate");
        return s;
    }
    std::string NativeDigest(std::string_view op,const Selection& s)
    {return op=="apply_edit"?Text(s.manifest.at("planBlake3"),64):s.refs[0].digest;}
    Json Apply(const Path& root,const Selection& s,const std::function<void()>& guard)
    {
        // No piped, redirected or synthesized user approval.
        Check(Interactive(),"task_interactive_approval_required");
        const auto reviewed=AgentTaskEvidence::FreshReview(root,s);
        Check(reviewed.at("planBlake3")==s.manifest.at("planBlake3"),"task_edit_plan_binding");
        const auto path=root/Path(s.refs[0].path);
        CaptureTransaction::Handle proposal(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        Check(proposal.Valid()&&GetFileInformationByHandle(proposal.value,&info)&&
            !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)),"task_proposal_pin");
        guard();
        std::ostringstream output;
        const auto journal=Text(s.manifest.at("journalFile"),128),plan=Text(s.manifest.at("planBlake3"),64);
        const auto dir=root/L".bootstrapforge"/L"journals";
        const std::vector<std::string> args={"apply","--workspace",root.string(),"--command-file",path.string(),
            "--expect-plan-blake3",plan,"--journal-dir",dir.string(),"--journal-file",journal,"--json"};
        const auto result=Cli::CliApplication{}.RunWithJournalGuard(args,std::cin,output,std::cerr,true,[&]{
            guard();return true;
        });
        const auto raw=output.str();
        Check(raw.size()<=ReportCap,"task_edit_receipt_transport_uncertain");
        const auto native=Parse(raw,24,160000);
        Check(native.at("application")=="BootstrapForge"&&native.at("operation")=="apply"&&
            native.at("exitCode")==static_cast<int>(result.Code),"task_edit_native_receipt_uncertain");
        bool verified=false;
        std::string reason;
        if(result.Succeeded())
        {
            try
            {
                const auto& p=native.at("recoveryJournal");
                const auto hash=Text(p.at("fingerprint"),64);
                const auto& targets=reviewed.at("targets");
                Check(native.at("workspaceChanged")==true&&native.at("targetResultsComplete")==true&&native.at("outputTruncated")==false&&
                    p.at("requestedFile")==journal&&p.at("publication").at("state")=="published_verified"&&
                                        p.at("publication").at("verified")==true&&p.at("publication").at("uncertain")==false&&
                    p.at("publication").at("residualArtifactPossible")==false&&native.at("targetResultsOmitted")==0&&
                    p.at("approvals").at("batch")=="approved"&&p.at("approvals").at("publication")=="approved"&&
                    p.at("approvals").at("changedFilesApproved")==targets.size()&&p.at("approvals").at("changedFilesDenied")==0&&
                    p.at("targetOutcome").at("residualArtifactPossible")==false&&
                    p.at("targetOutcome").at("changed")==targets.size()&&p.at("targetOutcome").at("partial")==false&&
                    p.at("targetOutcome").at("uncertain")==false&&p.at("targetOutcome").at("mutationPossible")==0,"task_edit_receipt_unverified");
                Gen::RecoveryJournalStore store;Gen::RecoveryJournalInspectionLimits limits;
                const auto record=store.Read(root,dir,journal,limits.Journal);
                const auto live=store.Inspect(root,dir,journal,limits);
                Check(record.Succeeded()&&record.Record->IntegrityBlake3()==hash&&record.Record->Entries().size()==targets.size()&&
                    live.IsComplete()&&live.JournalFingerprint==hash&&live.Entries.size()==targets.size(),"task_edit_journal_unverified");
                for(const auto& t:targets)
                {
                    const auto target=Text(t.at("path"),512);
                    const auto it=std::find_if(record.Record->Entries().begin(),record.Record->Entries().end(),[&](const auto& e){return e.RelativePath()==target;});
                    const auto observed=std::find_if(live.Entries.begin(),live.Entries.end(),[&](const auto& e){return e.RelativePath==target;});
                    Check(it!=record.Record->Entries().end()&&it->OriginalBlake3()==t.at("originalBlake3").get<std::string>()&&
                        it->ProposedBlake3()==t.at("proposedBlake3").get<std::string>()&&observed!=live.Entries.end()&&
                        observed->State==Gen::RecoveryJournalEntryState::Proposed,"task_edit_journal_unverified");
                }
                verified=true;
            }
            catch(const Refusal& e){reason=e.reason;}
            catch(...){reason="task_edit_verification_failed";}
        }
        Json changed=native.at("workspaceChanged");
        // Do not report a definitive no-change when the native receipt admits
        // a possible mutation or uncertain journal publication.
        if(changed==false&&native.contains("recoveryJournal"))
        {
            const auto& j=native.at("recoveryJournal");
            if(j.at("publication").at("uncertain")==true||j.at("targetOutcome").at("uncertain")==true||
                j.at("targetOutcome").at("mutationPossible")!=0)changed=nullptr;
        }
        return {{"format","agent-task-edit-execution-result-v1"},{"status",verified?"edit_applied":"edit_not_qualified"},
            {"exitCode",verified?0:8},{"workspace",Key(root)},{"planBlake3",plan},{"targets",reviewed.at("targets")},
            {"journalFile",journal},{"nativeReceiptBytes",raw},{"nativeReceiptBlake3",Hash(raw)},
            {"nativeExitCode",static_cast<int>(result.Code)},{"workspaceChanged",changed},
            {"nativeApprovalRequired",true},{"approvalAuthority",false},{"journalAndTargetsVerified",verified},
            {"reason",reason.empty()?Json(nullptr):Json(reason)}};
    }
    Json Benchmark(const Path& root,const Selection& s,const std::function<void()>& guard)
    {
        using namespace CaptureTransaction;
        const auto [rp,rh]=ImageRef(s.manifest.at("runner"));
        const auto [bp,bh]=ImageRef(s.manifest.at("baseline"));
        const auto [cp,ch]=ImageRef(s.manifest.at("candidate"));
        Image runner(rp,rh,"bootstrapforgeprojectbenchmark.exe");
        Image baseline(bp,bh,Lower(Path(bp).filename().string()).c_str());
        Image candidate(cp,ch,Lower(Path(cp).filename().string()).c_str());
        const auto selected=Text(s.manifest.at("case"),64);
        guard();
        std::string log;
        const auto execution=ExecuteLiteral(root,runner,{L"--workspace",root.wstring(),L"--baseline",baseline.path.wstring(),
            L"--candidate",candidate.path.wstring(),L"--manifest",Path(s.refs[0].path).wstring(),L"--case",Path(selected).wstring()},
            UInt(s.manifest.at("timeoutMilliseconds"),1000,120000),&log);
        // Keep actual bytes and process identity even on a reported native failure.
        Json report=nullptr;bool matched=false;
        try
        {
            report=Parse(log,24,160000);
            const auto rc=execution.at("rootExitCode");
            matched=execution.at("jobQuiescent")==true&&execution.at("jobTerminatedProcesses")==0&&
                (rc==0||rc==8)&&report.at("exitCode")==rc&&report.at("format")=="project-benchmark-structured-v1"&&
                report.at("status")== (rc==0?"qualified":"regression_detected")&&
                report.at("baseline").at("blake3")==bh&&report.at("candidate").at("blake3")==ch&&
                Key(Path(Text(report.at("baseline").at("path"))))==Key(baseline.path)&&
                Key(Path(Text(report.at("candidate").at("path"))))==Key(candidate.path)&&
                report.at("workload").at("manifestPath")==s.refs[0].path&&report.at("workload").at("manifestBlake3")==s.refs[0].digest&&
                report.at("workload").at("caseId")==selected&&report.at("correctness").at("equivalent")==true;
        }
        catch(...){matched=false;}
        const bool qualified=matched&&report.at("exitCode")==0;
        return {{"format","agent-task-benchmark-execution-result-v1"},{"status",qualified?"qualified":matched?"regression_detected":"benchmark_not_qualified"},
            {"exitCode",qualified?0:8},{"workspace",Key(root)},{"catalog",RefJson(s.refs[0])},{"case",selected},
            {"runner",runner.Identity()},{"baseline",baseline.Identity()},{"candidate",candidate.Identity()},
            {"nativeExecution",execution},{"nativeReceiptBytes",log},{"nativeReceiptBlake3",Hash(log)},
            {"nativeReportMatched",matched},{"approvalAuthority",false},{"environmentVerified",false},{"baselinePromoted",false}};
    }
}
