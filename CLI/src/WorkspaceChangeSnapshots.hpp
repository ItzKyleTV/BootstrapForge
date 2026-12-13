// ABA-04a: bounded content snapshots and offline exact endpoint differences.
// No watcher, execution authority, or rename inference.
namespace ChangeSnapshots
{
    constexpr std::size_t FileLimit=512,DirectoryLimit=256,EntryLimit=4096;
    struct Root{std::string path;bool recursive;};
    struct Scope{std::vector<Root> roots;std::vector<std::string> exclusions;};
    bool Descendant(const std::string& path,const std::string& base)
    {return base=="."||path.starts_with(base+"/");}
    bool Covered(const std::string& path,const Root& root)
    {
        const auto key=Lower(path),base=Lower(root.path);
        return Descendant(key,base)&&(root.recursive||
            (base=="."?key.find('/')==key.npos:key.find('/',base.size()+1)==key.npos));
    }
    bool Excluded(const Scope& scope,const std::string& path)
    {
        const auto key=Lower(path);
        for(const auto& x:scope.exclusions)if(key==Lower(x)||Descendant(key,Lower(x)))return true;
        return false;
    }
    Scope DecodeScope(const Json& j)
    {
        Keys(j,{"format","roots","exclusions"});
        Check(j.at("format")=="workspace-change-scope-v1","change_scope_format");
        Scope s;const auto& roots=j.at("roots");const auto& excludes=j.at("exclusions");
        Check(roots.is_array()&&!roots.empty()&&roots.size()<=16&&excludes.is_array()&&excludes.size()<=64,"change_scope_bound");
        std::set<std::string> keys;
        for(const auto& r:roots)
        {
            Keys(r,{"path","recursive"});const auto path=Text(r.at("path"),512);
            Check(r.at("recursive").is_boolean()&&(path=="."||SafePath(path)),"change_root");
            const auto recursive=r.at("recursive").get<bool>();
            Check((path!="."||!recursive)&&keys.insert(Lower(path)).second,"change_root");
            for(const auto& old:s.roots)
                Check(!(old.recursive&&Descendant(Lower(path),Lower(old.path)))&&
                    !(recursive&&Descendant(Lower(old.path),Lower(path))),"change_overlapping_roots");
            s.roots.push_back({path,recursive});
        }
        keys.clear();
        for(const auto& x:excludes)
        {
            const auto p=Text(x,512);
            Check(SafePath(p)&&keys.insert(Lower(p)).second&&std::any_of(s.roots.begin(),s.roots.end(),
                [&](const Root& r){return Covered(p,r);}),"change_exclusion");
            s.exclusions.push_back(p);
        }
        for(const auto& r:s.roots)Check(!Excluded(s,r.path),"change_excluded_root");
        return s;
    }
    bool Reserved(const std::string& leaf){const auto k=Lower(leaf);return k==".git"||k==".bootstrapforge";}
    struct Inventory
    {
        std::map<std::string,std::string> paths;
        std::map<std::string,std::string> dirs;
    };
    Inventory Enumerate(const Path& root,const Scope& scope)
    {
        Inventory result;std::size_t entries=0;
        for(const auto& watch:scope.roots)
        {
            std::vector<std::string> pending{watch.path};
            while(!pending.empty())
            {
                const auto rel=std::move(pending.back());pending.pop_back();
                Check(result.dirs.size()<DirectoryLimit&&result.dirs.emplace(Lower(rel),rel).second,"change_directory_bound");
                const auto dir=rel=="."?root:root/Path(rel);
                Check(Gen::WithPinnedInspectionWorkspace(dir,[&]{
                    std::error_code ec;std::filesystem::directory_iterator it(dir,ec),end;
                    Check(!ec,"change_directory_unavailable");
                    for(;it!=end;it.increment(ec))
                    {
                        Check(!ec&&++entries<=EntryLimit,"change_entry_bound");
                        const auto leaf=it->path().filename().generic_u8string();
                        const std::string name(leaf.begin(),leaf.end());
                        if(Reserved(name))continue;
                        const auto path=rel=="."?name:rel+"/"+name;
                        // Excluded subtrees are not opened or traversed.
                        if(Excluded(scope,path))continue;
                        const auto attrs=GetFileAttributesW(it->path().c_str());
                        Check(attrs!=INVALID_FILE_ATTRIBUTES,"change_entry_unavailable");
                        if((attrs&FILE_ATTRIBUTE_DIRECTORY)&&!watch.recursive)continue;
                        Check(SafePath(path)&&!(attrs&FILE_ATTRIBUTE_REPARSE_POINT),"change_entry_unsupported");
                        if(attrs&FILE_ATTRIBUTE_DIRECTORY){pending.push_back(path);continue;}
                        Check(result.paths.size()<FileLimit&&result.paths.emplace(Lower(path),path).second,"change_file_bound");
                    }
                    Check(!ec,"change_directory_unavailable");return true;
                }),"change_directory_unavailable");
            }
        }
        return result;
    }
    Json ObserveFiles(const Path& root,const Inventory& inventory)
    {
        Reader reader{root};Json result=Json::array();
        for(const auto& [key,path]:inventory.paths)
        {
            const auto raw=reader.Read(path,ReportCap);
            result.push_back({{"path",path},{"bytes",raw.size()},{"blake3",Hash(raw)}});
        }
        return result;
    }
    Json Snapshot(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"change_scope_digest");const auto j=Parse(raw);const auto scope=DecodeScope(j);
        // A saved scope/report should live outside watched paths or in an exclusion.
        Check(Excluded(scope,manifest)||std::none_of(scope.roots.begin(),scope.roots.end(),
            [&](const Root& r){return Covered(manifest,r);}),"change_scope_self_included");
        const auto first=Enumerate(root,scope);const auto files=ObserveFiles(root,first);
        const auto second=Enumerate(root,scope);
        Check(first.paths==second.paths&&first.dirs==second.dirs,"change_inventory_changed");
        Check(files==ObserveFiles(root,second),"change_content_changed");
        const auto third=Enumerate(root,scope);
        Check(second.paths==third.paths&&second.dirs==third.dirs,"change_inventory_changed");
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"change_scope_changed");
        Json result={{"format","workspace-change-snapshot-v1"},{"status","observed"},{"exitCode",0},
            {"workspace",Key(root)},{"scopeBlake3",digest},{"scopeBytes",raw},{"files",files},
            {"scopeSemantics","selected_regular_file_contents_at_repeated_endpoints"},
            {"continuousObservation",false},{"executionAuthority",false},{"approvalAuthority",false},{"workspaceChanged",false}};
        Check(result.dump().size()<=OutputCap,"output_bound");return result;
    }
    using Rows=std::map<std::string,Json>;
    Rows Validate(const Json& j,const Path& root)
    {
        Keys(j,{"format","status","exitCode","workspace","scopeBlake3","scopeBytes","files","scopeSemantics",
            "continuousObservation","executionAuthority","approvalAuthority","workspaceChanged"});
        Check(j.at("format")=="workspace-change-snapshot-v1"&&j.at("status")=="observed"&&j.at("exitCode")==0&&
            j.at("workspace")==Key(root)&&j.at("scopeSemantics")=="selected_regular_file_contents_at_repeated_endpoints"&&
            j.at("continuousObservation")==false&&j.at("executionAuthority")==false&&j.at("approvalAuthority")==false&&
            j.at("workspaceChanged")==false,"change_snapshot_scope");
        const auto digest=Text(j.at("scopeBlake3"),64);Check(Hex(digest)&&j.at("scopeBytes").is_string(),"change_scope_digest");
        const auto raw=j.at("scopeBytes").get<std::string>();
        Check(raw.size()<=ManifestCap&&Hash(raw)==digest,"change_scope_digest");const auto scope=DecodeScope(Parse(raw));
        const auto& files=j.at("files");Check(files.is_array()&&files.size()<=FileLimit,"change_file_bound");
        Rows rows;std::string last;std::size_t bytes=0;
        for(const auto& row:files)
        {
            Keys(row,{"path","bytes","blake3"});const auto p=Text(row.at("path"),512),key=Lower(p),hash=Text(row.at("blake3"),64);
            Check(SafePath(p)&&Hex(hash)&&(last.empty()||key>last)&&!Excluded(scope,p)&&
                std::any_of(scope.roots.begin(),scope.roots.end(),[&](const Root& r){return Covered(p,r);}),"change_snapshot_file");
            const auto n=CaptureTransaction::UInt(row.at("bytes"),0,ReportCap);
            Check(n<=TotalCap-bytes&&(n!=0||hash==Hash("")),"change_snapshot_bytes");bytes+=n;
            Check(rows.emplace(key,row).second,"change_snapshot_file");last=key;
        }
        return rows;
    }
    Json Diff(const Path& root,const std::string& beforePath,const std::string& beforeHash,
        const std::string& afterPath,const std::string& afterHash)
    {
        Reader reader{root};const auto b=reader.Read(beforePath,OutputCap),a=reader.Read(afterPath,OutputCap);
        Check(Hash(b)==beforeHash&&Hash(a)==afterHash,"change_snapshot_digest");
        const auto bj=Parse(b,16,160000),aj=Parse(a,16,160000);const auto before=Validate(bj,root),after=Validate(aj,root);
        Check(bj.at("scopeBlake3")==aj.at("scopeBlake3")&&bj.at("scopeBytes")==aj.at("scopeBytes"),"change_scope_mismatch");
        Json created=Json::array(),removed=Json::array(),changed=Json::array();std::size_t unchanged=0;
        for(const auto& [key,row]:before)
        {
            if(!after.contains(key)){removed.push_back(row);continue;}
            const auto& next=after.at(key);
            const bool spelling=row.at("path")!=next.at("path"),content=row.at("blake3")!=next.at("blake3")||row.at("bytes")!=next.at("bytes");
            if(spelling||content)changed.push_back({{"before",row},{"after",next},{"pathSpellingChanged",spelling},{"contentChanged",content}});
            else ++unchanged;
        }
        for(const auto& [key,row]:after)if(!before.contains(key))created.push_back(row);
        Reader post{root};Check(Hash(post.Read(beforePath,OutputCap))==beforeHash&&Hash(post.Read(afterPath,OutputCap))==afterHash,"change_snapshot_changed");
        Json out={{"format","workspace-change-diff-v1"},{"status","compared"},{"exitCode",0},{"workspace",Key(root)},
            {"scopeBlake3",bj.at("scopeBlake3")},{"beforeBlake3",beforeHash},{"afterBlake3",afterHash},
            {"created",created},{"removed",removed},{"changed",changed},{"unchanged",unchanged},
            {"currentWorkspaceRechecked",false},{"renameIdentityVerified",false},{"executionAuthority",false},
            {"approvalAuthority",false},{"requiresFullQualification",true},{"workspaceChanged",false}};
        Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
