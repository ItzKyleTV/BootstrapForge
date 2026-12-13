// PB-03a.2: opt-in observed provenance, not authentication or attestation.
namespace Provenance
{
    using namespace Protocol;
    constexpr std::size_t EnvelopeCap=2*ReportAudit::WireCap+65536;
    Path ModulePath()
    {
        std::array<wchar_t,32768> path{};
        const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
        Check(n>0&&n<path.size(),"provenance_runner_unavailable");
        return Path(std::wstring(path.data(),n));
    }
    Json Host()
    {
        SYSTEM_INFO si{};GetNativeSystemInfo(&si);
        MEMORYSTATUSEX mem{};mem.dwLength=sizeof(mem);
        Check(GlobalMemoryStatusEx(&mem)!=0,"provenance_memory_unavailable");
        OSVERSIONINFOW version{};version.dwOSVersionInfoSize=sizeof(version);
        using VersionFn=LONG(WINAPI*)(OSVERSIONINFOW*);
        const auto lib=GetModuleHandleW(L"ntdll.dll");
        const auto fn=lib?reinterpret_cast<VersionFn>(GetProcAddress(lib,"RtlGetVersion")):nullptr;
        Check(fn&&fn(&version)==0,"provenance_os_unavailable");
        std::string vendor="unavailable",brand="unavailable";
#if defined(_M_IX86) || defined(_M_X64)
        int regs[4]{};__cpuid(regs,0);
        char v[13]{};std::memcpy(v,regs+1,4);std::memcpy(v+4,regs+3,4);std::memcpy(v+8,regs+2,4);vendor=v;
        __cpuid(regs,static_cast<int>(0x80000000u));
        if(static_cast<unsigned>(regs[0])>=0x80000004u)
        {
            char b[49]{};
            for(unsigned i=0;i<3;++i){__cpuid(regs,static_cast<int>(0x80000002u+i));std::memcpy(b+16*i,regs,16);}
            brand=b;
            const auto first=brand.find_first_not_of(' '),last=brand.find_last_not_of(' ');
            brand=first==brand.npos?"unavailable":brand.substr(first,last-first+1);
        }
#endif
        return {{"architecture",si.wProcessorArchitecture},{"processorLevel",si.wProcessorLevel},
            {"processorRevision",si.wProcessorRevision},{"cpuVendor",vendor},{"cpuBrand",brand},
            {"logicalProcessors",GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)},{"processorGroups",GetActiveProcessorGroupCount()},
            {"pageBytes",si.dwPageSize},{"physicalMemoryBytes",mem.ullTotalPhys},
            {"osMajor",version.dwMajorVersion},{"osMinor",version.dwMinorVersion},{"osBuild",version.dwBuildNumber}};
    }
    void ValidateHost(const Json& h)
    {
        Keys(h,{"architecture","processorLevel","processorRevision","cpuVendor","cpuBrand","logicalProcessors",
            "processorGroups","pageBytes","physicalMemoryBytes","osMajor","osMinor","osBuild"});
        for(auto key:{"architecture","processorLevel","processorRevision"})(void)UInt(h.at(key),0,65535);
        (void)Text(h.at("cpuVendor"),64);(void)Text(h.at("cpuBrand"),128);
        (void)UInt(h.at("logicalProcessors"),1,65535);(void)UInt(h.at("processorGroups"),1,65535);
        (void)UInt(h.at("pageBytes"),1,UINT32_MAX);(void)UInt(h.at("physicalMemoryBytes"),1,UINT64_MAX);
        (void)UInt(h.at("osMajor"),1,UINT32_MAX);(void)UInt(h.at("osMinor"),0,UINT32_MAX);(void)UInt(h.at("osBuild"),1,UINT32_MAX);
    }
    Json Cases(const Json& doc,const Json& host)
    {
        Json rows=Json::array();
        for(const auto& v:ReportAudit::Validate(doc))
        {
            const auto& c=*v.report;const auto& w=c.at("workload"),&contract=w.at("contract");
            Check(c.at("hostLogicalProcessors")==host.at("logicalProcessors"),"provenance_host_report_mismatch");
            rows.push_back({{"id",v.id},{"caseBlake3",v.hash},{"baseline",c.at("baseline")},{"candidate",c.at("candidate")},
                {"configuration",c.at("configuration")},{"toolchainDeclaration",contract.at("toolchain")},
                {"referenceDeclarations",contract.at("references")},{"manifestBlake3",w.at("manifestBlake3")}});
        }
        return rows;
    }
    Json Wrap(const Json& report,const Json& runner,const Json& host)
    {
        ValidateHost(host);ReportAudit::Identity(runner);
        const auto raw=report.dump();
        Check(raw.size()<=ReportAudit::WireCap,"provenance_report_bound");
        Json result={{"format","project-benchmark-provenance-v1"},{"status",report.at("status")},{"exitCode",report.at("exitCode")},
            {"reportBytes",raw},{"reportBlake3",Digest(raw)},{"runnerImage",runner},{"host",host},{"cases",Cases(ReportAudit::ReadDocument(raw),host)},
            {"observation","runner_module_path_bytes_pinned_during_run_host_fields_matched_before_after"},
            {"environmentVerified",false},{"executionAuthenticated",false},{"approvalAuthority",false}};
        Check(result.dump().size()<=EnvelopeCap,"provenance_envelope_bound");return result;
    }
    // Compare JSON objects semantically; report whitespace and member order
    // are not meaningful, while the exact source envelope digest is retained.
    bool Equivalent(const Json& a,const Json& b)
    {
        return nlohmann::json::parse(a.dump()).dump()==nlohmann::json::parse(b.dump()).dump();
    }
    struct Decoded
    {
        Json envelope,report;
        std::string reportBytes;
    };
    Decoded Decode(std::string_view raw)
    {
        auto e=Parse(raw,EnvelopeCap);
        Check(e.is_object()&&e.contains("format")&&e.at("format")=="project-benchmark-provenance-v1","provenance_format");
        Keys(e,{"format","status","exitCode","reportBytes","reportBlake3","runnerImage","host","cases","observation",
            "environmentVerified","executionAuthenticated","approvalAuthority"});
        Check(e.at("format")=="project-benchmark-provenance-v1"&&e.at("observation")=="runner_module_path_bytes_pinned_during_run_host_fields_matched_before_after"&&
            e.at("environmentVerified")==false&&e.at("executionAuthenticated")==false&&e.at("approvalAuthority")==false,"provenance_format");
        ReportAudit::Identity(e.at("runnerImage"));ValidateHost(e.at("host"));
        Check(e.at("reportBytes").is_string(),"provenance_report_bytes");
        auto bytes=e.at("reportBytes").get<std::string>();
        Check(bytes.size()<=ReportAudit::WireCap&&Digest(bytes)==ReportAudit::Hash(e.at("reportBlake3")),"provenance_report_digest");
        auto report=ReportAudit::ReadDocument(bytes);
        Check(Equivalent(Cases(report,e.at("host")),e.at("cases"))&&e.at("status")==report.at("status")&&e.at("exitCode")==report.at("exitCode"),"provenance_binding");
        return {std::move(e),std::move(report),std::move(bytes)};
    }
    Json Evidence(const Decoded& d)
    {
        return {{"reportBlake3",d.envelope.at("reportBlake3")},{"runnerImage",d.envelope.at("runnerImage")},
            {"host",d.envelope.at("host")},{"cases",d.envelope.at("cases")},{"executionAuthenticated",false},{"environmentVerified",false}};
    }
    Json Inspect(const Path& root,const std::string& path)
    {
        Check(SafePath(path),"provenance_path");
        const auto raw=Read(root,path,EnvelopeCap);auto d=Decode(raw);
        return {{"format","project-benchmark-provenance-audit-v1"},{"status","validated"},{"exitCode",0},
            {"path",path},{"envelopeBlake3",Digest(raw)},{"bytes",raw.size()},{"provenance",Evidence(d)},
            {"scope","internal_binding_consistency_only_not_execution_attestation"},{"approvalAuthority",false}};
    }
}
