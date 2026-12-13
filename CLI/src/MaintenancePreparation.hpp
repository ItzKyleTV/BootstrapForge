// WA20a: one guarded maintenance review for a shared managed fragment.
// Both selected configurations must independently agree before native review.
namespace MaintenancePreparation
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full,bool mixed=false)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"maintenance_manifest_digest");
        const auto m=Parse(raw,16,40000);
        if(mixed)Keys(m,{"format","workspace","release","debug","headers","releasePreserved","debugPreserved"});
        else Keys(m,{"format","workspace","release","debug","headers"});
        Check(m.at("format")==(mixed?"mixed-maintenance-selection-v1":"maintenance-preparation-v1")&&m.at("workspace")==Key(root),"maintenance_scope");
        const auto release=DecodeRef(m.at("release")),debug=DecodeRef(m.at("debug"));
        std::set<std::string> names{Lower(manifest)};
        Check(names.insert(Lower(release.path)).second&&names.insert(Lower(debug.path)).second,"maintenance_alias");
        const auto rb=Read(reader,release,ManifestCap),db=Read(reader,debug,ManifestCap);
        const auto rm=Parse(rb),dm=Parse(db);
        Check(rm.at("configuration")=="Release"&&dm.at("configuration")=="Debug","maintenance_configuration");
        for(const auto k:{"format","target","sourceDirectory","sourceRoot","fragment","buildDirectory"})
            Check(rm.at(k)==dm.at(k),"maintenance_scope_mismatch");
        Check(rm.at("targetReply")!=dm.at("targetReply"),"maintenance_configuration");
        const auto fragment=DecodeRef(rm.at("fragment"));
        Check(names.insert(Lower(fragment.path)).second,"maintenance_alias");
        const auto build=Text(rm.at("buildDirectory"),512);
        const auto& headers=m.at("headers");
        Check(headers.is_array()&&headers.size()<=16,"maintenance_header_bound");
        std::vector<Ref> pinned;Json headerRows=Json::array();
        std::size_t headerBytes=0;
        for(const auto& v:headers)
        {
            const auto ref=DecodeRef(v);
            Check(Header(ref.path)&&names.insert(Lower(ref.path)).second,"maintenance_header_identity");
            const auto bytes=Read(reader,ref,ReportCap);
            headerBytes+=bytes.size();Check(headerBytes<=4*ReportCap,"maintenance_header_bound");
            const bool generated=Lower(ref.path).starts_with(Lower(build)+"/");
            headerRows.push_back({{"reference",RefJson(ref)},{"bytes",bytes.size()},{"underSelectedBuild",generated}});
            pinned.push_back(ref);
        }
        const Json* rp=mixed?&m.at("releasePreserved"):nullptr;
        const Json* dp=mixed?&m.at("debugPreserved"):nullptr;
        if(mixed)Check(rp->is_array()&&dp->is_array()&&(!rp->empty()||!dp->empty()),"mixed_membership_bound");
        const auto r=ManagedCMake::Run(root,release.path,release.digest,rp),d=ManagedCMake::Run(root,debug.path,debug.digest,dp);
        for(const auto k:{"status","workspace","target","fragment","originalBlake3","sourceRoot","sourceBlake3","added","removed","retained","preview"})
            Check(r.at(k)==d.at(k),"maintenance_configuration_disagreement");
        const auto status=r.at("status");
        Check(status=="unchanged"||status=="proposal_ready","maintenance_status");
        Json proposal=nullptr,fReview=nullptr,cReview=nullptr,plan=nullptr;
        if(status=="proposal_ready")
        {
            const auto& p=r.at("preview");const auto bytes=p.at("proposalBytes").get<std::string>();
            const auto proposed=p.at("proposedContent").get<std::string>();
            const auto original=Read(reader,fragment,ReportCap);
            Check(p.at("proposalBlake3")==Hash(bytes)&&p.at("proposedBlake3")==Hash(proposed)&&
                p.at("originalBlake3")==Hash(original),"maintenance_proposal_binding");
            const auto fb=AgentEditPreparation::Review(root,bytes,false),cb=AgentEditPreparation::Review(root,bytes,true);
            const auto f=Parse(fb,24,160000),c=Parse(cb,24,160000);
            const auto delegated=BootstrapForge::CLI::ParseDelegatedEditReview(cb);
            Check(delegated.Status==BootstrapForge::CLI::DelegatedEditReviewStatus::Ready&&
                delegated.Review.OrderedTargets.size()==1&&f.at("operations").size()==1&&c.at("operations").size()==1&&
                f.at("plan").at("fingerprint")==delegated.Review.PlanBlake3,"maintenance_review");
            const auto& id=delegated.Review.OrderedTargets.front();
            Check(id.Path==fragment.path&&id.OriginalBlake3==fragment.digest&&id.ProposedBlake3==Hash(proposed),"maintenance_review_target");
            auto nf=f,nc=c;nf["plan"]["summaryOnly"]=true;
            auto& a=nf["operations"][0];auto& b=nc["operations"][0];
            for(const auto key:{"existingContent","proposedContent"})
            {
                const auto& expected=std::string_view(key)=="existingContent"?original:proposed;
                const auto& x=a.at(key);const auto& y=b.at(key);
                Check(x.at("value")==expected&&x.at("availability")=="available"&&x.at("blake3")==Hash(expected)&&
                    x.at("sizeBytes")==expected.size()&&y.at("availability")=="available"&&y.at("blake3")==Hash(expected)&&
                    y.at("sizeBytes")==expected.size()&&y.at("payloadOmitted")==true&&!y.contains("value"),"maintenance_review_content");
                a[key]=b[key]={{"availability","available"},{"sizeBytes",expected.size()},{"blake3",Hash(expected)}};
            }
            Check(AdaptiveAgent::Equal(nf,nc),"maintenance_review_disagreement");
            const auto transport=[&](const std::string& v){return Json{{"blake3",Hash(v)},{"bytes",v.size()},{"content",full?Json(v):Json(nullptr)}};};
            proposal=transport(bytes);fReview=transport(fb);cReview=transport(cb);plan=delegated.Review.PlanBlake3;
        }
        Reader post{root};
        Check(post.Read(manifest,ManifestCap)==raw&&Read(post,release,ManifestCap)==rb&&Read(post,debug,ManifestCap)==db,"maintenance_selector_changed");
        for(const auto& ref:pinned)(void)Read(post,ref,ReportCap);
        Check(ManagedCMake::Run(root,release.path,release.digest,rp)==r&&ManagedCMake::Run(root,debug.path,debug.digest,dp)==d,"maintenance_endpoint_changed");
        Json result={{"format","maintenance-preparation-result-v1"},{"status",status=="unchanged"?"unchanged":"ready_for_native_approval"},
            {"exitCode",0},{"workspace",Key(root)},{"manifestBlake3",digest},{"target",r.at("target")},{"fragment",RefJson(fragment)},
            {"configurations",Json::array({"Release","Debug"})},{"release",{{"selection",RefJson(release)},{"reconciliationBlake3",Hash(r.dump())}}},
            {"debug",{{"selection",RefJson(debug)},{"reconciliationBlake3",Hash(d.dump())}}},
            {"added",r.at("added")},{"removed",r.at("removed")},{"retained",r.at("retained")},{"sourceBlake3",r.at("sourceBlake3")},
            {"headers",headerRows},{"planBlake3",plan},{"proposal",proposal},{"fullReview",fReview},{"compactReview",cReview},
            {"freshEndpointChecks",2},{"nativeApprovalRequired",!proposal.is_null()},{"approvalAuthority",false},
            {"workspaceChanged",false},{"configurationExecuted",false},{"requiresFullQualification",true}};
        if(mixed)
        {
            result["format"]="mixed-maintenance-result-v1";
            result["releasePreserved"]=*rp;result["debugPreserved"]=*dp;
            result["generatedOwnershipInferred"]=false;
            result["ordinaryManagedExecutionSupported"]=false;
        }
        Check(result.dump().size()<=2*ReportCap,"maintenance_output_bound");return result;
    }
}
