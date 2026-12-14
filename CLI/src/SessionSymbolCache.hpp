#pragma once

#include "CppSymbolCandidates.hpp"
#include <chrono>
#include <cstdint>
#include <utility>
#include <map>
#include <string>
#include <string_view>

namespace BootstrapForge::CLI::Details
{
    // Request-local thread binding to a session-owned, process-generated
    // discovery cache. Never accepts caller-supplied candidate records.
    class SessionSymbolCache final
    {
    public:
        static constexpr std::size_t MaxBytes = 2u * 1024u * 1024u;
        static constexpr std::size_t MaxRecords = 128;
        static constexpr std::size_t MaxCandidates = 1000;
        struct Record
        {
            std::string Digest;
            std::size_t SourceBytes = 0;
            std::int64_t ScannedUnixSeconds = 0;
            std::chrono::steady_clock::time_point Created;
            std::vector<CppSymbolCandidate> Symbols;
            std::size_t Charge = 0;
        };
        const Record* Find(const std::string& key, std::string_view digest,
            std::size_t size, std::size_t limit) const
        {
            const auto it = Records.find(key);
            if (it == Records.end()) return nullptr;
            const auto& record = it->second;
            return record.Digest == digest && record.SourceBytes == size &&
                record.Symbols.size() <= limit &&
                std::chrono::steady_clock::now() - record.Created <= std::chrono::seconds(120)
                ? &record : nullptr;
        }
        void Store(const std::string& key, std::string_view digest,
            std::size_t size, std::int64_t scanned, const std::vector<CppSymbolCandidate>& symbols)
        {
            // Conservative retained payload estimate including container
            // overhead and dynamic strings; not an exact RSS measurement.
            std::size_t charge = 512 + key.size() + digest.size();
            for (const auto& candidate : symbols)
                charge += 256 + candidate.Name.size() + candidate.Kind.size();
            if (charge > MaxBytes || symbols.size() > MaxCandidates) return;
            Erase(key);
            if (Records.size() >= MaxRecords || Bytes > MaxBytes - charge ||
                Candidates > MaxCandidates - symbols.size())
            {
                // Deterministic bounded eviction, no timestamp-based trust.
                Records.clear(); Bytes = 0; Candidates = 0;
            }
            Record record{std::string(digest), size, scanned,
                std::chrono::steady_clock::now(), symbols, charge};
            Records.emplace(key, std::move(record));
            Bytes += charge;
            Candidates += symbols.size();
        }
        void Erase(const std::string& key)
        {
            const auto it = Records.find(key);
            if (it == Records.end()) return;
            Bytes -= it->second.Charge;
            Candidates -= it->second.Symbols.size();
            Records.erase(it);
        }
        std::size_t BytesUsed() const noexcept { return Bytes; }
        std::size_t RecordsUsed() const noexcept { return Records.size(); }
    private:
        std::map<std::string, Record> Records;
        std::size_t Bytes = 0, Candidates = 0;
    };
    inline thread_local SessionSymbolCache* ActiveSessionSymbolCache = nullptr;
    class SessionSymbolCacheBinding final
    {
        SessionSymbolCache* Previous = ActiveSessionSymbolCache;
    public:
        explicit SessionSymbolCacheBinding(SessionSymbolCache& cache)
        { ActiveSessionSymbolCache = &cache; }
        ~SessionSymbolCacheBinding() { ActiveSessionSymbolCache = Previous; }
        SessionSymbolCacheBinding(const SessionSymbolCacheBinding&) = delete;
        SessionSymbolCacheBinding& operator=(const SessionSymbolCacheBinding&) = delete;
    };
}
