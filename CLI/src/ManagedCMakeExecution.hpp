// ABA-05c.1: explicitly authorized post-journal configure/build/test.
// Trusted cooperative existing build only. No edit authority or baseline promotion.
namespace ManagedExecution
{
    using namespace CaptureTransaction;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    std::string UniqueIndex(const Path& root,const std::string& build)
    {
        const auto prefix=build+"/.cmake/api/v1/reply";std::string result;
        Check(Gen::WithPinnedInspectionWorkspace(root/Path(prefix),[&]{
            std::error_code ec;std::filesystem::directory_iterator it(root/Path(prefix),ec),end;
            Check(!ec,"managed_execution_reply");unsigned count=0;
            for(;it!=end;it.increment(ec))
            {
                Check(!ec&&++count<=2048,"managed_execution_reply");
                const auto name=it->path().filename().string();
                if(!name.starts_with("index-")||!name.ends_with(".json"))continue;
                Check(result.empty()&&SafePath(name),"managed_execution_index_count");
                result=prefix+"/"+name;
            }
            Check(!ec&&!result.empty(),"managed_execution_index_count");return true;
        }),"managed_execution_reply");
        return result;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorization)
    {
        Check(digest==authorization,"managed_execution_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"managed_execution_manifest_digest");const auto m=Parse(raw);
        Keys(m,{"format","managed","reconciliation","scope","beforeEdit","journalFile","journalFingerprint",
            "cmakePath","cmakeBlake3","ctestPath","ctestBlake3","testInventory","timeoutMilliseconds","parallel"});
        const bool retain=m.at("format")=="managed-cmake-execution-v2";
        Check(retain||m.at("format")=="managed-cmake-execution-v1","managed_execution_format");
        const auto managed=DecodeRef(m.at("managed")),reconciliation=DecodeRef(m.at("reconciliation")),
            scopeRef=DecodeRef(m.at("scope")),before=DecodeRef(m.at("beforeEdit")),tests=DecodeRef(m.at("testInventory"));
        const auto p=Parse(Read(reader,managed,ManifestCap)),report=Parse(Read(reader,reconciliation,OutputCap),16,160000);
        Keys(p,{"format","target","configuration","sourceDirectory","sourceRoot","fragment","buildDirectory","index","codemodel","targetReply","references"});
        Check(p.at("format")=="managed-cmake-sources-v1"&&report.at("format")=="managed-cmake-reconciliation-v1"&&
            report.at("status")=="proposal_ready"&&report.at("workspace")==Key(root)&&report.at("manifestBlake3")==managed.digest,
            "managed_execution_report");
        const auto target=Text(p.at("target"),128),config=Text(p.at("configuration"),16),sourceDir=Text(p.at("sourceDirectory"),512),
            sourceRoot=Text(p.at("sourceRoot"),512),build=Text(p.at("buildDirectory"),512);
        const auto prefix=sourceDir=="."?std::string():sourceDir+"/",fragment=prefix+"managed-sources.cmake";
        const auto fragmentRef=DecodeRef(p.at("fragment"));
        Check(ManagedCMake::Name(target)&&(config=="Release"||config=="Debug")&&
            (sourceDir=="."||ManagedCMake::PlainPath(sourceDir))&&ManagedCMake::PlainPath(sourceRoot)&&ManagedCMake::PlainPath(build)&&
            fragmentRef.path==fragment&&report.at("target")==target&&report.at("configuration")==config&&report.at("fragment")==fragment&&
            report.at("sourceRoot")==prefix+sourceRoot&&report.at("originalBlake3")==fragmentRef.digest,"managed_execution_scope");
        const auto journal=Text(m.at("journalFile"),128),journalHash=Text(m.at("journalFingerprint"),64);
        Check(SafePath(journal)&&journal.find('/')==journal.npos&&journal.ends_with(".bfjournal")&&Hex(journalHash),"managed_execution_journal");
        const auto journalDir=root/L".bootstrapforge"/L"journals";
        Gen::RecoveryJournalStore store;Gen::RecoveryJournalInspectionLimits limits;
        limits.Journal.MaxEntries=1;limits.Journal.MaxEncodedBytes=2*ReportCap;limits.Journal.MaxSnapshotBytes=ReportCap;
        limits.MaxEntries=1;limits.MaxFileBytes=ReportCap;limits.MaxAggregateBytes=ReportCap;limits.MaxJournalReadBytes=2*ReportCap;
        const auto record=store.Read(root,journalDir,journal,limits.Journal);
        Check(record.Succeeded()&&record.Record->IntegrityBlake3()==journalHash&&record.Record->Entries().size()==1,"managed_execution_journal");
        const auto& entry=record.Record->Entries().front();
        const auto inspect=[&]{
            const auto observed=store.Inspect(root,journalDir,journal,limits);
            Check(observed.IsComplete()&&observed.JournalFingerprint==journalHash&&observed.Entries.size()==1&&
                observed.Entries.front().RelativePath==fragment&&observed.Entries.front().State==Gen::RecoveryJournalEntryState::Proposed,
                "managed_execution_journal_not_proposed");
        };
        inspect();
        const auto& preview=report.at("preview");
        Check(entry.RelativePath()==fragment&&entry.OriginalBlake3()==fragmentRef.digest&&
            preview.at("originalBlake3")==entry.OriginalBlake3()&&preview.at("proposedBlake3")==entry.ProposedBlake3()&&
            preview.at("proposedContent")==entry.ProposedBytes(),"managed_execution_journal_binding");
        std::string nl;const auto old=ManagedCMake::Decode(entry.OriginalBytes(),target,sourceRoot,nl);
        const auto scan=ManagedCMake::Scan(root,prefix,sourceRoot);
        Check(ManagedCMake::Render(target,scan.files,nl)==entry.ProposedBytes()&&report.at("sourceBlake3")==Json(scan.hashes),
            "managed_execution_inventory_changed");
        const auto cmakePath=Text(m.at("cmakePath")),ctestPath=Text(m.at("ctestPath"));
        const auto index=DecodeRef(p.at("index")),model=DecodeRef(p.at("codemodel")),reply=DecodeRef(p.at("targetReply"));
        const auto replyPrefix=build+"/.cmake/api/v1/reply/";
        Check(index.path==UniqueIndex(root,build)&&model.path==replyPrefix+IndexedModel(Parse(Read(reader,index,ReportCap)),cmakePath)&&
            reply.path.starts_with(replyPrefix)&&Path(reply.path).parent_path()==Path(replyPrefix.substr(0,replyPrefix.size()-1)),
            "managed_execution_index");
        ManagedCMake::BindTarget(root,Parse(Read(reader,model,ReportCap)),Parse(Read(reader,reply,ReportCap)),build,config,target,reply.path,sourceDir,fragment,old);
        const auto scopeBytes=Read(reader,scopeRef,ManifestCap);const auto scope=ChangeSnapshots::DecodeScope(Parse(scopeBytes));
        const auto snapshot=Parse(Read(reader,before,OutputCap),16,160000);
        const auto beforeRows=ChangeSnapshots::Validate(snapshot,root);
        Check(snapshot.at("scopeBlake3")==scopeRef.digest&&snapshot.at("scopeBytes")==scopeBytes&&beforeRows.contains(Lower(fragment))&&
            beforeRows.at(Lower(fragment)).at("blake3")==entry.OriginalBlake3(),"managed_execution_before_edit");
        for(const auto& [path,hash]:scan.hashes)
            Check(beforeRows.contains(Lower(prefix+path))&&beforeRows.at(Lower(prefix+path)).at("blake3")==hash,"managed_execution_scope_coverage");
        for(const auto& path:{manifest,managed.path,reconciliation.path,scopeRef.path,before.path,tests.path})
            ChangeCoordination::Outside(scope,path);
        for(const auto& watch:scope.roots)
        {
            const auto b=Lower(build),w=Lower(watch.path);
            Check(!(b==w||ChangeSnapshots::Descendant(w,b)||
                (watch.recursive&&ChangeSnapshots::Descendant(b,w)&&!ChangeSnapshots::Excluded(scope,build))),"managed_execution_build_watched");
        }
        auto expected=snapshot;
        for(auto& row:expected["files"])if(row.at("path")==fragment)
        {row["bytes"]=entry.ProposedBytes().size();row["blake3"]=entry.ProposedBlake3();}
        const auto inventory=Parse(Read(reader,tests,ReportCap));const auto names=CoordinatedExecution::TestNames(inventory,config);
        const auto artifacts=retain?CoordinatedExecution::ArtifactPaths(root,build,inventory):std::set<std::string>{};
        const auto& refs=p.at("references");Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"managed_execution_references");
        std::vector<ChangeCoordination::Ref> stable{managed,reconciliation,scopeRef,before,tests};
        std::set<std::string> refNames;std::string cache;std::vector<std::string> extra;
        const auto cachePath=build+"/CMakeCache.txt";
        for(const auto& v:refs)
        {
            const auto ref=DecodeRef(v);Check(refNames.insert(Lower(ref.path)).second,"managed_execution_references");
            const auto bytes=Read(reader,ref,ReportCap);
            if(ref.path==cachePath){cache=bytes;continue;}
            stable.push_back(ref);
            if(ref.path!="CMakeLists.txt"&&ref.path!=prefix+"CMakeLists.txt")extra.push_back(ref.path);
        }
        Check(refNames.contains("cmakelists.txt")&&refNames.contains(Lower(prefix+"CMakeLists.txt"))&&!cache.empty(),"managed_execution_references");
        const auto cacheCheck=[&](const std::string& c){
            using CoordinatedExecution::CacheValue;
            Check(Key(Path(CacheValue(c,"CMAKE_HOME_DIRECTORY:INTERNAL")))==Key(root)&&
                Key(Path(CacheValue(c,"CMAKE_CACHEFILE_DIR:INTERNAL")))==Key(root/Path(build))&&
                Key(Path(CacheValue(c,"CMAKE_COMMAND:INTERNAL")))==Key(Path(cmakePath))&&
                Key(Path(CacheValue(c,"CMAKE_CTEST_COMMAND:INTERNAL")))==Key(Path(ctestPath))&&
                CacheValue(c,"CMAKE_GENERATOR:INTERNAL")=="Visual Studio 17 2022","managed_execution_cache");
        };
        cacheCheck(cache);
        Image cmake(cmakePath,Text(m.at("cmakeBlake3"),64),"cmake.exe"),ctest(ctestPath,Text(m.at("ctestBlake3"),64),"ctest.exe");
        Check(Hex(cmake.digest)&&Hex(ctest.digest)&&m.at("cmakeBlake3")==cmake.digest&&m.at("ctestBlake3")==ctest.digest,"managed_execution_images");
        const auto timeout=UInt(m.at("timeoutMilliseconds"),1000,120000),parallel=UInt(m.at("parallel"),1,4);
        const auto check=[&]{
            Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"managed_execution_manifest_changed");
            for(const auto& ref:stable)(void)Read(post,ref,OutputCap);
            inspect();Check(ChangeSnapshots::Snapshot(root,scopeRef.path,scopeRef.digest)==expected,"managed_execution_inputs_changed");
            const auto current=ManagedCMake::Scan(root,prefix,sourceRoot);
            Check(current.files==scan.files&&current.hashes==scan.hashes,"managed_execution_inventory_changed");
        };
        check();
        Json out={{"format","managed-cmake-execution-result-v1"},{"status","execution_failed"},{"exitCode",8},
            {"manifestBlake3",digest},{"configuration",config},{"target",target},{"journalFingerprint",journalHash},
            {"cmakeImage",cmake.Identity()},{"ctestImage",ctest.Identity()},{"stages",Json::array()},{"refreshedManifest",nullptr},
            {"selectedInputsMatchedAfter",false},{"allRegisteredTestsPassed",false},{"baselineAdvanced",false},
            {"allConfigurationsVerified",false},{"executionAuthenticated",false},{"approvalAuthority",false},{"requiresFullQualification",true}};
        if(retain)
        {
            out["format"]="managed-cmake-execution-result-v2";out["workspace"]=Key(root);
            out["postEditSnapshotBytes"]=expected.dump();out["postEditSnapshotBlake3"]=Hash(expected.dump());
            out["retainedLogs"]=Json::array();out["testArtifacts"]=nullptr;out["completionEvidenceReady"]=false;
        }
        std::size_t retainedBytes=0;Json builtArtifacts;
        const auto start=Clock::now();const auto buildPath=(root/Path(build)).wstring(),cfg=Path(config).wstring();
        const auto stage=[&](const char* name,const Image& image,const std::vector<std::wstring>& args,std::string* log=nullptr){
            out["activeStage"]=name;
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
            Check(elapsed<timeout,"managed_execution_deadline");
            std::string localLog;auto* capture=retain?(log?log:&localLog):log;
            const auto result=ExecuteLiteral(root,image,args,static_cast<unsigned>(timeout-elapsed),capture);
            out["stages"].push_back({{"name",name},{"execution",result}});
            if(retain)
            {
                Check(capture->size()<=CoordinatedExecution::RetainedLogCap-retainedBytes,"completion_log_bound");
                retainedBytes+=capture->size();
                out["retainedLogs"].push_back({{"stage",name},{"hex",CoordinatedExecution::EncodeLog(*capture)}});
            }
            Check(result.at("rootExitCode")==0&&result.at("jobTerminatedProcesses")==0,"managed_execution_stage_failed");
        };
        const auto list=[&](const char* name){
            std::string log;stage(name,ctest,{L"--test-dir",buildPath,L"-C",cfg,L"--show-only=json-v1"},&log);
            Check(Parse(log,16,160000)==inventory,"managed_execution_test_inventory_changed");
        };
        try
        {
            Check(Gen::WithPinnedInspectionWorkspace(root/Path(build),[&]{
                check();Reader prior{root};for(const auto& ref:{index,model,reply})(void)Read(prior,ref,ReportCap);
                Check(prior.Read(cachePath,ReportCap)==cache,"managed_execution_cache_changed");
                stage("configure",cmake,{L"-S",root.wstring(),L"-B",buildPath});check();
                const auto freshIndex=UniqueIndex(root,build);
                const auto fresh=ManagedCMake::Prepare(root,build,freshIndex,target,config,sourceRoot,extra);
                Check(fresh.at("fragment").at("blake3")==entry.ProposedBlake3()&&fresh.at("targetReply")!=p.at("targetReply"),
                    "managed_execution_regeneration");
                Reader post{root};cacheCheck(post.Read(cachePath,ReportCap));
                const auto freshCheck=[&]{
                    check();Check(UniqueIndex(root,build)==freshIndex&&
                        ManagedCMake::Prepare(root,build,freshIndex,target,config,sourceRoot,extra)==fresh,"managed_execution_context_changed");
                };
                out["refreshedManifest"]=fresh;
                list("inventory_after_configure");freshCheck();
                stage("default_build",cmake,{L"--build",buildPath,L"--config",cfg,L"--parallel",std::to_wstring(parallel)});
                freshCheck();list("inventory_after_build");freshCheck();
                if(retain)builtArtifacts=CoordinatedExecution::Artifacts(root,artifacts);
                std::string log;stage("all_registered_tests",ctest,{L"--test-dir",buildPath,L"-C",cfg,L"--parallel",L"1",
                    L"--no-tests=error",L"--output-on-failure"},&log);
                Check(CoordinatedExecution::Passed(log,names),"managed_execution_pass_rows");
                list("inventory_after_tests");freshCheck();
                if(retain)
                {
                    Check(CoordinatedExecution::Artifacts(root,artifacts)==builtArtifacts,"completion_artifacts_changed");
                    out["testArtifacts"]=builtArtifacts;out["completionEvidenceReady"]=true;
                }
                out["selectedInputsMatchedAfter"]=true;out["allRegisteredTestsPassed"]=true;
                return true;
            }),"managed_execution_build_unavailable");
            out["status"]="configured_built_and_tests_passed";out["exitCode"]=0;
        }
        catch(const Refusal& e){out["reason"]=e.reason;out["failedStage"]=out.value("activeStage",Json(nullptr));out["timeoutCleanupConfirmed"]=std::string_view(e.reason)=="transaction_timeout";}
        catch(const Json::exception&){out["reason"]="managed_execution_stage_json";out["failedStage"]=out.value("activeStage",Json(nullptr));}
        out["activeStage"]=nullptr;Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
