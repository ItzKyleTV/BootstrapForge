// WA19b: bounded retained context catalog. Each selected index is independently
// regenerated through its native selector, never authorized by prior metadata.
namespace ContextCatalog
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    constexpr std::size_t ContextCap=4, WireCap=128*1024, DeltaCap=4*ReportCap;
    using Rows=std::map<std::string,Json>;
    std::string Id(const Json& v)
    {
        const auto id=Text(v,64);
        Check(id==Lower(id)&&id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-")==id.npos,"context_catalog_id");
        return id;
    }
    std::string ContextKey(const Json& c)
    {
        Keys(c,{"inventory","inventoryBlake3","target","configuration","compilerPathDeclaration","compilerVersionDeclaration","project","projectBlake3"});
        const auto target=Text(c.at("target"),128),config=Text(c.at("configuration"),16);
        Check(target.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==target.npos&&
            (config=="Release"||config=="Debug"),"context_catalog_context");
        for(const auto k:{"inventory","project"})Check(SafePath(Text(c.at(k),512)),"context_catalog_context");
        for(const auto k:{"inventoryBlake3","projectBlake3"})Check(Hex(Text(c.at(k),64)),"context_catalog_context");
        (void)Text(c.at("compilerPathDeclaration"),1024);(void)Text(c.at("compilerVersionDeclaration"),64);
        return Lower(target)+"|"+config;
    }
    void ValidateRow(const Json& r)
    {
        Keys(r,{"id","selection","index","context","indexBytes","files","candidateCount"});
        (void)Id(r.at("id"));(void)DecodeRef(r.at("selection"));(void)DecodeRef(r.at("index"));(void)ContextKey(r.at("context"));
        (void)CaptureTransaction::UInt(r.at("indexBytes"),1,ReportCap);
        (void)CaptureTransaction::UInt(r.at("files"),1,PersistentSourceIndex::FileCap);
        (void)CaptureTransaction::UInt(r.at("candidateCount"),0,PersistentSourceIndex::CandidateCap);
    }
    Rows Prior(const Path& root,const std::string& raw)
    {
        const auto p=Parse(raw,16,40000);
        Keys(p,{"format","workspace","scanner","contexts","coverageVerified","approvalAuthority"});
        Check(p.dump()==raw&&p.at("format")=="context-catalog-v1"&&p.at("workspace")==Key(root)&&
            p.at("scanner")==std::string(PersistentSourceIndex::Scanner)&&p.at("coverageVerified")==false&&p.at("approvalAuthority")==false&&
            p.at("contexts").is_array()&&!p.at("contexts").empty()&&p.at("contexts").size()<=ContextCap,"context_catalog_prior");
        Rows rows;std::set<std::string> keys,paths;
        for(const auto& row:p.at("contexts"))
        {
            ValidateRow(row);
            Check(rows.emplace(Id(row.at("id")),row).second&&keys.insert(ContextKey(row.at("context"))).second&&
                paths.insert(Lower(DecodeRef(row.at("selection")).path)).second&&paths.insert(Lower(DecodeRef(row.at("index")).path)).second,"context_catalog_prior_alias");
        }
        return rows;
    }
    struct Entry{std::string id;Ref selection,index;};
    struct Observed{Json row;std::string content;};
    Observed Observe(const Path& root,const Entry& e,Reader& reader)
    {
        const auto content=Read(reader,e.index,ReportCap);
        const auto r=PersistentSourceIndex::Run(root,e.selection.path,e.selection.digest,true);
        Check(r.at("status")=="indexed"&&r.at("indexBlake3")==e.index.digest&&r.at("indexContent")==content&&
            r.at("indexBytes")==content.size(),"context_catalog_index_mismatch");
        const auto j=Parse(content,24,400000);
        Json row={{"id",e.id},{"selection",RefJson(e.selection)},{"index",RefJson(e.index)},{"context",j.at("context")},
            {"indexBytes",content.size()},{"files",r.at("files")},{"candidateCount",r.at("candidateCount")}};
        ValidateRow(row);return {row,content};
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"context_catalog_manifest_digest");
        const auto m=Parse(raw,12,20000);
        Keys(m,{"format","workspace","prior","contexts","evict","known"});
        Check(m.at("format")=="context-catalog-selection-v1"&&m.at("workspace")==Key(root),"context_catalog_workspace");
        Rows old;Json prior=nullptr;std::string priorRaw;
        std::set<std::string> reserved{Lower(manifest)};
        if(!m.at("prior").is_null())
        {
            const auto ref=DecodeRef(m.at("prior"));
            Check(reserved.insert(Lower(ref.path)).second,"context_catalog_alias");
            priorRaw=Read(reader,ref,WireCap);old=Prior(root,priorRaw);prior=RefJson(ref);
        }
        const auto& selected=m.at("contexts");const auto& evict=m.at("evict");const auto& known=m.at("known");
        Check(selected.is_array()&&!selected.empty()&&selected.size()<=ContextCap&&evict.is_array()&&evict.size()<=ContextCap&&
            known.is_array()&&known.size()<=ContextCap,"context_catalog_bound");
        std::set<std::string> ids,evicted;std::map<std::string,std::string> knowledge;
        std::vector<Entry> entries;
        for(const auto& item:selected)
        {
            Keys(item,{"id","selection","index"});Entry e{Id(item.at("id")),DecodeRef(item.at("selection")),DecodeRef(item.at("index"))};
            Check(ids.insert(e.id).second&&reserved.insert(Lower(e.selection.path)).second&&reserved.insert(Lower(e.index.path)).second,"context_catalog_alias");
            entries.push_back(std::move(e));
        }
        for(const auto& value:evict)
        {
            const auto id=Id(value);Check(old.contains(id)&&!ids.contains(id)&&evicted.insert(id).second,"context_catalog_eviction");
        }
        for(const auto& [id,row]:old)Check(ids.contains(id)||evicted.contains(id),"context_catalog_eviction_required");
        for(const auto& item:known)
        {
            Keys(item,{"id","blake3"});const auto id=Id(item.at("id")),hash=Text(item.at("blake3"),64);
            Check(ids.contains(id)&&Hex(hash)&&knowledge.emplace(id,hash).second,"context_catalog_known");
        }
        std::sort(entries.begin(),entries.end(),[](const Entry& a,const Entry& b){return a.id<b.id;});
        Rows current;std::set<std::string> contexts;Json rows=Json::array(),changes=Json::array(),payloads=Json::array();
        std::size_t unchanged=0,added=0,replaced=0,omitted=0,contentBytes=0,knownBytes=0;
        std::vector<Observed> observed;
        for(const auto& e:entries)
        {
            auto o=Observe(root,e,reader);
            Check(contexts.insert(ContextKey(o.row.at("context"))).second,"context_catalog_duplicate_context");
            const auto it=old.find(e.id);
            // A retained name cannot be silently repurposed to a different target/config.
            Check(it==old.end()||ContextKey(it->second.at("context"))==ContextKey(o.row.at("context")),"context_catalog_id_repurposed");
            const char* change=it==old.end()?"added":it->second==o.row?"unchanged":"replaced";
            if(it==old.end())++added;else if(it->second==o.row)++unchanged;else ++replaced;
            rows.push_back(o.row);current.emplace(e.id,o.row);
            changes.push_back({{"id",e.id},{"change",change},{"before",it==old.end()?Json(nullptr):it->second},{"after",o.row}});
            const bool match=knowledge.contains(e.id)&&knowledge.at(e.id)==e.index.digest;
            contentBytes+=o.content.size();Check(contentBytes<=DeltaCap,"context_catalog_payload_bound");
            if(match){++omitted;knownBytes+=o.content.size();}
            payloads.push_back({{"id",e.id},{"index",RefJson(e.index)},{"bytes",o.content.size()},
                {"knownMatched",match},{"content",full&&!match?Json(o.content):Json(nullptr)}});
            observed.push_back(std::move(o));
        }
        for(const auto& id:evicted)changes.push_back({{"id",id},{"change","evicted"},{"before",old.at(id)},{"after",nullptr}});
        const Json catalog={{"format","context-catalog-v1"},{"workspace",Key(root)},{"scanner",std::string(PersistentSourceIndex::Scanner)},
            {"contexts",rows},{"coverageVerified",false},{"approvalAuthority",false}};
        const auto wire=catalog.dump();Check(wire.size()<=WireCap,"context_catalog_wire_bound");
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"context_catalog_manifest_changed");
        if(!prior.is_null())Check(Read(post,DecodeRef(prior),WireCap)==priorRaw,"context_catalog_prior_changed");
        for(std::size_t i=0;i<entries.size();++i)
        {
            const auto o=Observe(root,entries[i],post);
            Check(o.row==observed[i].row&&o.content==observed[i].content,"context_catalog_endpoint_changed");
        }
        Json result={{"format","context-catalog-result-v1"},{"status","catalog_matched"},{"exitCode",0},
            {"selectionBlake3",digest},{"prior",prior},{"catalogBlake3",Hash(wire)},{"catalogBytes",wire.size()},
            {"catalogContent",full?Json(wire):Json(nullptr)},{"changes",changes},{"payloads",payloads},
            {"counts",{{"contexts",rows.size()},{"added",added},{"unchanged",unchanged},{"replaced",replaced},{"evicted",evicted.size()},{"knownMatched",omitted}}},
            {"indexBytes",contentBytes},{"knownIndexBytes",knownBytes},{"freshEndpointChecks",2},{"priorHistoryAuthenticated",false},
            {"coverageVerified",false},{"approvalAuthority",false},{"workspaceChanged",false},{"requiresFullQualification",true}};
        Check(result.dump().size()<=8*ReportCap,"context_catalog_result_bound");return result;
    }
}
