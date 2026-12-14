// WA21a: selected build artifact integrity observation. Not a cache hit authorization.
namespace BuildArtifactAudit
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    using namespace CaptureTransaction;
    constexpr std::size_t ArtifactCap=64*1024*1024,AggregateCap=128*1024*1024;
    Json Environment()
    {
        Json out=Json::object();
        for(const auto* name:{L"PATH",L"INCLUDE",L"LIB",L"LIBPATH",L"CL",L"_CL_",L"LINK",L"_LINK_",L"VCToolsInstallDir",L"WindowsSdkDir",L"WindowsSDKVersion",L"Platform",L"Configuration",L"VSCMD_ARG_TGT_ARCH"})
        {
            SetLastError(ERROR_SUCCESS);const auto n=GetEnvironmentVariableW(name,nullptr,0);
            const auto err=GetLastError();
            std::wstring v;
            if(n)
            {
                Check(n<=32768,"artifact_environment_bound");
                v.resize(n);const auto read=GetEnvironmentVariableW(name,v.data(),n);
                Check(read==n-1,"artifact_environment_changed");v.resize(read);
            }
            else Check(err==ERROR_ENVVAR_NOT_FOUND||err==ERROR_SUCCESS,"artifact_environment_unavailable");
            const auto bytes=std::string_view(reinterpret_cast<const char*>(v.data()),v.size()*sizeof(wchar_t));
            std::string key;for(const auto ch:std::wstring_view(name))key.push_back(static_cast<char>(ch));
            out[key]={{"present",n!=0||err==ERROR_SUCCESS},{"utf16Bytes",bytes.size()},{"blake3",Hash(bytes)}};
        }
        return out;
    }
    Json Observe(const Path& root,const Json& m)
    {
        Reader reader{root};const auto build=Text(m.at("buildDirectory"),512);
        Check(SafePath(build),"artifact_build_scope");
        const auto capture=DecodeRef(m.at("capture")),index=DecodeRef(m.at("index")),model=DecodeRef(m.at("codemodel")),reply=DecodeRef(m.at("targetReply"));
        const auto prior=Parse(Read(reader,capture,ReportCap));
        Check(prior.at("format")=="msvc-capture-observation-v1"&&prior.at("workspace")==Key(root),"artifact_capture_scope");
        const auto inventory=Text(prior.at("inventory"),512),ih=Text(prior.at("inventoryBlake3"),64);
        Check(Lower(inventory).starts_with(Lower(build)+"/bf-dependencies/"),"artifact_build_scope");
        const auto cap=Capture(root,inventory,ih);
        Check(cap==prior,"artifact_capture_changed");
        const auto prefix=build+"/.cmake/api/v1/reply/";
        for(const auto& r:{index,model,reply})
            Check(r.path.starts_with(prefix)&&Path(r.path).parent_path()==Path(prefix.substr(0,prefix.size()-1)),"artifact_reply_scope");
        const auto cmakePath=Text(m.at("cmakePath")),linkPath=Text(m.at("linkPath"));
        Image cmake(cmakePath,Text(m.at("cmakeBlake3"),64),"cmake.exe"),
            compiler(Text(cap.at("compilerPathDeclaration")),Text(m.at("compilerBlake3"),64),"cl.exe"),
            link(linkPath,Text(m.at("linkBlake3"),64),"link.exe");
        Check(Key(link.path.parent_path())==Key(compiler.path.parent_path()),"artifact_link_context");
        const auto i=Parse(Read(reader,index,ReportCap)),c=Parse(Read(reader,model,ReportCap)),r=Parse(Read(reader,reply,ReportCap));
        Check(index.path.starts_with(prefix+"index-")&&prefix+IndexedModel(i,cmakePath)==model.path,"artifact_index_scope");
        Coverage(root,build,cap,c,r,reply.path);
        std::set<std::string> seen{Lower(capture.path),Lower(index.path),Lower(model.path),Lower(reply.path)};
        Json refs=Json::array();
        const auto& references=m.at("references");
        Check(references.is_array()&&!references.empty()&&references.size()<=32,"artifact_reference_bound");
        std::map<std::string,Json> sorted;
        for(const auto& v:references)
        {
            const auto ref=DecodeRef(v);
            Check(seen.insert(Lower(ref.path)).second,"artifact_alias");
            (void)Read(reader,ref,ReportCap);sorted.emplace(Lower(ref.path),RefJson(ref));
        }
        Check(sorted.contains("cmakelists.txt")&&sorted.contains(Lower(build+"/CMakeCache.txt")),"artifact_required_reference");
        for(const auto& [key,v]:sorted)refs.push_back(v);
        const auto config=Text(cap.at("configuration"),16);
        const auto& declared=r.at("artifacts");
        Check(declared.is_array()&&!declared.empty()&&declared.size()<=8,"artifact_target_outputs");
        std::set<std::string> required;
        for(const auto& v:declared)
        {
            const auto path=build+"/"+Text(v.at("path"),512);
            Check(SafePath(path)&&required.insert(Lower(path)).second,"artifact_target_outputs");
        }
        const auto& artifacts=m.at("artifacts");
        Check(artifacts.is_array()&&!artifacts.empty()&&artifacts.size()<=32,"artifact_output_bound");
        std::map<std::string,Json> outputs;
        std::size_t bytes=0;
        for(const auto& v:artifacts)
        {
            const auto path=Text(v,512),key=Lower(path),ext=Lower(Path(path).extension().string());
            Check(SafePath(path)&&key.starts_with(Lower(build)+"/")&&key.find("/"+Lower(config)+"/")!=key.npos&&
                (ext==".exe"||ext==".dll"||ext==".lib"||ext==".obj"||ext==".pdb"||ext==".ilk")&&
                seen.insert(key).second,"artifact_output_scope");
            std::string raw,why;
            Check(bytes<AggregateCap&&Gen::ReadPinnedEditSource(root,Path(path),std::min(ArtifactCap,AggregateCap-bytes),raw,why)&&!raw.empty(),"artifact_output_unavailable");
            bytes+=raw.size();
            outputs.emplace(key,Json{{"path",path},{"bytes",raw.size()},{"blake3",Hash(raw)}});
            required.erase(key);
        }
        Check(required.empty(),"artifact_target_output_missing");
        Json rows=Json::array();for(const auto& [key,row]:outputs)rows.push_back(row);
        std::size_t external=0;for(const auto& u:cap.at("units"))external+=u.at("externalIncludeCount").get<std::size_t>();
        Json inputs={{"capture",RefJson(capture)},{"inventory",cap.at("inventoryBlake3")},{"localInputs",cap.at("localInputBlake3")},
            {"projectBlake3",cap.at("projectBlake3")},{"index",RefJson(index)},{"codemodel",RefJson(model)},{"targetReply",RefJson(reply)},
            {"references",refs},{"cmake",cmake.Identity()},{"compiler",compiler.Identity()},{"link",link.Identity()},
            {"observingEnvironment",Environment()},{"externalIncludeOccurrences",external}};
        return {{"format","build-artifact-observation-v1"},{"workspace",Key(root)},{"buildDirectory",build},{"target",cap.at("target")},
            {"configuration",config},{"inputs",inputs},{"inputBlake3",Hash(inputs.dump())},{"artifacts",rows},
            {"selectedArtifactBytes",bytes},{"completeToolchainVerified",false},{"buildExecutionAuthenticated",false},{"cacheReuseAuthorized",false}};
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"artifact_manifest_digest");const auto m=Parse(raw);
        Keys(m,{"format","workspace","buildDirectory","capture","index","codemodel","targetReply","cmakePath","cmakeBlake3",
            "compilerBlake3","linkPath","linkBlake3","references","artifacts","prior"});
        Check(m.at("format")=="build-artifact-selection-v1"&&m.at("workspace")==Key(root),"artifact_manifest_scope");
        for(const auto* k:{"cmakeBlake3","compilerBlake3","linkBlake3"})Check(Hex(Text(m.at(k),64)),"artifact_tool_digest");
        Json prior=nullptr;std::string priorRaw;
        if(!m.at("prior").is_null())
        {
            const auto ref=DecodeRef(m.at("prior"));
            Check(Lower(ref.path)!=Lower(manifest),"artifact_alias");
            priorRaw=Read(reader,ref,ReportCap);prior=Parse(priorRaw,16,160000);
            Keys(prior,{"format","workspace","buildDirectory","target","configuration","inputs","inputBlake3","artifacts","selectedArtifactBytes","completeToolchainVerified","buildExecutionAuthenticated","cacheReuseAuthorized"});
            Check(prior.dump()==priorRaw&&prior.at("format")=="build-artifact-observation-v1"&&
                prior.at("inputBlake3")==Hash(prior.at("inputs").dump())&&prior.at("completeToolchainVerified")==false&&
                prior.at("buildExecutionAuthenticated")==false&&prior.at("cacheReuseAuthorized")==false,"artifact_prior_shape");
        }
        const auto current=Observe(root,m);
        Json changes=Json::array();bool inputMatch=false,outputMatch=false;
        if(!prior.is_null())
        {
            for(const auto* k:{"workspace","buildDirectory","target","configuration"})Check(prior.at(k)==current.at(k),"artifact_prior_scope");
            const auto& old=prior.at("artifacts");const auto& now=current.at("artifacts");
            Check(old.is_array()&&old.size()==now.size(),"artifact_prior_membership");
            std::size_t total=0;
            for(std::size_t n=0;n<now.size();++n)
            {
                const auto& a=old.at(n);const auto& b=now.at(n);Keys(a,{"path","bytes","blake3"});
                Check(a.at("path")==b.at("path")&&Hex(Text(a.at("blake3"),64)),"artifact_prior_membership");
                total+=UInt(a.at("bytes"),1,ArtifactCap);Check(total<=AggregateCap,"artifact_prior_bound");
                if(a!=b)changes.push_back({{"before",a},{"after",b}});
            }
            Check(prior.at("selectedArtifactBytes")==total,"artifact_prior_bound");
            inputMatch=prior.at("inputs")==current.at("inputs");outputMatch=changes.empty();
        }
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"artifact_manifest_changed");
        if(!prior.is_null())Check(Read(post,DecodeRef(m.at("prior")),ReportCap)==priorRaw,"artifact_prior_changed");
        Check(Observe(root,m)==current,"artifact_endpoint_changed");
        const auto wire=current.dump();Check(wire.size()<=ReportCap,"artifact_observation_bound");
        const auto status=prior.is_null()?"observed":inputMatch?(outputMatch?"selected_bytes_matched":"artifact_drift"):
            (outputMatch?"inputs_changed_outputs_matched":"inputs_and_outputs_changed");
        return {{"format","build-artifact-audit-result-v1"},{"status",status},{"exitCode",0},{"manifestBlake3",digest},
            {"observationBlake3",Hash(wire)},{"observationBytes",wire.size()},{"observationContent",full?Json(wire):Json(nullptr)},
            {"inputBlake3",current.at("inputBlake3")},{"inputsMatched",inputMatch},{"artifactsMatched",outputMatch},
            {"artifacts",current.at("artifacts")},{"changedArtifacts",changes},{"freshEndpointChecks",2},
            {"priorAuthenticated",false},{"completeToolchainVerified",false},{"externalIncludesVerified",false},
            {"buildExecutionAuthenticated",false},{"cacheReuseAuthorized",false},{"requiresFullQualification",true},{"workspaceChanged",false}};
    }
}
