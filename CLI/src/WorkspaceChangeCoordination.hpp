// ABA-04b: explicit poll/checkpoint coordination. No execution or mutation.
namespace ChangeCoordination
{
    using namespace ChangeSnapshots;
    struct Ref{std::string path,digest;};
    Ref DecodeRef(const Json& j)
    {
        Keys(j,{"path","blake3"});Ref r{Text(j.at("path"),512),Text(j.at("blake3"),64)};
        Check(SafePath(r.path)&&Hex(r.digest),"coordination_reference");return r;
    }
    Json RefJson(const Ref& r){return {{"path",r.path},{"blake3",r.digest}};}
    std::string Read(Reader& reader,const Ref& r,std::size_t cap)
    {auto raw=reader.Read(r.path,cap);Check(Hash(raw)==r.digest,"coordination_reference_changed");return raw;}
    void Outside(const Scope& s,const std::string& p)
    {
        Check(Excluded(s,p)||std::none_of(s.roots.begin(),s.roots.end(),
            [&](const Root& r){return Covered(p,r);}),"coordination_state_watched");
    }
    std::string Kind(const std::string& path)
    {
        const auto leaf=Lower(Path(path).filename().string()),ext=Lower(Path(path).extension().string());
        if(leaf=="cmakelists.txt"||leaf=="cmakepresets.json"||leaf=="cmakeuserpresets.json"||ext==".cmake")return "cmake";
        if(Source(path))return "source";
        if(Header(path))return "header";
        return "other";
    }
    struct Delta{Json rows=Json::array();std::set<std::string> keys;};
    Delta Compare(const Rows& a,const Rows& b)
    {
        Delta out;std::set<std::string> keys;
        for(const auto& [k,v]:a)keys.insert(k);for(const auto& [k,v]:b)keys.insert(k);
        for(const auto& k:keys)
        {
            const Json before=a.contains(k)?a.at(k):Json(nullptr),after=b.contains(k)?b.at(k):Json(nullptr);
            if(!before.is_null()&&!after.is_null()&&before.at("path")==after.at("path")&&before.at("bytes")==after.at("bytes")&&before.at("blake3")==after.at("blake3"))continue;
            const auto path=Text((after.is_null()?before:after).at("path"),512);
            out.keys.insert(k);
            out.rows.push_back({{"path",path},{"kind",Kind(path)},{"change",before.is_null()?"created":after.is_null()?"removed":"changed"},
                {"before",before},{"after",after}});
        }
        return out;
    }
    Json Poll(const Path& root,const std::string& manifest,const std::string& digest,const std::string& nextPath)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"coordination_manifest_digest");const auto m=Parse(raw);
        Keys(m,{"format","scope","baseline","observations"});
        Check(m.at("format")=="workspace-change-coordination-v1","coordination_format");
        const auto scopeRef=DecodeRef(m.at("scope")),baselineRef=DecodeRef(m.at("baseline"));
        const auto scopeBytes=Read(reader,scopeRef,ManifestCap);const auto scope=DecodeScope(Parse(scopeBytes));
        Outside(scope,manifest);Outside(scope,scopeRef.path);Outside(scope,baselineRef.path);
        const auto baseline=Parse(Read(reader,baselineRef,OutputCap),16,160000);
        const auto initial=Validate(baseline,root);
        Check(baseline.at("scopeBytes")==scopeBytes&&baseline.at("scopeBlake3")==scopeRef.digest,"coordination_scope_mismatch");
        const auto& history=m.at("observations");
        Check(history.is_array()&&history.size()<=8,"coordination_history_bound");
        Rows previous=initial;std::set<std::string> touched,paths{Lower(manifest),Lower(scopeRef.path),Lower(baselineRef.path)};
        Check(paths.size()==3,"coordination_reference_duplicate");
        Json transitions=Json::array();
        std::vector<Ref> refs;
        for(const auto& v:history)
        {
            const auto ref=DecodeRef(v);Outside(scope,ref.path);
            Check(paths.insert(Lower(ref.path)).second,"coordination_reference_duplicate");
            const auto snapshot=Parse(Read(reader,ref,OutputCap),16,160000);
            const auto next=Validate(snapshot,root);
            Check(snapshot.at("scopeBytes")==scopeBytes&&snapshot.at("scopeBlake3")==scopeRef.digest,"coordination_scope_mismatch");
            const auto delta=Compare(previous,next);touched.insert(delta.keys.begin(),delta.keys.end());
            transitions.push_back({{"snapshot",RefJson(ref)},{"changedPaths",delta.keys.size()}});
            previous=next;refs.push_back(ref);
        }
        if(!nextPath.empty())
        {
            Outside(scope,nextPath);
            Check(SafePath(nextPath)&&!paths.contains(Lower(nextPath)),"coordination_reference_duplicate");
        }
        const auto live=Snapshot(root,scopeRef.path,scopeRef.digest);const auto latest=Validate(live,root);
        const auto step=Compare(previous,latest);touched.insert(step.keys.begin(),step.keys.end());
        const auto net=Compare(initial,latest);
        Json reverted=Json::array();for(const auto& k:touched)if(!net.keys.contains(k))reverted.push_back(k);
        bool configure=false,compile=false,manual=false;std::size_t source=0,header=0,cmake=0,other=0;
        for(const auto& row:net.rows)
        {
            const auto kind=Text(row.at("kind"),16);
            if(kind=="cmake"){++cmake;configure=true;compile=true;}
            else if(kind=="source"){++source;compile=true;if(row.at("change")!="changed"||row.at("before").at("path")!=row.at("after").at("path"))configure=true;}
            else if(kind=="header"){++header;compile=true;}
            else{++other;manual=true;}
        }
        // Recheck saved evidence after live observation, not a continuous pin.
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"coordination_manifest_changed");
        (void)Read(post,scopeRef,ManifestCap);(void)Read(post,baselineRef,OutputCap);
        for(const auto& ref:refs)(void)Read(post,ref,OutputCap);
        const auto liveBytes=live.dump();Json checkpoint=nullptr;
        if(!nextPath.empty())
        {
            if(history.size()==8)checkpoint={{"status","history_full"}};
            else
            {
                auto next=m;next["observations"].push_back(RefJson({nextPath,Hash(liveBytes)}));
                const auto bytes=next.dump();
                Check(bytes.size()<=ManifestCap,"coordination_manifest_bound");
                checkpoint={{"status","prepared"},{"observation",RefJson({nextPath,Hash(liveBytes)})},
                    {"manifestBytes",bytes},{"manifestBlake3",Hash(bytes)},{"publicationPerformed",false}};
            }
        }
        Json out={{"format","workspace-change-coordination-result-v1"},{"status",net.rows.empty()?"no_net_change":"pending_review"},
            {"exitCode",0},{"workspace",Key(root)},{"manifestBlake3",digest},{"scope",RefJson(scopeRef)},
            {"baseline",RefJson(baselineRef)},{"observations",transitions},{"liveTransitionPaths",step.keys.size()},
            {"observedTouchedPaths",touched.size()},{"revertedPaths",reverted},{"pending",net.rows},
            {"counts",{{"source",source},{"header",header},{"cmake",cmake},{"other",other}}},
            {"advisory",{{"considerCMakeReconciliation",configure},{"considerBuild",compile},{"requiresManualClassification",manual}}},
            {"liveSnapshotBytes",liveBytes},{"liveSnapshotBlake3",Hash(liveBytes)},{"nextCheckpoint",checkpoint},
            {"baselineAdvanced",false},{"qualificationRequiredBeforeBaselineAdvance",true},{"continuousObservation",false},
            {"executionAuthority",false},{"approvalAuthority",false},{"workspaceChanged",false}};
        Check(out.dump().size()<=OutputCap,"output_bound");return out;
    }
}
