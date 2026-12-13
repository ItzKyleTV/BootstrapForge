// Included in CompilerDependencyMain.cpp's private namespace.
// Observed byte snapshots, not authenticated successful compiler executions.
Json Capture(const Path& root,const std::string& inventory,const std::string& expected,bool declarationOnly=false,std::map<std::string,std::string>* retainedCpp=nullptr)
{
    Reader reader{root};
    const auto raw=reader.Read(inventory,ManifestCap);
    Check(Hash(raw)==expected,"capture_inventory_digest");
    Check(!raw.empty()&&raw.back()=='\n'&&raw.find('\0')==raw.npos,"capture_inventory_shape");
    std::vector<std::string> lines;
    for(std::size_t pos=0;pos<raw.size();)
    {
        const auto end=raw.find('\n',pos);
        auto line=raw.substr(pos,end-pos);if(!line.empty()&&line.back()=='\r')line.pop_back();
        Check(!line.empty()&&line.size()<=1024&&std::all_of(line.begin(),line.end(),[](unsigned char c){return c>=32&&c<=126;}),"capture_inventory_line");
        lines.push_back(std::move(line));pos=end+1;
        Check(lines.size()<=134,"capture_unit_bound");
    }
    Check(lines.size()>=7&&lines[0]=="bf-msvc-capture-inventory-v1","capture_inventory_shape");
    const auto& target=lines[1];const auto& config=lines[2];const auto& compiler=lines[3];const auto& version=lines[4];const auto& project=lines[5];
    const auto name=[](std::string_view s){return !s.empty()&&s.size()<=128&&s.front()!='.'&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==s.npos;};
    Check(name(target)&&(config=="Release"||config=="Debug")&&LocalAbsolute(compiler)&&
        Lower(Path(compiler).filename().string())=="cl.exe"&&version.size()<=64&&version.find_first_not_of("0123456789.")==version.npos&&
        SafePath(project)&&Lower(Path(project).filename().string())==Lower(target)+".vcxproj","capture_context");
    const auto dir=Key(Path(inventory).parent_path());
    const auto suffix="/bf-dependencies/"+Lower(target)+"/"+Lower(config)+"/inventory.txt";
    Check(Lower(inventory).ends_with(suffix),"capture_context");
    const auto projectRaw=reader.Read(project,ReportCap);
    std::map<std::string,std::string> identities;
    std::size_t retainedBytes=0;
    Check(!retainedCpp||(!declarationOnly&&retainedCpp->empty()),"capture_retention_scope");
    const auto observe=[&](const std::string& rel)
    {
        if(!identities.contains(rel))
        {
            Check(identities.size()<4096,"capture_input_bound");
            auto bytes=reader.Read(rel,ReportCap);
            identities.emplace(rel,Hash(bytes));
            // Own the exact first-pass bytes used to establish this digest.
            // Never retain across the independent second capture observation.
            if(retainedCpp&&(Source(rel)||Header(rel)))
            {
                retainedBytes+=bytes.size();
                Check(retainedCpp->size()<128&&retainedBytes<=8*1024*1024,"persistent_index_source_budget");
                retainedCpp->emplace(rel,std::move(bytes));
            }
        }
    };
    std::set<std::string> sources,reports;
    Json units=Json::array(),manifestUnits=Json::array();
    std::size_t edgeCount=0;
    for(std::size_t i=6;i<lines.size();++i)
    {
        const auto& row=lines[i];const auto sep=row.find('|');
        Check(sep!=row.npos&&row.find('|',sep+1)==row.npos,"capture_inventory_row");
        const auto source=Lower(row.substr(0,sep)),leaf=Lower(row.substr(sep+1));
        Check(SafePath(source)&&Source(source)&&sources.insert(source).second&&
            leaf==Lower(Path(source).filename().string())+".json"&&reports.insert(leaf).second,"capture_unit_identity");
        const auto report=dir+"/"+leaf;
        if(declarationOnly)
        {
            observe(source);
            units.push_back({{"source",source},{"report",report},{"blake3",nullptr},{"localIncludes",Json::array()},{"externalIncludeCount",0}});
            continue;
        }
        const auto reportRaw=reader.Read(report,ReportCap),digest=Hash(reportRaw);
        const auto j=Parse(reportRaw);Keys(j,{"Version","Data"});
        Check(j.at("Version")=="1.2","compiler_report_version");const auto& data=j.at("Data");
        Keys(data,{"Source","ProvidedModule","Includes","ImportedModules","ImportedHeaderUnits"});
        Check(data.at("ProvidedModule")==""&&data.at("ImportedModules")==Json::array()&&data.at("ImportedHeaderUnits")==Json::array(),"unsupported_module_dependency");
        Check(LocalPath(Text(data.at("Source")),Key(root))==source,"compiler_source_mismatch");
        const auto& inc=data.at("Includes");Check(inc.is_array()&&inc.size()<=4096,"include_bound");
        std::set<std::string> local,all;std::size_t external=0;
        observe(source);
        for(const auto& v:inc)
        {
            const auto path=Text(v);Check(all.insert(Key(Path(path))).second,"duplicate_compiler_include");
            const auto rel=LocalPath(path,Key(root));
            if(rel.empty())++external;
            else{Check(rel!=source,"self_include");local.insert(rel);observe(rel);}
        }
        edgeCount+=inc.size();Check(edgeCount<=32768,"edge_bound");
        units.push_back({{"source",source},{"report",report},{"blake3",digest},{"localIncludes",local},{"externalIncludeCount",external}});
        manifestUnits.push_back({{"source",source},{"report",report},{"blake3",digest}});
    }
    Json result={{"format","msvc-capture-observation-v1"},{"status","observed"},{"exitCode",0},{"workspace",Key(root)},
        {"inventory",inventory},{"inventoryBlake3",expected},{"target",target},{"configuration",config},
        {"compilerPathDeclaration",compiler},{"compilerVersionDeclaration",version},{"project",project},{"projectBlake3",Hash(projectRaw)},
        {"units",units},{"localInputBlake3",identities},{"listedUnitsObserved",true},{"inventoryCoverageVerified",false},
        {"successfulBuildVerified",false},{"captureFreshnessVerified",false},{"requiresFullQualification",true},{"approvalAuthority",false},
        {"graphManifest",{{"format","msvc-dependency-selection-v1"},{"configuration",config},{"units",manifestUnits},{"planner",nullptr}}}};
    if(declarationOnly)
    {
        result["format"]="msvc-capture-inventory-observation-v1";result["status"]="declared";
        result["listedUnitsObserved"]=false;result["graphManifest"]=nullptr;
    }
    const auto wire=result.dump();Check(wire.size()<=OutputCap,"output_bound");(void)Parse(wire);
    return result;
}
Json CheckCapture(const Path& root,const std::string& snapshot,const std::string& expected)
{
    Reader reader{root};const auto raw=reader.Read(snapshot,OutputCap);
    Check(Hash(raw)==expected,"capture_snapshot_digest");
    const auto prior=Parse(raw);
    Check(prior.is_object()&&prior.at("format")=="msvc-capture-observation-v1"&&prior.at("workspace")==Key(root),"capture_snapshot_scope");
    const auto inventory=Text(prior.at("inventory"),512),digest=Text(prior.at("inventoryBlake3"),64);
    Check(SafePath(inventory)&&Hex(digest),"capture_snapshot_scope");
    const auto current=Capture(root,inventory,digest);
    // Compare complete canonical report, not a caller-selected subset.
    Check(prior==current,"capture_observed_bytes_changed");
    return {{"format","msvc-capture-check-v1"},{"status","matched"},{"exitCode",0},
        {"snapshotBlake3",expected},{"observedBytesMatch",true},{"inventoryCoverageVerified",false},
        {"successfulBuildVerified",false},{"captureFreshnessVerified",false},{"requiresFullQualification",true},{"approvalAuthority",false}};
}
