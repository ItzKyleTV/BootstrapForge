// Explicitly separate tree scope. No execution attestation or implicit admission.
namespace TreeProvenance
{
    using namespace Protocol;
    constexpr std::size_t Cap=Provenance::EnvelopeCap;
    Json Workload(const Json& report)
    {
        Json w=Json::object();
        for(auto key:{"format","label","configuration","workspace","arguments","treeLimits","metricsScope",
            "hostLogicalProcessors","correctness","samplePairs","timeoutMilliseconds"})
            w[key]=report.at(key);
        if(report.contains("cleanPlan"))w["cleanWorkloadBlake3"]=report.at("cleanPlan").at("workloadBlake3");
        if(report.contains("buildContract"))w["buildWorkloadBlake3"]=report.at("buildContract").at("canonicalBlake3");
        return w;
    }
    std::string WorkloadHash(const Json& report)
    {
        return Digest(nlohmann::json::parse(Workload(report).dump()).dump());
    }
    Json Binding(const Json& report,const Json& host,const Json& contractBytes)
    {
        TreeAudit::Validate(report);
        Check(report.at("hostLogicalProcessors")==host.at("logicalProcessors"),"tree_provenance_host_mismatch");
        Json contract=nullptr;
        if(report.contains("buildContract"))
        {
            const auto& c=report.at("buildContract");
            Check(contractBytes.is_string(),"tree_provenance_contract_required");
            const auto& raw=contractBytes.get_ref<const std::string&>();
            Check(raw.size()<=ManifestCap&&Digest(raw)==ReportAudit::Hash(c.at("blake3")),"tree_provenance_contract_digest");
            const auto parsed=Parse(raw,ManifestCap);
            (void)BuildBenchmark::Validate(parsed,Text(c.at("path"),512));
            Check(Provenance::Equivalent(parsed,c.at("contract")),"tree_provenance_contract_binding");
            contract={{"kind","incremental"},{"path",c.at("path")},{"blake3",c.at("blake3")}};
        }
        else
        {
            Check(contractBytes.is_null(),"tree_provenance_unexpected_contract");
            if(report.contains("cleanPlan"))
            {
                const auto& p=report.at("cleanPlan");
                contract={{"kind","clean"},{"path",p.at("path")},{"blake3",p.at("blake3")}};
            }
        }
        return {{"reportFormat",report.at("format")},{"metricsScope",report.at("metricsScope")},
            {"workloadBlake3",WorkloadHash(report)},{"baseline",report.at("baseline")},
            {"candidate",report.at("candidate")},{"contract",std::move(contract)}};
    }
    Json Wrap(const Json& report,const Json& runner,const Json& host,const Json& contractBytes)
    {
        Provenance::ValidateHost(host);ReportAudit::Identity(runner);
        auto raw=report.dump();
        auto parsed=ReportAudit::ReadDocument(raw);
        auto binding=Binding(parsed,host,contractBytes);
        Json e={{"format","project-benchmark-tree-provenance-v1"},{"status",report.at("status")},
            {"exitCode",report.at("exitCode")},{"reportBytes",raw},{"reportBlake3",Digest(raw)},
            {"runnerImage",runner},{"host",host},{"binding",std::move(binding)},{"incrementalContractBytes",contractBytes},
            {"observation","runner_module_path_bytes_pinned_during_run_host_fields_matched_before_after"},
            {"executionAuthenticated",false},{"environmentVerified",false},{"approvalAuthority",false}};
        Check(e.dump().size()<=Cap,"tree_provenance_bound");return e;
    }
    struct Decoded
    {
        Json envelope,report;
        std::string digest;
        std::size_t bytes;
    };
    Decoded Decode(std::string_view raw)
    {
        auto e=Parse(raw,Cap);
        Check(e.is_object()&&e.contains("format")&&e.at("format")=="project-benchmark-tree-provenance-v1","tree_provenance_format");
        Keys(e,{"format","status","exitCode","reportBytes","reportBlake3","runnerImage","host","binding",
            "incrementalContractBytes","observation","executionAuthenticated","environmentVerified","approvalAuthority"});
        Check(e.at("observation")=="runner_module_path_bytes_pinned_during_run_host_fields_matched_before_after"&&
            e.at("executionAuthenticated")==false&&e.at("environmentVerified")==false&&e.at("approvalAuthority")==false,"tree_provenance_flags");
        ReportAudit::Identity(e.at("runnerImage"));Provenance::ValidateHost(e.at("host"));
        Check(e.at("reportBytes").is_string(),"tree_provenance_report_bytes");
        const auto& bytes=e.at("reportBytes").get_ref<const std::string&>();
        Check(bytes.size()<=ReportAudit::WireCap&&Digest(bytes)==ReportAudit::Hash(e.at("reportBlake3")),"tree_provenance_report_digest");
        auto report=ReportAudit::ReadDocument(bytes);
        Check(Provenance::Equivalent(Binding(report,e.at("host"),e.at("incrementalContractBytes")),e.at("binding"))&&
            e.at("status")==report.at("status")&&e.at("exitCode")==report.at("exitCode"),"tree_provenance_binding");
        return {std::move(e),std::move(report),Digest(raw),raw.size()};
    }
    Decoded Load(const Path& root,const std::string& path,const std::string& digest="")
    {
        Check(SafePath(path),"tree_provenance_path");
        auto raw=Read(root,path,Cap);
        if(!digest.empty())Check(Hex(digest)&&Digest(raw)==digest,"tree_provenance_source_changed");
        return Decode(raw);
    }
    Json Evidence(const Decoded& d)
    {
        return {{"envelopeBlake3",d.digest},{"bytes",d.bytes},{"reportBlake3",d.envelope.at("reportBlake3")},
            {"runnerImage",d.envelope.at("runnerImage")},{"host",d.envelope.at("host")},{"binding",d.envelope.at("binding")},
            {"environmentVerified",false},{"executionAuthenticated",false}};
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        auto d=Load(root,path);
        return {{"format","project-benchmark-tree-provenance-audit-v1"},{"status","validated"},{"exitCode",0},
            {"path",path},{"provenance",Evidence(d)},{"scope","internal_binding_consistency_only_not_execution_attestation"},{"approvalAuthority",false}};
    }
    bool Compatible(const Decoded& a,const Decoded& b,const std::string& runnerRule)
    {
        Check(runnerRule=="require_same"||runnerRule=="allow_different","tree_provenance_runner_rule");
        Check(Provenance::Equivalent(Workload(a.report),Workload(b.report)),"tree_report_incompatible");
        Check(Provenance::Equivalent(a.envelope.at("host"),b.envelope.at("host")),"tree_provenance_host_incompatible");
        const bool same=Provenance::Equivalent(a.envelope.at("runnerImage"),b.envelope.at("runnerImage"));
        Check(same||runnerRule=="allow_different","tree_provenance_runner_mismatch");
        return same;
    }
    Json Compare(const Decoded& a,const Decoded& b,const std::string& name,const std::string& direction,unsigned threshold,const std::string& runnerRule)
    {
        const bool same=Compatible(a,b,runnerRule);
        const auto m=TreeAudit::Metric(a.report,name),n=TreeAudit::Metric(b.report,name);
        const auto c=ReportAudit::CompareMeasurements(m,n,direction,threshold);
        const bool trigger=c.at("thresholdExceeded").get<bool>();
        return {{"format","project-benchmark-tree-provenance-comparison-v1"},{"status",trigger?"threshold_exceeded":"compared"},
            {"exitCode",trigger?8:0},{"prior",Evidence(a)},{"later",Evidence(b)},{"runnerRule",runnerRule},
            {"recordedRunnerImagesMatch",same},{"recordedHostFieldsMatch",true},
            {"metric",name},{"kind",m.kind},{"unit",m.unit},{"direction",direction},{"thresholdPercent",threshold},
            {"priorMedian",m.median},{"laterMedian",n.median},{"priorSamples",m.samples},{"laterSamples",n.samples},
            {"comparison",c},{"priorPairedWallRegression",a.report.at("summary").at("regressionDetected")},
            {"laterPairedWallRegression",b.report.at("summary").at("regressionDetected")},
            {"scope","candidate_arm_medians_not_statistical_significance"},{"environmentVerified",false},
            {"executionAuthenticated",false},{"environmentAcknowledged",true},{"approvalAuthority",false},{"baselineModified",false}};
    }
}
