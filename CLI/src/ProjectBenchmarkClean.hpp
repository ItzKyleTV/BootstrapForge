// PB04b.2: caller-prepared fresh flat trial directories. Never reset or delete.
namespace CleanBuild
{
    using namespace Protocol;
    struct Plan
    {
        std::string path,hash,raw;
        Json data;
        std::vector<std::wstring> args;
        std::array<std::vector<std::string>,2> dirs;
    };
    bool Leaf(std::string_view p){return SafePath(p)&&p.find('/')==p.npos&&p.size()<=128;}
    Plan Validate(std::string path,std::string raw,unsigned samples)
    {
        Check(Leaf(path),"clean_plan_path");
        auto data=Parse(raw,ManifestCap);
        Keys(data,{"format","mode","toolchain","arguments","inputs","artifacts","baselineTrials","candidateTrials"});
        Check(data.at("format")=="project-benchmark-clean-plan-v1"&&(data.at("mode")=="fresh_flat_exact_artifacts"||data.at("mode")=="fresh_flat_declared_artifacts"),"clean_plan_format");
        (void)Text(data.at("toolchain"),128);
        Plan p{std::move(path),Digest(raw),std::move(raw),std::move(data),{},{}};
        std::set<std::string> seen;
        for(auto key:{"inputs","artifacts"})
        {
            const auto& rows=p.data.at(key);
            Check(rows.is_array()&&!rows.empty()&&rows.size()<=8,"clean_evidence_bound");
            for(const auto& f:rows)
            {
                if(std::string_view(key)=="artifacts"&&f.is_object()&&f.contains("kind"))
                {
                    Keys(f,{"path","blake3","kind","section"});
                    Check(p.data.at("mode")=="fresh_flat_declared_artifacts"&&f.at("kind")=="coff_x64_code_section","clean_artifact_kind");
                    auto section=Text(f.at("section"),8);
                    Check(section==".text"||section.starts_with(".text$"),"clean_artifact_section");
                }
                else Keys(f,{"path","blake3"});
                auto name=Text(f.at("path"),128);
                Check(Leaf(name)&&seen.insert(Lower(name)).second&&Hex(Text(f.at("blake3"),64)),"clean_evidence_path");
            }
        }
        const auto& args=p.data.at("arguments");
        Check(args.is_array()&&!args.empty()&&args.size()<=32,"clean_arguments");
        for(const auto& a:args)p.args.push_back(Wide(Text(a,1024)));
        seen={Lower(p.path)};
        for(unsigned arm=0;arm<2;++arm)
        {
            const auto& dirs=p.data.at(arm?"candidateTrials":"baselineTrials");
            Check(dirs.is_array()&&dirs.size()==samples+1,"clean_trial_count");
            for(const auto& v:dirs)
            {
                auto name=Text(v,128);
                Check(Leaf(name)&&seen.insert(Lower(name)).second,"clean_trial_directory");
                p.dirs[arm].push_back(std::move(name));
            }
        }
        return p;
    }
    Json Workload(const Plan& p)
    {
        auto j=p.data;j.erase("baselineTrials");j.erase("candidateTrials");return j;
    }
    std::string WorkloadHash(const Plan& p){return Digest(nlohmann::json::parse(Workload(p).dump()).dump());}
    Plan Load(const Path& root,const std::string& path,const std::string& hash,unsigned samples)
    {
        Check(Leaf(path)&&Hex(hash),"clean_plan_path");
        auto p=Validate(path,Read(root,path,ManifestCap),samples);
        Check(p.hash==hash,"clean_plan_changed");return p;
    }
    void VerifyPlan(const Path& root,const Plan& p)
    {
        Check(Digest(Read(root,p.path,ManifestCap))==p.hash,"clean_plan_changed");
    }
    // Narrow, deliberately non-semantic oracle for ordinary x64 COFF objects:
    // one executable code section, no relocations in that section. Does not
    // establish symbol, debug, other section or linked-program equivalence.
    std::string CodeDigest(std::string_view raw,const std::string& name)
    {
        auto read=[&](std::size_t off,unsigned n)
        {
            Check(off<=raw.size()&&n<=raw.size()-off,"clean_coff_invalid");
            std::uint32_t v=0;for(unsigned i=0;i<n;++i)v|=static_cast<std::uint32_t>(static_cast<unsigned char>(raw[off+i]))<<(8*i);return v;
        };
        Check(raw.size()>=20&&read(0,2)==0x8664&&read(16,2)==0,"clean_coff_invalid");
        const auto sections=read(2,2);Check(sections>=1&&sections<=96&&20ULL+40ULL*sections<=raw.size(),"clean_coff_invalid");
        std::string hash;unsigned executable=0;
        for(unsigned i=0;i<sections;++i)
        {
            const auto off=20+40*i,flags=read(off+36,4);
            if(!(flags&0x20000000u))continue;
            ++executable;
            auto section=raw.substr(off,8);section=section.substr(0,section.find('\0'));
            const auto size=read(off+16,4),ptr=read(off+20,4);
            Check(section==name&&(flags&0x20u)&&read(off+32,2)==0&&!(flags&0x01000000u)&&
                size>0&&ptr>=20+40*sections&&ptr<=raw.size()&&size<=raw.size()-ptr,"clean_coff_invalid");
            hash=Digest(raw.substr(ptr,size));
        }
        Check(executable==1&&!hash.empty(),"clean_coff_invalid");return hash;
    }
    Json VerifyDirectory(const Path& dir,const Plan& p,bool after)
    {
        // Exact flat enumeration distinguishes absence from a refused file read.
        // Parent is held by WithPinnedInspectionWorkspace at the call site.
        std::map<std::string,Json> expected;Json observed=Json::object();
        for(auto key:{"inputs","artifacts"})
        {
            if(!after&&std::string_view(key)=="artifacts")continue;
            for(const auto& f:p.data.at(key))
                expected.emplace(f.at("path").get<std::string>(),f);
        }
        std::error_code ec;
        std::filesystem::directory_iterator it(dir,ec),end;
        Check(!ec,"clean_directory_unavailable");
        std::size_t remaining=ReferenceBytes;
        for(;it!=end;it.increment(ec))
        {
            Check(!ec,"clean_directory_unavailable");
            const auto name=Utf8(it->path().filename().wstring());
            auto found=expected.find(name);
            Check(found!=expected.end(),"clean_unexpected_entry");
            Check(remaining>0,"clean_evidence_bound");
            const auto raw=Read(dir,name,remaining);
            remaining-=raw.size();
            const auto full=Digest(raw);
            const auto selected=found->second.contains("kind")?CodeDigest(raw,found->second.at("section").get<std::string>()):full;
            Check(selected==found->second.at("blake3").get<std::string>(),"clean_evidence_changed");
            if(after)observed[name]={{"bytes",raw.size()},{"blake3",full},{"checkedBlake3",selected}};
            expected.erase(found);
        }
        Check(!ec&&expected.empty(),"clean_missing_entry");return observed;
    }
    void Preflight(const Path& root,const Plan& p)
    {
        VerifyPlan(root,p);
        for(const auto& arm:p.dirs)for(const auto& name:arm)
        {
            const auto dir=root/Path(name);
            Check(Gen::WithPinnedInspectionWorkspace(dir,[&](){VerifyDirectory(dir,p,false);return true;}),"clean_directory_unavailable");
        }
    }
}
