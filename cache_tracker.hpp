#pragma once

#include "node_pool.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace xsp {

// Tracks per-file domestic cache miss watermark & best-known node per region chunk
class CacheTracker {
public:
    static constexpr int64_t kChunkSize = 256LL * 1024 * 1024; // 256 MB region bucket
    static constexpr int64_t kReprobeIntervalBytes = 4LL * 1024 * 1024 * 1024; // Silent bg reprobe every 4GB
    static constexpr auto kReprobeIntervalTime = std::chrono::minutes(2);       // or every 2 minutes

    struct FileState {
        // Offset at or above which domestic tiers (T1-T3) all missed
        int64_t domestic_miss_floor = -1;
        std::chrono::steady_clock::time_point last_domestic_probe{};
        // Best working node for a given 256MB chunk
        std::unordered_map<int64_t, Node> chunk_best_node;
        // Last offset where we ran a domestic probe
        int64_t last_reprobe_offset = -1;
        bool bg_probe_running = false;
        bool fg_domestic_probing = false; // Single-flight guard: at most 1 foreground conn probes domestic at once
        Node last_global_node;
    };

    // Decide which tier to start trying for (path, offset) — never stalls live connections for reprobe!
    Tier recommended_start_tier(const std::string& path, int64_t offset, Node* cached_node_out) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(path);
        if (it == files_.end()) return Tier::Tier1_LocalSameIsp;

        auto& st = it->second;
        int64_t chunk = (offset >= 0) ? (offset / kChunkSize) : 0;

        auto cit = st.chunk_best_node.find(chunk);
        if (cit != st.chunk_best_node.end()) {
            if (cached_node_out) *cached_node_out = cit->second;
            return cit->second.tier;
        }

        // If domestic tiers already missed at/below this offset, keep live downloads fast on Tier 4
        if (st.domestic_miss_floor >= 0 && offset >= st.domestic_miss_floor) {
            return Tier::Tier4_GlobalFallback;
        }

        return Tier::Tier1_LocalSameIsp;
    }

    // Returns true at most once per 2 min or 4 GB (with at most 1 background probe in flight per file)
    bool try_begin_bg_reprobe(const std::string& path, int64_t offset) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(path);
        if (it == files_.end()) return false;
        auto& st = it->second;
        if (st.bg_probe_running) return false;
        if (st.domestic_miss_floor < 0 || offset < st.domestic_miss_floor) return false;

        auto now = std::chrono::steady_clock::now();
        bool due_time = (now - st.last_domestic_probe) >= kReprobeIntervalTime;
        bool due_bytes = (st.last_reprobe_offset >= 0 && (offset - st.last_reprobe_offset) >= kReprobeIntervalBytes);
        if (!due_time && !due_bytes) return false;

        st.bg_probe_running = true;
        st.last_domestic_probe = now;
        st.last_reprobe_offset = offset;
        return true;
    }

    void end_bg_reprobe(const std::string& path) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(path);
        if (it != files_.end()) it->second.bg_probe_running = false;
    }

    enum class FgProbeAction {
        ProbeDomestic,   // This connection owns the single-flight domestic probe
        UseCached,       // Another connection just finished probing and populated cached_node_out
        UseGlobal,       // Domestic already missed at/below this offset -> use T4 Global
        UseGlobalNoCache // Probe still running after wait timeout -> use T4 once without overwriting cache
    };

    // Single-flight coordinator: 1 connection probes domestic while concurrent siblings briefly wait
    // and share the winning T1/T2/T3/T4 node — zero thundering herd, zero premature T4 cache poisoning!
    // NOTE: Never hold a reference into files_ across cv_.wait_for() because clear() may erase entries!
    FgProbeAction acquire_or_wait_fg_probe(const std::string& path, int64_t offset, Node* cached_node_out) {
        std::unique_lock<std::mutex> lk(mu_);
        int64_t chunk = (offset >= 0) ? (offset / kChunkSize) : 0;

        auto check_ready = [&](FileState& st) -> FgProbeAction {
            auto cit = st.chunk_best_node.find(chunk);
            if (cit != st.chunk_best_node.end()) {
                if (cached_node_out) *cached_node_out = cit->second;
                return FgProbeAction::UseCached;
            }
            if (st.domestic_miss_floor >= 0 && offset >= st.domestic_miss_floor) {
                return FgProbeAction::UseGlobal;
            }
            return FgProbeAction::ProbeDomestic;
        };

        auto it = files_.find(path);
        if (it != files_.end() && it->second.fg_domestic_probing) {
            cv_.wait_for(lk, std::chrono::milliseconds(2000), [&]() {
                auto wit = files_.find(path);
                return wit == files_.end() || !wit->second.fg_domestic_probing;
            });
            auto& st = files_[path];
            auto act = check_ready(st);
            if (act != FgProbeAction::ProbeDomestic) return act;
            if (st.fg_domestic_probing) return FgProbeAction::UseGlobalNoCache;
            st.fg_domestic_probing = true;
            return FgProbeAction::ProbeDomestic;
        }

        auto& st = files_[path];
        auto act = check_ready(st);
        if (act != FgProbeAction::ProbeDomestic) return act;
        st.fg_domestic_probing = true;
        return FgProbeAction::ProbeDomestic;
    }

    void release_fg_probe(const std::string& path) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = files_.find(path);
            if (it != files_.end()) it->second.fg_domestic_probing = false;
        }
        cv_.notify_all();
    }

    // Called when silent background probe confirms domestic tier is fast again
    void record_domestic_recovered(const std::string& path, int64_t offset, const Node& node) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& st = files_[path];
        st.domestic_miss_floor = -1;
        st.bg_probe_running = false;
        int64_t chunk = (offset >= 0) ? (offset / kChunkSize) : 0;
        st.chunk_best_node[chunk] = node;
        st.chunk_best_node[chunk + 1] = node;
    }

    void record_hit(const std::string& path, int64_t offset, const Node& node) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& st = files_[path];
        int64_t chunk = (offset >= 0) ? (offset / kChunkSize) : 0;
        st.chunk_best_node[chunk] = node;
        if (node.tier == Tier::Tier4_GlobalFallback) {
            st.last_global_node = node;
        } else if (st.domestic_miss_floor >= 0 && offset >= st.domestic_miss_floor) {
            st.domestic_miss_floor = -1;
        }
    }

    void record_domestic_all_miss(const std::string& path, int64_t offset) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& st = files_[path];
        if (offset >= 0 && (st.domestic_miss_floor < 0 || offset < st.domestic_miss_floor)) {
            st.domestic_miss_floor = offset;
        }
        st.last_domestic_probe = std::chrono::steady_clock::now();
        st.last_reprobe_offset = offset;
    }

    void invalidate_chunk(const std::string& path, int64_t offset) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(path);
        if (it == files_.end()) return;
        int64_t chunk = (offset >= 0) ? (offset / kChunkSize) : 0;
        it->second.chunk_best_node.erase(chunk);
    }

    void clear() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            files_.clear();
        }
        cv_.notify_all();
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::unordered_map<std::string, FileState> files_;
};

struct ProxyStats {
    std::atomic<uint64_t> bytes_forwarded{0};
    std::atomic<uint64_t> active_conns{0};
    std::atomic<uint64_t> total_requests{0};
    std::atomic<uint64_t> tier1_hits{0};
    std::atomic<uint64_t> tier2_hits{0};
    std::atomic<uint64_t> tier3_hits{0};
    std::atomic<uint64_t> tier4_hits{0};
    std::atomic<uint64_t> failovers{0};

    std::mutex node_mu;
    std::string last_node_desc = "等待连接...";

    void set_last_node(const std::string& desc) {
        std::lock_guard<std::mutex> lk(node_mu);
        last_node_desc = desc;
    }

    std::string get_last_node() {
        std::lock_guard<std::mutex> lk(node_mu);
        return last_node_desc;
    }

    void record_tier(Tier t) {
        switch (t) {
            case Tier::Tier1_LocalSameIsp: tier1_hits.fetch_add(1, std::memory_order_relaxed); break;
            case Tier::Tier2_NationalSameIsp: tier2_hits.fetch_add(1, std::memory_order_relaxed); break;
            case Tier::Tier3_DomesticCrossIsp: tier3_hits.fetch_add(1, std::memory_order_relaxed); break;
            case Tier::Tier4_GlobalFallback: tier4_hits.fetch_add(1, std::memory_order_relaxed); break;
        }
    }
};

} // namespace xsp
