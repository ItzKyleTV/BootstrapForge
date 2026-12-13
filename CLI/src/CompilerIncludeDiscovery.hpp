// Included inside IncludeProbe. Lexical candidates are not semantic owners.
struct Discovery
{
    std::map<std::string,std::string> hashes;
    std::vector<std::string> candidates;
    Json matches=Json::array();
};
Discovery Discover(const Path& root,const std::vector<std::string>& includes,const std::string& symbol)
{
    Discovery result;Reader reader{root};std::set<std::string> dirs,files;
    std::vector<std::string> pending=includes;std::size_t entries=0;
    while(!pending.empty())
    {
        auto rel=std::move(pending.back());pending.pop_back();
        if(!dirs.insert(Lower(rel)).second)continue;
        Check(dirs.size()<=128,"include_discovery_bound");
        Check(Gen::WithPinnedInspectionWorkspace(root/Path(rel),[&]{
            std::error_code ec;std::filesystem::directory_iterator it(root/Path(rel),ec),end;
            Check(!ec,"include_discovery_directory");
            for(;it!=end;it.increment(ec))
            {
                Check(!ec&&++entries<=1024,"include_discovery_bound");
                const auto attrs=GetFileAttributesW(it->path().c_str());
                Check(attrs!=INVALID_FILE_ATTRIBUTES&&!(attrs&FILE_ATTRIBUTE_REPARSE_POINT),"include_discovery_entry");
                const auto child=rel+"/"+it->path().filename().string();
                Check(SafePath(child),"include_discovery_entry");
                if(attrs&FILE_ATTRIBUTE_DIRECTORY)pending.push_back(child);
                else if(Header(child))files.insert(Lower(child));
                Check(files.size()<=256,"include_discovery_bound");
            }
            Check(!ec,"include_discovery_directory");return true;
        }),"include_discovery_directory");
    }
    for(const auto& file:files)
    {
        const auto bytes=reader.Read(file,ReportCap);
        result.hashes.emplace(file,Hash(bytes));
        const auto scan=Details::DiscoverCppSymbols(bytes,16,symbol);
        Check(!scan.Limited,"include_discovery_lexical_limit");
        if(scan.Candidates.empty())continue;
        Check(result.candidates.size()<8,"include_discovery_candidate_bound");
        result.candidates.push_back(file);
        Json lexical=Json::array();
        for(const auto& c:scan.Candidates)lexical.push_back({{"kind",c.Kind},{"line",c.Line},{"byteOffset",c.ByteOffset}});
        result.matches.push_back({{"path",file},{"blake3",result.hashes.at(file)},{"lexicalCandidates",lexical}});
    }
    return result;
}
Json Preview(const Path& root,const std::string& source,const std::string& sourceHash,const Json& suggestion)
{
    Reader reader{root};const auto raw=reader.Read(source,ReportCap);
    Check(Hash(raw)==sourceHash,"include_probe_inputs_changed");
    const auto spelling=Text(suggestion.at("spelling"),512);
    const auto skip=[](const char* why){return Json{{"status","withheld"},{"reason",why}};};
    // Intentionally narrow: plain ASCII LF or CRLF file with a unique ordinary first
    // physical line. No BOM, preprocessor prologue, comments, module or splice.
    if(raw.empty()||raw.find_first_not_of(" \t\n\r") == raw.npos||
        raw.find('\0')!=raw.npos||
        !std::all_of(raw.begin(),raw.end(),[](unsigned char c){return c=='\n'||c=='\r'||c=='\t'||(c>=32&&c<=126);}))
        return skip("unsupported_source_encoding");
    const bool crlf=raw.find('\r')!=raw.npos;
    for(std::size_t i=0;i<raw.size();++i)
    {
        if(raw[i]=='\r'&&(i+1==raw.size()||raw[i+1]!='\n'))return skip("unsupported_source_encoding");
        if(crlf&&raw[i]=='\n'&&(i==0||raw[i-1]!='\r'))return skip("unsupported_source_encoding");
    }
    const auto end=raw.find('\n');auto first=raw.substr(0,end);
    if(!first.empty()&&first.back()=='\r')first.pop_back();
    if(first.empty()||first.size()>512||first.find("\"\"\"")!=first.npos||first.back()=='\\'||
        raw.find(first,1)!=raw.npos||
        !(first.starts_with("int ")||first.starts_with("void ")||first.starts_with("namespace ")||first.starts_with("#include ")))
        return skip("unsupported_insertion_anchor");
    const auto scan=Details::DiscoverCppIncludes(raw,256);
    if(scan.IncompleteLexicalState||scan.Omitted||scan.Unsupported)return skip("unsupported_include_structure");
    for(const auto& i:scan.Candidates)if(Slashes(i.Header)==Slashes(spelling))return skip("existing_include");
    const auto insertion="#include \""+spelling+"\""+(crlf?"\r\n":"\n");
    auto proposal="generate {\n    edit file(\""+source+"\") expect blake3 = \""+sourceHash+
        "\" {\n        replace = \"\"\""+first+"\"\"\" with = \"\"\""+insertion+first+"\"\"\"\n    }\n}\n";
    // Emit a consistently encoded proposal for exact byte transport.
    if(crlf)
    {
        std::string normalized;normalized.reserve(proposal.size()+8);
        for(std::size_t i=0;i<proposal.size();++i)
        {
            if(proposal[i]=='\n'&&(i==0||proposal[i-1]!='\r'))normalized.push_back('\r');
            normalized.push_back(proposal[i]);
        }
        proposal=std::move(normalized);
    }
    return {{"status","proposal_ready"},{"source",source},{"originalBlake3",sourceHash},{"proposedBlake3",Hash(insertion+raw)},
        {"candidate",suggestion},{"proposalBytes",proposal},{"proposalBlake3",Hash(proposal)},
        {"approvalRequired",true},{"nativeDryRunRequired",true},{"workspaceChanged",false}};
}
