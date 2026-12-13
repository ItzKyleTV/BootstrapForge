namespace CaptureTransaction
{
    // Offline consistency only. The original plan bytes are embedded, but the
    // compiler reports, codemodel, input files and log are not; no attestation.
    std::string DigestField(const Json& j)
    {const auto s=Text(j,64);Check(Hex(s),"transaction_audit_digest");return s;}
    std::string PathField(const Json& j)
    {const auto s=Text(j,512);Check(SafePath(s),"transaction_audit_path");return s;}
    void Reference(const Json& j)
    {Keys(j,{"path","blake3"});(void)PathField(j.at("path"));(void)DigestField(j.at("blake3"));}
    void AuditSnapshot(const Json& j,const Json& plan,bool declaration)
    {
        Keys(j,{"format","status","exitCode","workspace","inventory","inventoryBlake3","target","configuration",
            "compilerPathDeclaration","compilerVersionDeclaration","project","projectBlake3","units","localInputBlake3",
            "listedUnitsObserved","inventoryCoverageVerified","successfulBuildVerified","captureFreshnessVerified",
            "requiresFullQualification","approvalAuthority","graphManifest"});
        Check(j.at("format")==(declaration?"msvc-capture-inventory-observation-v1":"msvc-capture-observation-v1")&&
            j.at("status")==(declaration?"declared":"observed")&&j.at("exitCode")==0&&
            j.at("listedUnitsObserved")==!declaration&&j.at("inventoryCoverageVerified")==false&&
            j.at("successfulBuildVerified")==false&&j.at("captureFreshnessVerified")==false&&
            j.at("requiresFullQualification")==true&&j.at("approvalAuthority")==false,"transaction_audit_snapshot");
        const auto target=Text(j.at("target"),128),config=Text(j.at("configuration"),16),inventory=PathField(j.at("inventory"));
        Check(LocalAbsolute(Text(j.at("workspace")))&&target.front()!='-'&&target.front()!='.'&&
            target.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==target.npos&&
            (config=="Release"||config=="Debug")&&inventory==Text(plan.at("inventory").at("path"),512)&&
            j.at("inventoryBlake3")==plan.at("inventory").at("blake3")&&
            Lower(inventory)==Lower(Text(plan.at("buildDirectory"),512)+"/bf-dependencies/"+target+"/"+config+"/inventory.txt"),"transaction_audit_snapshot");
        const auto compiler=Text(j.at("compilerPathDeclaration")),version=Text(j.at("compilerVersionDeclaration"),64);
        Check(LocalAbsolute(compiler)&&Lower(Path(compiler).filename().string())=="cl.exe"&&
            version.find_first_not_of("0123456789.")==version.npos&&
            Lower(Path(PathField(j.at("project"))).filename().string())==Lower(target)+".vcxproj","transaction_audit_snapshot");
        (void)DigestField(j.at("projectBlake3"));
        const auto& units=j.at("units");const auto& inputs=j.at("localInputBlake3");
        Check(units.is_array()&&!units.empty()&&units.size()<=128&&inputs.is_object()&&inputs.size()<=4096,"transaction_audit_units");
        std::set<std::string> sources,reports,expectedInputs;Json manifestUnits=Json::array();std::size_t edges=0;
        for(const auto& u:units)
        {
            Keys(u,{"source","report","blake3","localIncludes","externalIncludeCount"});
            const auto source=PathField(u.at("source")),report=PathField(u.at("report"));
            Check(source==Lower(source)&&Source(source)&&sources.insert(source).second&&reports.insert(report).second&&
                report==Key(Path(inventory).parent_path())+"/"+Lower(Path(source).filename().string())+".json","transaction_audit_units");
            expectedInputs.insert(source);
            const auto& inc=u.at("localIncludes");const auto ext=UInt(u.at("externalIncludeCount"),0,4096);
            Check(inc.is_array()&&inc.size()+ext<=4096,"transaction_audit_units");
            if(declaration)Check(u.at("blake3").is_null()&&inc.empty()&&ext==0,"transaction_audit_units");
            else
            {
                (void)DigestField(u.at("blake3"));std::string last;
                for(const auto& i:inc){const auto p=PathField(i);Check(p==Lower(p)&&p!=source&&(last.empty()||last<p),"transaction_audit_units");last=p;expectedInputs.insert(p);}
                manifestUnits.push_back({{"source",source},{"report",report},{"blake3",u.at("blake3")}});
            }
            edges+=inc.size()+ext;Check(edges<=32768,"transaction_audit_units");
        }
        Check(inputs.size()==expectedInputs.size(),"transaction_audit_inputs");
        for(const auto& p:expectedInputs){Check(inputs.contains(p),"transaction_audit_inputs");(void)DigestField(inputs.at(p));}
        if(declaration)Check(j.at("graphManifest").is_null(),"transaction_audit_manifest");
        else
        {
            const Json m={{"format","msvc-dependency-selection-v1"},{"configuration",config},{"units",manifestUnits},{"planner",nullptr}};
            Check(j.at("graphManifest")==m,"transaction_audit_manifest");
        }
    }
    Json Audit(const Path& root,const std::string& path,const std::string& digest)
    {
        Reader reader{root};const auto raw=reader.Read(path,2*OutputCap+2*ManifestCap+65536);
        Check(Hash(raw)==digest,"transaction_audit_report_digest");
        const auto j=Parse(raw,16,160000);
        Keys(j,{"format","status","exitCode","planBlake3","target","configuration","cmakeImage","declaredCompilerImage","execution",
            "before","after","reportByteChanges","selectedCodemodelCoverageObserved","selectedLocalInputsMatchedBeforeAfter",
            "requiresFullQualification","captureFreshnessVerified","executionAuthenticated","approvalAuthority","mode","planBytes",
            "allObservedLocalInputsMatchedBeforeAfter","newlyObservedLocalInputs"});
        Check(j.at("format")=="msvc-capture-build-transaction-v2"&&j.at("requiresFullQualification")==true&&
            j.at("captureFreshnessVerified")==false&&j.at("executionAuthenticated")==false&&j.at("approvalAuthority")==false&&
            j.at("selectedCodemodelCoverageObserved")==true,"transaction_audit_scope");
        Check(j.at("planBytes").is_string(),"transaction_audit_plan");const auto bytes=j.at("planBytes").get<std::string>();
        Check(bytes.size()<=ManifestCap&&Hash(bytes)==DigestField(j.at("planBlake3")),"transaction_audit_plan");
        const auto p=Parse(bytes);Keys(p,{"format","mode","index","inventory","buildDirectory","cmakePath","cmakeBlake3","compilerBlake3",
            "codemodel","targetReply","references","timeoutMilliseconds","parallel"});
        const auto mode=Text(p.at("mode"),32);const bool fresh=mode=="initial";
        Check(p.at("format")=="msvc-capture-build-plan-v2"&&(fresh||mode=="incremental")&&j.at("mode")==mode,"transaction_audit_plan");
        for(const auto k:{"index","inventory","codemodel","targetReply"})Reference(p.at(k));
        const auto build=PathField(p.at("buildDirectory")),prefix=Lower(build)+"/.cmake/api/v1/reply/";
        for(const auto k:{"index","codemodel","targetReply"})Check(Lower(Text(p.at(k).at("path"),512)).starts_with(prefix),"transaction_audit_plan");
        const auto& refs=p.at("references");std::set<std::string> names;
        Check(refs.is_array()&&!refs.empty()&&refs.size()<=32,"transaction_audit_plan");
        for(const auto& ref:refs){Reference(ref);Check(names.insert(Lower(Text(ref.at("path"),512))).second,"transaction_audit_plan");}
        Check(names.contains("cmakelists.txt")&&names.contains(Lower(build)+"/cmakecache.txt"),"transaction_audit_plan");
        const auto timeout=UInt(p.at("timeoutMilliseconds"),1000,120000);(void)UInt(p.at("parallel"),1,4);
        const auto& b=j.at("before");AuditSnapshot(b,p,fresh);
        Check(j.at("target")==b.at("target")&&j.at("configuration")==b.at("configuration"),"transaction_audit_context");
        for(const auto& pair:std::array<std::pair<const char*,const char*>,2>{{{"cmakeImage","cmakeBlake3"},{"declaredCompilerImage","compilerBlake3"}}})
        {
            const auto& image=j.at(pair.first);Keys(image,{"path","blake3","bytes"});
            const auto imagePath=Text(image.at("path")),declared=pair.first==std::string_view("cmakeImage")?Text(p.at("cmakePath")):Text(b.at("compilerPathDeclaration"));
            Check(LocalAbsolute(imagePath)&&Key(Path(declared))==imagePath&&DigestField(image.at("blake3"))==DigestField(p.at(pair.second)),"transaction_audit_image");
            (void)UInt(image.at("bytes"),1,128*1024*1024);
        }
        const auto& e=j.at("execution");
        Keys(e,{"rootExitCode","jobQuiescent","jobProcessCount","jobTerminatedProcesses","wallMilliseconds","combinedLogBytes",
            "combinedLogBlake3","diagnosticTail","allDescendantExitCodesVerified"});
        const auto exit=UInt(e.at("rootExitCode"),0,UINT_MAX),count=UInt(e.at("jobProcessCount"),1,256),
            terminated=UInt(e.at("jobTerminatedProcesses"),0,count),logBytes=UInt(e.at("combinedLogBytes"),0,LogCap);
        Check(e.at("jobQuiescent")==true&&e.at("allDescendantExitCodesVerified")==false&&e.at("wallMilliseconds").is_number()&&
            e.at("wallMilliseconds").get<double>()>=0&&e.at("wallMilliseconds").get<double>()<=timeout+10000.0,"transaction_audit_execution");
        const auto logHash=DigestField(e.at("combinedLogBlake3"));const auto& tail=e.at("diagnosticTail");
        Check(tail.is_string(),"transaction_audit_execution");const auto text=tail.get<std::string>();
        Check(text.size()==std::min<std::size_t>(logBytes,8192)&&std::all_of(text.begin(),text.end(),[](unsigned char c){return c<=126&&(c>=32||c=='\n'||c=='\r'||c=='\t');})&&
            (logBytes!=0||logHash==Hash("")),"transaction_audit_execution");
        const bool failed=exit!=0||terminated!=0;
        if(failed)
            Check(j.at("status")=="build_failed"&&j.at("exitCode")==8&&j.at("after").is_null()&&j.at("reportByteChanges").is_null()&&
                j.at("newlyObservedLocalInputs").is_null()&&j.at("allObservedLocalInputsMatchedBeforeAfter")==false&&
                j.at("selectedLocalInputsMatchedBeforeAfter")==false,"transaction_audit_status");
        else
        {
            Check(j.at("status")==(fresh?"initial_capture_observed":"build_completed_observed")&&j.at("exitCode")==0&&
                j.at("selectedLocalInputsMatchedBeforeAfter")==!fresh&&j.at("allObservedLocalInputsMatchedBeforeAfter")==!fresh,"transaction_audit_status");
            const auto& a=j.at("after");AuditSnapshot(a,p,false);
            for(const auto k:{"workspace","inventory","inventoryBlake3","target","configuration","compilerPathDeclaration","compilerVersionDeclaration","project","projectBlake3"})
                Check(a.at(k)==b.at(k),"transaction_audit_context");
            Json newly=Json::array(),changes=Json::array();
            const auto& bi=b.at("localInputBlake3");const auto& ai=a.at("localInputBlake3");
            for(const auto& x:bi.items())Check(ai.contains(x.key())&&ai.at(x.key())==x.value(),"transaction_audit_inputs");
            for(const auto& x:ai.items())if(!bi.contains(x.key()))newly.push_back(x.key());
            Check(fresh||newly.empty(),"transaction_audit_inputs");
            Check(a.at("units").size()==b.at("units").size(),"transaction_audit_units");
            for(std::size_t i=0;i<a.at("units").size();++i)
            {
                const auto& x=a.at("units").at(i);const auto& y=b.at("units").at(i);
                Check(x.at("source")==y.at("source")&&x.at("report")==y.at("report"),"transaction_audit_units");
                changes.push_back({{"source",x.at("source")},{"reportBytes",fresh?"newly_present":x.at("blake3")==y.at("blake3")?"same":"changed"}});
            }
            Check(j.at("reportByteChanges")==changes&&j.at("newlyObservedLocalInputs")==newly,"transaction_audit_summary");
        }
        return {{"format","msvc-capture-build-transaction-audit-v1"},{"status","validated_consistency"},{"exitCode",0},
            {"reportBlake3",digest},{"planBlake3",j.at("planBlake3")},{"transactionStatus",j.at("status")},{"mode",mode},
            {"selectedUnitCount",b.at("units").size()},{"requiresFullQualification",true},{"historicalEvidenceReopened",false},
            {"captureFreshnessVerified",false},{"executionAuthenticated",false},{"approvalAuthority",false}};
    }
}
