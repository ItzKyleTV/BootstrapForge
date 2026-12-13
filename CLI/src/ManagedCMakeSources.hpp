// ABA-03a: explicit, exclusively managed, canonical source fragment.
// Never rewrites arbitrary CMakeLists.txt or executes CMake.
namespace ManagedCMake
{
    using namespace CaptureTransaction;
    using List=std::map<std::string,std::string>; // folded key -> exact spelling
    bool Name(std::string_view s)
    {
        return !s.empty()&&s.size()<=128&&s.front()!='-'&&s.front()!='.'&&
            s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==s.npos;
    }
    bool PlainPath(std::string_view s){return SafePath(s)&&s.find(' ')==s.npos;}
    bool Cxx(std::string_view p)
    {
        const auto e=Path(p).extension().string();return e==".cpp"||e==".cc"||e==".cxx";
    }
    void Insert(List& list,const std::string& s)
    {
        Check(PlainPath(s)&&Cxx(s)&&list.size()<128&&list.emplace(Lower(s),s).second,"managed_source_identity");
    }
    std::string Render(const std::string& target,const List& files,const std::string& nl)
    {
        std::string result="# BootstrapForge managed sources v1"+nl+"target_sources("+target+" PRIVATE"+nl;
        for(const auto& [key,path]:files)result+="    "+path+nl;
        return result+")"+nl;
    }
    List Decode(const std::string& raw,const std::string& target,const std::string& sourceRoot,std::string& nl)
    {
        nl=raw.find('\r')==raw.npos?"\n":"\r\n";
        List old;const auto head="# BootstrapForge managed sources v1"+nl+"target_sources("+target+" PRIVATE"+nl;
        Check(raw.starts_with(head)&&raw.ends_with(")"+nl),"managed_fragment_shape");
        auto pos=head.size();
        while(pos<raw.size()-1-nl.size())
        {
            const auto end=raw.find(nl,pos);Check(end!=raw.npos,"managed_fragment_shape");
            const auto row=raw.substr(pos,end-pos);Check(row.starts_with("    "),"managed_fragment_shape");
            const auto path=row.substr(4);Check(path.starts_with(sourceRoot+"/"),"managed_source_scope");
            Insert(old,path);pos=end+nl.size();
        }
        Check(!old.empty()&&raw==Render(target,old,nl),"managed_fragment_noncanonical");
        return old;
    }
    struct Inventory{List files;std::map<std::string,std::string> hashes;};
    Inventory Scan(const Path& root,const std::string& prefix,const std::string& sourceRoot)
    {
        Inventory out;Reader reader{root};std::vector<std::string> pending{sourceRoot};
        std::set<std::string> seen;std::size_t entries=0;
        while(!pending.empty())
        {
            const auto rel=std::move(pending.back());pending.pop_back();
            Check(seen.size()<128&&seen.insert(Lower(rel)).second,"managed_directory_bound");
            const auto dir=root/Path(prefix+rel);
            Check(Gen::WithPinnedInspectionWorkspace(dir,[&]{
                std::error_code ec;std::filesystem::directory_iterator it(dir,ec),end;
                Check(!ec,"managed_directory_unavailable");
                for(;it!=end;it.increment(ec))
                {
                    Check(!ec&&++entries<=2048,"managed_entry_bound");
                    const auto path=rel+"/"+it->path().filename().string();
                    const auto attrs=GetFileAttributesW(it->path().c_str());
                    Check(PlainPath(path)&&attrs!=INVALID_FILE_ATTRIBUTES&&!(attrs&FILE_ATTRIBUTE_REPARSE_POINT),"managed_entry_unsupported");
                    if(attrs&FILE_ATTRIBUTE_DIRECTORY){pending.push_back(path);continue;}
                    Check(Lower(it->path().filename().string())!="cmakelists.txt","managed_nested_project");
                    if(Cxx(path))Insert(out.files,path);
                    else
                    {
                        const auto ext=Lower(Path(path).extension().string());
                        Check(!Source(path)&&ext!=".ixx"&&ext!=".cppm"&&ext!=".c++"&&ext!=".mm"&&ext!=".m","managed_source_unsupported");
                    }
                }
                Check(!ec,"managed_directory_unavailable");return true;
            }),"managed_directory_unavailable");
        }
        Check(!out.files.empty(),"managed_empty_inventory");
        for(const auto& [key,path]:out.files)out.hashes.emplace(path,Hash(reader.Read(prefix+path,ReportCap)));
        return out;
    }
    void BindTarget(const Path& root,const Json& model,const Json& reply,const std::string& build,
        const std::string& config,const std::string& target,const std::string& replyPath,
        const std::string& sourceDir,const std::string& fragment,const List& old,const Json* preserved=nullptr,const std::string& sourceRoot={})
    {
        Check(model.at("kind")=="codemodel"&&model.at("version").at("major")==2&&
            Key(Path(Text(model.at("paths").at("source"))))==Key(root)&&
            Key(Path(Text(model.at("paths").at("build"))))==Key(root/Path(build)),"managed_codemodel");
        unsigned matches=0;std::string id;
        for(const auto& c:model.at("configurations"))if(c.at("name")==config)
            for(const auto& t:c.at("targets"))if(t.at("name")==target)
            {++matches;Check(ReplyLeaf(t.at("jsonFile"))==Path(replyPath).filename().string(),"managed_target");id=Text(t.at("id"),512);}
        Check(matches==1&&reply.at("name")==target&&reply.at("id")==id&&reply.at("paths").at("source")==sourceDir&&
            (reply.at("type")=="EXECUTABLE"||reply.at("type")=="STATIC_LIBRARY"||reply.at("type")=="SHARED_LIBRARY"||reply.at("type")=="OBJECT_LIBRARY"),"managed_target");
        const auto& groups=reply.at("compileGroups");const auto& sources=reply.at("sources");const auto& graph=reply.at("backtraceGraph");
        const auto& nodes=graph.at("nodes");const auto& files=graph.at("files");const auto& commands=graph.at("commands");
        Check(groups.is_array()&&groups.size()<=128&&sources.is_array()&&sources.size()<=1024&&
            nodes.is_array()&&nodes.size()<=4096&&files.is_array()&&files.size()<=1024&&commands.is_array()&&commands.size()<=1024,"managed_target_bound");
        const auto prefix=sourceDir=="."?std::string():sourceDir+"/";List actual;
        std::map<std::string,Json> outside;
        Reader evidence{root};
        if(preserved)
        {
            Check(preserved->is_array()&&preserved->size()<=16&&!sourceRoot.empty(),"mixed_membership_bound");
            for(const auto& row:*preserved)
            {
                Keys(row,{"source","owner","generated"});
                const auto path=Text(row.at("source").at("path"),512),owner=Text(row.at("owner").at("path"),512);
                Check(row.at("generated").is_boolean()&&PlainPath(path)&&Cxx(path)&&
                    !Lower(path).starts_with(Lower(prefix+sourceRoot)+"/")&&
                    Lower(owner)!=Lower(fragment)&&
                    (owner==prefix+"CMakeLists.txt"||owner=="CMakeLists.txt")&&
                    row.at("generated").get<bool>()==Lower(path).starts_with(Lower(build)+"/")&&
                    outside.emplace(Lower(path),row).second,"mixed_membership_identity");
                (void)Pinned(evidence,row.at("source"));(void)Pinned(evidence,row.at("owner"));
            }
        }
        for(const auto& s:sources)
        {
            const auto path=Text(s.at("path"),512);
            if(!s.contains("compileGroupIndex"))
            {
                Check(!Source(path),"managed_uncompiled_source");continue;
            }
            const auto i=UInt(s.at("compileGroupIndex"),0,127);
            Check(i<groups.size()&&groups.at(i).at("language")=="CXX","managed_compile_scope");
            const auto n=UInt(s.at("backtrace"),0,4095);Check(n<nodes.size(),"managed_backtrace");
            const auto& node=nodes.at(n);const auto fi=UInt(node.at("file"),0,1023),ci=UInt(node.at("command"),0,1023);
            Check(fi<files.size()&&ci<commands.size(),"managed_backtrace");
            if(preserved&&outside.contains(Lower(path)))
            {
                const auto& row=outside.at(Lower(path));
                Check(row.at("source").at("path")==path&&row.at("owner").at("path")==files.at(fi)&&
                    row.at("generated")==s.value("isGenerated",false)&&
                    (commands.at(ci)=="target_sources"||commands.at(ci)=="add_executable"||commands.at(ci)=="add_library")&&
                    UInt(node.at("line"),1,1000000)>0,"mixed_membership_backtrace");
                outside.erase(Lower(path));continue;
            }
            Check((!s.contains("isGenerated")||s.at("isGenerated")==false)&&path.starts_with(prefix),"managed_compile_scope");
            Check(files.at(fi)==fragment&&commands.at(ci)=="target_sources"&&node.at("line")==2,"managed_backtrace");
            Insert(actual,path.substr(prefix.size()));
        }
        Check(outside.empty(),"mixed_membership_unobserved");Check(actual==old,"managed_baseline_mismatch");
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const Json* preserved=nullptr)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"managed_manifest_digest");
        const auto p=Parse(raw);Keys(p,{"format","target","configuration","sourceDirectory","sourceRoot","fragment","buildDirectory","index","codemodel","targetReply","references"});
        Check(p.at("format")=="managed-cmake-sources-v1","managed_manifest_format");
        const auto target=Text(p.at("target"),128),config=Text(p.at("configuration"),16),sourceDir=Text(p.at("sourceDirectory"),512),
            sourceRoot=Text(p.at("sourceRoot"),512),build=Text(p.at("buildDirectory"),512);
        Check(Name(target)&&(config=="Release"||config=="Debug")&&(sourceDir=="."||PlainPath(sourceDir))&&PlainPath(sourceRoot)&&PlainPath(build),"managed_scope");
        const auto prefix=sourceDir=="."?std::string():sourceDir+"/";
        const auto fragment=Text(p.at("fragment").at("path"),512);
        Check(fragment==prefix+"managed-sources.cmake"&&!Lower(build).starts_with(Lower(prefix+sourceRoot)+"/")&&
            Lower(build)!=Lower(prefix+sourceRoot)&&!Lower(prefix+sourceRoot).starts_with(Lower(build)+"/"),"managed_scope");
        const auto original=Pinned(reader,p.at("fragment"));std::string nl;const auto old=Decode(original,target,sourceRoot,nl);
        const auto replyPrefix=build+"/.cmake/api/v1/reply/";
        for(const auto k:{"index","codemodel","targetReply"})
        {
            const auto path=Text(p.at(k).at("path"),512);
            Check(path.starts_with(replyPrefix)&&Path(path).parent_path()==Path(build+"/.cmake/api/v1/reply"),"managed_reply_path");
        }
        const auto index=Parse(Pinned(reader,p.at("index")));
        Check(Path(Text(p.at("index").at("path"),512)).filename().string().starts_with("index-")&&
            replyPrefix+IndexedModel(index,Text(index.at("cmake").at("paths").at("cmake")))==Text(p.at("codemodel").at("path"),512),"managed_index");
        const auto model=Parse(Pinned(reader,p.at("codemodel"))),reply=Parse(Pinned(reader,p.at("targetReply")));
        BindTarget(root,model,reply,build,config,target,Text(p.at("targetReply").at("path"),512),sourceDir,fragment,old,preserved,sourceRoot);
        const auto& refs=p.at("references");std::set<std::string> names;
        Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"managed_reference_bound");
        for(const auto& ref:refs){(void)Pinned(reader,ref);Check(names.insert(Lower(Text(ref.at("path"),512))).second,"managed_reference");}
        Check(names.contains("cmakelists.txt")&&names.contains(Lower(prefix+"cmakelists.txt"))&&names.contains(Lower(build+"/cmakecache.txt")),"managed_required_reference");
        const auto current=Scan(root,prefix,sourceRoot);
        Json added=Json::array(),removed=Json::array(),retained=Json::array();
        for(const auto& [key,path]:current.files)
        {
            if(old.contains(key)){Check(old.at(key)==path,"managed_case_change");retained.push_back(path);}
            else added.push_back(path);
        }
        for(const auto& [key,path]:old)if(!current.files.contains(key))removed.push_back(path);
        const auto proposed=Render(target,current.files,nl);Json preview=nullptr;
        if(original!=proposed)
        {
            // Exclude terminal newline from anchor, preserving exact file ending.
            const auto before=original.substr(0,original.size()-nl.size()),after=proposed.substr(0,proposed.size()-nl.size());
            const auto proposal="generate {"+nl+"    edit file(\""+fragment+"\") expect blake3 = \""+Hash(original)+"\" {"+nl+
                "        replace = \"\"\""+before+"\"\"\" with = \"\"\""+after+"\"\"\""+nl+"    }"+nl+"}"+nl;
            preview={{"proposalBytes",proposal},{"proposalBlake3",Hash(proposal)},{"originalBlake3",Hash(original)},
                {"proposedBlake3",Hash(proposed)},{"proposedContent",proposed},{"nativeDryRunRequired",true},{"approvalRequired",true}};
        }
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"managed_evidence_changed");
        for(const auto k:{"index","codemodel","targetReply","fragment"})(void)Pinned(post,p.at(k));
        for(const auto& ref:refs)(void)Pinned(post,ref);
        if(preserved)for(const auto& row:*preserved)
        {(void)Pinned(post,row.at("source"));(void)Pinned(post,row.at("owner"));}
        const auto check=Scan(root,prefix,sourceRoot);
        Check(check.files==current.files&&check.hashes==current.hashes,"managed_inventory_changed");
        Json result={{"format","managed-cmake-reconciliation-v1"},{"status",preview.is_null()?"unchanged":"proposal_ready"},{"exitCode",0},
            {"workspace",Key(root)},{"manifestBlake3",digest},{"target",target},{"configuration",config},{"fragment",fragment},
            {"originalBlake3",Hash(original)},{"sourceRoot",prefix+sourceRoot},{"sourceBlake3",current.hashes},
            {"added",added},{"removed",removed},{"retained",retained},{"selectedCompileBacktracesMatched",true},{"preview",preview},
            {"workspaceChanged",false},{"approvalAuthority",false},{"configurationExecuted",false},{"requiresFullQualification",true}};
        if(preserved)result["preservedMembership"]=*preserved;
        Check(result.dump().size()<=OutputCap,"output_bound");return result;
    }
}
