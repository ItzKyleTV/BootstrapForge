// WA-12a: typed, exact multi-file replacement preparation, no source writes.
namespace AgentEditPreparation
{
    using namespace ChangeCoordination;
    constexpr std::size_t TargetCap=8,EditCap=16,TextCap=32768,AggregateCap=131072;
    struct Target{Ref ref;std::string original,proposed;Json edits;};
    std::string Literal(const Json& j,bool emptyAllowed)
    {
        Check(j.is_string(),"edit_preparation_literal");
        auto s=j.get<std::string>();
        Check((emptyAllowed||!s.empty())&&s.size()<=TextCap&&s.find('\0')==s.npos&&
            s.find("\"\"\"")==s.npos&&(s.empty()||s.back()!='"')&&
            std::all_of(s.begin(),s.end(),[](unsigned char c){return c>=32||c=='\r'||c=='\n'||c=='\t';}),
            "edit_preparation_literal");
        return s;
    }
    std::string Review(const Path& root,const std::string& proposal,bool compact)
    {
        std::vector<std::string> args={"dry-run","--workspace",root.string(),"--command-file","-","--json"};
        if(compact)args.push_back("--summary-only");
        std::istringstream input(proposal);std::ostringstream output,error;
        const auto rc=BootstrapForge::CLI::CliApplication{}.Run(args,input,output,error,false);
        const auto bytes=output.str();
        Check(rc.Succeeded()&&bytes.size()<=ReportCap,"edit_preparation_native_review");
        return bytes;
    }
    Json Run(const Path& root,const std::string& manifest,const std::string& digest,bool full)
    {
        Reader reader{root};const auto raw=reader.Read(manifest,ManifestCap);
        Check(Hash(raw)==digest,"edit_preparation_manifest_digest");
        const auto m=Parse(raw,16,40000);
        Keys(m,{"format","workspace","targets"});
        Check(m.at("format")=="agent-edit-preparation-v1"&&m.at("workspace")==Key(root),"edit_preparation_workspace");
        const auto& rows=m.at("targets");
        Check(rows.is_array()&&!rows.empty()&&rows.size()<=TargetCap,"edit_preparation_target_bound");
        std::set<std::string> seen{Lower(manifest)};
        std::vector<Target> targets;std::size_t total=0,edits=0;
        std::string proposal="generate {\n";
        for(const auto& row:rows)
        {
            Keys(row,{"source","edits"});
            auto ref=DecodeRef(row.at("source"));
            Check(seen.insert(Lower(ref.path)).second,"edit_preparation_alias");
            // Narrow first version to existing C/C++ and CMake text.
            Check(Source(ref.path)||Header(ref.path)||Lower(Path(ref.path).filename().string())=="cmakelists.txt"||
                Lower(Path(ref.path).extension().string())==".cmake","edit_preparation_target_type");
            const auto original=Read(reader,ref,TextCap);
            Check(!original.empty()&&original.find('\0')==original.npos,"edit_preparation_source");
            auto proposed=original;
            const auto& changes=row.at("edits");
            Check(changes.is_array()&&!changes.empty()&&changes.size()<=EditCap-edits,"edit_preparation_edit_bound");
            proposal+=" edit file(\""+ref.path+"\") expect blake3 = \""+ref.digest+"\" {\n";
            Json evidence=Json::array();
            for(const auto& change:changes)
            {
                Keys(change,{"anchor","anchorBlake3","offset","replacement"});
                const auto anchor=Literal(change.at("anchor"),false),replacement=Literal(change.at("replacement"),true);
                const auto hash=Text(change.at("anchorBlake3"),64);
                Check(Hex(hash)&&Hash(anchor)==hash,"edit_preparation_anchor_digest");
                Check(change.at("offset").is_number_unsigned(),"edit_preparation_offset");
                const auto offset=change.at("offset").get<std::size_t>();
                const auto first=proposed.find(anchor);
                Check(first!=proposed.npos&&proposed.find(anchor,first+1)==proposed.npos,"edit_preparation_anchor_unique");
                Check(first==offset&&anchor!=replacement,"edit_preparation_offset_or_noop");
                proposed.replace(first,anchor.size(),replacement);
                Check(proposed.size()<=TextCap,"edit_preparation_target_bytes");
                proposal+="  replace = \"\"\""+anchor+"\"\"\" with = \"\"\""+replacement+"\"\"\"\n";
                evidence.push_back({{"offset",offset},{"anchorBlake3",hash},{"anchorBytes",anchor.size()},
                    {"replacementBlake3",Hash(replacement)},{"replacementBytes",replacement.size()}});
                ++edits;
            }
            Check(proposed!=original&&!proposed.empty(),"edit_preparation_noop");
            total+=original.size()+proposed.size();Check(total<=AggregateCap,"edit_preparation_aggregate");
            proposal+=" }\n";targets.push_back({ref,original,std::move(proposed),std::move(evidence)});
        }
        proposal+="}\n";Check(proposal.size()<=ManifestCap,"edit_preparation_proposal_bound");
        const auto fullBytes=Review(root,proposal,false),compactBytes=Review(root,proposal,true);
        const auto f=Parse(fullBytes,24,160000),c=Parse(compactBytes,24,160000);
        const auto delegated=BootstrapForge::CLI::ParseDelegatedEditReview(compactBytes);
        Check(delegated.Status==BootstrapForge::CLI::DelegatedEditReviewStatus::Ready&&
            delegated.Review.OrderedTargets.size()==targets.size()&&f.at("operations").size()==targets.size()&&
            f.at("plan").at("fingerprint")==delegated.Review.PlanBlake3&&f.at("plan").at("summaryOnly")==false,
            "edit_preparation_review_binding");
        auto normalized=f,compact=c;normalized["plan"]["summaryOnly"]=true;
        Json resultTargets=Json::array();
        for(std::size_t i=0;i<targets.size();++i)
        {
            const auto& t=targets[i];const auto& id=delegated.Review.OrderedTargets[i];
            Check(id.Path==t.ref.path&&id.OriginalBlake3==t.ref.digest&&id.ProposedBlake3==Hash(t.proposed),
                "edit_preparation_native_target");
            auto& op=normalized["operations"][i];auto& co=compact["operations"][i];
            Check(op.at("path")==t.ref.path&&op.at("edit").at("originalBlake3")==t.ref.digest&&
                op.at("edit").at("proposedBlake3")==Hash(t.proposed)&&op.at("edit").at("declarationCount")==t.edits.size(),
                "edit_preparation_native_target");
            for(const auto key:{"existingContent","proposedContent"})
            {
                const auto& expected=std::string_view(key)=="existingContent"?t.original:t.proposed;
                const auto& a=op.at(key);const auto& b=co.at(key);
                Check(a.at("availability")=="available"&&a.at("encoding")=="utf-8"&&a.at("value")==expected&&
                    a.at("blake3")==Hash(expected)&&a.at("sizeBytes")==expected.size()&&
                    b.at("availability")=="available"&&b.at("blake3")==Hash(expected)&&b.at("sizeBytes")==expected.size()&&
                    b.at("payloadOmitted")==true&&!b.contains("value"),"edit_preparation_native_content");
                op[key]=co[key]={{"availability","available"},{"sizeBytes",expected.size()},{"blake3",Hash(expected)}};
            }
            resultTargets.push_back({{"source",RefJson(t.ref)},{"proposedBlake3",Hash(t.proposed)},
                {"originalBytes",t.original.size()},{"proposedBytes",t.proposed.size()},{"edits",t.edits}});
        }
        Check(AdaptiveAgent::Equal(normalized,compact),"edit_preparation_reviews_differ");
        Reader post{root};Check(post.Read(manifest,ManifestCap)==raw,"edit_preparation_manifest_changed");
        for(const auto& t:targets)Check(Read(post,t.ref,TextCap)==t.original,"edit_preparation_source_changed");
        Json result={{"format","agent-edit-preparation-result-v1"},{"status","ready_for_native_approval"},{"exitCode",0},
            {"workspace",Key(root)},{"manifestBlake3",digest},{"planBlake3",delegated.Review.PlanBlake3},
            {"targets",resultTargets},{"editCount",edits},
            {"proposal",{{"blake3",Hash(proposal)},{"bytes",proposal.size()},{"content",full?Json(proposal):Json(nullptr)}}},
            {"fullReview",{{"blake3",Hash(fullBytes)},{"bytes",fullBytes.size()},{"content",full?Json(fullBytes):Json(nullptr)}}},
            {"compactReview",{{"blake3",Hash(compactBytes)},{"bytes",compactBytes.size()},{"content",full?Json(compactBytes):Json(nullptr)}}},
            {"nativeApprovalRequired",true},{"approvalAuthority",false},{"workspaceChanged",false},{"requiresFullQualification",true}};
        Check(result.dump().size()<=OutputCap,"edit_preparation_output_bound");return result;
    }
}
