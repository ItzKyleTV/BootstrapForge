// ABA-06b: bridge exact failed-build evidence to bounded compiler investigation.
namespace FailureInvestigation
{
    using namespace CaptureTransaction;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    using ChangeCoordination::RefJson;
    Json Stable(const Json& j)
    {
        auto copy=j;copy["discovery"]=IncludeProbe::Stable(j.at("discovery"));return copy;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,
        const std::string& priorPath={},const std::string& priorDigest={})
    {
        Reader reader{root};const auto bytes=reader.Read(manifest,ManifestCap);
        Check(Hash(bytes)==digest,"investigation_manifest_digest");const auto m=Parse(bytes);
        Keys(m,{"format","diagnosticManifest","diagnosticReport","compilerPlan"});
        Check(m.at("format")=="failed-build-investigation-v1","investigation_format");
        const auto dm=DecodeRef(m.at("diagnosticManifest")),dr=DecodeRef(m.at("diagnosticReport")),cp=DecodeRef(m.at("compilerPlan"));
        const auto diagnostic=Parse(Read(reader,dr,OutputCap),16,160000);
        Check(diagnostic.at("format")=="failed-build-diagnostics-result-v1"&&diagnostic.at("manifestBlake3")==dm.digest&&
            diagnostic.at("status")=="candidate_for_investigation"&&diagnostic.at("diagnostics").size()==1,"investigation_candidate_required");
        Check(FailureDiagnostics::Run(root,dm.path,dm.digest)==diagnostic,"investigation_diagnostic_changed");
        const auto execution=DecodeRef(diagnostic.at("execution")),receipt=DecodeRef(diagnostic.at("receipt"));
        const auto e=Parse(Read(reader,execution,ManifestCap)),r=Parse(Read(reader,receipt,OutputCap),16,160000);
        const bool managed=e.at("format")=="managed-cmake-execution-v2";
        const auto context=FailureDiagnostics::Bind(root,reader,e,r,managed);
        const auto scope=ChangeSnapshots::DecodeScope(Parse(context.snapshot.at("scopeBytes").get<std::string>()));
        for(const auto& path:{manifest,dm.path,dr.path,cp.path})ChangeCoordination::Outside(scope,path);
        const auto rows=ChangeSnapshots::Validate(context.snapshot,root);
        Json watched=Json::object();for(const auto& [key,row]:rows)watched[key]=row.at("blake3");
        const auto& diag=diagnostic.at("diagnostics").at(0);
        const auto& candidate=diagnostic.at("candidate");
        const auto source=Text(candidate.at("source"),512),symbol=Text(candidate.at("symbol"),128);
        // The original MSBuild error must name a single ordinary local project.
        std::size_t total=0;const auto log=CoordinatedCompletion::DecodeLog(r.at("retainedLogs").back().at("hex"),total);
        const auto lines=IncludeProbe::Lines(log);const auto number=UInt(diag.at("logLine"),1,static_cast<unsigned>(lines.size()));
        const auto& line=lines.at(number-1);Check(diag.at("logLineBlake3")==Hash(line),"investigation_log_line");
        const auto marker=line.rfind(" [");
        Check(marker!=line.npos&&line.ends_with("]"),"investigation_project_required");
        const auto project=LocalPath(line.substr(marker+2,line.size()-marker-3),Key(root));
        Check(!project.empty()&&project.ends_with(".vcxproj")&&project.starts_with(Lower(context.build)+"/"),"investigation_project_required");
        const auto plan=Parse(Read(reader,cp,ManifestCap));
        Check(plan.at("format")=="msvc-capture-build-plan-v2"&&plan.at("mode")=="incremental"&&
            plan.at("buildDirectory")==context.build&&plan.at("cmakeBlake3")==e.at("cmakeBlake3")&&
            Key(Path(Text(plan.at("cmakePath"))))==Key(Path(Text(e.at("cmakePath")))),"investigation_context");
        const auto& selected=managed?r.at("refreshedManifest"):e;
        Check(plan.at("index")==selected.at("index")&&plan.at("codemodel")==selected.at("codemodel")&&
            (!managed||plan.at("targetReply")==selected.at("targetReply")),"investigation_context");
        const auto index=DecodeRef(plan.at("index"));
        Check(ManagedExecution::UniqueIndex(root,context.build)==index.path,"investigation_index_changed");
        const Json binding={{"sourceBlake3",candidate.at("sourceBlake3")},{"configuration",context.config},{"project",project},
            {"code",diag.at("code")},{"line",diag.at("line")},{"watched",watched}};
        Json prior=nullptr;
        if(!priorPath.empty())
        {
            ChangeCoordination::Outside(scope,priorPath);
            const auto raw=reader.Read(priorPath,OutputCap);Check(Hash(raw)==priorDigest,"investigation_report_digest");
            prior=Parse(raw,16,160000);
            Check(prior.at("format")=="failed-build-investigation-result-v1"&&prior.at("manifestBlake3")==digest&&
                prior.at("status")=="proposal_ready"&&prior.at("diagnosticManifest")==RefJson(dm)&&
                prior.at("diagnosticReport")==RefJson(dr)&&prior.at("compilerPlan")==RefJson(cp),"investigation_report_binding");
        }
        const auto discovery=IncludeProbe::Run(root,cp.path,cp.digest,source,symbol,{},true,
            prior.is_null()?nullptr:&prior.at("discovery"),&binding);
        Check(FailureDiagnostics::Run(root,dm.path,dm.digest)==diagnostic,"investigation_diagnostic_changed");
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"investigation_evidence_changed");(void)Read(post,dr,OutputCap);
        (void)Read(post,cp,ManifestCap);
        Check(ManagedExecution::UniqueIndex(root,context.build)==index.path,"investigation_index_changed");
        const bool ready=discovery.at("status")=="unique_tested_candidate"&&!discovery.at("preview").is_null()&&
            discovery.at("preview").at("status")=="proposal_ready";
        Json out={{"format","failed-build-investigation-result-v1"},{"status",ready?"proposal_ready":"no_correction_proposal"},
            {"exitCode",0},{"workspace",Key(root)},{"manifestBlake3",digest},{"diagnosticManifest",RefJson(dm)},
            {"diagnosticReport",RefJson(dr)},{"compilerPlan",RefJson(cp)},{"execution",RefJson(execution)},{"receipt",RefJson(receipt)},
            {"failedLogBlake3",diagnostic.at("failedLogBlake3")},{"diagnostic",diag},{"project",project},
            {"discovery",discovery},{"preview",ready?discovery.at("preview"):Json(nullptr)},{"selectedEvidenceMatched",true},
            {"freshDiagnosticReproduced",true},{"executionAuthenticated",false},{"actualBuildContextVerified",false},
            {"sourceInsertionVerified",false},{"approvalAuthority",false},{"workspaceSourceEditsPerformed",false},
            {"nativeDryRunRequired",true},{"requiresFullQualification",true},{"continuousPinsRetained",false}};
        if(!prior.is_null())
        {
            (void)Read(post,{priorPath,priorDigest},OutputCap);
            Check(ready&&Stable(out)==Stable(prior),"investigation_decision_changed");
            out["format"]="failed-build-investigation-revalidation-v1";out["status"]="matched";out["priorReportBlake3"]=priorDigest;
        }
        Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
