#include "InspectionSession.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdint>
#include <istream>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    namespace
    {
        using Json = nlohmann::ordered_json;
        constexpr std::size_t MaximumFrames = 64;
        constexpr std::size_t MaximumFrameBytes = 16 * 1024;
        constexpr std::size_t RequestReadBytes = 4 * 1024 * 1024;
        constexpr std::size_t RequestOutputBytes = 128 * 1024;
        enum class FrameState { Ready, End, Invalid };

        FrameState ReadFrame(std::istream& input, std::string& line)
        {
            line.clear();
            char c;
            while (input.get(c))
            {
                if (c == '\n') return FrameState::Ready;
                if (line.size() == MaximumFrameBytes) return FrameState::Invalid;
                line.push_back(c);
            }
            return input.eof() && line.empty() ? FrameState::End : FrameState::Invalid;
        }
        bool Send(std::ostream& output, const Json& message)
        {
            output << message.dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
            output.flush();
            return static_cast<bool>(output);
        }
        bool Decode(const std::string& line, std::size_t expected,
            std::vector<std::string>& args)
        {
            try
            {
                if (line.empty() || line.find('\0') != line.npos ||
                    line.starts_with("\xef\xbb\xbf")) return false;
                struct Invalid {};
                std::vector<std::set<std::string>> keys;
                std::size_t events = 0;
                const auto frame = Json::parse(line, [&](int depth, Json::parse_event_t event, Json& value) {
                    if (depth > 4 || ++events > 256) throw Invalid{};
                    if (event == Json::parse_event_t::object_start) keys.emplace_back();
                    else if (event == Json::parse_event_t::object_end) keys.pop_back();
                    else if (event == Json::parse_event_t::key &&
                        !keys.back().insert(value.get<std::string>()).second) throw Invalid{};
                    return true;
                });
                if (!frame.is_object() || frame.size() != 2 ||
                    !frame.at("id").is_number_unsigned() || frame.at("id") != expected ||
                    !frame.at("args").is_array() || frame.at("args").empty() ||
                    frame.at("args").size() > 64) return false;
                for (const auto& item : frame.at("args"))
                {
                    const auto value = item.get<std::string>();
                    if (value.empty() || value.size() > 1024 ||
                        std::any_of(value.begin(), value.end(), [](unsigned char c) {
                            return c < 32 || c == 127;
                        })) return false;
                    args.push_back(value);
                }
                return true;
            }
            catch (...) { return false; }
        }
        bool Allowed(const std::vector<std::string>& args)
        {
            static const std::set<std::string> operations = {"tree", "list", "stat",
                "read", "batch-stat", "batch-read", "search", "symbols", "overview", "extract"};
            static const std::set<std::string> flags = {"--hash", "--compact", "--ignore-case"};
            static const std::set<std::string> values = {"--path", "--query", "--include",
                "--exclude", "--max-depth", "--max-entries", "--max-files",
                "--max-file-bytes", "--max-hash-bytes", "--max-results", "--context-lines",
                "--max-return-bytes", "--start-line", "--end-line", "--jobs"};
            if (!operations.contains(args.front())) return false;
            for (std::size_t i = 1; i < args.size(); ++i)
            {
                if (flags.contains(args[i])) continue;
                if (!values.contains(args[i]) || ++i == args.size() ||
                    args[i].starts_with("-")) return false;
            }
            return true;
        }
        CliResult Result(CliExitCode code)
        {
            CliResult result;
            result.Code = code;
            return result;
        }
    }

    CliResult RunInspectionSession(const std::filesystem::path& workspace,
        std::istream& input, std::ostream& output)
    {
        // No caller-controlled command line or approval input is forwarded
        // to a shell. Each frame invokes the same read-only CLI implementation.
        const auto utf = workspace.generic_u8string();
        const std::string workspaceArgument(utf.begin(), utf.end());
        if (!Send(output, {{"sessionFormat", "inspection-session-v1"}, {"status", "ready"},
            {"maxFrames", MaximumFrames}, {"maxFrameBytes", MaximumFrameBytes},
            {"maxReadBytesPerRequest", RequestReadBytes}, {"maxOutputBytesPerRequest", RequestOutputBytes}}))
            return Result(CliExitCode::FilesystemFailure);
        for (std::size_t id = 1; id <= MaximumFrames; ++id)
        {
            std::string line;
            const auto state = ReadFrame(input, line);
            if (state == FrameState::End) return Result(CliExitCode::Success);
            if (state == FrameState::Invalid)
            {
                Send(output, {{"status", "closed"}, {"reason", "invalid_frame"}});
                return Result(CliExitCode::InvalidArguments);
            }
            std::vector<std::string> args;
            if (!Decode(line, id, args))
            {
                if (!Send(output, {{"id", id}, {"status", "rejected"}, {"reason", "invalid_request"}}))
                    return Result(CliExitCode::FilesystemFailure);
                continue;
            }
            if (args == std::vector<std::string>{"close"})
            {
                return Result(Send(output, {{"id", id}, {"status", "closed"}, {"reason", "requested"}})
                    ? CliExitCode::Success : CliExitCode::FilesystemFailure);
            }
            if (!Allowed(args))
            {
                if (!Send(output, {{"id", id}, {"status", "rejected"}, {"reason", "operation_or_option_denied"}}))
                    return Result(CliExitCode::FilesystemFailure);
                continue;
            }
            args.insert(args.end(), {"--workspace", workspaceArgument, "--json",
                "--max-total-bytes", std::to_string(RequestReadBytes),
                "--max-output-bytes", std::to_string(RequestOutputBytes)});
            std::istringstream noInput;
            std::ostringstream response, error;
            const auto result = CliApplication{}.Run(args, noInput, response, error, false);
            const auto raw = response.str();
            try
            {
                if (raw.size() > RequestOutputBytes) throw std::runtime_error("response limit");
                const auto body = Json::parse(raw);
                if (body.at("workspaceChanged") != false ||
                    body.at("approvalRequired") != false ||
                    body.at("exitCode") != static_cast<int>(result.Code))
                    throw std::runtime_error("unexpected response");
                if (!Send(output, {{"id", id}, {"status", "result"}, {"result", body}}))
                    return Result(CliExitCode::FilesystemFailure);
            }
            catch (...)
            {
                // No uncertain response is delivered as a successful result.
                Send(output, {{"id", id}, {"status", "closed"}, {"reason", "invalid_response"}});
                return Result(CliExitCode::InternalFailure);
            }
        }
        return Result(Send(output, {{"status", "closed"}, {"reason", "frame_limit"}})
            ? CliExitCode::Success : CliExitCode::FilesystemFailure);
    }
}
