// WA-10a: exact, incremental qualification evidence inventory.
// No tests are inferred, no files published, no historical authentication.
namespace AgentQualification
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    constexpr std::size_t FileCount=64,FileBudget=8*1024*1024,ObservationCount=2,ObservationBudget=8*1024*1024;
    bool Role(std::string_view role)
    {
        return role=="source"||role=="artifact"||role=="test_log"||role=="benchmark_report"||role=="documentation"||role=="evidence";
    }
    struct FileRow{std::string path,role,digest;std::size_t bytes;};
    FileRow DecodeFile(const Json& j)
    {
        Keys(j,{"path","role","blake3","bytes"});
        FileRow r{Text(j.at("path"),512),Text(j.at("role"),32),Text(j.at("blake3"),64),0};
        Check(SafePath(r.path)&&Role(r.role)&&Hex(r.digest)&&j.at("bytes").is_number_unsigned(),"qualification_file_row");
        r.bytes=j.at("bytes").get<std::size_t>();Check(r.bytes<=ReportCap,"qualification_file_bound");return r;
    }
    Json FileJson(const FileRow& r){return {{"path",r.path},{"role",r.role},{"blake3",r.digest},{"bytes",r.bytes}};}
    Json ValidateTask(const Path& root,const AgentTaskObservation::Selection& selected,const Json& observed)
    {
        Reader reader{root};
        const auto task=Parse(Read(reader,selected.task,ManifestCap));
        Keys(task,{"format","workspace","task","stages"});
        Check(task.at("format")=="agent-task-run-v1"&&task.at("workspace")==Key(root),"qualification_task_manifest");
        const auto raw=observed.at("receiptBytes").get<std::string>();
        const auto receipt=Parse(raw,32,400000);
        Check(receipt.dump()==raw&&receipt.at("task")==task.at("task")&&receipt.at("prevalidated")==true&&
            receipt.at("approvalAuthority")==false&&receipt.at("agentAuthenticated")==false&&receipt.at("automaticResume")==false,
            "qualification_task_receipt");
        const auto& stages=task.at("stages");const auto& rows=receipt.at("stageReceipts");
        Check(stages.is_array()&&!stages.empty()&&stages.size()<=AgentTaskRunner::StageCap&&rows.size()==stages.size(),"qualification_task_stages");
        std::size_t full=0,summary=0,missing=0;Json stageEvidence=Json::array();std::set<std::string> ids;
        for(std::size_t i=0;i<rows.size();++i)
        {
            const auto& s=stages[i];const auto& r=rows[i];
            Keys(s,{"id","operation","input","expectedStatus","resultMode","authorizeDispatch","authorizeNative"});
            Keys(r,{"id","operation","input","expectedStatus","state","nativeStatus","nativeExitCode","receiptBlake3",
                "receiptBytes","receiptByteCount","wallMilliseconds","reason"});
            const auto id=Text(s.at("id"),64),op=Text(s.at("operation"),32),expected=Text(s.at("expectedStatus"),64),mode=Text(s.at("resultMode"),16);
            const auto ref=DecodeRef(s.at("input"));
            Check(AgentTaskRunner::Identifier(id)&&ids.insert(Lower(id)).second&&AgentTaskRunner::Allowed(op,expected)&&
                (mode=="full"||mode=="summary")&&r.at("id")==id&&r.at("operation")==op&&r.at("input")==RefJson(ref)&&
                r.at("expectedStatus")==expected&&r.at("receiptByteCount").is_number_unsigned(),"qualification_stage_binding");
            const auto count=r.at("receiptByteCount").get<std::size_t>();
            Check(count<=OutputCap,"qualification_stage_bound");
            if(r.at("state")=="matched")
                Check(r.at("nativeStatus")==expected&&r.at("nativeExitCode")==0&&r.at("reason").is_null()&&count>0,"qualification_stage_status");
            if(r.at("receiptBlake3").is_null())
            {
                Check(count==0&&r.at("receiptBytes").is_null()&&r.at("nativeStatus").is_null()&&r.at("nativeExitCode").is_null()&&
                    r.at("state")!="matched","qualification_stage_missing");
                ++missing;
            }
            else
            {
                const auto digest=Text(r.at("receiptBlake3"),64);
                Check(Hex(digest)&&count>0&&r.at("state")!="skipped"&&r.at("nativeStatus").is_string()&&r.at("nativeExitCode").is_number_integer(),"qualification_stage_digest");
                if(mode=="full")
                {
                    const auto bytes=r.at("receiptBytes").get<std::string>();
                    Check(bytes.size()==count&&Hash(bytes)==digest,"qualification_stage_receipt_digest");
                    const auto native=Parse(bytes,32,400000);
                    Check(native.dump()==bytes&&native.at("status")==r.at("nativeStatus")&&native.at("exitCode")==r.at("nativeExitCode"),"qualification_stage_native_binding");
                    ++full;
                }
                else{Check(r.at("receiptBytes").is_null(),"qualification_stage_summary");++summary;}
            }
            auto row=r;row.erase("receiptBytes");row.erase("wallMilliseconds");stageEvidence.push_back(row);
        }
        return {{"task",RefJson(selected.task)},{"taskId",receipt.at("task")},{"status",receipt.at("status")},
            {"stageEvidence",stageEvidence},{"fullStageReceiptsVerified",full},{"summaryStageReceiptsUnverified",summary},{"missingStageReceipts",missing}};
    }
    struct Observed
    {
        Ref selection,task;
        std::string logPath,logDigest,terminalDigest;
        std::size_t logBytes=0;
        Json row;
    };
    Observed Observation(const Path& root,const Json& j,std::size_t& budget)
    {
        Keys(j,{"selection","terminalBlake3","expectedStatus"});
        const auto ref=DecodeRef(j.at("selection"));const auto expected=Text(j.at("terminalBlake3"),64),status=Text(j.at("expectedStatus"),16);
        Check(Hex(expected)&&(status=="completed"||status=="stopped"),"qualification_observation_selector");
        const auto selected=AgentTaskObservation::Select(root,ref.path,ref.digest);
        bool exists=false;const auto raw=AgentTaskObservation::ReadLog(root,selected,exists);
        Check(exists&&raw.size()<=ObservationBudget-budget,"qualification_observation_bound");budget+=raw.size();
        const auto o=AgentTaskObservation::Decode(selected,raw,exists,"start","full");
        Check(o.at("status")=="terminal_observed"&&o.at("terminal").at("receiptBlake3")==expected&&o.at("terminal").at("status")==status,"qualification_terminal_binding");
        auto row=ValidateTask(root,selected,o);
        const auto digest=Hash(raw);
        row["selection"]=RefJson(ref);row["logPath"]=selected.path;row["logBlake3"]=digest;row["logBytes"]=raw.size();
        row["terminalBlake3"]=expected;row["recordCount"]=o.at("totalRecords");row["processCount"]=o.at("processCount");
        return {ref,selected.task,selected.path,digest,expected,raw.size(),row};
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"qualification_manifest_digest");
        const auto m=Parse(raw);Keys(m,{"format","workspace","task","prior","files","observations"});
        Check(m.at("format")=="agent-qualification-selection-v1"&&m.at("workspace")==Key(root),"qualification_workspace");
        const auto task=Text(m.at("task"),64);Check(AgentTaskRunner::Identifier(task),"qualification_task");
        std::map<std::string,FileRow> previous;
        Json prior=nullptr;
        std::set<std::string> reserved{Lower(manifest)};
        if(!m.at("prior").is_null())
        {
            const auto p=DecodeRef(m.at("prior"));Check(reserved.insert(Lower(p.path)).second,"qualification_alias");
            const auto bytes=Read(reader,p,ReportCap);const auto old=Parse(bytes,32,400000);
            Keys(old,{"format","workspace","task","selectionBlake3","prior","files","observations","approvalAuthority","executionAuthenticated","fullQualificationEstablished"});
            Check(old.dump()==bytes&&old.at("format")=="agent-qualification-receipt-v1"&&old.at("workspace")==Key(root)&&old.at("task")==task&&
                old.at("approvalAuthority")==false&&old.at("executionAuthenticated")==false&&old.at("fullQualificationEstablished")==false&&
                Hex(Text(old.at("selectionBlake3"),64)),"qualification_prior_binding");
            Check(old.at("files").is_array()&&old.at("files").size()<=FileCount&&old.at("observations").is_array()&&old.at("observations").size()<=ObservationCount,"qualification_prior_bound");
            if(!old.at("prior").is_null())(void)DecodeRef(old.at("prior"));
            for(const auto& row:old.at("files"))
            {
                auto r=DecodeFile(row);const auto key=Lower(r.path);
                Check(previous.emplace(key,std::move(r)).second,"qualification_prior_duplicate");
            }
            prior=RefJson(p);
        }
        const auto& files=m.at("files");const auto& obs=m.at("observations");
        Check(files.is_array()&&files.size()<=FileCount&&obs.is_array()&&obs.size()<=ObservationCount&&(!files.empty()||!obs.empty()),"qualification_selection_bound");
        std::vector<Observed> observations;std::size_t logBytes=0;
        Json observedRows=Json::array(),observationSummaries=Json::array();
        for(const auto& row:obs)
        {
            auto o=Observation(root,row,logBytes);
            Check(reserved.insert(Lower(o.selection.path)).second&&reserved.insert(Lower(o.logPath)).second,"qualification_alias");
            // A shared immutable task manifest may appear in more than one observation.
            Check(Lower(o.task.path)!=Lower(manifest)&&(!prior.is_object()||Lower(o.task.path)!=Lower(Text(prior.at("path"),512))),"qualification_alias");
            auto summary=o.row;summary.erase("stageEvidence");
            observationSummaries.push_back(std::move(summary));
            observedRows.push_back(o.row);observations.push_back(std::move(o));
        }
        std::set<std::string> taskPaths;
        for(const auto& o:observations)
        {
            const auto key=Lower(o.task.path);
            Check(taskPaths.contains(key)||reserved.insert(key).second,"qualification_alias");
            taskPaths.insert(key);
        }
        std::vector<FileRow> current;std::size_t fileBytes=0,unchanged=0,added=0,replaced=0;
        Json all=Json::array(),changes=Json::array(),removed=Json::array();
        for(const auto& row:files)
        {
            Keys(row,{"path","role","expectBlake3"});
            FileRow r{Text(row.at("path"),512),Text(row.at("role"),32),{},0};const auto key=Lower(r.path);
            Check(SafePath(r.path)&&Role(r.role)&&reserved.insert(key).second,"qualification_file_selector");
            const auto old=previous.find(key);
            if(old!=previous.end())Check(old->second.path==r.path&&old->second.role==r.role,"qualification_prior_identity");
            const auto bytes=reader.Read(r.path,ReportCap);r.bytes=bytes.size();r.digest=Hash(bytes);
            Check(r.bytes<=FileBudget-fileBytes,"qualification_file_budget");fileBytes+=r.bytes;
            if(!row.at("expectBlake3").is_null())
            {
                const auto expected=Text(row.at("expectBlake3"),64);
                Check(Hex(expected)&&r.digest==expected,"qualification_file_changed");
            }
            else if(old!=previous.end())Check(r.digest==old->second.digest&&r.bytes==old->second.bytes,"qualification_retained_changed");
            if(old==previous.end()){++added;changes.push_back({{"change","added"},{"file",FileJson(r)}});}
            else
            {
                if(r.digest==old->second.digest&&r.bytes==old->second.bytes)++unchanged;
                else{++replaced;changes.push_back({{"change","replaced"},{"previous",FileJson(old->second)},{"file",FileJson(r)}});}
                previous.erase(old);
            }
            all.push_back(FileJson(r));current.push_back(std::move(r));
        }
        for(const auto& [key,row]:previous)removed.push_back(FileJson(row));
        // Fresh second endpoint observation; no cache hit substitutes for a live hash.
        Reader post{root};Check(Hash(post.Read(manifest,ManifestCap))==digest,"qualification_manifest_changed");
        if(!prior.is_null())(void)Read(post,DecodeRef(prior),ReportCap);
        for(const auto& r:current)
        {
            const auto bytes=post.Read(r.path,ReportCap);
            Check(bytes.size()==r.bytes&&Hash(bytes)==r.digest,"qualification_file_changed");
        }
        for(const auto& o:observations)
        {
            const auto selected=AgentTaskObservation::Select(root,o.selection.path,o.selection.digest);
            (void)Read(post,o.task,ManifestCap);
            bool exists=false;const auto bytes=AgentTaskObservation::ReadLog(root,selected,exists);
            Check(exists&&bytes.size()==o.logBytes&&Hash(bytes)==o.logDigest,"qualification_observation_changed");
        }
        const Json receipt={{"format","agent-qualification-receipt-v1"},{"workspace",Key(root)},{"task",task},{"selectionBlake3",digest},
            {"prior",prior},{"files",all},{"observations",observedRows},{"approvalAuthority",false},{"executionAuthenticated",false},{"fullQualificationEstablished",false}};
        const auto bytes=receipt.dump();Check(bytes.size()<=ReportCap,"qualification_receipt_bound");
        Json result={{"format","agent-qualification-result-v1"},{"status","evidence_matched"},{"exitCode",0},{"workspace",Key(root)},
            {"selectionBlake3",digest},{"receiptBlake3",Hash(bytes)},{"receiptByteCount",bytes.size()},{"receiptBytes",full?Json(bytes):Json(nullptr)},
            {"counts",{{"files",current.size()},{"unchanged",unchanged},{"added",added},{"replaced",replaced},{"omitted",removed.size()},{"observations",observations.size()}}},
            {"changes",changes},{"omitted",removed},{"observations",observationSummaries},
            {"selectedFileBytes",fileBytes},{"selectedObservationBytes",logBytes},
            {"freshEndpointChecks",2},{"approvalAuthority",false},{"executionAuthenticated",false},{"fullQualificationEstablished",false},{"workspaceChanged",false}};
        Check(result.dump().size()<=2*ReportCap,"qualification_output_bound");return result;
    }
}
