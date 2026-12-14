// PB-01: explicit, same-account, local trusted executable benchmarking.
// Not an approval mechanism, sandbox, build orchestrator or scientific oracle.
#define NOMINMAX
#include <Windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <winperf.h>
#include <intrin.h>
#include <cstring>
#include <Psapi.h>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <span>
#include <optional>
#include <set>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using Json=nlohmann::ordered_json;
    using Path=std::filesystem::path;
    using Clock=std::chrono::steady_clock;
    constexpr std::size_t CaptureCap=1024*1024, ImageCap=128*1024*1024;
    struct Refusal{const char* Reason;};
    void Check(bool condition,const char* reason){if(!condition)throw Refusal{reason};}
    struct Handle
    {
        HANDLE value=nullptr;
        explicit Handle(HANDLE h=nullptr):value(h){}
        ~Handle(){Reset();}
        Handle(const Handle&)=delete;
        Handle& operator=(const Handle&)=delete;
        bool Valid() const{return value&&value!=INVALID_HANDLE_VALUE;}
        void Reset(HANDLE h=nullptr){if(Valid())CloseHandle(value);value=h;}
    };
    std::string Digest(std::string_view bytes)
    {
        const BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(bytes.data(),bytes.size()))).ToHex();
    }
    std::string Utf8(std::wstring_view text)
    {
        if(text.empty())return {};
        const auto n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
        Check(n>0,"invalid_unicode");
        std::string result(static_cast<std::size_t>(n),'\0');
        Check(WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),result.data(),n,nullptr,nullptr)==n,"invalid_unicode");
        return result;
    }
    std::wstring Quote(std::wstring_view text)
    {
        std::wstring result=L"\"";std::size_t slashes=0;
        for(auto c:text)
        {
            if(c==L'\\'){++slashes;continue;}
            result.append(c==L'"'?slashes*2+1:slashes,L'\\');slashes=0;result.push_back(c);
        }
        result.append(slashes*2,L'\\');result.push_back(L'"');return result;
    }
    unsigned Unsigned(std::wstring_view s,unsigned low,unsigned high)
    {
        Check(!s.empty()&&s.size()<=9,"invalid_number");
        unsigned v=0;
        for(auto c:s){Check(c>=L'0'&&c<=L'9',"invalid_number");v=v*10+static_cast<unsigned>(c-L'0');}
        Check(v>=low&&v<=high,"number_bound");return v;
    }
    bool LocalAbsolute(const Path& p)
    {
        const auto s=p.wstring();
        return p.is_absolute()&&s.size()>=3&&s.size()<=1024&&
            ((s[0]>=L'A'&&s[0]<=L'Z')||(s[0]>=L'a'&&s[0]<=L'z'))&&s[1]==L':'&&
            (s[2]==L'\\'||s[2]==L'/')&&s.find(L':',2)==s.npos&&
            s.find_first_of(L"*?\"<>|")==s.npos;
    }
    Path CanonicalLocal(const Path& input,const char* reason)
    {
        std::error_code error;
        const auto result=std::filesystem::canonical(input,error);
        Check(!error&&LocalAbsolute(result),reason);
        const auto kind=GetDriveTypeW(result.root_path().c_str());
        Check(kind==DRIVE_FIXED||kind==DRIVE_REMOVABLE,"local_drive_required");
        return result;
    }
    struct Image
    {
        Path path;
        Handle file;
        std::string hash;
        std::uint64_t bytes=0;
        explicit Image(const Path& input)
        {
            Check(LocalAbsolute(input),"absolute_local_executable_required");
            path=CanonicalLocal(input,"executable_path_unavailable");
            Check(LocalAbsolute(path)&&_wcsicmp(path.extension().c_str(),L".exe")==0,"exe_required");
            // Leaf is held open without write/delete sharing for the entire experiment.
            // Parent namespace, dependent DLLs and workload inputs are not pinned.
            file.Reset(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
            Check(file.Valid()&&GetFileType(file.value)==FILE_TYPE_DISK,"image_open_failed");
            BY_HANDLE_FILE_INFORMATION info{};
            Check(GetFileInformationByHandle(file.value,&info)!=0&&
                !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)),"image_not_regular");
            LARGE_INTEGER size{};
            Check(GetFileSizeEx(file.value,&size)!=0&&size.QuadPart>0&&size.QuadPart<=static_cast<LONGLONG>(ImageCap),"image_size_bound");
            bytes=static_cast<std::uint64_t>(size.QuadPart);
            std::string data(static_cast<std::size_t>(bytes),'\0');
            std::size_t done=0;
            while(done<data.size())
            {
                DWORD read=0;
                const auto want=static_cast<DWORD>(std::min<std::size_t>(data.size()-done,65536));
                Check(ReadFile(file.value,data.data()+done,want,&read,nullptr)!=0&&read>0,"image_read_failed");
                done+=read;
            }
            hash=Digest(data);
        }
        Json Identity() const{return {{"path",Utf8(path.wstring())},{"blake3",hash},{"bytes",bytes}};}
    };
#include "ProjectBenchmarkProtocol.hpp"
#include "ProjectBenchmarkReport.hpp"
#include "ProjectBenchmarkBuild.hpp"
#include "ProjectBenchmarkClean.hpp"
#include "ProjectBenchmarkTreeAudit.hpp"
#include "ProjectBenchmarkProvenance.hpp"
#include "ProjectBenchmarkTreeProvenance.hpp"
#include "ProjectBenchmarkBaseline.hpp"
#include "ProjectBenchmarkPolicy.hpp"
#include "ProjectBenchmarkTreeHistory.hpp"
#include "ProjectBenchmarkNativeProfile.hpp"
#include "ProjectBenchmarkCycleProfile.hpp"
#include "ProjectBenchmarkGpuProfile.hpp"
#include "ProjectBenchmarkGpuTreeProfile.hpp"
    Json TreeHistoryCommand(int argc,wchar_t** argv)
    {
        const std::wstring_view verb=argv[1];
        const bool list=verb==L"--tree-baseline-list",promote=verb==L"--tree-baseline-promote";
        Check(argc==(list?5:promote?15:17),"tree_history_options");
        const auto value=[&](int i,std::wstring_view key)
        {
            Check(i+1<argc&&std::wstring_view(argv[i])==key,"tree_history_options");return std::wstring(argv[i+1]);
        };
        const Path root(value(3,L"--workspace"));
        Check(LocalAbsolute(root)&&root==root.lexically_normal(),"baseline_workspace_absolute_required");
        const auto store=Utf8(argv[2]);
        if(list)return TreeHistory::List(root,store);
        if(promote)
        {
            const auto report=Utf8(value(5,L"--report")),head=Utf8(value(7,L"--expect-head")),hash=Utf8(value(9,L"--expect-report"));
            const auto rule=Utf8(value(11,L"--runner-rule"));
            Check(value(13,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
            return TreeHistory::Promote(root,store,report,head,hash,rule);
        }
        const auto later=Utf8(value(5,L"--against")),laterHash=Utf8(value(7,L"--expect-report"));
        const auto policy=Utf8(value(9,L"--policy")),policyHash=Utf8(value(11,L"--expect-policy")),head=Utf8(value(13,L"--expect-head"));
        Check(value(15,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
        return TreeHistory::Evaluate(root,store,later,laterHash,policy,policyHash,head);
    }
    Json PolicyCommand(int argc,wchar_t** argv)
    {
        Check(argc==17,"policy_options");
        const auto value=[&](int i,std::wstring_view key)
        {
            Check(i+1<argc&&std::wstring_view(argv[i])==key,"policy_options");
            return std::wstring(argv[i+1]);
        };
        const Path root(value(3,L"--workspace"));
        Check(LocalAbsolute(root)&&root==root.lexically_normal(),"baseline_workspace_absolute_required");
        const auto later=Utf8(value(5,L"--against")),laterHash=Utf8(value(7,L"--expect-report"));
        const auto policy=Utf8(value(9,L"--policy")),policyHash=Utf8(value(11,L"--expect-policy")),head=Utf8(value(13,L"--expect-head"));
        Check(value(15,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
        return BenchmarkPolicy::Evaluate(root,Utf8(argv[2]),later,laterHash,policy,policyHash,head);
    }
    Json BaselineCommand(int argc,wchar_t** argv)
    {
        const auto verb=std::wstring_view(argv[1]);
        const bool list=verb==L"--baseline-list",promote=verb==L"--baseline-promote"||verb==L"--baseline-promote-provenance",bound=verb==L"--baseline-promote-provenance"||verb==L"--baseline-compare-provenance";
        Check(list?argc==5:promote?argc==15:(argc==17||argc==19),"baseline_options");
        const auto value=[&](int i,std::wstring_view key)
        {
            Check(i+1<argc&&std::wstring_view(argv[i])==key,"baseline_options");
            return std::wstring(argv[i+1]);
        };
        const auto store=Utf8(argv[2]);const Path requested(value(3,L"--workspace"));
        Check(LocalAbsolute(requested)&&requested==requested.lexically_normal(),"baseline_workspace_absolute_required");
        // Do not canonicalize away a caller-selected reparse path.
        if(list)return Baselines::List(requested,store);
        if(promote)
        {
            const auto report=Utf8(value(5,L"--report")),id=Utf8(value(7,L"--case"));
            const auto head=Utf8(value(9,L"--expect-head")),hash=Utf8(value(11,L"--expect-report"));
            Check(value(13,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
            return Baselines::Promote(requested,store,report,id,head,hash,bound);
        }
        const auto later=Utf8(value(5,L"--against")),head=Utf8(value(7,L"--expect-head"));
        const auto metric=Utf8(value(9,L"--metric")),direction=Utf8(value(11,L"--direction"));
        const auto threshold=Unsigned(value(13,L"--threshold-percent"),1,100);
        Check(value(15,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
        const auto source=argc==19?value(17,L"--metric-source"):L"declared";
        Check(Protocol::Id(metric)&&(direction=="lower"||direction=="higher")&&(source==L"declared"||source==L"process"),"baseline_options");
        return Baselines::Compare(requested,store,later,head,metric,direction,threshold,source==L"process",bound);
    }
    Json TreeOffline(int argc,wchar_t** argv)
    {
        const bool inspect=std::wstring_view(argv[1])==L"--inspect-tree";
        Check(argc==(inspect?5:15),"tree_report_options");
        const auto value=[&](int i,std::wstring_view key)
        {
            Check(i+1<argc&&std::wstring_view(argv[i])==key,"tree_report_options");return std::wstring(argv[i+1]);
        };
        const Path root(value(3,L"--workspace"));
        Check(LocalAbsolute(root)&&root==root.lexically_normal(),"report_workspace_absolute_required");
        const auto prior=Utf8(argv[2]);
        if(inspect)return TreeAudit::Inspect(root,prior);
        const auto later=Utf8(value(5,L"--against")),metric=Utf8(value(7,L"--metric")),direction=Utf8(value(9,L"--direction"));
        const auto threshold=Unsigned(value(11,L"--threshold-percent"),1,100);
        Check(value(13,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
        return TreeAudit::Compare(root,prior,later,metric,direction,threshold);
    }
    Json Offline(int argc,wchar_t** argv)
    {
        // Separate exact option grammar: no executable launch in either mode.
        const bool provenance=std::wstring_view(argv[1])==L"--inspect-provenance",inspect=provenance||std::wstring_view(argv[1])==L"--inspect-report";
        Check(inspect?argc==5:(argc==17||argc==19),"report_options");
        const auto value=[&](int index,std::wstring_view key)
        {
            Check(index+1<argc&&std::wstring_view(argv[index])==key,"report_options");
            return std::wstring(argv[index+1]);
        };
        const auto path=Utf8(argv[2]);
        const Path requestedRoot(value(3,L"--workspace"));
        Check(LocalAbsolute(requestedRoot),"report_workspace_absolute_required");
        const auto root=CanonicalLocal(requestedRoot,"workspace_path_unavailable");
        std::error_code error;Check(std::filesystem::is_directory(root,error)&&!error,"workspace_invalid");
        if(inspect)return provenance?Provenance::Inspect(root,path):ReportAudit::Inspect(root,path);
        const auto later=Utf8(value(5,L"--against"));
        const auto id=Utf8(value(7,L"--case"));
        const auto metric=Utf8(value(9,L"--metric"));
        const auto direction=Utf8(value(11,L"--direction"));
        const auto threshold=Unsigned(value(13,L"--threshold-percent"),1,100);
        Check(value(15,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
        Check(Protocol::Id(id)&&Protocol::Id(metric)&&(direction=="lower"||direction=="higher"),"report_options");
        const auto source=argc==19?value(17,L"--metric-source"):L"declared";
        Check(source==L"declared"||source==L"process","report_options");
        return ReportAudit::Compare(root,path,later,id,metric,direction,threshold,source==L"process");
    }
    struct Options
    {
        Path workspace,baseline,candidate;
        std::wstring label,configuration;
        std::vector<std::wstring> args;
        std::optional<Protocol::Workload> workload;
        std::optional<BuildBenchmark::Contract> build;
        std::optional<CleanBuild::Plan> clean;
        std::vector<Protocol::Workload> sweep;
        Json* profile=nullptr;Json* cycles=nullptr;Json* gpu=nullptr;bool gpuMembers=false;
        unsigned samples=7,timeout=30000,regression=10,treeActive=0,treeTotal=0;
    };
    Options Parse(int argc,wchar_t** argv)
    {
        Options o;std::vector<std::wstring> seen;
        std::wstring manifest,selected,selectedList;bool argumentsSpecified=false;
        for(int i=1;i<argc;)
        {
            std::wstring key=argv[i++];
            if(key==L"--")
            {
                argumentsSpecified=true;
                while(i<argc){Check(o.args.size()<32&&std::wstring_view(argv[i]).size()<=1024,"argument_bound");o.args.emplace_back(argv[i++]);}
                break;
            }
            Check(i<argc&&std::find(seen.begin(),seen.end(),key)==seen.end(),"missing_or_duplicate_option");
            seen.push_back(key);std::wstring value=argv[i++];
            if(key==L"--workspace")o.workspace=value;
            else if(key==L"--baseline")o.baseline=value;
            else if(key==L"--candidate")o.candidate=value;
            else if(key==L"--label")o.label=value;
            else if(key==L"--configuration")o.configuration=value;
            else if(key==L"--manifest")manifest=value;
            else if(key==L"--case")selected=value;
            else if(key==L"--cases")selectedList=value;
            else if(key==L"--samples")o.samples=Unsigned(value,3,21);
            else if(key==L"--timeout-ms")o.timeout=Unsigned(value,100,120000);
            else if(key==L"--regression-percent")o.regression=Unsigned(value,1,100);
            else throw Refusal{"unknown_option"};
        }
        Check(LocalAbsolute(o.workspace)&&!o.baseline.empty()&&!o.candidate.empty(),"required_options_or_sample_count");
        o.workspace=CanonicalLocal(o.workspace,"workspace_path_unavailable");
        std::error_code error;
        Check(std::filesystem::is_directory(o.workspace,error)&&!error,"workspace_invalid");
        const auto has=[&](std::wstring_view k){return std::find(seen.begin(),seen.end(),k)!=seen.end();};
        if(has(L"--manifest")||has(L"--case")||has(L"--cases"))
        {
            Check(!manifest.empty()&&(has(L"--case")!=has(L"--cases"))&&seen.size()==5&&!argumentsSpecified,
                "catalog_requires_exclusive_options");
            if(has(L"--cases"))
            {
                Check(!selectedList.empty()&&selectedList.size()<=8*65,"sweep_selector_bound");
                std::set<std::string> ids;
                const auto list=Utf8(selectedList);
                for(std::size_t start=0;;)
                {
                    const auto end=list.find(',',start);
                    const auto id=list.substr(start,end==list.npos?list.npos:end-start);
                    Check(Protocol::Id(id)&&ids.insert(id).second&&ids.size()<=8,"sweep_selector_bound");
                    auto w=Protocol::Load(o.workspace,Utf8(manifest),id);
                    Check(o.sweep.empty()||w.manifestHash==o.sweep.front().manifestHash,"sweep_manifest_changed");
                    o.sweep.push_back(std::move(w));
                    if(end==list.npos)break;
                    start=end+1;
                }
                Check(o.sweep.size()>=2,"sweep_requires_multiple_cases");
                return o;
            }
            Check(!selected.empty(),"catalog_requires_exclusive_options");
            o.workload=Protocol::Load(o.workspace,Utf8(manifest),Utf8(selected));
            const auto& w=*o.workload;
            o.configuration=w.configuration;o.label=w.label;o.args=w.args;
            o.samples=w.samples;o.timeout=w.timeout;o.regression=w.regression;
        }
        Check(!o.label.empty()&&o.label.size()<=128&&(o.configuration==L"Debug"||o.configuration==L"Release")&&
            o.samples%2==1,"required_options_or_sample_count");
        Check(static_cast<std::uint64_t>(o.timeout)*(2*o.samples+2)<=600000,"experiment_timeout_budget");
        return o;
    }
    struct Pipe
    {
        Handle read,write;
        bool ended=false;
        Pipe()
        {
            SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
            HANDLE r=nullptr,w=nullptr;
            Check(CreatePipe(&r,&w,&sa,16384)!=0,"pipe_create_failed");
            read.Reset(r);write.Reset(w);
            Check(SetHandleInformation(read.value,HANDLE_FLAG_INHERIT,0)!=0,"pipe_inherit_failed");
        }
        bool Drain(std::string& output,std::size_t& total)
        {
            if(ended)return false;
            DWORD available=0;
            if(!PeekNamedPipe(read.value,nullptr,0,nullptr,&available,nullptr))
            {
                Check(GetLastError()==ERROR_BROKEN_PIPE,"pipe_peek_failed");ended=true;return false;
            }
            if(!available)return false;
            std::array<char,4096> buf{};DWORD got=0;
            Check(ReadFile(read.value,buf.data(),std::min<DWORD>(available,static_cast<DWORD>(buf.size())),&got,nullptr)!=0,"pipe_read_failed");
            Check(got<=CaptureCap-total,"capture_limit");
            total+=got;output.append(buf.data(),got);return got!=0;
        }
    };
    struct AttributeList
    {
        LPPROC_THREAD_ATTRIBUTE_LIST value=nullptr;
        std::vector<std::byte> memory;
        AttributeList()
        {
            SIZE_T size=0;
            InitializeProcThreadAttributeList(nullptr,1,0,&size);
            Check(size>0,"attribute_size_failed");memory.resize(size);
            auto* p=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
            Check(InitializeProcThreadAttributeList(p,1,0,&size)!=0,"attribute_init_failed");value=p;
        }
        ~AttributeList(){if(value)DeleteProcThreadAttributeList(value);}
    };
    double Millis(ULARGE_INTEGER value){return static_cast<double>(value.QuadPart)/10000.;}
    double Millis(FILETIME time){ULARGE_INTEGER value{};value.LowPart=time.dwLowDateTime;value.HighPart=time.dwHighDateTime;return Millis(value);}
    struct Sample
    {
        double wall=0,user=0,kernel=0;
        std::uint64_t peakWorkingSet=0,peakCommit=0;
        std::size_t outBytes=0,errBytes=0;
        std::string outHash,errHash;
        Json gpuObservation;Json cycleObservation;Json profileObservation;Json declaredMetrics;unsigned treeProcesses=0;std::uint64_t jobPeakCommit=0;double rootWall=0;
        Json Report() const
        {
            Json result={{"wallMilliseconds",wall},{"userCpuMilliseconds",user},{"kernelCpuMilliseconds",kernel},
                {"cpuMilliseconds",user+kernel},{"peakWorkingSetBytes",peakWorkingSet},{"peakCommitBytes",peakCommit},
                {"stdoutBytes",outBytes},{"stderrBytes",errBytes},{"stdoutBlake3",outHash},{"stderrBlake3",errHash},{"exitCode",0}};
            if(treeProcesses)
            {
                result.erase("peakWorkingSetBytes");result.erase("peakCommitBytes");
                result["rootPeakWorkingSetBytes"]=peakWorkingSet;result["rootPeakCommitBytes"]=peakCommit;
                result["jobPeakCommitBytes"]=jobPeakCommit;result["observedProcessCount"]=treeProcesses;result["rootObservedWallMilliseconds"]=rootWall;
            }
            if(!declaredMetrics.is_null())result["declaredMetrics"]=declaredMetrics;
            return result;
        }
    };
    std::wstring CommandLine(const Options& o,const Image& image)
    {
        std::wstring command=Quote(image.path.wstring());
        for(const auto& a:o.args){command+=L' ';command+=Quote(a);}
        Check(command.size()<32767,"command_line_bound");
        return command;
    }
#include "ProjectBenchmarkTree.hpp"
    Sample Run(const Options& o,const Image& image)
    {
        auto command=CommandLine(o,image);
        if(o.build)BuildBenchmark::Verify(o.workspace,*o.build);
        Pipe out,err;
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        Handle input(CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
        Check(input.Valid(),"null_input_failed");
        Handle job(CreateJobObjectW(nullptr,nullptr));Check(job.Valid(),"job_create_failed");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit=o.treeActive?o.treeActive:1;
        Check(SetInformationJobObject(job.value,JobObjectExtendedLimitInformation,&limits,sizeof(limits))!=0,"job_limit_failed");
        std::optional<Tree::Monitor> monitor;
        if(o.treeActive)monitor.emplace(job.value,o.treeTotal);
        AttributeList attributes;
        HANDLE handles[]={input.value,out.write.value,err.write.value};
        Check(UpdateProcThreadAttribute(attributes.value,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,handles,sizeof(handles),nullptr,nullptr)!=0,"handle_list_failed");
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb=sizeof(startup);
        startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput=input.value;
        startup.StartupInfo.hStdOutput=out.write.value;
        startup.StartupInfo.hStdError=err.write.value;
        startup.lpAttributeList=attributes.value;
        PROCESS_INFORMATION process{};
        const auto start=Clock::now();
        Check(CreateProcessW(image.path.c_str(),command.data(),nullptr,nullptr,TRUE,
            CREATE_SUSPENDED|CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,nullptr,o.workspace.c_str(),
            &startup.StartupInfo,&process)!=0,"launch_failed");
        Handle child(process.hProcess),thread(process.hThread);
        if(!AssignProcessToJobObject(job.value,child.value))
        {
            const bool terminationRequested=TerminateProcess(child.value,1)!=0;
            const bool exited=WaitForSingleObject(child.value,5000)==WAIT_OBJECT_0;
            if(!exited)throw Refusal{terminationRequested?"job_assignment_cleanup_unconfirmed":"job_assignment_termination_failed"};
            throw Refusal{"job_assignment_failed"};
        }
        try
        {
            if(monitor)monitor->rootPid=process.dwProcessId;
            // On exceptional paths, confirm job quiescence in tree mode.
            out.write.Reset();err.write.Reset();input.Reset();
            Check(ResumeThread(thread.value)!=static_cast<DWORD>(-1),"resume_failed");
            std::optional<GpuProfile::Sampler> gpu;
            std::optional<GpuTreeProfile::Sampler> gpuMembers;
            if(o.gpu)
            {
                if(o.gpuMembers)gpuMembers.emplace(child.value,job.value,process.dwProcessId,start);
                else gpu.emplace(child.value,job.value,process.dwProcessId,start);
            }
            std::string stdoutText,stderrText;
            std::size_t total=0;
            bool exited=false,rootExited=false;JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
            auto end=start,rootEnd=start;
            while(!exited||!out.ended||!err.ended)
            {
                Check(Clock::now()-start<std::chrono::milliseconds(o.timeout),"sample_timeout");
                const bool a=out.Drain(stdoutText,total),b=err.Drain(stderrText,total);
                if(!rootExited)
                {
                    const auto wait=WaitForSingleObject(child.value,0);
                    Check(wait==WAIT_OBJECT_0||wait==WAIT_TIMEOUT,"wait_failed");
                    if(wait==WAIT_OBJECT_0){rootExited=true;rootEnd=Clock::now();}
                }
                if(monitor&&!exited)
                {
                    accounting=monitor->Poll();
                    if(rootExited&&accounting.ActiveProcesses==0)
                    {
                        exited=true;end=Clock::now();
                        monitor->VerifyExited(accounting);
                    }
                }
                else if(!monitor&&!exited&&rootExited){exited=true;end=Clock::now();}
                if(gpu&&!rootExited)gpu->Tick();
                if(gpuMembers&&!exited)gpuMembers->Tick(monitor->descendants);
                if(!a&&!b&&(!exited||!out.ended||!err.ended))Sleep(1);
            }
            DWORD code=0;
            Check(GetExitCodeProcess(child.value,&code)!=0&&code==0,"nonzero_child_exit");
            FILETIME creation{},exit{},kernel{},user{};
            Check(GetProcessTimes(child.value,&creation,&exit,&kernel,&user)!=0,"cpu_observation_failed");
            PROCESS_MEMORY_COUNTERS counters{};counters.cb=sizeof(counters);
            Check(GetProcessMemoryInfo(child.value,&counters,sizeof(counters))!=0,"memory_observation_failed");
            Sample s;
            s.wall=std::chrono::duration<double,std::milli>(end-start).count();
            s.user=Millis(user);s.kernel=Millis(kernel);s.peakWorkingSet=counters.PeakWorkingSetSize;s.peakCommit=counters.PeakPagefileUsage;
            if(monitor)
            {
                const auto final=monitor->Poll();monitor->VerifyExited(final);
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION observed{};
                Check(QueryInformationJobObject(job.value,JobObjectExtendedLimitInformation,&observed,sizeof(observed),nullptr)!=0,"tree_memory_observation_failed");
                Check(final.TotalUserTime.QuadPart>=0&&final.TotalKernelTime.QuadPart>=0,"tree_cpu_observation_failed");
                s.user=static_cast<double>(final.TotalUserTime.QuadPart)/10000.;
                s.kernel=static_cast<double>(final.TotalKernelTime.QuadPart)/10000.;
                s.jobPeakCommit=observed.PeakJobMemoryUsed;s.treeProcesses=final.TotalProcesses;s.rootWall=std::chrono::duration<double,std::milli>(rootEnd-start).count();
            }
            if(gpu)s.gpuObservation=gpu->Result();
            if(gpuMembers)s.gpuObservation=gpuMembers->Result(monitor->descendants);
            if(o.profile)s.profileObservation=NativeProfile::Observe(job.value,s.treeProcesses);
            if(o.cycles){Check(monitor.has_value(),"cycle_tree_required");s.cycleObservation=CycleProfile::Observe(child.value,monitor->descendants);}
            s.outBytes=stdoutText.size();s.errBytes=stderrText.size();s.outHash=Digest(stdoutText);s.errHash=Digest(stderrText);
            Check(o.build||o.clean||s.outBytes>0,"empty_correctness_output");
            if(o.build)BuildBenchmark::Verify(o.workspace,*o.build);
            if(o.workload)s.declaredMetrics=Protocol::Result(stdoutText,*o.workload);
            return s;
        }
        catch(...)
        {
            if(monitor)Check(Tree::Cleanup(job.value,child.value),"tree_cleanup_unconfirmed");
            else
            {
                job.Reset();
                Check(WaitForSingleObject(child.value,5000)==WAIT_OBJECT_0,"child_cleanup_unconfirmed");
            }
            throw;
        }
    }
    double Median(std::vector<double> values){std::sort(values.begin(),values.end());return values[values.size()/2];}
    Json ExecuteCase(const Options& o,const Image& base,const Image& candidate)
    {
        if(o.workload)Protocol::VerifyEvidence(o.workspace,*o.workload);
        if(o.clean)
        {
            (void)CommandLine(o,base);(void)CommandLine(o,candidate);
            CleanBuild::Preflight(o.workspace,*o.clean);
        }
        std::array<unsigned,2> trial{};Json trialObservations=Json::object();
        const auto run=[&](unsigned arm,const Image& image)
        {
            const auto retain=[&](Sample s)
            {
                if(o.gpu)o.gpu->push_back({{"arm",arm?"candidate":"baseline"},{"trial",trial[arm]},{"observation",s.gpuObservation}});
                if(o.cycles)o.cycles->push_back({{"arm",arm?"candidate":"baseline"},{"trial",trial[arm]},{"observation",s.cycleObservation}});
                if(o.profile)o.profile->push_back({{"arm",arm?"candidate":"baseline"},{"trial",trial[arm]++},{"observation",s.profileObservation}});
                return s;
            };
            if(!o.clean)return retain(Run(o,image));
            CleanBuild::VerifyPlan(o.workspace,*o.clean);
            auto local=o;local.workspace=o.workspace/Path(o.clean->dirs[arm].at(trial[arm]++));
            Sample sample;
            Check(Protocol::Gen::WithPinnedInspectionWorkspace(local.workspace,[&]()
            {
                CleanBuild::VerifyDirectory(local.workspace,*o.clean,false);
                sample=Run(local,image);
                trialObservations[o.clean->dirs[arm].at(trial[arm]-1)]=CleanBuild::VerifyDirectory(local.workspace,*o.clean,true);
                return true;
            }),"clean_directory_unavailable");
            if(o.gpu)o.gpu->push_back({{"arm",arm?"candidate":"baseline"},{"trial",trial[arm]-1},{"observation",sample.gpuObservation}});
            if(o.cycles)o.cycles->push_back({{"arm",arm?"candidate":"baseline"},{"trial",trial[arm]-1},{"observation",sample.cycleObservation}});
            if(o.profile)o.profile->push_back({{"arm",arm?"candidate":"baseline"},{"trial",trial[arm]-1},{"observation",sample.profileObservation}});
            return sample;
        };
        const auto first=run(0,base),second=run(1,candidate);
        const auto equivalent=[&](const Sample& s){return o.clean.has_value()||o.build.has_value()||o.workload.has_value()||(s.outHash==first.outHash&&s.outBytes==first.outBytes);};
        Check(equivalent(second),"stdout_mismatch");
        Json pairs=Json::array();std::vector<double> bw,cw,bc,cc,bm,cm;
        unsigned slower=0;
        for(unsigned i=0;i<o.samples;++i)
        {
            Sample a,b;
            if(i%2==0){a=run(0,base);b=run(1,candidate);}
            else{b=run(1,candidate);a=run(0,base);}
            Check(equivalent(a)&&equivalent(b),"stdout_mismatch");
            bw.push_back(a.wall);cw.push_back(b.wall);bc.push_back(a.user+a.kernel);cc.push_back(b.user+b.kernel);
            bm.push_back(static_cast<double>(a.peakWorkingSet));cm.push_back(static_cast<double>(b.peakWorkingSet));
            if(b.wall>a.wall)++slower;
            pairs.push_back({{"order",i%2==0?"baseline-first":"candidate-first"},{"baseline",a.Report()},{"candidate",b.Report()}});
        }
        const auto before=Median(bw),after=Median(cw);
        Check(before>0&&std::isfinite(before)&&std::isfinite(after),"invalid_measurement");
        const auto change=(after/before-1)*100;
        const bool regression=change>=o.regression&&slower*100>=o.samples*80;
        Json args=Json::array();for(const auto& a:o.args)args.push_back(Utf8(a));
        Json report={{"format","project-benchmark-v1"},{"status",regression?"regression_detected":"qualified"},
            {"exitCode",regression?8:0},{"label",Utf8(o.label)},{"configuration",Utf8(o.configuration)},
            {"workspace",Utf8(o.workspace.wstring())},{"arguments",args},{"baseline",base.Identity()},{"candidate",candidate.Identity()},
            {"samplePairs",o.samples},{"warmupsPerArm",1},{"timeoutMilliseconds",o.timeout},{"captureLimitBytesPerSample",CaptureCap},
            {"correctness",{{"method","exact_nonempty_stdout_blake3_and_length_zero_exit"},{"stdoutBlake3",first.outHash},{"stdoutBytes",first.outBytes},{"equivalent",true}}},
            {"declaredDeadlineBudgetMilliseconds",static_cast<std::uint64_t>(o.timeout)*(2*o.samples+2)},
            {"metricsScope","single_root_process; wall is launch attempt to observed root exit, excludes final pipe drain and hashing; CPU is user+kernel; peakCommit is OS peak pagefile charge"},
            {"hostLogicalProcessors",GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)},
            {"summary",{{"baselineMedianWallMilliseconds",before},{"candidateMedianWallMilliseconds",after},{"wallChangePercent",change},
                {"baselineMedianCpuMilliseconds",Median(bc)},{"candidateMedianCpuMilliseconds",Median(cc)},
                {"baselineMedianPeakWorkingSetBytes",Median(bm)},{"candidateMedianPeakWorkingSetBytes",Median(cm)},
                {"slowerPairs",slower},{"regressionMetric","wallMilliseconds"},{"regressionThresholdPercent",o.regression},{"regressionDetected",regression}}},
            {"pairs",pairs},{"approvalAuthority",false},{"sandbox",false}};
        if(o.treeActive)
        {
            report["format"]="project-benchmark-tree-v1";
            report["metricsScope"]="job_tree; wall to observed zero active processes; CPU aggregate job user+kernel; job peak committed bytes; root memory separate";
            report["treeLimits"]={{"activeProcessLimit",o.treeActive},{"observedTotalProcessLimit",o.treeTotal},
                {"totalLimitEnforcement","polled_not_hard"},{"exitObservation","all_admitted_processes_retained_zero_exit"}};
            report["correctness"]["method"]="exact_nonempty_stdout_blake3_and_length_all_observed_zero_exit";
            if(o.build)
            {
                report["format"]="project-benchmark-build-tree-v1";
                report["correctness"]={{"method","declared_input_and_artifact_hashes_before_after_all_observed_zero_exit"},{"equivalent",true}};
                report["buildContract"]={{"path",o.build->path},{"blake3",o.build->hash},{"contract",o.build->data},
                    {"canonicalBlake3",Digest(nlohmann::json::parse(o.build->data.dump()).dump())}};
                report["buildEvidence"]="matched_before_after_each_launch_not_continuously_pinned";
            }
            if(o.clean)
            {
                CleanBuild::VerifyPlan(o.workspace,*o.clean);
                // Recheck every trial, not just its immediate postcondition.
                for(const auto& arm:o.clean->dirs)for(const auto& name:arm)
                {
                    const auto dir=o.workspace/Path(name);
                    Check(Protocol::Gen::WithPinnedInspectionWorkspace(dir,[&]()
                    {Check(Provenance::Equivalent(CleanBuild::VerifyDirectory(dir,*o.clean,true),trialObservations.at(name)),"clean_final_evidence_changed");return true;}),"clean_directory_unavailable");
                }
                report["format"]="project-benchmark-clean-tree-v1";
                report["correctness"]={{"method","fresh_flat_inputs_and_declared_artifact_oracles_all_observed_zero_exit"},{"equivalent",true}};
                report["cleanPlan"]={{"path",o.clean->path},{"blake3",o.clean->hash},{"bytes",o.clean->raw},{"workloadBlake3",CleanBuild::WorkloadHash(*o.clean)},{"observations",trialObservations}};
                report["buildEvidence"]="exact_flat_directory_preflight_before_after_each_launch_and_final_observation";
            }
            auto& summary=report["summary"];
            summary.erase("baselineMedianPeakWorkingSetBytes");summary.erase("candidateMedianPeakWorkingSetBytes");
            for(const auto name:{"rootPeakWorkingSetBytes","rootPeakCommitBytes","jobPeakCommitBytes","observedProcessCount"})
            {
                std::vector<std::uint64_t> a,b;
                for(const auto& pair:pairs){a.push_back(pair.at("baseline").at(name).get<std::uint64_t>());b.push_back(pair.at("candidate").at(name).get<std::uint64_t>());}
                std::string suffix=name;suffix[0]=static_cast<char>(suffix[0]-'a'+'A');
                summary["baselineMedian"+suffix]=ReportAudit::Middle(std::move(a));
                summary["candidateMedian"+suffix]=ReportAudit::Middle(std::move(b));
            }
        }
        if(o.workload)
        {
            const auto& w=*o.workload;
            Protocol::VerifyEvidence(o.workspace,w);
            report["format"]="project-benchmark-structured-v1";
            report["correctness"]={{"method","exact_declared_correctness_string_and_zero_exit"},
                {"expectedCorrectness",w.oracle},{"equivalent",true}};
            report["workload"]={{"manifestPath",w.manifestPath},{"manifestBlake3",w.manifestHash},
                {"caseId",w.caseId},{"caseBlake3",w.caseHash},{"contract",w.identity},
                {"referenceObservation","matched_before_and_after_not_held_pinned_during_runs"},
                {"metricProvenance","declared_by_workload_not_independently_measured"}};
            Json summary=Json::object();
            for(const auto& metric:w.metrics)
            {
                const auto name=metric.name;
                Json a,b;
                if(metric.kind=="uint64")
                {
                    std::vector<std::uint64_t> x,y;
                    for(const auto& pair:pairs)
                    {
                        x.push_back(pair.at("baseline").at("declaredMetrics").at(name).get<std::uint64_t>());
                        y.push_back(pair.at("candidate").at("declaredMetrics").at(name).get<std::uint64_t>());
                    }
                    std::sort(x.begin(),x.end());std::sort(y.begin(),y.end());
                    a=x[x.size()/2];b=y[y.size()/2];
                }
                else
                {
                    std::vector<double> x,y;
                    for(const auto& pair:pairs)
                    {
                        x.push_back(pair.at("baseline").at("declaredMetrics").at(name).get<double>());
                        y.push_back(pair.at("candidate").at("declaredMetrics").at(name).get<double>());
                    }
                    a=Median(x);b=Median(y);
                }
                summary[name]={{"kind",metric.kind},{"unit",metric.unit},{"baselineMedian",a},{"candidateMedian",b}};
            }
            report["declaredMetricSummary"]=std::move(summary);
        }
        return report;
    }
    Options CaseOptions(const Options& source,const Protocol::Workload& w)
    {
        Options o;
        o.workspace=source.workspace;o.baseline=source.baseline;o.candidate=source.candidate;
        o.workload=w;o.configuration=w.configuration;o.label=w.label;o.args=w.args;
        o.samples=w.samples;o.timeout=w.timeout;o.regression=w.regression;
        return o;
    }
    constexpr std::uint64_t SweepDeadlineCap=600000,SweepLaunchCap=128,SweepReportCap=2*1024*1024;
    Json Execute(const Options& o)
    {
        if(o.sweep.empty())
        {
            Image base(o.baseline),candidate(o.candidate);
            return ExecuteCase(o,base,candidate);
        }
        std::uint64_t deadlines=0,launches=0,reportBudget=8192;
        std::vector<Options> cases;
        std::vector<std::uint64_t> caseBudgets;
        for(const auto& w:o.sweep)
        {
            const std::uint64_t count=2ULL*w.samples+2;
            deadlines+=count*w.timeout;launches+=count;
            // Contract and arguments appear in the report; reserve for escaped
            // identity, paths, fixed metadata and worst-case typed sample fields.
            const auto bound=32768ULL+3ULL*w.identity.dump().size()+8192ULL*w.samples;
            reportBudget+=bound;caseBudgets.push_back(bound);
            Check(deadlines<=SweepDeadlineCap&&launches<=SweepLaunchCap&&reportBudget<=SweepReportCap,"sweep_budget");
            cases.push_back(CaseOptions(o,w));
        }
        Image base(o.baseline),candidate(o.candidate);
        // Validate both command lines and all observations before first launch.
        for(const auto& c:cases)
        {
            (void)CommandLine(c,base);(void)CommandLine(c,candidate);
            Protocol::VerifyEvidence(c.workspace,*c.workload);
        }
        Json reports=Json::array();
        bool regression=false;
        for(std::size_t i=0;i<cases.size();++i)
        {
            const auto& c=cases[i];
            try
            {
                auto report=ExecuteCase(c,base,candidate);
                Check(report.dump().size()<=caseBudgets[i],"sweep_report_bound");
                regression|=report.at("exitCode").get<int>()==8;
                reports.push_back(std::move(report));
            }
            catch(const Refusal& e)
            {
                // No successful partial aggregate or case results on refusal.
                return {{"format","project-benchmark-v1"},{"status","refused"},{"reason",e.Reason},
                    {"exitCode",2},{"approvalAuthority",false},{"sweepCaseId",c.workload->caseId},
                    {"completedCaseCount",reports.size()}};
            }
        }
        for(const auto& c:cases)Protocol::VerifyEvidence(c.workspace,*c.workload);
        Json result={{"format","project-benchmark-sweep-v1"},{"status",regression?"regression_detected":"qualified"},
            {"exitCode",regression?8:0},{"caseCount",cases.size()},{"declaredChildLaunches",launches},
            {"declaredDeadlineBudgetMilliseconds",deadlines},{"declaredCaptureBudgetBytes",launches*CaptureCap},
            {"declaredReportBudgetBytes",reportBudget},{"manifestBlake3",o.sweep.front().manifestHash},
            {"baseline",base.Identity()},{"candidate",candidate.Identity()},{"cases",std::move(reports)},
            {"approvalAuthority",false},{"sandbox",false}};
        Check(result.dump().size()<=reportBudget,"sweep_report_bound");
        return result;
    }
    bool IsTreeLaunch(std::wstring_view verb)
    {
        return verb==L"--clean-tree"||verb==L"--build-tree"||verb==L"--process-tree";
    }
    Options ParseTree(int argc,wchar_t** argv)
    {
        if(argc>1&&std::wstring_view(argv[1])==L"--clean-tree")
        {
            Check(argc>=11&&std::wstring_view(argv[2])==L"--plan"&&std::wstring_view(argv[4])==L"--expect-plan"&&
                std::wstring_view(argv[6])==L"--max-active"&&std::wstring_view(argv[8])==L"--max-total","clean_options");
            const auto active=Unsigned(argv[7],2,16),total=Unsigned(argv[9],active,64);
            for(int i=10;i<argc;i+=2)Check(std::wstring_view(argv[i])!=L"--","clean_arguments_in_plan_only");
            // Do not canonicalize a user-selected alias or reparse workspace away.
            for(int i=10;i+1<argc;i+=2)if(std::wstring_view(argv[i])==L"--workspace")
            {
                const Path requested(argv[i+1]);
                Check(LocalAbsolute(requested)&&requested==requested.lexically_normal(),"clean_workspace_path");
                Check(Protocol::Gen::WithPinnedInspectionWorkspace(requested,[]{return true;}),"clean_workspace_path");
            }
            auto o=Parse(argc-9,argv+9);
            Check(!o.workload&&o.sweep.empty()&&o.args.empty(),"clean_raw_options_required");
            o.clean=CleanBuild::Load(o.workspace,Utf8(argv[3]),Utf8(argv[5]),o.samples);
            o.args=o.clean->args;o.treeActive=active;o.treeTotal=total;
            return o;
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--build-tree")
        {
            Check(argc>=11&&std::wstring_view(argv[2])==L"--contract"&&std::wstring_view(argv[4])==L"--expect-contract"&&
                std::wstring_view(argv[6])==L"--max-active"&&std::wstring_view(argv[8])==L"--max-total","build_options");
            const auto active=Unsigned(argv[7],2,16),total=Unsigned(argv[9],active,64);
            for(int i=10;i<argc;i+=2)Check(std::wstring_view(argv[i])!=L"--","build_arguments_in_contract_only");
            auto o=Parse(argc-9,argv+9);
            Check(!o.workload&&o.sweep.empty()&&o.args.empty(),"build_raw_options_required");
            o.build=BuildBenchmark::Load(o.workspace,Utf8(argv[3]),Utf8(argv[5]));
            o.args=o.build->args;o.treeActive=active;o.treeTotal=total;
            return o;
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--process-tree")
        {
            Check(argc>=7&&std::wstring_view(argv[2])==L"--max-active"&&std::wstring_view(argv[4])==L"--max-total","tree_options");
            const auto active=Unsigned(argv[3],2,16),total=Unsigned(argv[5],active,64);
            auto o=Parse(argc-5,argv+5);
            Check(!o.workload&&o.sweep.empty(),"tree_raw_mode_required");
            o.treeActive=active;o.treeTotal=total;
            return o;
        }
        throw Refusal{"tree_launch_required"};
    }
    Json ExecuteTree(int argc,wchar_t** argv,bool withProvenance,bool withProfile=false,bool withCycles=false,bool withGpu=false,bool withGpuMembers=false)
    {
        auto o=ParseTree(argc,argv);
        if(!withProvenance)return Execute(o);
        Json observations=Json::array(),cycles=Json::array(),gpu=Json::array();
        if(withProfile)o.profile=&observations;if(withCycles)o.cycles=&cycles;if(withGpu)o.gpu=&gpu;
        if(withGpuMembers){Check(withGpu&&o.samples<=GpuTreeProfile::MaxPairs,"gpu_tree_sample_bound");o.gpuMembers=true;}
        Image runner(Provenance::ModulePath());
        const auto host=Provenance::Host();Provenance::ValidateHost(host);
        auto report=Execute(o);
        Check(host==Provenance::Host(),"provenance_host_changed");
        if(o.build)BuildBenchmark::Verify(o.workspace,*o.build);
        if(o.clean)CleanBuild::VerifyPlan(o.workspace,*o.clean);
        auto provenance=TreeProvenance::Wrap(report,runner.Identity(),host,o.build?Json(o.build->raw):Json(nullptr));
        if(withProfile)
        {
            auto native=NativeProfile::Wrap(provenance,observations);
            if(withCycles)
            {
                auto cycle=CycleProfile::Wrap(native,cycles);
                if(withGpuMembers)return GpuTreeProfile::Wrap(cycle,gpu);
                if(withGpu)return GpuProfile::Wrap(cycle,gpu);
                return cycle;
            }
            return native;
        }
        return provenance;
    }
    Json TreeProvenanceOffline(int argc,wchar_t** argv)
    {
        const bool inspect=std::wstring_view(argv[1])==L"--inspect-tree-provenance";
        Check(argc==(inspect?5:21),"tree_provenance_options");
        const auto value=[&](int i,std::wstring_view key)
        {
            Check(i+1<argc&&std::wstring_view(argv[i])==key,"tree_provenance_options");
            return std::wstring(argv[i+1]);
        };
        const Path root(value(3,L"--workspace"));
        Check(LocalAbsolute(root)&&root==root.lexically_normal(),"report_workspace_absolute_required");
        const auto prior=Utf8(argv[2]);
        if(inspect)return TreeProvenance::Inspect(root,prior);
        const auto priorHash=Utf8(value(5,L"--expect-prior")),later=Utf8(value(7,L"--against")),laterHash=Utf8(value(9,L"--expect-report"));
        const auto metric=Utf8(value(11,L"--metric")),direction=Utf8(value(13,L"--direction"));
        const auto threshold=Unsigned(value(15,L"--threshold-percent"),1,100);
        const auto rule=Utf8(value(17,L"--runner-rule"));
        Check(value(19,L"--accept-unverified-environment")==L"yes","report_environment_acknowledgement_required");
        Check(Protocol::Hex(priorHash)&&Protocol::Hex(laterHash),"tree_provenance_options");
        const auto a=TreeProvenance::Load(root,prior,priorHash),b=TreeProvenance::Load(root,later,laterHash);
        return TreeProvenance::Compare(a,b,metric,direction,threshold,rule);
    }
}
int wmain(int argc,wchar_t** argv)
{
    try
    {
        if(argc==2&&std::wstring_view(argv[1])==L"--help")
        {
            std::cout<<"BootstrapForgeProjectBenchmark --workspace ABS --baseline ABS.exe --candidate ABS.exe --label NAME --configuration Debug|Release [--samples 3..21 odd] [--timeout-ms 100..120000] [--regression-percent 1..100] [-- ARGS...]\n"
                <<"Catalog mode: --workspace ABS --baseline ABS.exe --candidate ABS.exe --manifest REL --case ID\n"
                <<"Sweep mode: same catalog options with --cases ID1,ID2[,ID3...] (2-8 explicit cases)\n"
                <<"Offline: --inspect-report REL --workspace ABS\n"
                <<"Offline: --compare-report PRIOR --workspace ABS --against LATER --case ID --metric NAME --direction lower|higher --threshold-percent N --accept-unverified-environment yes [--metric-source declared|process]\n"
                <<"Baseline history: --baseline-list STORE --workspace ABS\n"
                <<"Promote: --baseline-promote STORE --workspace ABS --report REL --case ID --expect-head none|HASH --expect-report HASH --accept-unverified-environment yes\n"
                <<"Compare: --baseline-compare STORE --workspace ABS --against REL --expect-head HASH --metric NAME --direction lower|higher --threshold-percent N --accept-unverified-environment yes [--metric-source declared|process]\n"
                <<"Provenance: prefix catalog/sweep with --with-provenance; --inspect-provenance REL --workspace ABS; use --baseline-promote-provenance / --baseline-compare-provenance with same options and envelope digest.\n"
                <<"Policy: --baseline-policy STORE --workspace ABS --against REL --expect-report HASH --policy REL --expect-policy HASH --expect-head HASH --accept-unverified-environment yes\n"
                <<"Tree: prefix raw mode with --process-tree --max-active 2..16 --max-total ACTIVE..64 (observed total cap); separate tree report.\n"
                <<"Clean: --clean-tree --plan REL --expect-plan HASH --max-active N --max-total N followed by raw options, no trailing args.\n"
                <<"Build: --build-tree --contract REL --expect-contract HASH --max-active N --max-total N followed by raw options, no trailing args.\n"
                <<"Tree audit: --inspect-tree REL --workspace ABS; --compare-tree PRIOR --workspace ABS --against LATER --metric NAME --direction lower|higher --threshold-percent N --accept-unverified-environment yes\n"
                <<"Tree provenance: prefix --process-tree, --build-tree or --clean-tree with --with-tree-provenance; --inspect-tree-provenance REL --workspace ABS.\n"
                <<"Compare: --compare-tree-provenance PRIOR --workspace ABS --expect-prior HASH --against LATER --expect-report HASH --metric NAME --direction lower|higher --threshold-percent N --runner-rule require_same|allow_different --accept-unverified-environment yes.\n"
                <<"Tree history: --tree-baseline-list STORE --workspace ABS; --tree-baseline-promote STORE --workspace ABS --report REL --expect-head none|HASH --expect-report HASH --runner-rule require_same|allow_different --accept-unverified-environment yes.\n"
                <<"Tree policy: --tree-baseline-policy STORE --workspace ABS --against REL --expect-report HASH --policy REL --expect-policy HASH --expect-head HASH --accept-unverified-environment yes.\n"
                <<"GPU member profile: prefix a tree launch with --with-gpu-members-profile (3,5,7 pairs); --inspect-gpu-members-profile REL --workspace ABS.\n"
                <<"GPU root profile: prefix a tree launch with --with-gpu-root-profile; --inspect-gpu-root-profile REL --workspace ABS.\n"
                <<"Cycle profile: prefix a tree launch with --with-cycle-profile; --inspect-cycle-profile REL --workspace ABS.\n"
                <<"Native profile: prefix a tree launch with --with-native-profile; --inspect-native-profile REL --workspace ABS.\n"
                <<"Explicit trusted local binaries only; no implicit shell or reset. JSON stdout; exit 8 regression, 2 refusal.\n";
            return 0;
        }
        const bool offline=argc>1&&(std::wstring_view(argv[1])==L"--inspect-report"||std::wstring_view(argv[1])==L"--compare-report"||std::wstring_view(argv[1])==L"--inspect-provenance");
        const bool baseline=argc>1&&(std::wstring_view(argv[1])==L"--baseline-list"||std::wstring_view(argv[1])==L"--baseline-promote"||std::wstring_view(argv[1])==L"--baseline-compare"||std::wstring_view(argv[1])==L"--baseline-promote-provenance"||std::wstring_view(argv[1])==L"--baseline-compare-provenance");
        Json report;
        if(argc>1&&std::wstring_view(argv[1])==L"--with-provenance")
        {
            auto o=Parse(argc-1,argv+1);
            Check(o.workload.has_value()||!o.sweep.empty(),"provenance_catalog_required");
            Image runner(Provenance::ModulePath());
            const auto host=Provenance::Host();Provenance::ValidateHost(host);
            report=Execute(o);
            if(report.at("exitCode")==0||report.at("exitCode")==8)
            {
                Check(host==Provenance::Host(),"provenance_host_changed");
                report=Provenance::Wrap(report,runner.Identity(),host);
            }
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--with-gpu-members-profile")
        {
            Check(argc>2&&IsTreeLaunch(argv[2]),"gpu_tree_required");
            report=ExecuteTree(argc-1,argv+1,true,true,true,true,true);
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--inspect-gpu-members-profile")
        {
            Check(argc==5&&std::wstring_view(argv[3])==L"--workspace","profile_options");
            const Path root(argv[4]);
            Check(LocalAbsolute(root)&&root==root.lexically_normal(),"report_workspace_absolute_required");
            report=GpuTreeProfile::Inspect(root,Utf8(argv[2]));
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--with-gpu-root-profile")
        {
            Check(argc>2&&IsTreeLaunch(argv[2]),"gpu_tree_required");
            report=ExecuteTree(argc-1,argv+1,true,true,true,true);
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--inspect-gpu-root-profile")
        {
            Check(argc==5&&std::wstring_view(argv[3])==L"--workspace","profile_options");
            const Path root(argv[4]);
            Check(LocalAbsolute(root)&&root==root.lexically_normal(),"report_workspace_absolute_required");
            report=GpuProfile::Inspect(root,Utf8(argv[2]));
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--with-cycle-profile")
        {
            Check(argc>2&&IsTreeLaunch(argv[2]),"cycle_tree_required");
            report=ExecuteTree(argc-1,argv+1,true,true,true);
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--inspect-cycle-profile")
        {
            Check(argc==5&&std::wstring_view(argv[3])==L"--workspace","profile_options");
            const Path root(argv[4]);
            Check(LocalAbsolute(root)&&root==root.lexically_normal(),"report_workspace_absolute_required");
            report=CycleProfile::Inspect(root,Utf8(argv[2]));
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--with-native-profile")
        {
            Check(argc>2&&IsTreeLaunch(argv[2]),"profile_tree_required");
            report=ExecuteTree(argc-1,argv+1,true,true);
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--inspect-native-profile")
        {
            Check(argc==5&&std::wstring_view(argv[3])==L"--workspace","profile_options");
            const Path root(argv[4]);
            Check(LocalAbsolute(root)&&root==root.lexically_normal(),"report_workspace_absolute_required");
            report=NativeProfile::Inspect(root,Utf8(argv[2]));
        }
        else if(argc>1&&std::wstring_view(argv[1])==L"--with-tree-provenance")
        {
            Check(argc>2&&IsTreeLaunch(argv[2]),"tree_launch_required");
            report=ExecuteTree(argc-1,argv+1,true);
        }
        else if(argc>1&&IsTreeLaunch(argv[1]))report=ExecuteTree(argc,argv,false);
        else if(argc>1&&(std::wstring_view(argv[1])==L"--inspect-tree"||std::wstring_view(argv[1])==L"--compare-tree"))report=TreeOffline(argc,argv);
        else if(argc>1&&(std::wstring_view(argv[1])==L"--inspect-tree-provenance"||std::wstring_view(argv[1])==L"--compare-tree-provenance"))report=TreeProvenanceOffline(argc,argv);
        else if(argc>1&&(std::wstring_view(argv[1])==L"--tree-baseline-list"||std::wstring_view(argv[1])==L"--tree-baseline-promote"||std::wstring_view(argv[1])==L"--tree-baseline-policy"))report=TreeHistoryCommand(argc,argv);
        else if(argc>1&&std::wstring_view(argv[1])==L"--baseline-policy")report=PolicyCommand(argc,argv);
        else report=baseline?BaselineCommand(argc,argv):offline?Offline(argc,argv):Execute(Parse(argc,argv));std::cout<<report.dump()<<'\n';return report.at("exitCode").get<int>();
    }
    catch(const Refusal& e)
    {
        std::cout<<Json{{"format","project-benchmark-v1"},{"status","refused"},{"reason",e.Reason},{"exitCode",2},{"approvalAuthority",false}}.dump()<<'\n';return 2;
    }
    catch(const std::exception&)
    {
        std::cout<<Json{{"format","project-benchmark-v1"},{"status","failed"},{"reason","unexpected_error"},{"exitCode",7},{"approvalAuthority",false}}.dump()<<'\n';return 7;
    }
}
