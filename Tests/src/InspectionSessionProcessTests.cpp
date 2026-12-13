#define NOMINMAX
#include <Windows.h>
#include <nlohmann/json.hpp>
#include <BootstrapForge/CLI/InspectionClient.hpp>
#include <BootstrapForge/CLI/CompactInspectionResponse.hpp>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;
    void Check(bool ok, const char* message)
    {
        if (!ok) throw std::runtime_error(message);
    }
    struct Handle
    {
        HANDLE Value = nullptr;
        ~Handle() { Close(); }
        void Close() noexcept
        {
            if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value);
            Value = nullptr;
        }
        Handle() = default;
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
    };
    std::wstring Quote(std::wstring_view value)
    {
        std::wstring out = L"\"";
        std::size_t slashes = 0;
        for (const auto c : value)
        {
            if (c == L'\\') { ++slashes; continue; }
            out.append(c == L'"' ? 2*slashes+1 : slashes, L'\\');
            slashes = 0;
            out.push_back(c);
        }
        out.append(2*slashes, L'\\');
        return out + L'"';
    }
    struct Child
    {
        Handle Process, Input, Output;
        std::string Pending;
        Child(const std::filesystem::path& cli, const std::filesystem::path& root)
        {
            SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
            Handle childInput, childOutput, childError, thread;
            Check(CreatePipe(&childInput.Value, &Input.Value, &sa, 4096) &&
                CreatePipe(&Output.Value, &childOutput.Value, &sa, 4096),
                "pipe creation failed");
            Check(SetHandleInformation(Input.Value, HANDLE_FLAG_INHERIT, 0) &&
                SetHandleInformation(Output.Value, HANDLE_FLAG_INHERIT, 0), "pipe inheritance");
            childError.Value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE,
                &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            Check(childError.Value != INVALID_HANDLE_VALUE, "stderr sink");
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = childInput.Value;
            startup.hStdOutput = childOutput.Value;
            startup.hStdError = childError.Value;
            auto command = Quote(cli.wstring()) + L" inspection-session --workspace " +
                Quote(root.wstring()) + L" --protocol 2";
            PROCESS_INFORMATION pi{};
            Check(CreateProcessW(cli.c_str(), command.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW, nullptr, root.c_str(), &startup, &pi), "child startup");
            Process.Value = pi.hProcess;
            thread.Value = pi.hThread;
        }
        ~Child()
        {
            if (Process.Value && WaitForSingleObject(Process.Value, 0) == WAIT_TIMEOUT)
            {
                TerminateProcess(Process.Value, 70);
                WaitForSingleObject(Process.Value, 5000);
            }
        }
        void Send(std::string_view bytes)
        {
            DWORD written = 0;
            Check(bytes.size() <= 4096 &&
                WriteFile(Input.Value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)
                && written == bytes.size(), "short frame write");
        }
        Json Read()
        {
            const auto deadline = Clock::now() + std::chrono::seconds(10);
            while (Clock::now() < deadline)
            {
                const auto newline = Pending.find('\n');
                if (newline != std::string::npos)
                {
                    auto line = Pending.substr(0, newline);
                    Pending.erase(0, newline+1);
                    return Json::parse(line);
                }
                DWORD available = 0;
                Check(PeekNamedPipe(Output.Value, nullptr, 0, nullptr, &available, nullptr),
                    "response pipe closed before complete frame");
                if (available)
                {
                    char buffer[4096];
                    DWORD read = 0;
                    Check(ReadFile(Output.Value, buffer,
                        (std::min)(available, static_cast<DWORD>(sizeof(buffer))), &read, nullptr),
                        "response read");
                    Pending.append(buffer, read);
                    Check(Pending.size() <= 256*1024, "response frame bound");
                }
                else Sleep(5);
            }
            throw std::runtime_error("response deadline");
        }
        DWORD Exit(DWORD timeout = 15000)
        {
            Check(WaitForSingleObject(Process.Value, timeout) == WAIT_OBJECT_0, "child exit deadline");
            DWORD code = 0;
            Check(GetExitCodeProcess(Process.Value, &code), "child exit status");
            return code;
        }
        void Ready()
        {
            const auto ready = Read();
            Check(ready.at("sessionFormat") == "inspection-session-v2" &&
                ready.at("processDeadlinesEnforced") == true, "v2 watchdog greeting");
        }
    };
}
int wmain(int argc, wchar_t** argv)
{
    try
    {
        Check(argc == 3 || (argc == 5 && std::wstring_view(argv[3]) == L"--lifetime"),
            "expected CLI and fixture workspace [--lifetime relative-source]");
        const auto cli = std::filesystem::canonical(argv[1]);
        const auto root = std::filesystem::canonical(argv[2]);
        if (argc == 5)
        {
            // Opt-in actual process lifetime qualification, separate from
            // the fast default suite. No file creation or mutation.
            const auto utf = std::filesystem::path(argv[4]).generic_u8string();
            const std::string relative(utf.begin(), utf.end());
            Check(!relative.empty() && relative.size() <= 512, "lifetime source path");
            const auto started = Clock::now();
            const auto elapsed = [&] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now()-started).count();
            };
            Child child(cli, root);
            const auto ready = child.Read();
            Check(ready.at("sessionFormat") == "inspection-session-v2" &&
                ready.at("processDeadlinesEnforced") == true &&
                ready.at("idleDeadlineMs") == 5000 &&
                ready.at("lifetimeDeadlineMs") == 120000, "lifetime greeting");
            std::string digest;
            std::size_t successful = 0;
            std::int64_t last = 0;
            for (std::size_t id=1; id<=60 && elapsed()<118500; ++id)
            {
                child.Send(Json{{"id",id},{"args",{"stat","--path",relative,"--hash"}},
                    {"readBytes",65536},{"outputBytes",4096}}.dump()+"\n");
                const auto frame=child.Read();
                Check(frame.at("id")==id && frame.at("status")=="result", "lifetime frame");
                const auto& result=frame.at("result");
                Check(result.at("exitCode")==0 && result.at("workspaceChanged")==false &&
                    result.at("inspection").at("complete")==true &&
                    result.at("file").at("hashStatus")=="available", "lifetime inspection");
                const auto hash=result.at("file").at("blake3").get<std::string>();
                Check(hash.size()==64 && (digest.empty() || digest==hash),"lifetime source changed");
                digest=hash;
                successful=id;
                last=elapsed();
                if (last>=116000) break;
                Check(WaitForSingleObject(child.Process.Value,3000)==WAIT_TIMEOUT,
                    "session exited before lifetime");
                if (successful%10==0)
                    std::cout<<"Lifetime keepalive frames: "<<successful<<std::endl;
            }
            Check(successful>=35 && last>=115000 && last<120000,
                "insufficient late lifetime activity");
            const auto code=child.Exit(10000);
            const auto observed=elapsed();
            Check(code==124 && observed>=119000 && observed<=126000,
                "absolute lifetime watchdog must exit 124 near 120 seconds");
            std::cout<<Json{{"format","inspection-session-lifetime-test-v1"},
                {"exitCode",code},{"successfulFrames",successful},{"lastFrameMs",last},
                {"observedExitMs",observed},{"sourceBlake3",digest}}.dump()<<'\n';
            return 0;
        }
        for (bool partial : {false, true})
        {
            Child child(cli, root);
            child.Ready();
            if (partial) child.Send("{\"id\":1");
            // Keep stdin open: EOF must not be mistaken for timeout.
            Check(child.Exit() == 124, "idle/partial frame watchdog must exit 124");
            std::cout << (partial ? "Partial frame" : "Idle frame") << " deadline passed\n";
        }
        {
            Child child(cli, root);
            child.Ready();
            child.Send("{\"id\":1,\"args\":[\"tree\"]}\n");
            const auto result = child.Read();
            Check(result.at("status") == "result" &&
                result.at("result").at("workspaceChanged") == false &&
                result.at("result").at("approvalRequired") == false, "normal read-only frame");
            child.Send("{\"id\":2,\"args\":[\"close\"]}\n");
            Check(child.Read().at("status") == "closed" && child.Exit() == 0, "clean close");
        }
        {
            Child child(cli, root);
            child.Ready();
            child.Send("{\"id\":1,\"args\":[\"apply\"]}\n");
            Check(child.Read().at("reason") == "operation_or_option_denied", "mutation refusal");
            child.Input.Close();
            Check(child.Exit() == 0, "clean EOF after rejection");
        }
        {
            using namespace BootstrapForge::CLI;
            const auto source = root / "ClientFixture.cpp";
            { std::ofstream file(source, std::ios::binary); file << "int Target() { return 4; }\n"; }
            const InspectionSelection stat{InspectionOperation::Stat, {"--path", "ClientFixture.cpp", "--hash"}};
            const InspectionSelection read{InspectionOperation::Read, {"--path", "ClientFixture.cpp",
                "--start-line", "1", "--end-line", "1", "--hash"}};
            const InspectionSelection index{InspectionOperation::Index, {}};
            std::vector<InspectionClientRequest> requests{
                {{stat}}, {{stat, read, stat}, true, true}, {{index}}, {{index}}};
            const auto report = RunInspectionClient(cli, root, requests);
            Check(report.Status == InspectionClientStatus::Completed &&
                report.Responses.size() == 4, "native client complete session");
            const auto& first = report.Responses[0].at("result");
            const auto expanded = ExpandMixedInspectionResponse(
                nlohmann::ordered_json::parse(report.Responses[1].at("result").dump()));
            Check(first.at("exitCode") == 0 && expanded &&
                expanded->at("items")[0].at("result").at("file").at("blake3") ==
                    first.at("file").at("blake3") &&
                expanded->at("items")[1].at("result").at("file").at("blake3") ==
                    first.at("file").at("blake3") &&
                report.Responses[3].at("result").at("inspection").at("sessionReusedSymbolScans") == 1,
                "native client mixed evidence and session-local cache");
            auto invalid = requests;
            invalid[0].Selections[0].Options = {"--workspace", "outside"};
            Check(RunInspectionClient(cli, root, invalid).Status == InspectionClientStatus::InvalidRequest,
                "client rejects workspace override before launch");
            invalid = requests;
            invalid[0].Selections[0].Operation = static_cast<InspectionOperation>(999);
            Check(RunInspectionClient(cli, root, invalid).Status == InspectionClientStatus::InvalidRequest,
                "client rejects unknown typed operation");
            invalid = requests;
            invalid[1].Selections.push_back(index);
            Check(RunInspectionClient(cli, root, invalid).Status == InspectionClientStatus::InvalidRequest,
                "client rejects index in mixed request");
            invalid = requests;
            invalid[0].ReadBytes = 4194305;
            Check(RunInspectionClient(cli, root, invalid).Status == InspectionClientStatus::InvalidRequest,
                "client rejects overbudget request");
            Check(RunInspectionClient(root / "missing.exe", root, requests).Status ==
                InspectionClientStatus::StartupFailed, "client reports missing executable");
            const auto reconnect = RunInspectionClient(cli, root, {{{index}}});
            Check(reconnect.Status == InspectionClientStatus::Completed &&
                reconnect.Responses[0].at("result").at("inspection").at("freshSymbolScans") == 1,
                "client reconnect is fresh, no cache inheritance");
            const auto missing = RunInspectionClient(cli, root, {{{{InspectionOperation::Stat,
                {"--path", "Missing.cpp", "--hash"}}}}});
            Check(missing.Status == InspectionClientStatus::Completed &&
                missing.Responses[0].at("result").at("exitCode") != 0,
                "transport completion does not imply inspection success");
            const InspectionSelection absent{InspectionOperation::Stat, {"--path", "Missing.cpp"}};
            const std::vector<InspectionClientRequest> sequence{{{stat}}, {{absent}}, {{read}}, {{index}}};
            const auto stopped = RunInspectionClient(cli, root, sequence, true);
            Check(stopped.Status == InspectionClientStatus::Completed &&
                stopped.Responses.size() == 2 && stopped.SkippedAfterFailure == 2 &&
                stopped.Responses[1].at("result").at("exitCode") != 0,
                "fail-fast closes cleanly without sending suffix");
            const auto continued = RunInspectionClient(cli, root, sequence);
            Check(continued.Status == InspectionClientStatus::Completed &&
                continued.Responses.size() == 4 && continued.SkippedAfterFailure == 0 &&
                continued.Responses[2].at("result").at("exitCode") == 0,
                "default still continues after native failure");
            const auto success = RunInspectionClient(cli, root, {{{stat}}, {{read}}}, true);
            Check(success.Status == InspectionClientStatus::Completed &&
                success.Responses.size() == 2 && success.SkippedAfterFailure == 0,
                "fail-fast successful sequence");
            const auto mixedFailure = RunInspectionClient(cli, root,
                {{{stat, absent}, true, true}, {{read}}}, true);
            Check(mixedFailure.Status == InspectionClientStatus::Completed &&
                mixedFailure.Responses.size() == 1 && mixedFailure.SkippedAfterFailure == 1,
                "fail-fast stops after mixed-frame native failure");
            auto invalidSuffix = sequence;
            invalidSuffix.back().Selections.front().Options = {"--workspace", "outside"};
            const auto refused = RunInspectionClient(cli, root, invalidSuffix, true);
            Check(refused.Status == InspectionClientStatus::InvalidRequest &&
                refused.Responses.empty() && refused.SkippedAfterFailure == 0,
                "validate entire plan even with fail-fast");
            std::filesystem::remove(source);
            std::cout << "Native client batch, refusal and reconnect passed\n";
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
