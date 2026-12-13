// ABA-08a: explicitly opted-in cooperative agent lifecycle, read-only.
// Agent labels and digests are not identities, credentials or approval.
namespace AdaptiveAgent
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    bool Equal(const Json& a,const Json& b)
    {
        return nlohmann::json::parse(a.dump())==nlohmann::json::parse(b.dump());
    }
    Json Step(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};
        const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"adaptive_step_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","phase","agent","policy","preparation","packet","completion"});
        Check(m.at("format")=="adaptive-agent-step-v1","adaptive_step_format");
        const auto phase=Text(m.at("phase"),24),agent=Text(m.at("agent"),16);
        Check(phase=="prepare"||phase=="review"||phase=="qualification","adaptive_step_phase");
        Check(agent=="Rogue"||agent=="Codex","adaptive_agent_label");
        const auto policyRef=DecodeRef(m.at("policy")),prepRef=DecodeRef(m.at("preparation"));
        const auto policy=Parse(Read(reader,policyRef,ManifestCap));
        Keys(policy,{"format","enabled","workspace","agents","artifactDirectory","selection"});
        Check(policy.at("format")=="adaptive-agent-policy-v1"&&policy.at("workspace")==Key(root),"adaptive_policy_workspace");
        Check(policy.at("enabled")==true,"adaptive_policy_disabled");
        const auto& agents=policy.at("agents");
        Check(agents.is_array()&&!agents.empty()&&agents.size()<=2,"adaptive_policy_agents");
        std::set<std::string> labels;
        for(const auto& a:agents)
        {
            const auto label=Text(a,16);
            Check((label=="Rogue"||label=="Codex")&&labels.insert(label).second,"adaptive_policy_agents");
        }
        Check(labels.contains(agent),"adaptive_agent_not_selected");
        const auto dir=Text(policy.at("artifactDirectory"),512);
        Check(SafePath(dir),"adaptive_policy_directory");
        const auto prep=Parse(Read(reader,prepRef,ManifestCap));
        Keys(prep,{"format","configuration","coordination","dependency","managed","references","execution","outputs"});
        Check(prep.at("format")=="coordinated-build-prepare-v1","adaptive_preparation_format");
        const auto& selection=policy.at("selection");
        Keys(selection,{"configuration","coordination","dependency","managed","references","execution"});
        for(const auto& row:selection.items())
            Check(Equal(row.value(),prep.at(row.key())),"adaptive_selection_mismatch");
        const auto build=Text(prep.at("execution").at("buildDirectory"),512);
        Check(SafePath(build),"adaptive_policy_build");
        const auto coord=DecodeRef(prep.at("coordination"));
        const auto coordination=Parse(Read(reader,coord,ManifestCap));
        const auto scopeRef=DecodeRef(coordination.at("scope"));
        const auto scope=ChangeSnapshots::DecodeScope(Parse(Read(reader,scopeRef,ManifestCap)));
        std::set<std::string> names;
        const auto artifact=[&](const std::string& path){
            Check(SafePath(path)&&Lower(path).ends_with(".json")&&Key(Path(path).parent_path())==Lower(dir)&&
                !ChangeSnapshots::Descendant(Lower(path),Lower(build))&&Lower(path)!=Lower(build)&&
                names.insert(Lower(path)).second,"adaptive_artifact_scope");
            ChangeCoordination::Outside(scope,path);
        };
        artifact(manifest);artifact(policyRef.path);artifact(prepRef.path);
        const auto& outputs=prep.at("outputs");
        Keys(outputs,{"changeReport","request","reviewedPlan","execution"});
        for(const auto& row:outputs.items())artifact(Text(row.value(),512));
        std::vector<Ref> pinned{policyRef,prepRef,coord,scopeRef};
        Json prior=nullptr,completion=nullptr,completionManifest=nullptr;
        std::optional<Ref> packetRef,completionRef;
        Check((phase=="prepare")==m.at("packet").is_null()&&
            (phase=="qualification")==!m.at("completion").is_null(),"adaptive_step_phase_binding");
        if(phase!="prepare")
        {
            packetRef=DecodeRef(m.at("packet"));artifact(packetRef->path);
            prior=Parse(Read(reader,*packetRef,OutputCap),16,160000);
            pinned.push_back(*packetRef);
        }
        if(phase=="qualification")
        {
            completionRef=DecodeRef(m.at("completion"));artifact(completionRef->path);
            completionManifest=Parse(Read(reader,*completionRef,ManifestCap));
            Keys(completionManifest,{"format","execution","receipt","nextBaseline","nextCoordination"});
            const auto resultRef=DecodeRef(completionManifest.at("receipt"));artifact(resultRef.path);
            artifact(Text(completionManifest.at("nextBaseline"),512));
            artifact(Text(completionManifest.at("nextCoordination"),512));
            pinned.push_back(*completionRef);pinned.push_back(resultRef);
        }
        const auto packet=CoordinatedPrepare::Prepare(root,prepRef.path,prepRef.digest,phase=="prepare"?nullptr:&prior);
        const auto eligible=!packet.at("execution").is_null();
        std::string status=Text(packet.at("status"),64);
        if(phase=="review"&&eligible)status="ready_for_separate_execution";
        if(phase=="qualification")
        {
            Check(eligible&&Equal(completionManifest.at("execution"),packet.at("execution")),"adaptive_completion_binding");
            // Same completion validator, with publication disabled.
            completion=CoordinatedCompletion::Run(root,completionRef->path,completionRef->digest,"",true);
            Check(completion.at("status")=="completion_ready"&&completion.at("exitCode")==0&&
                completion.at("publicationStarted")==false&&completion.at("snapshotPublished")==false&&
                completion.at("coordinationPublished")==false&&completion.at("activeBaselineChanged")==false,
                "adaptive_qualification_refused");
            status="ready_for_separate_completion";
        }
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"adaptive_step_changed");
        for(const auto& ref:pinned)(void)Read(post,ref,OutputCap);
        // Recheck selected live snapshot; no continuous pin or mutable-head claim.
        const auto latest=ChangeCoordination::Poll(root,coord.path,coord.digest,"");
        Check(latest.at("liveSnapshotBlake3")==packet.at("liveSnapshotBlake3"),"adaptive_inputs_changed");
        Json result={{"format","adaptive-agent-step-result-v1"},{"status",status},{"exitCode",0},{"workspace",Key(root)},
            {"manifestBlake3",digest},{"phase",phase},{"agent",agent},{"policy",RefJson(policyRef)},{"preparation",RefJson(prepRef)},
            {"packetReference",packetRef?RefJson(*packetRef):Json(nullptr)},{"completionReference",completionRef?RefJson(*completionRef):Json(nullptr)},
            {"configuration",packet.at("configuration")},{"liveSnapshotBlake3",packet.at("liveSnapshotBlake3")},
            {"packet",phase=="prepare"?packet:Json(nullptr)},{"execution",packet.at("execution")},{"completionObservation",completion},
            {"policyEnabled",true},{"packetMaterializationVerified",phase!="prepare"},{"agentAuthenticated",false},
            {"executionAuthority",false},{"approvalAuthority",false},{"publicationPerformed",false},{"baselineAdvanced",false},
            {"requiresSeparateExecutionAuthorization",true},{"requiresSeparateCompletionAuthorization",true},{"workspaceChanged",false}};
        Check(result.dump().size()<=OutputCap,"output_bound");return result;
    }
}
