#include <BootstrapForge/CLI/AgentRequestCodec.hpp>
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <fcntl.h>
#include <io.h>

namespace
{
    namespace CLI=BootstrapForge::CLI;
    namespace Gen=BootstrapForge::Infrastructure::Generation;
    using Json=nlohmann::ordered_json;
    using Path=std::filesystem::path;
    constexpr std::size_t SourceCap=2*1024*1024, AggregateCap=16*1024*1024;
    struct Invalid {const char* Reason;};
    void Require(bool ok,const char* why){if(!ok)throw Invalid{why};}
    std::string Digest(std::string_view bytes)
    {
        return BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher{}.Compute(
            std::as_bytes(std::span(bytes.data(),bytes.size()))).ToHex();
    }
    std::string Ascii(std::wstring_view value)
    {
        Require(!value.empty()&&value.size()<=1024,"argument_size");
        std::string out;
        for(auto c:value){Require(c>=32&&c<=126,"argument_encoding");out.push_back(static_cast<char>(c));}
        return out;
    }
    std::string Fold(std::string s)
    {
        for(auto& c:s)if(c>='A'&&c<='Z')c+='a'-'A';
        return s;
    }
    std::string Read(const Path& root,const std::string& path,std::size_t cap)
    {
        Require(cap>0&&path.find('\\')==path.npos,"invalid_path_or_budget");
        std::string bytes,detail;
        Require(Gen::ReadPinnedEditSource(root,Path(path),cap,bytes,detail),"pinned_read_unavailable");
        return bytes;
    }
    // ParseDelegatedEditReview already refuses duplicate keys and bounds input.
    // The nested handoff is decoded again with the actual wire decoder.
    struct Review
    {
        CLI::DelegatedEditReview Value;
        Json Handoff;
        std::string DigestValue;
    };
    Review ReadReview(const Path& root,const std::string& path,const std::string& proposal,
        const std::string& requestId,const std::string& alias)
    {
        const auto raw=Read(root,path,CLI::MaximumDelegatedReviewBytes);
        const auto review=CLI::ParseDelegatedEditReview(raw);
        Require(review.Status==CLI::DelegatedEditReviewStatus::Ready,"invalid_compact_review");
        auto wire=Json::parse(raw).at("agentHandoff");
        Require(wire.is_object()&&wire.contains("requestId")&&wire.at("requestId").is_null()&&
            wire.contains("workspaceAlias")&&wire.at("workspaceAlias").is_null(),"handoff_not_unbound");
        wire["requestId"]=requestId;wire["workspaceAlias"]=alias;
        const auto decoded=CLI::DecodeAgentEditRequest(wire.dump());
        Require(decoded.Status==CLI::AgentRequestDecodeStatus::Ready&&decoded.Request.has_value(),
            "invalid_wire_handoff");
        Require(decoded.Request->ProposalBytes==proposal&&
            decoded.Request->ExpectedProposalBlake3==Digest(proposal),"proposal_mismatch");
        Require(CLI::CompareDelegatedEditReviews(review.Review,decoded.Request->ExpectedReview)==
            CLI::DelegatedEditReviewStatus::Ready,"handoff_review_mismatch");
        return {review.Review,std::move(wire),Digest(raw)};
    }
    Json Package(const Path& root,const std::map<std::wstring,std::string>& args)
    {
        const auto proposal=Read(root,args.at(L"--proposal"),CLI::MaximumDelegatedProposalBytes);
        const auto retained=ReadReview(root,args.at(L"--retained"),proposal,
            args.at(L"--request-id"),args.at(L"--workspace-alias"));
        const auto fresh=ReadReview(root,args.at(L"--fresh"),proposal,
            args.at(L"--request-id"),args.at(L"--workspace-alias"));
        Require(CLI::CompareDelegatedEditReviews(retained.Value,fresh.Value)==
            CLI::DelegatedEditReviewStatus::Ready,"review_changed");
        Require(retained.Handoff==fresh.Handoff,"wire_identity_changed");
        std::set<std::string> inputs{Fold(args.at(L"--proposal")),Fold(args.at(L"--retained")),Fold(args.at(L"--fresh"))};
        std::size_t consumed=0;
        Json targets=Json::array();
        bool all=true;
        for(const auto& target:fresh.Value.OrderedTargets)
        {
            Require(!inputs.contains(Fold(target.Path)),"target_overlaps_input");
            std::string bytes,detail;
            const auto cap=std::min(SourceCap,AggregateCap-consumed);
            const bool read=cap&&Gen::ReadPinnedEditSource(root,Path(target.Path),cap,bytes,detail);
            consumed+=read?bytes.size():cap;
            const auto current=read?Digest(bytes):std::string{};
            const bool match=read&&current==target.OriginalBlake3;
            all=all&&match;
            targets.push_back({{"path",target.Path},{"originalBlake3",target.OriginalBlake3},
                {"observedBlake3",read?Json(current):Json(nullptr)},
                {"state",match?"matched":read?"changed":cap?"unavailable":"read_budget"}});
        }
        const auto wire=fresh.Handoff.dump();
        return {{"status",all?"packaged":"refresh_required"},{"exitCode",all?0:8},
            {"retainedReviewBlake3",retained.DigestValue},{"freshReviewBlake3",fresh.DigestValue},
            {"proposalBlake3",Digest(proposal)},{"planBlake3",fresh.Value.PlanBlake3},
            {"targetEvidence",std::move(targets)},{"sourceBytesCharged",consumed},
            {"requestBlake3",all?Json(Digest(wire)):Json(nullptr)},
            {"requestBytes",all?Json(wire.size()):Json(nullptr)},
            {"requestJson",all?Json(wire):Json(nullptr)}};
    }
    int Emit(Json j)
    {
        j["format"]="agent-request-package-v1";
        j["approvalAuthority"]=false;j["transportPerformed"]=false;
        j["executionPerformed"]=false;j["workspaceChanged"]=false;
        j["reviewOriginAuthenticated"]=false;j["requestIdReserved"]=false;
        j["workspaceAliasEnrolled"]=false;j["freshPlanRecomputed"]=false;
        j["atomicSnapshot"]=false;j["requiresHostReview"]=true;
        const auto wire=j.dump();
        if(wire.size()>8*1024*1024)return 7;
        std::cout<<wire<<'\n';std::cout.flush();
        return std::cout?j.at("exitCode").get<int>():7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if(_setmode(_fileno(stdout),_O_BINARY)==-1)return 7;
    try
    {
        Require(argc==13,"argument_count");
        Path root;
        std::map<std::wstring,std::string> args;
        for(int i=1;i<argc;i+=2)
        {
            const std::wstring key(argv[i]);
            if(key==L"--workspace"){Require(root.empty(),"duplicate_workspace");root=Path(argv[i+1]);}
            else
            {
                Require(key==L"--proposal"||key==L"--retained"||key==L"--fresh"||
                    key==L"--request-id"||key==L"--workspace-alias","unknown_argument");
                Require(args.emplace(key,Ascii(argv[i+1])).second,"duplicate_argument");
            }
        }
        Require(root.is_absolute()&&args.size()==5,"required_arguments");
        std::set<std::string> distinct;
        for(const auto* key:{L"--proposal",L"--retained",L"--fresh"})
            Require(distinct.insert(Fold(args.at(key))).second,"duplicate_input_path");
        Json result;
        Require(Gen::WithPinnedInspectionWorkspace(root,[&]{result=Package(root,args);return true;}),
            "workspace_unavailable");
        return Emit(std::move(result));
    }
    catch(const Invalid& e){return Emit({{"status","refused"},{"exitCode",2},{"reason",e.Reason}});}
    catch(...){return Emit({{"status","failed"},{"exitCode",7},{"reason","package_failure"}});}
}
