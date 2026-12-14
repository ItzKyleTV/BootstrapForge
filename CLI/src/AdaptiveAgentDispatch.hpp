// ABA-08b: cooperative, explicitly selected dispatch. No authenticated identity,
// authoritative policy head, replay ledger, or unattended execution.
namespace AdaptiveDispatch
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    using AdaptiveAgent::Equal;

    Json Run(const Path& root,const std::string& manifest,const std::string& digest,
        const std::string& authorized,const std::string& nativeAuthorized,const std::function<void()>& externalGuard={})
    {
        Check(digest==authorized,"adaptive_dispatch_authorization");
        Reader reader{root};
        const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"adaptive_dispatch_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","action","policy","reviewStep","reviewResult","qualificationStep","qualificationResult","priorDispatch","priorResult"});
        Check(m.at("format")=="adaptive-agent-dispatch-v1","adaptive_dispatch_format");
        const auto action=Text(m.at("action"),16);
        Check(action=="execute"||action=="complete","adaptive_dispatch_action");
        const bool complete=action=="complete";
        for(const auto k:{"qualificationStep","qualificationResult","priorDispatch","priorResult"})
            Check(complete!=m.at(k).is_null(),"adaptive_dispatch_phase_binding");
        const auto policyRef=DecodeRef(m.at("policy"));
        const auto reviewStep=DecodeRef(m.at("reviewStep")),reviewResult=DecodeRef(m.at("reviewResult"));
        const auto policy=Parse(Read(reader,policyRef,ManifestCap));
        const auto dir=Text(policy.at("artifactDirectory"),512);
        Check(SafePath(dir),"adaptive_dispatch_directory");
        const auto reviewManifest=Parse(Read(reader,reviewStep,ManifestCap));
        const auto recordedReview=Parse(Read(reader,reviewResult,OutputCap),16,160000);
        Check(reviewManifest.at("phase")=="review"&&Equal(reviewManifest.at("policy"),m.at("policy")),"adaptive_dispatch_review_binding");
        const auto prepRef=DecodeRef(reviewManifest.at("preparation")),packetRef=DecodeRef(reviewManifest.at("packet"));
        const auto prep=Parse(Read(reader,prepRef,ManifestCap));
        const auto packet=Parse(Read(reader,packetRef,OutputCap),16,160000);
        const auto coord=DecodeRef(prep.at("coordination"));
        const auto coordination=Parse(Read(reader,coord,ManifestCap));
        const auto scopeRef=DecodeRef(coordination.at("scope"));
        const auto scope=ChangeSnapshots::DecodeScope(Parse(Read(reader,scopeRef,ManifestCap)));
        const auto build=Text(prep.at("execution").at("buildDirectory"),512);
        Check(SafePath(build),"adaptive_policy_build");
        std::set<std::string> names;
        std::vector<Ref> pinned;
        const auto pathCheck=[&](const std::string& path){
            Check(SafePath(path)&&Lower(path).ends_with(".json")&&Key(Path(path).parent_path())==Lower(dir)&&
                Lower(path)!=Lower(build)&&!ChangeSnapshots::Descendant(Lower(path),Lower(build))&&
                names.insert(Lower(path)).second,"adaptive_dispatch_artifact_scope");
            ChangeCoordination::Outside(scope,path);
        };
        const auto pin=[&](const Ref& ref){pathCheck(ref.path);pinned.push_back(ref);};
        pin({manifest,digest});pin(policyRef);pin(reviewStep);pin(reviewResult);pin(prepRef);pin(packetRef);
        for(const auto& row:prep.at("outputs").items())pathCheck(Text(row.value(),512));
        const auto freshReview=AdaptiveAgent::Step(root,reviewStep.path,reviewStep.digest);
        Check(freshReview.at("status")=="ready_for_separate_execution"&&Equal(freshReview,recordedReview),
            "adaptive_dispatch_review_changed");
        const auto execution=DecodeRef(freshReview.at("execution"));
        Check(Equal(packet.at("execution"),freshReview.at("execution")),"adaptive_dispatch_execution_binding");
        // All materialized packet artifacts are bound at each native checkpoint.
        const auto& artifacts=packet.at("artifacts");
        Check(artifacts.is_array()&&artifacts.size()==4,"adaptive_dispatch_packet");
        for(const auto& a:artifacts)
        {
            const auto ref=DecodeRef(a.at("reference"));
            Check(names.contains(Lower(ref.path)),"adaptive_dispatch_packet");
            pinned.push_back(ref);
        }
        Ref selected=execution;
        Json qualificationReference=nullptr,priorReference=nullptr;
        if(complete)
        {
            const auto qs=DecodeRef(m.at("qualificationStep")),qr=DecodeRef(m.at("qualificationResult"));
            const auto pd=DecodeRef(m.at("priorDispatch")),pr=DecodeRef(m.at("priorResult"));
            pin(qs);pin(qr);pin(pd);pin(pr);
            const auto qm=Parse(Read(reader,qs,ManifestCap)),q=Parse(Read(reader,qr,OutputCap),16,160000);
            Check(qm.at("phase")=="qualification"&&Equal(qm.at("policy"),m.at("policy"))&&
                Equal(qm.at("preparation"),reviewManifest.at("preparation"))&&Equal(qm.at("packet"),reviewManifest.at("packet")),
                "adaptive_dispatch_qualification_binding");
            const auto prior=Parse(Read(reader,pd,ManifestCap));
            Json expected=m;expected["action"]="execute";
            for(const auto k:{"qualificationStep","qualificationResult","priorDispatch","priorResult"})expected[k]=nullptr;
            Check(Equal(prior,expected),"adaptive_dispatch_prior_binding");
            const auto previous=Parse(Read(reader,pr,OutputCap),16,160000);
            Keys(previous,{"format","status","exitCode","action","workspace","manifestBlake3","policy","reviewStep","reviewResult",
                "qualificationResult","priorResult","nativeManifest","nativeReceiptBlake3","nativeReceiptBytes",
                "nativeDispatchPerformed","agentAuthenticated","approvalAuthority","activeBaselineChanged"});
            Check(previous.at("format")=="adaptive-agent-dispatch-result-v1"&&previous.at("action")=="execute"&&
                previous.at("status")=="default_build_and_tests_passed"&&previous.at("exitCode")==0&&
                previous.at("workspace")==Key(root)&&previous.at("manifestBlake3")==pd.digest&&
                Equal(previous.at("policy"),m.at("policy"))&&Equal(previous.at("reviewStep"),m.at("reviewStep"))&&
                Equal(previous.at("reviewResult"),m.at("reviewResult"))&&Equal(previous.at("nativeManifest"),RefJson(execution))&&
                previous.at("qualificationResult").is_null()&&previous.at("priorResult").is_null()&&
                previous.at("nativeDispatchPerformed")==true&&previous.at("agentAuthenticated")==false&&
                previous.at("approvalAuthority")==false&&previous.at("activeBaselineChanged")==false,
                "adaptive_dispatch_prior_result");
            selected=DecodeRef(qm.at("completion"));pin(selected);
            const auto completion=Parse(Read(reader,selected,ManifestCap));
            const auto receipt=DecodeRef(completion.at("receipt"));pin(receipt);
            pathCheck(Text(completion.at("nextBaseline"),512));pathCheck(Text(completion.at("nextCoordination"),512));
            Check(Equal(completion.at("execution"),RefJson(execution))&&
                previous.at("nativeReceiptBlake3")==receipt.digest&&
                previous.at("nativeReceiptBytes")==Read(reader,receipt,OutputCap),
                "adaptive_dispatch_receipt_binding");
            const auto fresh=AdaptiveAgent::Step(root,qs.path,qs.digest);
            Check(fresh.at("status")=="ready_for_separate_completion"&&Equal(fresh,q),
                "adaptive_dispatch_qualification_changed");
            qualificationReference=RefJson(qr);priorReference=RefJson(pr);
        }
        Check(nativeAuthorized==selected.digest,"adaptive_dispatch_native_authorization");
        const auto guard=[&]{
            if(externalGuard)externalGuard();
            Reader post{root};
            for(const auto& ref:pinned)(void)Read(post,ref,OutputCap);
        };
        guard();
        // Native execution still receives an explicit separately supplied digest.
        // Guard is also checked at native stage and publication boundaries.
        const auto native=complete?CoordinatedCompletion::Run(root,selected.path,selected.digest,nativeAuthorized,false,guard):
            CoordinatedExecution::Run(root,selected.path,selected.digest,nativeAuthorized,guard);
        const auto bytes=native.dump();
        Json out={{"format","adaptive-agent-dispatch-result-v1"},{"status",native.at("status")},{"exitCode",native.at("exitCode")},
            {"action",action},{"workspace",Key(root)},{"manifestBlake3",digest},{"policy",RefJson(policyRef)},
            {"reviewStep",RefJson(reviewStep)},{"reviewResult",RefJson(reviewResult)},{"qualificationResult",qualificationReference},
            {"priorResult",priorReference},{"nativeManifest",RefJson(selected)},{"nativeReceiptBlake3",Hash(bytes)},
            {"nativeReceiptBytes",bytes},{"nativeDispatchPerformed",true},{"agentAuthenticated",false},{"approvalAuthority",false},
            {"activeBaselineChanged",false}};
        // Bounded native retained logs dominate receipt size. A transport failure
        // after dispatch is not permission to retry or infer rollback.
        Check(out.dump().size()<=OutputCap,"adaptive_dispatch_receipt_transport_uncertain");return out;
    }
}
