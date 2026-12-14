// PB-04a: bounded trusted job tree. Notification delivery is not guaranteed;
// success requires every admitted process to have a retained, zero-exit handle.
namespace Tree
{
    struct Monitor
    {
        HANDLE job;
        Handle port;
        DWORD rootPid=0;
        unsigned totalLimit;
        std::map<DWORD,std::unique_ptr<Handle>> descendants;
        bool limitNotice=false;
        explicit Monitor(HANDLE j,unsigned total):job(j),port(CreateIoCompletionPort(INVALID_HANDLE_VALUE,nullptr,0,1)),totalLimit(total)
        {
            Check(port.Valid(),"tree_completion_port_failed");
            JOBOBJECT_ASSOCIATE_COMPLETION_PORT assoc{};
            assoc.CompletionKey=this;assoc.CompletionPort=port.value;
            Check(SetInformationJobObject(job,JobObjectAssociateCompletionPortInformation,&assoc,sizeof(assoc))!=0,"tree_completion_port_failed");
        }
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION Accounting() const
        {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
            Check(QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&a,sizeof(a),nullptr)!=0,"tree_accounting_failed");
            return a;
        }
        void Observe(DWORD pid)
        {
            if(!pid||pid==rootPid||descendants.contains(pid))return;
            // An exited process may disappear before OpenProcess. Do not
            // substitute a notification for an exit-code observation.
            Handle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid));
            if(!h.Valid())return;
            BOOL member=FALSE;
            if(!IsProcessInJob(h.value,job,&member)||!member)return;
            Check(descendants.size()+1<totalLimit,"tree_total_process_limit");
            auto retained=std::make_unique<Handle>();
            retained->Reset(h.value);h.value=nullptr;
            descendants.emplace(pid,std::move(retained));
        }
        void Notifications()
        {
            // Bound each polling iteration even under a busy or faulty workload.
            for(unsigned i=0;i<512;++i)
            {
                DWORD message=0;ULONG_PTR key=0;LPOVERLAPPED value=nullptr;
                if(!GetQueuedCompletionStatus(port.value,&message,&key,&value,0))
                {
                    Check(GetLastError()==WAIT_TIMEOUT,"tree_completion_port_failed");return;
                }
                Check(key==reinterpret_cast<ULONG_PTR>(this),"tree_completion_key");
                if(message==JOB_OBJECT_MSG_ACTIVE_PROCESS_LIMIT)limitNotice=true;
                if(message==JOB_OBJECT_MSG_NEW_PROCESS||message==JOB_OBJECT_MSG_EXIT_PROCESS||message==JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS)
                    Observe(static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(value)));
            }
        }
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION Poll()
        {
            Notifications();
            auto a=Accounting();
            Check(!limitNotice&&a.TotalTerminatedProcesses==0,"tree_process_limit_or_termination");
            Check(a.TotalProcesses<=totalLimit,"tree_total_process_limit");
            // Active count is hard-capped at 16. Query list as a second
            // observation route, independent of optional job notifications.
            alignas(JOBOBJECT_BASIC_PROCESS_ID_LIST) std::array<std::byte,
                offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST,ProcessIdList)+64*sizeof(ULONG_PTR)> buffer{};
            auto* ids=reinterpret_cast<JOBOBJECT_BASIC_PROCESS_ID_LIST*>(buffer.data());
            Check(QueryInformationJobObject(job,JobObjectBasicProcessIdList,ids,static_cast<DWORD>(buffer.size()),nullptr)!=0,"tree_pid_observation_failed");
            Check(ids->NumberOfProcessIdsInList<=64,"tree_pid_observation_failed");
            for(DWORD i=0;i<ids->NumberOfProcessIdsInList;++i)Observe(static_cast<DWORD>(ids->ProcessIdList[i]));
            return a;
        }
        void VerifyExited(const JOBOBJECT_BASIC_ACCOUNTING_INFORMATION& a)
        {
            Check(a.ActiveProcesses==0,"tree_not_quiescent");
            Notifications();
            Check(!limitNotice&&a.TotalTerminatedProcesses==0,"tree_process_limit_or_termination");
            Check(a.TotalProcesses==descendants.size()+1,"tree_exit_observation_incomplete");
            for(const auto& [pid,h]:descendants)
            {
                DWORD code=0;
                Check(WaitForSingleObject(h->value,0)==WAIT_OBJECT_0&&GetExitCodeProcess(h->value,&code)!=0,"tree_exit_observation_incomplete");
                Check(code==0,"tree_nonzero_descendant_exit");
            }
        }
    };
    bool Cleanup(HANDLE job,HANDLE root) noexcept
    {
        // Retain the job handle until zero active members has been observed.
        // KILL_ON_JOB_CLOSE remains a fallback, not a confirmation.
        (void)TerminateJobObject(job,1);
        const auto deadline=Clock::now()+std::chrono::seconds(5);
        do
        {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION a{};
            if(QueryInformationJobObject(job,JobObjectBasicAccountingInformation,&a,sizeof(a),nullptr)&&
                a.ActiveProcesses==0&&WaitForSingleObject(root,0)==WAIT_OBJECT_0)return true;
            Sleep(1);
        }while(Clock::now()<deadline);
        return false;
    }
}
