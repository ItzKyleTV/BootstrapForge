namespace CaptureTransaction
{
    Json Ref(Reader& reader,const std::string& path)
    {
        Check(SafePath(path),"transaction_reference");return {{"path",path},{"blake3",Hash(reader.Read(path,ReportCap))}};
    }
    unsigned Number(std::wstring_view s,unsigned lo,unsigned hi)
    {
        Check(!s.empty()&&s.size()<=9,"transaction_integer");unsigned v=0;
        for(auto c:s){Check(c>=L'0'&&c<=L'9',"transaction_integer");v=v*10+static_cast<unsigned>(c-L'0');}
        Check(v>=lo&&v<=hi,"transaction_bound");return v;
    }
    Json Prepare(const Path& root,const std::string& inv,const std::string& indexPath,const std::string& mode,
        unsigned timeout,unsigned parallel,const std::vector<std::string>& references)
    {
        Check(mode=="initial"||mode=="incremental","transaction_mode");
        Reader reader{root};
        const auto ir=Ref(reader,inv);const auto ih=Text(ir.at("blake3"),64);
        const auto decl=Capture(root,inv,ih,mode=="initial");
        if(mode=="initial")FreshDirectory(root,decl,false);
        const auto config=Text(decl.at("configuration"),16),target=Text(decl.at("target"),128);
        Check(target.front()!='-',"transaction_target");
        const auto suffix="/bf-dependencies/"+Lower(target)+"/"+Lower(config)+"/inventory.txt";
        Check(Lower(inv).ends_with(suffix),"transaction_build_path");
        const auto build=inv.substr(0,inv.size()-suffix.size()),prefix=build+"/.cmake/api/v1/reply/";
        Check(SafePath(build)&&indexPath.starts_with(prefix)&&Path(indexPath).parent_path()==Path(prefix.substr(0,prefix.size()-1))&&
            Path(indexPath).filename().string().starts_with("index-"),"transaction_index_path");
        const auto indexBytes=reader.Read(indexPath,ReportCap);const auto index=Parse(indexBytes);
        const auto cmakePath=Text(index.at("cmake").at("paths").at("cmake"));
        const auto modelPath=prefix+IndexedModel(index,cmakePath);
        const auto modelBytes=reader.Read(modelPath,ReportCap);const auto model=Parse(modelBytes);
        unsigned matches=0;std::string replyPath;
        for(const auto& c:model.at("configurations"))if(c.at("name")==config)
            for(const auto& t:c.at("targets"))if(t.at("name")==target){++matches;replyPath=prefix+ReplyLeaf(t.at("jsonFile"));}
        Check(matches==1,"transaction_target_reply");
        const auto replyBytes=reader.Read(replyPath,ReportCap);
        Coverage(root,build,decl,model,Parse(replyBytes),replyPath);
        Json refs=Json::array();std::set<std::string> names;
        const auto add=[&](const std::string& path){Check(names.insert(Lower(path)).second,"transaction_reference");refs.push_back(Ref(reader,path));};
        add("CMakeLists.txt");add(build+"/CMakeCache.txt");for(const auto& path:references)add(path);
        Check(refs.size()<=32,"transaction_reference_bound");
        Image cmake(cmakePath,"","cmake.exe"),compiler(Text(decl.at("compilerPathDeclaration")),"","cl.exe");
        Json plan={{"format","msvc-capture-build-plan-v2"},{"mode",mode},
            {"index",{{"path",indexPath},{"blake3",Hash(indexBytes)}}},{"inventory",ir},{"buildDirectory",build},
            {"cmakePath",cmakePath},{"cmakeBlake3",cmake.digest},{"compilerBlake3",compiler.digest},
            {"codemodel",{{"path",modelPath},{"blake3",Hash(modelBytes)}}},{"targetReply",{{"path",replyPath},{"blake3",Hash(replyBytes)}}},
            {"references",refs},{"timeoutMilliseconds",timeout},{"parallel",parallel}};
        Check(plan.dump().size()<=ManifestCap,"transaction_plan_bound");return plan;
    }
}
