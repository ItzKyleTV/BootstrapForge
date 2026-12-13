#include <BootstrapForge/CLI/AgentStorageQualification.hpp>

#include <algorithm>
#include <set>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <Aclapi.h>
#endif

namespace BootstrapForge::CLI
{
#ifdef _WIN32
    namespace
    {
        struct Handle
        {
            HANDLE Value;
            ~Handle() { if (Value && Value != INVALID_HANDLE_VALUE) CloseHandle(Value); }
        };
        struct Descriptor
        {
            PSECURITY_DESCRIPTOR Value = nullptr;
            ~Descriptor() { if (Value) LocalFree(Value); }
        };
        bool Identifier(std::string_view value)
        {
            return !value.empty() && value.size() <= 64 &&
                std::all_of(value.begin(), value.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
                });
        }
        bool Same(const Infrastructure::Generation::PinnedEditDirectories& a,
            const Infrastructure::Generation::PinnedEditDirectories& b)
        {
            return a.WorkspaceIdentityBlake3 == b.WorkspaceIdentityBlake3 &&
                a.JournalDirectoryIdentityBlake3 == b.JournalDirectoryIdentityBlake3;
        }
        bool PrivateDirectoryAcl(const std::filesystem::path& path, PSID host, PSID system)
        {
            Handle file{CreateFileW(path.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
            if (file.Value == INVALID_HANDLE_VALUE) return false;
            FILE_ATTRIBUTE_TAG_INFO tag{};
            if (!GetFileInformationByHandleEx(file.Value, FileAttributeTagInfo, &tag, sizeof(tag)) ||
                !(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                return false;
            PSID owner = nullptr;
            PACL dacl = nullptr;
            Descriptor descriptor;
            if (GetSecurityInfo(file.Value, SE_FILE_OBJECT,
                OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                &owner, nullptr, &dacl, nullptr, &descriptor.Value) != ERROR_SUCCESS ||
                !owner || !EqualSid(owner, host) || !dacl || !IsValidAcl(dacl))
                return false;
            SECURITY_DESCRIPTOR_CONTROL control{};
            DWORD revision = 0;
            if (!GetSecurityDescriptorControl(descriptor.Value, &control, &revision) ||
                !(control & SE_DACL_PROTECTED))
                return false;
            // Only explicit, ordinary full-control grants with object and
            // container inheritance. No inherited, callback or unknown ACEs.
            unsigned hostCount = 0, systemCount = 0;
            for (DWORD i = 0; i < dacl->AceCount; ++i)
            {
                void* raw = nullptr;
                if (!GetAce(dacl, i, &raw)) return false;
                const auto* header = static_cast<ACE_HEADER*>(raw);
                if (header->AceType != ACCESS_ALLOWED_ACE_TYPE ||
                    header->AceFlags != (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE) ||
                    header->AceSize < sizeof(ACCESS_ALLOWED_ACE))
                    return false;
                const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
                if (ace->Mask != FILE_ALL_ACCESS) return false;
                PSID sid = const_cast<DWORD*>(&ace->SidStart);
                if (!IsValidSid(sid)) return false;
                if (EqualSid(sid, host)) ++hostCount;
                else if (EqualSid(sid, system)) ++systemCount;
                else return false;
            }
            return hostCount == 1 && systemCount == 1;
        }
    }
#endif

    AgentStorageStatus QualifyAgentHostStorage(const AgentLedgerBinding& binding,
        std::span<const AgentWorkspaceBinding> ownerRegistry)
    {
        using Status = AgentStorageStatus;
#ifdef _WIN32
        using namespace Infrastructure::Generation;
        try
        {
            if (ownerRegistry.empty() || ownerRegistry.size() > 64 ||
                !binding.Root.is_absolute() || !binding.RecordsDirectory.is_absolute() ||
                binding.Root == binding.RecordsDirectory)
                return Status::InvalidConfiguration;
            std::set<std::pair<std::string, std::string>> entries;
            std::vector<std::filesystem::path> roots;
            for (const auto& entry : ownerRegistry)
            {
                if (!Identifier(entry.Principal) || !Identifier(entry.Alias) ||
                    !entry.Workspace.is_absolute() || !entry.JournalDirectory.is_absolute() ||
                    !entries.emplace(entry.Principal, entry.Alias).second)
                    return Status::InvalidConfiguration;
                roots.push_back(entry.Workspace);
            }
            HANDLE impersonation = nullptr;
            if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &impersonation))
            {
                CloseHandle(impersonation);
                return Status::InvalidConfiguration;
            }
            if (GetLastError() != ERROR_NO_TOKEN) return Status::Unavailable;
            HANDLE rawToken = nullptr;
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken))
                return Status::Unavailable;
            Handle token{rawToken};
            DWORD size = 0;
            GetTokenInformation(token.Value, TokenUser, nullptr, 0, &size);
            if (size == 0 || size > 65536) return Status::Unavailable;
            std::vector<std::byte> user(size);
            if (!GetTokenInformation(token.Value, TokenUser, user.data(), size, &size))
                return Status::Unavailable;
            const auto host = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
            alignas(DWORD) std::byte system[SECURITY_MAX_SID_SIZE]{};
            DWORD systemSize = sizeof(system);
            if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, system, &systemSize) ||
                EqualSid(host, system))
                return Status::InvalidConfiguration;

            Status status = Status::WorkspaceOverlapOrUnavailable;
            const bool qualified = WithDisjointPinnedDirectoryTrees(binding.Root, roots, [&] {
                status = Status::DirectoryIdentityDenied;
                for (const auto& entry : ownerRegistry)
                    if (!WithPinnedEditDirectories(entry.Workspace, entry.JournalDirectory,
                        [&](const auto& current) { return Same(entry.Identity, current); }))
                        return false;
                return WithPinnedEditDirectories(binding.Root, binding.RecordsDirectory,
                    [&](const auto& current) {
                        if (!Same(binding.Identity, current)) return false;
                        status = Status::PrivateAclDenied;
                        if (!PrivateDirectoryAcl(binding.Root, host, system) ||
                            !PrivateDirectoryAcl(binding.RecordsDirectory, host, system))
                            return false;
                        status = Status::Ready;
                        return true;
                    });
            });
            return qualified ? Status::Ready : status;
        }
        catch (...) { return Status::Unavailable; }
#else
        static_cast<void>(binding);
        static_cast<void>(ownerRegistry);
        return Status::Unavailable;
#endif
    }
}
