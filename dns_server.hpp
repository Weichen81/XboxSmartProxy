#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include "bypass_tracker.hpp"
#include "i18n.hpp"
#include "logger.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace xsp {

struct DomainRule {
    std::string pattern;     // exact ("assets1.xboxlive.com") or wildcard ("*.tlu.dl.delivery.mp.microsoft.com")
    std::string target_ip;   // empty => redirect to local proxy IP
    bool is_wildcard = false;
};

class DomainRouter {
public:
    void init_defaults() {
        std::lock_guard<std::mutex> lk(mu_);
        rules_.clear();
        const std::vector<std::string> defaults = {
            "assets1.xboxlive.com",
            "assets2.xboxlive.com",
            "assets1.xboxlive.cn",
            "assets2.xboxlive.cn",
            "xvcf1.xboxlive.com",
            "xvcf2.xboxlive.com",
            "xvcf1.xboxlive.cn",
            "xvcf2.xboxlive.cn",
            "dlassets.xboxlive.com",
            "dlassets2.xboxlive.com",
            "dlassets.xboxlive.cn",
            "dlassets2.xboxlive.cn",
            "d1.xboxlive.com",
            "d2.xboxlive.com",
            "d1.xboxlive.cn",
            "d2.xboxlive.cn",
            "5.xb.delivery.microsoft.com",
            "*.xb.delivery.microsoft.com",
            "assets1.xboxlive.com.edgesuite.net",
            "cl-glcb907925.gcdn.co",
            "fg.microsoft.map.fastly.net",
            "bg.microsoft.map.fastly.net",
            "dl.delivery.mp.microsoft.com",
            "*.dl.delivery.mp.microsoft.com"
        };
        for (const auto& d : defaults) add_rule_locked(d, "");
    }

    void ensure_config_file(const std::string& path) {
        config_path_ = path;
        if (!std::filesystem::exists(path)) {
            std::ofstream ofs(path);
            ofs << "# XboxSmartProxy custom domain redirect rules (hot-reloaded automatically)\n"
                << "# Format:\n"
                << "#   domain.example.com                -> redirect to local smart proxy\n"
                << "#   *.tlu.dl.delivery.mp.microsoft.com -> wildcard redirect to local smart proxy\n"
                << "#   custom.host.com 1.2.3.4           -> redirect directly to a fixed IPv4\n"
                << "#\n"
                << "# Built-in defaults already cover *.xboxlive.com/.cn and *.tlu.dl.delivery.mp.microsoft.com.\n"
                << "# Add any extra domains below:\n";
            ofs.close();
        }
        reload_if_changed(true);
    }

    void add_custom_rule(const std::string& pattern, const std::string& target_ip = "") {
        std::lock_guard<std::mutex> lk(mu_);
        add_rule_locked(pattern, target_ip);
    }

    void reload_if_changed(bool force = false) {
        if (config_path_.empty()) return;
        std::error_code ec;
        auto mtime = std::filesystem::last_write_time(config_path_, ec);
        if (ec) return;
        if (!force && mtime == last_mtime_) return;
        last_mtime_ = mtime;

        init_defaults();
        std::ifstream ifs(config_path_);
        if (!ifs) return;
        std::lock_guard<std::mutex> lk(mu_);
        std::string line;
        int custom_count = 0;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t hash = line.find('#');
            if (hash != std::string::npos) line.erase(hash);
            std::istringstream iss(line);
            std::string pat, ip;
            if (!(iss >> pat)) continue;
            iss >> ip;
            add_rule_locked(pat, ip);
            ++custom_count;
        }
        if (custom_count > 0) {
            std::cout << "[DNS] Loaded " << custom_count << " custom domain rule(s) from " << config_path_ << "\n";
        }
    }

    // Returns true if domain should be hijacked; sets out_ip to target IP
    bool match(const std::string& domain_in, const std::string& proxy_ip, std::string& out_ip) {
        reload_if_changed(false);
        std::string d = to_lower(domain_in);
        if (!d.empty() && d.back() == '.') d.pop_back();

        std::lock_guard<std::mutex> lk(mu_);
        // Match exact rules first, then wildcard rules
        for (const auto& r : rules_) {
            if (!r.is_wildcard && d == r.pattern) {
                out_ip = r.target_ip.empty() ? proxy_ip : r.target_ip;
                return true;
            }
        }
        for (const auto& r : rules_) {
            if (r.is_wildcard) {
                // r.pattern stores ".suffix.com"
                if (d.size() > r.pattern.size() &&
                    d.compare(d.size() - r.pattern.size(), r.pattern.size(), r.pattern) == 0) {
                    out_ip = r.target_ip.empty() ? proxy_ip : r.target_ip;
                    return true;
                }
            }
        }
        return false;
    }

private:
    std::mutex mu_;
    std::vector<DomainRule> rules_;
    std::string config_path_;
    std::filesystem::file_time_type last_mtime_{};

    static std::string to_lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    void add_rule_locked(const std::string& pat_raw, const std::string& ip) {
        std::string p = to_lower(pat_raw);
        if (p.empty()) return;
        DomainRule r;
        r.target_ip = ip;
        if (p.size() > 2 && p[0] == '*' && p[1] == '.') {
            r.is_wildcard = true;
            r.pattern = p.substr(1); // keep leading dot ".xxx.com"
        } else {
            r.is_wildcard = false;
            r.pattern = p;
        }
        rules_.push_back(std::move(r));
    }
};

// Lightweight built-in UDP DNS server (avoids touching Windows hosts file)
class LocalDnsServer {
public:
    LocalDnsServer(const std::string& listen_ip, uint16_t port,
                   const std::string& proxy_ip, const std::string& upstream_dns,
                   DomainRouter& router, BypassTracker* tracker = nullptr)
        : listen_ip_(listen_ip), port_(port), proxy_ip_(proxy_ip),
          upstream_dns_(upstream_dns), router_(router), tracker_(tracker) {}

    bool start_async() {
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        if (inet_pton(AF_INET, listen_ip_.c_str(), &addr.sin_addr) != 1) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
            return false;
        }

        if (bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            std::cerr << "[DNS] bind(" << listen_ip_ << ":" << port_ << ") failed: " << WSAGetLastError() << "\n";
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
            return false;
        }

        running_ = true;
        std::cout << "[DNS] Listening UDP " << listen_ip_ << ":" << port_
                  << " (upstream: " << upstream_dns_ << ", redirect -> " << proxy_ip_ << ")\n";

        thread_ = std::thread([this]() { serve_loop(); });
        return true;
    }

    void stop() {
        running_ = false;
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
        if (thread_.joinable()) thread_.join();
    }

private:
    std::string listen_ip_;
    uint16_t port_;
    std::string proxy_ip_;
    std::string upstream_dns_;
    DomainRouter& router_;
    BypassTracker* tracker_ = nullptr;
    SOCKET sock_ = INVALID_SOCKET;
    std::atomic<bool> running_{false};
    std::thread thread_;

    static bool parse_qname(const uint8_t* pkt, size_t len, size_t& pos, std::string& out_name) {
        out_name.clear();
        while (pos < len) {
            uint8_t label_len = pkt[pos++];
            if (label_len == 0) return true;
            if ((label_len & 0xC0) != 0 || pos + label_len > len) return false;
            if (!out_name.empty()) out_name.push_back('.');
            out_name.append(reinterpret_cast<const char*>(pkt + pos), label_len);
            pos += label_len;
        }
        return false;
    }

    static std::vector<uint8_t> build_a_response(const uint8_t* req, size_t q_end,
                                                 const std::string& ip_str, bool empty_noerror) {
        std::vector<uint8_t> resp(req, req + q_end);
        // Header flags: QR=1, AA=1, RD=req.RD, RA=1, RCODE=0
        resp[2] = 0x85 | (req[2] & 0x01);
        resp[3] = 0x80;
        resp[6] = 0x00;
        resp[7] = empty_noerror ? 0x00 : 0x01; // ANCOUNT
        resp[8] = resp[9] = resp[10] = resp[11] = 0x00;

        if (!empty_noerror) {
            in_addr ip{};
            inet_pton(AF_INET, ip_str.c_str(), &ip);
            // Pointer to QNAME at offset 12 (0xC00C)
            uint8_t rr[16] = {
                0xC0, 0x0C,             // NAME
                0x00, 0x01,             // TYPE A
                0x00, 0x01,             // CLASS IN
                0x00, 0x00, 0x00, 0x3C, // TTL 60s
                0x00, 0x04,             // RDLENGTH 4
                0, 0, 0, 0
            };
            std::memcpy(rr + 12, &ip.s_addr, 4);
            resp.insert(resp.end(), rr, rr + sizeof(rr));
        }
        return resp;
    }

    void forward_upstream(std::vector<uint8_t> pkt, sockaddr_in client_addr, std::string qname) {
        SOCKET up = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (up == INVALID_SOCKET) return;
        DWORD to = 2500;
        setsockopt(up, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));

        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, upstream_dns_.c_str(), &dst.sin_addr);

        sendto(up, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0,
               reinterpret_cast<sockaddr*>(&dst), sizeof(dst));

        uint8_t buf[2048];
        int n = recvfrom(up, reinterpret_cast<char*>(buf), sizeof(buf), 0, nullptr, nullptr);
        closesocket(up);

        if (n > 0 && sock_ != INVALID_SOCKET) {
            if (tracker_) tracker_->record_dns_response(qname, buf, static_cast<size_t>(n));
            sendto(sock_, reinterpret_cast<const char*>(buf), n, 0,
                   reinterpret_cast<sockaddr*>(&client_addr), sizeof(client_addr));
        }
    }

    void serve_loop() {
        uint8_t buf[2048];
        while (running_) {
            sockaddr_in cli{};
            int cli_len = sizeof(cli);
            int n = recvfrom(sock_, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&cli), &cli_len);
            if (n < 12) {
                if (!running_) break;
                continue;
            }

            size_t pos = 12;
            std::string qname;
            if (!parse_qname(buf, static_cast<size_t>(n), pos, qname) || pos + 4 > static_cast<size_t>(n)) {
                continue;
            }
            uint16_t qtype = (static_cast<uint16_t>(buf[pos]) << 8) | buf[pos + 1];
            size_t q_end = pos + 4;

            std::string target_ip;
            if (router_.match(qname, proxy_ip_, target_ip)) {
                if (qtype == 1) { // A
                    auto resp = build_a_response(buf, q_end, target_ip, false);
                    sendto(sock_, reinterpret_cast<const char*>(resp.data()), static_cast<int>(resp.size()), 0,
                           reinterpret_cast<sockaddr*>(&cli), cli_len);
                    log_info(std::string(TRS("[DNS] 劫持 ", "[DNS] Hijack ")) + qname + " -> " + target_ip);
                    continue;
                } else if (qtype == 28) { // AAAA -> return empty NOERROR so client uses IPv4 proxy
                    auto resp = build_a_response(buf, q_end, target_ip, true);
                    sendto(sock_, reinterpret_cast<const char*>(resp.data()), static_cast<int>(resp.size()), 0,
                           reinterpret_cast<sockaddr*>(&cli), cli_len);
                    continue;
                }
            }

            if (qtype == 1) {
                std::string ql = qname;
                std::transform(ql.begin(), ql.end(), ql.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (ql.find("xbox") != std::string::npos || ql.find("delivery") != std::string::npos ||
                    ql.find("dlassets") != std::string::npos || ql.find("xvcf") != std::string::npos) {
                    log_info(std::string(TRS("[DNS-Pass] 放行未劫持域名: ", "[DNS-Pass] Pass-through domain: ")) + qname);
                }
            }

            std::vector<uint8_t> pkt(buf, buf + n);
            std::thread([this, pkt = std::move(pkt), cli, qname]() mutable {
                forward_upstream(std::move(pkt), cli, std::move(qname));
            }).detach();
        }
    }
};

} // namespace xsp
