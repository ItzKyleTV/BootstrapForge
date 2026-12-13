#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/CLI/SafeTerminalText.hpp>
#include <nlohmann/json.hpp>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace
{
    namespace Gen=BootstrapForge::Infrastructure::Generation;
    using Json=nlohmann::ordered_json;
    using Reason=Gen::RecoveryJournalEntryReason;
    std::string_view ReasonName(Reason r)
    {
        switch(r)
        {
        case Reason::None:return "none";
        case Reason::MissingLeaf:return "missing_leaf";
        case Reason::MissingAncestor:return "missing_ancestor";
        case Reason::ReparsePoint:return "reparse_point";
        case Reason::DirectoryConflict:return "directory_conflict";
        case Reason::PermissionDenied:return "permission_denied";
        case Reason::PathAlias:return "path_alias";
        case Reason::PhysicalAlias:return "physical_alias";
        case Reason::IdentityChanged:return "identity_changed";
        case Reason::ReadFailure:return "read_failure";
        default:return "other_unverifiable";
        }
    }
    struct Invalid {};
    void Require(bool ok){if(!ok)throw Invalid{};}
    std::string Ascii(std::wstring_view v)
    {
        Require(!v.empty()&&v.size()<=512);
        std::string s;
        for(auto c:v){Require(c>=32&&c<=126);s.push_back(static_cast<char>(c));}
        Require(s.find('\\')==s.npos);
        return s;
    }
    std::string Lower(std::string s)
    {
        for(auto& c:s)if(c>='A'&&c<='Z')c+='a'-'A';
        return s;
    }
    int Emit(Json j,int code)
    {
        j["format"]="edit-staging-preflight-v1";
        j["exitCode"]=code;
        j["approvalAuthority"]=false;
        j["executionPerformed"]=false;
        j["workspaceChanged"]=false;
        j["futureAccessGuaranteed"]=false;
        j["journalQualified"]=false;
        j["batchQualified"]=false;
        j["contentVerified"]=false;
        const auto bytes=j.dump();
        if(bytes.size()>64*1024)return 7;
        std::cout<<bytes<<'\n';std::cout.flush();
        return std::cout?code:7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if(_setmode(_fileno(stdout),_O_BINARY)==-1)return 7;
    try
    {
        Require(argc>=5&&argc<=35&&argc%2==1);
        std::filesystem::path root;
        std::vector<std::string> paths;
        std::set<std::string> seen;
        for(int i=1;i<argc;i+=2)
        {
            const std::wstring_view key(argv[i]);
            if(key==L"--workspace")
            {
                Require(root.empty());root=std::filesystem::path(argv[i+1]);
            }
            else if(key==L"--path")
            {
                auto p=Ascii(argv[i+1]);
                Require(seen.insert(Lower(p)).second);
                paths.push_back(std::move(p));
            }
            else throw Invalid{};
        }
        Require(root.is_absolute()&&!paths.empty());
        Json rows=Json::array();
        std::size_t passed=0;
        const bool opened=Gen::WithPinnedInspectionWorkspace(root,[&]{
            for(const auto& p:paths)
            {
                Reason reason=Reason::ReadFailure;
                std::string detail;
                const bool ok=Gen::ProbePinnedEditStagingAccess(root,std::filesystem::path(p),reason,detail);
                if(ok)++passed;
                rows.push_back({{"path",p},{"targetProbePassed",ok},{"reason",ReasonName(reason)},
                    {"detail",BootstrapForge::CLI::Details::RenderSafeTerminalField(detail,512)}});
            }
            return true;
        });
        if(!opened)return Emit({{"status","workspace_unavailable"},{"targets",Json::array()}},8);
        const bool complete=passed==paths.size();
        return Emit({{"status",complete?"observed":"blocked"},{"passed",passed},
            {"requested",paths.size()},{"targets",std::move(rows)}},complete?0:8);
    }
    catch(const Invalid&){return Emit({{"status","refused"},{"reason","invalid_arguments"}},2);}
    catch(...){return Emit({{"status","failed"},{"reason","preflight_failure"}},7);}
}
