// ABA-07b: one advisory request produces an exact legacy execution packet.
// No file publication, process execution, approval or checkpoint promotion.
namespace CoordinatedPrepare
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    Json Prepare(const Path& root,const std::string& manifest,const std::string& digest,const Json* materialized=nullptr)
    {
        Reader reader{root};
        const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"coordinated_prepare_manifest_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","configuration","coordination","dependency","managed","references","execution","outputs"});
        Check(m.at("format")=="coordinated-build-prepare-v1","coordinated_prepare_format");
        const auto config=Text(m.at("configuration"),16);
        Check(config=="Release"||config=="Debug","configuration");
        const auto coord=DecodeRef(m.at("coordination"));
        const auto& e=m.at("execution");
        Keys(e,{"buildDirectory","index","codemodel","testInventory","cmakePath","cmakeBlake3","ctestPath","ctestBlake3","references","timeoutMilliseconds","parallel"});
        const auto build=Text(e.at("buildDirectory"),512);
        Check(SafePath(build),"coordinated_execution_build");
        const auto cm=Text(e.at("cmakePath")),ct=Text(e.at("ctestPath"));
        Check(LocalAbsolute(cm)&&LocalAbsolute(ct)&&Hex(Text(e.at("cmakeBlake3"),64))&&Hex(Text(e.at("ctestBlake3"),64)),"coordinated_prepare_tools");
        (void)CaptureTransaction::UInt(e.at("timeoutMilliseconds"),1000,120000);
        (void)CaptureTransaction::UInt(e.at("parallel"),1,4);
        const auto& outputs=m.at("outputs");
        Keys(outputs,{"changeReport","request","reviewedPlan","execution"});
        const auto parent=Path(manifest).parent_path();
        Check(!parent.empty(),"coordinated_prepare_parent");
        std::set<std::string> names{Lower(manifest),Lower(coord.path)};
        Check(names.size()==2,"coordinated_prepare_duplicate");
        std::map<std::string,std::string> paths;
        for(const auto& row:outputs.items())
        {
            const auto p=Text(row.value(),512);
            Check(SafePath(p)&&Lower(p).ends_with(".json")&&Key(Path(p).parent_path())==Key(parent)&&
                names.insert(Lower(p)).second,"coordinated_prepare_output");
            paths.emplace(row.key(),p);
        }
        const auto change=ChangeCoordination::Poll(root,coord.path,coord.digest,"");
        const auto snapshot=Parse(change.at("liveSnapshotBytes").get<std::string>(),16,160000);
        const auto scope=ChangeSnapshots::DecodeScope(Parse(snapshot.at("scopeBytes").get<std::string>()));
        ChangeCoordination::Outside(scope,manifest);
        const auto parentPath=root/parent;
        Check(Gen::WithPinnedInspectionWorkspace(parentPath,[&]{
            for(const auto& [k,p]:paths)
            {
                ChangeCoordination::Outside(scope,p);
                Check(!ChangeSnapshots::Descendant(Lower(p),Lower(build))&&Lower(p)!=Lower(build),"coordinated_prepare_output_build");
                if(!materialized)Check(CoordinatedCompletion::Missing(root/Path(p)),"coordinated_prepare_output_exists");
            }
            return true;
        }),"coordinated_prepare_parent");
        const auto coordination=Parse(Read(reader,coord,ManifestCap));
        std::set<std::string> outputNames;
        for(const auto& [k,p]:paths)outputNames.insert(Lower(p));
        const auto noOutputAlias=[&](const Ref& ref){
            Check(!outputNames.contains(Lower(ref.path)),"coordinated_prepare_output");
        };
        for(const auto k:{"scope","baseline"})noOutputAlias(DecodeRef(coordination.at(k)));
        for(const auto& row:coordination.at("observations"))noOutputAlias(DecodeRef(row));
        if(!m.at("dependency").is_null())noOutputAlias(DecodeRef(m.at("dependency")));
        const auto checkRefs=[&](const Json& refs,std::size_t cap){
            Check(refs.is_array()&&refs.size()<=cap,"coordinated_prepare_reference_bound");
            for(const auto& row:refs)noOutputAlias(DecodeRef(row));
        };
        checkRefs(m.at("managed"),4);checkRefs(m.at("references"),32);checkRefs(e.at("references"),32);
        for(const auto k:{"index","codemodel","testInventory"})noOutputAlias(DecodeRef(e.at(k)));
        const auto changeBytes=change.dump();
        const Ref changeRef{paths.at("changeReport"),Hash(changeBytes)};
        const Json request={{"format","coordinated-build-request-v1"},{"configuration",config},{"coordination",RefJson(coord)},
            {"changeReport",RefJson(changeRef)},{"dependency",m.at("dependency")},{"managed",m.at("managed")},{"references",m.at("references")}};
        const auto requestBytes=request.dump();
        Check(requestBytes.size()<=ManifestCap,"coordinated_prepare_request_bound");
        const Ref requestRef{paths.at("request"),Hash(requestBytes)};
        const auto plan=CoordinatedBuild::PlanSelected(root,reader,requestRef.path,requestRef.digest,request,&change);
        const auto planBytes=plan.dump();
        const Ref planRef{paths.at("reviewedPlan"),Hash(planBytes)};
        const bool eligible=plan.at("status")=="candidate_build_review"||plan.at("status")=="full_build_review";
        Json artifacts=Json::array();
        const auto add=[&](const char* role,const Ref& ref,const std::string& bytes){
            artifacts.push_back({{"role",role},{"reference",RefJson(ref)},{"bytes",bytes}});
        };
        add("changeReport",changeRef,changeBytes);
        add("request",requestRef,requestBytes);
        add("reviewedPlan",planRef,planBytes);
        Json executionRef=nullptr;
        if(eligible)
        {
            // These are the same explicit context fields the old caller
            // supplied. Existing execution performs all semantic checks again.
            Json execution={{"format","coordinated-build-execution-v2"},{"mode","default_build_all_tests"},
                {"request",RefJson(requestRef)},{"reviewedPlan",RefJson(planRef)}};
            for(const auto& row:e.items())execution[row.key()]=row.value();
            const auto bytes=execution.dump();
            Check(bytes.size()<=ManifestCap,"coordinated_prepare_execution_bound");
            const Ref ref{paths.at("execution"),Hash(bytes)};
            add("execution",ref,bytes);executionRef=RefJson(ref);
        }
        // Preparation does not attest a usable execution environment; bind
        // the static selected context bytes and recheck them at the endpoint.
        std::vector<Ref> selected;
        for(const auto k:{"index","codemodel","testInventory"})selected.push_back(DecodeRef(e.at(k)));
        for(const auto& row:e.at("references"))selected.push_back(DecodeRef(row));
        for(const auto& ref:selected)(void)Read(reader,ref,ReportCap);
        Reader post{root};
        Check(Hash(post.Read(manifest,ManifestCap))==digest,"coordinated_prepare_manifest_changed");
        for(const auto& ref:selected)(void)Read(post,ref,ReportCap);
        Check(ChangeCoordination::Poll(root,coord.path,coord.digest,"")==change,"build_coordination_changes_stale");
        Check(Gen::WithPinnedInspectionWorkspace(parentPath,[&]{
            if(materialized)
            {
                Reader verify{root};
                for(const auto& artifact:artifacts)
                {
                    const auto ref=DecodeRef(artifact.at("reference"));
                    Check(Read(verify,ref,OutputCap)==artifact.at("bytes").get<std::string>(),"adaptive_packet_transport");
                }
                if(!eligible)Check(CoordinatedCompletion::Missing(root/Path(paths.at("execution"))),"adaptive_packet_unexpected_execution");
            }
            else for(const auto& [k,p]:paths)Check(CoordinatedCompletion::Missing(root/Path(p)),"coordinated_prepare_output_exists");
            return true;
        }),"coordinated_prepare_parent");
        Json result={{"format","coordinated-build-prepare-result-v1"},{"status",plan.at("status")},{"exitCode",0},
            {"workspace",Key(root)},{"manifestBlake3",digest},{"configuration",config},{"liveSnapshotBlake3",change.at("liveSnapshotBlake3")},
            {"artifacts",artifacts},{"execution",executionRef},{"executionContextFullyValidated",false},
            {"publicationPerformed",false},{"requiresExclusiveCreate",true},{"requiresSeparateExecutionAuthorization",true},
            {"executionAuthority",false},{"approvalAuthority",false},{"baselineAdvanced",false},{"workspaceChanged",false}};
        if(materialized)Check(nlohmann::json::parse(result.dump())==nlohmann::json::parse(materialized->dump()),"adaptive_packet_changed");
        Check(result.dump().size()<=OutputCap,"output_bound");return result;
    }
}
