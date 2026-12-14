#include <BootstrapForge/CLI/InspectionClient.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <initializer_list>
#include <cstdint>
#include <iostream>
#include <set>
#include <string_view>
#include <utility>
#define NOMINMAX
#include <Windows.h>
#include <fcntl.h>
#include <io.h>

namespace
{
    using namespace BootstrapForge::CLI;
    using Json = nlohmann::json;
    constexpr std::size_t InputCap = 256*1024, OutputCap = 4*1024*1024+65536;
    struct Invalid { const char* Reason; };
    void Require(bool ok, const char* reason)
    { if (!ok) throw Invalid{reason}; }
    void Keys(const Json& object, std::initializer_list<std::string_view> allowed)
    {
        Require(object.is_object(), "expected_object");
        for (const auto& field : object.items())
            Require(std::find(allowed.begin(), allowed.end(), field.key()) != allowed.end(),
                "unknown_field");
    }
    InspectionSelection DecodeSelection(const Json& value)
    {
        Keys(value, {"operation", "options"});
        constexpr std::array names{"tree", "list", "stat", "read", "batch-stat", "batch-read",
            "search", "symbols", "overview", "extract", "edit-prepare", "index"};
        const auto name = value.at("operation").get<std::string>();
        const auto found = std::find(names.begin(), names.end(), name);
        Require(found != names.end(), "operation_denied");
        InspectionSelection result{static_cast<InspectionOperation>(found-names.begin()), {}};
        if (value.contains("options"))
        {
            const auto& options = value.at("options");
            Require(options.is_array() && options.size() <= 63, "option_shape");
            for (const auto& option : options) result.Options.push_back(option.get<std::string>());
        }
        return result;
    }
    std::vector<InspectionClientRequest> Decode(std::istream& input, bool& stopOnNativeFailure)
    {
        std::string raw(InputCap+1, '\0');
        input.read(raw.data(), static_cast<std::streamsize>(raw.size()));
        raw.resize(static_cast<std::size_t>(input.gcount()));
        Require(!input.bad() && !raw.empty() && raw.size() <= InputCap &&
            !raw.starts_with("\xef\xbb\xbf") && raw.find('\0') == raw.npos, "input_bound_or_encoding");
        std::vector<std::set<std::string>> keys;
        std::size_t events = 0;
        const auto wire = Json::parse(raw, [&](int depth, Json::parse_event_t event, Json& value) {
            Require(depth <= 8 && ++events <= 40000, "json_bound");
            if (event == Json::parse_event_t::object_start) keys.emplace_back();
            else if (event == Json::parse_event_t::object_end) keys.pop_back();
            else if (event == Json::parse_event_t::key)
                Require(keys.back().insert(value.get<std::string>()).second, "duplicate_key");
            return true;
        });
        Keys(wire, {"schemaVersion", "requests", "stopOnNativeFailure"});
        if (wire.contains("stopOnNativeFailure"))
        {
            Require(wire.at("stopOnNativeFailure").is_boolean(), "stop_on_failure_type");
            stopOnNativeFailure = wire.at("stopOnNativeFailure").get<bool>();
        }
        Require(wire.at("schemaVersion").is_number_unsigned() && wire.at("schemaVersion") == 1,
            "unsupported_schema");
        const auto& requests = wire.at("requests");
        Require(requests.is_array() && !requests.empty() && requests.size() <= 63, "request_count");
        std::vector<InspectionClientRequest> result;
        for (const auto& item : requests)
        {
            Keys(item, {"selection", "items", "compact", "readBytes", "outputBytes"});
            Require(item.contains("selection") != item.contains("items"), "request_shape");
            InspectionClientRequest request;
            request.Mixed = item.contains("items");
            if (request.Mixed)
            {
                const auto& items = item.at("items");
                Require(items.is_array() && !items.empty() && items.size() <= 16, "mixed_count");
                for (const auto& selection : items) request.Selections.push_back(DecodeSelection(selection));
                if (item.contains("compact"))
                {
                    Require(item.at("compact").is_boolean(), "compact_type");
                    request.Compact = item.at("compact").get<bool>();
                }
            }
            else
            {
                Require(!item.contains("compact"), "compact_requires_mixed");
                request.Selections.push_back(DecodeSelection(item.at("selection")));
            }
            const auto quota = [&](const char* key, std::size_t fallback, std::size_t low, std::size_t high) {
                if (!item.contains(key)) return fallback;
                const auto& value = item.at(key);
                Require(value.is_number_unsigned() && value.get<std::uint64_t>() >= low &&
                    value.get<std::uint64_t>() <= high, "request_quota");
                return value.get<std::size_t>();
            };
            request.ReadBytes = quota("readBytes", request.ReadBytes, 4, 4*1024*1024);
            request.OutputBytes = quota("outputBytes", request.OutputBytes, 4096, 128*1024);
            result.push_back(std::move(request));
        }
        return result;
    }
    const char* StatusName(InspectionClientStatus status)
    {
        switch (status)
        {
            case InspectionClientStatus::Completed: return "completed";
            case InspectionClientStatus::InvalidRequest: return "invalid_request";
            case InspectionClientStatus::UnsupportedPlatform: return "unsupported_platform";
            case InspectionClientStatus::StartupFailed: return "startup_failed";
            case InspectionClientStatus::TransportFailed: return "transport_failed";
            case InspectionClientStatus::InvalidResponse: return "invalid_response";
            case InspectionClientStatus::SessionClosed: return "session_closed";
        }
        return "unknown";
    }
    int Emit(InspectionClientReport report, std::size_t requested)
    {
        std::size_t successful = 0;
        for (const auto& frame : report.Responses)
            if (frame.at("status") == "result" && frame.at("result").at("exitCode") == 0)
                ++successful;
        const auto received = report.Responses.size();
        const bool transportComplete = report.Status == InspectionClientStatus::Completed;
        const bool allSucceeded = transportComplete && received == requested && successful == requested;
        const int exitCode = allSucceeded ? 0 :
            (report.Status == InspectionClientStatus::InvalidRequest ? 2 : (transportComplete ? 8 : 7));
        Json output{{"adapterFormat", "inspection-adapter-v1"}, {"status", StatusName(report.Status)},
            {"reason", report.Reason.empty() ? Json(nullptr) : Json(report.Reason)},
            {"exitCode", exitCode}, {"transportComplete", transportComplete},
            {"allNativeExitCodesSuccessful", allSucceeded}, {"requested", requested},
            {"received", received}, {"successful", successful},
            {"unreceived", requested-received}, {"readOnly", true}, {"atomicSnapshot", false},
            {"responses", std::move(report.Responses)}};
        if (report.SkippedAfterFailure)
            output["skippedAfterFailure"] = report.SkippedAfterFailure;
        auto raw = output.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (raw.size()+1 > OutputCap)
        {
            std::cout << "{\"adapterFormat\":\"inspection-adapter-v1\",\"status\":\"invalid_response\","
                "\"reason\":\"adapter_output_bound\",\"exitCode\":7,\"transportComplete\":false}\n";
            return 7;
        }
        std::cout << raw << '\n';
        std::cout.flush();
        return std::cout ? exitCode : 7;
    }
}
int wmain(int argc, wchar_t** argv)
{
    using namespace BootstrapForge::CLI;
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 7;
    std::size_t requested = 0;
    try
    {
        Require(argc == 3 && std::wstring_view(argv[1]) == L"--workspace", "expected_workspace_argument");
        const std::filesystem::path workspace(argv[2]);
        Require(workspace.is_absolute(), "absolute_workspace_required");
        // Resolve the sibling executable from our actual module path,
        // never a request field, PATH lookup or shell command.
        std::wstring module(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
        Require(length != 0 && length < module.size(), "module_path_unavailable");
        module.resize(length);
        const auto cli = std::filesystem::path(module).parent_path() / L"BootstrapForgeCLI.exe";
        bool stopOnNativeFailure = false;
        const auto requests = Decode(std::cin, stopOnNativeFailure);
        requested = requests.size();
        return Emit(RunInspectionClient(cli, workspace, requests, stopOnNativeFailure), requested);
    }
    catch (const Invalid& error)
    { return Emit({InspectionClientStatus::InvalidRequest, {}, error.Reason}, requested); }
    catch (const nlohmann::json::exception&)
    { return Emit({InspectionClientStatus::InvalidRequest, {}, "invalid_json_or_field_type"}, requested); }
    catch (...)
    { return Emit({InspectionClientStatus::TransportFailed, {}, "adapter_failure"}, requested); }
}
