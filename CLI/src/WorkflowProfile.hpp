// WA16: paired, equivalent read-only native operations. No connector timing
// inference, workload launch or automatic policy promotion.
namespace WorkflowProfile
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    struct Selection{std::string id,operation,expected;Ref input;};
    struct Arm{Json metrics,normalized,history;std::string artifact;};
    Arm Measure(const Path& root,const Selection& s,bool full,bool reuseBytes=true)
    {
        WorkflowMetrics::Sample counters;
        Json r,history=nullptr;
        std::string artifact;
        const auto start=WorkflowMetrics::Clock::now();
        std::uint64_t nativeNs=0,serializeNs=0;
        std::size_t responseBytes=0;
        {
            WorkflowMetrics::Scope scope(counters);
            if(s.operation=="qualification")
            {
                r=AgentQualification::Run(root,s.input.path,s.input.digest,full);
                artifact=Text(r.at("receiptBlake3"),64);
            }
            else if(s.operation=="source_index")
            {
                r=PersistentSourceIndex::Run(root,s.input.path,s.input.digest,full,reuseBytes);
                artifact=Text(r.at("indexBlake3"),64);
            }
            else if(s.operation=="work_package")
            {
                r=AgentWorkPackage::Run(root,s.input.path,s.input.digest,full,{},reuseBytes);
                artifact=Text(r.at("packageBlake3"),64);
            }
            else if(s.operation=="edit_preparation")
            {
                r=AgentEditPreparation::Run(root,s.input.path,s.input.digest,full);
                artifact=Text(r.at("planBlake3"),64);
            }
            else
            {
                Check(s.operation=="terminal_observation","workflow_profile_operation");
                // Inspect a selected terminal observation only; do not poll or execute.


                r=AgentTaskObservation::Observe(root,s.input.path,s.input.digest,"start",0,full?"full":"summary");
                Check(r.at("status")=="terminal_observed","workflow_profile_terminal_required");
                artifact=Text(r.at("terminal").at("receiptBlake3"),64);

            }
            Check(r.at("exitCode")==0&&artifact==s.expected,"workflow_profile_oracle");
            nativeNs=WorkflowMetrics::Ns(start);
            const auto t=WorkflowMetrics::Clock::now();
            responseBytes=r.dump().size()+1; // JSON transport LF, excludes profiler wrapper
            serializeNs=WorkflowMetrics::Ns(t);
        }
        Json extra=nullptr;
        if(s.operation=="qualification")r["receiptBytes"]=nullptr;
        else if(s.operation=="source_index")
        {
            extra={{"lexicalScanMilliseconds",r.at("lexicalScanMilliseconds")},{"lexicallyScannedBytes",r.at("lexicallyScannedBytes")}};
            r.erase("lexicalScanMilliseconds");r["indexContent"]=nullptr;
        }
        else if(s.operation=="work_package")r["packageContent"]=nullptr;
        else if(s.operation=="edit_preparation")
        {
            for(const auto k:{"proposal","fullReview","compactReview"})r[k]["content"]=nullptr;
        }
        else
        {
            // Validate the exact retained task/stage receipt binding in the full arm.
            // Stage times describe the old task, not the current observation cost.
            if(full)
            {
                const auto selected=AgentTaskObservation::Select(root,s.input.path,s.input.digest);
                const auto verified=AgentQualification::ValidateTask(root,selected,r);
                const auto task=Parse(r.at("receiptBytes").get<std::string>(),32,400000);
                Json stages=Json::array();double total=0;
                for(const auto& row:task.at("stageReceipts"))
                {
                    const auto ms=row.at("wallMilliseconds").get<double>();
                    Check(ms>=0&&ms<=86400000,"workflow_profile_stage_duration");
                    total+=ms;
                    stages.push_back({{"id",row.at("id")},{"operation",row.at("operation")},{"state",row.at("state")},
                        {"wallMilliseconds",ms},{"receiptByteCount",row.at("receiptByteCount")}});
                }
                history={{"terminal",r.at("terminal")},{"stages",stages},{"stageWallMillisecondsSum",total},
                    {"fullStageReceiptsVerified",verified.at("fullStageReceiptsVerified")},
                    {"summaryStageReceiptsUnverified",verified.at("summaryStageReceiptsUnverified")},
                    {"processCount",r.at("processCount")},{"observedPrefixBytes",r.at("observedPrefixBytes")},
                    {"executionAuthenticated",false},{"historicalNotCurrentTiming",true}};
            }
            r["receiptBytes"]=nullptr;
            for(auto& row:r.at("records"))
                if(row.at("event").at("type")=="process_output")row["event"].erase("hex");
        }
        return {{{"nativeNanoseconds",nativeNs},{"serializationNanoseconds",serializeNs},{"responseBytes",responseBytes},
            {"observations",counters.Report()},{"operationMetrics",extra}},std::move(r),std::move(history),artifact};
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"workflow_profile_manifest_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","workspace","pairs","operations"});
        Check(m.at("format")=="workflow-profile-selection-v1"&&m.at("workspace")==Key(root),"workflow_profile_workspace");
        const auto pairs=CaptureTransaction::UInt(m.at("pairs"),1,5);
        const auto& entries=m.at("operations");
        Check(entries.is_array()&&!entries.empty()&&entries.size()<=4&&pairs*entries.size()<=12,"workflow_profile_bound");
        std::vector<Selection> selected;std::set<std::string> ids;
        for(const auto& row:entries)
        {
            Keys(row,{"id","operation","input","expectedArtifactBlake3"});
            Selection s{Text(row.at("id"),64),Text(row.at("operation"),32),Text(row.at("expectedArtifactBlake3"),64),DecodeRef(row.at("input"))};
            Check(AgentTaskRunner::Identifier(s.id)&&ids.insert(Lower(s.id)).second&&Hex(s.expected)&&Lower(s.input.path)!=Lower(manifest),"workflow_profile_identity");
            Check(s.operation=="qualification"||s.operation=="source_index"||s.operation=="work_package"||s.operation=="edit_preparation"||s.operation=="terminal_observation","workflow_profile_operation");
            (void)Read(reader,s.input,ManifestCap);selected.push_back(std::move(s));
        }
        Json operations=Json::array();
        for(const auto& s:selected)
        {
            Json samples=Json::array(),history=nullptr,oracle=nullptr;
            for(unsigned i=0;i<pairs;++i)
            {
                Arm f,c;
                if(i%2==0){f=Measure(root,s,true);c=Measure(root,s,false);}
                else{c=Measure(root,s,false);f=Measure(root,s,true);}
                Check(f.normalized==c.normalized&&f.artifact==c.artifact,"workflow_profile_pair_mismatch");
                if(i==0){oracle=f.normalized;history=f.history;}
                else Check(oracle==f.normalized&&history==f.history,"workflow_profile_sample_drift");
                samples.push_back({{"pair",i},{"first",i%2==0?"full":"summary"},{"full",f.metrics},{"summary",c.metrics},{"equivalent",true}});
            }
            operations.push_back({{"id",s.id},{"operation",s.operation},{"input",RefJson(s.input)},
                {"artifactBlake3",s.expected},{"normalizedResultBlake3",Hash(oracle.dump())},{"samples",samples},{"retainedTask",history}});
        }
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"workflow_profile_manifest_changed");
        for(const auto& s:selected)(void)Read(post,s.input,ManifestCap);
        Json result={{"format","workflow-profile-result-v1"},{"status","profiled"},{"exitCode",0},{"workspace",Key(root)},
            {"selectionBlake3",digest},{"operations",operations},{"pairedComparisons",pairs*selected.size()},
            {"nativeOperationsMeasured",2*pairs*selected.size()},{"profileCommandInvocations",1},
            {"connectorRequestsMeasured",nullptr},{"connectorNanoseconds",nullptr},{"connectorBytes",nullptr},
            {"kernelIoMeasured",false},{"allNestedNativeReadsMeasured",false},{"processStartupMeasured",false},
            {"profilerOverheadIncluded",true},{"timingScope","instrumented_native_operation_and_separate_json_serialization"},
            {"retainedTaskVerificationOutsideArmTiming",true},{"approvalAuthority",false},{"workspaceChanged",false},
            {"requiresFullQualification",true}};
        Check(result.dump().size()<=2*ReportCap,"workflow_profile_output_bound");return result;
    }
    // Alternate exact legacy and retained-byte paths, with identical payload mode.
    Json CompareReuse(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"evidence_reuse_manifest_digest");
        const auto m=Parse(raw);Keys(m,{"format","workspace","operation","input","expectedArtifactBlake3","pairs"});
        Check(m.at("format")=="evidence-reuse-selection-v1"&&m.at("workspace")==Key(root),"evidence_reuse_workspace");
        Selection s{"reuse",Text(m.at("operation"),32),Text(m.at("expectedArtifactBlake3"),64),DecodeRef(m.at("input"))};
        Check((s.operation=="source_index"||s.operation=="work_package")&&Hex(s.expected)&&Lower(s.input.path)!=Lower(manifest),"evidence_reuse_operation");
        const auto count=CaptureTransaction::UInt(m.at("pairs"),1,5);
        (void)Read(reader,s.input,ManifestCap);
        Json pairs=Json::array(),oracle=nullptr;
        for(unsigned i=0;i<count;++i)
        {
            Arm old,current;
            if(i%2==0){old=Measure(root,s,true,false);current=Measure(root,s,true,true);}
            else{current=Measure(root,s,true,true);old=Measure(root,s,true,false);}
            Check(old.normalized==current.normalized&&old.artifact==current.artifact,"evidence_reuse_pair_mismatch");
            if(i==0)oracle=old.normalized;
            else Check(oracle==old.normalized,"evidence_reuse_sample_drift");
            pairs.push_back({{"pair",i},{"first",i%2==0?"baseline":"reuse"},
                {"baseline",old.metrics},{"reuse",current.metrics},{"equivalent",true}});
        }
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"evidence_reuse_manifest_changed");
        (void)Read(post,s.input,ManifestCap);
        Json result={{"format","evidence-reuse-result-v1"},{"status","compared"},{"exitCode",0},
            {"selectionBlake3",digest},{"operation",s.operation},{"input",RefJson(s.input)},
            {"artifactBlake3",s.expected},{"normalizedResultBlake3",Hash(oracle.dump())},{"pairs",pairs},
            {"independentEndpointsRetained",true},{"nativeTaskGuardsRetained",true},{"workspaceChanged",false},
            {"connectorMeasured",false},{"kernelIoMeasured",false},{"approvalAuthority",false},{"requiresFullQualification",true}};
        Check(result.dump().size()<=2*ReportCap,"workflow_profile_output_bound");return result;
    }
}
