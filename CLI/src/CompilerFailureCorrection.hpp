// ABA-06c: separate pre-edit review and explicitly authorized post-journal qualification.
// Cooperative evidence only; no edit, rollback, retry or checkpoint authority.
namespace FailureCorrection
{
    using namespace CaptureTransaction;
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    using ChangeCoordination::RefJson;
    struct Evidence
    {
        Json review,execution,receipt,compilerPlan,investigation,diagnostic;
        FailureDiagnostics::Context context;
        std::vector<Ref> refs;
        std::string source,original,proposed,planId;
    };
    Json Review(const Json& j,bool compact,const std::string& source,const Json& preview)
    {
        Check(j.at("schemaVersion")==1&&j.at("application")=="BootstrapForge"&&j.at("operation")=="dry-run"&&
            j.at("status")=="success"&&j.at("exitCode")==0&&j.at("workspaceChanged")==false&&j.at("approvalRequired")==true&&
            j.at("diagnostics")==Json::array()&&j.at("operations").is_array()&&j.at("operations").size()==1,"correction_native_review");
        const auto& plan=j.at("plan");const auto id=Text(plan.at("fingerprint"),64);
        Check(Hex(id)&&plan.at("formatVersion")==3&&plan.at("fingerprintAlgorithm")=="blake3"&&
            plan.at("valid")==true&&plan.at("readyForApproval")==true&&plan.at("overallApprovalRequired")==true&&
            plan.at("operationApprovalRequired")==true&&plan.at("blockingConflicts")==0&&plan.at("summaryOnly")==compact,"correction_native_review");
        const auto& op=j.at("operations").at(0);const auto& edit=op.at("edit");
        Check(op.at("id")==1&&op.at("type")=="edit_file"&&op.at("path")==source&&op.at("status")=="planned"&&
            op.at("approvalRequired")==true&&op.at("approvalDecision")=="not_requested"&&
            edit.at("validationStatus")=="valid"&&edit.at("declarationCount")==1&&edit.at("operationTypes")==Json::array({"replace"})&&
            edit.at("originalBlake3")==preview.at("originalBlake3")&&edit.at("proposedBlake3")==preview.at("proposedBlake3"),
            "correction_native_review");
        const auto& changes=edit.at("operations");
        Check(changes.is_array()&&changes.size()==1&&changes[0].at("type")=="replace"&&changes[0].at("matchCount")==1&&
            changes[0].at("status")=="resolved"&&changes[0].at("applied")==true,"correction_native_review");
        auto normalized=j;normalized["plan"]["summaryOnly"]=false;
        for(const auto key:{"existingContent","proposedContent"})
        {
            const auto& content=op.at(key);
            const bool original=std::string_view(key)=="existingContent";
            Check(content.at("availability")=="available"&&content.at("blake3")==edit.at(original?"originalBlake3":"proposedBlake3")&&
                content.at("sizeBytes")==edit.at(original?"originalFileSizeBytes":"proposedFileSizeBytes"),"correction_native_content");
            if(compact)Check(content.at("payloadOmitted")==true&&!content.contains("value"),"correction_native_content");
            else
            {
                const auto raw=content.at("value").get<std::string>();
                Check(content.at("encoding")=="utf-8"&&raw.size()<=ReportCap&&content.at("blake3")==Hash(raw)&&
                    content.at("sizeBytes")==raw.size(),"correction_native_content");
            }
            normalized["operations"][0][key]={{"availability","available"},{"sizeBytes",content.at("sizeBytes")},{"blake3",content.at("blake3")}};
        }
        return normalized;
    }
    Evidence Load(const Path& root,const std::string& manifest,const std::string& digest,bool fresh)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"correction_review_digest");
        const auto m=Parse(raw);Keys(m,{"format","investigationManifest","investigationReport","proposal","fullReview","compactReview"});
        Check(m.at("format")=="failed-build-correction-review-v1","correction_review_format");
        const auto im=DecodeRef(m.at("investigationManifest")),ir=DecodeRef(m.at("investigationReport")),proposal=DecodeRef(m.at("proposal")),
            full=DecodeRef(m.at("fullReview")),compact=DecodeRef(m.at("compactReview"));
        Evidence v;v.refs={{manifest,digest},im,ir,proposal,full,compact};
        v.investigation=Parse(Read(reader,ir,OutputCap),16,160000);
        const auto& i=v.investigation;const auto& preview=i.at("preview");
        Check(i.at("format")=="failed-build-investigation-result-v1"&&i.at("status")=="proposal_ready"&&i.at("workspace")==Key(root)&&
            i.at("manifestBlake3")==im.digest&&preview.at("status")=="proposal_ready"&&i.at("approvalAuthority")==false&&
            i.at("workspaceSourceEditsPerformed")==false&&i.at("requiresFullQualification")==true,"correction_investigation");
        const auto imData=Parse(Read(reader,im,ManifestCap));
        Check(imData.at("diagnosticManifest")==i.at("diagnosticManifest")&&imData.at("diagnosticReport")==i.at("diagnosticReport")&&
            imData.at("compilerPlan")==i.at("compilerPlan"),"correction_investigation");
        const auto dm=DecodeRef(i.at("diagnosticManifest")),dr=DecodeRef(i.at("diagnosticReport")),cp=DecodeRef(i.at("compilerPlan")),
            ex=DecodeRef(i.at("execution")),rr=DecodeRef(i.at("receipt"));
        for(const auto& ref:{dm,dr,cp,ex,rr})v.refs.push_back(ref);
        const auto dmData=Parse(Read(reader,dm,ManifestCap));v.diagnostic=Parse(Read(reader,dr,OutputCap),16,160000);
        Check(dmData.at("execution")==i.at("execution")&&dmData.at("receipt")==i.at("receipt")&&
            v.diagnostic.at("execution")==i.at("execution")&&v.diagnostic.at("receipt")==i.at("receipt")&&
            v.diagnostic.at("manifestBlake3")==dm.digest&&v.diagnostic.at("status")=="candidate_for_investigation"&&
            v.diagnostic.at("diagnostics").size()==1&&v.diagnostic.at("diagnostics")[0]==i.at("diagnostic")&&
            v.diagnostic.at("failedLogBlake3")==i.at("failedLogBlake3"),"correction_failure_binding");
        v.execution=Parse(Read(reader,ex,ManifestCap));v.receipt=Parse(Read(reader,rr,OutputCap),16,160000);
        const bool managed=v.execution.at("format")=="managed-cmake-execution-v2";
        Check((managed||v.execution.at("format")=="coordinated-build-execution-v2")&&
            v.receipt.at("format")==(managed?"managed-cmake-execution-result-v2":"coordinated-build-execution-result-v2")&&
            v.receipt.at("manifestBlake3")==ex.digest&&v.receipt.at("workspace")==Key(root)&&
            v.receipt.at("status")=="execution_failed"&&v.receipt.at("failedStage")=="default_build","correction_failure_binding");
        v.context=FailureDiagnostics::Bind(root,reader,v.execution,v.receipt,managed);
        Check(v.diagnostic.at("snapshotBlake3")==Hash(v.context.snapshot.dump()),"correction_snapshot_binding");
        const auto scope=ChangeSnapshots::DecodeScope(Parse(v.context.snapshot.at("scopeBytes").get<std::string>()));
        for(const auto& ref:v.refs)ChangeCoordination::Outside(scope,ref.path);
        v.refs.insert(v.refs.end(),v.context.refs.begin(),v.context.refs.end());
        v.refs.push_back(v.context.scope);v.refs.push_back(DecodeRef(v.execution.at("testInventory")));
        v.compilerPlan=Parse(Read(reader,cp,ManifestCap));
        const auto& selected=managed?v.receipt.at("refreshedManifest"):v.execution;
        Check(v.compilerPlan.at("format")=="msvc-capture-build-plan-v2"&&v.compilerPlan.at("mode")=="incremental"&&
            v.compilerPlan.at("buildDirectory")==v.context.build&&v.compilerPlan.at("index")==selected.at("index")&&
            v.compilerPlan.at("codemodel")==selected.at("codemodel")&&(!managed||v.compilerPlan.at("targetReply")==selected.at("targetReply"))&&
            v.compilerPlan.at("cmakeBlake3")==v.execution.at("cmakeBlake3")&&
            Key(Path(Text(v.compilerPlan.at("cmakePath"))))==Key(Path(Text(v.execution.at("cmakePath")))),"correction_compiler_context");
        for(const auto k:{"index","codemodel","targetReply","inventory"})v.refs.push_back(DecodeRef(v.compilerPlan.at(k)));
        const auto& refs=v.compilerPlan.at("references");
        Check(refs.is_array()&&refs.size()<=32,"correction_reference_bound");
        for(const auto& ref:refs)v.refs.push_back(DecodeRef(ref));
        v.source=Text(preview.at("source"),512);
        const auto rows=ChangeSnapshots::Validate(v.context.snapshot,root);
        Check(SafePath(v.source)&&Source(v.source)&&rows.contains(Lower(v.source))&&
            rows.at(Lower(v.source)).at("path")==v.source&&rows.at(Lower(v.source)).at("blake3")==preview.at("originalBlake3")&&
            v.diagnostic.at("candidate").at("source")==v.source&&v.diagnostic.at("candidate").at("sourceBlake3")==preview.at("originalBlake3"),
            "correction_source_binding");
        const auto bytes=Read(reader,proposal,ReportCap);
        Check(preview.at("proposalBytes")==bytes&&preview.at("proposalBlake3")==proposal.digest,"correction_proposal_binding");
        const auto f=Parse(Read(reader,full,OutputCap),16,160000),c=Parse(Read(reader,compact,OutputCap),16,160000);
        Check(Review(f,false,v.source,preview)==Review(c,true,v.source,preview),"correction_native_reviews_differ");
        v.planId=Text(f.at("plan").at("fingerprint"),64);
        v.original=f.at("operations")[0].at("existingContent").at("value").get<std::string>();
        v.proposed=f.at("operations")[0].at("proposedContent").at("value").get<std::string>();
        const auto& candidate=preview.at("candidate");const auto spelling=Text(candidate.at("spelling"),512);
        const auto header=Text(candidate.at("path"),512);
        Check(SafePath(spelling)&&SafePath(header)&&Header(header)&&rows.contains(Lower(header))&&
            rows.at(Lower(header)).at("blake3")==candidate.at("blake3")&&
            v.proposed=="#include \""+spelling+"\""+(v.original.find('\r')!=v.original.npos?"\r\n":"\n")+v.original&&
            rows.at(Lower(v.source)).at("bytes")==v.original.size(),"correction_exact_insertion");
        const auto verify=[&]{
            Reader post{root};for(const auto& ref:v.refs)(void)Read(post,ref,OutputCap);
            Check(ManagedExecution::UniqueIndex(root,v.context.build)==v.compilerPlan.at("index").at("path").get<std::string>(),
                "correction_index_changed");
        };
        verify();
        if(fresh)
        {
            const auto result=FailureInvestigation::Run(root,im.path,im.digest,ir.path,ir.digest);
            Check(result.at("status")=="matched"&&result.at("preview")==preview,"correction_revalidation");
            Check(ChangeSnapshots::Snapshot(root,v.context.scope.path,v.context.scope.digest)==v.context.snapshot,"correction_inputs_changed");
            verify();
        }
        v.review={{"format","failed-build-correction-review-result-v1"},{"status","ready_for_native_approval"},{"exitCode",0},
            {"workspace",Key(root)},{"manifestBlake3",digest},{"investigationManifest",RefJson(im)},{"investigationReport",RefJson(ir)},
            {"execution",RefJson(ex)},{"failedReceipt",RefJson(rr)},{"failedLogBlake3",i.at("failedLogBlake3")},
            {"snapshotBlake3",Hash(v.context.snapshot.dump())},{"configuration",v.context.config},{"source",v.source},
            {"originalBlake3",Hash(v.original)},{"proposedBlake3",Hash(v.proposed)},{"proposalBlake3",proposal.digest},
            {"nativePlanFingerprint",v.planId},{"approvalAuthority",false},{"executionAuthenticated",false},
            {"nativeApprovalRequired",true},{"requiresFullQualification",true},{"workspaceChanged",false}};
        return v;
    }
    Json Prepare(const Path& root,const std::string& manifest,const std::string& digest)
    {return Load(root,manifest,digest,true).review;}
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorized)
    {
        Check(digest==authorized,"correction_execution_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"correction_execution_digest");
        const auto m=Parse(raw);Keys(m,{"format","reviewManifest","reviewReceipt","applyReceipt","journalFile","journalFingerprint"});
        Check(m.at("format")=="failed-build-correction-execution-v1","correction_execution_format");
        const auto rm=DecodeRef(m.at("reviewManifest")),rr=DecodeRef(m.at("reviewReceipt")),ar=DecodeRef(m.at("applyReceipt"));
        const auto reviewed=Parse(Read(reader,rr,OutputCap),16,160000),applied=Parse(Read(reader,ar,OutputCap),16,160000);
        const auto v=Load(root,rm.path,rm.digest,false);
        Check(reviewed==v.review,"correction_review_binding");
        const auto journal=Text(m.at("journalFile"),128),jh=Text(m.at("journalFingerprint"),64);
        Check(SafePath(journal)&&journal.find('/')==journal.npos&&journal.ends_with(".bfjournal")&&Hex(jh),"correction_journal");
        const auto& pub=applied.at("recoveryJournal");
        Check(applied.at("application")=="BootstrapForge"&&applied.at("operation")=="apply"&&applied.at("status")=="success"&&
            applied.at("exitCode")==0&&applied.at("workspaceChanged")==true&&applied.at("operations").size()==1&&
            pub.at("requestedFile")==journal&&pub.at("fingerprint")==jh&&pub.at("publication").at("state")=="published_verified"&&
            pub.at("publication").at("verified")==true&&pub.at("publication").at("uncertain")==false&&
            pub.at("publication").at("residualArtifactPossible")==false&&
            pub.at("approvals").at("batch")=="approved"&&pub.at("approvals").at("changedFilesApproved")==1&&
            pub.at("approvals").at("changedFilesDenied")==0&&pub.at("approvals").at("publication")=="approved"&&
            pub.at("targetOutcome").at("changed")==1&&pub.at("targetOutcome").at("uncertain")==false&&
            pub.at("targetOutcome").at("partial")==false&&pub.at("targetOutcome").at("mutationPossible")==0&&
            pub.at("targetOutcome").at("residualArtifactPossible")==false&&applied.at("targetResultsComplete")==true&&
            applied.at("targetResultsOmitted")==0&&applied.at("outputTruncated")==false,"correction_apply_receipt");
        const auto& op=applied.at("operations")[0];
        Check(op.at("type")=="edit_file"&&op.at("path")==v.source&&op.at("status")=="completed"&&
            op.at("approvalDecision")=="approved"&&op.at("changed")==true&&op.at("mutationPossible")==false&&
            op.at("residualArtifactPossible")==false,"correction_apply_receipt");
        const auto journalDir=root/L".bootstrapforge"/L"journals";
        Gen::RecoveryJournalStore store;Gen::RecoveryJournalInspectionLimits limits;
        limits.Journal.MaxEntries=1;limits.Journal.MaxEncodedBytes=2*ReportCap;limits.Journal.MaxSnapshotBytes=ReportCap;
        limits.MaxEntries=1;limits.MaxFileBytes=ReportCap;limits.MaxAggregateBytes=ReportCap;limits.MaxJournalReadBytes=2*ReportCap;
        const auto inspect=[&]{
            const auto record=store.Read(root,journalDir,journal,limits.Journal);
            Check(record.Succeeded()&&record.Record->IntegrityBlake3()==jh&&record.Record->Entries().size()==1,"correction_journal");
            const auto& entry=record.Record->Entries().front();
            Check(entry.RelativePath()==v.source&&entry.OriginalBytes()==v.original&&entry.ProposedBytes()==v.proposed&&
                entry.OriginalBlake3()==Hash(v.original)&&entry.ProposedBlake3()==Hash(v.proposed),"correction_journal_binding");
            const auto observed=store.Inspect(root,journalDir,journal,limits);
            Check(observed.IsComplete()&&observed.JournalFingerprint==jh&&observed.Entries.size()==1&&
                observed.Entries.front().RelativePath==v.source&&observed.Entries.front().State==Gen::RecoveryJournalEntryState::Proposed,
                "correction_journal_not_proposed");
        };
        auto expected=v.context.snapshot;
        for(auto& row:expected["files"])if(row.at("path")==v.source){row["bytes"]=v.proposed.size();row["blake3"]=Hash(v.proposed);}
        const auto scope=ChangeSnapshots::DecodeScope(Parse(expected.at("scopeBytes").get<std::string>()));
        for(const auto& path:{manifest,rr.path,ar.path})ChangeCoordination::Outside(scope,path);
        const auto build=v.context.build,config=v.context.config;
        for(const auto& watch:scope.roots)
        {
            const auto b=Lower(build),w=Lower(watch.path);
            Check(!(b==w||ChangeSnapshots::Descendant(w,b)||(watch.recursive&&ChangeSnapshots::Descendant(b,w)&&
                !ChangeSnapshots::Excluded(scope,build))),"correction_build_watched");
        }
        const auto& e=v.execution;const auto inv=DecodeRef(e.at("testInventory"));
        const auto inventory=Parse(Read(reader,inv,ReportCap));const auto names=CoordinatedExecution::TestNames(inventory,config);
        const auto artifacts=CoordinatedExecution::ArtifactPaths(root,build,inventory);
        const auto cmakePath=Text(e.at("cmakePath")),ctestPath=Text(e.at("ctestPath"));
        Image cmake(cmakePath,Text(e.at("cmakeBlake3"),64),"cmake.exe"),ctest(ctestPath,Text(e.at("ctestBlake3"),64),"ctest.exe");
        Check(v.receipt.at("cmakeImage")==cmake.Identity()&&v.receipt.at("ctestImage")==ctest.Identity(),"correction_image_binding");
        const auto timeout=UInt(e.at("timeoutMilliseconds"),1000,120000),parallel=UInt(e.at("parallel"),1,4);
        const auto check=[&]{
            Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"correction_execution_changed");
            for(const auto& ref:{rr,ar})(void)Read(post,ref,OutputCap);
            for(const auto& ref:v.refs)(void)Read(post,ref,OutputCap);
            Check(ManagedExecution::UniqueIndex(root,build)==v.compilerPlan.at("index").at("path").get<std::string>(),"correction_index_changed");
            // Managed corrections also preserve the original source-list journal.
            if(e.at("format")=="managed-cmake-execution-v2")
                Check(FailureDiagnostics::Bind(root,post,e,v.receipt,true).snapshot==v.context.snapshot,"correction_managed_history_changed");
            inspect();Check(ChangeSnapshots::Snapshot(root,v.context.scope.path,v.context.scope.digest)==expected,"correction_inputs_changed");
        };
        check();
        Json out={{"format","failed-build-correction-execution-result-v1"},{"status","execution_failed"},{"exitCode",8},
            {"manifestBlake3",digest},{"workspace",Key(root)},{"configuration",config},{"buildDirectory",build},
            {"failedReceipt",v.review.at("failedReceipt")},{"failedLogBlake3",v.review.at("failedLogBlake3")},
            {"reviewReceipt",RefJson(rr)},{"applyReceipt",RefJson(ar)},{"journalFingerprint",jh},
            {"postCorrectionSnapshotBlake3",Hash(expected.dump())},{"postCorrectionSnapshotBytes",expected.dump()},
            {"cmakeImage",cmake.Identity()},{"ctestImage",ctest.Identity()},{"stages",Json::array()},{"retainedLogs",Json::array()},
            {"testArtifacts",nullptr},{"registeredTests",names.size()},{"selectedInputsMatchedAfter",false},
            {"defaultBuildAndRegisteredTestsPassed",false},{"baselineAdvanced",false},{"executionAuthenticated",false},
            {"approvalAuthority",false},{"sourceEditsPerformedByCommand",false},{"requiresFullQualification",true}};
        std::size_t retained=0;Json tested;
        const auto start=Clock::now();const auto bp=(root/Path(build)).wstring(),cfg=Path(config).wstring();
        const auto stage=[&](const char* name,const Image& image,const std::vector<std::wstring>& args){
            out["activeStage"]=name;
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
            Check(elapsed<timeout,"correction_execution_deadline");
            std::string log;const auto result=ExecuteLiteral(root,image,args,static_cast<unsigned>(timeout-elapsed),&log);
            Check(log.size()<=CoordinatedExecution::RetainedLogCap-retained,"completion_log_bound");retained+=log.size();
            out["stages"].push_back({{"name",name},{"execution",result}});
            out["retainedLogs"].push_back({{"stage",name},{"hex",CoordinatedExecution::EncodeLog(log)}});
            Check(result.at("rootExitCode")==0&&result.at("jobQuiescent")==true&&result.at("jobTerminatedProcesses")==0,
                "correction_execution_stage_failed");return log;
        };
        const auto list=[&](const char* name){
            Check(Parse(stage(name,ctest,{L"--test-dir",bp,L"-C",cfg,L"--show-only=json-v1"}),16,160000)==inventory,
                "correction_test_inventory_changed");check();
        };
        try
        {
            Check(Gen::WithPinnedInspectionWorkspace(root/Path(build),[&]{
                check();list("inventory_before");
                stage("default_build",cmake,{L"--build",bp,L"--config",cfg,L"--parallel",std::to_wstring(parallel)});check();
                list("inventory_after_build");tested=CoordinatedExecution::Artifacts(root,artifacts);
                const auto log=stage("all_registered_tests",ctest,{L"--test-dir",bp,L"-C",cfg,L"--parallel",L"1",L"--no-tests=error",L"--output-on-failure"});
                Check(CoordinatedExecution::Passed(log,names),"correction_test_pass_rows");check();list("inventory_after_tests");
                Check(CoordinatedExecution::Artifacts(root,artifacts)==tested,"completion_artifacts_changed");
                CoordinatedCompletion::ValidateLogs(out,inventory,names);
                check();out["testArtifacts"]=tested;out["selectedInputsMatchedAfter"]=true;return true;
            }),"correction_build_unavailable");
            out["status"]="corrected_build_and_tests_passed";out["exitCode"]=0;out["defaultBuildAndRegisteredTestsPassed"]=true;
        }
        catch(const Refusal& ex){out["reason"]=ex.reason;out["failedStage"]=out.value("activeStage",Json(nullptr));out["timeoutCleanupConfirmed"]=std::string_view(ex.reason)=="transaction_timeout";}
        catch(const Json::exception&){out["reason"]="correction_stage_json";out["failedStage"]=out.value("activeStage",Json(nullptr));}
        out["activeStage"]=nullptr;Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
