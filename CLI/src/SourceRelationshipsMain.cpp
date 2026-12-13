#include "CppSymbolCandidates.hpp"
#include <BootstrapForge/Infrastructure/Generation/RecoveryJournalStore.hpp>
#include <BootstrapForge/Infrastructure/Cryptography/Hashing/Blake3Hasher.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <cstdio>
#include <set>
#include <span>
#include <string_view>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace
{
    using Json = nlohmann::ordered_json;
    using Path = std::filesystem::path;
    namespace Gen = BootstrapForge::Infrastructure::Generation;
    constexpr std::size_t FileCap = 1024*1024, ReadCap = 8*FileCap,
        CandidateCap = 64, IncludeCap = 128, OutputCap = 1024*1024;
    struct Invalid { const char* Reason; };
    void Require(bool ok, const char* reason) { if (!ok) throw Invalid{reason}; }
    std::string Digest(std::string_view bytes)
    {
        const BootstrapForge::Infrastructure::Cryptography::Hashing::Blake3Hasher hasher;
        return hasher.Compute(std::as_bytes(std::span(bytes.data(),bytes.size()))).ToHex();
    }
    std::string Lower(std::string value)
    {
        for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        return value;
    }
    bool SafePath(std::string_view path)
    {
        if (path.empty() || path.size() > 512 || path.front() == '/' || path.back() == '/' ||
            path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_. /") != path.npos)
            return false;
        for (std::size_t i = 0; i < path.size();)
        {
            const auto end = path.find('/',i);
            const auto part = path.substr(i,end == path.npos ? path.size()-i : end-i);
            const auto key = Lower(std::string(part));
            if (part.empty() || part.front() == ' ' || part.back() == ' ' || part.back() == '.' ||
                key == ".git" || key == ".bootstrapforge") return false;
            if (end == path.npos) break;
            i = end+1;
        }
        return true;
    }
    std::string Ascii(std::wstring_view value)
    {
        Require(value.size() <= 512,"argument_size");
        std::string result;
        for (const auto c : value)
        {
            Require(c >= 32 && c <= 126,"non_ascii_argument");
            result.push_back(static_cast<char>(c));
        }
        return result;
    }
    struct Request
    {
        Path Workspace;
        std::string Source, Expected, ReadLog;
        std::vector<std::string> Candidates;
    };
    Request Parse(int argc,wchar_t** argv)
    {
        Require(argc >= 5 && argc <= 7+2*CandidateCap && argc%2 == 1,"argument_count");
        Request request;
        for (int i = 1; i < argc; i += 2)
        {
            const std::wstring_view option(argv[i]);
            if (option == L"--workspace")
            {
                Require(request.Workspace.empty(),"duplicate_workspace");
                request.Workspace = Path(argv[i+1]);
            }
            else if (option == L"--source")
            {
                Require(request.Source.empty(),"duplicate_source");
                request.Source = Ascii(argv[i+1]);
                Require(SafePath(request.Source),"unsafe_source_path");
            }
            else if (option == L"--candidate")
            {
                auto path = Ascii(argv[i+1]);
                Require(SafePath(path) && request.Candidates.size() < CandidateCap,"unsafe_candidate_or_limit");
                request.Candidates.push_back(std::move(path));
            }
            else if (option == L"--msbuild-read-log")
            {
                Require(request.ReadLog.empty(),"duplicate_read_log");
                request.ReadLog = Ascii(argv[i+1]);
                Require(SafePath(request.ReadLog),"unsafe_read_log_path");
            }
            else if (option == L"--expect-observation-blake3")
            {
                Require(request.Expected.empty(),"duplicate_expectation");
                request.Expected = Ascii(argv[i+1]);
                Require(request.Expected.size() == 64 &&
                    request.Expected.find_first_not_of("0123456789abcdef") == request.Expected.npos,"invalid_expectation");
            }
            else throw Invalid{"unknown_argument"};
        }
        Require(request.Workspace.is_absolute() && !request.Source.empty(),"workspace_or_source_required");
        Require(request.ReadLog.empty() || (request.Candidates.empty() &&
            Lower(request.ReadLog) != Lower(request.Source)),"read_log_mode_scope");
        std::sort(request.Candidates.begin(),request.Candidates.end());
        std::set<std::string> seen;
        seen.insert(Lower(request.Source));
        for (const auto& path : request.Candidates)
            Require(seen.insert(Lower(path)).second,"duplicate_path");
        return request;
    }
    Json Observe(const Request& request)
    {
        std::size_t charged = 0;
        bool allRead = true;
        auto read = [&](const std::string& path,std::string& bytes) {
            const auto cap = std::min(FileCap,ReadCap-charged);
            std::string detail;
            if (cap && Gen::ReadPinnedEditSource(request.Workspace,Path(path),cap,bytes,detail))
            {
                charged += bytes.size();
                return Json{{"path",path},{"blake3",Digest(bytes)},{"sizeBytes",bytes.size()},{"state","observed"}};
            }
            charged += cap;
            allRead = false;
            return Json{{"path",path},{"blake3",nullptr},{"sizeBytes",nullptr},
                {"state",cap ? "unavailable" : "read_budget"}};
        };
        std::string source;
        auto sourceRow = read(request.Source,source);
        const bool sourceRead = sourceRow.at("state") == "observed";
        const bool textSupported = sourceRead && source.find('\0') == source.npos &&
            !source.starts_with("\xff\xfe") && !source.starts_with("\xfe\xff");
        Json candidates = Json::array();
        for (const auto& path : request.Candidates)
        {
            std::string bytes;
            candidates.push_back(read(path,bytes));
        }
        Json includes = Json::array();
        std::size_t omitted = 0, unsupported = 0, invalidHeaders = 0;
        bool incomplete = false;
        if (textSupported)
        {
            const auto scan = BootstrapForge::CLI::Details::DiscoverCppIncludes(source,IncludeCap);
            omitted = scan.Omitted; unsupported = scan.Unsupported; incomplete = scan.IncompleteLexicalState;
            const auto slash = request.Source.rfind('/');
            const auto parent = slash == request.Source.npos ? std::string{} : request.Source.substr(0,slash+1);
            for (const auto& entry : scan.Candidates)
            {
                const bool valid = SafePath(entry.Header);
                Json links = Json::array();
                if (valid)
                    for (std::size_t i = 0; i < request.Candidates.size(); ++i)
                    {
                        const auto& path = request.Candidates[i];
                        if (candidates[i].at("state") != "observed") continue;
                        const bool relative = entry.Quoted && path == parent+entry.Header;
                        const bool suffix = path == entry.Header || path.ends_with("/"+entry.Header);
                        if (relative || suffix)
                            links.push_back({{"candidateIndex",i},{"basis",relative ? "quoted_source_relative" : "path_suffix"}});
                    }
                else ++invalidHeaders;
                includes.push_back({{"header",valid ? Json(entry.Header) : Json(nullptr)},
                    {"line",entry.Line},{"quoted",entry.Quoted},{"matches",std::move(links)},
                    {"headerPathSupported",valid}});
            }
        }
        // Stable evidence identity includes ordered inputs, bytes and scanner output.
        // It is not a workspace identity, timestamp, approval or atomic snapshot.
        Json evidence{{"format","source-relationships-evidence-v1"},{"source",std::move(sourceRow)},
            {"candidates",std::move(candidates)},{"includes",std::move(includes)},
            {"omittedIncludes",omitted},{"unsupportedIncludes",unsupported},
            {"unsupportedHeaderPaths",invalidHeaders},{"incompleteLexicalState",incomplete},
            {"sourceTextSupported",textSupported}};
        const auto fingerprint = Digest(evidence.dump());
        const bool evidenceAvailable = allRead && textSupported;
        const bool limited = omitted || unsupported || invalidHeaders || incomplete;
        const bool stale = !request.Expected.empty() && evidenceAvailable && fingerprint != request.Expected;
        const int code = (!evidenceAvailable || limited || stale) ? 8 : 0;
        return {{"relationshipFormat","source-relationships-v1"},{"exitCode",code},
            {"status",!evidenceAvailable ? "incomplete" : stale ? "changed" : limited ? "limited" : "observed"},
            {"comparison",request.Expected.empty() ? "not_requested" : !evidenceAvailable ? "unavailable" :
                stale ? "changed" : "matched"},
            {"observationBlake3",fingerprint},{"bytesCharged",charged},{"evidenceAvailable",evidenceAvailable},
            {"candidateScope","explicit_paths_only"},{"compilerEvidence",false},{"atomicSnapshot",false},
            {"approvalAuthority",false},{"evidence",std::move(evidence)}};
    }
    // Read tracking logs report historical file accesses, not include edges.
    // Decode only ASCII-compatible path records; reject other encodings instead
    // of silently interpreting a changed or ambiguous group.
    std::string DecodeLog(std::string_view bytes)
    {
        std::string decoded;
        if (bytes.starts_with("\xff\xfe"))
        {
            Require(bytes.size()%2 == 0,"invalid_utf16_log");
            decoded.reserve(bytes.size()/2);
            for (std::size_t i = 2; i < bytes.size(); i += 2)
            {
                const auto c = static_cast<unsigned char>(bytes[i]);
                Require(bytes[i+1] == 0 && (c == 10 || c == 13 || (c >= 32 && c <= 126)),
                    "unsupported_log_character");
                decoded.push_back(static_cast<char>(c));
            }
        }
        else
        {
            if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
            for (unsigned char c : bytes)
                Require(c == 10 || c == 13 || (c >= 32 && c <= 126),"unsupported_log_encoding");
            decoded.assign(bytes);
        }
        return decoded;
    }
    std::string FoldLogPath(std::string path)
    {
        std::replace(path.begin(),path.end(),'\\','/');
        return Lower(std::move(path));
    }
    Json ObserveBuildReads(const Request& request)
    {
        constexpr std::size_t LogCap = 2*1024*1024, ResultCap = 256;
        std::string source, log, detail;
        const bool sourceRead = Gen::ReadPinnedEditSource(request.Workspace,Path(request.Source),FileCap,source,detail);
        const bool logRead = Gen::ReadPinnedEditSource(request.Workspace,Path(request.ReadLog),LogCap,log,detail);
        auto root = FoldLogPath(Ascii(request.Workspace.lexically_normal().generic_wstring()));
        if (!root.ends_with('/')) root += '/';
        const auto target = root+Lower(request.Source);
        std::set<std::string> paths;
        std::size_t exactGroups = 0, ambiguousGroups = 0, external = 0, unsupported = 0, omitted = 0;
        if (logRead)
        {
            const auto decoded = DecodeLog(log);
            bool selected = false, groupSeen = false;
            for (std::size_t begin = 0; begin < decoded.size();)
            {
                const auto end = decoded.find_first_of("\r\n",begin);
                const auto stop = end == decoded.npos ? decoded.size() : end;
                auto line = std::string_view(decoded).substr(begin,stop-begin);
                begin = stop;
                if (begin < decoded.size() && decoded[begin++] == '\r' &&
                    begin < decoded.size() && decoded[begin] == '\n') ++begin;
                if (line.empty()) continue;
                if (line.front() == '^')
                {
                    groupSeen = true;
                    line.remove_prefix(1);
                    const auto key = FoldLogPath(std::string(line));
                    selected = key == target;
                    if (selected) ++exactGroups;
                    else if (key.find('|') != key.npos)
                    {
                        for (std::size_t start = 0; start < key.size();)
                        {
                            const auto separator = key.find('|',start);
                            if (key.substr(start,separator == key.npos ? key.size()-start : separator-start) == target)
                            { ++ambiguousGroups; break; }
                            if (separator == key.npos) break;
                            start = separator+1;
                        }
                    }
                    continue;
                }
                if (!groupSeen) { ++unsupported; continue; }
                if (!selected) continue;
                const auto path = FoldLogPath(std::string(line));
                if (!path.starts_with(root))
                {
                    // Never expose or dereference external paths.
                    ++external;
                    continue;
                }
                const auto relative = path.substr(root.size());
                if (!SafePath(relative)) { ++unsupported; continue; }
                if (paths.contains(relative)) continue;
                if (paths.size() >= ResultCap) { ++omitted; continue; }
                paths.insert(relative);
            }
        }
        const bool unambiguous = exactGroups == 1 && ambiguousGroups == 0;
        Json rows = Json::array();
        if (unambiguous)
            for (const auto& path : paths) rows.push_back(path);
        Json evidence{{"format","msbuild-read-tracking-evidence-v1"},
            {"sourcePath",request.Source},{"sourceCurrentBlake3",sourceRead ? Json(Digest(source)) : Json(nullptr)},
            {"logPath",request.ReadLog},{"logBlake3",logRead ? Json(Digest(log)) : Json(nullptr)},
            {"exactSourceGroups",exactGroups},{"ambiguousSourceGroups",ambiguousGroups},
            {"workspaceReadPaths",std::move(rows)},{"externalReadRecords",external},
            {"unsupportedRecords",unsupported},{"omittedReadRecords",omitted}};
        const auto fingerprint = Digest(evidence.dump());
        const bool available = sourceRead && logRead && unambiguous;
        const bool limited = unsupported || omitted;
        const bool changed = available && !request.Expected.empty() && request.Expected != fingerprint;
        return {{"relationshipFormat","msbuild-read-tracking-v1"},{"exitCode",available && !limited && !changed ? 0 : 8},
            {"status",!available ? "incomplete" : changed ? "changed" : limited ? "limited" : "observed"},
            {"comparison",request.Expected.empty() ? "not_requested" : !available ? "unavailable" : changed ? "changed" : "matched"},
            {"observationBlake3",fingerprint},{"compilerEvidenceKind","historical_msbuild_read_tracking"},
            {"sourceAtBuildVerified",false},{"logOriginAuthenticated",false},{"directIncludeEdgesVerified",false},
            {"atomicSnapshot",false},{"approvalAuthority",false},{"evidence",std::move(evidence)}};
    }
    int Emit(Json report)
    {
        const auto bytes = report.dump();
        Require(bytes.size() <= OutputCap,"output_limit");
        const auto code = report.at("exitCode").get<int>();
        std::cout << bytes << '\n';
        std::cout.flush();
        return std::cout ? code : 7;
    }
}
int wmain(int argc,wchar_t** argv)
{
    if (_setmode(_fileno(stdout),_O_BINARY) == -1) return 7;
    try
    {
        const auto request = Parse(argc,argv);
        Json report;
        Require(Gen::WithPinnedInspectionWorkspace(request.Workspace,[&] {
            report = request.ReadLog.empty() ? Observe(request) : ObserveBuildReads(request);
            return true;
        }),"workspace_unavailable");
        return Emit(std::move(report));
    }
    catch (const Invalid& error)
    {
        return Emit({{"relationshipFormat","source-relationships-v1"},{"exitCode",2},
            {"status","refused"},{"reason",error.Reason},{"approvalAuthority",false}});
    }
    catch (...)
    {
        return Emit({{"relationshipFormat","source-relationships-v1"},{"exitCode",7},
            {"status","failed"},{"reason","observation_failure"},{"approvalAuthority",false}});
    }
}
