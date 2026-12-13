// PB-02a: bounded, versioned workload and declared metric contract.
// Included inside ProjectBenchmarkMain.cpp's private namespace after core helpers.
namespace Protocol
{
    namespace Gen=BootstrapForge::Infrastructure::Generation;
    constexpr std::size_t ManifestCap=64*1024,ResultCap=64*1024;
    constexpr std::size_t ReferenceCap=8,ReferenceBytes=16*1024*1024;
    constexpr std::size_t CaseCap=32,MetricCap=16,ParameterCap=16;
    using Object=Json;
    std::string Read(const Path& root,const std::string& path,std::size_t cap)
    {
        std::string raw,detail;
        Check(Gen::ReadPinnedEditSource(root,Path(path),cap,raw,detail),"workload_evidence_unavailable");
        return raw;
    }
    Json Parse(std::string_view raw,std::size_t cap)
    {
        Check(!raw.empty()&&raw.size()<=cap&&!raw.starts_with("\xef\xbb\xbf")&&
            raw.find('\0')==raw.npos,"protocol_wire_bound");
        std::vector<std::set<std::string>> keys;
        std::size_t events=0;
        try
        {
            return Json::parse(raw,[&](int depth,Json::parse_event_t event,Json& value)
            {
                Check(depth<=8&&++events<=12000,"protocol_parse_bound");
                if(event==Json::parse_event_t::object_start)keys.emplace_back();
                else if(event==Json::parse_event_t::object_end)keys.pop_back();
                else if(event==Json::parse_event_t::key)
                    Check(!keys.empty()&&keys.back().insert(value.get<std::string>()).second,"protocol_duplicate_key");
                return true;
            });
        }
        catch(const Json::exception&){throw Refusal{"protocol_invalid_json"};}
    }
    void Keys(const Json& j,std::initializer_list<std::string_view> keys)
    {
        Check(j.is_object()&&j.size()==keys.size(),"protocol_object_shape");
        for(const auto& f:j.items())
            Check(std::find(keys.begin(),keys.end(),f.key())!=keys.end(),"protocol_unknown_key");
    }
    std::string Text(const Json& j,std::size_t maximum)
    {
        Check(j.is_string(),"protocol_string_required");
        auto s=j.get<std::string>();
        Check(!s.empty()&&s.size()<=maximum&&std::none_of(s.begin(),s.end(),[](unsigned char c){return c<32||c==127;}),"protocol_text_bound");
        return s;
    }
    std::uint64_t UInt(const Json& j,std::uint64_t min,std::uint64_t max)
    {
        Check(j.is_number_unsigned(),"protocol_unsigned_required");
        const auto n=j.get<std::uint64_t>();
        Check(n>=min&&n<=max,"protocol_number_bound");return n;
    }
    bool Id(std::string_view s)
    {
        return !s.empty()&&s.size()<=64&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==s.npos;
    }
    bool Hex(std::string_view s)
    {
        return s.size()==64&&s.find_first_not_of("0123456789abcdef")==s.npos&&s.find_first_not_of('0')!=s.npos;
    }
    std::string Lower(std::string s)
    {
        for(auto& c:s)if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
        return s;
    }
    bool SafePath(std::string_view path)
    {
        if(path.empty()||path.size()>512||path.front()=='/'||path.back()=='/'||
            path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /")!=path.npos)return false;
        for(std::size_t i=0;i<path.size();)
        {
            const auto end=path.find('/',i);
            const auto part=path.substr(i,end==path.npos?path.size()-i:end-i);
            const auto key=Lower(std::string(part)),stem=key.substr(0,key.find('.'));
            if(part.empty()||part.front()==' '||part.back()==' '||part.back()=='.'||
                key==".git"||key==".bootstrapforge"||stem=="con"||stem=="prn"||stem=="aux"||stem=="nul"||
                (stem.size()==4&&(stem.starts_with("com")||stem.starts_with("lpt"))&&stem[3]>='0'&&stem[3]<='9'))return false;
            if(end==path.npos)break;
            i=end+1;
        }
        return true;
    }
    std::wstring Wide(std::string_view s)
    {
        if(s.empty())return {};
        const auto n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),static_cast<int>(s.size()),nullptr,0);
        Check(n>0&&n<=1024,"protocol_argument_bound");
        std::wstring result(static_cast<std::size_t>(n),L'\0');
        Check(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),static_cast<int>(s.size()),result.data(),n)==n,"invalid_unicode");
        return result;
    }
    struct Metric
    {
        std::string name,unit,kind;
    };
    struct Workload
    {
        std::string manifestPath,manifestHash,caseId,caseHash,oracle,toolchain;
        std::wstring configuration,label;
        unsigned samples=0,timeout=0,regression=0;
        std::vector<std::wstring> args;
        std::vector<Metric> metrics;
        Json parameters,references,metricSchema,identity;
    };
    std::string Parameter(const Json& value)
    {
        if(value.is_number_unsigned())return std::to_string(UInt(value,0,1000000000));
        if(value.is_boolean())return value.get<bool>()?"true":"false";
        return Text(value,1024);
    }
    std::vector<std::wstring> Expand(const Json& argumentTemplate,const Json& params)
    {
        Check(argumentTemplate.is_array()&&argumentTemplate.size()<=32&&params.is_object()&&params.size()<=ParameterCap,"protocol_argument_shape");
        std::set<std::string> used;
        std::vector<std::wstring> out;
        for(const auto& arg:argumentTemplate)
        {
            if(arg.is_string())out.push_back(Wide(Text(arg,1024)));
            else
            {
                Keys(arg,{"parameter"});auto id=Text(arg.at("parameter"),64);
                Check(Id(id)&&params.contains(id),"protocol_parameter_missing");
                used.insert(id);out.push_back(Wide(Parameter(params.at(id))));
            }
        }
        Check(used.size()==params.size(),"protocol_unused_parameter");
        for(const auto& p:params.items())Check(Id(p.key()),"protocol_parameter_id");
        return out;
    }
    std::vector<Metric> Schema(const Json& j)
    {
        Check(j.is_object()&&!j.empty()&&j.size()<=MetricCap,"protocol_metric_schema_bound");
        std::vector<Metric> result;
        for(const auto& item:j.items())
        {
            Check(Id(item.key()),"protocol_metric_id");
            Keys(item.value(),{"kind","unit"});
            auto kind=Text(item.value().at("kind"),16),unit=Text(item.value().at("unit"),16);
            Check((kind=="uint64"||kind=="number")&&(unit=="bytes"||unit=="count"||unit=="ns"||unit=="us"||unit=="ms"||unit=="s"),"protocol_metric_type");
            Check((unit!="bytes"&&unit!="count")||kind=="uint64","protocol_counter_type");
            result.push_back({item.key(),unit,kind});
        }
        std::sort(result.begin(),result.end(),[](const Metric& a,const Metric& b){return a.name<b.name;});
        return result;
    }
    Json References(const Json& j,std::string_view manifest)
    {
        Check(j.is_array()&&!j.empty()&&j.size()<=ReferenceCap,"protocol_reference_bound");
        std::set<std::string> names;
        bool workload=false,toolchain=false;
        for(const auto& v:j)
        {
            Keys(v,{"path","blake3","role"});
            const auto p=Text(v.at("path"),512),hash=Text(v.at("blake3"),64),role=Text(v.at("role"),16);
            Check(SafePath(p)&&Hex(hash)&&Lower(p)!=Lower(std::string(manifest))&&names.insert(Lower(p)).second,"protocol_reference_shape");
            Check(role=="workload"||role=="input"||role=="toolchain","protocol_reference_role");
            workload|=role=="workload";toolchain|=role=="toolchain";
        }
        Check(workload&&toolchain,"protocol_reference_roles_required");
        return j;
    }
    void VerifyEvidence(const Path& root,const Workload& w)
    {
        Check(Digest(Read(root,w.manifestPath,ManifestCap))==w.manifestHash,"workload_manifest_changed");
        std::size_t total=0;
        for(const auto& r:w.references)
        {
            const auto path=r.at("path").get<std::string>();
            Check(total<ReferenceBytes,"protocol_reference_bytes_bound");
            const auto bytes=Read(root,path,ReferenceBytes-total);
            total+=bytes.size();
            Check(Digest(bytes)==r.at("blake3").get<std::string>(),"workload_reference_changed");
        }
    }
    Workload Load(const Path& root,std::string path,std::string selected)
    {
        Check(SafePath(path)&&Id(selected),"protocol_manifest_selector");
        const auto raw=Read(root,path,ManifestCap);
        const auto doc=Parse(raw,ManifestCap);
        Keys(doc,{"format","configuration","toolchain","references","argumentTemplate","metrics","cases"});
        Check(Text(doc.at("format"),64)=="project-benchmark-catalog-v1","protocol_manifest_format");
        const auto config=Text(doc.at("configuration"),16);
        Check(config=="Debug"||config=="Release","protocol_configuration");
        Workload common;
        common.manifestPath=std::move(path);common.manifestHash=Digest(raw);common.configuration=Wide(config);
        common.toolchain=Text(doc.at("toolchain"),128);
        common.references=References(doc.at("references"),common.manifestPath);
        common.metrics=Schema(doc.at("metrics"));common.metricSchema=doc.at("metrics");
        const auto& cases=doc.at("cases");
        Check(cases.is_array()&&!cases.empty()&&cases.size()<=CaseCap,"protocol_case_bound");
        std::set<std::string> ids;std::optional<Workload> result;
        for(const auto& c:cases)
        {
            Keys(c,{"id","label","parameters","expectedCorrectness","samples","timeoutMilliseconds","regressionPercent"});
            auto w=common;w.caseId=Text(c.at("id"),64);
            Check(Id(w.caseId)&&ids.insert(w.caseId).second,"protocol_case_id");
            w.label=Wide(Text(c.at("label"),128));w.oracle=Text(c.at("expectedCorrectness"),4096);
            w.parameters=c.at("parameters");w.args=Expand(doc.at("argumentTemplate"),w.parameters);
            w.samples=static_cast<unsigned>(UInt(c.at("samples"),3,21));
            w.timeout=static_cast<unsigned>(UInt(c.at("timeoutMilliseconds"),100,120000));
            w.regression=static_cast<unsigned>(UInt(c.at("regressionPercent"),1,100));
            Check(w.samples%2==1&&static_cast<std::uint64_t>(w.timeout)*(2*w.samples+2)<=600000,"protocol_experiment_budget");
            if(w.caseId==selected)
            {
                Json args=Json::array();for(const auto& arg:w.args)args.push_back(Utf8(arg));
                // Fingerprint the exact selected contract, not other unselected cases.
                w.identity={{"configuration",config},{"toolchain",w.toolchain},{"references",w.references},
                    {"case",c},{"arguments",args},{"metrics",w.metricSchema}};
                w.caseHash=Digest(nlohmann::json::parse(w.identity.dump()).dump());result=std::move(w);
            }
        }
        Check(result.has_value(),"protocol_case_not_found");
        VerifyEvidence(root,*result);return std::move(*result);
    }
    Json Result(std::string_view raw,const Workload& w)
    {
        const auto doc=Parse(raw,ResultCap);
        Keys(doc,{"format","correctness","metrics"});
        Check(Text(doc.at("format"),64)=="project-benchmark-result-v1","protocol_result_format");
        Check(Text(doc.at("correctness"),4096)==w.oracle,"correctness_oracle_mismatch");
        const auto& metrics=doc.at("metrics");
        Check(metrics.is_object()&&metrics.size()==w.metrics.size(),"protocol_metric_shape");
        Json result=Json::object();
        for(const auto& m:w.metrics)
        {
            Check(metrics.contains(m.name),"protocol_metric_missing");
            const auto& v=metrics.at(m.name);
            if(m.kind=="uint64")result[m.name]=UInt(v,0,UINT64_MAX);
            else
            {
                Check(v.is_number(),"protocol_metric_number");
                const auto x=v.get<double>();
                Check(std::isfinite(x)&&x>=0&&x<=1e15,"protocol_metric_number");
                result[m.name]=x;
            }
        }
        return result;
    }
}
