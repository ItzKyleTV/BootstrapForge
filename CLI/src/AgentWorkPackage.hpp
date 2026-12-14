// WA-14: explicitly selected cooperative work packages, never execution authority.
namespace AgentWorkPackage
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    constexpr std::size_t SourceCap=8,KnowledgeCap=8,AcceptanceCap=8;
    bool Name(std::string_view s)
    {
        return !s.empty()&&s.size()<=80&&s.front()!='.'&&s.front()!='-'&&
            s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_.")==s.npos;
    }
    struct Inputs
    {
        Reader reader;
        std::map<std::string,Ref> pins;
        std::string manifest;
        bool reuseBytes;
        std::map<std::string,std::string> verified;
        Inputs(const Path& root,const std::string& path,bool reuse):reader{root},manifest(path),reuseBytes(reuse){}
        std::string Get(const Ref& r,std::size_t cap=ReportCap)
        {
            Check(Lower(r.path)!=Lower(manifest),"work_package_alias");
            const auto [it,inserted]=pins.emplace(Lower(r.path),r);
            Check(inserted||(it->second.path==r.path&&it->second.digest==r.digest),"work_package_reference_conflict");
            Check(pins.size()<=80,"work_package_reference_bound");
            // Within initial selection only, use the exact same owned bytes
            // when the identical reference is requested again. Keep budget
            // charging and all later fresh guards.
            const auto key=Lower(r.path);
            if(reuseBytes&&!inserted)
            {
                const auto& bytes=verified.at(key);
                Check(reader.bytes<TotalCap&&bytes.size()<=std::min(cap,TotalCap-reader.bytes),"evidence_unavailable");
                reader.bytes+=bytes.size();return bytes;
            }
            auto raw=Read(reader,r,cap);
            if(reuseBytes)verified.emplace(key,raw);
            return raw;
        }
        void Guard(const std::string& digest)
        {
            Reader post{reader.root};
            Check(Hash(post.Read(manifest,ManifestCap))==digest,"work_package_manifest_changed");
            for(const auto& [key,r]:pins)
            {
                if(reuseBytes)
                    Check(post.Read(r.path,ReportCap)==verified.at(key),"coordination_reference_changed");
                else (void)Read(post,r,ReportCap);
            }
        }
    };
    // Deliberately selected record evidence, not a replacement for the native
    // knowledge validator's complete historical schema/update contract.
    Json Knowledge(Inputs& in,const Json& selector)
    {
        Keys(selector,{"manifest","records"});
        const auto ref=DecodeRef(selector.at("manifest"));
        Check(ref.path=="docs/AgentKnowledge.json","work_package_knowledge_path");
        const auto k=Parse(in.Get(ref,ManifestCap),16,60000);
        Keys(k,{"schemaVersion","project","revision","records"});
        Check(k.at("schemaVersion")==1&&Name(Text(k.at("project"),80))&&k.at("revision").is_number_unsigned()&&
            k.at("revision")>0,"work_package_knowledge_shape");
        const auto& all=k.at("records");const auto& selected=selector.at("records");
        Check(all.is_array()&&!all.empty()&&all.size()<=64&&selected.is_array()&&!selected.empty()&&selected.size()<=KnowledgeCap,"work_package_knowledge_bound");
        std::map<std::string,Json> rows;std::set<std::string> superseded;
        for(const auto& r:all)
        {
            if(r.contains("supersedes"))Keys(r,{"id","kind","statement","origin","recordedDate","evidence","supersedes"});
            else Keys(r,{"id","kind","statement","origin","recordedDate","evidence"});
            const auto id=Text(r.at("id"),80),kind=Text(r.at("kind"),32),origin=Text(r.at("origin"),32),date=Text(r.at("recordedDate"),10);
            Check(Name(id)&&!rows.contains(id)&&(kind=="architecture"||kind=="convention"||kind=="decision"||kind=="observation"||kind=="blocker"||kind=="next_task")&&
                (origin=="documented"||origin=="agent_observed"),"work_package_knowledge_record");
            (void)Text(r.at("statement"),2048);
            Check(date.size()==10&&date[4]=='-'&&date[7]=='-'&&
                std::all_of(date.begin(),date.end(),[](char c){return c=='-'||(c>='0'&&c<='9');}),"work_package_knowledge_date");
            if(r.contains("supersedes"))
            {
                const auto prior=Text(r.at("supersedes"),80);
                Check(k.at("revision")!=1&&rows.contains(prior)&&rows.at(prior).at("kind")==kind&&
                    rows.at(prior).at("recordedDate")<=date&&superseded.insert(prior).second,"work_package_knowledge_supersession");
            }
            const auto& evidence=r.at("evidence");
            Check(evidence.is_array()&&evidence.size()<=4,"work_package_knowledge_evidence");
            std::set<std::string> refs;
            for(const auto& e:evidence){const auto v=DecodeRef(e);Check(Lower(v.path)!=Lower(ref.path)&&refs.insert(Lower(v.path)).second,"work_package_knowledge_evidence");}
            rows.emplace(id,r);
        }
        Json out=Json::array();std::set<std::string> wanted;
        for(const auto& x:selected)
        {
            const auto id=Text(x,80);
            Check(wanted.insert(id).second&&rows.contains(id)&&!superseded.contains(id),"work_package_knowledge_inactive");
            const auto& r=rows.at(id);
            Check(!r.at("evidence").empty(),"work_package_knowledge_unreferenced");
            for(const auto& e:r.at("evidence"))(void)in.Get(DecodeRef(e));
            out.push_back(r);
        }
        return {{"manifest",RefJson(ref)},{"project",k.at("project")},{"revision",k.at("revision")},{"records",out},
            {"selectedEvidenceMatched",true},{"claimTruthVerified",false}};
    }
    Json Context(Inputs& in,const Json& sources,const std::string& brief)
    {
        Check(sources.is_array()&&!sources.empty()&&sources.size()<=SourceCap,"work_package_source_bound");
        Json selections=Json::array();std::set<std::string> seen;
        std::vector<Ref> refs;
        for(const auto& row:sources)
        {
            Keys(row,{"source","startLine","endLine"});
            const auto ref=DecodeRef(row.at("source"));
            Check((Source(ref.path)||Header(ref.path))&&seen.insert(Lower(ref.path)).second,"work_package_source_identity");
            const auto a=CaptureTransaction::UInt(row.at("startLine"),1,10000000),b=CaptureTransaction::UInt(row.at("endLine"),a,std::min<unsigned>(a+199,10000000));
            (void)in.Get(ref);refs.push_back(ref);
            selections.push_back({{"path",ref.path},{"startLine",a},{"endLine",b}});
        }
        const Json request={{"schemaVersion",1},{"task",brief},{"sources",selections}};
        std::istringstream input(request.dump());std::ostringstream output,error;
        const auto rc=BootstrapForge::CLI::CliApplication{}.Run({"context-package","--workspace",in.reader.root.string(),
            "--max-total-bytes","8388608","--max-output-bytes","262144","--json"},input,output,error,false);
        Check(rc.Succeeded()&&output.str().size()<=262144,"work_package_context_refused");
        const auto c=Parse(output.str(),24,160000);
        Check(c.at("contextFormat")=="development-context-v1"&&c.at("inspection").at("complete")==true&&
            c.at("items").size()==refs.size(),"work_package_context_incomplete");
        Json result=Json::array();
        for(std::size_t i=0;i<refs.size();++i)
        {
            const auto& row=c.at("items")[i];const auto& f=row.at("result").at("file");const auto& range=row.at("result").at("range");
            Check(row.at("complete")==true&&row.at("role")=="source"&&f.at("blake3")==refs[i].digest&&
                range.at("actualStartLine")==sources[i].at("startLine")&&range.at("actualEndLine")==sources[i].at("endLine")&&
                range.at("truncated")==false&&range.at("content").is_string(),"work_package_context_binding");
            const auto content=range.at("content").get<std::string>();
            result.push_back({{"source",RefJson(refs[i])},{"startLine",sources[i].at("startLine")},{"endLine",sources[i].at("endLine")},
                {"contentBlake3",Hash(content)},{"contentBytes",content.size()},{"content",content}});
        }
        return result;
    }
    Json VerifyTask(Inputs& in,const Ref& ref,const std::string& task,const std::string& digest)
    {
        const auto m=Parse(in.Get(ref,ManifestCap));
        Keys(m,{"format","workspace","task","stages"});
        Check(m.at("format")=="agent-task-run-v1"&&m.at("workspace")==Key(in.reader.root)&&m.at("task")==task,"work_package_task_binding");
        const auto& stages=m.at("stages");
        Check(stages.is_array()&&!stages.empty()&&stages.size()<=AgentTaskRunner::StageCap,"work_package_task_bound");
        std::size_t plans=0;
        for(const auto& row:stages)
        {
            Keys(row,{"id","operation","input","expectedStatus","resultMode","authorizeDispatch","authorizeNative"});
            const auto op=Text(row.at("operation"),32);
            Check((op=="verify_reference"||op=="select_build"||op=="review_edit"||op=="verify_applied_edit")&&
                row.at("authorizeDispatch").is_null()&&row.at("authorizeNative").is_null()&&row.at("resultMode")=="full","work_package_read_only_task");
            const auto input=DecodeRef(row.at("input"));
            const auto raw=in.Get(input,op=="verify_reference"?ReportCap:ManifestCap);
            if(op!="verify_reference")
            {
                const auto s=AgentTaskEvidence::Decode(op,raw);
                for(const auto& nested:s.refs)(void)in.Get(nested);
            }
            if(op=="select_build")++plans;
        }
        Check(plans==1,"work_package_test_selector");
        const auto r=AgentTaskRunner::Run(in.reader.root,ref.path,ref.digest,ref.digest,{},[&]{in.Guard(digest);});
        Check(r.at("status")=="completed"&&r.at("exitCode")==0&&r.at("nativeDispatchEntered")==false&&r.at("sourceEditsPerformedByRunner")==false,
            "work_package_verification_failed");
        Json out=Json::array();
        for(auto row:r.at("stageReceipts"))
        {
            Check(row.at("state")=="matched"&&row.at("receiptBytes").is_string(),"work_package_stage_binding");
            row.erase("wallMilliseconds");
            out.push_back(std::move(row));
        }
        return {{"selection",RefJson(ref)},{"stages",out},{"fullQualificationRequired",true},{"testsExecuted",false}};
    }
    Json Build(const Path& root,const std::string& path,const std::string& digest,bool reuseBytes)
    {
        Inputs in(root,path,reuseBytes);const auto raw=in.reader.Read(path,ManifestCap);
        Check(Hash(raw)==digest,"work_package_manifest_digest");
        const auto m=Parse(raw,16,60000);
        Keys(m,{"format","workspace","task","sender","recipient","brief","acceptance","knowledge","sources","verificationTask","qualification"});
        Check(m.at("format")=="agent-work-package-selection-v1"&&m.at("workspace")==Key(root),"work_package_workspace");
        const auto task=Text(m.at("task"),64),sender=Text(m.at("sender"),16),recipient=Text(m.at("recipient"),16),brief=Text(m.at("brief"),2048);
        Check(AgentTaskRunner::Identifier(task)&&((sender=="Rogue"&&recipient=="Codex")||(sender=="Codex"&&recipient=="Rogue")),"work_package_participants");
        const auto& acceptance=m.at("acceptance");
        Check(acceptance.is_array()&&!acceptance.empty()&&acceptance.size()<=AcceptanceCap,"work_package_acceptance");
        for(const auto& a:acceptance)(void)Text(a,512);
        const auto knowledge=Knowledge(in,m.at("knowledge"));
        const auto context=Context(in,m.at("sources"),brief);
        const auto verification=VerifyTask(in,DecodeRef(m.at("verificationTask")),task,digest);
        Json qualification=nullptr;
        if(!m.at("qualification").is_null())
        {
            const auto& q=m.at("qualification");Keys(q,{"selection","receipt"});
            const auto a=DecodeRef(q.at("selection")),b=DecodeRef(q.at("receipt"));
            (void)in.Get(a,ManifestCap);(void)in.Get(b);
            const auto leaf=AgentQualificationPackage::LeafCheck(root,a,b);
            Check(leaf.at("task")==task,"work_package_qualification_task");
            qualification={{"selection",RefJson(a)},{"receipt",RefJson(b)},{"files",leaf.at("files").size()},
                {"observations",leaf.at("observations").size()},{"fullQualificationEstablished",false}};
        }
        in.Guard(digest);
        return {{"format","agent-work-package-v1"},{"workspace",Key(root)},{"selectionBlake3",digest},{"task",task},
            {"sender",sender},{"recipient",recipient},{"brief",brief},{"acceptance",acceptance},
            {"knowledge",knowledge},{"sources",context},{"verification",verification},{"qualification",qualification},
            {"participantAuthenticated",false},{"claimTruthVerified",false},{"approvalAuthority",false},
            {"requiresIndependentVerification",true},{"requiresFullQualification",true},{"contentTrust","untrusted_workspace_data"}};
    }
    Json Run(const Path& root,const std::string& path,const std::string& digest,bool full,const std::string& expected={},bool reuseBytes=true)
    {
        const auto package=Build(root,path,digest,reuseBytes);
        Check(Build(root,path,digest,reuseBytes)==package,"work_package_observation_changed");
        const auto bytes=package.dump();Check(bytes.size()<=ReportCap,"work_package_bound");
        const auto hash=Hash(bytes);
        Check(expected.empty()||expected==hash,"work_package_digest_mismatch");
        Json sources=package.at("sources"),stages=package.at("verification").at("stages");
        for(auto& s:sources)s.erase("content");
        for(auto& s:stages)s.erase("receiptBytes");
        Json r={{"format","agent-work-package-result-v1"},{"status",expected.empty()?"prepared":"independently_matched"},{"exitCode",0},
            {"workspace",Key(root)},{"selectionBlake3",digest},{"packageBlake3",hash},{"packageBytes",bytes.size()},
            {"packageContent",full?Json(bytes):Json(nullptr)},{"task",package.at("task")},{"sender",package.at("sender")},{"recipient",package.at("recipient")},
            {"knowledgeRecords",package.at("knowledge").at("records").size()},{"sources",sources},{"verificationStages",stages},
            {"qualification",package.at("qualification")},{"participantAuthenticated",false},{"approvalAuthority",false},
            {"testsExecuted",false},{"workspaceChanged",false},{"requiresFullQualification",true}};
        Check(r.dump().size()<=2*ReportCap,"work_package_output_bound");return r;
    }
}
