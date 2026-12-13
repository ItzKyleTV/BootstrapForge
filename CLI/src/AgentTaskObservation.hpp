// WA-09a: durable cooperative task milestones, not a background worker.
namespace AgentTaskObservation
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    using CaptureTransaction::Handle;
    constexpr std::size_t LogCap=AgentTaskRunner::TaskOutputCap+1024*1024;
        constexpr std::size_t RecordCap=2+2*AgentTaskRunner::StageCap+1+
        CaptureTransaction::ObservedProcessCap*(2+CaptureTransaction::ObservedPrefixCap/CaptureTransaction::ObservedChunk);
    constexpr std::string_view Directory="out/agent-observations";
    struct Selection{Ref task;std::string run,path,digest,workspace;};
    Selection Select(const Path& root,const std::string& manifest,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"observation_manifest_digest");
        const auto j=Parse(raw);Keys(j,{"format","workspace","task","runId","authorizeTask"});
        Check(j.at("format")=="agent-task-observation-v1"&&j.at("workspace")==Key(root),"observation_workspace");
        auto task=DecodeRef(j.at("task"));auto run=Text(j.at("runId"),64);
        Check(Hex(run)&&j.at("authorizeTask")==task.digest&&Lower(task.path)!=Lower(manifest)&&
            !Lower(task.path).starts_with(std::string(Directory)+"/")&&!Lower(manifest).starts_with(std::string(Directory)+"/"),"observation_selection");
        return {task,run,std::string(Directory)+"/"+run+".jsonl",digest,Key(root)};
    }
    bool Ordinary(HANDLE h)
    {
        BY_HANDLE_FILE_INFORMATION i{};
        return GetFileType(h)==FILE_TYPE_DISK&&GetFileInformationByHandle(h,&i)&&i.nNumberOfLinks==1&&
            !(i.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
    }
    struct Writer
    {
        Handle file;const Selection& s;std::string previous;std::size_t sequence=0,bytes=0;bool poisoned=false;
        Writer(const Path& root,const Selection& selected):s(selected),previous(s.digest)
        {
            file.Reset(CreateFileW((root/Path(s.path)).c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            Check(file.Valid()&&Ordinary(file.value),"observation_create_new");
        }
        void Append(const Json& event)
        {
            Check(!poisoned&&sequence<RecordCap,"observation_record_bound");
            poisoned=true;
            const Json record={{"format","agent-task-progress-record-v1"},{"runId",s.run},{"selectionBlake3",s.digest},
                {"sequence",sequence},{"previousBlake3",previous},{"event",event}};
            const auto hash=Hash(record.dump());
            const auto line=Json{{"record",record},{"blake3",hash}}.dump()+"\n";
            Check(line.size()<=LogCap-bytes,"observation_log_bound");
            for(std::size_t pos=0;pos<line.size();)
            {
                DWORD written=0;
                Check(WriteFile(file.value,line.data()+pos,static_cast<DWORD>(std::min<std::size_t>(65536,line.size()-pos)),&written,nullptr)&&written,
                    "observation_write_uncertain");
                pos+=written;
            }
            Check(FlushFileBuffers(file.value),"observation_flush_uncertain");
            bytes+=line.size();previous=hash;++sequence;poisoned=false;
        }
    };
    Json Execute(const Path& root,const std::string& manifest,const std::string& digest,const std::string& authorized)
    {
        Check(digest==authorized,"observation_authorization");
        const auto s=Select(root,manifest,digest);
        Reader reader{root};(void)Read(reader,s.task,ManifestCap);
        Json result;
        Check(Gen::WithPinnedInspectionWorkspace(root/Path(Directory),[&]{
            Writer writer(root,s);
            writer.Append({{"type","opened"},{"task",RefJson(s.task)}});
            const auto guard=[&]{Reader fresh{root};Check(Hash(fresh.Read(manifest,ManifestCap))==digest,"observation_manifest_changed");};
            CaptureTransaction::ProcessObserver process{[&](const Json& event){writer.Append(event);}};
            CaptureTransaction::ProcessObservationScope scope(process);
            result=AgentTaskRunner::Run(root,s.task.path,s.task.digest,s.task.digest,[&](const Json& event){
                Reader fresh{root};Check(Hash(fresh.Read(manifest,ManifestCap))==digest,"observation_manifest_changed");
                writer.Append(event);
            },guard);
            Reader fresh{root};Check(Hash(fresh.Read(manifest,ManifestCap))==digest,"observation_manifest_changed");
            writer.Append({{"type","terminal"},{"receiptBlake3",Hash(result.dump())},{"receipt",result}});
            return true;
        }),"observation_directory_unavailable");
        return result;
    }
    std::string ReadLog(const Path& root,const Selection& s,bool& exists)
    {
        const auto profile=WorkflowMetrics::active;
        const auto start=profile?WorkflowMetrics::Clock::now():WorkflowMetrics::Clock::time_point{};
        std::string raw;
        Check(Gen::WithPinnedInspectionWorkspace(root/Path(Directory),[&]{
            Handle file(CreateFileW((root/Path(s.path)).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            if(!file.Valid()){Check(GetLastError()==ERROR_FILE_NOT_FOUND,"observation_read_unavailable");return true;}
            exists=true;LARGE_INTEGER size{};
            Check(Ordinary(file.value)&&GetFileSizeEx(file.value,&size)&&size.QuadPart>=0&&
                static_cast<std::uint64_t>(size.QuadPart)<=LogCap,"observation_file_bound");
            raw.resize(static_cast<std::size_t>(size.QuadPart));
            for(std::size_t pos=0;pos<raw.size();)
            {
                DWORD got=0;
                Check(ReadFile(file.value,raw.data()+pos,static_cast<DWORD>(std::min<std::size_t>(65536,raw.size()-pos)),&got,nullptr)&&got,
                    "observation_read_changed");
                pos+=got;
            }
            return true;
        }),"observation_directory_unavailable");
        if(profile&&exists)profile->Read(s.path,raw.size(),WorkflowMetrics::Ns(start),true);
        return raw;
    }
    Json Summary(Json row){row.erase("receiptBytes");return row;}
    std::string DecodeProcessHex(const Json& value,std::size_t count)
    {
        const auto hex=Text(value,2*CaptureTransaction::ObservedChunk);
        Check(hex.size()==2*count&&hex.find_first_not_of("0123456789abcdef")==hex.npos,"observation_process_hex");
        std::string bytes;bytes.reserve(count);
        const auto nibble=[](char c){return c<='9'?c-'0':c-'a'+10;};
        for(std::size_t i=0;i<hex.size();i+=2)bytes+=static_cast<char>(16*nibble(hex[i])+nibble(hex[i+1]));
        return bytes;
    }
    Json Decode(const Selection& s,std::string_view raw,bool exists,const std::string& cursor,const std::string& mode)
    {
        std::string previous=s.digest,next=cursor;std::size_t seq=0,stages=0,finished=0,matched=0,skipped=0;
        bool found=cursor=="start",begun=false,active=false,terminal=false,torn=false,stopped=false;
        Json rows=Json::array(),events=Json::array(),receipt=nullptr,terminalInfo=nullptr,activeId=nullptr,activeOperation=nullptr;
        std::size_t processCount=0,processFinished=0,prefixTotal=0;
        bool processActive=false;std::string prefix;
        Json processIdentity=nullptr;
        for(std::size_t pos=0;pos<raw.size();)
        {
            const auto end=raw.find('\n',pos);
            if(end==raw.npos){torn=true;break;}
            Check(!terminal&&seq<RecordCap,"observation_record_order");
            const auto line=raw.substr(pos,end-pos);const auto wire=Parse(line,32,400000);
            Keys(wire,{"record","blake3"});const auto& r=wire.at("record");
            Keys(r,{"format","runId","selectionBlake3","sequence","previousBlake3","event"});
            const auto h=Text(wire.at("blake3"),64);
            Check(wire.dump()==line&&Hex(h)&&Hash(r.dump())==h&&r.at("format")=="agent-task-progress-record-v1"&&
                r.at("runId")==s.run&&r.at("selectionBlake3")==s.digest&&r.at("sequence")==seq&&r.at("previousBlake3")==previous,
                "observation_chain");
            auto event=r.at("event");const auto type=Text(event.at("type"),32);
            if(seq==0)
            {
                Keys(event,{"type","task"});
                Check(type=="opened"&&event.at("task")==RefJson(s.task),"observation_opened");
            }
            else if(type=="begin")
            {
                Keys(event,{"type","stageCount"});
                Check(seq==1&&!begun&&event.at("stageCount").is_number_unsigned(),"observation_begin");
                stages=event.at("stageCount").get<std::size_t>();Check(stages>0&&stages<=AgentTaskRunner::StageCap,"observation_begin");begun=true;
            }
            else if(type=="stage_started")
            {
                Keys(event,{"type","index","id","operation"});
                Check(begun&&!active&&finished<stages&&event.at("index")==finished&&
                    AgentTaskRunner::Identifier(Text(event.at("id"),64)),"observation_stage_order");
                active=true;activeId=event.at("id");activeOperation=event.at("operation");
            }
            else if(type=="process_started")
            {
                Keys(event,{"type","process","pid","creationFiletime","image","timeoutMilliseconds","jobAssigned"});
                const auto stamp=Text(event.at("creationFiletime"),20);
                Check(active&&!stopped&&!processActive&&processCount<CaptureTransaction::ObservedProcessCap&&event.at("process")==processCount&&
                    event.at("pid").is_number_unsigned()&&event.at("pid").get<std::uint64_t>()>0&&
                    stamp.find_first_not_of("0123456789")==stamp.npos&&stamp.find_first_not_of('0')!=stamp.npos&&event.at("jobAssigned")==true,
                    "observation_process_order");
                Keys(event.at("image"),{"path","blake3","bytes"});
                Check(LocalAbsolute(Text(event.at("image").at("path")))&&Hex(Text(event.at("image").at("blake3"),64))&&
                    event.at("image").at("bytes").is_number_unsigned()&&event.at("image").at("bytes").get<std::uint64_t>()>0&&
                    event.at("timeoutMilliseconds").is_number_unsigned()&&event.at("timeoutMilliseconds").get<std::uint64_t>()>0,"observation_process_identity");
                ++processCount;processActive=true;prefix.clear();processIdentity=event;
            }
            else if(type=="process_output")
            {
                Keys(event,{"type","process","offset","byteCount","blake3","hex"});
                Check(processActive&&event.at("process")==processCount-1&&event.at("offset")==prefix.size()&&
                    event.at("byteCount").is_number_unsigned(),"observation_process_offset");
                const auto count=event.at("byteCount").get<std::size_t>();
                Check(count>0&&count<=CaptureTransaction::ObservedChunk&&count<=CaptureTransaction::ObservedPrefixCap-prefix.size()&&
                    prefix.size()%CaptureTransaction::ObservedChunk==0,"observation_process_bound");
                const auto bytes=DecodeProcessHex(event.at("hex"),count);
                Check(Hash(bytes)==event.at("blake3").get<std::string>(),"observation_process_output_digest");
                prefix+=bytes;prefixTotal+=count;
                if(mode=="summary")event.erase("hex");
            }
            else if(type=="process_finished")
            {
                Keys(event,{"type","process","rootExitCode","jobQuiescent","reason","observedLogBytes","observedLogBlake3",
                    "prefixBytes","prefixBlake3","prefixTruncated","pipeCaptureComplete"});
                Check(processActive&&event.at("process")==processCount-1&&event.at("prefixBytes")==prefix.size()&&
                    event.at("prefixBlake3")==Hash(prefix)&&event.at("observedLogBytes").is_number_unsigned()&&event.at("jobQuiescent").is_boolean(),
                    "observation_process_finish");
                const auto count=event.at("observedLogBytes").get<std::size_t>();
                Check(count<=CaptureTransaction::LogCap&&prefix.size()==std::min(count,CaptureTransaction::ObservedPrefixCap)&&
                    event.at("prefixTruncated")==(count>prefix.size())&&Hex(Text(event.at("observedLogBlake3"),64))&&
                    (count>prefix.size()||event.at("observedLogBlake3")==Hash(prefix))&&
                    (event.at("reason").is_null()?(event.at("rootExitCode").is_number_unsigned()&&event.at("jobQuiescent")==true&&event.at("pipeCaptureComplete")==true):
                        (event.at("reason").is_string()&&event.at("rootExitCode").is_null()&&event.at("pipeCaptureComplete")==false)),
                    "observation_process_finish");
                ++processFinished;processActive=false;processIdentity=nullptr;
            }
            else if(type=="stage_finished")
            {
                Keys(event,{"type","index","summary"});
                const auto& row=event.at("summary");
                Check(begun&&active&&!processActive&&event.at("index")==finished&&row.at("id")==activeId&&row.at("operation")==activeOperation&&
                    (row.at("state")=="matched"||row.at("state")=="stopped"||row.at("state")=="skipped")&&!row.contains("receiptBytes"),"observation_stage_order");
                Check(stopped?row.at("state")=="skipped":row.at("state")!="skipped","observation_stage_state");
                if(row.at("state")=="matched")++matched;
                else if(row.at("state")=="skipped")++skipped;
                else stopped=true;
                rows.push_back(row);++finished;active=false;
            }
            else if(type=="terminal")
            {
                Keys(event,{"type","receiptBlake3","receipt"});
                const auto& result=event.at("receipt");const auto bytes=result.dump();
                Check(begun&&!active&&finished==stages&&bytes.size()<=AgentTaskRunner::TaskOutputCap&&Hash(bytes)==event.at("receiptBlake3").get<std::string>()&&
                    result.at("format")=="agent-task-run-result-v1"&&result.at("manifestBlake3")==s.task.digest&&
                                        result.at("workspace")==s.workspace&&result.at("stageCount")==stages&&result.at("stageReceipts").size()==stages&&
                    result.at("matchedStages")==matched&&result.at("skippedStages")==skipped&&
                    result.at("status")== (stopped?"stopped":"completed")&&
                    ((result.at("status")=="completed"&&result.at("exitCode")==0)||(result.at("status")=="stopped"&&result.at("exitCode")==8)),
                    "observation_terminal_binding");
                for(std::size_t i=0;i<stages;++i)Check(Summary(result.at("stageReceipts")[i])==rows[i],"observation_terminal_stage");
                terminal=true;terminalInfo={{"status",result.at("status")},{"exitCode",result.at("exitCode")},{"receiptBlake3",event.at("receiptBlake3")},{"receiptByteCount",bytes.size()}};
                event.erase("receipt");event["receiptByteCount"]=bytes.size();
                if(mode=="full")receipt=bytes;
            }
            else throw Refusal{"observation_event"};
            if(found){events.push_back({{"sequence",seq},{"blake3",h},{"event",event}});next=h;}
            if(h==cursor){found=true;next=h;}
            previous=h;++seq;pos=end+1;
        }
        Check(found,"observation_cursor_unavailable");
        Check(!terminal||!torn,"observation_terminal_tail");
        return {{"format","agent-task-observation-result-v1"},{"status",terminal?"terminal_observed":exists?"incomplete":"not_started"},
            {"exitCode",0},{"runId",s.run},{"selectionBlake3",s.digest},{"task",RefJson(s.task)},{"logPath",s.path},
            {"nextCursor",next},{"records",events},{"totalRecords",seq},{"trailingIncompleteRecord",torn},{"terminal",terminalInfo},
            {"receiptBytes",receipt},{"processCount",processCount},{"finishedProcesses",processFinished},{"observedPrefixBytes",prefixTotal},{"activeProcess",processIdentity},{"logBytesRead",raw.size()},{"processLivenessVerified",false},{"executionAuthenticated",false},
            {"automaticResume",false},{"approvalAuthority",false}};
    }
    Json Observe(const Path& root,const std::string& manifest,const std::string& digest,const std::string& cursor,unsigned wait,const std::string& mode)
    {
        Check(cursor=="start"||Hex(cursor),"observation_cursor");
        const auto s=Select(root,manifest,digest);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(wait);
        std::uint64_t totalRead=0;unsigned attempts=0;
        for(;;)
        {
            bool exists=false;const auto raw=ReadLog(root,s,exists);auto result=Decode(s,raw,exists,cursor,mode);
            totalRead+=raw.size();++attempts;
            result["totalLogBytesRead"]=totalRead;result["readAttempts"]=attempts;
            if(!result.at("records").empty()||result.at("status")=="terminal_observed"||std::chrono::steady_clock::now()>=deadline)
            {
                Reader reader{root};Check(Hash(reader.Read(manifest,ManifestCap))==digest,"observation_manifest_changed");
                return result;
            }
            Sleep(50);
        }
    }
}
