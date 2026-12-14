// PB04b: trusted incremental build contract, fixed expected artifacts.
// No implicit reset/clean, no shell launcher, no claim of dependency closure.
namespace BuildBenchmark
{
    using namespace Protocol;
    struct Contract
    {
        std::string path,hash,raw;
        Json data;
        std::vector<std::wstring> args;
    };
    std::vector<std::wstring> Validate(const Json& j,std::string_view path)
    {
        Keys(j,{"format","mode","toolchain","arguments","inputs","artifacts"});
        Check(j.at("format")=="project-benchmark-build-contract-v1"&&j.at("mode")=="incremental_fixed_artifacts","build_contract_format");
        (void)Text(j.at("toolchain"),128);
        std::set<std::string> seen{Lower(std::string(path))};
        for(auto key:{"inputs","artifacts"})
        {
            const auto& rows=j.at(key);
            Check(rows.is_array()&&!rows.empty()&&rows.size()<=8,"build_evidence_bound");
            for(const auto& f:rows)
            {
                Keys(f,{"path","blake3"});
                auto p=Text(f.at("path"),512);
                Check(SafePath(p)&&seen.insert(Lower(p)).second&&Hex(Text(f.at("blake3"),64)),"build_evidence_path");
            }
        }
        const auto& a=j.at("arguments");
        Check(a.is_array()&&!a.empty()&&a.size()<=32,"build_arguments");
        std::vector<std::wstring> args;
        for(const auto& v:a)args.push_back(Wide(Text(v,1024)));
        return args;
    }
    Contract Load(const Path& root,std::string path,const std::string& hash)
    {
        Check(SafePath(path)&&Hex(hash),"build_contract_path");
        auto raw=Read(root,path,ManifestCap);
        Check(Digest(raw)==hash,"build_contract_changed");
        auto j=Parse(raw,ManifestCap);auto args=Validate(j,path);
        return {std::move(path),hash,std::move(raw),std::move(j),std::move(args)};
    }
    void Verify(const Path& root,const Contract& c)
    {
        Check(Digest(Read(root,c.path,ManifestCap))==c.hash,"build_contract_changed");
        std::size_t remaining=ReferenceBytes;
        for(auto key:{"inputs","artifacts"})
            for(const auto& f:c.data.at(key))
            {
                Check(remaining>0,"build_evidence_bound");
                const auto raw=Read(root,f.at("path").get<std::string>(),remaining);
                remaining-=raw.size();
                Check(Digest(raw)==f.at("blake3").get<std::string>(),"build_evidence_changed");
            }
    }
}
