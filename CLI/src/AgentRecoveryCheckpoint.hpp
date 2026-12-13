// WA-13: explicit revision preparation and no-replace publication.
// No active-head update, implicit pruning, or trusted approval attestation.
namespace RecoveryCheckpoint
{
    constexpr std::string_view Directory="out/agent-checkpoints";
    struct Ref{std::string path,hash;};
    Ref DecodeRef(const Json& j)
    {
        Keys(j,{"path","blake3"});
        Ref r{Text(j,"path"),Text(j,"blake3",64)};
        Require(SafePath(r.path)&&Hex(r.hash),"checkpoint_reference");return r;
    }
    Json RefJson(const Ref& r){return {{"path",r.path},{"blake3",r.hash}};}
    std::string ReadRef(const Path& root,const Ref& r)
    {
        auto raw=Read(root,r.path,WireCap);
        Require(Digest(raw)==r.hash,"checkpoint_reference_changed");return raw;
    }
    struct Handle
    {
        HANDLE value=INVALID_HANDLE_VALUE;
        explicit Handle(HANDLE h):value(h){}
        ~Handle(){if(value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
        Handle(const Handle&)=delete;
        bool Valid()const{return value!=INVALID_HANDLE_VALUE;}
    };
    bool Ordinary(HANDLE h)
    {
        BY_HANDLE_FILE_INFORMATION i{};
        return GetFileType(h)==FILE_TYPE_DISK&&GetFileInformationByHandle(h,&i)&&i.nNumberOfLinks==1&&
            !(i.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
    }
    bool Missing(const Path& path)
    {
        const auto a=GetFileAttributesW(path.c_str());
        return a==INVALID_FILE_ATTRIBUTES&&GetLastError()==ERROR_FILE_NOT_FOUND;
    }
    std::map<std::string,Json> Evidence(const Json& j)
    {
        std::map<std::string,Json> out;
        for(const auto& row:j.at("evidence"))out.emplace(Lower(Text(row,"id",96)),row);
        return out;
    }
    std::map<std::string,Json> Records(const Json& j)
    {
        std::map<std::string,Json> out;
        out.emplace(Lower(Text(j.at("currentTask"),"id",96)),j.at("currentTask"));
        for(const auto field:{"nextTasks","blockers","decisions"})
            for(const auto& row:j.at(field))out.emplace(Lower(Text(row,"id",96)),row);
        return out;
    }
    std::set<std::string> Retired(const Json& rows,std::size_t cap)
    {
        Require(rows.is_array()&&rows.size()<=cap,"checkpoint_retirement_bound");
        std::set<std::string> ids;
        for(const auto& x:rows)
        {
            const auto id=x.get<std::string>();
            Require(Name(id)&&ids.insert(id).second,"checkpoint_retirement_identity");
        }
        return ids;
    }
    std::string WorkspaceKey(const Path& root)
    {
        const auto raw=root.generic_u8string();return Lower(std::string(raw.begin(),raw.end()));
    }
    std::map<std::string,std::string> RecordGroups(const Json& j)
    {
        std::map<std::string,std::string> out;
        out.emplace(Lower(Text(j.at("currentTask"),"id",96)),"currentTask");
        for(const auto field:{"nextTasks","blockers","decisions"})
            for(const auto& row:j.at(field))out.emplace(Lower(Text(row,"id",96)),field);
        return out;
    }
    struct Selection
    {
        Ref manifest,previous,draft,archive,published;
        std::uint64_t revision=0;
        std::string previousBytes,draftBytes;
        Json prepared;
    };
    Selection Prepare(const Path& root,const std::string& path,const std::string& digest,bool absent)
    {
        Selection s;s.manifest={path,digest};
        const auto m=ParseWire(ReadRef(root,s.manifest));
        Keys(m,{"format","previous","draft","expectedRevision","retireEvidence","retireRecords"});
        Require(m.at("format")=="agent-recovery-checkpoint-selection-v1"&&m.at("expectedRevision").is_number_unsigned(),"checkpoint_format");
        s.previous=DecodeRef(m.at("previous"));s.draft=DecodeRef(m.at("draft"));
        s.revision=m.at("expectedRevision").get<std::uint64_t>();
        Require(s.revision>0&&s.revision<std::numeric_limits<std::uint64_t>::max(),"checkpoint_revision");
        const auto stem=std::string(Directory)+"/revision-"+std::to_string(s.revision+1);
        s.archive={stem+"-previous.json",s.previous.hash};s.published={stem+".json",s.draft.hash};
        std::set<std::string> reserved;
        for(const auto& p:{s.manifest.path,s.previous.path,s.draft.path,s.archive.path,s.published.path,s.archive.path+".pending",s.published.path+".pending"})
            Require(reserved.insert(Lower(p)).second,"checkpoint_alias");
        s.previousBytes=ReadRef(root,s.previous);s.draftBytes=ReadRef(root,s.draft);
        const auto old=ParseWire(s.previousBytes),next=ParseWire(s.draftBytes);
        // Validate previous shape and observe any stale evidence without pretending it is current.
        const auto prior=RecoveryBytes(root,s.previous.path,s.previous.hash,s.previousBytes);
        Require(prior.at("revision")==s.revision&&next.at("revision").is_number_unsigned()&&
            next.at("revision")==s.revision+1&&next.at("project")==old.at("project"),"checkpoint_revision_binding");
        const auto candidate=RecoveryBytes(root,s.published.path,s.draft.hash,s.draftBytes,s.archive.path,s.previousBytes);
        Require(candidate.at("exitCode")==0,"checkpoint_candidate_evidence");
        auto priorEvidence=Evidence(old),newEvidence=Evidence(next);
        auto priorRecords=Records(old),newRecords=Records(next);
        std::set<std::string> retiredEvidence,retiredRecords;
        const auto priorGroups=RecordGroups(old),nextGroups=RecordGroups(next);
        Json evidenceChanges=Json::array(),removedRecords=Json::array(),recordChanges=Json::array();
        for(const auto& [id,row]:priorEvidence)
        {
            const auto rel=Lower(Text(row,"path"));
            Require(rel!=Lower(s.archive.path)&&rel!=Lower(s.published.path)&&
                rel!=Lower(s.archive.path+".pending")&&rel!=Lower(s.published.path+".pending"),"checkpoint_prior_destination_alias");
        }
        for(const auto& [id,row]:newRecords)
        {
            const auto it=priorRecords.find(id);
            if(it==priorRecords.end())
                recordChanges.push_back({{"change","added"},{"id",row.at("id")},{"group",nextGroups.at(id)},{"blake3",Digest(row.dump())}});
            else if(it->second!=row||priorGroups.at(id)!=nextGroups.at(id))
                recordChanges.push_back({{"change","updated"},{"id",row.at("id")},{"previousGroup",priorGroups.at(id)},
                    {"group",nextGroups.at(id)},{"previousBlake3",Digest(it->second.dump())},{"blake3",Digest(row.dump())}});
        }
        bool archiveBound=false;
        for(const auto& [id,row]:newEvidence)
        {
            const auto rel=Text(row,"path"),hash=Text(row,"blake3",64);
            Require(!reserved.contains(Lower(rel))||rel==s.archive.path,"checkpoint_evidence_alias");
            if(rel==s.archive.path)
            {
                Require(!archiveBound&&hash==s.archive.hash,"checkpoint_archive_binding");archiveBound=true;
            }
            const auto it=priorEvidence.find(id);
            if(it==priorEvidence.end())evidenceChanges.push_back({{"change","added"},{"evidence",row}});
            else if(it->second!=row)evidenceChanges.push_back({{"change","replaced"},{"previous",it->second},{"evidence",row}});
        }
        Require(archiveBound,"checkpoint_archive_required");
        for(const auto& [id,row]:priorEvidence)
        {
            const auto it=newEvidence.find(id);
            if(it==newEvidence.end()||it->second!=row)
            {
                retiredEvidence.insert(Text(row,"id",96));
                if(it==newEvidence.end())evidenceChanges.push_back({{"change","removed"},{"previous",row}});
            }
        }
        for(const auto& [id,row]:priorRecords)if(!newRecords.contains(id))
        {
            retiredRecords.insert(Text(row,"id",96));removedRecords.push_back(row);
            recordChanges.push_back({{"change","removed"},{"id",row.at("id")},{"previousGroup",priorGroups.at(id)},{"previousBlake3",Digest(row.dump())}});
        }
        Require(retiredEvidence==Retired(m.at("retireEvidence"),EvidenceCap)&&
            retiredRecords==Retired(m.at("retireRecords"),1+3*RowCap),"checkpoint_retirement_mismatch");
        Require(Gen::WithPinnedInspectionWorkspace(root/Path(Directory),[&]{
            if(absent)for(const auto& p:{s.archive.path,s.published.path,s.archive.path+".pending",s.published.path+".pending"})
                Require(Missing(root/Path(p)),"checkpoint_destination_exists");
            return true;
        }),"checkpoint_directory_unavailable");
        // The exact prepared result is independently reproducible.
        s.prepared={{"format","agent-recovery-checkpoint-preparation-v1"},{"status","ready_for_publication"},{"exitCode",0},
            {"selectionBlake3",digest},{"workspace",WorkspaceKey(root)},{"project",old.at("project")},{"previousRevision",s.revision},{"revision",s.revision+1},
            {"previous",RefJson(s.previous)},{"draft",RefJson(s.draft)},{"archive",RefJson(s.archive)},{"published",RefJson(s.published)},
            {"previousCounts",prior.at("counts")},{"candidateCounts",candidate.at("counts")},
            {"evidenceChanges",evidenceChanges},{"recordChanges",recordChanges},{"removedRecords",removedRecords},{"currentTask",next.at("currentTask")},
            {"publicationStarted",false},{"archivePublished",false},{"checkpointPublished",false},{"activeHeadChanged",false},
            {"approvalAuthority",false},{"snapshotOriginAuthenticated",false}};
        Require(s.prepared.dump().size()<=OutputCap,"checkpoint_preparation_bound");
        (void)ReadRef(root,s.manifest);
        Require(ReadRef(root,s.previous)==s.previousBytes&&ReadRef(root,s.draft)==s.draftBytes,"checkpoint_reference_changed");
        return s;
    }
    // A native pinned parent plus a read-sharing-only ordinary handle protects
    // each selected input against replacement and writes during publication.
    bool PinInputs(const Path& root,const std::vector<Ref>& refs,std::size_t i,const std::function<bool()>& fn)
    {
        if(i==refs.size())return fn();
        const auto& r=refs[i];const auto p=root/Path(r.path);
        return Gen::WithPinnedInspectionWorkspace(p.parent_path(),[&]{
            Handle h(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            Require(h.Valid()&&Ordinary(h.value),"checkpoint_input_pin");
            (void)ReadRef(root,r);
            return PinInputs(root,refs,i+1,fn);
        });
    }
    void Publish(const Path& root,const Ref& r,const std::string& bytes)
    {
        const auto dest=root/Path(r.path),pending=root/Path(r.path+".pending");
        const auto target=dest.wstring();
        std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO)+(target.size()+1)*sizeof(wchar_t),std::byte{0});
        auto* rename=reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        rename->ReplaceIfExists=FALSE;rename->RootDirectory=nullptr;
        rename->FileNameLength=static_cast<DWORD>(target.size()*sizeof(wchar_t));
        std::copy(target.begin(),target.end(),rename->FileName);
        {
            Handle h(CreateFileW(pending.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH,nullptr));
            Require(h.Valid(),"checkpoint_stage_collision_or_unavailable");
            DWORD n=0;LARGE_INTEGER zero{};std::string readback(bytes.size(),'\0');
            Require(Ordinary(h.value)&&WriteFile(h.value,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&
                n==bytes.size()&&FlushFileBuffers(h.value)&&SetFilePointerEx(h.value,zero,nullptr,FILE_BEGIN),"checkpoint_publication_uncertain");
            n=0;
            Require(ReadFile(h.value,readback.data(),static_cast<DWORD>(readback.size()),&n,nullptr)&&n==readback.size()&&
                readback==bytes&&Ordinary(h.value),"checkpoint_publication_uncertain");
            Require(SetFileInformationByHandle(h.value,FileRenameInfo,rename,static_cast<DWORD>(buffer.size()))&&
                FlushFileBuffers(h.value),"checkpoint_publication_uncertain");
        }
        Require(ReadRef(root,r)==bytes,"checkpoint_publication_uncertain");
    }
    Json Run(const Path& root,const std::string& path,const std::string& digest,bool publish,const std::string& preparation)
    {
        const auto s=Prepare(root,path,digest,true);
        if(!publish)
        {
            const auto again=Prepare(root,path,digest,true);
            Require(again.prepared==s.prepared,"checkpoint_preparation_changed");return s.prepared;
        }
        Require(Digest(s.prepared.dump())==preparation,"checkpoint_preparation_digest");
        Json out={{"format","agent-recovery-checkpoint-publication-v1"},{"status","publication_failed"},{"exitCode",8},
            {"selectionBlake3",digest},{"workspace",WorkspaceKey(root)},{"preparationBlake3",preparation},{"revision",s.revision+1},
            {"previous",RefJson(s.previous)},{"archive",RefJson(s.archive)},{"published",RefJson(s.published)},
            {"publicationStarted",false},{"archivePublished",false},{"checkpointPublished",false},{"activeHeadChanged",false},
            {"residualArtifactPossible",false},{"approvalAuthority",false},{"snapshotOriginAuthenticated",false}};
        try
        {
            Require(PinInputs(root,{s.manifest,s.previous,s.draft},0,[&]{
                return Gen::WithPinnedInspectionWorkspace(root/Path(Directory),[&]{
                    Require(Prepare(root,path,digest,true).prepared==s.prepared,"checkpoint_preparation_changed");
                    out["publicationStarted"]=true;
                    Publish(root,s.archive,s.previousBytes);out["archivePublished"]=true;
                    // Revalidate real archived bytes and current candidate evidence before publishing.
                    Require(ReadRef(root,s.archive)==s.previousBytes&&Prepare(root,path,digest,false).prepared==s.prepared,
                        "checkpoint_preparation_changed");
                    Publish(root,s.published,s.draftBytes);out["checkpointPublished"]=true;
                    const auto verified=Recovery(root,s.published.path,s.published.hash);
                    Require(verified.at("exitCode")==0&&ReadRef(root,s.archive)==s.previousBytes&&
                        ReadRef(root,s.published)==s.draftBytes,"checkpoint_publication_uncertain");
                    out["status"]="checkpoint_published";out["exitCode"]=0;return true;
                });
            }),"checkpoint_directory_unavailable");
        }
        catch(const Invalid& e){out["reason"]=e.Reason;out["residualArtifactPossible"]=out.at("publicationStarted");}
        catch(...){out["reason"]="checkpoint_publication_uncertain";out["residualArtifactPossible"]=out.at("publicationStarted");}
        return out;
    }
}
