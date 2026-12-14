#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <set>
#include <span>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace
{
    using Json=nlohmann::ordered_json;
    using Path=std::filesystem::path;
    namespace Gen=BootstrapForge::Infrastructure::Generation;
    constexpr std::size_t WireCap=128*1024, FileCap=32*1024*1024, ReadCap=128*1024*1024, RefCap=32;
    struct Invalid {const char* Reason;};
    void Require(bool ok,const char* why){if(!ok)throw Invalid{why};}
    std::string Digest(std::string_view bytes)
    {
        const BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(bytes.data(),bytes.size()))).ToHex();
    }
    std::string Lower(std::string text)
    {
        for(auto& c:text)if(c>='A'&&c<='Z')c+='a'-'A';
        return text;
    }
    bool SafePath(std::string_view path)
    {
        if(path.empty()||path.size()>512||path.front()=='/'||path.back()=='/'||
            path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /")!=path.npos)
            return false;
        for(std::size_t i=0;i<path.size();)
        {
            const auto end=path.find('/',i);
            const auto part=path.substr(i,end==path.npos?path.size()-i:end-i);
            const auto key=Lower(std::string(part)),stem=key.substr(0,key.find('.'));
            if(part.empty()||part.front()==' '||part.back()==' '||part.back()=='.'||
                key==".git"||key==".bootstrapforge"||stem=="con"||stem=="prn"||stem=="aux"||stem=="nul"||
                (stem.size()==4&&(stem.starts_with("com")||stem.starts_with("lpt"))&&stem[3]>='0'&&stem[3]<='9'))
                return false;
            if(end==path.npos)break;
            i=end+1;
        }
        return true;
    }
    bool Hex(std::string_view v)
    {return v.size()==64&&v.find_first_not_of("0123456789abcdef")==v.npos&&v.find_first_not_of('0')!=v.npos;}
    std::string Text(const Json& j,const char* key){return j.at(key).get<std::string>();}
    void Keys(const Json& j,std::initializer_list<std::string_view> keys)
    {
        Require(j.is_object()&&j.size()==keys.size(),"object_shape");
        for(const auto& f:j.items())Require(std::find(keys.begin(),keys.end(),f.key())!=keys.end(),"unknown_key");
    }
    std::uint64_t Number(const Json& value,std::uint64_t min,std::uint64_t max)
    {
        Require(value.is_number_unsigned(),"unsigned_required");
        const auto n=value.get<std::uint64_t>();
        Require(n>=min&&n<=max,"number_bound");
        return n;
    }
    Json Parse(std::string_view bytes)
    {
        Require(!bytes.empty()&&bytes.size()<=WireCap&&!bytes.starts_with("\xef\xbb\xbf")&&
            bytes.find('\0')==bytes.npos,"wire_encoding_or_size");
        std::vector<std::set<std::string>> keys;
        std::size_t events=0;
        return Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json& value){
            Require(depth<=8&&++events<=16000,"parse_bound");
            if(event==Json::parse_event_t::object_start)keys.emplace_back();
            else if(event==Json::parse_event_t::object_end)keys.pop_back();
            else if(event==Json::parse_event_t::key)
                Require(keys.back().insert(value.get<std::string>()).second,"duplicate_key");
            return true;
        });
    }
    struct Ref {std::string PathName,Hash;};
    Ref Reference(const Json& j)
    {
        Keys(j,{"path","blake3"});
        Ref r{Text(j,"path"),Text(j,"blake3")};
        Require(SafePath(r.PathName)&&Hex(r.Hash),"reference_shape");
        return r;
    }
    struct Sample {double Milliseconds;std::uint64_t Bytes,Starts;bool Complete;std::string ResultHash;};
    Sample ReadSample(const Json& j)
    {
        Keys(j,{"milliseconds","responseBytes","processStarts","complete","resultBlake3"});
        const double ms=j.at("milliseconds").get<double>();
        Require(j.at("milliseconds").is_number()&&std::isfinite(ms)&&ms>0&&ms<=3600000,"elapsed_bound");
        const auto hash=Text(j,"resultBlake3");
        Require(Hex(hash)&&j.at("complete").is_boolean(),"sample_shape");
        return {ms,Number(j.at("responseBytes"),1,64*1024*1024),
            Number(j.at("processStarts"),1,1024),j.at("complete").get<bool>(),hash};
    }
    double Median(std::vector<double> v)
    {
        std::sort(v.begin(),v.end());
        const auto mid=v.size()/2;
        return v.size()%2?v[mid]:(v[mid-1]+v[mid])/2;
    }
    Json Observe(const Path& root,const std::string& path,const std::string& workloadPath,const std::string& cfg)
    {
        std::string raw,detail;
        Require(Gen::ReadPinnedEditSource(root,Path(path),WireCap,raw,detail),"benchmark_unavailable");
        const auto doc=Parse(raw);
        Keys(doc,{"schemaVersion","configuration","workload","references","baseline","alternative","pairs"});
        Require(Number(doc.at("schemaVersion"),1,1)==1&&Text(doc,"configuration")==cfg,"configuration_mismatch");
        const auto workload=Reference(doc.at("workload"));
        Require(workload.PathName==workloadPath,"workload_mismatch");
        const auto baseline=Text(doc,"baseline"),alternative=Text(doc,"alternative");
        Require(baseline=="direct"&&(alternative=="inspection_adapter"||alternative=="batch_stat"||
            alternative=="diagnostic_review"),"unsupported_strategy");
        const auto& refs=doc.at("references");
        Require(refs.is_array()&&!refs.empty()&&refs.size()<=RefCap,"reference_count");
        std::vector<Ref> references{workload};
        std::set<std::string> paths{Lower(path),Lower(workload.PathName)};
        Require(paths.size()==2,"duplicate_reference");
        for(const auto& j:refs)
        {
            auto ref=Reference(j);
            Require(paths.insert(Lower(ref.PathName)).second,"duplicate_reference");
            references.push_back(std::move(ref));
        }
        const auto& pairs=doc.at("pairs");
        Require(pairs.is_array()&&pairs.size()>=5&&pairs.size()<=31,"pair_count");
        std::vector<double> baseTimes,altTimes,baseBytes,altBytes;
        bool equivalent=true,startsNoWorse=true,complete=true;
        std::size_t wins=0;
        std::uint64_t baseStarts=0,altStarts=0;
        std::string identity;
        for(const auto& pair:pairs)
        {
            Keys(pair,{"direct","alternative"});
            const auto a=ReadSample(pair.at("direct")),b=ReadSample(pair.at("alternative"));
            if(identity.empty())identity=a.ResultHash;
            equivalent=equivalent&&a.ResultHash==identity&&b.ResultHash==identity;
            complete=complete&&a.Complete&&b.Complete;
            startsNoWorse=startsNoWorse&&b.Starts<=a.Starts;
            baseTimes.push_back(a.Milliseconds);altTimes.push_back(b.Milliseconds);
            baseBytes.push_back(static_cast<double>(a.Bytes));altBytes.push_back(static_cast<double>(b.Bytes));
            baseStarts+=a.Starts;altStarts+=b.Starts;
            if(b.Milliseconds<a.Milliseconds)++wins;
        }
        std::size_t charged=0,matched=0,changed=0,unavailable=0;
        bool resultEvidenceMatched=false;
        Json observations=Json::array();
        for(std::size_t i=0;i<references.size();++i)
        {
            const auto& ref=references[i];
            const auto cap=std::min(FileCap,ReadCap-charged);
            std::string bytes;
            Json row{{"path",ref.PathName},{"expectedBlake3",ref.Hash},{"observedBlake3",nullptr}};
            if(cap&&Gen::ReadPinnedEditSource(root,Path(ref.PathName),cap,bytes,detail))
            {
                charged+=bytes.size();
                const auto hash=Digest(bytes);
                row["observedBlake3"]=hash;
                if(hash==ref.Hash)
                {
                    ++matched;row["state"]="matched";
                    if(i>0&&ref.Hash==identity)resultEvidenceMatched=true;
                }
                else{++changed;row["state"]="changed";}
            }
            else{charged+=cap;++unavailable;row["state"]=cap?"unavailable":"read_budget";}
            observations.push_back(std::move(row));
        }
        const auto baseMedian=Median(baseTimes),altMedian=Median(altTimes);
        const auto byteBase=Median(baseBytes),byteAlt=Median(altBytes);
        const double improvement=100*(1-altMedian/baseMedian);
        const bool fresh=changed==0&&unavailable==0;
        const bool good=fresh&&equivalent&&complete&&resultEvidenceMatched&&startsNoWorse&&improvement>=15&&
            wins*5>=pairs.size()*4&&byteAlt<=byteBase*1.25;
        std::string reason="measured_improvement";
        if(!fresh)reason="evidence_refresh_required";
        else if(!complete||!equivalent)reason="incomplete_or_inequivalent_results";
        else if(!resultEvidenceMatched)reason="result_evidence_unmatched";
        else if(improvement<15)reason="insufficient_elapsed_improvement";
        else if(wins*5<pairs.size()*4)reason="inconsistent_paired_wins";
        else if(!startsNoWorse)reason="increased_process_starts";
        else if(byteAlt>byteBase*1.25)reason="excess_response_bytes";
        return {{"format","agent-performance-policy-v1"},{"policyVersion",1},{"exitCode",fresh&&complete&&equivalent&&resultEvidenceMatched?0:8},
            {"status",fresh&&complete&&equivalent&&resultEvidenceMatched?"observed":"refresh_or_requalify"},
            {"configuration",cfg},{"benchmarkPath",path},{"benchmarkBlake3",Digest(raw)},
            {"workload",doc.at("workload")},{"baseline",baseline},{"alternative",alternative},
            {"recommendation",good?alternative:baseline},{"reason",reason},
            {"samples",pairs.size()},{"pairedWins",wins},{"directMedianMs",baseMedian},{"alternativeMedianMs",altMedian},
            {"elapsedReductionPercent",improvement},{"directMedianResponseBytes",byteBase},
            {"alternativeMedianResponseBytes",byteAlt},{"directTotalProcessStarts",baseStarts},
            {"alternativeTotalProcessStarts",altStarts},{"reportedResultsEquivalent",equivalent},
            {"reportedResultsComplete",complete},{"resultEvidenceMatched",resultEvidenceMatched},
            {"evidenceCounts",{{"matched",matched},{"changed",changed},{"unavailable",unavailable}}},
            {"evidence",std::move(observations)},{"bytesCharged",charged},
            {"measurementOriginAuthenticated",false},{"actualExecutionVerified",false},
            {"workloadGeneralizationSupported",false},{"performancePrediction",nullptr},
            {"requiresFreshVerification",true},{"executionPerformed",false},{"approvalAuthority",false}};
    }
    std::string Ascii(std::wstring_view v)
    {
        Require(v.size()<=512,"argument_size");
        std::string s;
        for(auto c:v){Require(c>=32&&c<=126,"argument_encoding");s.push_back(static_cast<char>(c));}
        return s;
    }
    int Emit(const Json& j)
    {
        const auto wire=j.dump();
        Require(wire.size()<=128*1024,"output_bound");
        std::cout<<wire<<'\n';std::cout.flush();
        return std::cout?j.at("exitCode").get<int>():7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if(_setmode(_fileno(stdout),_O_BINARY)==-1)return 7;
    try
    {
        Require(argc==9,"argument_count");
        Path root;
        std::string path,workload,cfg;
        for(int i=1;i<argc;i+=2)
        {
            const std::wstring_view key(argv[i]);
            if(key==L"--workspace"){Require(root.empty(),"duplicate_workspace");root=Path(argv[i+1]);}
            else if(key==L"--benchmark"){Require(path.empty(),"duplicate_benchmark");path=Ascii(argv[i+1]);}
            else if(key==L"--workload"){Require(workload.empty(),"duplicate_workload");workload=Ascii(argv[i+1]);}
            else if(key==L"--configuration"){Require(cfg.empty(),"duplicate_configuration");cfg=Ascii(argv[i+1]);}
            else throw Invalid{"unknown_argument"};
        }
        Require(root.is_absolute()&&SafePath(path)&&SafePath(workload)&&(cfg=="Debug"||cfg=="Release"),"required_arguments");
        Json report;
        Require(Gen::WithPinnedInspectionWorkspace(root,[&]{report=Observe(root,path,workload,cfg);return true;}),"workspace_unavailable");
        return Emit(report);
    }
    catch(const Invalid& e){return Emit({{"format","agent-performance-policy-v1"},{"exitCode",2},{"status","refused"},{"reason",e.Reason},{"approvalAuthority",false}});}
    catch(const Json::exception&){return Emit({{"format","agent-performance-policy-v1"},{"exitCode",2},{"status","refused"},{"reason","invalid_json"},{"approvalAuthority",false}});}
    catch(...){return Emit({{"format","agent-performance-policy-v1"},{"exitCode",7},{"status","failed"},{"reason","policy_failure"},{"approvalAuthority",false}});}
}
