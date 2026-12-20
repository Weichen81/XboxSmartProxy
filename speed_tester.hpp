#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "i18n.hpp"
#include "node_pool.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace xsp {

struct SpeedTestSummary {
    int tested_nodes = 0;
    int reachable_nodes = 0;
    std::string best_t1_desc;
    std::string best_t2_desc;
    std::string best_t3_desc;
    std::string best_t4_desc;
};

class SpeedTester {
public:
    // Default real Xbox CDN path (first 4MB is widely cached across CN1 & Global Fastly/Akamai)
    static constexpr const char* kDefaultTestPath =
        "/9/e17b2ba5-d226-49c2-8713-f6b34f15ea9c/2b36c6df-bd79-4eee-92f1-6d7db8e7bf30/"
        "2.331.8238.0.fba87ac6-c7f2-415c-9a43-409ecc21eb33/"
        "Microsoft.OE-Arkansas_2.331.8238.0_x64__8wekyb3d8bbwe.msixvc";

    struct NodeResult {
        std::string ip;
        int latency_ms = 9999;
        double speed_mbs = 0.0;
        bool reachable = false;
        bool cache_hit = false;
    };

    static NodeResult probe_one(const Node& node, const std::string& test_path, int timeout_ms = 1200) {
        NodeResult r;
        r.ip = node.ip;

        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return r;

        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(80);
        if (inet_pton(AF_INET, node.ip.c_str(), &addr.sin_addr) != 1) {
            closesocket(s);
            return r;
        }

        auto t0 = std::chrono::steady_clock::now();
        int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        if (rc == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
                closesocket(s);
                return r;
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
                return r;
            }
            int so_err = 0;
            int so_len = sizeof(so_err);
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len);
            if (so_err != 0) {
                closesocket(s);
                return r;
            }
        }
        auto t_conn = std::chrono::steady_clock::now();
        r.latency_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(t_conn - t0).count());
        if (r.latency_ms < 1) r.latency_ms = 1;

        nb = 0;
        ioctlsocket(s, FIONBIO, &nb);
        DWORD tv_ms = 1500;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv_ms), sizeof(tv_ms));
        int rcvbuf = 1024 * 1024;
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));

        std::string host = !node.host_override.empty() ? node.host_override : "assets2.xboxlive.cn";
        std::ostringstream req;
        req << "GET " << test_path << " HTTP/1.1\r\n"
            << "Host: " << host << "\r\n"
            << "Range: bytes=0-4194303\r\n"
            << "User-Agent: XboxSmartProxy/2.0\r\n"
            << "Connection: close\r\n\r\n";
        std::string req_str = req.str();
        if (send(s, req_str.data(), static_cast<int>(req_str.size()), 0) <= 0) {
            closesocket(s);
            return r;
        }

        char buf[65536];
        std::string hdr;
        size_t body_bytes = 0;
        bool headers_done = false;
        int status_code = 0;

        auto t_dl0 = std::chrono::steady_clock::now();
        while (true) {
            int n = recv(s, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (!headers_done) {
                hdr.append(buf, static_cast<size_t>(n));
                size_t pos = hdr.find("\r\n\r\n");
                if (pos != std::string::npos) {
                    headers_done = true;
                    std::string head = hdr.substr(0, pos);
                    body_bytes = hdr.size() - (pos + 4);
                    std::istringstream iss(head);
                    std::string ver;
                    iss >> ver >> status_code;
                    if (head.find("HIT") != std::string::npos) r.cache_hit = true;
                    if (status_code != 200 && status_code != 206) {
                        closesocket(s);
                        return r;
                    }
                    r.reachable = true;
                    t_dl0 = std::chrono::steady_clock::now();
                } else if (hdr.size() > 32768) {
                    closesocket(s);
                    return r;
                }
            } else {
                body_bytes += static_cast<size_t>(n);
            }
            auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - t_dl0).count();
            if (body_bytes >= 4194304 || elapsed_ms >= 1500) break;
        }
        closesocket(s);

        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_dl0).count();
        if (r.reachable && body_bytes > 0) {
            r.speed_mbs = (body_bytes / 1048576.0) / std::max(dt, 0.005);
        }
        return r;
    }

    // Benchmark a vector of nodes concurrently (up to max_nodes) and sort fastest-first
    static void benchmark_tier(std::vector<Node>& nodes, const std::string& label,
                               const std::string& test_path, size_t max_nodes,
                               int concurrency, SpeedTestSummary& sum, std::string& best_desc) {
        if (nodes.empty()) return;
        size_t count = std::min(nodes.size(), max_nodes);
        std::atomic<size_t> next_idx{0};
        std::vector<NodeResult> results(count);

        int threads = std::min<int>(concurrency, static_cast<int>(count));
        std::vector<std::thread> workers;
        for (int t = 0; t < threads; ++t) {
            workers.emplace_back([&]() {
                while (true) {
                    size_t i = next_idx.fetch_add(1, std::memory_order_relaxed);
                    if (i >= count) break;
                    results[i] = probe_one(nodes[i], test_path);
                }
            });
        }
        for (auto& w : workers) w.join();

        for (size_t i = 0; i < count; ++i) {
            nodes[i].latency_ms = results[i].latency_ms;
            nodes[i].speed_mbs = results[i].speed_mbs;
            nodes[i].tested = true;
            sum.tested_nodes++;
            if (results[i].reachable) sum.reachable_nodes++;
        }

        // Sort: reachable & faster speed first, then lower latency
        std::stable_sort(nodes.begin(), nodes.end(), [](const Node& a, const Node& b) {
            bool a_ok = a.tested && a.speed_mbs > 0.1;
            bool b_ok = b.tested && b.speed_mbs > 0.1;
            if (a_ok != b_ok) return a_ok > b_ok;
            if (a_ok && b_ok) {
                if (std::abs(a.speed_mbs - b.speed_mbs) > 1.5) return a.speed_mbs > b.speed_mbs;
                return a.latency_ms < b.latency_ms;
            }
            return a.latency_ms < b.latency_ms;
        });

        {
            std::ostringstream hdr;
            hdr << "[SpeedTest] === " << label << " (top 3 of " << count << " tested) ===";
            log_info(hdr.str());
        }
        for (size_t i = 0; i < std::min<size_t>(nodes.size(), 3); ++i) {
            const auto& n = nodes[i];
            std::ostringstream row;
            row << "  #" << (i + 1) << " " << std::left << std::setw(16) << n.ip
                << " " << std::setw(5) << n.latency_ms << "ms  "
                << std::fixed << std::setprecision(1) << std::setw(6) << n.speed_mbs << " MB/s  "
                << "(" << n.location << ")";
            log_info(row.str());
        }
        if (!nodes.empty() && nodes[0].speed_mbs > 0.1) {
            std::ostringstream oss;
            oss << nodes[0].ip << " (" << nodes[0].location << ", "
                << nodes[0].latency_ms << "ms, "
                << std::fixed << std::setprecision(1) << nodes[0].speed_mbs << " MB/s)";
            best_desc = oss.str();
        }
    }

    static SpeedTestSummary run_and_optimize(NodePool& pool, const std::string& test_path = kDefaultTestPath) {
        log_info(TRS("[SpeedTest] 开始并发测速并自动优选各层节点...",
                     "[SpeedTest] Starting concurrent benchmark to optimize all CDN tiers..."));
        SpeedTestSummary sum;

        auto t1 = pool.copy_cn_tier(Tier::Tier1_LocalSameIsp);
        auto t2 = pool.copy_cn_tier(Tier::Tier2_NationalSameIsp);
        auto t3 = pool.copy_cn_tier(Tier::Tier3_DomesticCrossIsp);
        auto t4 = pool.copy_cn_tier(Tier::Tier4_GlobalFallback);

        benchmark_tier(t1, "T1-Local",    test_path, 12, 6, sum, sum.best_t1_desc);
        benchmark_tier(t2, "T2-NatISP",   test_path, 12, 6, sum, sum.best_t2_desc);
        benchmark_tier(t3, "T3-CrossISP", test_path, 10, 5, sum, sum.best_t3_desc);
        benchmark_tier(t4, "T4-Global",   test_path, 10, 5, sum, sum.best_t4_desc);

        pool.replace_cn_tiers(std::move(t1), std::move(t2), std::move(t3), std::move(t4));
        {
            std::ostringstream done;
            done << "[SpeedTest] 测速完成！共测 " << sum.tested_nodes
                 << " 个节点，可用 " << sum.reachable_nodes << " 个，最快节点已自动置顶。";
            log_info(done.str());
        }
        return sum;
    }
};

} // namespace xsp
