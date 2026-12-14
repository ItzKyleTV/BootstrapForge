// WA20b: explicit bounded two-configuration compiler-tested include preparation.
namespace IncludeMaintenance
{
    using ChangeCoordination::Ref;
    using ChangeCoordination::DecodeRef;
    using ChangeCoordination::RefJson;
    using ChangeCoordination::Read;
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"include_maintenance_manifest_digest");
        const auto m=Parse(raw);Keys(m,{"format","workspace","release","debug","source","symbol"});
        Check(m.at("format")=="include-maintenance-selection-v1"&&m.at("workspace")==Key(root),"include_maintenance_scope");
        const auto release=DecodeRef(m.at("release")),debug=DecodeRef(m.at("debug")),source=DecodeRef(m.at("source"));
        const auto symbol=Text(m.at("symbol"),128);
        Check(Source(source.path)&&IncludeProbe::Identifier(symbol),"include_maintenance_source");
        std::set<std::string> names{Lower(manifest)};
        for(const auto& ref:{release,debug,source})Check(names.insert(Lower(ref.path)).second,"include_maintenance_alias");
        const auto rb=Read(reader,release,ManifestCap),db=Read(reader,debug,ManifestCap),original=Read(reader,source,ReportCap);
        const auto rm=Parse(rb),dm=Parse(db);
        for(const auto k:{"format","mode","buildDirectory","index","codemodel","cmakePath","cmakeBlake3","compilerBlake3"})
            Check(rm.at(k)==dm.at(k),"include_maintenance_context");
        Check(rm.at("targetReply")!=dm.at("targetReply"),"include_maintenance_configuration");
        const auto declare=[&](const Json& plan){
            const auto ref=DecodeRef(plan.at("inventory"));
            return Capture(root,ref.path,ref.digest,true);
        };
        const auto rc=declare(rm),dc=declare(dm);
        Check(rc.at("configuration")=="Release"&&dc.at("configuration")=="Debug"&&
            rc.at("target")==dc.at("target")&&rc.at("project")==dc.at("project")&&
            rc.at("compilerPathDeclaration")==dc.at("compilerPathDeclaration"),"include_maintenance_configuration");
        const auto probe=[&](const Ref& ref,const Json* prior=nullptr){
            return IncludeProbe::Run(root,ref.path,ref.digest,source.path,symbol,{},true,prior);
        };
        const auto r=probe(release),d=probe(debug);
        Check(r.at("sourceBlake3")==source.digest&&d.at("sourceBlake3")==source.digest&&
            r.at("target")==rc.at("target")&&d.at("target")==dc.at("target")&&
            r.at("configuration")=="Release"&&d.at("configuration")=="Debug","include_maintenance_context");
        const bool ready=r.at("status")=="unique_tested_candidate"&&d.at("status")=="unique_tested_candidate"&&
            r.at("suggestion")==d.at("suggestion")&&r.at("preview")==d.at("preview")&&
            r.at("preview").at("status")=="proposal_ready";
        Json plan=nullptr,proposal=nullptr,fullReview=nullptr,compactReview=nullptr,selected=nullptr;
        const auto transport=[&](const std::string& v){return Json{{"blake3",Hash(v)},{"bytes",v.size()},{"content",full?Json(v):Json(nullptr)}};};
        if(ready)
        {
            const auto& p=r.at("preview");const auto bytes=p.at("proposalBytes").get<std::string>();
            selected=r.at("suggestion");
            const auto spelling=Text(selected.at("spelling"),512);
            const auto proposed="#include \""+spelling+"\""+(original.find('\r')==original.npos?"\n":"\r\n")+original;
            Check(p.at("proposalBlake3")==Hash(bytes)&&p.at("originalBlake3")==source.digest&&
                p.at("proposedBlake3")==Hash(proposed),"include_maintenance_proposal");
            const auto fb=AgentEditPreparation::Review(root,bytes,false),cb=AgentEditPreparation::Review(root,bytes,true);
            const auto f=Parse(fb,24,160000),c=Parse(cb,24,160000);
            const auto delegated=BootstrapForge::CLI::ParseDelegatedEditReview(cb);
            Check(delegated.Status==BootstrapForge::CLI::DelegatedEditReviewStatus::Ready&&
                delegated.Review.OrderedTargets.size()==1&&f.at("operations").size()==1&&c.at("operations").size()==1&&
                f.at("plan").at("fingerprint")==delegated.Review.PlanBlake3,"include_maintenance_review");
            const auto& id=delegated.Review.OrderedTargets.front();
            Check(id.Path==source.path&&id.OriginalBlake3==source.digest&&id.ProposedBlake3==Hash(proposed),"include_maintenance_review_target");
            auto nf=f,nc=c;nf["plan"]["summaryOnly"]=true;
            auto& a=nf["operations"][0];auto& b=nc["operations"][0];
            for(const auto key:{"existingContent","proposedContent"})
            {
                const auto& expected=std::string_view(key)=="existingContent"?original:proposed;
                const auto& x=a.at(key);const auto& y=b.at(key);
                Check(x.at("value")==expected&&x.at("availability")=="available"&&x.at("blake3")==Hash(expected)&&
                    x.at("sizeBytes")==expected.size()&&y.at("availability")=="available"&&y.at("blake3")==Hash(expected)&&
                    y.at("sizeBytes")==expected.size()&&y.at("payloadOmitted")==true&&!y.contains("value"),"include_maintenance_review_content");
                a[key]=b[key]={{"availability","available"},{"sizeBytes",expected.size()},{"blake3",Hash(expected)}};
            }
            Check(AdaptiveAgent::Equal(nf,nc),"include_maintenance_review_disagreement");
            plan=delegated.Review.PlanBlake3;proposal=transport(bytes);fullReview=transport(fb);compactReview=transport(cb);
        }
        // Repeat compiler observations against the prior native context, not merely
        // the chosen header. Ambiguous/absent candidates remain withheld as well.
        const auto rr=probe(release,&r),dd=probe(debug,&d);
        Check(IncludeProbe::Stable(r)==IncludeProbe::Stable(rr)&&IncludeProbe::Stable(d)==IncludeProbe::Stable(dd),
            "include_maintenance_decision_changed");
        Reader post{root};
        Check(post.Read(manifest,ManifestCap)==raw&&Read(post,release,ManifestCap)==rb&&Read(post,debug,ManifestCap)==db&&
            Read(post,source,ReportCap)==original,"include_maintenance_inputs_changed");
        // Recheck exact local input and discovered-header bytes at final endpoint
        // (not continuous pins, no claim of global include coverage).
        std::map<std::string,std::string> hashes;
        for(const auto* report:{&r,&d})
            for(const auto* map:{&report->at("selectedLocalInputBlake3"),&report->at("discovery").at("headerBlake3")})
                for(const auto& item:map->items())
                {
                    const auto h=item.value().get<std::string>();const auto [it,inserted]=hashes.emplace(item.key(),h);
                    Check(inserted||it->second==h,"include_maintenance_context_changed");
                }
        for(const auto& [path,h]:hashes)(void)Read(post,{path,h},ReportCap);
        const auto row=[&](const Ref& ref,const Json& first,const Json& second){
            return Json{{"selection",RefJson(ref)},{"status",first.at("status")},{"passedCandidates",first.at("passedCandidates")},
                {"suggestion",first.at("suggestion")},{"previewStatus",first.at("preview").is_null()?Json(nullptr):first.at("preview").at("status")},
                {"stableBlake3",Hash(IncludeProbe::Stable(first).dump())},{"first",transport(first.dump())},{"second",transport(second.dump())}};
        };
        Json result={{"format","include-maintenance-result-v1"},{"status",ready?"ready_for_native_approval":"withheld"},{"exitCode",0},
            {"workspace",Key(root)},{"manifestBlake3",digest},{"target",r.at("target")},{"source",RefJson(source)},{"symbol",symbol},
            {"release",row(release,r,rr)},{"debug",row(debug,d,dd)},{"selected",selected},{"planBlake3",plan},{"proposal",proposal},
            {"fullReview",fullReview},{"compactReview",compactReview},{"compilerObservationPasses",4},{"localInputChecks",hashes.size()},
            {"sourceInsertionCompiled",false},{"forcedIncludeSyntaxTested",true},{"nativeApprovalRequired",ready},{"approvalAuthority",false},
            {"workspaceSourceEditsPerformed",false},{"requiresFullQualification",true}};
        Check(result.dump().size()<=8*ReportCap,"include_maintenance_output_bound");return result;
    }
}
