#define NOMINMAX
#include <Windows.h>
#include <Psapi.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using Json = nlohmann::json;
    using Path = std::filesystem::path;
    using Clock = std::chrono::steady_clock;
    using Args = std::vector<std::string>;

    void Check(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    std::string Utf8(const Path& path)
    {
        const auto value = path.generic_u8string();
        return {value.begin(), value.end()};
    }

    std::wstring Wide(std::string_view value)
    {
        const auto path = std::u8string(
            reinterpret_cast<const char8_t*>(value.data()), value.size());
        return Path(path).wstring();
    }

    // Quote according to the Windows C runtime's argv parsing rules.
    std::wstring Quote(std::wstring_view value)
    {
        std::wstring output = L"\"";
        std::size_t slashes = 0;
        for (const auto c : value)
        {
            if (c == L'\\') { ++slashes; continue; }
            output.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            output.push_back(c);
        }
        output.append(slashes * 2, L'\\');
        output.push_back(L'"');
        return output;
    }

    void Write(const Path& path, std::string_view content)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        Check(static_cast<bool>(out), "fixture write failed");
    }

    std::string Read(const Path& path, std::size_t maximum = 8 * 1024 * 1024)
    {
        Check(std::filesystem::file_size(path) <= maximum, "benchmark output limit");
        std::ifstream in(path, std::ios::binary);
        Check(static_cast<bool>(in), "fixture read failed");
        std::string result(std::istreambuf_iterator<char>(in), {});
        Check(!in.bad() && result.size() <= maximum, "fixture read failed");
        return result;
    }

    struct Temp final
    {
        Path Root;
        Temp()
        {
            std::random_device random;
            const auto base = std::filesystem::temp_directory_path();
            for (int i = 0; i < 16; ++i)
            {
                auto candidate = base / ("BootstrapForge-Bench-" +
                    std::to_string(GetCurrentProcessId()) + "-" +
                    std::to_string(random()));
                if (std::filesystem::create_directory(candidate))
                {
                    Root = std::filesystem::canonical(candidate);
                    return;
                }
            }
            throw std::runtime_error("cannot allocate benchmark fixture");
        }
        ~Temp()
        {
            if (!Root.empty())
            {
                std::error_code error;
                std::filesystem::remove_all(Root, error);
            }
        }
        Temp(const Temp&) = delete;
        Temp& operator=(const Temp&) = delete;
    };

    struct Handle final
    {
        HANDLE Value = INVALID_HANDLE_VALUE;
        explicit Handle(HANDLE handle) : Value(handle) {}
        ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
        bool Valid() const { return Value && Value != INVALID_HANDLE_VALUE; }
    };

    struct Observation
    {
        std::size_t Bytes = 0, Starts = 0;
        std::uint64_t PeakChildBytes = 0;
        bool MemoryAvailable = true;
        void Add(const Observation& other)
        {
            Bytes += other.Bytes;
            Starts += other.Starts;
            PeakChildBytes = std::max(PeakChildBytes, other.PeakChildBytes);
            MemoryAvailable = MemoryAvailable && other.MemoryAvailable;
        }
    };

    struct Reply { std::string Raw; Observation Metrics; int Code = -1; };
    struct Runner
    {
        Path Cli, Scratch, Workspace;

        Reply Run(Args args, std::string_view input = {}) const
        {
            const auto inPath = Scratch / "stdin.txt", outPath = Scratch / "stdout.txt",
                errorPath = Scratch / "stderr.txt";
            Write(inPath, input);
            Reply reply;
            {
                SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
                Handle in(CreateFileW(inPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                    &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
                Handle out(CreateFileW(outPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                    &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
                Handle error(CreateFileW(errorPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                    &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
                Check(in.Valid() && out.Valid() && error.Valid(), "cannot open child streams");
                auto command = Quote(Cli.wstring());
                for (const auto& arg : args) { command += L' '; command += Quote(Wide(arg)); }
                STARTUPINFOW startup{};
                startup.cb = sizeof(startup);
                startup.dwFlags = STARTF_USESTDHANDLES;
                startup.hStdInput = in.Value;
                startup.hStdOutput = out.Value;
                startup.hStdError = error.Value;
                PROCESS_INFORMATION pi{};
                Check(CreateProcessW(Cli.c_str(), command.data(), nullptr, nullptr, TRUE,
                    CREATE_NO_WINDOW, nullptr, Scratch.c_str(), &startup, &pi) != 0,
                    "cannot start benchmark CLI");
                Handle process(pi.hProcess), thread(pi.hThread);
                const auto waited = WaitForSingleObject(process.Value, 30000);
                if (waited != WAIT_OBJECT_0)
                {
                    TerminateProcess(process.Value, 70);
                    WaitForSingleObject(process.Value, INFINITE);
                    throw std::runtime_error("benchmark child deadline exceeded");
                }
                DWORD code = 0;
                Check(GetExitCodeProcess(process.Value, &code) != 0, "child exit unavailable");
                reply.Code = static_cast<int>(code);
                PROCESS_MEMORY_COUNTERS memory{};
                memory.cb = sizeof(memory);
                reply.Metrics.MemoryAvailable = GetProcessMemoryInfo(process.Value,
                    &memory, sizeof(memory)) != 0;
                if (reply.Metrics.MemoryAvailable)
                    reply.Metrics.PeakChildBytes = memory.PeakWorkingSetSize;
            }
            reply.Raw = Read(outPath);
            reply.Metrics.Bytes = reply.Raw.size();
            reply.Metrics.Starts = 1;
            if (reply.Code != 0)
                throw std::runtime_error("CLI failed: " + args.front() +
                    " exit " + std::to_string(reply.Code) + " " + reply.Raw.substr(0, 1000));
            return reply;
        }

        std::pair<Json, Observation> Inspect(Args args) const
        {
            args.insert(args.end(), {"--workspace", Utf8(Workspace), "--json"});
            const auto reply = Run(std::move(args));
            const auto json = Json::parse(reply.Raw);
            Check(json.at("exitCode") == 0 && json.at("workspaceChanged") == false &&
                json.at("approvalRequired") == false, "inspection result not read-only success");
            return {json, reply.Metrics};
        }
    };

    struct Trial { double Milliseconds = 0; Observation Metrics; };
    using Work = std::function<Observation()>;
    Trial Measure(const Work& work)
    {
        const auto start = Clock::now();
        const auto result = work();
        return {std::chrono::duration<double, std::milli>(Clock::now() - start).count(), result};
    }

    double Median(std::vector<double> values)
    {
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    }

    Json Summarize(const std::vector<Trial>& trials)
    {
        std::vector<double> times, sizes, starts, peaks;
        bool allMemory = true;
        for (const auto& trial : trials)
        {
            times.push_back(trial.Milliseconds);
            sizes.push_back(static_cast<double>(trial.Metrics.Bytes));
            starts.push_back(static_cast<double>(trial.Metrics.Starts));
            peaks.push_back(static_cast<double>(trial.Metrics.PeakChildBytes));
            allMemory = allMemory && trial.Metrics.MemoryAvailable;
        }
        return {{"medianMs", Median(times)}, {"minMs", *std::min_element(times.begin(), times.end())},
            {"maxMs", *std::max_element(times.begin(), times.end())},
            {"samplesMs", times}, {"medianOutputBytes", Median(sizes)},
            {"medianProcessStarts", Median(starts)}, {"medianPeakChildWorkingSetBytes",
                allMemory ? Json(Median(peaks)) : Json(nullptr)}};
    }

    Json Compare(std::string name, std::string baselineLabel, const Work& baseline,
        std::string optimizedLabel, const Work& optimized, std::size_t samples)
    {
        // One untimed warmup for each arm; alternate arm order to reduce bias.
        baseline(); optimized();
        std::vector<Trial> left, right;
        for (std::size_t i = 0; i < samples; ++i)
        {
            if (i % 2 == 0) { left.push_back(Measure(baseline)); right.push_back(Measure(optimized)); }
            else { right.push_back(Measure(optimized)); left.push_back(Measure(baseline)); }
        }
        const auto a = Summarize(left), b = Summarize(right);
        const auto reduction = [&](const char* key) {
            const auto before = a.at(key).get<double>();
            return before > 0 ? Json(100.0 * (1.0 - b.at(key).get<double>() / before)) : Json(nullptr);
        };
        return {{"name", name}, {"correctness", "passed"}, {"baselineLabel", baselineLabel},
            {"optimizedLabel", optimizedLabel}, {"baseline", a}, {"optimized", b},
            {"elapsedReductionPercent", reduction("medianMs")},
            {"outputReductionPercent", reduction("medianOutputBytes")}};
    }
    // Explicit opt-in live diagnostic benchmark. The operator supplies
    // the trusted recovery executable, workspace and retained manifest hash.
    // Native review validates every log selector before separate observations.
    int DiagnosticReviewBenchmark(int argc, wchar_t** argv)
    {
        Check(argc == 6 || argc == 7,
            "usage: AgentWorkflowBenchmarks --diagnostic-review <Recovery exe> <workspace> <manifest relative path> <expected BLAKE3> [odd samples 5-21]");
        const auto executable = std::filesystem::canonical(Path(argv[2]));
        const auto workspace = std::filesystem::canonical(Path(argv[3]));
        const auto manifest = Utf8(Path(argv[4]));
        const auto expected = Utf8(Path(argv[5]));
        std::size_t samples = 7;
        if (argc == 7)
        {
            const std::wstring arg(argv[6]);
            std::size_t consumed = 0;
            samples = std::stoul(arg, &consumed);
            Check(consumed == arg.size() && samples >= 5 && samples <= 21 && samples % 2 == 1,
                "sample count must be odd, 5-21");
        }
        Check(Path(argv[3]).is_absolute() && std::filesystem::is_directory(workspace),
            "absolute workspace required");
        Temp temp;
        const Runner runner{executable, temp.Root, workspace};
        const Args request{"--workspace", Utf8(workspace), "--review", manifest,
            "--expect-blake3", expected};
        const auto checkPacket = [&](const Json& packet) {
            Check(packet.at("format") == "agent-diagnostic-review-v1" &&
                packet.at("exitCode") == 0 && packet.at("comparison") == "matched" &&
                packet.at("manifestBlake3") == expected && packet.at("approvalAuthority") == false &&
                packet.at("reportedOutcomeVerified") == false && packet.at("atomicSnapshot") == false &&
                packet.at("logs").is_array() && !packet.at("logs").empty() &&
                packet.at("logs").size() <= 4 &&
                packet.at("requested") == packet.at("logs").size() &&
                packet.at("observed") == packet.at("logs").size(), "review packet incomplete");
        };
        const auto initial = Json::parse(runner.Run(request).Raw);
        checkPacket(initial);
        std::vector<std::pair<std::string, std::string>> selectors;
        for (const auto& row : initial.at("logs"))
            selectors.emplace_back(row.at("path").get<std::string>(),
                row.at("expectedBlake3").get<std::string>());
        const auto normalize = [&](Json rows, bool batched) {
            Check(rows.size() == selectors.size(), "diagnostic count differs");
            for (std::size_t i = 0; i < selectors.size(); ++i)
            {
                auto& row = rows[i];
                Check(row.at("format") == "agent-diagnostics-v1" &&
                    row.at("exitCode") == 0 && row.at("comparison") == "matched" &&
                    row.at("path") == selectors[i].first &&
                    row.at("logBlake3") == selectors[i].second &&
                    row.at("reportedOutcomeVerified") == false &&
                    row.at("approvalAuthority") == false, "diagnostic identity or state mismatch");
                if (batched)
                {
                    Check(row.at("expectedBlake3") == selectors[i].second,
                        "review expectation mismatch");
                    row.erase("expectedBlake3");
                }
            }
            return rows;
        };
        const auto canonical = normalize(initial.at("logs"), true);
        const Work direct = [&] {
            Observation metrics;
            Json rows = Json::array();
            for (const auto& [path, hash] : selectors)
            {
                const auto reply = runner.Run({"--workspace", Utf8(workspace),
                    "--log", path, "--expect-blake3", hash});
                rows.push_back(Json::parse(reply.Raw));
                metrics.Add(reply.Metrics);
            }
            Check(normalize(std::move(rows), false) == canonical, "direct normalized records changed");
            return metrics;
        };
        const Work batch = [&] {
            const auto reply = runner.Run(request);
            const auto packet = Json::parse(reply.Raw);
            checkPacket(packet);
            Check(normalize(packet.at("logs"), true) == canonical, "batch normalized records changed");
            return reply.Metrics;
        };
        // Both arms verify every complete diagnostic field against the
        // initial observation. The additional expected hash was checked
        // before normalization; no markers or diagnostics are dropped.
        direct(); batch();
        std::vector<Trial> baseline, alternative;
        Json pairs = Json::array();
        const auto sample = [](const Trial& t) {
            return Json{{"milliseconds", t.Milliseconds}, {"responseBytes", t.Metrics.Bytes},
                {"processStarts", t.Metrics.Starts}, {"complete", true},
                {"peakChildWorkingSetBytes", t.Metrics.MemoryAvailable ?
                    Json(t.Metrics.PeakChildBytes) : Json(nullptr)}};
        };
        for (std::size_t i = 0; i < samples; ++i)
        {
            Trial a, b;
            if (i % 2 == 0) { a = Measure(direct); b = Measure(batch); }
            else { b = Measure(batch); a = Measure(direct); }
            baseline.push_back(a); alternative.push_back(b);
            pairs.push_back({{"direct", sample(a)}, {"alternative", sample(b)}});
        }
        const Json report{{"format", "diagnostic-review-benchmark-v1"},
            {"configuration", BF_BENCH_CONFIG}, {"manifestPath", manifest},
            {"manifestBlake3", expected}, {"normalizedResult", canonical},
            {"pairs", pairs}, {"direct", Summarize(baseline)}, {"alternative", Summarize(alternative)},
            {"normalization", "all diagnostic fields; verified redundant expectedBlake3 removed"},
            {"warmupPerArm", 1}, {"alternateOrder", true},
            {"transport", "redirected temporary files; child wall time plus harness validation"},
            {"reportedOutcomeVerified", false}, {"approvalAuthority", false}};
        std::cout << report.dump() << '\n';
        return std::cout ? 0 : 1;
    }
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc > 1 && std::wstring_view(argv[1]) == L"--diagnostic-review")
            return DiagnosticReviewBenchmark(argc, argv);
        Check(argc == 2 || argc == 3, "usage: AgentWorkflowBenchmarks <CLI executable> [odd samples 3-21]");
        const auto cli = std::filesystem::canonical(Path(argv[1]));
        std::size_t samples = 7;
        if (argc == 3)
        {
            std::size_t consumed = 0;
            const std::wstring arg(argv[2]);
            samples = std::stoul(arg, &consumed);
            Check(consumed == arg.size() && samples >= 3 && samples <= 21 && samples % 2 == 1,
                "sample count must be odd, 3-21");
        }
        Temp temp;
        const auto root = temp.Root / "workspace";
        const auto scratch = temp.Root / "transport";
        std::filesystem::create_directories(scratch);
        std::vector<std::string> paths, sources, hashes;
        std::size_t sourceBytes = 0;
        for (int i = 0; i < 12; ++i)
        {
            const std::string path = "src/Unit" + std::to_string(10 + i) + ".cpp";
            std::string content;
            for (int j = 0; j < 64; ++j)
                content += "// " + std::string(512, 'x') + "\nint Function" +
                    std::to_string(i) + "_" + std::to_string(j) + "() { return " +
                    std::to_string(j) + "; }\n";
            Write(root / path, content);
            sourceBytes += content.size();
            paths.push_back(path);
            sources.push_back(std::move(content));
        }
        Write(root / "src/CMakeLists.txt", "# benchmark fixture; never executed\n");
        Write(root / "src/README.md", "Synthetic bounded source fixture.\n");
        const Runner runner{cli, scratch, root};
        const auto inspect = [&](Args args) { return runner.Inspect(std::move(args)); };
        Json version;
        for (std::size_t i = 0; i < paths.size(); ++i)
        {
            auto [j, m] = inspect({"stat", "--path", paths[i], "--hash"});
            Check(j.at("inspection").at("complete") == true &&
                j.at("file").at("sizeBytes") == sources[i].size(), "fixture stat incomplete");
            hashes.push_back(j.at("file").at("blake3").get<std::string>());
            Check(hashes.back().size() == 64, "fixture hash missing");
            version = j.at("applicationVersion");
        }
        const auto batch = [&](int jobs) {
            Args args{"batch-stat", "--hash", "--jobs", std::to_string(jobs)};
            for (const auto& path : paths) args.insert(args.end(), {"--path", path});
            auto [j, m] = inspect(args);
            Check(j.at("inspection").at("complete") == true &&
                j.at("items").size() == paths.size(), "batch incomplete");
            for (std::size_t i = 0; i < paths.size(); ++i)
                Check(j.at("items")[i].at("file").at("path") == paths[i] &&
                    j.at("items")[i].at("file").at("blake3") == hashes[i], "batch mismatch");
            return m;
        };
        const auto individual = [&] {
            Observation result;
            for (std::size_t i = 0; i < paths.size(); ++i)
            {
                auto [j, m] = inspect({"stat", "--path", paths[i], "--hash"});
                Check(j.at("file").at("blake3") == hashes[i], "individual mismatch");
                result.Add(m);
            }
            return result;
        };
        const auto [treeReference, treeMetrics] = inspect({"tree", "--path", "src"});
        const auto tree = [&](bool compact) {
            Args args{"tree", "--path", "src"};
            if (compact) args.push_back("--compact");
            auto [j, m] = inspect(args);
            Check(j.at("inspection") == treeReference.at("inspection") &&
                j.at("inspection").at("complete") == true &&
                j.at("entries").size() == treeReference.at("entries").size(), "tree mismatch");
            for (std::size_t i = 0; i < j.at("entries").size(); ++i)
            {
                auto entry = j.at("entries")[i];
                if (compact)
                {
                    for (const auto* key : {"hidden", "symlink", "reparsePoint", "unreadable"})
                        if (!entry.contains(key) && treeReference.at("entries")[i].contains(key))
                            entry[key] = false;
                    if (!entry.contains("sizeBytes") && treeReference.at("entries")[i].contains("sizeBytes"))
                        entry["sizeBytes"] = nullptr;
                }
                Check(entry == treeReference.at("entries")[i], "tree entry mismatch");
            }
            return m;
        };
        const Args searchArgs{"search", "--path", "src", "--query", "return",
            "--max-results", "1000", "--max-return-bytes", "262144"};
        const auto [searchReference, searchMetrics] = inspect(searchArgs);
        Check(searchReference.at("inspection").at("complete") == true &&
            searchReference.at("matches").size() == 768, "search fixture incomplete");
        const auto search = [&](bool compact) {
            auto args = searchArgs;
            if (compact) args.push_back("--compact");
            auto [j, m] = inspect(args);
            Check(j.at("inspection") == searchReference.at("inspection") &&
                j.at("matches").size() == 768, "search mismatch");
            for (std::size_t i = 0; i < j.at("matches").size(); ++i)
            {
                auto match = j.at("matches")[i];
                if (compact)
                {
                    const auto index = match.at("fileIndex").get<std::size_t>();
                    match.erase("fileIndex");
                    for (const auto& field : j.at("searchFiles").at(index).items())
                        match[field.key()] = field.value();
                }
                Check(match == searchReference.at("matches")[i], "compact search changed match");
            }
            return m;
        };
        const Args symbolArgs{"symbols", "--path", "src", "--max-results", "1000"};
        const auto [symbolReference, symbolMetrics] = inspect(symbolArgs);
        Check(symbolReference.at("inspection").at("complete") == true &&
            symbolReference.at("symbols").size() == 768, "symbol fixture incomplete");
        const auto lookup = [&](bool symbol) {
            auto [j, m] = inspect({symbol ? "symbols" : "search", "--path", "src",
                "--query", "Function11_63"});
            const auto& matches = j.at(symbol ? "symbols" : "matches");
            Check(j.at("inspection").at("complete") == true && matches.size() == 1 &&
                matches[0].at("path") == paths.back() &&
                matches[0].at("lineNumber") == 128, "lookup location mismatch");
            return m;
        };
        const auto separateOverview = [&] {
            auto m = tree(true);
            auto [j, s] = inspect(symbolArgs);
            Check(j.at("symbols") == symbolReference.at("symbols"), "symbol mismatch");
            m.Add(s);
            return m;
        };
        const auto overview = [&] {
            auto [j, m] = inspect({"overview", "--path", "src", "--max-results", "1000"});
            Check(j.at("inspection").at("complete") == true &&
                j.at("observedCounts").at("cppFiles") == 12 &&
                j.at("observedCounts").at("buildFiles") == 1 &&
                j.at("symbols") == symbolReference.at("symbols"), "overview mismatch");
            return m;
        };
        const Args indexArgs{"index", "--path", "src", "--max-results", "1000"};
        const auto [indexReference, indexMetrics] = inspect(indexArgs);
        Check(indexReference.at("inspection").at("complete") == true &&
            indexReference.at("indexFiles").size() == 12, "index fixture incomplete");
        Write(root / "baseline.json", indexReference.dump());
        const auto index = [&](bool warm) {
            auto args = indexArgs;
            if (warm) args.insert(args.end(), {"--index-baseline", "baseline.json"});
            auto [j, m] = inspect(args);
            Check(j.at("inspection").at("complete") == true &&
                j.at("inspection").at(warm ? "reusedSymbolScans" : "freshSymbolScans") == 12 &&
                j.at("indexFiles").size() == 12, "index incomplete");
            for (std::size_t i = 0; i < paths.size(); ++i)
                Check(j.at("indexFiles")[i].at("blake3") == hashes[i] &&
                    j.at("indexFiles")[i].at("symbols") ==
                    indexReference.at("indexFiles")[i].at("symbols"), "index mismatch");
            return m;
        };
        const auto delta = [&] {
            auto [j, m] = inspect({"delta", "--path", "src", "--index-baseline", "baseline.json"});
            Check(j.at("inspection").at("complete") == true &&
                j.at("currentObservationComplete") == true && j.at("baselineComplete") == true &&
                j.at("counts").at("unchanged") == 12 && j.at("changes").empty(), "delta mismatch");
            return m;
        };
        const auto prepare = [&] {
            Args args{"edit-prepare"};
            for (const auto& path : paths) args.insert(args.end(), {"--path", path});
            auto [j, m] = inspect(args);
            Check(j.at("inspection").at("complete") == true &&
                j.at("requiresEditBody") == true && j.at("headers").size() == 12,
                "preparation incomplete");
            for (std::size_t i = 0; i < paths.size(); ++i)
                Check(j.at("headers")[i].at("originalBlake3") == hashes[i] &&
                    j.at("headers")[i].at("path") == paths[i], "preparation mismatch");
            return m;
        };
        // Use the same fixed caps for the one-shot/session comparison.
        const auto repeated = [&] {
            Observation result;
            for (std::size_t i = 0; i < 24; ++i)
            {
                auto [j, m] = inspect({"stat", "--path", paths[i % 12], "--hash",
                    "--max-total-bytes", "4194304", "--max-output-bytes", "131072"});
                Check(j.at("file").at("blake3") == hashes[i % 12], "repeated stat mismatch");
                result.Add(m);
            }
            return result;
        };
        const auto session = [&] {
            std::string frames;
            for (std::size_t i = 0; i < 24; ++i)
                frames += Json{{"id", i + 1}, {"args", Args{"stat", "--path", paths[i % 12],
                    "--hash"}}}.dump() + "\n";
            frames += "{\"id\":25,\"args\":[\"close\"]}\n";
            const auto reply = runner.Run({"inspection-session", "--workspace", Utf8(root)}, frames);
            std::size_t begin = 0, count = 0;
            while (begin < reply.Raw.size())
            {
                const auto end = reply.Raw.find('\n', begin);
                Check(end != std::string::npos, "unterminated response");
                const auto j = Json::parse(reply.Raw.substr(begin, end - begin));
                begin = end + 1;
                if (count == 0) Check(j.at("status") == "ready", "session not ready");
                else if (count <= 24)
                    Check(j.at("id") == count && j.at("status") == "result" &&
                        j.at("result").at("exitCode") == 0 &&
                        j.at("result").at("file").at("blake3") == hashes[(count-1) % 12],
                        "session fingerprint mismatch");
                else Check(j.at("id") == 25 && j.at("status") == "closed", "session close mismatch");
                ++count;
            }
            Check(count == 26, "session response count mismatch");
            return reply.Metrics;
        };

        // Minimal deterministic CMake/CTest evidence. Measure planning,
        // not a compiler invocation or execution of any supplied script.
        const auto build = root / "plan-build";
        const auto reply = build / ".cmake/api/v1/reply";
        const auto saveJson = [&](const Path& path, const Json& value) { Write(path, value.dump()); };
        const auto targetRef = [](const char* name) {
            return Json{{"name", name}, {"id", name}, {"jsonFile", std::string(name) + ".json"}};
        };
        saveJson(reply / "index.json", {{"objects", Json::array({{{"kind", "codemodel"},
            {"version", {{"major", 2}}}, {"jsonFile", "model.json"}}})}});
        saveJson(reply / "model.json", {{"kind", "codemodel"}, {"version", {{"major", 2}}},
            {"paths", {{"source", Utf8(root)}, {"build", Utf8(build)}}},
            {"configurations", Json::array({{{"name", "Debug"}, {"targets",
                Json::array({targetRef("Core"), targetRef("CoreTest"), targetRef("OtherTest")})}}})}});
        const auto target = [&](const char* name, const char* type,
            const std::string& source, Json deps) {
            Json object{{"name", name}, {"id", name}, {"type", type},
                {"sources", Json::array({{{"path", source}, {"compileGroupIndex", 0}}})},
                {"dependencies", deps}};
            if (std::string_view(type) == "EXECUTABLE")
                object["artifacts"] = Json::array({{{"path", std::string("bin/") + name + ".exe"}}});
            saveJson(reply / (std::string(name) + ".json"), object);
        };
        target("Core", "STATIC_LIBRARY", paths[0], Json::array());
        target("CoreTest", "EXECUTABLE", paths[1], Json::array({{{"id", "Core"}}}));
        target("OtherTest", "EXECUTABLE", paths[2], Json::array());
        saveJson(build / "tests.json", {{"kind", "ctestInfo"}, {"version", {{"major", 1}}},
            {"tests", Json::array({
                {{"name", "CoreTest"}, {"command", Json::array({Utf8(build / "bin/CoreTest.exe")})}},
                {{"name", "OtherTest"}, {"command", Json::array({Utf8(build / "bin/OtherTest.exe")})}}
            })}});
        const Args planArgs{"build-plan", "--build-index", "plan-build/.cmake/api/v1/reply/index.json",
            "--test-inventory", "plan-build/tests.json", "--configuration", "Debug"};
        const Work plan = [&] {
            auto args = planArgs;
            args.insert(args.end(), {"--path", paths[0]});
            auto [j, m] = inspect(args);
            Check(j.at("selection") == "focused" && j.at("advisoryOnly") == true &&
                j.at("requiresFullQualification") == true &&
                j.at("tests") == Json::array({"CoreTest"}) &&
                j.at("registeredTestCount") == 2, "build selection mismatch");
            return m;
        };
        auto fallbackArgs = planArgs;
        fallbackArgs.insert(fallbackArgs.end(), {"--path", "src/Unknown.hpp"});
        Check(inspect(fallbackArgs).first.at("selection") == "full", "header fallback mismatch");

        Json cases = Json::array();
        const auto add = [&](const char* name, const char* baselineName, const Work& baseline,
            const char* optimizedName, const Work& optimized) {
            std::cerr << "Benchmark: " << name << '\n';
            cases.push_back(Compare(name, baselineName, baseline, optimizedName, optimized, samples));
        };
        add("compact_tree", "full", [&] { return tree(false); }, "compact", [&] { return tree(true); });
        add("batch_stat", "individual", individual, "batch", [&] { return batch(1); });
        add("parallel_batch", "one_worker", [&] { return batch(1); }, "four_workers", [&] { return batch(4); });
        add("compact_search", "full", [&] { return search(false); }, "compact", [&] { return search(true); });
        add("symbol_lookup", "literal", [&] { return lookup(false); }, "lexical", [&] { return lookup(true); });
        add("guarded_preparation", "batch_fingerprint", [&] { return batch(1); }, "edit_headers", prepare);
        add("subsystem_overview", "tree_and_symbols", separateOverview, "overview", overview);
        add("incremental_index", "fresh", [&] { return index(false); }, "reused", [&] { return index(true); });
        add("unchanged_delta", "full_index", [&] { return index(false); }, "delta", delta);
        add("persistent_session", "24_processes", repeated, "one_process", session);
        std::cerr << "Benchmark: build_plan\n";
        plan();
        std::vector<Trial> planTrials;
        for (std::size_t i = 0; i < samples; ++i) planTrials.push_back(Measure(plan));
        const Json planning{{"name", "build_plan"}, {"correctness", "passed"},
            {"measurements", Summarize(planTrials)}, {"selectedTests", 1}, {"registeredTests", 2},
            {"fixture", "synthetic graph; planning only, no build/test execution"}};
        for (std::size_t i = 0; i < paths.size(); ++i)
            Check(Read(root / paths[i]) == sources[i], "benchmark altered fixture source");
        SYSTEM_INFO system{};
        GetNativeSystemInfo(&system);
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        const bool memoryKnown = GlobalMemoryStatusEx(&memory) != 0;
        const Json report{{"benchmarkFormat", "agent-workflow-benchmark-v1"},
            {"configuration", BF_BENCH_CONFIG}, {"cliVersion", version},
            {"compilerMsvcFullVersion", _MSC_FULL_VER}, {"logicalProcessors", system.dwNumberOfProcessors},
            {"physicalMemoryBytes", memoryKnown ? Json(memory.ullTotalPhys) : Json(nullptr)},
            {"captureUnixSeconds", std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count()},
            {"samplesPerArm", samples}, {"warmupPerArm", 1}, {"alternateOrder", true},
            {"transport", "redirected temporary files; child process wall time plus harness validation"},
            {"sourceFiles", paths.size()}, {"sourceBytes", sourceBytes}, {"lexicalCandidates", 768},
            {"fixtureUnchanged", true}, {"cases", cases}, {"buildPlanning", planning}};
        std::cout << report.dump(2) << '\n';
        return std::cout ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::cerr << "Benchmark failed: " << error.what() << '\n';
        return 1;
    }
}
