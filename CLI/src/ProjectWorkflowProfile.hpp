// WA26: explicitly selected project onboarding and advisory paired measurements.
// Retained timing claims are not authenticated; no commands or policy are applied.
namespace ProjectWorkflowProfile
{
    using RecoveryCheckpoint::Ref;
    using RecoveryCheckpoint::DecodeRef;
    using RecoveryCheckpoint::RefJson;
    using RecoveryCheckpoint::ReadRef;
    constexpr std::size_t ToolCap=16*1024*1024;
    std::string CacheValue(const std::string& raw,const std::string& key)
    {
        std::string value;bool found=false;
        for(std::size_t begin=0;begin<raw.size();)
        {
            const auto end=raw.find('\n',begin);
            auto line=raw.substr(begin,end==raw.npos?raw.size()-begin:end-begin);
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            if(line.starts_with(key+":"))
            {
                const auto eq=line.find('=');
                Require(!found&&eq!=line.npos&&eq+1<line.size(),"profile_cache_value");
                value=line.substr(eq+1);found=true;
            }
            if(end==raw.npos)break;
            begin=end+1;
        }
        Require(found,"profile_cache_value");return value;
    }
    double Number(const Json& j,double lo,double hi)
    {
        Require(j.is_number(),"profile_measurement_number");
        const auto n=j.get<double>();
        Require(n>=lo&&n<=hi,"profile_measurement_range");return n;
    }
    double Median(std::vector<double> v)
    {std::sort(v.begin(),v.end());return v[v.size()/2];}
    Json Run(const Path& registry,const Path& project,const std::string& selector,const std::string& digest)
    {
        const auto raw=ReadRef(registry,{selector,digest});const auto m=ParseWire(raw);
        Keys(m,{"format","workspace","project","configuration","anchors","buildCache","tool","measurement"});
        const auto projectKey=RecoveryCheckpoint::WorkspaceKey(project),name=Text(m,"project",96),cfg=Text(m,"configuration",16);
        Require(m.at("format")=="project-workflow-profile-v1"&&m.at("workspace")==projectKey&&Name(name)&&
            (cfg=="Release"||cfg=="Debug"),"profile_workspace_or_configuration");
        const auto& entries=m.at("anchors");
        Require(entries.is_array()&&entries.size()>=2&&entries.size()<=8,"profile_anchor_count");
        std::vector<Ref> anchors;std::set<std::string> seen;Json expected=Json::array();
        for(const auto& item:entries)
        {
            const auto ref=DecodeRef(item);Require(seen.insert(Lower(ref.path)).second,"profile_duplicate_anchor");
            const auto bytes=ReadRef(project,ref);
            expected.push_back({{"path",ref.path},{"blake3",ref.hash},{"sizeBytes",bytes.size()}});
            anchors.push_back(ref);
        }
        Require(seen.contains("cmakelists.txt"),"profile_root_anchor");
        const auto cache=DecodeRef(m.at("buildCache"));
        Require(Lower(cache.path).ends_with("/cmakecache.txt")&&!seen.contains(Lower(cache.path)),"profile_cache_path");
        const auto cacheRaw=Read(project,cache.path,FileCap);
        Require(Digest(cacheRaw)==cache.hash,"profile_cache_changed");
        auto home=Lower(CacheValue(cacheRaw,"CMAKE_HOME_DIRECTORY"));std::replace(home.begin(),home.end(),'\\','/');
        const auto generator=CacheValue(cacheRaw,"CMAKE_GENERATOR"),configs=CacheValue(cacheRaw,"CMAKE_CONFIGURATION_TYPES");
        Require(home==projectKey&&generator=="Visual Studio 17 2022","profile_cache_workspace");
        Require((";"+configs+";").find(";"+cfg+";")!=std::string::npos,"profile_cache_configuration");
        const auto testing=CacheValue(cacheRaw,"BUILD_TESTING");
        Require(testing=="ON"||testing=="OFF","profile_cache_testing");
        const auto tool=DecodeRef(m.at("tool"));
        Require(Lower(tool.path).ends_with("/bootstrapforgecli.exe"),"profile_tool_path");
        const auto toolBytes=Read(registry,tool.path,ToolCap);Require(Digest(toolBytes)==tool.hash,"profile_tool_changed");
        const auto measurement=DecodeRef(m.at("measurement"));Require(Lower(measurement.path)!=Lower(selector),"profile_measurement_alias");
        const auto receiptRaw=ReadRef(registry,measurement);const auto r=ParseWire(receiptRaw);
        Keys(r,{"format","workspace","toolBlake3","scope","pairs"});
        Require(r.at("format")=="project-workflow-paired-observation-v1"&&r.at("workspace")==projectKey&&
            r.at("toolBlake3")==tool.hash&&r.at("scope")=="caller_connector_wall_and_native_cli_wall","profile_measurement_identity");
        const auto& pairs=r.at("pairs");Require(pairs.is_array()&&pairs.size()==3,"profile_pair_count");
        std::vector<double> serial,batch,serialNative,batchNative,serialBytes,batchBytes;std::size_t wins=0;
        for(std::size_t i=0;i<pairs.size();++i)
        {
            const auto& p=pairs[i];Keys(p,{"pair","first","serial","batch"});
            Require(p.at("pair").is_number_unsigned()&&p.at("pair")==i&&p.at("first")==(i%2?"batch":"serial"),"profile_pair_order");
            const auto arm=[&](const Json& a,std::size_t calls,std::vector<double>& wall,std::vector<double>& native,std::vector<double>& bytes)
            {
                Keys(a,{"calls","wallMs","nativeMs","visibleCodeUnits","files"});
                Require(a.at("calls").is_number_unsigned()&&a.at("calls")==calls&&a.at("files")==expected,"profile_pair_equivalence");
                wall.push_back(Number(a.at("wallMs"),1,600000));
                native.push_back(Number(a.at("nativeMs"),0,600000));
                bytes.push_back(Number(a.at("visibleCodeUnits"),1,1048576));
            };
            arm(p.at("serial"),anchors.size(),serial,serialNative,serialBytes);arm(p.at("batch"),1,batch,batchNative,batchBytes);
            if(batch.back()<serial.back())++wins;
        }
        const auto s=Median(serial),b=Median(batch),improvement=100*(s-b)/s;
        const bool recommend=wins==3&&improvement>=15;
        // Recheck all selected input identities; the result is not an atomic snapshot.
        Require(ReadRef(registry,{selector,digest})==raw&&ReadRef(registry,measurement)==receiptRaw,"profile_input_changed");
        for(const auto& ref:anchors)(void)ReadRef(project,ref);
        Require(Read(project,cache.path,FileCap)==cacheRaw&&Read(registry,tool.path,ToolCap)==toolBytes,"profile_input_changed");
        return {{"format","project-workflow-profile-result-v1"},{"status","profile_observed"},{"exitCode",0},
            {"project",name},{"workspace",projectKey},{"selectionBlake3",digest},{"configuration",cfg},
            {"anchors",expected},{"buildCache",RefJson(cache)},{"generator",generator},{"buildTesting",testing=="ON"},
            {"tool",RefJson(tool)},{"measurement",RefJson(measurement)},{"pairedComparisons",pairs.size()},
            {"serialRequests",3*anchors.size()},{"batchRequests",3},{"batchWins",wins},{"medianSerialMs",s},{"medianBatchMs",b},
            {"medianSerialNativeMs",Median(serialNative)},{"medianBatchNativeMs",Median(batchNative)},
            {"medianSerialVisibleCodeUnits",Median(serialBytes)},{"medianBatchVisibleCodeUnits",Median(batchBytes)},
            {"improvementPercent",improvement},{"recommendation",recommend?"coalesce_selected_read_only_inspections":"retain_direct_inspection"},
            {"minimumImprovementPercent",15},{"requiredWins",3},{"fallback","direct_read_only_inspection"},
            {"measurementClaimsAuthenticated",false},{"freshMeasurementExecuted",false},{"wireBytesMeasured",false},
            {"buildTreeQualified",false},{"productionPolicyChanged",false},{"workspaceChanged",false},
            {"executionAuthorized",false},{"approvalAuthority",false},{"requiresFullQualification",true}};
    }
}
