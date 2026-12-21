#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "cache_tracker.hpp"
#include "i18n.hpp"
#include "node_pool.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace xsp {

struct HttpRequest {
    std::string method;
    std::string path;
    std::string version;
    std::string host;
    std::string range_header;
    int64_t range_start = 0;
    std::vector<std::pair<std::string, std::string>> headers;
};

struct UpstreamAttempt {
    SOCKET sock = INVALID_SOCKET;
    Node node;
    int status_code = 0;
    int64_t content_length = -1;
    bool is_cache_hit = false;
    std::string raw_header;
    std::string initial_body; // already-read body bytes (up to probe_bytes)
    double initial_mbs = 0.0;

    void close() {
        if (sock != INVALID_SOCKET) {
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
    }
};

class SmartHttpProxy {
public:
    SmartHttpProxy(const ProxyConfig& cfg, const NodePool& pool, CacheTracker& tracker, ProxyStats& stats)
        : cfg_(cfg), pool_(pool), tracker_(tracker), stats_(stats) {}

    bool start() {
        listen_sock_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock_ == INVALID_SOCKET) {
            std::cerr << "[Proxy] socket() failed: " << WSAGetLastError() << "\n";
            return false;
        }

        int opt = 1;
        setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(cfg_.listen_port);
        if (inet_pton(AF_INET, cfg_.listen_ip.c_str(), &addr.sin_addr) != 1) {
            std::cerr << "[Proxy] Invalid listen IP: " << cfg_.listen_ip << "\n";
            closesocket(listen_sock_);
            return false;
        }

        if (bind(listen_sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            std::cerr << "[Proxy] bind(" << cfg_.listen_ip << ":" << cfg_.listen_port
                      << ") failed: " << WSAGetLastError() << "\n";
            closesocket(listen_sock_);
            return false;
        }

        if (listen(listen_sock_, SOMAXCONN) == SOCKET_ERROR) {
            std::cerr << "[Proxy] listen() failed: " << WSAGetLastError() << "\n";
            closesocket(listen_sock_);
            return false;
        }

        running_ = true;
        log_info(std::string(TRS("[Proxy] HTTP 代理已监听 ", "[Proxy] HTTP Proxy listening on ")) + cfg_.listen_ip + ":" + std::to_string(cfg_.listen_port));

        while (running_) {
            sockaddr_in cli{};
            int cli_len = sizeof(cli);
            SOCKET client_sock = accept(listen_sock_, reinterpret_cast<sockaddr*>(&cli), &cli_len);
            if (client_sock == INVALID_SOCKET) {
                if (!running_) break;
                continue;
            }
            int nodelay = 1;
            setsockopt(client_sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
            int sndbuf = 1024 * 1024;
            setsockopt(client_sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof(sndbuf));

            std::thread([this, client_sock]() {
                stats_.active_conns.fetch_add(1, std::memory_order_relaxed);
                handle_client(client_sock);
                closesocket(client_sock);
                stats_.active_conns.fetch_sub(1, std::memory_order_relaxed);
            }).detach();
        }
        return true;
    }

    void stop() {
        running_ = false;
        if (listen_sock_ != INVALID_SOCKET) {
            closesocket(listen_sock_);
            listen_sock_ = INVALID_SOCKET;
        }
    }

private:
    const ProxyConfig& cfg_;
    const NodePool& pool_;
    CacheTracker& tracker_;
    ProxyStats& stats_;
    SOCKET listen_sock_ = INVALID_SOCKET;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> rr_counter_{0};

    static std::string to_lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    static bool send_all(SOCKET s, const char* data, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            int n = send(s, data + sent, static_cast<int>(std::min<size_t>(len - sent, 1 << 20)), 0);
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    static SOCKET connect_with_timeout(const std::string& ip, uint16_t port, int timeout_ms) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return INVALID_SOCKET;

        u_long nonblock = 1;
        ioctlsocket(s, FIONBIO, &nonblock);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
            closesocket(s);
            return INVALID_SOCKET;
        }

        int r = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        if (r == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
                closesocket(s);
                return INVALID_SOCKET;
            }
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s, &wfds);
            FD_SET(s, &efds);
            timeval tv{};
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            int sel = select(0, nullptr, &wfds, &efds, &tv);
            if (sel <= 0 || FD_ISSET(s, &efds) || !FD_ISSET(s, &wfds)) {
                closesocket(s);
                return INVALID_SOCKET;
            }
            int so_err = 0;
            int so_len = sizeof(so_err);
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len);
            if (so_err != 0) {
                closesocket(s);
                return INVALID_SOCKET;
            }
        }

        nonblock = 0;
        ioctlsocket(s, FIONBIO, &nonblock);
        int nodelay = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        int rcvbuf = 1024 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));
        return s;
    }

    static bool read_http_request(SOCKET s, std::string& leftover, HttpRequest& out) {
        DWORD tv = 15000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

        char buf[8192];
        size_t header_end = std::string::npos;
        while ((header_end = leftover.find("\r\n\r\n")) == std::string::npos) {
            if (leftover.size() > 65536) return false;
            int n = recv(s, buf, sizeof(buf), 0);
            if (n <= 0) return false;
            leftover.append(buf, static_cast<size_t>(n));
        }

        std::string hdr_block = leftover.substr(0, header_end);
        leftover.erase(0, header_end + 4);

        std::istringstream iss(hdr_block);
        std::string req_line;
        if (!std::getline(iss, req_line)) return false;
        if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();

        std::istringstream rl(req_line);
        if (!(rl >> out.method >> out.path >> out.version)) return false;

        out.host.clear();
        out.range_header.clear();
        out.range_start = 0;
        out.headers.clear();

        std::string line;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string k = line.substr(0, colon);
            std::string v = line.substr(colon + 1);
            while (!v.empty() && v[0] == ' ') v.erase(v.begin());
            std::string kl = to_lower(k);
            if (kl == "host") out.host = v;
            else if (kl == "range") {
                out.range_header = v;
                size_t eq = v.find('=');
                if (eq != std::string::npos) {
                    size_t dash = v.find('-', eq + 1);
                    std::string num = (dash != std::string::npos) ? v.substr(eq + 1, dash - eq - 1) : v.substr(eq + 1);
                    try { out.range_start = std::stoll(num); } catch (...) { out.range_start = 0; }
                }
            }
            out.headers.emplace_back(k, v);
        }
        return true;
    }

    UpstreamAttempt try_node(const Node& node, const HttpRequest& req, bool check_first_chunk,
                             int hdr_timeout_override_ms = 0) {
        UpstreamAttempt res;
        res.node = node;

        auto t_start = std::chrono::steady_clock::now();
        SOCKET s = connect_with_timeout(node.ip, 80, cfg_.connect_timeout_ms);
        if (s == INVALID_SOCKET) return res;

        DWORD hdr_to = static_cast<DWORD>(hdr_timeout_override_ms > 0 ? hdr_timeout_override_ms : cfg_.header_timeout_ms);
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&hdr_to), sizeof(hdr_to));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&hdr_to), sizeof(hdr_to));

        std::string target_host = !node.host_override.empty() ? node.host_override : req.host;
        std::ostringstream oss;
        oss << req.method << " " << req.path << " HTTP/1.1\r\n";
        oss << "Host: " << target_host << "\r\n";
        for (const auto& [k, v] : req.headers) {
            std::string kl = to_lower(k);
            if (kl == "host" || kl == "connection" || kl == "proxy-connection") continue;
            oss << k << ": " << v << "\r\n";
        }
        oss << "Connection: close\r\n\r\n";
        std::string raw_req = oss.str();

        if (!send_all(s, raw_req.data(), raw_req.size())) {
            closesocket(s);
            return res;
        }

        // Read response headers
        std::string buf_str;
        char tmp[16384];
        size_t hdr_end = std::string::npos;
        while ((hdr_end = buf_str.find("\r\n\r\n")) == std::string::npos) {
            if (buf_str.size() > 65536) { closesocket(s); return res; }
            int n = recv(s, tmp, sizeof(tmp), 0);
            if (n <= 0) { closesocket(s); return res; }
            buf_str.append(tmp, static_cast<size_t>(n));
        }

        res.raw_header = buf_str.substr(0, hdr_end + 4);
        res.initial_body = buf_str.substr(hdr_end + 4);

        // Parse status code, Content-Length, and CDN cache HIT headers
        std::istringstream hiss(res.raw_header);
        std::string status_line;
        if (std::getline(hiss, status_line)) {
            std::istringstream sl(status_line);
            std::string http_ver;
            sl >> http_ver >> res.status_code;
        }

        std::string line;
        while (std::getline(hiss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t c = line.find(':');
            if (c == std::string::npos) continue;
            std::string kl = to_lower(line.substr(0, c));
            std::string val = line.substr(c + 1);
            if (kl == "content-length") {
                try { res.content_length = std::stoll(val); } catch (...) {}
            } else if (kl == "powered-by-ngaa" || kl == "x-via" || kl == "x-cache") {
                if (val.find("HIT") != std::string::npos) res.is_cache_hit = true;
            }
        }

        if (res.status_code != 200 && res.status_code != 206) {
            closesocket(s);
            return res;
        }

        // For non-HEAD GET requests on domestic tiers, probe first 512KB chunk speed
        // ONLY when the requested range is large enough (>= probe_bytes); small metadata/header
        // ranges (< 512KB) must NOT fail the bulk speed check or poison domestic_miss_floor.
        if (check_first_chunk && req.method == "GET" && res.content_length != 0) {
            bool is_small_req = (res.content_length > 0 && res.content_length < cfg_.probe_bytes);
            if (is_small_req) {
                res.initial_mbs = 999.0; // Always accept small 200/206 responses
            } else {
                size_t target_probe = static_cast<size_t>(cfg_.probe_bytes);
                auto t_body = std::chrono::steady_clock::now();
                size_t start_bytes = res.initial_body.size();
                while (res.initial_body.size() < target_probe) {
                    int n = recv(s, tmp, sizeof(tmp), 0);
                    if (n <= 0) break;
                    res.initial_body.append(tmp, static_cast<size_t>(n));
                    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now() - t_body).count();
                    if (elapsed_ms > 600) break; // fast fail if slower than ~0.8 MB/s
                }
                double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
                size_t measured = res.initial_body.size();
                if (measured >= target_probe && start_bytes >= target_probe) {
                    // Already arrived with headers in a single RTT
                    res.initial_mbs = (measured / 1048576.0) / std::max(dt, 0.005);
                } else {
                    res.initial_mbs = (measured / 1048576.0) / std::max(dt, 0.005);
                }
            }
        }

        // Increase socket timeout for actual streaming
        DWORD stream_to = 15000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&stream_to), sizeof(stream_to));
        res.sock = s;
        return res;
    }

    // Pick best upstream across tiers with automatic MISS/slow failover
    void launch_bg_domestic_probe(std::string path, std::string host, int64_t offset) {
        std::thread([this, path = std::move(path), host = std::move(host), offset]() {
            HttpRequest probe_req;
            probe_req.method = "GET";
            probe_req.path = path;
            probe_req.version = "HTTP/1.1";
            probe_req.host = host;
            probe_req.range_start = offset;
            probe_req.headers.push_back({"Range", "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + 524287)});
            probe_req.headers.push_back({"Connection", "close"});

            const Tier tiers[3] = {
                Tier::Tier1_LocalSameIsp,
                Tier::Tier2_NationalSameIsp,
                Tier::Tier3_DomesticCrossIsp
            };
            const size_t limits[3] = {2, 2, 1};

            for (int i = 0; i < 3 && running_.load(std::memory_order_relaxed); ++i) {
                auto nodes = pool_.copy_cn_tier(tiers[i]);
                size_t lim = std::min(nodes.size(), limits[i]);
                for (size_t j = 0; j < lim && running_.load(std::memory_order_relaxed); ++j) {
                    auto att = try_node(nodes[j], probe_req, true);
                    if (att.sock != INVALID_SOCKET) {
                        double mbs = att.initial_mbs;
                        att.close();
                        if (mbs >= cfg_.min_first_chunk_mbs) {
                            tracker_.record_domestic_recovered(path, offset, nodes[j]);
                            std::ostringstream msg;
                            msg << TRS("[BgProbe] 国内节点恢复缓存！静默切回 ", "[BgProbe] Domestic cache recovered! Silently switching back to ")
                                << tier_name(nodes[j].tier) << " " << nodes[j].ip << " (" << nodes[j].location << ") "
                                << std::fixed << std::setprecision(1) << mbs << " MB/s";
                            log_info(msg.str());
                            return;
                        }
                    }
                }
            }
            tracker_.end_bg_reprobe(path);
        }).detach();
    }

    UpstreamAttempt select_upstream(const HttpRequest& req) {
        std::string host_l = to_lower(req.host);
        bool is_app_store = (host_l.find("delivery.mp.microsoft.com") != std::string::npos);

        if (is_app_store) {
            UpstreamAttempt fallback;
            auto try_list = [&](const std::vector<Node>& nodes) -> UpstreamAttempt {
                for (size_t i = 0; i < std::min<size_t>(nodes.size(), 3); ++i) {
                    size_t idx = (rr_counter_.fetch_add(1, std::memory_order_relaxed) + i) % nodes.size();
                    auto att = try_node(nodes[idx], req, true);
                    if (att.sock != INVALID_SOCKET) {
                        if (att.is_cache_hit || att.initial_mbs >= cfg_.min_first_chunk_mbs) {
                            fallback.close();
                            return att;
                        }
                        if (fallback.sock == INVALID_SOCKET || att.initial_mbs > fallback.initial_mbs) {
                            fallback.close();
                            fallback = std::move(att);
                        } else {
                            att.close();
                        }
                    }
                }
                return {};
            };
            if (auto a = try_list(pool_.copy_app_tier(1)); a.sock != INVALID_SOCKET) return a;
            if (auto a = try_list(pool_.copy_app_tier(2)); a.sock != INVALID_SOCKET) return a;
            if (auto a = try_list(pool_.copy_app_tier(3)); a.sock != INVALID_SOCKET) return a;
            return fallback;
        }

        // Xbox game CDN (.com / .cn) tiered routing
        Node cached_node;
        bool has_cached = false;
        Tier start_tier = tracker_.recommended_start_tier(req.path, req.range_start, &cached_node);
        if (!cached_node.ip.empty()) has_cached = true;

        // Silent background domestic re-probe (every 2 min or 4 GB) — zero impact on live connections!
        if (start_tier == Tier::Tier4_GlobalFallback && req.method == "GET" && req.range_start >= 0 &&
            tracker_.try_begin_bg_reprobe(req.path, req.range_start)) {
            launch_bg_domestic_probe(req.path, req.host, req.range_start);
        }

        // 0. Fast-path: reuse cached winning node for this 256MB chunk
        bool t4_healthy = pool_.has_healthy_tier4();
        if (has_cached) {
            bool is_global = (cached_node.tier == Tier::Tier4_GlobalFallback);
            // If T4-Global is currently unreachable, don't evict a working domestic node on a minor speed dip
            bool enforce_speed = (!is_global && t4_healthy);
            auto att = try_node(cached_node, req, enforce_speed);
            if (att.sock != INVALID_SOCKET &&
                (!enforce_speed || req.method == "HEAD" || att.initial_mbs >= cfg_.min_first_chunk_mbs)) {
                return att;
            }
            att.close();
            tracker_.invalidate_chunk(req.path, req.range_start);
            // Advance to next tier instead of retrying lower tiers that already missed
            int next_t = static_cast<int>(cached_node.tier) + 1;
            start_tier = (next_t <= static_cast<int>(Tier::Tier4_GlobalFallback))
                             ? static_cast<Tier>(next_t)
                             : Tier::Tier4_GlobalFallback;
        }

        bool tried_domestic = false;
        int start_idx = static_cast<int>(start_tier);
        bool allow_record_global = true;

        // Single-flight coordinator: 1 connection probes domestic while concurrent siblings wait
        // (~20ms on HIT) and share the winning node — no thundering herd and no T4 cache poisoning!
        bool acquired_fg_probe = false;
        if (start_tier != Tier::Tier4_GlobalFallback) {
            Node shared_node;
            auto action = tracker_.acquire_or_wait_fg_probe(req.path, req.range_start, &shared_node);
            if (action == CacheTracker::FgProbeAction::UseCached) {
                bool is_global = (shared_node.tier == Tier::Tier4_GlobalFallback);
                auto att = try_node(shared_node, req, !is_global);
                if (att.sock != INVALID_SOCKET &&
                    (is_global || req.method == "HEAD" || att.initial_mbs >= cfg_.min_first_chunk_mbs)) {
                    return att;
                }
                att.close();
                start_idx = static_cast<int>(Tier::Tier4_GlobalFallback);
                allow_record_global = false;
            } else if (action == CacheTracker::FgProbeAction::UseGlobal) {
                start_idx = static_cast<int>(Tier::Tier4_GlobalFallback);
            } else if (action == CacheTracker::FgProbeAction::UseGlobalNoCache) {
                start_idx = static_cast<int>(Tier::Tier4_GlobalFallback);
                allow_record_global = false;
            } else {
                acquired_fg_probe = true;
            }
        }
        struct FgGuard {
            CacheTracker& tr;
            const std::string& p;
            bool active;
            ~FgGuard() { if (active) tr.release_fg_probe(p); }
        } fg_guard{tracker_, req.path, acquired_fg_probe};

        int last_status = 0;
        for (int ti = start_idx; ti <= static_cast<int>(Tier::Tier4_GlobalFallback); ++ti) {
            Tier t = static_cast<Tier>(ti);
            auto nodes = pool_.copy_cn_tier(t);
            if (nodes.empty()) continue;

            if (t != Tier::Tier4_GlobalFallback) tried_domestic = true;

            if (t == Tier::Tier4_GlobalFallback) {
                // Skip T4 nodes that already failed speedtest (9999 ms) so we never stall 4.8s on dead POPs
                std::vector<Node> live_t4;
                live_t4.reserve(nodes.size());
                for (const auto& n : nodes) {
                    if (!n.tested || n.latency_ms < 9999) live_t4.push_back(n);
                }
                if (live_t4.empty()) continue;

                size_t pool_n = std::min<size_t>(live_t4.size(), 4);
                size_t offset = rr_counter_.fetch_add(1, std::memory_order_relaxed) % pool_n;
                for (size_t i = 0; i < pool_n; ++i) {
                    const auto& candidate = live_t4[(offset + i) % pool_n];
                    auto att = try_node(candidate, req, false);
                    if (att.status_code != 0) last_status = att.status_code;
                    if (att.sock != INVALID_SOCKET) {
                        if (tried_domestic) tracker_.record_domestic_all_miss(req.path, req.range_start);
                        if (allow_record_global) tracker_.record_hit(req.path, req.range_start, candidate);
                        if (ti > start_idx) stats_.failovers.fetch_add(1, std::memory_order_relaxed);
                        return att;
                    }
                }
                continue;
            }

            // Domestic tier: probe ONLY the top #1 speed-tested node per tier (no multi-thread socket storm!)
            const Node& cand = nodes[0];
            auto att = try_node(cand, req, t4_healthy);
            if (att.status_code != 0) last_status = att.status_code;
            bool pass = (att.sock != INVALID_SOCKET) &&
                        (!t4_healthy || req.method == "HEAD" || att.initial_mbs >= cfg_.min_first_chunk_mbs);
            if (pass) {
                tracker_.record_hit(req.path, req.range_start, cand);
                if (ti > start_idx) stats_.failovers.fetch_add(1, std::memory_order_relaxed);
                return att;
            }
            att.close();
            if (cfg_.verbose) {
                std::ostringstream fo;
                fo << "[Failover] " << tier_name(t) << " " << cand.ip
                   << TRS(" MISS/限速 @ ", " MISS/slow @ ") << (req.range_start / 1048576)
                   << TRS("MB -> 切换下一层", "MB -> next tier");
                log_info(fo.str());
            }
        }

        // Last-resort emergency fallback: if T4-Global failed/timed out, try domestic T1/T2/T3 without speed threshold
        const Tier rescue_tiers[3] = {
            Tier::Tier1_LocalSameIsp,
            Tier::Tier2_NationalSameIsp,
            Tier::Tier3_DomesticCrossIsp
        };
        for (Tier rt : rescue_tiers) {
            auto nodes = pool_.copy_cn_tier(rt);
            for (size_t i = 0; i < std::min<size_t>(nodes.size(), 2); ++i) {
                auto att = try_node(nodes[i], req, /*check_first_chunk=*/false, /*hdr_timeout_override_ms=*/5000);
                if (att.status_code != 0) last_status = att.status_code;
                if (att.sock != INVALID_SOCKET) {
                    // Cache this working domestic node so subsequent chunks don't re-probe dead T4 nodes
                    tracker_.record_hit(req.path, req.range_start, nodes[i]);
                    stats_.failovers.fetch_add(1, std::memory_order_relaxed);
                    return att;
                }
            }
        }

        UpstreamAttempt failed;
        failed.status_code = last_status;
        return failed;
    }

    // Transparently resume a mid-stream truncated HTTP response (e.g. overseas HTTP:80 DPI RST err=10054)
    // by fetching the remaining bytes via domestic CN nodes (no border crossing) and splicing onto client_sock.
    bool rescue_truncated_stream(SOCKET client_sock, const HttpRequest& req, const Node& failed_node,
                                 int64_t total_len, int64_t& remaining, bool& client_broken) {
        if (req.method != "GET" || total_len <= 0 || remaining <= 0) return false;
        std::string host_l = to_lower(req.host);
        if (host_l.find("delivery.mp.microsoft.com") != std::string::npos) return false;

        int64_t sent_bytes = total_len - remaining;
        int64_t resume_start = req.range_start + sent_bytes;
        int64_t resume_end = req.range_start + total_len - 1;

        HttpRequest cont_req;
        cont_req.method = "GET";
        cont_req.path = req.path;
        cont_req.version = "HTTP/1.1";
        cont_req.host = req.host;
        cont_req.range_start = resume_start;
        cont_req.range_header = "bytes=" + std::to_string(resume_start) + "-" + std::to_string(resume_end);
        for (const auto& [k, v] : req.headers) {
            if (to_lower(k) == "range") continue;
            cont_req.headers.emplace_back(k, v);
        }
        cont_req.headers.emplace_back("Range", cont_req.range_header);

        // Prioritize domestic CN nodes (T1 -> T2 -> T3) to bypass international HTTP:80 DPI RST completely
        std::vector<Node> candidates;
        auto push_top = [&](Tier t, size_t max_n) {
            auto list = pool_.copy_cn_tier(t);
            size_t added = 0;
            for (const auto& n : list) {
                if (n.ip == failed_node.ip) continue;
                candidates.push_back(n);
                if (++added >= max_n) break;
            }
        };
        push_top(Tier::Tier1_LocalSameIsp, 2);
        push_top(Tier::Tier2_NationalSameIsp, 1);
        push_top(Tier::Tier3_DomesticCrossIsp, 1);
        push_top(Tier::Tier4_GlobalFallback, 2);

        std::vector<char> io_buf(131072);
        for (const auto& cand : candidates) {
            if (!running_) return false;
            auto att = try_node(cand, cont_req, /*check_first_chunk=*/false, /*hdr_timeout_override_ms=*/8000);
            if (att.sock == INVALID_SOCKET) continue;
            if (att.status_code != 206 || att.content_length != remaining) {
                att.close();
                continue;
            }

            int64_t expected_rem = remaining;
            if (!att.initial_body.empty()) {
                size_t to_send = std::min<size_t>(att.initial_body.size(), static_cast<size_t>(remaining));
                if (!send_all(client_sock, att.initial_body.data(), to_send)) {
                    att.close();
                    client_broken = true;
                    return false;
                }
                stats_.bytes_forwarded.fetch_add(to_send, std::memory_order_relaxed);
                remaining -= static_cast<int64_t>(to_send);
            }

            while (running_ && remaining > 0) {
                int want = static_cast<int>(std::min<int64_t>(static_cast<int64_t>(io_buf.size()), remaining));
                int n = recv(att.sock, io_buf.data(), want, 0);
                if (n <= 0) break;
                if (!send_all(client_sock, io_buf.data(), static_cast<size_t>(n))) {
                    att.close();
                    client_broken = true;
                    return false;
                }
                stats_.bytes_forwarded.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
                remaining -= n;
            }
            att.close();

            if (remaining == 0) {
                std::ostringstream msg;
                msg << TRS("[Rescue] 断流无缝续传成功！已通过 ", "[Rescue] Stream seamlessly rescued via ")
                    << tier_name(cand.tier) << " " << cand.ip << " (" << cand.location << ") "
                    << TRS("补齐剩余 ", "for remaining ") << (expected_rem / 1024) << "KB @ "
                    << (req.range_start / 1048576) << "MB";
                log_info(msg.str());
                return true;
            }

            // If we made partial progress, update resume range for the next candidate
            sent_bytes = total_len - remaining;
            resume_start = req.range_start + sent_bytes;
            cont_req.range_start = resume_start;
            cont_req.range_header = "bytes=" + std::to_string(resume_start) + "-" + std::to_string(resume_end);
            cont_req.headers.back().second = cont_req.range_header;
        }
        return false;
    }

    void handle_client(SOCKET client_sock) {
        std::string leftover;
        HttpRequest req;

        while (running_ && read_http_request(client_sock, leftover, req)) {
            stats_.total_requests.fetch_add(1, std::memory_order_relaxed);

            UpstreamAttempt up = select_upstream(req);
            if (up.sock == INVALID_SOCKET) {
                if (cfg_.verbose) {
                    log_info("[502] " + req.method + " " + req.host + " " +
                             (req.range_header.empty() ? "-" : req.range_header) +
                             " -> no healthy upstream (last_http=" + std::to_string(up.status_code) + ")");
                }
                const char* err = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send_all(client_sock, err, std::strlen(err));
                return;
            }

            stats_.record_tier(up.node.tier);
            stats_.set_last_node(std::string(tier_name(up.node.tier)) + " | " + up.node.ip + " (" + up.node.location + ")");
            if (cfg_.verbose) {
                std::ostringstream sv;
                sv << "[Serve] " << tier_name(up.node.tier) << " " << up.node.ip
                   << " (" << up.node.location << ") "
                   << (up.is_cache_hit ? "HIT" : "PASS")
                   << " @ " << (req.range_start / 1048576) << "MB"
                   << " len=" << (up.content_length / 1024) << "KB"
                   << " range=" << (req.range_header.empty() ? "-" : req.range_header)
                   << " HTTP " << up.status_code;
                log_info(sv.str());
            }

            // Rewrite Connection: close -> Connection: keep-alive (case-insensitive) if Content-Length is known
            std::string out_hdr = up.raw_header;
            bool keep_alive = (up.content_length >= 0);
            if (keep_alive) {
                std::string low_hdr = to_lower(out_hdr);
                size_t p = low_hdr.find("connection: close");
                if (p != std::string::npos) out_hdr.replace(p, 17, "Connection: keep-alive");
            }

            if (!send_all(client_sock, out_hdr.data(), out_hdr.size())) {
                up.close();
                return;
            }

            bool truncated = false;
            int64_t remaining = -1;
            if (req.method != "HEAD") {
                if (!up.initial_body.empty()) {
                    if (!send_all(client_sock, up.initial_body.data(), up.initial_body.size())) {
                        up.close();
                        return;
                    }
                    stats_.bytes_forwarded.fetch_add(up.initial_body.size(), std::memory_order_relaxed);
                }

                // Stream remaining body with 256KB buffer + mid-stream stall detection on domestic tiers
                std::vector<char> io_buf(262144);
                remaining = (up.content_length >= 0)
                                ? (up.content_length - static_cast<int64_t>(up.initial_body.size()))
                                : -1;
                bool is_domestic = (up.node.tier != Tier::Tier4_GlobalFallback);
                auto win_start = std::chrono::steady_clock::now();
                size_t win_bytes = 0;
                int slow_windows = 0;

                while (running_ && (remaining < 0 || remaining > 0)) {
                    int want = static_cast<int>(io_buf.size());
                    if (remaining > 0 && remaining < want) want = static_cast<int>(remaining);
                    int n = recv(up.sock, io_buf.data(), want, 0);
                    if (n <= 0) {
                        if (remaining > 0) {
                            truncated = true;
                            if (cfg_.verbose) {
                                int wsa = (n < 0) ? WSAGetLastError() : 0;
                                std::ostringstream tr;
                                tr << "[Truncated] " << tier_name(up.node.tier) << " " << up.node.ip
                                   << " @ " << (req.range_start / 1048576) << "MB rem=" << (remaining / 1024)
                                   << "KB/" << (up.content_length / 1024) << "KB err=" << wsa;
                                log_info(tr.str());
                            }
                        }
                        break;
                    }
                    if (!send_all(client_sock, io_buf.data(), static_cast<size_t>(n))) {
                        up.close();
                        return;
                    }
                    stats_.bytes_forwarded.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
                    if (remaining > 0) remaining -= n;

                    if (is_domestic) {
                        win_bytes += static_cast<size_t>(n);
                        auto now = std::chrono::steady_clock::now();
                        double dt = std::chrono::duration<double>(now - win_start).count();
                        if (dt >= 1.5) {
                            double mbs = (win_bytes / 1048576.0) / dt;
                            if (mbs < 0.8) {
                                ++slow_windows;
                                if (slow_windows >= 2) {
                                    // Domestic node stalled mid-stream -> cut connection & invalidate chunk
                                    tracker_.invalidate_chunk(req.path, req.range_start);
                                    tracker_.record_domestic_all_miss(req.path, req.range_start);
                                    stats_.failovers.fetch_add(1, std::memory_order_relaxed);
                                    log_info("[Stall] " + std::string(tier_name(up.node.tier)) + " " + up.node.ip +
                                             " 传输中途降速至 " + std::to_string(mbs).substr(0, 4) +
                                             " MB/s，熔断并触发客户端无缝切换节点");
                                    truncated = true;
                                    break;
                                }
                            } else {
                                slow_windows = 0;
                            }
                            win_start = now;
                            win_bytes = 0;
                        }
                    }
                }
            }

            Node served_node = up.node;
            int64_t served_len = up.content_length;
            up.close();

            if (truncated && remaining > 0 && served_len > 0) {
                bool client_broken = false;
                if (rescue_truncated_stream(client_sock, req, served_node, served_len, remaining, client_broken)) {
                    truncated = false;
                } else if (client_broken) {
                    return;
                }
            }

            if (truncated) {
                // Evict failed/truncated node (including T4-Global) so client retry rotates to a fresh POP
                tracker_.invalidate_chunk(req.path, req.range_start);
                return;
            }
            if (!keep_alive) return;
        }
    }
};

} // namespace xsp
