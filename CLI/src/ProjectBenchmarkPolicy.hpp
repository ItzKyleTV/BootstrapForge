// PB-03b: explicitly selected, read-only historical regression policy.
namespace BenchmarkPolicy
{
    using namespace Protocol;
    constexpr std::size_t PolicyCap=32768,MetricCap=20;
    struct Rule
    {
        std::string name,source,kind,unit,direction;
        unsigned threshold;
    };
    struct Policy
    {
        std::string caseId,caseHash,head,runnerRule;
        std::vector<Rule> rules;
    };
    Policy Load(std::string_view raw)
    {
        const auto j=Parse(raw,PolicyCap);
        Keys(j,{"format","caseId","caseBlake3","baselineHead","runnerRule","combination","metrics"});
        Check(j.at("format")=="project-benchmark-policy-v1"&&j.at("combination")=="any_required_metric","policy_format");
        Policy p{Text(j.at("caseId"),64),ReportAudit::Hash(j.at("caseBlake3")),ReportAudit::Hash(j.at("baselineHead")),Text(j.at("runnerRule"),32),{}};
        Check(Id(p.caseId)&&(p.runnerRule=="require_same"||p.runnerRule=="allow_different"),"policy_options");
        const auto& metrics=j.at("metrics");
        Check(metrics.is_array()&&!metrics.empty()&&metrics.size()<=MetricCap,"policy_metric_bound");
        std::set<std::pair<std::string,std::string>> seen;
        for(const auto& m:metrics)
        {
            Keys(m,{"name","source","kind","unit","direction","thresholdPercent"});
            Rule r{Text(m.at("name"),64),Text(m.at("source"),16),Text(m.at("kind"),16),Text(m.at("unit"),16),
                Text(m.at("direction"),16),static_cast<unsigned>(UInt(m.at("thresholdPercent"),1,100))};
            Check(Id(r.name)&&(r.source=="process"||r.source=="declared")&&(r.kind=="uint64"||r.kind=="number")&&
                (r.direction=="lower"||r.direction=="higher")&&seen.emplace(r.source,r.name).second,"policy_metric_schema");
            Check((r.unit=="bytes"||r.unit=="count"||r.unit=="ns"||r.unit=="us"||r.unit=="ms"||r.unit=="s")&&
                ((r.unit!="bytes"&&r.unit!="count")||r.kind=="uint64"),"policy_metric_schema");
            p.rules.push_back(std::move(r));
        }
        return p;
    }
    template<class T> Json Describe(const Json& raw)
    {
        std::vector<T> values;values.reserve(raw.size());
        for(const auto& v:raw)values.push_back(v.get<T>());
        std::sort(values.begin(),values.end());
        const auto median=values[values.size()/2];
        std::vector<T> deviations;deviations.reserve(values.size());
        for(const auto v:values)deviations.push_back(v>=median?v-median:median-v);
        return {{"sampleCount",values.size()},{"min",values.front()},{"max",values.back()},{"median",median},
            {"medianAbsoluteDeviation",ReportAudit::Middle(std::move(deviations))}};
    }
    Json Stats(const ReportAudit::Measurement& m)
    {
        return m.kind=="uint64"?Describe<std::uint64_t>(m.samples):Describe<double>(m.samples);
    }
    Json Evaluate(const Path& root,const std::string& store,const std::string& later,const std::string& expectedLater,
        const std::string& policyPath,const std::string& expectedPolicy,const std::string& expectedHead)
    {
        Check(SafePath(later)&&SafePath(policyPath)&&Hex(expectedLater)&&Hex(expectedPolicy)&&Hex(expectedHead),"policy_options");
        const auto rawPolicy=Read(root,policyPath,PolicyCap);
        Check(Digest(rawPolicy)==expectedPolicy,"policy_digest_changed");
        const auto policy=Load(rawPolicy);
        Check(policy.head==expectedHead,"policy_head_mismatch");
        const auto rawLater=Read(root,later,Provenance::EnvelopeCap);
        Check(Digest(rawLater)==expectedLater,"policy_later_digest_changed");
        const auto next=Provenance::Decode(rawLater);
        return Baselines::WithStore(root,store,[&](const Path& dir)
        {
            const auto h=Baselines::ReadHistory(dir);
            Check(!h.entries.empty()&&h.Head()==expectedHead,"baseline_stale_head");
            const auto& record=h.entries.back().record;
            Check(record.contains("provenance"),"policy_provenance_required");
            const auto& selection=record.at("selection");
            Check(selection.at("caseId")==policy.caseId&&selection.at("caseBlake3")==policy.caseHash,"policy_case_mismatch");
            const auto prior=Provenance::Decode(record.at("reportBytes").get_ref<const std::string&>());
            Check(Provenance::Equivalent(prior.envelope.at("host"),next.envelope.at("host")),"baseline_provenance_incompatible");
            const bool sameRunner=Provenance::Equivalent(prior.envelope.at("runnerImage"),next.envelope.at("runnerImage"));
            Check(sameRunner||policy.runnerRule=="allow_different","policy_runner_mismatch");
            const ReportAudit::Document a(store+"/"+Baselines::Leaf(static_cast<unsigned>(h.entries.size())),prior.reportBytes,nullptr);
            const ReportAudit::Document b(later,next.reportBytes,nullptr);
            const auto av=ReportAudit::Validate(a.data),bv=ReportAudit::Validate(b.data);
            const auto& x=ReportAudit::Select(av,policy.caseId);const auto& y=ReportAudit::Select(bv,policy.caseId);
            ReportAudit::RequireCompatible(x,y);
            Json rows=Json::array();unsigned exceeded=0;
            for(const auto& r:policy.rules)
            {
                const bool process=r.source=="process";
                const auto m=ReportAudit::CandidateMetric(x,r.name,process),n=ReportAudit::CandidateMetric(y,r.name,process);
                Check(m.kind==r.kind&&n.kind==r.kind&&m.unit==r.unit&&n.unit==r.unit,"policy_metric_incompatible");
                const auto comparison=ReportAudit::CompareMeasurements(m,n,r.direction,r.threshold);
                const bool trigger=comparison.at("thresholdExceeded").get<bool>();
                exceeded+=trigger?1:0;
                Json row={{"name",r.name},{"source",r.source},{"kind",r.kind},{"unit",r.unit},{"direction",r.direction},
                    {"thresholdPercent",r.threshold},{"prior",Stats(m)},{"later",Stats(n)},
                    {"priorSamples",m.samples},{"laterSamples",n.samples},{"comparison",comparison}};
                rows.push_back(std::move(row));
            }
            // No partial successful report on refusal; no baseline mutation.
            return Json{{"format","project-benchmark-policy-result-v1"},{"status",exceeded?"threshold_exceeded":"compared"},
                {"exitCode",exceeded?8:0},{"policyPath",policyPath},{"policyBlake3",expectedPolicy},
                {"baselineRecordBlake3",h.Head()},{"baselineRevision",h.entries.size()},{"caseId",policy.caseId},{"caseBlake3",policy.caseHash},
                {"priorEnvelopeBlake3",record.at("reportBlake3")},{"laterEnvelopeBlake3",expectedLater},
                {"priorReportBlake3",a.digest},{"laterReportBlake3",b.digest},{"priorCandidate",x.at("candidate")},{"laterCandidate",y.at("candidate")},
                {"runnerRule",policy.runnerRule},{"recordedRunnerImagesMatch",sameRunner},{"recordedHostFieldsMatch",true},
                {"priorRunner",prior.envelope.at("runnerImage")},{"laterRunner",next.envelope.at("runnerImage")},
                {"recordedHost",prior.envelope.at("host")},{"combination","any_required_metric"},
                {"metricCount",rows.size()},{"exceededMetricCount",exceeded},{"thresholdExceeded",exceeded!=0},
                {"priorPairedWallRegression",x.at("summary").at("regressionDetected")},{"laterPairedWallRegression",y.at("summary").at("regressionDetected")},
                {"metrics",std::move(rows)},{"scope","candidate_arm_medians_and_descriptive_dispersion_not_statistical_significance"},
                {"environmentVerified",false},{"executionAuthenticated",false},{"environmentAcknowledged",true},{"approvalAuthority",false},{"baselineModified",false}};
        });
    }
}
