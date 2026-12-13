// ABA-05c.2b: trusted managed v2 receipt consistency and no-replace checkpoint pair.
namespace ManagedCompletion
{
    using namespace CaptureTransaction;
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorization)
    {
        Check(digest==authorization,"completion_authorization");
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"completion_manifest_digest");
        const auto m=Parse(raw);Keys(m,{"format","execution","receipt","previousCoordination","configuration","nextBaseline","nextCoordination"});
        Check(m.at("format")=="managed-cmake-completion-v1","completion_format");
        const auto execution=DecodeRef(m.at("execution")),result=DecodeRef(m.at("receipt")),coord=DecodeRef(m.at("previousCoordination"));
        const auto e=Parse(Read(reader,execution,ManifestCap)),receipt=Parse(Read(reader,result,OutputCap),16,160000);
        Check(e.at("format")=="managed-cmake-execution-v2"&&receipt.at("format")=="managed-cmake-execution-result-v2"&&
            receipt.at("status")=="configured_built_and_tests_passed"&&receipt.at("exitCode")==0&&receipt.at("completionEvidenceReady")==true,
            "completion_success_required");
        Keys(e,{"format","managed","reconciliation","scope","beforeEdit","journalFile","journalFingerprint",
            "cmakePath","cmakeBlake3","ctestPath","ctestBlake3","testInventory","timeoutMilliseconds","parallel"});
        Keys(receipt,{"format","status","exitCode","manifestBlake3","configuration","target","journalFingerprint","cmakeImage","ctestImage",
            "stages","refreshedManifest","selectedInputsMatchedAfter","allRegisteredTestsPassed","baselineAdvanced","allConfigurationsVerified",
            "executionAuthenticated","approvalAuthority","requiresFullQualification","workspace","postEditSnapshotBytes","postEditSnapshotBlake3",
            "retainedLogs","testArtifacts","completionEvidenceReady","activeStage"});
        Check(receipt.at("manifestBlake3")==execution.digest&&receipt.at("workspace")==Key(root)&&
            receipt.at("journalFingerprint")==e.at("journalFingerprint")&&receipt.at("selectedInputsMatchedAfter")==true&&
            receipt.at("allRegisteredTestsPassed")==true&&receipt.at("baselineAdvanced")==false&&receipt.at("allConfigurationsVerified")==false&&
            receipt.at("executionAuthenticated")==false&&receipt.at("approvalAuthority")==false&&receipt.at("requiresFullQualification")==true&&
            receipt.at("activeStage").is_null(),"completion_receipt_binding");
        const auto managed=DecodeRef(e.at("managed")),reconciliation=DecodeRef(e.at("reconciliation")),scopeRef=DecodeRef(e.at("scope")),
            before=DecodeRef(e.at("beforeEdit")),tests=DecodeRef(e.at("testInventory"));
        const auto p=Parse(Read(reader,managed,ManifestCap)),report=Parse(Read(reader,reconciliation,OutputCap),16,160000);
        Keys(p,{"format","target","configuration","sourceDirectory","sourceRoot","fragment","buildDirectory","index","codemodel","targetReply","references"});
        const auto target=Text(p.at("target"),128),config=Text(p.at("configuration"),16),sourceDir=Text(p.at("sourceDirectory"),512),
            sourceRoot=Text(p.at("sourceRoot"),512),build=Text(p.at("buildDirectory"),512);
        const auto prefix=sourceDir=="."?std::string():sourceDir+"/",fragment=prefix+"managed-sources.cmake";
        const auto original=DecodeRef(p.at("fragment"));
        Check(p.at("format")=="managed-cmake-sources-v1"&&report.at("format")=="managed-cmake-reconciliation-v1"&&
            report.at("status")=="proposal_ready"&&report.at("workspace")==Key(root)&&report.at("manifestBlake3")==managed.digest&&
            ManagedCMake::Name(target)&&(config=="Release"||config=="Debug")&&m.at("configuration")==config&&receipt.at("configuration")==config&&
            receipt.at("target")==target&&report.at("target")==target&&report.at("configuration")==config&&
            (sourceDir=="."||ManagedCMake::PlainPath(sourceDir))&&ManagedCMake::PlainPath(sourceRoot)&&ManagedCMake::PlainPath(build)&&
            original.path==fragment&&report.at("fragment")==fragment&&report.at("sourceRoot")==prefix+sourceRoot&&
            report.at("originalBlake3")==original.digest,"managed_completion_context");
        const auto journal=Text(e.at("journalFile"),128),jh=Text(e.at("journalFingerprint"),64);
        Check(SafePath(journal)&&journal.find('/')==journal.npos&&journal.ends_with(".bfjournal")&&Hex(jh),"managed_completion_journal");
        const auto journalDir=root/L".bootstrapforge"/L"journals";
        Gen::RecoveryJournalStore store;Gen::RecoveryJournalInspectionLimits limits;
        limits.Journal.MaxEntries=1;limits.Journal.MaxEncodedBytes=2*ReportCap;limits.Journal.MaxSnapshotBytes=ReportCap;
        limits.MaxEntries=1;limits.MaxFileBytes=ReportCap;limits.MaxAggregateBytes=ReportCap;limits.MaxJournalReadBytes=2*ReportCap;
        const auto record=store.Read(root,journalDir,journal,limits.Journal);
        Check(record.Succeeded()&&record.Record->IntegrityBlake3()==jh&&record.Record->Entries().size()==1,"managed_completion_journal");
        const auto& entry=record.Record->Entries().front();const auto& preview=report.at("preview");
        Check(entry.RelativePath()==fragment&&entry.OriginalBlake3()==original.digest&&preview.at("originalBlake3")==original.digest&&
            preview.at("proposedBlake3")==entry.ProposedBlake3()&&preview.at("proposedContent")==entry.ProposedBytes(),"managed_completion_journal_binding");
        const auto inspect=[&]{
            const auto observed=store.Inspect(root,journalDir,journal,limits);
            Check(observed.IsComplete()&&observed.JournalFingerprint==jh&&observed.Entries.size()==1&&
                observed.Entries.front().RelativePath==fragment&&observed.Entries.front().State==Gen::RecoveryJournalEntryState::Proposed,
                "managed_completion_journal_not_proposed");
        };
        inspect();
        const auto scopeBytes=Read(reader,scopeRef,ManifestCap);const auto scope=ChangeSnapshots::DecodeScope(Parse(scopeBytes));
        auto expected=Parse(Read(reader,before,OutputCap),16,160000);
        const auto beforeRows=ChangeSnapshots::Validate(expected,root);
        Check(expected.at("scopeBlake3")==scopeRef.digest&&expected.at("scopeBytes")==scopeBytes&&beforeRows.contains(Lower(fragment))&&
            beforeRows.at(Lower(fragment)).at("path")==fragment&&beforeRows.at(Lower(fragment)).at("blake3")==original.digest&&
            beforeRows.at(Lower(fragment)).at("bytes")==entry.OriginalBytes().size(),"managed_completion_before_edit");
        std::string nl;(void)ManagedCMake::Decode(entry.OriginalBytes(),target,sourceRoot,nl);
        const auto scan=ManagedCMake::Scan(root,prefix,sourceRoot);
        Check(ManagedCMake::Render(target,scan.files,nl)==entry.ProposedBytes()&&report.at("sourceBlake3")==Json(scan.hashes),"managed_completion_inventory");
        for(const auto& [path,hash]:scan.hashes)
            Check(beforeRows.contains(Lower(prefix+path))&&beforeRows.at(Lower(prefix+path)).at("blake3")==hash,"managed_completion_scope_coverage");
        for(auto& row:expected["files"])if(row.at("path")==fragment)
        {row["bytes"]=entry.ProposedBytes().size();row["blake3"]=entry.ProposedBlake3();}
        const auto snapshotBytes=expected.dump(),snapshotHash=Hash(snapshotBytes);
        Check(receipt.at("postEditSnapshotBytes")==snapshotBytes&&receipt.at("postEditSnapshotBlake3")==snapshotHash,"managed_completion_snapshot");
        const auto inventory=Parse(Read(reader,tests,ReportCap));const auto names=CoordinatedExecution::TestNames(inventory,config);
        CoordinatedCompletion::ValidateLogs(receipt,inventory,names,true);
        const auto artifacts=CoordinatedExecution::ArtifactPaths(root,build,inventory);
        Image cmake(Text(e.at("cmakePath")),Text(e.at("cmakeBlake3"),64),"cmake.exe"),
            ctest(Text(e.at("ctestPath")),Text(e.at("ctestBlake3"),64),"ctest.exe");
        Check(receipt.at("cmakeImage")==cmake.Identity()&&receipt.at("ctestImage")==ctest.Identity(),"completion_image_binding");
        const auto& fresh=receipt.at("refreshedManifest");
        const auto freshIndex=DecodeRef(fresh.at("index"));
        Check(fresh.at("fragment").at("blake3")==entry.ProposedBlake3()&&fresh.at("targetReply")!=p.at("targetReply"),"managed_completion_regeneration");
        std::vector<Ref> stable{execution,result,coord,managed,reconciliation,scopeRef,before,tests};
        std::vector<std::string> extra;std::set<std::string> oldNames;
        const auto cachePath=build+"/CMakeCache.txt";
        const auto& oldRefs=p.at("references");
        Check(oldRefs.is_array()&&!oldRefs.empty()&&oldRefs.size()<=32,"managed_completion_references");
        for(const auto& x:oldRefs)
        {
            const auto ref=DecodeRef(x);Check(oldNames.insert(Lower(ref.path)).second,"managed_completion_references");
            if(ref.path==cachePath)continue;
            stable.push_back(ref);
            if(ref.path!="CMakeLists.txt"&&ref.path!=prefix+"CMakeLists.txt")extra.push_back(ref.path);
        }
        Check(oldNames.contains("cmakelists.txt")&&oldNames.contains(Lower(prefix+"CMakeLists.txt"))&&oldNames.contains(Lower(cachePath)),
            "managed_completion_references");
        const auto prior=Parse(Read(reader,coord,ManifestCap));
        Check(prior.at("format")=="workspace-change-coordination-v1"&&prior.at("scope")==RefJson(scopeRef),"managed_completion_prior_scope");
        const auto baseline=DecodeRef(prior.at("baseline"));const auto baseRows=ChangeSnapshots::Validate(Parse(Read(reader,baseline,OutputCap),16,160000),root);
        Check(baseRows.contains(Lower(fragment))&&baseRows.at(Lower(fragment)).at("blake3")==original.digest,"managed_completion_prior_baseline");
        for(const auto& ref:stable)if(ref.path!=prefix+"CMakeLists.txt"&&ref.path!="CMakeLists.txt"&&
            std::none_of(oldRefs.begin(),oldRefs.end(),[&](const Json& x){return x.at("path")==ref.path;}))
            ChangeCoordination::Outside(scope,ref.path);
        ChangeCoordination::Outside(scope,manifest);
        const auto next=Text(m.at("nextBaseline"),512),nextCoord=Text(m.at("nextCoordination"),512);
        const auto dir=Path(next).parent_path();
        Check(SafePath(next)&&SafePath(nextCoord)&&SafePath(next+".pending")&&SafePath(nextCoord+".pending")&&
            next.ends_with(".json")&&nextCoord.ends_with(".json")&&!dir.empty()&&dir==Path(nextCoord).parent_path(),"completion_destination");
        std::set<std::string> reserved{Lower(manifest),Lower(baseline.path)};
        for(const auto& ref:stable)reserved.insert(Lower(ref.path));
        const auto& history=prior.at("observations");Check(history.is_array()&&history.size()<=8,"coordination_history_bound");
        for(const auto& x:history)reserved.insert(Lower(DecodeRef(x).path));
        for(const auto& path:{next,nextCoord,next+".pending",nextCoord+".pending"})
        {
            ChangeCoordination::Outside(scope,path);
            Check(reserved.insert(Lower(path)).second&&!Lower(path).starts_with(Lower(build)+"/"),"completion_destination");
        }
        const auto nextManifest=Json{{"format","workspace-change-coordination-v1"},{"scope",RefJson(scopeRef)},
            {"baseline",RefJson({next,snapshotHash})},{"observations",Json::array()}}.dump();
        const auto check=[&]{
            Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"completion_manifest_changed");
            std::map<std::string,std::string> seen;
            for(const auto& ref:stable)
            {
                const auto [it,inserted]=seen.emplace(Lower(ref.path),ref.digest);
                Check(it->second==ref.digest,"completion_reference_conflict");
                if(inserted)(void)Read(post,ref,OutputCap);
            }
            inspect();
            const auto poll=ChangeCoordination::Poll(root,coord.path,coord.digest,"");
            Check(poll.at("liveSnapshotBytes")==snapshotBytes&&poll.at("liveSnapshotBlake3")==snapshotHash&&
                poll.at("status")=="pending_review","managed_completion_inputs_changed");
            Check(ManagedExecution::UniqueIndex(root,build)==freshIndex.path&&
                ManagedCMake::Prepare(root,build,freshIndex.path,target,config,sourceRoot,extra)==fresh,"managed_completion_refreshed_context");
            Check(CoordinatedExecution::Artifacts(root,artifacts)==receipt.at("testArtifacts"),"completion_artifacts_changed");
        };
        check();
        Json out={{"format","managed-cmake-completion-result-v1"},{"status","publication_failed"},{"exitCode",8},
            {"manifestBlake3",digest},{"execution",RefJson(execution)},{"receipt",RefJson(result)},{"configuration",config},{"journalFingerprint",jh},
            {"previousCoordination",RefJson(coord)},{"previousBaseline",RefJson(baseline)},
            {"nextBaseline",RefJson({next,snapshotHash})},{"nextCoordination",RefJson({nextCoord,Hash(nextManifest)})},
            {"snapshotPublished",false},{"coordinationPublished",false},{"activeBaselineChanged",false},{"publicationStarted",false},
            {"allConfigurationsVerified",false},{"executionAuthenticated",false},{"requiresFullQualification",true},{"approvalAuthority",false}};
        try
        {
            Check(Gen::WithPinnedInspectionWorkspace(root/dir,[&]{
                for(const auto& path:{next,nextCoord,next+".pending",nextCoord+".pending"})
                    Check(CoordinatedCompletion::Missing(root/Path(path)),"completion_destination_exists");
                check();out["publicationStarted"]=true;
                CoordinatedCompletion::Publish(root,next,snapshotBytes);out["snapshotPublished"]=true;
                check();CoordinatedCompletion::Publish(root,nextCoord,nextManifest);out["coordinationPublished"]=true;
                check();Reader verify{root};
                Check(verify.Read(next,OutputCap)==snapshotBytes&&verify.Read(nextCoord,ManifestCap)==nextManifest,"completion_publication_uncertain");
                out["status"]="checkpoint_published";out["exitCode"]=0;return true;
            }),"completion_directory_unavailable");
        }
        catch(const Refusal& ex){out["reason"]=ex.reason;out["residualArtifactPossible"]=out.at("publicationStarted");}
        catch(...){out["reason"]="completion_publication_uncertain";out["residualArtifactPossible"]=out.at("publicationStarted");}
        return out;
    }
}
