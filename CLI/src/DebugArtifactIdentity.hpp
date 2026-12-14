// WA21c: bounded PE CodeView / MSF7 PDB identity comparison.
// Identity equality is not a debugger or cache-provenance guarantee.
namespace DebugArtifactIdentity
{
    constexpr std::size_t Cap=64*1024*1024;
    struct Bytes
    {
        std::string_view s;
        std::string_view At(std::size_t p,std::size_t n) const
        {Check(p<=s.size()&&n<=s.size()-p,"debug_identity_bounds");return s.substr(p,n);}
        std::uint32_t U(std::size_t p,std::size_t n=4) const
        {
            Check(n==2||n==4,"debug_identity_width");
            const auto v=At(p,n);std::uint32_t out=0;
            for(std::size_t i=0;i<n;++i)out|=static_cast<std::uint32_t>(static_cast<unsigned char>(v[i]))<<(8*i);
            return out;
        }
    };
    std::string HexBytes(std::string_view bytes)
    {
        constexpr auto digits="0123456789abcdef";std::string out;
        for(unsigned char c:bytes){out+=digits[c>>4];out+=digits[c&15];}return out;
    }
    struct Identity{std::string guid;std::uint32_t age;};
    Identity Pe(std::string_view raw)
    {
        const Bytes b{raw};Check(b.At(0,2)=="MZ","debug_identity_pe");
        const std::size_t pe=b.U(60);Check(b.At(pe,4)==std::string_view("PE\0\0",4),"debug_identity_pe");
        const auto sections=b.U(pe+6,2),optSize=b.U(pe+20,2);const auto opt=pe+24;
        Check(sections>=1&&sections<=96,"debug_identity_pe");
        const auto magic=b.U(opt,2);Check(magic==0x10b||magic==0x20b,"debug_identity_pe");
        const std::size_t dirs=magic==0x20b?112:96;
        Check(optSize>=dirs+7*8&&b.U(opt+dirs-4)>=7,"debug_identity_pe");
        (void)b.At(opt,optSize);
        const auto rva=b.U(opt+dirs+6*8),size=b.U(opt+dirs+6*8+4);
        Check(rva&&size>=28&&size%28==0&&size<=28*64,"debug_identity_directory");
        const auto table=opt+optSize;std::size_t offset=0;unsigned matches=0;
        for(std::size_t i=0;i<sections;++i)
        {
            const auto s=table+i*40;(void)b.At(s,40);
            const auto va=b.U(s+12),len=b.U(s+16),ptr=b.U(s+20);
            if(rva>=va&&static_cast<std::uint64_t>(rva)-va+size<=len)
            {offset=static_cast<std::size_t>(ptr)+(rva-va);++matches;}
        }
        Check(matches==1,"debug_identity_directory");(void)b.At(offset,size);
        Identity out{};matches=0;
        for(std::size_t i=0;i<size;i+=28)
        {
            const auto p=offset+i;if(b.U(p+12)!=2)continue;
            const auto n=b.U(p+16),ptr=b.U(p+24);const auto data=b.At(ptr,n);
            Check(n>=25&&data.starts_with("RSDS")&&data.substr(24).find('\0')!=data.npos,"debug_identity_codeview");
            Check(++matches==1,"debug_identity_multiple_codeview");
            out={HexBytes(data.substr(4,16)),Bytes{data}.U(20)};
        }
        Check(matches==1&&out.age>0&&out.guid!=std::string(32,'0'),"debug_identity_codeview");return out;
    }
    Identity Pdb(std::string_view raw)
    {
        const Bytes b{raw};
        constexpr std::string_view magic("Microsoft C/C++ MSF 7.00\r\n\x1a""DS\0\0\0",32);
        Check(b.At(0,32)==magic,"debug_identity_msf");
        const std::size_t block=b.U(32),count=b.U(40),dirBytes=b.U(44),map=b.U(52);
        Check((block==512||block==1024||block==2048||block==4096)&&count>=4&&count<=Cap/block&&
            count*block==raw.size()&&dirBytes>=12&&dirBytes<=1024*1024&&map<count,"debug_identity_msf");
        const auto n=(dirBytes+block-1)/block;Check(n<=block/4,"debug_identity_msf_directory");
        std::set<std::size_t> seen{0,map};std::string dir;
        for(std::size_t i=0;i<n;++i)
        {
            const auto page=b.U(map*block+i*4);
            Check(page<count&&seen.insert(page).second,"debug_identity_msf_directory");
            dir+=b.At(page*block,std::min(block,dirBytes-dir.size()));
        }
        const Bytes d{dir};const std::size_t streams=d.U(0);
        Check(streams>=2&&streams<=4096,"debug_identity_msf_streams");
        (void)d.At(4,streams*4);std::size_t pos=4+streams*4;
        std::string info;
        for(std::size_t i=0;i<streams;++i)
        {
            const auto len=d.U(4+i*4);if(len==0xffffffffu)continue;
            Check(len<=raw.size(),"debug_identity_msf_streams");
            const auto pages=(static_cast<std::size_t>(len)+block-1)/block;
            (void)d.At(pos,pages*4);
            for(std::size_t j=0;j<pages;++j)
            {
                const auto page=d.U(pos+j*4);
                Check(page<count&&seen.insert(page).second,"debug_identity_msf_streams");
                if(i==1&&info.size()<28)info+=b.At(page*block,std::min({block,static_cast<std::size_t>(len)-info.size(),28-info.size()}));
            }
            pos+=pages*4;
        }
        Check(pos==dir.size()&&info.size()==28,"debug_identity_pdb_info");
        const Bytes p{info};Check(p.U(0)==20000404&&p.U(8)>0,"debug_identity_pdb_info");
        Identity out{HexBytes(p.At(12,16)),p.U(8)};
        Check(out.guid!=std::string(32,'0'),"debug_identity_pdb_info");return out;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"debug_identity_manifest");
        const auto m=Parse(raw);Keys(m,{"format","workspace","image","pdb"});
        Check(m.at("format")=="debug-artifact-identity-selection-v1"&&m.at("workspace")==Key(root),"debug_identity_scope");
        const auto exe=ChangeCoordination::DecodeRef(m.at("image")),pdb=ChangeCoordination::DecodeRef(m.at("pdb"));
        const auto ext=Lower(Path(exe.path).extension().string());
        Check((ext==".exe"||ext==".dll")&&Lower(Path(pdb.path).extension().string())==".pdb","debug_identity_extension");
        const auto read=[&](const auto& r){
            std::string bytes,why;Check(Gen::ReadPinnedEditSource(root,Path(r.path),Cap,bytes,why),"debug_identity_unavailable");
            Check(Hash(bytes)==r.digest,"debug_identity_reference_changed");return bytes;
        };
        const auto a=Pe(read(exe)),b=Pdb(read(pdb));
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"debug_identity_manifest_changed");
        const auto aa=Pe(read(exe)),bb=Pdb(read(pdb));
        Check(a.guid==aa.guid&&a.age==aa.age&&b.guid==bb.guid&&b.age==bb.age,"debug_identity_endpoint_changed");
        const bool match=a.guid==b.guid&&a.age==b.age;
        return {{"format","debug-artifact-identity-result-v1"},{"status",match?"identity_matched":"identity_mismatch"},{"exitCode",0},
            {"manifestBlake3",digest},{"image",ChangeCoordination::RefJson(exe)},{"pdb",ChangeCoordination::RefJson(pdb)},
            {"imageIdentity",{{"guidBytes",a.guid},{"age",a.age}}},{"pdbIdentity",{{"guidBytes",b.guid},{"age",b.age}}},
            {"freshEndpointChecks",2},{"debuggerCompatibilityVerified",false},{"cacheReuseAuthorized",false},{"workspaceChanged",false}};
    }
}
