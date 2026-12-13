// PB04b.3: separate append-only tree history and explicit read-only policy.
namespace TreeHistory
{
    using namespace Protocol;
    using Baselines::History;
    constexpr std::string_view Admission="explicit_qualified_tree_unverified_environment_accepted";
    bool Rule(std::string_view r){return r=="require_same"||r=="allow_different";}
    void ValidateLink(const Json& j,const History& h)
    {
        for(const auto& e:h.entries)
        {
            Check(j.at("reportBlake3")!=e.record.at("reportBlake3"),"tree_history_duplicate_envelope");
            Check(j.at("provenance").at("reportBlake3")!=e.record.at("provenance").at("reportBlake3"),"tree_history_duplicate_report");
        }
        if(h.entries.empty())return;
        const auto& p=h.entries.back().record.at("provenance");
        const auto& n=j.at("provenance");
        Check(p.at("binding").at("workloadBlake3")==n.at("binding").at("workloadBlake3"),"tree_history_workload_mismatch");
        Check(Provenance::Equivalent(p.at("host"),n.at("host")),"tree_provenance_host_incompatible");
        Check(j.at("runnerRule")=="allow_different"||Provenance::Equivalent(p.at("runnerImage"),n.at("runnerImage")),
            "tree_provenance_runner_mismatch");
    }
    void ValidateRecord(const Json& j,unsigned revision,const History& h)
    {
        Check(j.is_object()&&j.contains("format")&&j.at("format")=="project-benchmark-tree-baseline-record-v1","tree_history_format");
        Keys(j,{"format","revision","predecessor","sourceReportPath","reportBlake3","reportBytes","provenance",
            "admissionRunner","runnerRule","policy","environmentVerified","executionAuthenticated","approvalAuthority"});
        Check(UInt(j.at("revision"),1,Baselines::RecordLimit)==revision&&j.at("predecessor")==h.Head(),"baseline_chain_mismatch");
        Check(SafePath(Text(j.at("sourceReportPath"),512)),"baseline_source_path");
        ReportAudit::Identity(j.at("admissionRunner"));
        Check(Rule(Text(j.at("runnerRule"),32))&&Text(j.at("policy"),128)==Admission&&j.at("environmentVerified")==false&&
            j.at("executionAuthenticated")==false&&j.at("approvalAuthority")==false,"tree_history_policy");
        Check(j.at("reportBytes").is_string(),"baseline_report_bytes");
        auto d=TreeProvenance::Decode(j.at("reportBytes").get_ref<const std::string&>());
        Check(d.digest==ReportAudit::Hash(j.at("reportBlake3")),"baseline_report_digest");
        Check(d.report.at("status")=="qualified","baseline_regression_refused");
        Check(Provenance::Equivalent(j.at("provenance"),TreeProvenance::Evidence(d)),"tree_history_binding");
        ValidateLink(j,h);
    }
    History ReadHistory(const Path& dir)
    {
        return Baselines::ReadRecords(dir,ValidateRecord);
    }
    Json List(const Path& root,const std::string& store)
    {
        return Baselines::WithStore(root,store,[](const Path& dir)
        {
            const auto h=ReadHistory(dir);Json records=Json::array();
            for(const auto& e:h.entries)
            {
                const auto& j=e.record;
                records.push_back({{"revision",j.at("revision")},{"recordBlake3",e.digest},{"predecessor",j.at("predecessor")},
                    {"reportBlake3",j.at("reportBlake3")},{"provenance",j.at("provenance")},{"admissionRunner",j.at("admissionRunner")},
                    {"runnerRule",j.at("runnerRule")}});
            }
            return Json{{"format","project-benchmark-tree-baseline-history-v1"},{"status","listed"},{"exitCode",0},
                {"head",h.Head()},{"recordCount",h.entries.size()},{"storedBytes",h.bytes},{"records",std::move(records)},
                {"environmentVerified",false},{"executionAuthenticated",false},{"approvalAuthority",false}};
        });
    }
    Json Promote(const Path& root,const std::string& store,const std::string& source,const std::string& expectedHead,
        const std::string& expectedReport,const std::string& runnerRule)
    {
        Check(SafePath(source)&&(expectedHead=="none"||Hex(expectedHead))&&Hex(expectedReport)&&Rule(runnerRule),"tree_history_options");
        Check(Lower(source).find(Lower(store)+"/")!=0,"baseline_source_in_store");
        const auto raw=Read(root,source,TreeProvenance::Cap);
        Check(Digest(raw)==expectedReport,"baseline_source_changed");
        const auto d=TreeProvenance::Decode(raw);
        Check(d.report.at("status")=="qualified","baseline_regression_refused");
        const auto evidence=TreeProvenance::Evidence(d),runner=Baselines::RunnerObservation();
        return Baselines::WithStore(root,store,[&](const Path& dir)
        {
            const auto h=ReadHistory(dir);
            Check(h.Head()==expectedHead,"baseline_stale_head");
            Check(h.entries.size()<Baselines::RecordLimit,"baseline_record_limit");
            const auto revision=static_cast<unsigned>(h.entries.size()+1);
            Json record={{"format","project-benchmark-tree-baseline-record-v1"},{"revision",revision},{"predecessor",expectedHead},
                {"sourceReportPath",source},{"reportBlake3",expectedReport},{"reportBytes",raw},{"provenance",evidence},
                {"admissionRunner",runner},{"runnerRule",runnerRule},{"policy",Admission},{"environmentVerified",false},
                {"executionAuthenticated",false},{"approvalAuthority",false}};
            ValidateLink(record,h);
            const auto encoded=record.dump(),digest=Digest(encoded);
            Check(encoded.size()<=Baselines::RecordCap&&encoded.size()<=Baselines::TotalCap-h.bytes,"baseline_storage_bound");
            // Validate the exact wire representation before publication.
            ValidateRecord(Parse(encoded,Baselines::RecordCap),revision,h);
            Json result={{"format","project-benchmark-tree-baseline-promotion-v1"},{"status","promoted"},{"exitCode",0},
                {"revision",revision},{"head",digest},{"predecessor",expectedHead},{"reportBlake3",expectedReport},
                {"provenance",evidence},{"admissionRunner",runner},{"runnerRule",runnerRule},
                {"environmentVerified",false},{"executionAuthenticated",false},{"approvalAuthority",false}};
            Baselines::Publish(dir,revision,encoded);
            return result;
        });
    }
    struct Policy
    {
        std::string head,workload,runnerRule;
        std::vector<BenchmarkPolicy::Rule> rules;
    };
    Policy LoadPolicy(std::string_view raw)
    {
        auto j=Parse(raw,BenchmarkPolicy::PolicyCap);
        Keys(j,{"format","baselineHead","workloadBlake3","runnerRule","combination","metrics"});
        Check(j.at("format")=="project-benchmark-tree-policy-v1"&&j.at("combination")=="any_required_metric","tree_policy_format");
        Policy p{ReportAudit::Hash(j.at("baselineHead")),ReportAudit::Hash(j.at("workloadBlake3")),Text(j.at("runnerRule"),32),{}};
        Check(Rule(p.runnerRule),"tree_provenance_runner_rule");
        const auto& metrics=j.at("metrics");
        Check(metrics.is_array()&&!metrics.empty()&&metrics.size()<=7,"policy_metric_bound");
        std::set<std::string> seen;
        for(const auto& m:metrics)
        {
            Keys(m,{"name","source","kind","unit","direction","thresholdPercent"});
            BenchmarkPolicy::Rule r{Text(m.at("name"),64),Text(m.at("source"),16),Text(m.at("kind"),16),
                Text(m.at("unit"),16),Text(m.at("direction"),16),static_cast<unsigned>(UInt(m.at("thresholdPercent"),1,100))};
            Check(r.source=="job_tree"&&(r.direction=="lower"||r.direction=="higher")&&seen.insert(r.name).second,"policy_metric_schema");
            const bool timing=r.name=="wallMilliseconds"||r.name=="cpuMilliseconds"||r.name=="rootObservedWallMilliseconds";
            const bool counter=std::find(TreeAudit::Counters.begin(),TreeAudit::Counters.end(),r.name)!=TreeAudit::Counters.end();
            Check(timing||counter,"report_metric_not_found");
            Check(timing?(r.kind=="number"&&r.unit=="ms"):(r.kind=="uint64"&&r.unit==(r.name=="observedProcessCount"?"count":"bytes")),
                "policy_metric_incompatible");
            p.rules.push_back(std::move(r));
        }
        return p;
    }
    Json Evaluate(const Path& root,const std::string& store,const std::string& later,const std::string& expectedLater,
        const std::string& policyPath,const std::string& expectedPolicy,const std::string& expectedHead)
    {
        Check(SafePath(later)&&SafePath(policyPath)&&Hex(expectedLater)&&Hex(expectedPolicy)&&Hex(expectedHead),"tree_policy_options");
        auto raw=Read(root,policyPath,BenchmarkPolicy::PolicyCap);
        Check(Digest(raw)==expectedPolicy,"policy_digest_changed");
        const auto policy=LoadPolicy(raw);Check(policy.head==expectedHead,"policy_head_mismatch");
        const auto next=TreeProvenance::Load(root,later,expectedLater);
        return Baselines::WithStore(root,store,[&](const Path& dir)
        {
            const auto h=ReadHistory(dir);
            Check(!h.entries.empty()&&h.Head()==expectedHead,"baseline_stale_head");
            const auto& record=h.entries.back().record;
            const auto prior=TreeProvenance::Decode(record.at("reportBytes").get_ref<const std::string&>());
            Check(policy.workload==TreeProvenance::WorkloadHash(prior.report),"tree_history_workload_mismatch");
            const bool same=TreeProvenance::Compatible(prior,next,policy.runnerRule);
            Json rows=Json::array();unsigned exceeded=0;
            for(const auto& r:policy.rules)
            {
                const auto m=TreeAudit::Metric(prior.report,r.name),n=TreeAudit::Metric(next.report,r.name);
                Check(m.kind==r.kind&&n.kind==r.kind&&m.unit==r.unit&&n.unit==r.unit,"policy_metric_incompatible");
                const auto c=ReportAudit::CompareMeasurements(m,n,r.direction,r.threshold);
                exceeded+=c.at("thresholdExceeded").get<bool>()?1:0;
                rows.push_back({{"name",r.name},{"source",r.source},{"kind",r.kind},{"unit",r.unit},{"direction",r.direction},
                    {"thresholdPercent",r.threshold},{"prior",BenchmarkPolicy::Stats(m)},{"later",BenchmarkPolicy::Stats(n)},
                    {"priorSamples",m.samples},{"laterSamples",n.samples},{"comparison",c}});
            }
            return Json{{"format","project-benchmark-tree-policy-result-v1"},{"status",exceeded?"threshold_exceeded":"compared"},
                {"exitCode",exceeded?8:0},{"policyPath",policyPath},{"policyBlake3",expectedPolicy},
                {"baselineRecordBlake3",h.Head()},{"baselineRevision",h.entries.size()},{"workloadBlake3",policy.workload},
                {"prior",TreeProvenance::Evidence(prior)},{"later",TreeProvenance::Evidence(next)},
                {"runnerRule",policy.runnerRule},{"recordedRunnerImagesMatch",same},{"recordedHostFieldsMatch",true},
                {"combination","any_required_metric"},{"metricCount",rows.size()},{"exceededMetricCount",exceeded},{"thresholdExceeded",exceeded!=0},
                {"priorPairedWallRegression",prior.report.at("summary").at("regressionDetected")},
                {"laterPairedWallRegression",next.report.at("summary").at("regressionDetected")},{"metrics",std::move(rows)},
                {"scope","candidate_arm_medians_and_descriptive_dispersion_not_statistical_significance"},
                {"environmentVerified",false},{"executionAuthenticated",false},{"environmentAcknowledged",true},{"approvalAuthority",false},{"baselineModified",false}};
        });
    }
}
