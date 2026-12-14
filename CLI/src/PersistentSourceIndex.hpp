// WA11a: persistent cooperative lexical index over exact selected capture bytes.
// Compiler edges are always freshly observed; cache reuse is not authentication.
namespace PersistentSourceIndex
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::Read;
    using ChangeCoordination::RefJson;
    constexpr std::size_t FileCap=128,PerFileCandidates=256,CandidateCap=4096,QueryCap=256;
    constexpr std::string_view Scanner="cpp-lexical-candidates-v1:" BF_PERSISTENT_SCANNER_ID;
    bool Identifier(std::string_view s)
    {
        const auto start=[](unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';};
        return !s.empty()&&s.size()<=256&&start(s.front())&&std::all_of(s.begin()+1,s.end(),[&](unsigned char c){return start(c)||(c>='0'&&c<='9');});
    }
    std::string_view LexicalBytes(std::string_view raw)
    {
        if(raw.starts_with("\xef\xbb\xbf"))raw.remove_prefix(3);
        Check(raw.find('\0')==raw.npos,"persistent_index_binary_source");return raw;
    }
    Json Context(const Json& capture)
    {
        Json out=Json::object();
        for(const auto key:{"inventory","inventoryBlake3","target","configuration","compilerPathDeclaration","compilerVersionDeclaration","project","projectBlake3"})
            out[key]=capture.at(key);
        return out;
    }
    Json Scan(std::string_view source)
    {
        const auto scan=Details::DiscoverCppSymbols(source,PerFileCandidates,{});
        Json rows=Json::array();
        for(const auto& s:scan.Candidates)
        {
            Check(Identifier(s.Name),"persistent_index_symbol_bound");
            rows.push_back({{"name",s.Name},{"kind",s.Kind},{"line",s.Line},{"byteOffset",s.ByteOffset},{"columnByte",s.ColumnByte}});
        }
        return {{"limited",scan.Limited},{"symbols",rows}};
    }
    void ValidateSymbols(const Json& row,std::string_view source)
    {
        Check(row.at("limited").is_boolean()&&row.at("symbols").is_array()&&row.at("symbols").size()<=PerFileCandidates,"persistent_index_record");
        std::size_t line=1,start=0,previous=0;bool first=true;
        for(const auto& s:row.at("symbols"))
        {
            Keys(s,{"name","kind","line","byteOffset","columnByte"});
            const auto name=Text(s.at("name"),256),kind=Text(s.at("kind"),16);
            Check(Identifier(name)&&(kind=="class"||kind=="struct"||kind=="union"||kind=="enum"||kind=="namespace"||kind=="alias"||kind=="function")&&
                s.at("byteOffset").is_number_unsigned()&&s.at("line").is_number_unsigned()&&s.at("columnByte").is_number_unsigned(),"persistent_index_symbol");
            const auto offset=s.at("byteOffset").get<std::size_t>();
            Check(offset<=source.size()&&name.size()<=source.size()-offset&&(first||offset>previous)&&source.substr(offset,name.size())==name,"persistent_index_symbol_anchor");
            while(start<offset)
            {
                const auto end=source.find_first_of("\r\n",start);
                if(end==source.npos||end>=offset)break;
                start=end+1;if(source[end]=='\r'&&start<source.size()&&source[start]=='\n')++start;
                ++line;
            }
            Check(s.at("line")==line&&s.at("columnByte")==offset-start+1,"persistent_index_symbol_location");
            previous=offset;first=false;
        }
    }
    Json ObserveCapture(const Path& root,const Ref& ref,std::map<std::string,std::string>* retained=nullptr)
    {
        Reader reader{root};const auto prior=Parse(Read(reader,ref,ReportCap),24,400000);
        Check(prior.at("format")=="msvc-capture-observation-v1"&&prior.at("workspace")==Key(root),"persistent_index_capture");
        const auto inv=Text(prior.at("inventory"),512),hash=Text(prior.at("inventoryBlake3"),64);
        Check(SafePath(inv)&&Hex(hash),"persistent_index_capture");
        const auto current=Capture(root,inv,hash,false,retained);
        Check(current==prior,"persistent_index_capture_changed");return current;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full,bool reuseBytes=true)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);Check(Hash(raw)==digest,"persistent_index_manifest_digest");
        const auto m=Parse(raw,16,40000);
        Keys(m,{"format","workspace","capture","prior","strategy","names","changedPaths"});
        Check(m.at("format")=="persistent-source-index-selection-v1"&&m.at("workspace")==Key(root),"persistent_index_workspace");
        const auto strategy=Text(m.at("strategy"),16);
        Check(strategy=="fresh"||strategy=="reuse"||strategy=="audit","persistent_index_strategy");
        Check((strategy=="fresh")==m.at("prior").is_null(),"persistent_index_prior_required");
        const auto captureRef=DecodeRef(m.at("capture"));
        Check(Lower(captureRef.path)!=Lower(manifest),"persistent_index_alias");
        std::map<std::string,std::string> retained;
        const auto captured=ObserveCapture(root,captureRef,reuseBytes?&retained:nullptr),context=Context(captured);
        const auto& inputs=captured.at("localInputBlake3");
        Check(inputs.is_object()&&!inputs.empty()&&inputs.size()<=FileCap,"persistent_index_file_bound");
        std::set<std::string> reserved{Lower(manifest),Lower(captureRef.path),Lower(Text(captured.at("inventory"),512)),Lower(Text(captured.at("project"),512))};
        for(const auto& u:captured.at("units"))reserved.insert(Lower(Text(u.at("report"),512)));
        std::map<std::string,Json> previous;bool contextMatched=false;Json priorRef=nullptr;
        if(strategy!="fresh")
        {
            const auto ref=DecodeRef(m.at("prior"));Check(reserved.insert(Lower(ref.path)).second,"persistent_index_alias");
            const auto priorRaw=Read(reader,ref,ReportCap);const auto p=Parse(priorRaw,24,400000);
            Keys(p,{"format","workspace","scanner","context","captureBlake3","files","units","symbolResolution","captureFreshnessVerified","coverageVerified","requiresFullQualification"});
            Check(p.dump()==priorRaw&&p.at("format")=="persistent-source-index-v1"&&p.at("workspace")==Key(root)&&p.at("scanner")==std::string(Scanner)&&
                Hex(Text(p.at("captureBlake3"),64))&&p.at("symbolResolution")==false&&p.at("captureFreshnessVerified")==false&&p.at("coverageVerified")==false&&p.at("requiresFullQualification")==true,
                "persistent_index_prior_binding");
            Check(p.at("files").is_array()&&p.at("files").size()<=FileCap&&p.at("units").is_array()&&p.at("units").size()<=128,"persistent_index_prior_bound");
            std::size_t count=0;
            for(const auto& row:p.at("files"))
            {
                Keys(row,{"path","blake3","bytes","limited","symbols"});
                const auto path=Text(row.at("path"),512);
                Check(SafePath(path)&&path==Lower(path)&&(Source(path)||Header(path))&&Hex(Text(row.at("blake3"),64))&&
                    row.at("bytes").is_number_unsigned()&&row.at("bytes").get<std::size_t>()<=ReportCap&&row.at("limited").is_boolean()&&
                    row.at("symbols").is_array()&&row.at("symbols").size()<=PerFileCandidates&&previous.emplace(path,row).second,"persistent_index_record");
                count+=row.at("symbols").size();Check(count<=CandidateCap,"persistent_index_candidate_bound");
            }
            contextMatched=p.at("context")==context;priorRef=RefJson(ref);
        }
        const auto& names=m.at("names");const auto& paths=m.at("changedPaths");
        Check(names.is_array()&&names.size()<=8&&paths.is_array()&&paths.size()<=16,"persistent_index_query_bound");
        std::set<std::string> wanted,changed;
        for(const auto& n:names){const auto name=Text(n,256);Check(Identifier(name)&&wanted.insert(name).second,"persistent_index_query_name");}
        for(const auto& v:paths){const auto path=Lower(Text(v,512));Check(SafePath(path)&&changed.insert(path).second,"persistent_index_query_path");}
        Json rows=Json::array(),hits=Json::array(),causes=Json::array();
        std::size_t reused=0,scanned=0,audited=0,sourceBytes=0,scanBytes=0,candidates=0,limited=0,omitted=0,nonCpp=0;
        double scanMs=0;
        for(const auto& field:inputs.items())
        {
            const auto path=field.key(),hash=Text(field.value(),64);
            Check(!reserved.contains(Lower(path)),"persistent_index_alias");
            if(!Source(path)&&!Header(path)){++nonCpp;continue;}
            // The retained bytes were hashed in Capture and compared with the
            // entire exact selected capture. Keep the original logical budget.
            std::string bytes;
            if(reuseBytes)
            {
                const auto it=retained.find(path);
                Check(it!=retained.end()&&reader.bytes<TotalCap&&it->second.size()<=std::min(ReportCap,TotalCap-reader.bytes),"persistent_index_retained_binding");
                reader.bytes+=it->second.size();bytes=std::move(it->second);retained.erase(it);
            }
            else bytes=Read(reader,{path,hash},ReportCap);
            sourceBytes+=bytes.size();Check(sourceBytes<=8*1024*1024,"persistent_index_source_budget");
            const auto lexical=LexicalBytes(bytes);
            const auto it=previous.find(path);
            const bool match=contextMatched&&it!=previous.end()&&it->second.at("blake3")==hash&&it->second.at("bytes")==bytes.size();
            Json row;
            if(match)
            {
                ValidateSymbols(it->second,lexical);
                if(strategy=="reuse"){row=it->second;++reused;}
            }
            if(row.is_null())
            {
                const auto t=std::chrono::steady_clock::now();const auto fresh=Scan(lexical);
                scanMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
                row={{"path",path},{"blake3",hash},{"bytes",bytes.size()},{"limited",fresh.at("limited")},{"symbols",fresh.at("symbols")}};
                ++scanned;scanBytes+=lexical.size();
                if(match&&strategy=="audit"){Check(row==it->second,"persistent_index_audit_mismatch");++audited;}
            }
            candidates+=row.at("symbols").size();Check(candidates<=CandidateCap,"persistent_index_candidate_bound");
            if(row.at("limited")==true)++limited;
            for(const auto& s:row.at("symbols"))
                if(wanted.contains(s.at("name").get<std::string>()))
                {
                    if(hits.size()==QueryCap)++omitted;
                    else hits.push_back({{"path",path},{"symbol",s},{"recordReused",match&&strategy=="reuse"}});
                }
            rows.push_back(std::move(row));
        }
        std::set<std::string> affected;
        for(const auto& path:changed)
        {
            std::set<std::string> owners;
            for(const auto& u:captured.at("units"))
            {
                const auto& inc=u.at("localIncludes");
                if(u.at("source")==path||std::find(inc.begin(),inc.end(),Json(path))!=inc.end())owners.insert(u.at("source").get<std::string>());
            }
            affected.insert(owners.begin(),owners.end());causes.push_back({{"path",path},{"observedConsumers",owners}});
        }
        const Json index={{"format","persistent-source-index-v1"},{"workspace",Key(root)},{"scanner",std::string(Scanner)},{"context",context},
            {"captureBlake3",captureRef.digest},{"files",rows},{"units",captured.at("units")},{"symbolResolution",false},
            {"captureFreshnessVerified",false},{"coverageVerified",false},{"requiresFullQualification",true}};
        const auto wire=index.dump();Check(wire.size()<=ReportCap,"persistent_index_wire_bound");
        Check(retained.empty(),"persistent_index_retained_binding");
        // Re-observe all capture inputs, including non-C++ inputs, reports and project.
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"persistent_index_manifest_changed");
        if(!priorRef.is_null())(void)Read(post,DecodeRef(priorRef),ReportCap);
        Check(ObserveCapture(root,captureRef)==captured,"persistent_index_capture_changed");
        Json result={{"format","persistent-source-index-result-v1"},{"status","indexed"},{"exitCode",0},{"workspace",Key(root)},
            {"manifestBlake3",digest},{"capture",RefJson(captureRef)},{"prior",priorRef},{"strategy",strategy},{"contextMatched",contextMatched},
            {"indexBlake3",Hash(wire)},{"indexBytes",wire.size()},{"indexContent",full?Json(wire):Json(nullptr)},
            {"files",rows.size()},{"nonCppInputs",nonCpp},{"reusedFiles",reused},{"scannedFiles",scanned},{"auditedFiles",audited},
            {"sourceBytes",sourceBytes},{"lexicallyScannedBytes",scanBytes},{"lexicalScanMilliseconds",scanMs},{"candidateCount",candidates},
            {"limitedFiles",limited},{"hits",hits},{"omittedHits",omitted},{"changedPaths",causes},{"observedAffectedSources",affected},
            {"reusedCandidatesAuthenticated",false},{"allSelectedRowsFreshlyScanned",scanned==rows.size()},
            {"symbolResolution",false},{"captureFreshnessVerified",false},{"coverageVerified",false},{"requiresFullQualification",true},
            {"approvalAuthority",false},{"workspaceChanged",false}};
        Check(result.dump().size()<=2*ReportCap,"persistent_index_output_bound");return result;
    }
}
