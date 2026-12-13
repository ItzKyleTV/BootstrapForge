namespace IncludeProbe
{
    Json Stable(const Json& j)
    {
        // Compare every decision-bearing field; execution timing/log payloads
        // are historical observations, not expected to repeat byte-for-byte.
        auto copy=j;
        const auto& baseline=j.at("baseline");
        copy["baseline"]={{"rootExitCode",baseline.at("rootExitCode")},{"jobQuiescent",baseline.at("jobQuiescent")},
            {"jobTerminatedProcesses",baseline.at("jobTerminatedProcesses")}};
        Check(j.at("trials").is_array()&&j.at("trials").size()<=8,"include_revalidation_shape");
        for(auto& trial:copy.at("trials"))
        {
            const auto execution=trial.at("execution");
            trial["execution"]={{"rootExitCode",execution.at("rootExitCode")},{"jobQuiescent",execution.at("jobQuiescent")},
                {"jobTerminatedProcesses",execution.at("jobTerminatedProcesses")}};
        }
        return copy;
    }
    Json Revalidate(const Path& root,const std::string& plan,const std::string& planHash,
        const std::string& report,const std::string& reportHash)
    {
        Reader reader{root};const auto raw=reader.Read(report,OutputCap);
        Check(Hash(raw)==reportHash,"include_revalidation_report_digest");
        const auto prior=Parse(raw,16,160000);
        Check(prior.at("format")=="msvc-include-discovery-v2"&&prior.at("status")=="unique_tested_candidate"&&
            prior.at("planBlake3")==planHash&&prior.at("workspace")==Key(root)&&
            prior.at("preview").at("status")=="proposal_ready","include_revalidation_scope");
        const auto source=Text(prior.at("source"),512),symbol=Text(prior.at("symbol"),128);
        const auto fresh=Run(root,plan,planHash,source,symbol,{},true,&prior);
        Check(fresh.at("status")=="unique_tested_candidate"&&fresh.at("preview").at("status")=="proposal_ready"&&
            Stable(prior)==Stable(fresh),"include_revalidation_decision_changed");
        // Guard the retained report too; no claim of continuous pins after exit.
        Reader post{root};Check(Hash(post.Read(report,OutputCap))==reportHash,"include_revalidation_report_changed");
        return {{"format","msvc-include-revalidation-v1"},{"status","matched"},{"exitCode",0},
            {"reportBlake3",reportHash},{"planBlake3",planHash},{"captureBlake3",fresh.at("captureBlake3")},
            {"workspace",Key(root)},{"source",source},{"symbol",symbol},{"preview",fresh.at("preview")},
            {"freshCompilerTrialsMatched",true},{"selectedEvidenceMatched",true},{"approvalAuthority",false},
            {"nativeDryRunRequired",true},{"continuousPinsRetained",false},{"requiresFullQualification",true},
            {"workspaceChanged",false}};
    }
}
