namespace ManagedCMake
{
    Json Prepare(const Path& root,const std::string& build,const std::string& indexPath,
        const std::string& target,const std::string& config,const std::string& sourceRoot,
        const std::vector<std::string>& references)
    {
        Check(Name(target)&&(config=="Release"||config=="Debug")&&PlainPath(build)&&PlainPath(sourceRoot),"managed_scope");
        const auto replyPrefix=build+"/.cmake/api/v1/reply/";
        Check(indexPath.starts_with(replyPrefix)&&Path(indexPath).parent_path()==Path(build+"/.cmake/api/v1/reply")&&
            Path(indexPath).filename().string().starts_with("index-"),"managed_reply_path");
        Reader reader{root};
        const auto indexBytes=reader.Read(indexPath,ReportCap);const auto index=Parse(indexBytes);
        const auto modelPath=replyPrefix+IndexedModel(index,Text(index.at("cmake").at("paths").at("cmake")));
        const auto modelBytes=reader.Read(modelPath,ReportCap);const auto model=Parse(modelBytes);
        unsigned matches=0;std::string replyPath;
        for(const auto& c:model.at("configurations"))if(c.at("name")==config)
            for(const auto& t:c.at("targets"))if(t.at("name")==target)
            {++matches;replyPath=replyPrefix+ReplyLeaf(t.at("jsonFile"));}
        Check(matches==1,"managed_target");
        const auto replyBytes=reader.Read(replyPath,ReportCap);const auto reply=Parse(replyBytes);
        const auto sourceDir=Text(reply.at("paths").at("source"),512);
        Check(sourceDir=="."||PlainPath(sourceDir),"managed_scope");
        const auto prefix=sourceDir=="."?std::string():sourceDir+"/";
        const auto fragment=prefix+"managed-sources.cmake";
        Check(!Lower(build).starts_with(Lower(prefix+sourceRoot)+"/")&&Lower(build)!=Lower(prefix+sourceRoot)&&
            !Lower(prefix+sourceRoot).starts_with(Lower(build)+"/"),"managed_scope");
        const auto original=reader.Read(fragment,ReportCap);std::string nl;const auto old=Decode(original,target,sourceRoot,nl);
        BindTarget(root,model,reply,build,config,target,replyPath,sourceDir,fragment,old);
        Json refs=Json::array();std::set<std::string> names;
        const auto add=[&](const std::string& path){
            Check(names.insert(Lower(path)).second&&refs.size()<32,"managed_reference");
            refs.push_back(Ref(reader,path));
        };
        add("CMakeLists.txt");if(!prefix.empty())add(prefix+"CMakeLists.txt");
        add(build+"/CMakeCache.txt");for(const auto& path:references)add(path);
        Json result={{"format","managed-cmake-sources-v1"},{"target",target},{"configuration",config},
            {"sourceDirectory",sourceDir},{"sourceRoot",sourceRoot},{"fragment",{{"path",fragment},{"blake3",Hash(original)}}},
            {"buildDirectory",build},{"index",{{"path",indexPath},{"blake3",Hash(indexBytes)}}},
            {"codemodel",{{"path",modelPath},{"blake3",Hash(modelBytes)}}},
            {"targetReply",{{"path",replyPath},{"blake3",Hash(replyBytes)}}},{"references",refs}};
        Reader post{root};
        for(const auto k:{"index","codemodel","targetReply","fragment"})(void)Pinned(post,result.at(k));
        for(const auto& ref:refs)(void)Pinned(post,ref);
        Check(result.dump().size()<=ManifestCap,"managed_manifest_bound");return result;
    }
    Json Revalidate(const Path& root,const std::string& manifest,const std::string& mh,
        const std::string& report,const std::string& rh)
    {
        Reader reader{root};const auto raw=reader.Read(report,OutputCap);
        Check(Hash(raw)==rh,"managed_report_digest");
        const auto prior=Parse(raw,16,160000);
        Check(prior.at("format")=="managed-cmake-reconciliation-v1"&&prior.at("status")=="proposal_ready"&&
            prior.at("workspace")==Key(root)&&prior.at("manifestBlake3")==mh,"managed_revalidation_scope");
        const auto fresh=Run(root,manifest,mh);
        Check(fresh.at("status")=="proposal_ready"&&fresh==prior,"managed_revalidation_changed");
        Reader post{root};Check(Hash(post.Read(report,OutputCap))==rh,"managed_report_changed");
        return {{"format","managed-cmake-revalidation-v1"},{"status","matched"},{"exitCode",0},
            {"workspace",Key(root)},{"manifestBlake3",mh},{"reportBlake3",rh},{"target",fresh.at("target")},
            {"configuration",fresh.at("configuration")},{"preview",fresh.at("preview")},
            {"selectedEvidenceMatched",true},{"allConfigurationsVerified",false},{"continuousPinsRetained",false},
            {"configurationExecuted",false},{"nativeDryRunRequired",true},{"approvalAuthority",false},
            {"workspaceChanged",false},{"requiresFullQualification",true}};
    }
}
