#include <BootstrapForge/CLI/AgentPersistentLedger.hpp>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <Aclapi.h>
#include <sddl.h>
#endif

namespace BootstrapForge::CLI
{
#ifdef _WIN32
    namespace
    {
        using Json = nlohmann::json;
        using Status = AgentHostClaimStatus;
        constexpr std::size_t MaxRecordBytes = 16384;

        bool Hex(std::string_view value, std::size_t size)
        {
            return value.size() == size &&
                value.find_first_not_of('0') != std::string_view::npos &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                });
        }

        bool Identifier(std::string_view value)
        {
            return !value.empty() && value.size() <= 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
                });
        }

        bool ValidClaim(const AgentHostClaim& c)
        {
            return Hex(c.RequestId, 32) && Identifier(c.Principal) &&
                Identifier(c.WorkspaceAlias) && Hex(c.WorkspaceIdentityBlake3, 64) &&
                Hex(c.JournalDirectoryIdentityBlake3, 64) && Hex(c.ProposalBlake3, 64) &&
                Hex(c.PlanBlake3, 64) &&
                c.JournalFileName == "agent-" + c.RequestId + ".bfjournal";
        }

        Json ClaimFields(const AgentHostClaim& c)
        {
            return {{"schema", 1}, {"requestId", c.RequestId}, {"principal", c.Principal},
                {"workspaceAlias", c.WorkspaceAlias},
                {"workspaceIdentityBlake3", c.WorkspaceIdentityBlake3},
                {"journalDirectoryIdentityBlake3", c.JournalDirectoryIdentityBlake3},
                {"proposalBlake3", c.ProposalBlake3}, {"planBlake3", c.PlanBlake3},
                {"journalFileName", c.JournalFileName}};
        }

        struct Handle final
        {
            HANDLE Value = INVALID_HANDLE_VALUE;
            explicit Handle(HANDLE h) : Value(h) {}
            ~Handle() { if (Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
        };

        struct LocalMemory final
        {
            HLOCAL Value = nullptr;
            ~LocalMemory() { if (Value) LocalFree(Value); }
        };

        bool HostUser(std::vector<std::byte>& bytes)
        {
            HANDLE previous = nullptr;
            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &previous))
            {
                CloseHandle(previous);
                return false;
            }
            if (GetLastError() != ERROR_NO_TOKEN) return false;
            HANDLE raw = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
            Handle token(raw);
            DWORD size = 0;
            GetTokenInformation(token.Value, TokenUser, nullptr, 0, &size);
            if (!size || size > 65536) return false;
            bytes.resize(size);
            return GetTokenInformation(token.Value, TokenUser, bytes.data(), size, &size) != FALSE;
        }

        bool PrivateRecordAcl(HANDLE file)
        {
            std::vector<std::byte> user;
            if (!HostUser(user)) return false;
            PSID host = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
            alignas(DWORD) std::byte system[SECURITY_MAX_SID_SIZE]{};
            DWORD systemSize = sizeof(system);
            if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, system, &systemSize) ||
                EqualSid(host, system)) return false;
            PSID owner = nullptr;
            PACL acl = nullptr;
            PSECURITY_DESCRIPTOR raw = nullptr;
            const auto status = GetSecurityInfo(file, SE_FILE_OBJECT,
                OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                &owner, nullptr, &acl, nullptr, &raw);
            LocalMemory descriptor{raw};
            if (status != ERROR_SUCCESS || !owner || !EqualSid(owner, host) ||
                !acl || !IsValidAcl(acl) || acl->AceCount != 2) return false;
            SECURITY_DESCRIPTOR_CONTROL control{};
            DWORD revision = 0;
            if (!GetSecurityDescriptorControl(raw, &control, &revision) ||
                !(control & SE_DACL_PROTECTED)) return false;
            unsigned hostCount = 0, systemCount = 0;
            for (DWORD i = 0; i < acl->AceCount; ++i)
            {
                void* item = nullptr;
                if (!GetAce(acl, i, &item)) return false;
                const auto* header = static_cast<ACE_HEADER*>(item);
                if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || header->AceFlags != 0 ||
                    header->AceSize < sizeof(ACCESS_ALLOWED_ACE)) return false;
                const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(item);
                PSID sid = const_cast<DWORD*>(&ace->SidStart);
                if (ace->Mask != FILE_ALL_ACCESS || !IsValidSid(sid)) return false;
                if (EqualSid(sid, host)) ++hostCount;
                else if (EqualSid(sid, system)) ++systemCount;
                else return false;
            }
            return hostCount == 1 && systemCount == 1;
        }

        bool MakePrivateRecordDescriptor(LocalMemory& descriptor)
        {
            std::vector<std::byte> user;
            if (!HostUser(user)) return false;
            PSID host = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
            LPWSTR rawSid = nullptr;
            if (!ConvertSidToStringSidW(host, &rawSid)) return false;
            LocalMemory sid{rawSid};
            const std::wstring text = L"O:" + std::wstring(rawSid) +
                L"D:P(A;;FA;;;" + std::wstring(rawSid) + L")(A;;FA;;;SY)";
            PSECURITY_DESCRIPTOR raw = nullptr;
            if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(),
                SDDL_REVISION_1, &raw, nullptr)) return false;
            descriptor.Value = raw;
            return true;
        }

        bool RegularSingleLink(HANDLE h)
        {
            BY_HANDLE_FILE_INFORMATION info{};
            return GetFileType(h) == FILE_TYPE_DISK &&
                GetFileInformationByHandle(h, &info) &&
                !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                info.nNumberOfLinks == 1;
        }

        bool Matches(HANDLE h, std::string_view expected)
        {
            LARGE_INTEGER size{}, start{};
            if (!RegularSingleLink(h) || !GetFileSizeEx(h, &size) ||
                size.QuadPart != static_cast<LONGLONG>(expected.size()) ||
                !SetFilePointerEx(h, start, nullptr, FILE_BEGIN))
                return false;
            std::string actual(expected.size(), '\0');
            DWORD count = 0;
            return ReadFile(h, actual.data(), static_cast<DWORD>(actual.size()), &count, nullptr) &&
                count == actual.size() && actual == expected;
        }

        enum class Presence { Absent, Present, Unknown };

        Presence Exists(const std::filesystem::path& path)
        {
            const auto attrs = GetFileAttributesW(path.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES) return Presence::Present;
            return GetLastError() == ERROR_FILE_NOT_FOUND ? Presence::Absent : Presence::Unknown;
        }

        enum class RecordRead { Absent, Read, Invalid, Unavailable };

        RecordRead ReadRecord(const std::filesystem::path& path, std::string& bytes, bool strict)
        {
            bytes.clear();
            Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (file.Value == INVALID_HANDLE_VALUE)
                return GetLastError() == ERROR_FILE_NOT_FOUND
                    ? RecordRead::Absent : RecordRead::Unavailable;
            LARGE_INTEGER size{};
            if (!RegularSingleLink(file.Value) || (strict && !PrivateRecordAcl(file.Value)) ||
                !GetFileSizeEx(file.Value, &size) ||
                size.QuadPart <= 0 || size.QuadPart > MaxRecordBytes)
                return RecordRead::Invalid;
            std::string actual(static_cast<std::size_t>(size.QuadPart), '\0');
            DWORD count = 0;
            if (!ReadFile(file.Value, actual.data(), static_cast<DWORD>(actual.size()), &count, nullptr) ||
                count != actual.size())
                return RecordRead::Unavailable;
            if (!Matches(file.Value, actual))
                return RecordRead::Unavailable;
            bytes = std::move(actual);
            return RecordRead::Read;
        }

        std::optional<AgentHostClaim> DecodeClaim(const Json& j, std::string_view id)
        {
            AgentHostClaim c{j.at("requestId").get<std::string>(),
                j.at("principal").get<std::string>(), j.at("workspaceAlias").get<std::string>(),
                j.at("workspaceIdentityBlake3").get<std::string>(),
                j.at("journalDirectoryIdentityBlake3").get<std::string>(),
                j.at("proposalBlake3").get<std::string>(), j.at("planBlake3").get<std::string>(),
                j.at("journalFileName").get<std::string>()};
            if (c.RequestId != id || !ValidClaim(c)) return {};
            return c;
        }

        // CREATE_NEW is the cross-process reservation primitive. Once the
        // name exists, even a zero-byte or torn record is never removed.
        Status CreateRecord(const std::filesystem::path& path, std::string_view bytes, bool strict)
        {
            if (bytes.empty() || bytes.size() > MaxRecordBytes)
                return Status::Unavailable;
            LocalMemory descriptor;
            if (strict && !MakePrivateRecordDescriptor(descriptor)) return Status::Unavailable;
            SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor.Value, FALSE};
            Handle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ, strict ? &security : nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH,
                nullptr));
            if (file.Value == INVALID_HANDLE_VALUE)
            {
                const auto error = GetLastError();
                return error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS
                    ? Status::Existing : Status::Unavailable;
            }
            if (!RegularSingleLink(file.Value) || (strict && !PrivateRecordAcl(file.Value)))
                return Status::Unavailable;
            DWORD written = 0;
            if (!WriteFile(file.Value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
                written != bytes.size() || !FlushFileBuffers(file.Value) ||
                !Matches(file.Value, bytes) || (strict && !PrivateRecordAcl(file.Value)))
                return Status::Unavailable;
            return Status::Claimed;
        }

        bool WithBinding(const AgentLedgerBinding& binding,
            const std::function<bool()>& work)
        {
            if (!Hex(binding.Identity.WorkspaceIdentityBlake3, 64) ||
                !Hex(binding.Identity.JournalDirectoryIdentityBlake3, 64))
                return false;
            return Infrastructure::Generation::WithPinnedEditDirectories(
                binding.Root, binding.RecordsDirectory, [&](const auto& current) {
                    return current.WorkspaceIdentityBlake3 == binding.Identity.WorkspaceIdentityBlake3 &&
                        current.JournalDirectoryIdentityBlake3 == binding.Identity.JournalDirectoryIdentityBlake3 &&
                        work();
                });
        }

        std::string OutcomeName(AgentHostOutcome outcome)
        {
            switch (outcome)
            {
            case AgentHostOutcome::Completed: return "completed";
            case AgentHostOutcome::Rejected: return "rejected";
            case AgentHostOutcome::NeedsInspection: return "needs_inspection";
            }
            return "needs_inspection";
        }
    }
#endif

    AgentLedgerInspection InspectPersistentAgentRequest(
        const AgentLedgerBinding& binding, std::string_view requestId)
    {
        using State = AgentLedgerInspectionState;
        AgentLedgerInspection result;
#ifdef _WIN32
        if (!Hex(requestId, 32)) return result;
        try
        {
            const bool inspected = WithBinding(binding, [&] {
                const std::string id(requestId);
                std::string claimBytes, outcomeBytes;
                const auto claimRead = ReadRecord(binding.RecordsDirectory / (id + ".claim"), claimBytes, binding.RequirePrivateRecordAcl);
                const auto outcomeRead = ReadRecord(binding.RecordsDirectory / (id + ".outcome"), outcomeBytes, binding.RequirePrivateRecordAcl);
                if (claimRead == RecordRead::Unavailable || outcomeRead == RecordRead::Unavailable)
                    return false;
                if (claimRead == RecordRead::Absent && outcomeRead == RecordRead::Absent)
                {
                    result.State = State::Absent;
                    return true;
                }
                result.State = State::InvalidRecord;
                if (claimRead != RecordRead::Read) return true;
                // Only canonical flat records produced by this ledger are
                // accepted; round-trip byte equality rejects duplicate keys,
                // extra fields, trailing data and alternate representations.
                const auto parse = [](const std::string& bytes) {
                    return Json::parse(bytes, [](int depth, Json::parse_event_t, Json&) {
                        if (depth > 2) throw std::runtime_error("record nesting");
                        return true;
                    });
                };
                try
                {
                    const auto claim = DecodeClaim(parse(claimBytes), id);
                    if (!claim || ClaimFields(*claim).dump() != claimBytes)
                        return true;
                    if (outcomeRead == RecordRead::Absent)
                    {
                        result.Claim = claim;
                        result.State = State::ClaimOnly;
                        return true;
                    }
                    if (outcomeRead != RecordRead::Read) return true;
                    const auto data = parse(outcomeBytes);
                    auto expected = ClaimFields(*claim);
                    const auto outcome = data.at("outcome").get<std::string>();
                    const auto diagnostic = data.at("diagnostic").get<std::string>();
                    const auto fingerprint = data.at("journalFingerprint").get<std::string>();
                    if (diagnostic.size() > 256 || (!fingerprint.empty() && !Hex(fingerprint, 64)))
                        return true;
                    expected["outcome"] = outcome;
                    expected["diagnostic"] = diagnostic;
                    expected["journalFingerprint"] = fingerprint;
                    for (const auto* key : {"nativeCallInvoked", "outcomeUncertain",
                        "nativeCompleted", "workspaceChanged", "journalPublished", "journalVerified"})
                    {
                        if (!data.at(key).is_boolean()) return true;
                        expected[key] = data.at(key);
                    }
                    if (expected.dump() != outcomeBytes) return true;
                    const bool invoked = data.at("nativeCallInvoked").get<bool>();
                    const bool uncertain = data.at("outcomeUncertain").get<bool>();
                    const bool completed = data.at("nativeCompleted").get<bool>();
                    const bool changed = data.at("workspaceChanged").get<bool>();
                    const bool published = data.at("journalPublished").get<bool>();
                    const bool verified = data.at("journalVerified").get<bool>();
                    if ((!invoked && (completed || changed || published || verified)) ||
                        (verified && (!published || fingerprint.empty())))
                        return true;
                    State state = State::InvalidRecord;
                    if (outcome == "completed" && invoked && completed && changed &&
                        published && verified && !uncertain)
                        state = State::Completed;
                    else if (outcome == "rejected" && !completed && !changed && !published &&
                        !verified && !uncertain)
                        state = State::Rejected;
                    else if (outcome == "needs_inspection")
                        state = State::NeedsInspection;
                    if (state == State::InvalidRecord) return true;
                    result = {state, claim, diagnostic, fingerprint, changed, published, verified};
                    return true;
                }
                catch (...) { return true; }
            });
            if (!inspected) return {};
        }
        catch (...) { return {}; }
#else
        static_cast<void>(binding);
        static_cast<void>(requestId);
#endif
        return result;
    }

    AgentHostLedger MakePersistentAgentLedger(AgentLedgerBinding binding)
    {
#ifdef _WIN32
        return {
            [binding](const AgentHostClaim& claim) {
                try
                {
                    if (!ValidClaim(claim)) return Status::Unavailable;
                    Status status = Status::Unavailable;
                    WithBinding(binding, [&] {
                        const auto outcome = binding.RecordsDirectory / (claim.RequestId + ".outcome");
                        const auto presence = Exists(outcome);
                        if (presence != Presence::Absent)
                        {
                            status = presence == Presence::Present ? Status::Existing : Status::Unavailable;
                            return true;
                        }
                        status = CreateRecord(binding.RecordsDirectory / (claim.RequestId + ".claim"),
                            ClaimFields(claim).dump(), binding.RequirePrivateRecordAcl);
                        return true;
                    });
                    return status;
                }
                catch (...) { return Status::Unavailable; }
            },
            [binding](const AgentHostClaim& claim, AgentHostOutcome outcome,
                const DelegatedEditExecutionReport& result) {
                try
                {
                    if (!ValidClaim(claim)) return false;
                    return WithBinding(binding, [&] {
                        const auto expected = ClaimFields(claim).dump();
                        Handle record(CreateFileW(
                            (binding.RecordsDirectory / (claim.RequestId + ".claim")).c_str(),
                            GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
                        if (record.Value == INVALID_HANDLE_VALUE ||
                            (binding.RequirePrivateRecordAcl && !PrivateRecordAcl(record.Value)) ||
                            !Matches(record.Value, expected))
                            return false;
                        auto data = ClaimFields(claim);
                        data["outcome"] = OutcomeName(outcome);
                        data["diagnostic"] = result.DiagnosticCode.substr(0, 256);
                        data["nativeCallInvoked"] = result.NativeCallInvoked;
                        data["outcomeUncertain"] = result.OutcomeUncertain;
                        data["nativeCompleted"] = result.Native && result.Native->Completed;
                        data["workspaceChanged"] = result.Native && result.Native->WorkspaceChanged;
                        data["journalPublished"] = result.Native && result.Native->JournalPublished;
                        data["journalVerified"] = result.Native && result.Native->JournalVerified;
                        data["journalFingerprint"] = result.Native
                            ? result.Native->JournalFingerprint.substr(0, 64) : std::string{};
                        return CreateRecord(binding.RecordsDirectory / (claim.RequestId + ".outcome"),
                            data.dump(), binding.RequirePrivateRecordAcl) == Status::Claimed;
                    });
                }
                catch (...) { return false; }
            }};
#else
        static_cast<void>(binding);
        return {[](const auto&) { return AgentHostClaimStatus::Unavailable; },
            [](const auto&, auto, const auto&) { return false; }};
#endif
    }
}
