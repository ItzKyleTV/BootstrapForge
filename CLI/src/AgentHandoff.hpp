// WA-24a: cooperative immutable handoff records. Data only; never dispatch.
namespace AgentHandoff
{
    using RecoveryCheckpoint::Ref;
    constexpr std::string_view Directory="out/agent-mailbox";
    constexpr std::size_t PayloadCap=16*1024;
    constexpr std::string_view Stages[]={"request","ack","result","review"};
    std::string RecordPath(const std::string& id,std::size_t i)
    {return std::string(Directory)+"/"+id+"-"+std::string(Stages[i])+".json";}
    struct Message
    {
        std::string id,stage,sender,recipient,previous,payloadHash;
        std::size_t payloadBytes=0;
    };
    Message Decode(const Path& root,const std::string& raw)
    {
        const auto j=ParseWire(raw);
        Keys(j,{"format","workspace","taskId","stage","sender","recipient","previousBlake3","payload","payloadBlake3"});
        Require(j.at("format")=="agent-handoff-message-v1"&&
            j.at("workspace")==RecoveryCheckpoint::WorkspaceKey(root),"handoff_scope");
        Message m;m.id=Text(j,"taskId",64);m.stage=Text(j,"stage",16);
        m.sender=Text(j,"sender",16);m.recipient=Text(j,"recipient",16);
        Require(Hex(m.id)&&std::find(std::begin(Stages),std::end(Stages),m.stage)!=std::end(Stages)&&
            ((m.sender=="Rogue"&&m.recipient=="Codex")||(m.sender=="Codex"&&m.recipient=="Rogue")),"handoff_identity");
        if(m.stage=="request")Require(j.at("previousBlake3").is_null(),"handoff_previous");
        else{m.previous=Text(j,"previousBlake3",64);Require(Hex(m.previous),"handoff_previous");}
        const auto payload=j.at("payload").get<std::string>();m.payloadHash=Text(j,"payloadBlake3",64);
        Require(!payload.empty()&&payload.size()<=PayloadCap&&ValidUtf8(payload)&&Hex(m.payloadHash)&&
            Digest(payload)==m.payloadHash,"handoff_payload");
        m.payloadBytes=payload.size();return m;
    }
    void Link(const Message& m,const std::string& id,std::size_t i,const std::string& previous,
        const std::string& requester,const std::string& receiver)
    {
        const bool reverse=i==1||i==2;
        Require(m.id==id&&m.stage==Stages[i]&&m.previous==previous&&
            m.sender==(reverse?receiver:requester)&&m.recipient==(reverse?requester:receiver),"handoff_chain");
    }
    struct Chain
    {
        std::vector<Ref> refs;
        std::string requester,receiver;
        Json rows=Json::array();
    };
    Chain ReadChain(const Path& root,const std::string& id,const std::string& request)
    {
        Require(Hex(id)&&Hex(request),"handoff_identity");
        Chain chain;bool gap=false;std::string previous;
        for(std::size_t i=0;i<std::size(Stages);++i)
        {
            const auto path=RecordPath(id,i);
            Require(RecoveryCheckpoint::Missing(root/Path(path+".pending")),"handoff_pending_or_unavailable");
            if(RecoveryCheckpoint::Missing(root/Path(path))){gap=true;continue;}
            Require(!gap,"handoff_chain_gap");
            const auto raw=Read(root,path,WireCap),hash=Digest(raw);const auto m=Decode(root,raw);
            if(i==0){Require(hash==request,"handoff_request_digest");chain.requester=m.sender;chain.receiver=m.recipient;}
            Link(m,id,i,previous,chain.requester,chain.receiver);
            chain.refs.push_back({path,hash});previous=hash;
            chain.rows.push_back({{"stage",m.stage},{"sender",m.sender},{"recipient",m.recipient},
                {"path",path},{"blake3",hash},{"payloadBlake3",m.payloadHash},{"payloadBytes",m.payloadBytes}});
        }
        return chain;
    }
    Json Report(const std::string& id,const std::string& request,const Chain& chain)
    {
        const auto n=chain.refs.size();
        return {{"format","agent-handoff-status-v1"},{"exitCode",0},{"status",n==0?"request_missing":
            n==4?"review_recorded":"awaiting_"+std::string(Stages[n])},{"taskId",id},{"requestBlake3",request},
            {"records",chain.rows},{"nextStage",n==4?Json(nullptr):Json(Stages[n])},
            {"agentIdentityAuthenticated",false},{"resultClaimsVerified",false},{"executionAuthorized",false},
            {"automaticDispatch",false},{"approvalAuthority",false}};
    }
    Json Inspect(const Path& root,const std::string& id,const std::string& request)
    {
        Json result;
        Require(Gen::WithPinnedInspectionWorkspace(root/Path(Directory),[&]{
            const auto first=ReadChain(root,id,request),second=ReadChain(root,id,request);
            Require(first.rows==second.rows,"handoff_chain_changed");result=Report(id,request,second);return true;
        }),"handoff_directory_unavailable");
        return result;
    }
    Json Publish(const Path& root,const std::string& input,const std::string& digest,const std::string& request)
    {
        Require(SafePath(input)&&!Lower(input).starts_with(std::string(Directory)+"/")&&Hex(digest)&&Hex(request),"handoff_input");
        const Ref selected{input,digest};const auto raw=RecoveryCheckpoint::ReadRef(root,selected);const auto m=Decode(root,raw);
        Json result;
        Require(Gen::WithPinnedInspectionWorkspace(root/Path(Directory),[&]{
            const auto chain=ReadChain(root,m.id,request);const auto i=chain.refs.size();
            Require(i<std::size(Stages)&&m.stage==Stages[i],"handoff_stage_or_replay");
            if(i==0)Require(digest==request,"handoff_request_digest");
            Link(m,m.id,i,i?chain.refs.back().hash:std::string{},i?chain.requester:m.sender,i?chain.receiver:m.recipient);
            const Ref destination{RecordPath(m.id,i),digest};auto pins=chain.refs;pins.push_back(selected);
            result={{"format","agent-handoff-publication-v1"},{"status","publication_failed"},{"exitCode",8},
                {"taskId",m.id},{"stage",m.stage},{"requestBlake3",request},{"message",RecoveryCheckpoint::RefJson(destination)},
                {"publicationStarted",false},{"messageVerified",false},{"residualArtifactPossible",false},
                {"agentIdentityAuthenticated",false},{"resultClaimsVerified",false},{"executionAuthorized",false},
                {"automaticDispatch",false},{"approvalAuthority",false}};
            try
            {
                Require(RecoveryCheckpoint::PinInputs(root,pins,0,[&]{
                    Require(ReadChain(root,m.id,request).rows==chain.rows&&
                        RecoveryCheckpoint::ReadRef(root,selected)==raw,"handoff_chain_changed");
                    result["publicationStarted"]=true;
                    RecoveryCheckpoint::Publish(root,destination,raw);
                    const auto observed=ReadChain(root,m.id,request);
                    Require(observed.refs.size()==i+1&&observed.refs.back().hash==digest&&
                        RecoveryCheckpoint::ReadRef(root,destination)==raw,"handoff_publication_uncertain");
                    result["messageVerified"]=true;result["status"]="published";result["exitCode"]=0;return true;
                }),"handoff_input_pin");
            }
            catch(const Invalid& e){result["reason"]=e.Reason;result["residualArtifactPossible"]=result.at("publicationStarted");}
            catch(...){result["reason"]="handoff_publication_uncertain";result["residualArtifactPossible"]=result.at("publicationStarted");}
            return true;
        }),"handoff_directory_unavailable");
        return result;
    }
}
