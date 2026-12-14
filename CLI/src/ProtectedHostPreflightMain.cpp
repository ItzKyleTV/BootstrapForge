#include <BootstrapForge/CLI/AgentProtectedHostLaunch.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <filesystem>
#include <utility>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <fcntl.h>
#include <io.h>

namespace
{
    using namespace BootstrapForge::CLI;
    using Json = nlohmann::ordered_json;
    using A = ProtectedHostAccountStatus;
    using C = ProtectedHostConfigurationStatus;
    using H = AgentProtectedHostStatus;
    using L = ProtectedHostLaunchStatus;
    using S = AgentStorageStatus;
    namespace Gen = BootstrapForge::Infrastructure::Generation;
    std::string_view Name(A s)
    {
        switch(s)
        {
        case A::Ready:return "ready";
        case A::InvalidExpectedSid:return "invalid_expected_sid";
        case A::IdentityMismatch:return "identity_mismatch";
        case A::Impersonating:return "impersonating";
        case A::ElevatedOrSplitToken:return "elevated_or_split_token";
        case A::AdministratorGroupPresent:return "administrator_group_present";
        case A::HighRiskPrivilegePresent:return "high_risk_privilege_present";
        default:return "unavailable";
        }
    }
    std::string_view Name(C s)
    {
        switch(s)
        {
        case C::Ready:return "ready";
        case C::InvalidMessage:return "invalid_message";
        case C::LimitExceeded:return "limit_exceeded";
        case C::UnsupportedSchema:return "unsupported_schema";
        case C::FingerprintMismatch:return "fingerprint_mismatch";
        case C::InvalidConfiguration:return "invalid_configuration";
        default:return "unsupported_platform";
        }
    }
    std::string_view Name(H s)
    {
        switch(s)
        {
        case H::Ready:return "ready";
        case H::InvalidConfiguration:return "invalid_configuration";
        case H::PeerIdentityDenied:return "peer_identity_denied";
        case H::StorageDenied:return "storage_denied";
        default:return "unavailable";
        }
    }
    std::string_view Name(L s)
    {
        switch(s)
        {
        case L::Ready:return "ready";
        case L::InvalidPolicy:return "invalid_policy";
        case L::ConfigurationDenied:return "configuration_denied";
        case L::AccountDenied:return "account_denied";
        case L::HostQualificationDenied:return "host_qualification_denied";
        default:return "unavailable";
        }
    }
    template<class T> Json Field(const std::optional<T>& s)
    {
        return s ? Json(Name(*s)) : Json(nullptr);
    }
    int Emit(Json j,int exit)
    {
        j["format"]="protected-host-preflight-v1";
        j["exitCode"]=exit;
        j["observationOnly"]=true;
        j["approvalAuthority"]=false;
        j["serviceInvoked"]=false;
        j["transportPerformed"]=false;
        j["workspaceChanged"]=false;
        j["accountIsolationAttested"]=false;
        j["launcherProvenanceAttested"]=false;
        j["configurationOriginAttested"]=false;
        j["futureAccessGuaranteed"]=false;
        std::cout<<j.dump()<<'\n';
        std::cout.flush();
        return std::cout?exit:7;
    }
    struct Invalid {};
    void Require(bool ok){if(!ok)throw Invalid{};}
    std::string Ascii(std::wstring_view v,std::size_t cap)
    {
        Require(!v.empty()&&v.size()<=cap);
        std::string s;
        for(auto c:v){Require(c>=32&&c<=126);s.push_back(static_cast<char>(c));}
        return s;
    }
    std::filesystem::path ObservationPath(std::wstring_view v)
    {
        const auto value=Ascii(v,1024);
        Require(value.size()>3&&value[0]>='A'&&value[0]<='Z'&&
            value[1]==':'&&value[2]=='/'&&value.back()!='/');
        for(std::size_t i=3;i<value.size();)
        {
            const auto end=value.find('/',i);
            const auto component=std::string_view(value).substr(i,
                end==value.npos?value.size()-i:end-i);
            Require(!component.empty()&&component.size()<=255&&
                component.front()!=' '&&component.back()!=' '&&component.back()!='.'&&
                component.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.- ")==component.npos);
            auto stem=std::string(component.substr(0,component.find('.')));
            std::transform(stem.begin(),stem.end(),stem.begin(),
                [](char c){return c>='A'&&c<='Z'?static_cast<char>(c+('a'-'A')):c;});
            while(!stem.empty()&&stem.back()==' ')stem.pop_back();
            Require(stem!="con"&&stem!="prn"&&stem!="aux"&&stem!="nul"&&
                !(stem.size()==4&&(stem.starts_with("com")||stem.starts_with("lpt"))&&
                    stem[3]>='0'&&stem[3]<='9'));
            if(end==value.npos)break;
            i=end+1;
        }
        auto path=std::filesystem::path(value).make_preferred();
        Require(path.is_absolute()&&path.lexically_normal()==path);
        return path;
    }
    std::string_view Name(S s)
    {
        switch(s)
        {
        case S::Ready:return "ready";
        case S::InvalidConfiguration:return "invalid_configuration";
        case S::DirectoryIdentityDenied:return "directory_identity_denied";
        case S::WorkspaceOverlapOrUnavailable:return "workspace_overlap_or_unavailable";
        case S::PrivateAclDenied:return "private_acl_denied";
        default:return "unavailable";
        }
    }
    Json Identity(const Gen::PinnedEditDirectories& i)
    {
        return {{"workspaceBlake3",i.WorkspaceIdentityBlake3},
            {"directoryBlake3",i.JournalDirectoryIdentityBlake3}};
    }
    int ObserveStorage(const std::map<std::wstring,std::wstring>& args,
        std::wstring_view sid)
    {
        const auto ledger=ObservationPath(args.at(L"--ledger-root"));
        const auto records=ObservationPath(args.at(L"--records-directory"));
        const auto workspace=ObservationPath(args.at(L"--workspace"));
        const auto journal=ObservationPath(args.at(L"--journal-directory"));
        const auto account=QualifyProtectedHostAccount(sid);
        Json report{{"mode","storage_observe"},{"status",Name(account)},
            {"account",Name(account)},{"storage",nullptr},
            {"ledgerIdentity",nullptr},{"workspaceIdentity",nullptr},
            {"enrollmentEstablished",false}};
        if(account!=A::Ready)return Emit(std::move(report),account==A::Unavailable?7:8);
        Gen::PinnedEditDirectories ledgerId,workspaceId;
        const auto observe=[](const auto& root,const auto& child,auto& identity){
            return Gen::WithPinnedEditDirectories(root,child,[&](const auto& current){
                identity=current;return true;
            });
        };
        if(!observe(ledger,records,ledgerId)||!observe(workspace,journal,workspaceId))
        {
            report["status"]="directory_identity_denied";
            return Emit(std::move(report),8);
        }
        const AgentLedgerBinding binding{ledger,records,ledgerId,true};
        const std::array<AgentWorkspaceBinding,1> registry{{
            {"observation","observation",workspace,journal,workspaceId}}};
        const auto storage=QualifyAgentHostStorage(binding,registry);
        report["status"]=Name(storage);
        report["storage"]=Name(storage);
        if(storage==S::Ready)
        {
            report["ledgerIdentity"]=Identity(ledgerId);
            report["workspaceIdentity"]=Identity(workspaceId);
        }
        return Emit(std::move(report),storage==S::Ready?0:storage==S::Unavailable?7:8);
    }
    int Exit(A s)
    {
        return s==A::Ready?0:s==A::Unavailable?7:8;
    }
    int Exit(L s)
    {
        return s==L::Ready?0:s==L::Unavailable?7:8;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if(_setmode(_fileno(stdout),_O_BINARY)==-1)return 7;
    try
    {
        Require(argc==4||argc==8||argc==12);
        const std::wstring_view mode(argv[1]);
        Require((mode==L"--account-only"&&argc==4)||(mode==L"--configuration-stdin"&&argc==8)||
            (mode==L"--storage-observe"&&argc==12));
        std::map<std::wstring,std::wstring> args;
        for(int i=2;i<argc;i+=2)
        {
            const std::wstring key(argv[i]);
            Require(key==L"--expect-host-sid"||
                (mode==L"--configuration-stdin"&&(key==L"--expect-config-blake3"||key==L"--principal"))||
                (mode==L"--storage-observe"&&(key==L"--ledger-root"||key==L"--records-directory"||
                    key==L"--workspace"||key==L"--journal-directory")));
            Require(args.emplace(key,argv[i+1]).second);
        }
        const auto& sid=args.at(L"--expect-host-sid");
        Require(!sid.empty()&&sid.size()<=184);
        if(mode==L"--account-only")
        {
            const auto status=QualifyProtectedHostAccount(sid);
            return Emit({{"mode","account_only"},{"status",Name(status)},{"account",Name(status)},
                {"configuration",nullptr},{"qualification",nullptr}},Exit(status));
        }
        if(mode==L"--storage-observe")return ObserveStorage(args,sid);
        const auto digest=Ascii(args.at(L"--expect-config-blake3"),64);
        const auto principal=Ascii(args.at(L"--principal"),64);
        // Require closed finite stdin. Never accept a console prompt as input.
        if(_isatty(_fileno(stdin))||_setmode(_fileno(stdin),_O_BINARY)==-1)
            return Emit({{"status","invalid_input_stream"}},2);
        std::string bytes;
        std::array<char,4096> block{};
        while(std::cin)
        {
            std::cin.read(block.data(),static_cast<std::streamsize>(block.size()));
            const auto count=static_cast<std::size_t>(std::cin.gcount());
            if(count>MaximumProtectedHostConfigurationBytes-bytes.size())
                return Emit({{"status","limit_exceeded"}},2);
            bytes.append(block.data(),count);
        }
        if(std::cin.bad()||!std::cin.eof())
            return Emit({{"status","input_failure"}},7);
        const auto report=QualifyProtectedHostLaunch(bytes,{digest,sid,principal});
        // This executable deliberately never links a call to the serving entry point.
        if(report.ServeInvoked||report.Service)return Emit({{"status","unexpected_service_state"}},7);
        return Emit({{"mode","configuration_stdin"},{"status",Name(report.Status)},
            {"configuration",Field(report.Configuration)},{"account",Field(report.Account)},
            {"qualification",Field(report.Qualification)},{"configurationBytes",bytes.size()}},Exit(report.Status));
    }
    catch(const Invalid&){return Emit({{"status","invalid_arguments"}},2);}
    catch(const std::out_of_range&){return Emit({{"status","invalid_arguments"}},2);}
    catch(...){return Emit({{"status","unavailable"}},7);}
}
