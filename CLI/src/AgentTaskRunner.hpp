// WA-08a: bounded cooperative workflow composition, not a shell or service.
namespace AgentTaskRunner
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    constexpr std::size_t StageCap=6;
    constexpr std::size_t TaskOutputCap=2*StageCap*OutputCap+65536;
    struct Stage
    {
        std::string id,operation,expected,mode,dispatchAuthorization,nativeAuthorization;
        Ref input;
        std::optional<AgentTaskEvidence::Selection> evidence;
    };
    bool Identifier(std::string_view s)
    {
        return !s.empty()&&s.size()<=64&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==s.npos;
    }
    bool Allowed(std::string_view operation,std::string_view status)
    {
        if(AgentTaskExecution::Supports(operation))return AgentTaskExecution::Allowed(operation,status);
        if(AgentTaskEvidence::Supports(operation))return AgentTaskEvidence::Allowed(operation,status);
        if(operation=="verify_reference")return status=="matched";
        if(operation=="coordinate_changes")return status=="no_net_change"||status=="pending_review";
        if(operation=="observe_adaptive_agent")
            return status=="candidate_build_review"||status=="full_build_review"||status=="no_net_change"||
                status=="manual_review"||status=="reconcile_and_reconfigure_review"||
                status=="ready_for_separate_execution"||status=="ready_for_separate_completion";
        return operation=="dispatch_adaptive_agent"&&(status=="default_build_and_tests_passed"||status=="checkpoint_published");
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorized,const std::function<void(const Json&)>& observe={},const std::function<void()>& externalGuard={})
    {
        Check(digest==authorized,"task_authorization");
        Reader reader{root};
        const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"task_manifest_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","workspace","task","stages"});
        Check(m.at("format")=="agent-task-run-v1"&&m.at("workspace")==Key(root),"task_workspace");
        const auto task=Text(m.at("task"),64);
        Check(Identifier(task),"task_identifier");
        const auto& entries=m.at("stages");
        Check(entries.is_array()&&!entries.empty()&&entries.size()<=StageCap,"task_stage_bound");
        std::vector<Stage> stages;
        std::map<std::string,Ref> pins,observedTargets;
        std::set<std::string> ids;
        std::size_t i=0;
        for(const auto& row:entries)
        {
            Keys(row,{"id","operation","input","expectedStatus","resultMode","authorizeDispatch","authorizeNative"});
            Stage s{Text(row.at("id"),64),Text(row.at("operation"),32),Text(row.at("expectedStatus"),64),
                Text(row.at("resultMode"),16),{},{},DecodeRef(row.at("input")),std::nullopt};
            Check(Identifier(s.id)&&ids.insert(Lower(s.id)).second,"task_stage_identifier");
            Check(Allowed(s.operation,s.expected),"task_stage_operation_or_status");
            Check(s.mode=="summary"||s.mode=="full","task_stage_result_mode");
            Check(Lower(s.input.path)!=Lower(manifest),"task_input_alias");
            const auto [it,inserted]=pins.emplace(Lower(s.input.path),s.input);
            Check(inserted||(it->second.path==s.input.path&&it->second.digest==s.input.digest),"task_reference_conflict");
            const auto input=Read(reader,s.input,s.operation=="verify_reference"?ReportCap:ManifestCap);
            if(AgentTaskEvidence::Supports(s.operation)||AgentTaskExecution::Supports(s.operation))
            {
                s.evidence=AgentTaskExecution::Supports(s.operation)?AgentTaskExecution::Decode(reader,s.operation,input):
                    AgentTaskEvidence::Decode(s.operation,input);
                for(const auto& ref:s.evidence->refs)
                {
                    Check(Lower(ref.path)!=Lower(manifest)&&Lower(ref.path)!=Lower(s.input.path),"task_input_alias");
                    const auto [nested,added]=pins.emplace(Lower(ref.path),ref);
                    Check(added||(nested->second.path==ref.path&&nested->second.digest==ref.digest),"task_reference_conflict");
                    if(added)(void)Read(reader,ref,ReportCap);
                }
            }
            if(AgentTaskExecution::Supports(s.operation))
            {
                Check(i+1==entries.size()&&s.mode=="full","task_dispatch_must_be_final");
                s.dispatchAuthorization=Text(row.at("authorizeDispatch"),64);
                s.nativeAuthorization=Text(row.at("authorizeNative"),64);
                Check(s.dispatchAuthorization==s.input.digest&&s.nativeAuthorization==AgentTaskExecution::NativeDigest(s.operation,*s.evidence),
                    "task_dispatch_authorization");
            }
            else if(s.operation=="dispatch_adaptive_agent")
            {
                Check(i+1==entries.size()&&s.mode=="full","task_dispatch_must_be_final");
                s.dispatchAuthorization=Text(row.at("authorizeDispatch"),64);
                s.nativeAuthorization=Text(row.at("authorizeNative"),64);
                Check(s.dispatchAuthorization==s.input.digest&&Hex(s.nativeAuthorization),"task_dispatch_authorization");
                const auto dispatch=Parse(input);
                Check(dispatch.at("format")=="adaptive-agent-dispatch-v1"&&
                    ((dispatch.at("action")=="execute"&&s.expected=="default_build_and_tests_passed")||
                     (dispatch.at("action")=="complete"&&s.expected=="checkpoint_published")),"task_dispatch_action");
            }
            else
            {
                Check(row.at("authorizeDispatch").is_null()&&row.at("authorizeNative").is_null(),"task_unexpected_authorization");
                if(s.operation=="coordinate_changes")Check(Parse(input).at("format")=="workspace-change-coordination-v1","task_input_format");
                if(s.operation=="observe_adaptive_agent")Check(Parse(input).at("format")=="adaptive-agent-step-v1","task_input_format");
            }
            stages.push_back(std::move(s));++i;
        }
        // All top-level selectors are checked before beginning any stage.
        // Nested native contracts still perform their own complete validation.
        const auto guard=[&]{
            if(externalGuard)externalGuard();
            Reader post{root};
            Check(Hash(post.Read(manifest,ManifestCap))==digest,"task_manifest_changed");
            for(const auto& [key,ref]:pins)(void)Read(post,ref,ReportCap);
            for(const auto& [key,ref]:observedTargets)(void)Read(post,ref,ReportCap);
        };
        guard();
        Json out={{"format","agent-task-run-result-v1"},{"status","completed"},{"exitCode",0},
            {"workspace",Key(root)},{"task",task},{"manifestBlake3",digest},{"stageCount",stages.size()},
            {"prevalidated",true},{"stageReceipts",Json::array()},{"matchedStages",0},{"skippedStages",0},
            {"nativeDispatchEntered",false},{"nativeDispatchReported",false},{"approvalAuthority",false},
            {"agentAuthenticated",false},{"automaticResume",false},{"sourceEditsPerformedByRunner",false}};
        if(observe)observe({{"type","begin"},{"stageCount",stages.size()}});
        bool stopped=false;std::size_t matched=0,skipped=0,index=0;
        const auto finished=[&](const Json& row){
            if(observe){auto summary=row;summary.erase("receiptBytes");observe({{"type","stage_finished"},{"index",index},{"summary",summary}});}
            ++index;
        };
        for(const auto& s:stages)
        {
            Json row={{"id",s.id},{"operation",s.operation},{"input",RefJson(s.input)},{"expectedStatus",s.expected},
                {"state","skipped"},{"nativeStatus",nullptr},{"nativeExitCode",nullptr},{"receiptBlake3",nullptr},
                {"receiptBytes",nullptr},{"receiptByteCount",0},{"wallMilliseconds",0.0},{"reason",nullptr}};
            if(observe)observe({{"type","stage_started"},{"index",index},{"id",s.id},{"operation",s.operation}});
            if(stopped){++skipped;finished(row);out["stageReceipts"].push_back(std::move(row));continue;}
            const auto start=std::chrono::steady_clock::now();
            try
            {
                guard();
                Json native;
                if(s.operation=="verify_reference")
                {
                    Reader fresh{root};const auto bytes=Read(fresh,s.input,ReportCap);
                    native={{"format","agent-task-reference-result-v1"},{"status","matched"},{"exitCode",0},
                        {"reference",RefJson(s.input)},{"bytes",bytes.size()}};
                }
                else if(s.operation=="apply_edit")
                {
                    // Only observed target pins can transition after an actual
                    // successful native edit. Immutable manifest inputs may not.
                    const auto review=AgentTaskEvidence::Review(root,*s.evidence);
                    Check(review.plan==s.nativeAuthorization,"task_edit_plan_binding");
                    for(const auto& t:review.targets)
                    {
                        const auto ref=DecodeRef(Json{{"path",t.at("path")},{"blake3",t.at("originalBlake3")}});
                        Check(!pins.contains(Lower(ref.path))&&Lower(ref.path)!=Lower(manifest),"task_edit_input_alias");
                        const auto [it,added]=observedTargets.emplace(Lower(ref.path),ref);
                        Check(added||(it->second.path==ref.path&&it->second.digest==ref.digest),"task_reference_conflict");
                    }
                    guard();
                    // A transport error after entering apply cannot establish
                    // that no mutation occurred; preserve that uncertainty.
                    Check(AgentTaskExecution::Interactive(),"task_interactive_approval_required");
                    out["sourceEditsPerformedByRunner"]=nullptr;
                    native=AgentTaskExecution::Apply(root,*s.evidence,guard);
                    out["sourceEditsPerformedByRunner"]=native.at("workspaceChanged");
                    if(native.at("status")=="edit_applied")
                        for(const auto& t:native.at("targets"))
                            observedTargets.at(Lower(Text(t.at("path"),512))).digest=Text(t.at("proposedBlake3"),64);
                }
                else if(s.operation=="run_benchmark")native=AgentTaskExecution::Benchmark(root,*s.evidence,guard);
                else if(s.evidence)native=AgentTaskEvidence::Run(root,s.operation,*s.evidence);
                else if(s.operation=="coordinate_changes")native=ChangeCoordination::Poll(root,s.input.path,s.input.digest,"");
                else if(s.operation=="observe_adaptive_agent")native=AdaptiveAgent::Step(root,s.input.path,s.input.digest);
                else
                {
                    out["nativeDispatchEntered"]=true;
                    native=AdaptiveDispatch::Run(root,s.input.path,s.input.digest,s.dispatchAuthorization,s.nativeAuthorization,guard);
                    out["nativeDispatchReported"]=native.at("nativeDispatchPerformed");
                }
                const auto bytes=native.dump();
                Check(bytes.size()<=OutputCap,"task_native_output_bound");
                row["nativeStatus"]=native.at("status");row["nativeExitCode"]=native.at("exitCode");
                row["receiptBlake3"]=Hash(bytes);row["receiptByteCount"]=bytes.size();
                if(s.mode=="full")row["receiptBytes"]=bytes;
                if(native.at("exitCode")!=0||native.at("status")!=s.expected)
                {
                    row["reason"]=native.at("exitCode")!=0?"task_native_failure":"task_unexpected_status";
                    stopped=true;
                }
                // A successfully observed review or applied edit also pins its
                // target bytes for the remaining stages, including native guards.
                if(!stopped&&(s.operation=="review_edit"||s.operation=="verify_applied_edit"))
                {
                    for(const auto& target:native.at("targets"))
                    {
                        const auto ref=DecodeRef(Json{{"path",target.at("path")},
                            {"blake3",target.at(s.operation=="review_edit"?"originalBlake3":"proposedBlake3")}});
                        Check(Lower(ref.path)!=Lower(manifest),"task_input_alias");
                        const auto stable=pins.find(Lower(ref.path));
                        Check(stable==pins.end()||(stable->second.path==ref.path&&stable->second.digest==ref.digest),"task_reference_conflict");
                        const auto [it,added]=observedTargets.emplace(Lower(ref.path),ref);
                        Check(added||(it->second.path==ref.path&&it->second.digest==ref.digest),"task_reference_conflict");
                    }
                }
                guard();
                if(!stopped){row["state"]="matched";++matched;}
            }
            catch(const Refusal& e){row["reason"]=e.reason;stopped=true;}
            catch(const Json::exception&){row["reason"]="task_stage_invalid_json";stopped=true;}
            catch(...){row["reason"]="task_stage_failure";stopped=true;}
            if(stopped){row["state"]="stopped";out["status"]="stopped";out["exitCode"]=8;}
            row["wallMilliseconds"]=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            finished(row);
            out["stageReceipts"].push_back(std::move(row));
        }
        out["matchedStages"]=matched;out["skippedStages"]=skipped;
        Check(out.dump().size()<=TaskOutputCap,"task_receipt_transport_uncertain");
        return out;
    }
}
