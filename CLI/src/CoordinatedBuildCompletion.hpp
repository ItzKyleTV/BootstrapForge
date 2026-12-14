// ABA-05b.2: selected completion evidence and immutable checkpoint pair.
// Caller selects the new coordination manifest; no mutable head or CAS claim.
namespace CoordinatedCompletion
{
    using namespace CaptureTransaction;
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    std::string DecodeLog(const Json& j,std::size_t& total)
    {
        Check(j.is_string(),"completion_log_shape");const auto s=j.get<std::string>();
        Check(s.size()%2==0&&s.size()/2<=CoordinatedExecution::RetainedLogCap-total,"completion_log_bound");
        const auto nibble=[](char c)->unsigned{
            Check((c>='0'&&c<='9')||(c>='a'&&c<='f'),"completion_log_encoding");
            return c<='9'?static_cast<unsigned>(c-'0'):static_cast<unsigned>(c-'a'+10);
        };
        std::string out;out.reserve(s.size()/2);
        for(std::size_t i=0;i<s.size();i+=2)out.push_back(static_cast<char>(nibble(s[i])*16+nibble(s[i+1])));
        total+=out.size();return out;
    }
    void ValidateLogs(const Json& receipt,const Json& inventory,const std::set<std::string>& names,bool managed=false)
    {
        const std::vector<std::string> sequence=managed?std::vector<std::string>{"configure","inventory_after_configure","default_build","inventory_after_build","all_registered_tests","inventory_after_tests"}:std::vector<std::string>{"inventory_before","default_build","inventory_after_build","all_registered_tests","inventory_after_tests"};
        const auto& stages=receipt.at("stages");const auto& logs=receipt.at("retainedLogs");
        Check(stages.is_array()&&logs.is_array()&&stages.size()==sequence.size()&&logs.size()==sequence.size(),"completion_stages");
        std::size_t total=0;
        for(std::size_t i=0;i<sequence.size();++i)
        {
            const auto& row=stages.at(i);const auto& retained=logs.at(i);
            Keys(row,{"name","execution"});Keys(retained,{"stage","hex"});
            Check(row.at("name")==sequence[i]&&retained.at("stage")==sequence[i],"completion_stages");
            const auto& e=row.at("execution");
            Keys(e,{"rootExitCode","jobQuiescent","jobProcessCount","jobTerminatedProcesses","wallMilliseconds",
                "combinedLogBytes","combinedLogBlake3","diagnosticTail","allDescendantExitCodesVerified"});
            const auto raw=DecodeLog(retained.at("hex"),total);
            Check(e.at("rootExitCode")==0&&e.at("jobQuiescent")==true&&e.at("jobTerminatedProcesses")==0&&
                UInt(e.at("jobProcessCount"),1,256)>=1&&e.at("wallMilliseconds").is_number()&&
                e.at("wallMilliseconds").get<double>()>=0&&e.at("combinedLogBytes")==raw.size()&&
                e.at("combinedLogBlake3")==Hash(raw)&&e.at("allDescendantExitCodesVerified")==false,"completion_stage_evidence");
            auto tail=raw.substr(raw.size()>8192?raw.size()-8192:0);
            for(auto& c:tail)if(static_cast<unsigned char>(c)>126||(c<32&&c!='\n'&&c!='\r'&&c!='\t'))c='?';
            Check(e.at("diagnosticTail")==tail,"completion_log_tail");
            if(sequence[i].starts_with("inventory_"))Check(Parse(raw,16,160000)==inventory,"completion_inventory_evidence");
            if(sequence[i]=="all_registered_tests")Check(CoordinatedExecution::Passed(raw,names),"completion_test_evidence");
        }
    }
    bool Missing(const Path& path)
    {
        const auto a=GetFileAttributesW(path.c_str());
        return a==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
    }
    bool SingleRegular(HANDLE h)
    {
        BY_HANDLE_FILE_INFORMATION i{};
        return GetFileType(h)==FILE_TYPE_DISK&&GetFileInformationByHandle(h,&i)&&i.nNumberOfLinks==1&&
            !(i.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
    }
    // Existing pinned parent, no replacement, exact flush/readback.
    // Residual staged/installed files are never automatically deleted.
    void Publish(const Path& root,const std::string& path,std::string_view bytes)
    {
        const auto final=root/Path(path),pending=root/Path(path+".pending");
        const auto target=final.wstring();
        std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO)+(target.size()+1)*sizeof(wchar_t),std::byte{0});
        auto* rename=reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        rename->ReplaceIfExists=FALSE;rename->RootDirectory=nullptr;
        rename->FileNameLength=static_cast<DWORD>(target.size()*sizeof(wchar_t));
        std::copy(target.begin(),target.end(),rename->FileName);rename->FileName[target.size()]=L'\0';
        std::string observed(bytes.size(),'\0');
        Handle file(CreateFileW(pending.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH,nullptr));
        Check(file.Valid(),"completion_stage_collision_or_unavailable");
        DWORD n=0;LARGE_INTEGER zero{};
        Check(SingleRegular(file.value)&&WriteFile(file.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&
            n==bytes.size()&&FlushFileBuffers(file.value)&&SetFilePointerEx(file.value,zero,nullptr,FILE_BEGIN),"completion_publication_uncertain");
        n=0;
        Check(ReadFile(file.value,observed.data(),static_cast<DWORD>(observed.size()),&n,nullptr)&&n==observed.size()&&
            observed==bytes&&SingleRegular(file.value),"completion_publication_uncertain");
        Check(SetFileInformationByHandle(file.value,FileRenameInfo,rename,static_cast<DWORD>(buffer.size()))&&
            FlushFileBuffers(file.value),"completion_publication_uncertain");
        file.Reset();
        try{Reader verify{root};Check(verify.Read(path,OutputCap)==bytes,"completion_publication_uncertain");}
        catch(...){throw Refusal{"completion_publication_uncertain"};}
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorized,bool observeOnly=false,const std::function<void()>& guard={})
    {
        Check(observeOnly?authorized.empty():digest==authorized,"completion_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"completion_manifest_digest");
        const auto m=Parse(raw);Keys(m,{"format","execution","receipt","nextBaseline","nextCoordination"});
        Check(m.at("format")=="coordinated-build-completion-v1","completion_format");
        const auto execution=DecodeRef(m.at("execution")),result=DecodeRef(m.at("receipt"));
        const auto p=Parse(Read(reader,execution,ManifestCap)),receipt=Parse(Read(reader,result,OutputCap),16,160000);
        Check(p.at("format")=="coordinated-build-execution-v2"&&p.at("mode")=="default_build_all_tests"&&
            receipt.at("format")=="coordinated-build-execution-result-v2"&&receipt.at("status")=="default_build_and_tests_passed"&&
            receipt.at("exitCode")==0&&receipt.at("completionEvidenceReady")==true,"completion_success_required");
        Keys(p,{"format","mode","request","reviewedPlan","buildDirectory","index","codemodel","testInventory",
            "cmakePath","cmakeBlake3","ctestPath","ctestBlake3","references","timeoutMilliseconds","parallel"});
        Keys(receipt,{"format","status","exitCode","manifestBlake3","reviewedPlan","configuration","buildDirectory","mode",
            "cmakeImage","ctestImage","stages","registeredTests","ordinaryPassRowsVerified","selectedInputsMatchedAfter",
            "defaultBuildAndRegisteredTestsPassed","requiresFullQualification","executionAuthenticated","approvalAuthority",
            "baselineAdvanced","workspace","liveSnapshotBlake3","retainedLogs","testArtifacts","completionEvidenceReady","activeStage"});
        Check(receipt.at("manifestBlake3")==execution.digest&&receipt.at("reviewedPlan")==p.at("reviewedPlan")&&
            receipt.at("workspace")==Key(root)&&receipt.at("buildDirectory")==p.at("buildDirectory")&&receipt.at("mode")==p.at("mode")&&
            receipt.at("ordinaryPassRowsVerified")==true&&receipt.at("selectedInputsMatchedAfter")==true&&
            receipt.at("defaultBuildAndRegisteredTestsPassed")==true&&receipt.at("requiresFullQualification")==true&&
            receipt.at("executionAuthenticated")==false&&receipt.at("approvalAuthority")==false&&receipt.at("baselineAdvanced")==false&&
            receipt.at("activeStage").is_null(),"completion_receipt_binding");
        const auto request=DecodeRef(p.at("request")),review=DecodeRef(p.at("reviewedPlan"));
        const auto plan=Parse(Read(reader,review,OutputCap),16,160000),req=Parse(Read(reader,request,ManifestCap));
        const auto config=Text(plan.at("configuration"),16),build=Text(p.at("buildDirectory"),512);
        Check(req.at("format")=="coordinated-build-request-v1"&&plan.at("format")=="coordinated-build-plan-v1"&&
            (config=="Release"||config=="Debug")&&SafePath(build)&&plan.at("manifestBlake3")==request.digest&&
            plan.at("workspace")==Key(root)&&receipt.at("configuration")==config&&req.at("configuration")==config&&
            plan.at("liveSnapshotBlake3")==receipt.at("liveSnapshotBlake3")&&
            (plan.at("status")=="candidate_build_review"||plan.at("status")=="full_build_review"),"completion_plan_binding");
        const auto coord=DecodeRef(plan.at("coordination")),change=DecodeRef(plan.at("changeReport"));
        Check(req.at("coordination")==plan.at("coordination")&&req.at("changeReport")==plan.at("changeReport"),"completion_plan_binding");
        const auto report=Parse(Read(reader,change,OutputCap),16,160000);
        const auto scopeRef=DecodeRef(report.at("scope"));const auto snapshotBytes=report.at("liveSnapshotBytes").get<std::string>();
        Check(Hash(snapshotBytes)==receipt.at("liveSnapshotBlake3").get<std::string>()&&report.at("pending")==plan.at("pending"),"completion_snapshot_binding");
        const auto snapshot=Parse(snapshotBytes,16,160000);
        (void)ChangeSnapshots::Validate(snapshot,root);
        const auto scope=ChangeSnapshots::DecodeScope(Parse(snapshot.at("scopeBytes").get<std::string>()));
        const auto index=DecodeRef(p.at("index")),model=DecodeRef(p.at("codemodel")),tests=DecodeRef(p.at("testInventory"));
        const auto inventory=Parse(Read(reader,tests,ReportCap));const auto names=CoordinatedExecution::TestNames(inventory,config);
        Check(receipt.at("registeredTests")==names.size(),"completion_test_count");
        ValidateLogs(receipt,inventory,names);
        const auto artifacts=CoordinatedExecution::ArtifactPaths(root,build,inventory);
        Image cmake(Text(p.at("cmakePath")),Text(p.at("cmakeBlake3"),64),"cmake.exe"),
            ctest(Text(p.at("ctestPath")),Text(p.at("ctestBlake3"),64),"ctest.exe");
        Check(receipt.at("cmakeImage")==cmake.Identity()&&receipt.at("ctestImage")==ctest.Identity(),"completion_image_binding");
        std::vector<Ref> refs{execution,result,request,review,coord,change,scopeRef,index,model,tests};
        for(const auto& x:p.at("references"))refs.push_back(DecodeRef(x));
        for(const auto& x:req.at("references"))refs.push_back(DecodeRef(x));
        if(!req.at("dependency").is_null())refs.push_back(DecodeRef(req.at("dependency")));
        for(const auto& x:req.at("managed"))refs.push_back(DecodeRef(x));
        Check(refs.size()<=80,"completion_reference_bound");
        const auto next=Text(m.at("nextBaseline"),512),nextCoord=Text(m.at("nextCoordination"),512);
        const auto dir=Path(next).parent_path();
        Check(SafePath(next)&&SafePath(nextCoord)&&SafePath(next+".pending")&&SafePath(nextCoord+".pending")&&
            next.ends_with(".json")&&nextCoord.ends_with(".json")&&!dir.empty()&&dir==Path(nextCoord).parent_path(),"completion_destination");
        std::set<std::string> reserved{Lower(manifest)};
        for(const auto& ref:refs)reserved.insert(Lower(ref.path));
        for(const auto& path:{next,nextCoord,next+".pending",nextCoord+".pending"})
        {
            ChangeCoordination::Outside(scope,path);
            Check(reserved.insert(Lower(path)).second&&!Lower(path).starts_with(Lower(build)+"/"),"completion_destination");
        }
        const auto nextManifest=Json{{"format","workspace-change-coordination-v1"},{"scope",RefJson(scopeRef)},
            {"baseline",RefJson({next,Hash(snapshotBytes)})},{"observations",Json::array()}}.dump();
        const auto check=[&]{
            if(guard)guard();
            Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"completion_manifest_changed");
            std::map<std::string,std::string> seen;
            for(const auto& ref:refs)
            {
                const auto [it,inserted]=seen.emplace(Lower(ref.path),ref.digest);
                Check(it->second==ref.digest,"completion_reference_conflict");
                if(inserted)(void)Read(post,ref,OutputCap);
            }
            Check(ChangeCoordination::Poll(root,coord.path,coord.digest,"")==report,"completion_inputs_changed");
            Check(CoordinatedExecution::Artifacts(root,artifacts)==receipt.at("testArtifacts"),"completion_artifacts_changed");
        };
        check();
        Json out={{"format","coordinated-build-completion-result-v1"},{"status","publication_failed"},{"exitCode",8},
            {"manifestBlake3",digest},{"execution",RefJson(execution)},{"receipt",RefJson(result)},{"configuration",config},
            {"previousCoordination",RefJson(coord)},{"previousBaseline",report.at("baseline")},
            {"nextBaseline",RefJson({next,Hash(snapshotBytes)})},{"nextCoordination",RefJson({nextCoord,Hash(nextManifest)})},
            {"snapshotPublished",false},{"coordinationPublished",false},{"activeBaselineChanged",false},{"publicationStarted",false},
            {"executionAuthenticated",false},{"requiresFullQualification",true},{"approvalAuthority",false}};
        try
        {
            Check(Gen::WithPinnedInspectionWorkspace(root/dir,[&]{
                for(const auto& path:{next,nextCoord,next+".pending",nextCoord+".pending"})
                    Check(Missing(root/Path(path)),"completion_destination_exists");
                check();
                if(observeOnly)
                {
                    out["status"]="completion_ready";out["exitCode"]=0;
                    return true;
                }
                out["publicationStarted"]=true;Publish(root,next,snapshotBytes);out["snapshotPublished"]=true;
                check();
                Publish(root,nextCoord,nextManifest);out["coordinationPublished"]=true;
                check();
                Reader verify{root};Check(verify.Read(next,OutputCap)==snapshotBytes&&verify.Read(nextCoord,ManifestCap)==nextManifest,
                    "completion_publication_uncertain");
                out["status"]="checkpoint_published";out["exitCode"]=0;return true;
            }),"completion_directory_unavailable");
        }
        catch(const Refusal& e){out["reason"]=e.reason;out["residualArtifactPossible"]=out.at("publicationStarted");}
        catch(...){out["reason"]="completion_publication_uncertain";out["residualArtifactPossible"]=out.at("publicationStarted");}
        return out;
    }
}
