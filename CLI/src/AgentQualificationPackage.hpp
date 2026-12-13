// WA-10b: bounded two-level packages of freshly revalidated leaf receipts
// and explicitly selected existing native semantic evidence validators.
namespace AgentQualificationPackage
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    constexpr std::size_t LeafCap=4,CheckCap=2;
    struct Leaf{Ref selection,receipt;Json evidence;};
    struct Semantic{std::string kind,status;Ref input;Json result;};
    Json LeafCheck(const Path& root,const Ref& selection,const Ref& receipt)
    {
        Reader reader{root};const auto raw=Read(reader,receipt,ReportCap);
        const auto live=AgentQualification::Run(root,selection.path,selection.digest,true);
        Check(live.at("receiptBlake3")==receipt.digest&&live.at("receiptBytes")==raw,"qualification_package_leaf_changed");
        const auto j=Parse(raw,32,400000);
        Check(j.at("format")=="agent-qualification-receipt-v1"&&j.at("selectionBlake3")==selection.digest,"qualification_package_leaf_binding");
        return j;
    }
    Json SemanticCheck(const Path& root,const Semantic& s)
    {
        Reader reader{root};
        const auto raw=Read(reader,s.input,ManifestCap);
        Json r;
        if(s.kind=="coordinated_completion")
        {
            Check(s.status=="completion_ready","qualification_semantic_status");
            // Actual existing observe-only completion validation; never publish.
            r=CoordinatedCompletion::Run(root,s.input.path,s.input.digest,"",true);
            Check(r.at("status")=="completion_ready"&&r.at("exitCode")==0&&
                r.at("publicationStarted")==false&&r.at("snapshotPublished")==false&&
                r.at("coordinationPublished")==false&&r.at("activeBaselineChanged")==false&&
                r.at("approvalAuthority")==false&&r.at("executionAuthenticated")==false,
                "qualification_semantic_completion");
        }
        else
        {
            Check(s.kind=="benchmark_audit"&&(s.status=="validated_no_regression"||s.status=="validated_regression"),
                "qualification_semantic_kind");
            const auto selected=AgentTaskEvidence::Decode("audit_benchmark",raw);
            // The native audit checks internally consistent retained report bytes,
            // not historical execution or current environment equivalence.
            r=AgentTaskEvidence::Benchmark(root,selected);
            const auto& cases=r.at("cases");
            Check(cases.is_array()&&!cases.empty()&&cases.size()<=32&&
                r.at("scope")=="internal_consistency_only_not_execution_attestation","qualification_semantic_benchmark");
            bool regression=false;
            for(const auto& c:cases)
            {
                Check(c.at("regressionDetected").is_boolean(),"qualification_semantic_benchmark");
                regression=regression||c.at("regressionDetected").get<bool>();
            }
            Check(regression==(s.status=="validated_regression"),"qualification_semantic_regression");
        }
        Check(r.dump().size()<=ReportCap,"qualification_semantic_bound");
        return r;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full)
    {
        Reader reader{root};
        const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"qualification_package_digest");
        const auto m=Parse(raw);
        Keys(m,{"format","workspace","task","leaves","checks"});
        Check(m.at("format")=="agent-qualification-package-selection-v1"&&m.at("workspace")==Key(root),"qualification_package_workspace");
        const auto task=Text(m.at("task"),64);Check(AgentTaskRunner::Identifier(task),"qualification_package_task");
        const auto& leaves=m.at("leaves");const auto& checks=m.at("checks");
        Check(leaves.is_array()&&!leaves.empty()&&leaves.size()<=LeafCap&&checks.is_array()&&checks.size()<=CheckCap,"qualification_package_bound");
        std::set<std::string> selectors{Lower(manifest)},artifacts,logs,observationInputs;
        std::vector<Leaf> selected;
        std::vector<Semantic> semantic;
        for(const auto& l:leaves)
        {
            Keys(l,{"selection","receipt"});
            auto a=DecodeRef(l.at("selection")),b=DecodeRef(l.at("receipt"));
            Check(selectors.insert(Lower(a.path)).second&&selectors.insert(Lower(b.path)).second,"qualification_package_alias");
            selected.push_back({a,b,nullptr});
        }
        for(const auto& c:checks)
        {
            Keys(c,{"kind","input","expectedStatus"});
            auto kind=Text(c.at("kind"),32),status=Text(c.at("expectedStatus"),32);
            auto ref=DecodeRef(c.at("input"));
            Check((kind=="coordinated_completion"&&status=="completion_ready")||
                (kind=="benchmark_audit"&&(status=="validated_no_regression"||status=="validated_regression")),"qualification_semantic_kind");
            Check(selectors.insert(Lower(ref.path)).second,"qualification_package_alias");
            // Prevalidate all selected input bytes before starting an audit process.
            (void)Read(reader,ref,ManifestCap);
            semantic.push_back({kind,status,ref,nullptr});
        }
        std::size_t fileCount=0,observationCount=0,fileBytes=0,logBytes=0,fullStages=0,summaryStages=0,missingStages=0,stopped=0;
        Json leafRows=Json::array(),checkRows=Json::array();
        for(auto& l:selected)
        {
            l.evidence=LeafCheck(root,l.selection,l.receipt);
            const auto& j=l.evidence;
            Check(j.at("task")==task,"qualification_package_task_mismatch");
            std::size_t files=0,obs=0,bytes=0,observedBytes=0;
            for(const auto& f:j.at("files"))
            {
                const auto r=AgentQualification::DecodeFile(f);const auto key=Lower(r.path);
                Check(!selectors.contains(key)&&artifacts.insert(key).second,"qualification_package_duplicate_artifact");
                ++files;bytes+=r.bytes;
            }
            for(const auto& o:j.at("observations"))
            {
                const auto path=Lower(Text(o.at("logPath"),512));
                Check(logs.insert(path).second,"qualification_package_duplicate_observation");
                observationInputs.insert(path);observationInputs.insert(Lower(DecodeRef(o.at("selection")).path));observationInputs.insert(Lower(DecodeRef(o.at("task")).path));
                ++obs;observedBytes+=o.at("logBytes").get<std::size_t>();
                fullStages+=o.at("fullStageReceiptsVerified").get<std::size_t>();
                summaryStages+=o.at("summaryStageReceiptsUnverified").get<std::size_t>();
                missingStages+=o.at("missingStageReceipts").get<std::size_t>();
                if(o.at("status")=="stopped")++stopped;
            }
            fileCount+=files;observationCount+=obs;fileBytes+=bytes;logBytes+=observedBytes;
            leafRows.push_back({{"selection",RefJson(l.selection)},{"receipt",RefJson(l.receipt)},
                {"files",files},{"observations",obs},{"fileBytes",bytes},{"observationBytes",observedBytes}});
        }
        for(const auto& path:observationInputs)Check(!artifacts.contains(path)&&!selectors.contains(path),"qualification_package_alias");
        for(auto& s:semantic)
        {
            s.result=SemanticCheck(root,s);
            checkRows.push_back({{"kind",s.kind},{"input",RefJson(s.input)},{"expectedStatus",s.status},
                {"nativeResultBlake3",Hash(s.result.dump())},{"nativeResult",s.result}});
        }
        // No reused leaf result substitutes for fresh evidence. Re-run all
        // bounded validators once more, including semantic checks; do not publish.
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"qualification_package_changed");
        for(const auto& l:selected)Check(LeafCheck(root,l.selection,l.receipt)==l.evidence,"qualification_package_leaf_changed");
        for(const auto& s:semantic)Check(SemanticCheck(root,s)==s.result,"qualification_semantic_changed");
        Reader final{root};Check(Hash(final.Read(manifest,ManifestCap))==digest,"qualification_package_changed");
        const Json counts={{"leaves",selected.size()},{"files",fileCount},{"observations",observationCount},{"checks",semantic.size()},
            {"stoppedObservations",stopped},{"fullStageReceiptsVerified",fullStages},{"summaryStageReceiptsUnverified",summaryStages},
            {"missingStageReceipts",missingStages},{"fileBytes",fileBytes},{"observationBytes",logBytes}};
        const Json receipt={{"format","agent-qualification-package-receipt-v1"},{"workspace",Key(root)},{"task",task},
            {"selectionBlake3",digest},{"leaves",leafRows},{"checks",checkRows},{"counts",counts},
            {"approvalAuthority",false},{"executionAuthenticated",false},{"fullQualificationEstablished",false}};
        const auto bytes=receipt.dump();Check(bytes.size()<=ReportCap,"qualification_package_receipt_bound");
        for(auto& c:checkRows)c.erase("nativeResult");
        Json result={{"format","agent-qualification-package-result-v1"},{"status","evidence_matched"},{"exitCode",0},
            {"workspace",Key(root)},{"selectionBlake3",digest},{"receiptBlake3",Hash(bytes)},{"receiptByteCount",bytes.size()},
            {"receiptBytes",full?Json(bytes):Json(nullptr)},{"counts",counts},{"leaves",leafRows},{"checks",checkRows},
            {"freshValidationPasses",2},{"approvalAuthority",false},{"executionAuthenticated",false},
            {"fullQualificationEstablished",false},{"workspaceChanged",false}};
        Check(result.dump().size()<=2*ReportCap,"qualification_package_output_bound");return result;
    }
}
