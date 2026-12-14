#include "InspectionSession.hpp"
#include "SessionDeadline.hpp"
#include "SessionSymbolCache.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <istream>
#include <ostream>
#include <set>
#include <sstream>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    namespace
    {
        using Json = nlohmann::ordered_json;
        constexpr std::size_t Frames = 64, FrameBytes = 64 * 1024,
            ReadCap = 64 * 1024 * 1024, OutputCap = 4 * 1024 * 1024,
            RequestRead = 4 * 1024 * 1024, RequestOutput = 128 * 1024;
        struct Invalid {};
        void Require(bool ok) { if (!ok) throw Invalid{}; }
        CliResult Code(CliExitCode code)
        {
            CliResult result; result.Code = code; return result;
        }
        std::vector<std::string> Args(const Json& value)
        {
            Require(value.is_array() && !value.empty() && value.size() <= 64);
            std::vector<std::string> args;
            for (const auto& item : value)
            {
                auto token = item.get<std::string>();
                Require(!token.empty() && token.size() <= 1024 &&
                    std::none_of(token.begin(), token.end(), [](unsigned char c) {
                        return c < 32 || c == 127;
                    }));
                args.push_back(std::move(token));
            }
            return args;
        }
        bool Allowed(const std::vector<std::string>& args)
        {
            static const std::set<std::string> operations = {"tree", "list", "stat",
                "read", "batch-stat", "batch-read", "search", "symbols", "overview",
                "extract", "edit-prepare", "index"};
            static const std::set<std::string> flags = {"--hash", "--compact", "--ignore-case", "--fresh-index", "--adaptive"};
            static const std::set<std::string> values = {"--path", "--query", "--include",
                "--exclude", "--max-depth", "--max-entries", "--max-files",
                "--max-file-bytes", "--max-hash-bytes", "--max-results", "--context-lines",
                "--max-return-bytes", "--start-line", "--end-line", "--jobs", "--index-baseline", "--expect-persistent-index"};
            if (!operations.contains(args.front())) return false;
            bool baseline=false, expected=false;
            for (std::size_t i = 1; i < args.size(); ++i)
            {
                if (args[i]=="--index-baseline") {if(baseline) return false;baseline=true;}
                if (args[i]=="--expect-persistent-index") {if(expected) return false;expected=true;}
                if (flags.contains(args[i])) continue;
                if (!values.contains(args[i]) || ++i == args.size() || args[i].starts_with("-"))
                    return false;
            }
            return baseline==expected&&(!baseline||args.front()=="index");
        }
        struct Request
        {
            std::vector<std::string> Arguments;
            std::string MixedInput;
            std::size_t ReadBytes = RequestRead, OutputBytes = RequestOutput;
        };
        Request Decode(const std::string& line, std::size_t id)
        {
            Require(!line.empty() && !line.starts_with("\xef\xbb\xbf") && line.find('\0') == line.npos);
            std::vector<std::set<std::string>> keys;
            std::size_t events = 0;
            const auto frame = Json::parse(line, [&](int depth, Json::parse_event_t event, Json& value) {
                Require(depth <= 6 && ++events <= 2048);
                if (event == Json::parse_event_t::object_start) keys.emplace_back();
                else if (event == Json::parse_event_t::object_end) keys.pop_back();
                else if (event == Json::parse_event_t::key)
                    Require(keys.back().insert(value.get<std::string>()).second);
                return true;
            });
            Require(frame.is_object() && frame.at("id").is_number_unsigned() && frame.at("id") == id);
            const bool mixed = frame.contains("items");
            Require(mixed != frame.contains("args"));
            for (const auto& field : frame.items())
                Require(field.key() == "id" || field.key() == "readBytes" ||
                    field.key() == "outputBytes" || field.key() == (mixed ? "items" : "args") ||
                    (mixed && field.key() == "compact"));
            Request result;
            const auto quota = [&](const char* key, std::size_t minimum, std::size_t maximum) {
                if (!frame.contains(key)) return maximum;
                const auto& v = frame.at(key);
                Require(v.is_number_unsigned() && v.get<std::uint64_t>() >= minimum &&
                    v.get<std::uint64_t>() <= maximum);
                return v.get<std::size_t>();
            };
            result.ReadBytes = quota("readBytes", 4, RequestRead);
            result.OutputBytes = quota("outputBytes", 4096, RequestOutput);
            if (mixed)
            {
                const auto& items = frame.at("items");
                Require(items.is_array() && !items.empty() && items.size() <= 16);
                // Validate shape here; native mixed-inspect independently
                // rejects disallowed children and reports them in order.
                for (const auto& item : items) static_cast<void>(Args(item));
                result.Arguments = {"mixed-inspect"};
                if (frame.contains("compact"))
                {
                    Require(frame.at("compact").is_boolean());
                    if (frame.at("compact") == true) result.Arguments.push_back("--compact");
                }
                result.MixedInput = Json{{"schemaVersion", 1}, {"items", items}}.dump();
                Require(result.MixedInput.size() <= FrameBytes);
            }
            else result.Arguments = Args(frame.at("args"));
            return result;
        }
    }

    CliResult RunInspectionSessionV2(const std::filesystem::path& workspace,
        std::istream& input, std::ostream& output)
    {
        const auto utf = workspace.generic_u8string();
        const std::string workspaceArgument(utf.begin(), utf.end());
        SessionSymbolCache cache;
        SessionSymbolCacheBinding cacheBinding(cache);
        std::size_t reserved = 0, sent = 0, received = 0, dispatched = 0, processed = 0;
        const auto resources = [&] {
            return Json{{"framesConsumed", processed}, {"requestsDispatched", dispatched},
                {"inputBytes", received}, {"outputBytesBeforeFrame", sent},
                {"readBytesReserved", reserved}, {"readBytesRemaining", ReadCap - reserved},
                {"indexCacheRecords", cache.RecordsUsed()}, {"indexCacheChargedBytes", cache.BytesUsed()}};
        };
        const auto send = [&](Json message) {
            message["resources"] = resources();
            const auto bytes = message.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
            if (bytes.size() > OutputCap - sent) return false;
            output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            output.flush();
            if (!output) return false;
            sent += bytes.size();
            return true;
        };
        const auto close = [&](const char* reason, CliExitCode code) {
            return Code(send({{"status", "closed"}, {"reason", reason}}) ? code :
                CliExitCode::FilesystemFailure);
        };
        ArmSessionDeadline(SessionDeadline::Request);
        if (!send({{"sessionFormat", "inspection-session-v2"}, {"status", "ready"},
            {"maxFrames", Frames}, {"maxFrameBytes", FrameBytes},
            {"maxReadBytesPerRequest", RequestRead}, {"maxOutputBytesPerRequest", RequestOutput},
            {"maxSessionReadBytes", ReadCap}, {"maxSessionOutputBytes", OutputCap},
            {"processDeadlinesEnforced", ActiveSessionDeadline != nullptr},
            {"idleDeadlineMs", 5000}, {"requestDeadlineMs", 30000},
            {"lifetimeDeadlineMs", 120000}})) return Code(CliExitCode::FilesystemFailure);
        for (std::size_t id = 1; id <= Frames; ++id)
        {
            if (OutputCap - sent < 8192) return close("output_budget", CliExitCode::Success);
            ArmSessionDeadline(SessionDeadline::Idle);
            std::string line;
            char c;
            bool newline = false;
            while (input.get(c))
            {
                ++received;
                if (c == '\n') { newline = true; break; }
                if (line.size() == FrameBytes)
                    return close("invalid_frame", CliExitCode::InvalidArguments);
                line.push_back(c);
            }
            if (!newline)
            {
                if (input.eof() && line.empty()) return Code(CliExitCode::Success);
                return close("invalid_frame", CliExitCode::InvalidArguments);
            }
            ++processed;
            ArmSessionDeadline(SessionDeadline::Request);
            Request request;
            try { request = Decode(line, id); }
            catch (...)
            {
                if (!send({{"id", id}, {"status", "rejected"}, {"reason", "invalid_request"}}))
                    return Code(CliExitCode::FilesystemFailure);
                continue;
            }
            if (request.Arguments == std::vector<std::string>{"close"} ||
                request.Arguments == std::vector<std::string>{"cancel"})
                return Code(send({{"id", id}, {"status", "closed"}, {"reason",
                    request.Arguments.front() == "cancel" ? "cancelled_between_requests" : "requested"}})
                    ? CliExitCode::Success : CliExitCode::FilesystemFailure);
            if (request.MixedInput.empty() && !Allowed(request.Arguments))
            {
                if (!send({{"id", id}, {"status", "rejected"}, {"reason", "operation_or_option_denied"}}))
                    return Code(CliExitCode::FilesystemFailure);
                continue;
            }
            if (request.ReadBytes > ReadCap - reserved)
            {
                if (!send({{"id", id}, {"status", "rejected"}, {"reason", "read_budget"}}))
                    return Code(CliExitCode::FilesystemFailure);
                continue;
            }
            // Charge full reservation before dispatch, including failures.
            reserved += request.ReadBytes;
            ++dispatched;
            const auto outputLimit = std::min(request.OutputBytes, OutputCap - sent - 2048);
            auto args = std::move(request.Arguments);
            args.insert(args.end(), {"--workspace", workspaceArgument, "--json",
                "--max-total-bytes", std::to_string(request.ReadBytes),
                "--max-output-bytes", std::to_string(outputLimit)});
            std::istringstream childInput(request.MixedInput);
            std::ostringstream response, error;
            const auto result = CliApplication{}.Run(args, childInput, response, error, false);
            try
            {
                const auto raw = response.str();
                Require(raw.size() <= outputLimit);
                const auto body = Json::parse(raw);
                Require(body.at("workspaceChanged") == false && body.at("approvalRequired") == false &&
                    body.at("exitCode") == static_cast<int>(result.Code));
                if (!send({{"id", id}, {"status", "result"}, {"result", body}}))
                    return Code(CliExitCode::FilesystemFailure);
            }
            catch (...) { return close("invalid_response", CliExitCode::InternalFailure); }
        }
        return close("frame_limit", CliExitCode::Success);
    }
}
