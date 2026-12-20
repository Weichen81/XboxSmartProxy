#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <tlhelp32.h>
#include <windows.h>

#include "logger.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace xsp {

struct BypassEntry {
    std::string domain;
    std::string remote_ip;
    uint16_t remote_port = 0;
    std::string source;     // e.g. "GamingServicesNet.exe (活跃连接)" or "DNS转发记录"
    int conn_count = 0;
};

class BypassTracker {
public:
    void set_on_update(std::function<void()> cb) {
        std::lock_guard<std::mutex> lk(mu_);
        on_update_ = std::move(cb);
    }

    // Called by LocalDnsServer when a non-hijacked DNS response arrives from upstream
    void record_dns_response(const std::string& qname, const uint8_t* pkt, size_t len) {
        if (len < 12 || qname.empty()) return;
        std::string domain = to_lower(qname);
        if (!domain.empty() && domain.back() == '.') domain.pop_back();

        uint16_t qdcount = (static_cast<uint16_t>(pkt[4]) << 8) | pkt[5];
        uint16_t ancount = (static_cast<uint16_t>(pkt[6]) << 8) | pkt[7];
        if (ancount == 0) return;

        size_t pos = 12;
        for (uint16_t i = 0; i < qdcount; ++i) {
            if (!skip_dns_name(pkt, len, pos) || pos + 4 > len) return;
            pos += 4; // QTYPE + QCLASS
        }

        std::vector<std::string> ips;
        for (uint16_t i = 0; i < ancount; ++i) {
            if (!skip_dns_name(pkt, len, pos) || pos + 10 > len) break;
            uint16_t type = (static_cast<uint16_t>(pkt[pos]) << 8) | pkt[pos + 1];
            uint16_t rdlen = (static_cast<uint16_t>(pkt[pos + 8]) << 8) | pkt[pos + 9];
            pos += 10;
            if (pos + rdlen > len) break;
            if (type == 1 && rdlen == 4) { // IPv4 A record
                char ipbuf[32]{};
                if (inet_ntop(AF_INET, pkt + pos, ipbuf, sizeof(ipbuf))) {
                    ips.emplace_back(ipbuf);
                }
            }
            pos += rdlen;
        }

        if (ips.empty()) return;
        auto now = std::chrono::steady_clock::now();
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& ip : ips) {
                ip_to_domain_[ip] = {domain, now};
            }
            if (is_interesting_domain(domain)) {
                recent_domains_[domain] = {ips[0], now};
                if (recent_domains_.size() > 200) {
                    recent_domains_.erase(recent_domains_.begin());
                }
                cb = on_update_;
            }
        }
        if (cb) cb();
    }

    // Scan live GamingServices / GamingServicesNet TCP connections + recent forwarded download domains
    std::vector<BypassEntry> collect_bypassed(const std::string& proxy_ip) {
        std::vector<BypassEntry> out;
        std::set<std::string> seen_domains;

        // 1. Find PIDs of GamingServices.exe / GamingServicesNet.exe
        std::unordered_map<DWORD, std::string> target_pids;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    std::wstring wn = pe.szExeFile;
                    std::wstring wl = wn;
                    std::transform(wl.begin(), wl.end(), wl.begin(), ::towlower);
                    if (wl == L"gamingservicesnet.exe" || wl == L"gamingservices.exe") {
                        int n = WideCharToMultiByte(CP_UTF8, 0, wn.data(), static_cast<int>(wn.size()), nullptr, 0, nullptr, nullptr);
                        std::string name(n, '\0');
                        WideCharToMultiByte(CP_UTF8, 0, wn.data(), static_cast<int>(wn.size()), name.data(), n, nullptr, nullptr);
                        target_pids[pe.th32ProcessID] = name;
                    }
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);
        }

        // 2. Enumerate active TCP connections for those PIDs via GetExtendedTcpTable
        struct ConnAgg {
            std::string ip;
            uint16_t port = 0;
            std::string proc;
            int count = 0;
        };
        std::map<std::string, ConnAgg> active_remotes;

        DWORD tbl_size = 0;
        GetExtendedTcpTable(nullptr, &tbl_size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (tbl_size > 0) {
            std::vector<uint8_t> buf(tbl_size);
            if (GetExtendedTcpTable(buf.data(), &tbl_size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                auto* tbl = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    auto pit = target_pids.find(row.dwOwningPid);
                    if (pit == target_pids.end()) continue;
                    if (row.dwRemoteAddr == 0) continue;

                    char ipbuf[32]{};
                    in_addr ia{};
                    ia.s_addr = row.dwRemoteAddr;
                    if (!inet_ntop(AF_INET, &ia, ipbuf, sizeof(ipbuf))) continue;
                    std::string rip = ipbuf;
                    if (rip == "127.0.0.1" || rip == "0.0.0.0" || rip == proxy_ip) continue;

                    uint16_t rport = ntohs(static_cast<uint16_t>(row.dwRemotePort));
                    if (rport != 80) continue; // Only HTTP:80 game downloads can be transparently accelerated; ignore HTTPS:443 APIs

                    std::string key = rip + ":" + std::to_string(rport);
                    auto& agg = active_remotes[key];
                    agg.ip = rip;
                    agg.port = rport;
                    agg.proc = pit->second;
                    agg.count++;
                }
            }
        }

        // 3. Correlate active GamingServices connections with our DNS reverse map
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (const auto& [key, agg] : active_remotes) {
                BypassEntry e;
                e.remote_ip = agg.ip;
                e.remote_port = agg.port;
                e.conn_count = agg.count;
                e.source = agg.proc + " (活跃 x" + std::to_string(agg.count) + ")";
                auto it = ip_to_domain_.find(agg.ip);
                if (it != ip_to_domain_.end()) {
                    e.domain = it->second.first;
                    seen_domains.insert(e.domain);
                } else {
                    e.domain = ""; // Unknown / cached before proxy started
                }
                out.push_back(std::move(e));
            }

            // 4. Also include recently forwarded Xbox/CDN/Delivery domains not already shown
            for (const auto& [dom, info] : recent_domains_) {
                if (seen_domains.count(dom)) continue;
                BypassEntry e;
                e.domain = dom;
                e.remote_ip = info.first;
                e.remote_port = 80;
                e.conn_count = 0;
                e.source = TRS("DNS 放行记录", "DNS Pass-through");
                out.push_back(std::move(e));
            }
        }

        // Sort: active GamingServices port 80 connections first, then other active, then DNS records
        std::stable_sort(out.begin(), out.end(), [](const BypassEntry& a, const BypassEntry& b) {
            int sa = (a.conn_count > 0 ? (a.remote_port == 80 ? 0 : 1) : 2);
            int sb = (b.conn_count > 0 ? (b.remote_port == 80 ? 0 : 1) : 2);
            if (sa != sb) return sa < sb;
            return a.conn_count > b.conn_count;
        });
        return out;
    }

    // Append selected domains to domains.txt (deduplicating against existing lines)
    static int append_domains_to_file(const std::string& path, const std::vector<std::string>& domains) {
        std::set<std::string> existing;
        {
            std::ifstream ifs(path);
            std::string line;
            while (std::getline(ifs, line)) {
                size_t hash = line.find('#');
                if (hash != std::string::npos) line.erase(hash);
                std::istringstream iss(line);
                std::string d;
                if (iss >> d) existing.insert(to_lower(d));
            }
        }

        std::ofstream ofs(path, std::ios::app);
        if (!ofs) return 0;
        int added = 0;
        for (const auto& raw : domains) {
            std::string d = to_lower(raw);
            if (d.empty() || existing.count(d)) continue;
            ofs << d << "\n";
            existing.insert(d);
            ++added;
        }
        return added;
    }

private:
    std::mutex mu_;
    std::function<void()> on_update_;
    std::unordered_map<std::string, std::pair<std::string, std::chrono::steady_clock::time_point>> ip_to_domain_;
    std::map<std::string, std::pair<std::string, std::chrono::steady_clock::time_point>> recent_domains_;

    static std::string to_lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    static bool skip_dns_name(const uint8_t* pkt, size_t len, size_t& pos) {
        int jumps = 0;
        while (pos < len && jumps < 64) {
            uint8_t b = pkt[pos];
            if (b == 0) {
                ++pos;
                return true;
            }
            if ((b & 0xC0) == 0xC0) {
                if (pos + 2 > len) return false;
                pos += 2;
                return true;
            }
            pos += 1 + b;
            ++jumps;
        }
        return false;
    }

    static bool is_interesting_domain(const std::string& d) {
        // Exclude HTTPS-only metadata / auth / Windows certificate trust list domains
        if (d == "packagespc.xboxlive.com" || d == "ctldl.windowsupdate.com" ||
            d.find(".auth.xboxlive.com") != std::string::npos ||
            d.find(".mgt.xboxlive.com") != std::string::npos ||
            d == "sisu.xboxlive.com" ||
            d == "xsts.auth.xboxlive.com" ||
            d == "user.auth.xboxlive.com") {
            return false;
        }
        return d.find("xbox") != std::string::npos ||
               d.find("delivery") != std::string::npos ||
               d.find("dlassets") != std::string::npos ||
               d.find("xvcf") != std::string::npos ||
               d.find("gcdn") != std::string::npos ||
               d.find("fastly") != std::string::npos ||
               d.find("akamai") != std::string::npos ||
               d.find("edgesuite") != std::string::npos ||
               d.find("windowsupdate") != std::string::npos ||
               d.find("msedge") != std::string::npos;
    }
};

} // namespace xsp
