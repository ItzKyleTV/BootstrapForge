// ABA-01b.2a: explicit trusted incremental build, not a sandbox or approval service.
namespace CaptureTransaction
{
    using Clock=std::chrono::steady_clock;
    constexpr std::size_t LogCap=512*1024;
    struct Handle
    {
        HANDLE value=nullptr;
        explicit Handle(HANDLE h=nullptr):value(h){}
        ~Handle(){Reset();}
        Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
        bool Valid()const{return value&&value!=INVALID_HANDLE_VALUE;}
        void Reset(HANDLE h=nullptr){if(Valid())CloseHandle(value);value=h;}
    };
    struct Image
    {
        Path path;Handle file;std::string digest;std::uint64_t bytes=0;
        Image(const std::string& input,const std::string& expected,const char* leaf)
        {
            Check(LocalAbsolute(input)&&(expected.empty()||Hex(expected)),"transaction_image_path");
            std::error_code ec;path=std::filesystem::canonical(Path(input),ec);
            Check(!ec&&Key(path)==Key(Path(input))&&Lower(path.filename().string())==leaf&&
                GetDriveTypeW(path.root_path().c_str())==DRIVE_FIXED,"transaction_image_path");
            file.Reset(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            BY_HANDLE_FILE_INFORMATION info{};LARGE_INTEGER size{};
            Check(file.Valid()&&GetFileType(file.value)==FILE_TYPE_DISK&&GetFileInformationByHandle(file.value,&info)&&
                !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&GetFileSizeEx(file.value,&size)&&
                size.QuadPart>0&&size.QuadPart<=128*1024*1024,"transaction_image_unavailable");
            bytes=static_cast<std::uint64_t>(size.QuadPart);
            std::string data(static_cast<std::size_t>(bytes),'\0');
            for(std::size_t pos=0;pos<data.size();)
            {
                DWORD n=0;Check(ReadFile(file.value,data.data()+pos,static_cast<DWORD>(std::min<std::size_t>(65536,data.size()-pos)),&n,nullptr)&&n,"transaction_image_read");pos+=n;
            }
            digest=Hash(data);Check(expected.empty()||digest==expected,"transaction_image_digest");
        }
        Json Identity()const{return {{"path",Key(path)},{"blake3",digest},{"bytes",bytes}};}
    };
    std::wstring Quote(std::wstring_view text)
    {
        std::wstring result=L"\"";std::size_t slashes=0;
        for(auto c:text){if(c==L'\\'){++slashes;continue;}result.append(c==L'"'?slashes*2+1:slashes,L'\\');slashes=0;result.push_back(c);}
        result.append(slashes*2,L'\\');result.push_back(L'"');return result;
    }
    struct Attributes
    {
        LPPROC_THREAD_ATTRIBUTE_LIST value=nullptr;std::vector<std::byte> data;
        Attributes()
        {
            SIZE_T n=0;InitializeProcThreadAttributeList(nullptr,1,0,&n);Check(n>0,"transaction_attributes");
            data.resize(n);auto p=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(data.data());
            Check(InitializeProcThreadAttributeList(p,1,0,&n),"transaction_attributes");value=p;
        }
        ~Attributes(){if(value)DeleteProcThreadAttributeList(value);}
    };
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION Accounting(HANDLE job)
    {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
        Check(QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&a,sizeof(a),nullptr),"transaction_job_accounting");return a;
    }
    bool Cleanup(HANDLE job,HANDLE child)noexcept
    {
        (void)TerminateJobObject(job,1);const auto deadline=Clock::now()+std::chrono::seconds(5);
        do{JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
            if(QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&a,sizeof(a),nullptr)&&!a.ActiveProcesses&&WaitForSingleObject(child,0)==WAIT_OBJECT_0)return true;
            Sleep(2);}while(Clock::now()<deadline);return false;
    }
    // Explicitly scoped, synchronous observation of owned native processes.
    // No callback is installed for legacy execution.
    constexpr std::size_t ObservedProcessCap=16,ObservedPrefixCap=8192,ObservedChunk=2048;
    struct ProcessObserver
    {
        const std::function<void(const Json&)> emit;
        std::size_t count=0;
    };
    thread_local ProcessObserver* processObserver=nullptr;
    struct ProcessObservationScope
    {
        ProcessObserver* prior;
        explicit ProcessObservationScope(ProcessObserver& o):prior(processObserver){processObserver=&o;}
        ~ProcessObservationScope(){processObserver=prior;}
        ProcessObservationScope(const ProcessObservationScope&)=delete;
    };
    std::string ProcessHex(std::string_view bytes)
    {
        constexpr char digits[]="0123456789abcdef";std::string result;result.reserve(2*bytes.size());
        for(unsigned char c:bytes){result+=digits[c>>4];result+=digits[c&15];}return result;
    }
    Json ExecuteLiteral(const Path& root,const Image& image,const std::vector<std::wstring>& args,unsigned timeout,std::string* rawLog=nullptr,Json* telemetry=nullptr,Json* failureObservation=nullptr)
    {
        const auto observer=processObserver;
        if(observer)Check(observer->count<ObservedProcessCap,"observation_process_bound");
        auto command=Quote(image.path.wstring());for(const auto& a:args){command+=L" ";command+=Quote(a);}
        Check(command.size()<30000,"transaction_command_bound");
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        Handle input(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
        Handle read,write;HANDLE r=nullptr,w=nullptr;
        Check(input.Valid()&&CreatePipe(&r,&w,&sa,16384),"transaction_pipe");read.Reset(r);write.Reset(w);
        Check(SetHandleInformation(read.value,HANDLE_FLAG_INHERIT,0),"transaction_pipe");
        Handle job(CreateJobObjectW(nullptr,nullptr));Check(job.Valid(),"transaction_job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit=32;
        Check(SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits)),"transaction_job");
        Attributes attrs;HANDLE inherited[]={input.value,write.value};
        Check(UpdateProcThreadAttribute(attrs.value,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,inherited,sizeof(inherited),nullptr,nullptr),"transaction_attributes");
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput=input.value;si.StartupInfo.hStdOutput=write.value;si.StartupInfo.hStdError=write.value;si.lpAttributeList=attrs.value;
        PROCESS_INFORMATION pi{};const auto start=Clock::now();
        Check(CreateProcessW(image.path.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_SUSPENDED|CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,
            nullptr,root.c_str(),&si.StartupInfo,&pi),"transaction_launch");
        Handle child(pi.hProcess),thread(pi.hThread);
        if(!AssignProcessToJobObject(job.value,child.value))
        {
            (void)TerminateProcess(child.value,1);
            Check(WaitForSingleObject(child.value,5000)==WAIT_OBJECT_0,"transaction_assignment_cleanup_unconfirmed");
            throw Refusal{"transaction_job_assignment"};
        }
        write.Reset();input.Reset();
        std::string log;DWORD code=0;JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
        std::size_t emitted=0,number=0;bool announced=false,ended=false;
        const auto emitOutput=[&](bool flush){
            if(!observer||!announced)return;
            const auto limit=std::min(log.size(),ObservedPrefixCap);
            while(emitted<limit&&(flush||limit-emitted>=ObservedChunk))
            {
                const auto part=std::string_view(log).substr(emitted,std::min(ObservedChunk,limit-emitted));
                observer->emit({{"type","process_output"},{"process",number},{"offset",emitted},{"byteCount",part.size()},
                    {"blake3",Hash(part)},{"hex",ProcessHex(part)}});
                emitted+=part.size();
            }
        };
        const auto finish=[&](bool clean,const char* reason,Json exit){
            if(!announced)return;
            emitOutput(true);
            observer->emit({{"type","process_finished"},{"process",number},{"rootExitCode",exit},
                {"jobQuiescent",clean},{"reason",reason?Json(reason):Json(nullptr)},
                {"observedLogBytes",log.size()},{"observedLogBlake3",Hash(log)},
                {"prefixBytes",emitted},{"prefixBlake3",Hash(std::string_view(log).substr(0,emitted))},
                {"prefixTruncated",emitted<log.size()},{"pipeCaptureComplete",reason==nullptr}});
        };
        try
        {
            if(observer)
            {
                FILETIME created{},exited{},kernel{},user{};
                Check(GetProcessTimes(child.value,&created,&exited,&kernel,&user),"observation_process_identity");
                ULARGE_INTEGER stamp{};stamp.LowPart=created.dwLowDateTime;stamp.HighPart=created.dwHighDateTime;
                number=observer->count++;
                observer->emit({{"type","process_started"},{"process",number},{"pid",pi.dwProcessId},
                    {"creationFiletime",std::to_string(stamp.QuadPart)},{"image",image.Identity()},
                    {"timeoutMilliseconds",timeout},{"jobAssigned",true}});
                announced=true;
            }
            Check(ResumeThread(thread.value)!=DWORD(-1),"transaction_resume");thread.Reset();
            do
            {
                Check(Clock::now()-start<std::chrono::milliseconds(timeout),"transaction_timeout");
                DWORD available=0;
                if(!ended&&!PeekNamedPipe(read.value,nullptr,0,nullptr,&available,nullptr))
                {Check(GetLastError()==ERROR_BROKEN_PIPE,"transaction_log_read");ended=true;}
                if(available)
                {
                    std::array<char,4096> buffer{};DWORD got=0;
                    Check(ReadFile(read.value,buffer.data(),std::min<DWORD>(available,static_cast<DWORD>(buffer.size())),&got,nullptr),"transaction_log_read");
                    Check(got<=LogCap-log.size(),"transaction_log_bound");log.append(buffer.data(),got);emitOutput(false);
                }
                a=Accounting(job.value);Check(a.TotalProcesses<=256,"transaction_process_bound");
                if(ended&&!a.ActiveProcesses)
                {
                    // Job accounting and the root's waitable state are
                    // observed independently. Do not infer root signalling
                    // from a zero active-process count.
                    const auto wait=WaitForSingleObject(child.value,0);
                    Check(wait==WAIT_OBJECT_0||wait==WAIT_TIMEOUT,"transaction_root_exit");
                    if(wait==WAIT_OBJECT_0)break;
                }
                if(!available)Sleep(2);
            }while(true);
            Check(WaitForSingleObject(child.value,0)==WAIT_OBJECT_0&&GetExitCodeProcess(child.value,&code),"transaction_root_exit");
        }
        catch(const Refusal& e)
        {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION observed{};
            const bool haveAccounting=failureObservation&&QueryInformationJobObject(job.value,JobObjectBasicAccountingInformation,&observed,sizeof(observed),nullptr)!=FALSE;
            const bool rootSignalled=failureObservation&&WaitForSingleObject(child.value,0)==WAIT_OBJECT_0;
            DWORD observedExit=0;
            const bool haveExit=rootSignalled&&GetExitCodeProcess(child.value,&observedExit)!=FALSE;
            const bool clean=Cleanup(job.value,child.value);
            if(failureObservation)
            {
                const auto tail=std::string_view(log).substr(log.size()>8192?log.size()-8192:0);
                *failureObservation={{"reason",e.reason},{"rootSignalledBeforeCleanup",rootSignalled},
                    {"rootExitCodeBeforeCleanup",haveExit?Json(observedExit):Json(nullptr)},
                    {"activeJobProcessesBeforeCleanup",haveAccounting?Json(observed.ActiveProcesses):Json(nullptr)},
                    {"totalJobProcessesBeforeCleanup",haveAccounting?Json(observed.TotalProcesses):Json(nullptr)},
                    {"pipeEndObserved",ended},{"cleanupConfirmed",clean},{"observedLogBytes",log.size()},
                    {"observedLogBlake3",Hash(log)},{"observedLogTailHex",ProcessHex(tail)}};
            }
            if(announced)finish(clean,clean?e.reason:"transaction_cleanup_unconfirmed",nullptr);
            if(!clean)throw Refusal{"transaction_cleanup_unconfirmed"};
            throw;
        }
        catch(...)
        {
            const bool clean=Cleanup(job.value,child.value);
            if(announced)finish(clean,clean?"transaction_exception":"transaction_cleanup_unconfirmed",nullptr);
            if(!clean)throw Refusal{"transaction_cleanup_unconfirmed"};
            throw;
        }
        if(telemetry)
        {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION measured{};
            const bool available=QueryInformationJobObject(job.value,JobObjectExtendedLimitInformation,&measured,sizeof(measured),nullptr)!=FALSE;
            *telemetry={{"peakJobCommitBytes",available?Json(measured.PeakJobMemoryUsed):Json(nullptr)},
                {"peakProcessCommitBytes",available?Json(measured.PeakProcessMemoryUsed):Json(nullptr)},
                {"totalUser100ns",a.TotalUserTime.QuadPart},{"totalKernel100ns",a.TotalKernelTime.QuadPart},
                {"totalProcesses",a.TotalProcesses},{"activeProcesses",a.ActiveProcesses},
                {"memoryAvailable",available},{"physicalWorkingSetMeasured",false}};
        }
        finish(true,nullptr,code);
        if(rawLog)*rawLog=log;
        auto tail=log.substr(log.size()>8192?log.size()-8192:0);
        for(auto& c:tail)if(static_cast<unsigned char>(c)>126||(c<32&&c!='\n'&&c!='\r'&&c!='\t'))c='?';
        return {{"rootExitCode",code},{"jobQuiescent",true},{"jobProcessCount",a.TotalProcesses},{"jobTerminatedProcesses",a.TotalTerminatedProcesses},
            {"wallMilliseconds",std::chrono::duration<double,std::milli>(Clock::now()-start).count()},
            {"combinedLogBytes",log.size()},{"combinedLogBlake3",Hash(log)},{"diagnosticTail",tail},{"allDescendantExitCodesVerified",false}};
    }
    Json Execute(const Path& root,const Image& cmake,const Path& build,const std::string& target,const std::string& config,unsigned timeout,unsigned parallel)
    {
        const std::vector<std::wstring> args={L"--build",build.wstring(),L"--config",Path(config).wstring(),L"--target",Path(target).wstring(),L"--parallel",std::to_wstring(parallel)};
        return ExecuteLiteral(root,cmake,args,timeout);
    }
    unsigned UInt(const Json& j,unsigned lo,unsigned hi)
    {Check(j.is_number_unsigned(),"transaction_integer");const auto n=j.get<std::uint64_t>();Check(n>=lo&&n<=hi,"transaction_bound");return static_cast<unsigned>(n);}
    std::string Pinned(Reader& r,const Json& row)
    {
        Keys(row,{"path","blake3"});const auto p=Text(row.at("path"),512),h=Text(row.at("blake3"),64);
        Check(SafePath(p)&&Hex(h),"transaction_reference");const auto bytes=r.Read(p,ReportCap);
        Check(Hash(bytes)==h,"transaction_reference_changed");return bytes;
    }
    // Compare selected CMake codemodel target's complete ordinary compile
    // inventory, not all targets or all dynamically evaluated build actions.
    void Coverage(const Path& root,const std::string& build,const Json& capture,const Json& model,const Json& reply,const std::string& replyPath)
    {
        Check(model.at("kind")=="codemodel"&&model.at("version").at("major")==2&&Key(Path(Text(model.at("paths").at("source"))))==Key(root)&&
            Key(Path(Text(model.at("paths").at("build"))))==Key(root/Path(build)),"transaction_codemodel");
        const auto target=Text(capture.at("target"),128),config=Text(capture.at("configuration"),16);
        unsigned matches=0;std::string id;
        for(const auto& c:model.at("configurations"))
            if(c.at("name")==config)for(const auto& t:c.at("targets"))if(t.at("name")==target)
            {++matches;Check(Text(t.at("jsonFile"),512)==Path(replyPath).filename().string(),"transaction_target_reply");id=Text(t.at("id"),512);}
        Check(matches==1&&reply.at("name")==target&&reply.at("id")==id,"transaction_target_reply");
        std::set<std::string> expected,actual;
        for(const auto& u:capture.at("units"))expected.insert(Text(u.at("source"),512));
        const auto& groups=reply.at("compileGroups");const auto& sources=reply.at("sources");
        Check(sources.is_array()&&sources.size()<=1024&&groups.is_array()&&groups.size()<=128,"transaction_coverage");
        for(const auto& s:sources)
        {
            if(!s.contains("compileGroupIndex"))continue;
            const auto index=UInt(s.at("compileGroupIndex"),0,127);
            Check(index<groups.size()&&groups.at(index).at("language")=="CXX"&&(!s.contains("isGenerated")||s.at("isGenerated")==false),"transaction_coverage");
            const auto path=Lower(Text(s.at("path"),512));
            Check(SafePath(path)&&Source(path)&&actual.insert(path).second,"transaction_coverage");
        }
        Check(expected==actual&&!actual.empty(),"transaction_coverage");
    }
    // Explicitly selected CMake index; no directory-wide latest-index inference.
    std::string ReplyLeaf(const Json& j)
    {
        const auto s=Text(j,512);
        Check(SafePath(s)&&s.find('/')==s.npos&&s.ends_with(".json"),"transaction_reply_leaf");return s;
    }
    std::string IndexedModel(const Json& index,const std::string& cmake)
    {
        const auto& c=index.at("cmake");const auto& g=c.at("generator");
        Check(g.at("name")=="Visual Studio 17 2022"&&g.at("multiConfig")==true&&g.at("platform")=="x64"&&
            Key(Path(Text(c.at("paths").at("cmake"))))==Key(Path(cmake)),"transaction_index_context");
        const auto& ref=index.at("reply").at("codemodel-v2");
        Check(ref.at("kind")=="codemodel"&&ref.at("version").at("major")==2,"transaction_index_context");
        const auto leaf=ReplyLeaf(ref.at("jsonFile"));unsigned found=0;
        for(const auto& o:index.at("objects"))if(o.at("kind")=="codemodel"&&o.at("jsonFile")==leaf&&o.at("version")==ref.at("version"))++found;
        Check(found==1,"transaction_index_context");return leaf;
    }
    void FreshDirectory(const Path& root,const Json& declaration,bool after)
    {
        const auto inv=Text(declaration.at("inventory"),512);
        const auto dir=root/Path(inv).parent_path();
        std::set<std::string> expected{"inventory.txt"},actual;
        if(after)for(const auto& unit:declaration.at("units"))expected.insert(Lower(Path(Text(unit.at("report"),512)).filename().string()));
        Check(Gen::WithPinnedInspectionWorkspace(dir,[&]{
            std::error_code ec;std::filesystem::directory_iterator it(dir,ec),end;
            Check(!ec,"transaction_fresh_directory");
            for(;it!=end;it.increment(ec))
            {
                Check(!ec&&actual.size()<129,"transaction_fresh_directory");
                const auto attrs=GetFileAttributesW(it->path().c_str());
                Check(attrs!=INVALID_FILE_ATTRIBUTES&&!(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&
                    actual.insert(Lower(it->path().filename().string())).second,"transaction_fresh_directory");
            }
            Check(!ec&&actual==expected,"transaction_fresh_directory");return true;
        }),"transaction_fresh_directory");
    }
    Json Run(const Path& root,const std::string& plan,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(plan,ManifestCap);Check(Hash(raw)==digest,"transaction_plan_digest");
                const auto p=Parse(raw);const bool v2=p.at("format")=="msvc-capture-build-plan-v2";
        if(v2)Keys(p,{"format","mode","index","inventory","buildDirectory","cmakePath","cmakeBlake3","compilerBlake3","codemodel","targetReply","references","timeoutMilliseconds","parallel"});
        else Keys(p,{"format","inventory","buildDirectory","cmakePath","cmakeBlake3","compilerBlake3","codemodel","targetReply","references","timeoutMilliseconds","parallel"});
        const auto mode=v2?Text(p.at("mode"),32):std::string("incremental");
        Check(mode=="incremental"||mode=="initial","transaction_mode");const bool fresh=mode=="initial";
        Check(v2||p.at("format")=="msvc-capture-build-plan-v1","transaction_plan_format");
        const auto build=Text(p.at("buildDirectory"),512);Check(SafePath(build),"transaction_build_path");
        const auto& inv=p.at("inventory");(void)Pinned(reader,inv);
        const auto path=Text(inv.at("path"),512),ih=Text(inv.at("blake3"),64);
        Check(Lower(path).starts_with(Lower(build)+"/bf-dependencies/"),"transaction_build_path");
        const auto before=Capture(root,path,ih,fresh);if(fresh)FreshDirectory(root,before,false);
        const auto target=Text(before.at("target"),128),config=Text(before.at("configuration"),16);
        Check(target.front()!='-'&&target.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==target.npos,"transaction_target");
        const auto& m=p.at("codemodel");const auto& t=p.at("targetReply");
        const auto prefix=Lower(build)+"/.cmake/api/v1/reply/";
        Check(Lower(Text(m.at("path"),512)).starts_with(prefix)&&Lower(Text(t.at("path"),512)).starts_with(prefix),"transaction_reply_path");
        if(v2)
        {
            const auto& index=p.at("index");const auto ip=Text(index.at("path"),512);
            Check(Lower(ip).starts_with(prefix)&&Path(ip).filename().string().starts_with("index-")&&Path(ip).parent_path()==Path(Text(m.at("path"),512)).parent_path(),"transaction_index_path");
            const auto leaf=IndexedModel(Parse(Pinned(reader,index)),Text(p.at("cmakePath")));
            Check(Text(m.at("path"),512)==(Path(ip).parent_path()/Path(leaf)).generic_string(),"transaction_index_context");
        }
        const auto model=Parse(Pinned(reader,m)),reply=Parse(Pinned(reader,t));
        Coverage(root,build,before,model,reply,Text(t.at("path"),512));
        const auto& refs=p.at("references");Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"transaction_reference_bound");
        std::set<std::string> names;
        for(const auto& ref:refs){(void)Pinned(reader,ref);Check(names.insert(Lower(Text(ref.at("path"),512))).second,"transaction_reference");}
        Check(names.contains(Lower(build)+"/cmakecache.txt")&&names.contains("cmakelists.txt"),"transaction_required_reference");
        const auto timeout=UInt(p.at("timeoutMilliseconds"),1000,120000),parallel=UInt(p.at("parallel"),1,4);
        Check(Hex(Text(p.at("cmakeBlake3"),64))&&Hex(Text(p.at("compilerBlake3"),64)),"transaction_image_digest");
        Image cmake(Text(p.at("cmakePath")),Text(p.at("cmakeBlake3"),64),"cmake.exe");
        Image compiler(Text(before.at("compilerPathDeclaration")),Text(p.at("compilerBlake3"),64),"cl.exe");
        Json execution;
        Check(Gen::WithPinnedInspectionWorkspace(root/Path(build),[&]{execution=Execute(root,cmake,root/Path(build),target,config,timeout,parallel);return true;}),"transaction_build_unavailable");
        Json result={{"format","msvc-capture-build-transaction-v1"},{"status","build_failed"},{"exitCode",8},{"planBlake3",digest},
            {"target",target},{"configuration",config},{"cmakeImage",cmake.Identity()},{"declaredCompilerImage",compiler.Identity()},{"execution",execution},
            {"before",before},{"after",nullptr},{"reportByteChanges",nullptr},{"selectedCodemodelCoverageObserved",true},{"selectedLocalInputsMatchedBeforeAfter",false},
            {"requiresFullQualification",true},{"captureFreshnessVerified",false},{"executionAuthenticated",false},{"approvalAuthority",false}};
        if(v2)
        {
            result["format"]="msvc-capture-build-transaction-v2";result["mode"]=mode;result["planBytes"]=raw;
            result["allObservedLocalInputsMatchedBeforeAfter"]=false;result["newlyObservedLocalInputs"]=nullptr;
        }
        if(execution.at("rootExitCode")!=0||execution.at("jobTerminatedProcesses")!=0)return result;
        try
        {
            Reader post{root};Check(Hash(post.Read(plan,ManifestCap))==digest,"transaction_plan_changed");
            (void)Pinned(post,inv);(void)Pinned(post,m);(void)Pinned(post,t);if(v2)(void)Pinned(post,p.at("index"));for(const auto& ref:refs)(void)Pinned(post,ref);
            const auto after=Capture(root,path,ih);result["after"]=after;
            Coverage(root,build,after,model,reply,Text(t.at("path"),512));
            Check(before.at("projectBlake3")==after.at("projectBlake3"),"transaction_project_changed");
            Json newly=Json::array();
            if(fresh)
            {
                FreshDirectory(root,after,true);
                for(const auto& x:before.at("localInputBlake3").items())
                    Check(after.at("localInputBlake3").contains(x.key())&&after.at("localInputBlake3").at(x.key())==x.value(),"transaction_local_inputs_changed");
                for(const auto& x:after.at("localInputBlake3").items())if(!before.at("localInputBlake3").contains(x.key()))newly.push_back(x.key());
            }
            else Check(before.at("localInputBlake3")==after.at("localInputBlake3"),"transaction_local_inputs_changed");
            Json changes=Json::array();
            for(std::size_t i=0;i<before.at("units").size();++i)
            {
                const auto& b=before.at("units").at(i);const auto& a=after.at("units").at(i);
                Check(b.at("source")==a.at("source")&&b.at("report")==a.at("report"),"transaction_unit_changed");
                changes.push_back({{"source",a.at("source")},{"reportBytes",fresh?"newly_present":b.at("blake3")==a.at("blake3")?"same":"changed"}});
            }
                        result["reportByteChanges"]=changes;result["selectedLocalInputsMatchedBeforeAfter"]=!fresh;
            result["status"]=fresh?"initial_capture_observed":"build_completed_observed";result["exitCode"]=0;
            if(v2){result["allObservedLocalInputsMatchedBeforeAfter"]=!fresh;result["newlyObservedLocalInputs"]=newly;}
        }
        catch(const Refusal& e){result["status"]="build_completed_evidence_refused";result["exitCode"]=2;result["reason"]=e.reason;}
        catch(const Json::exception&){result["status"]="build_completed_evidence_refused";result["exitCode"]=2;result["reason"]="transaction_post_invalid_json";}
        Check(result.dump().size()<=2*OutputCap+2*ManifestCap+65536,"transaction_output_bound");return result;
    }
}
