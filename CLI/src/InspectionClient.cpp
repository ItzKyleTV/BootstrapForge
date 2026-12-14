#include <BootstrapForge/CLI/InspectionClient.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <utility>
#include <set>
#include <stdexcept>
#include <string_view>
#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#endif

namespace BootstrapForge::CLI
{
    namespace
    {
        using Json = nlohmann::json;
        using Status = InspectionClientStatus;
        constexpr std::size_t FrameCap = 4096, ReplyCap = 256*1024, SessionCap = 4*1024*1024;
        struct Failure { Status Code; const char* Reason; };
        void Require(bool ok, Status status, const char* reason)
        { if (!ok) throw Failure{status, reason}; }
        Json Selection(const InspectionSelection& selection, bool mixed)
        {
            constexpr std::array names{"tree", "list", "stat", "read", "batch-stat",
                "batch-read", "search", "symbols", "overview", "extract", "edit-prepare", "index"};
            const auto index = static_cast<std::size_t>(selection.Operation);
            Require(index < names.size() && !(mixed && selection.Operation == InspectionOperation::Index),
                Status::InvalidRequest, "operation_denied");
            Require(selection.Options.size() <= 63, Status::InvalidRequest, "option_count");
            static const std::set<std::string> flags{"--hash", "--compact", "--ignore-case",
                "--fresh-index", "--adaptive"};
            static const std::set<std::string> values{"--path", "--query", "--include", "--exclude",
                "--max-depth", "--max-entries", "--max-files", "--max-file-bytes", "--max-hash-bytes",
                "--max-results", "--context-lines", "--max-return-bytes", "--start-line", "--end-line", "--jobs", "--index-baseline", "--expect-persistent-index"};
            Json result = Json::array({names[index]});
            bool baseline=false, expected=false;
            for (const auto& option : selection.Options)
                Require(!option.empty() && option.size() <= 1024 &&
                    std::none_of(option.begin(), option.end(), [](unsigned char c){return c < 32 || c == 127;}),
                    Status::InvalidRequest, "invalid_token");
            for (std::size_t i = 0; i < selection.Options.size(); ++i)
            {
                const auto& option = selection.Options[i];
                if(option=="--index-baseline"){Require(!baseline,Status::InvalidRequest,"option_denied");baseline=true;}
                if(option=="--expect-persistent-index"){Require(!expected,Status::InvalidRequest,"option_denied");expected=true;}
                result.push_back(option);
                if (flags.contains(option)) continue;
                Require(values.contains(option) && i+1 < selection.Options.size() &&
                    !selection.Options[i+1].starts_with("-"), Status::InvalidRequest, "option_denied");
                result.push_back(selection.Options[++i]);
            }
            Require(baseline==expected&&(!baseline||(!mixed&&selection.Operation==InspectionOperation::Index)),
                Status::InvalidRequest,"option_denied");
            return result;
        }
#ifdef _WIN32
        using Clock = std::chrono::steady_clock;
        struct Handle
        {
            HANDLE Value = nullptr;
            void Close() noexcept
            { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); Value = nullptr; }
            ~Handle() { Close(); }
            Handle() = default;
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
        };
        std::wstring Quote(std::wstring_view value)
        {
            std::wstring out = L"\"";
            std::size_t slash = 0;
            for (const auto c : value)
            {
                if (c == L'\\') { ++slash; continue; }
                out.append(c == L'"' ? slash*2+1 : slash, L'\\');
                slash = 0; out.push_back(c);
            }
            out.append(slash*2, L'\\');
            return out + L'"';
        }
        struct Attributes
        {
            std::vector<std::byte> Bytes;
            LPPROC_THREAD_ATTRIBUTE_LIST List = nullptr;
            ~Attributes() { if (List) DeleteProcThreadAttributeList(List); }
            void Init(HANDLE* handles, std::size_t count)
            {
                SIZE_T size = 0;
                InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
                Require(size != 0, Status::StartupFailed, "attributes_size");
                Bytes.resize(size);
                auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(Bytes.data());
                Require(InitializeProcThreadAttributeList(list, 1, 0, &size) != FALSE,
                    Status::StartupFailed, "attributes_init");
                List = list;
                Require(UpdateProcThreadAttribute(List, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                    handles, sizeof(HANDLE)*count, nullptr, nullptr) != FALSE,
                    Status::StartupFailed, "handle_list");
            }
        };
        class Child
        {
            Handle Process, Input, Output;
            std::string Pending;
            std::size_t Received = 0;
        public:
            Child(const std::filesystem::path& executable, const std::filesystem::path& root)
            {
                SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
                Handle childInput, childOutput, childError, thread;
                Require(CreatePipe(&childInput.Value, &Input.Value, &sa, 65536) &&
                    CreatePipe(&Output.Value, &childOutput.Value, &sa, 65536),
                    Status::StartupFailed, "pipe_creation");
                Require(SetHandleInformation(Input.Value, HANDLE_FLAG_INHERIT, 0) &&
                    SetHandleInformation(Output.Value, HANDLE_FLAG_INHERIT, 0),
                    Status::StartupFailed, "pipe_inheritance");
                childError.Value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE,
                    &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                Require(childError.Value != INVALID_HANDLE_VALUE, Status::StartupFailed, "stderr_sink");
                HANDLE handles[]{childInput.Value, childOutput.Value, childError.Value};
                Attributes attributes; attributes.Init(handles, 3);
                STARTUPINFOEXW startup{};
                startup.StartupInfo.cb = sizeof(startup);
                startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                startup.StartupInfo.hStdInput = handles[0];
                startup.StartupInfo.hStdOutput = handles[1];
                startup.StartupInfo.hStdError = handles[2];
                startup.lpAttributeList = attributes.List;
                auto command = Quote(executable.wstring()) + L" inspection-session --workspace " +
                    Quote(root.wstring()) + L" --protocol 2";
                PROCESS_INFORMATION pi{};
                const auto directory = executable.parent_path();
                Require(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                    CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(),
                    &startup.StartupInfo, &pi) != FALSE, Status::StartupFailed, "child_start");
                Process.Value = pi.hProcess; thread.Value = pi.hThread;
            }
            ~Child()
            {
                Input.Close();
                if (Process.Value && WaitForSingleObject(Process.Value, 0) == WAIT_TIMEOUT)
                {
                    TerminateProcess(Process.Value, 70);
                    WaitForSingleObject(Process.Value, 5000);
                }
            }
            void Send(const std::string& frame)
            {
                // One <=4 KiB request in an otherwise empty 64 KiB pipe.
                // No pipelining. The trusted child also enforces its own
                // deadlines. Synchronous pipe write is not an independent
                // hard parent deadline against a hostile executable.
                DWORD count = 0;
                Require(frame.size() <= FrameCap && WriteFile(Input.Value, frame.data(),
                    static_cast<DWORD>(frame.size()), &count, nullptr) && count == frame.size(),
                    Status::TransportFailed, "frame_write");
            }
            Json Read()
            {
                const auto deadline = Clock::now() + std::chrono::seconds(32);
                while (Clock::now() < deadline)
                {
                    const auto newline = Pending.find('\n');
                    if (newline != Pending.npos)
                    {
                        auto line = Pending.substr(0, newline);
                        Pending.erase(0, newline+1);
                        Require(line.size() <= ReplyCap && !line.starts_with("\xef\xbb\xbf") &&
                            line.find('\0') == line.npos, Status::InvalidResponse, "frame_encoding");
                        std::vector<std::set<std::string>> keys;
                        std::size_t events = 0;
                        return Json::parse(line, [&](int depth, Json::parse_event_t event, Json& value) {
                            Require(depth <= 32 && ++events <= 250000, Status::InvalidResponse, "json_bound");
                            if (event == Json::parse_event_t::object_start) keys.emplace_back();
                            else if (event == Json::parse_event_t::object_end) keys.pop_back();
                            else if (event == Json::parse_event_t::key)
                                Require(keys.back().insert(value.get<std::string>()).second,
                                    Status::InvalidResponse, "duplicate_key");
                            return true;
                        });
                    }
                    DWORD available = 0;
                    Require(PeekNamedPipe(Output.Value, nullptr, 0, nullptr, &available, nullptr),
                        Status::TransportFailed, "response_pipe_closed");
                    if (available)
                    {
                        char bytes[4096]; DWORD count = 0;
                        Require(ReadFile(Output.Value, bytes,
                            (std::min)(available, static_cast<DWORD>(sizeof(bytes))), &count, nullptr) && count,
                            Status::TransportFailed, "response_read");
                        Received += count;
                        Pending.append(bytes, count);
                        Require(Received <= SessionCap && Pending.size() <= ReplyCap+1,
                            Status::InvalidResponse, "response_bound");
                    }
                    else Sleep(2);
                }
                throw Failure{Status::TransportFailed, "response_deadline"};
            }
            void Finish()
            {
                Input.Close();
                Require(WaitForSingleObject(Process.Value, 5000) == WAIT_OBJECT_0,
                    Status::TransportFailed, "child_exit_deadline");
                DWORD code = 0;
                Require(GetExitCodeProcess(Process.Value, &code) && code == 0 && Pending.empty(),
                    Status::TransportFailed, "child_exit_status");
                DWORD available = 0;
                if (PeekNamedPipe(Output.Value, nullptr, 0, nullptr, &available, nullptr))
                    Require(available == 0, Status::InvalidResponse, "trailing_response");
            }
        };
#endif
    }

    InspectionClientReport RunInspectionClient(const std::filesystem::path& executable,
        const std::filesystem::path& workspace, const std::vector<InspectionClientRequest>& requests,
        bool stopOnNativeFailure)
    {
        InspectionClientReport report;
        try
        {
            Require(executable.is_absolute() && workspace.is_absolute() && !requests.empty() &&
                requests.size() <= 63, Status::InvalidRequest, "scope_or_request_count");
            std::vector<std::string> frames;
            std::size_t reservation = 0;
            for (const auto& request : requests)
            {
                Require(!request.Selections.empty() && request.Selections.size() <= 16 &&
                    (request.Mixed || request.Selections.size() == 1) &&
                    (!request.Compact || request.Mixed) &&
                    request.ReadBytes >= 4 && request.ReadBytes <= 4*1024*1024 &&
                    request.OutputBytes >= 4096 && request.OutputBytes <= 128*1024 &&
                    request.ReadBytes <= 64*1024*1024 - reservation,
                    Status::InvalidRequest, "request_budget_or_shape");
                reservation += request.ReadBytes;
                Json frame{{"id", frames.size()+1}, {"readBytes", request.ReadBytes},
                    {"outputBytes", request.OutputBytes}};
                if (request.Mixed)
                {
                    frame["items"] = Json::array();
                    for (const auto& selection : request.Selections)
                        frame["items"].push_back(Selection(selection, true));
                    frame["compact"] = request.Compact;
                }
                else frame["args"] = Selection(request.Selections.front(), false);
                std::string bytes;
                try { bytes = frame.dump() + "\n"; }
                catch (const Json::exception&) { throw Failure{Status::InvalidRequest, "invalid_utf8"}; }
                Require(bytes.size() <= FrameCap, Status::InvalidRequest, "client_frame_bound");
                frames.push_back(std::move(bytes));
            }
#ifdef _WIN32
            const auto localDrivePath = [](const std::filesystem::path& path) {
                const auto value = path.native();
                const auto root = path.root_name().native();
                return root.size() == 2 && root[1] == L':' &&
                    ((root[0] >= L'A' && root[0] <= L'Z') || (root[0] >= L'a' && root[0] <= L'z')) &&
                    value.find(L'\0') == value.npos;
            };
            Require(localDrivePath(executable) && localDrivePath(workspace),
                Status::InvalidRequest, "non_drive_path");
            Child child(executable, workspace);
            const auto greeting = child.Read();
            Require(greeting.at("sessionFormat") == "inspection-session-v2" &&
                greeting.at("status") == "ready" && greeting.at("processDeadlinesEnforced") == true,
                Status::InvalidResponse, "session_greeting");
            for (std::size_t i = 0; i < frames.size(); ++i)
            {
                child.Send(frames[i]);
                auto response = child.Read();
                if (response.at("status") == "closed")
                    throw Failure{Status::SessionClosed, "session_closed_before_all_results"};
                Require(response.at("id").is_number_unsigned() && response.at("id") == i+1 &&
                    (response.at("status") == "result" || response.at("status") == "rejected") &&
                    response.at("resources").is_object(), Status::InvalidResponse, "response_identity");
                if (response.at("status") == "result")
                {
                    const auto& body = response.at("result");
                    const auto sentFrame = Json::parse(frames[i]);
                    const auto expectedOperation = sentFrame.contains("items") ? Json("mixed-inspect") :
                        sentFrame.at("args").at(0);
                    Require(body.at("workspaceChanged") == false && body.at("approvalRequired") == false &&
                        body.at("operation") == expectedOperation &&
                        body.at("exitCode").is_number_integer(), Status::InvalidResponse, "response_authority");
                }
                else Require(response.at("reason").is_string(), Status::InvalidResponse, "rejection_shape");
                const bool failed = response.at("status") != "result" ||
                    response.at("result").at("exitCode") != 0;
                report.Responses.push_back(std::move(response));
                if (stopOnNativeFailure && failed && i+1 < frames.size())
                {
                    report.SkippedAfterFailure = frames.size()-i-1;
                    break;
                }
            }
            const auto closeId = report.Responses.size()+1;
            child.Send(Json{{"id", closeId}, {"args", Json::array({"close"})}}.dump()+"\n");
            const auto close = child.Read();
            Require(close.at("status") == "closed" && close.at("id") == closeId &&
                close.at("reason") == "requested", Status::SessionClosed, "session_close");
            child.Finish();
            report.Status = Status::Completed;
#else
            report.Status = Status::UnsupportedPlatform;
            report.Reason = "windows_only";
#endif
        }
        catch (const Failure& error) { report.Status = error.Code; report.Reason = error.Reason; }
        catch (const Json::exception&) { report.Status = Status::InvalidResponse; report.Reason = "invalid_json"; }
        catch (...) { report.Status = Status::TransportFailed; report.Reason = "client_failure"; }
        return report;
    }
}
