#pragma once

#include "i18n.hpp"
#include "logger.hpp"
#include "region_db.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <vector>

namespace xsp {

enum class Tier : int {
    Tier1_LocalSameIsp = 1,
    Tier2_NationalSameIsp = 2,
    Tier3_DomesticCrossIsp = 3,
    Tier4_GlobalFallback = 4
};

inline const char* tier_name(Tier t) {
    switch (t) {
        case Tier::Tier1_LocalSameIsp: return "T1-Local";
        case Tier::Tier2_NationalSameIsp: return "T2-NatISP";
        case Tier::Tier3_DomesticCrossIsp: return "T3-CrossISP";
        case Tier::Tier4_GlobalFallback: return "T4-Global";
    }
    return "Unknown";
}

struct Node {
    std::string ip;
    std::string location;
    std::string host_override; // e.g. "assets2.xboxlive.cn" or "assets2.xboxlive.com"
    Tier tier = Tier::Tier1_LocalSameIsp;
    int latency_ms = 9999;
    double speed_mbs = 0.0;
    bool tested = false;
};

struct ProxyConfig {
    std::string listen_ip = "auto";
    uint16_t listen_port = 80;
    std::string resource_dir = R"(D:\Applications\XboxDownload\Resource)";
    std::string ip_base_url = "https://raw.githubusercontent.com/skydevil88/XboxDownload/master/IP/";
    bool update_ips = false;
    std::string local_region = "上海"; // accepts city/province/pinyin: 上海, shanghai, 厦门, xiamen...
    std::string local_isp = "电信";
    int connect_timeout_ms = 1200;
    int header_timeout_ms = 1500;
    int probe_bytes = 524288; // 512KB first-chunk speed check
    double min_first_chunk_mbs = 6.0;
    bool enable_dns = true;
    uint16_t dns_port = 53;
    std::string proxy_ip = "auto";
    std::string upstream_dns = "202.96.209.133";
    std::string domains_file = R"(D:\Copilot\XboxSmartProxy\domains.txt)";
    bool auto_speedtest = true;
    bool enable_notifications = true;
    bool auto_restart_gaming_services = true;
    std::string language = "auto"; // "auto" (follow OS), "zh", "en"
    bool start_hidden_tray = false;
    bool cli_only = false;
    bool verbose = true;
};

class NodePool {
public:
    bool load(const ProxyConfig& cfg) {
        ResolvedRegion reg = RegionDb::resolve(cfg.local_region);
        std::string isp = RegionDb::normalize_isp(cfg.local_isp);

        std::vector<Node> t1, t2, t3, t4;
        std::vector<Node> a1, a2, a3;

        load_cn1(cfg.resource_dir + "\\IP.XboxCn1.txt", reg, isp, t1, t2, t3);
        load_app(cfg.resource_dir + "\\IP.XboxApp.txt", reg, isp, a1, a2, a3);
        init_global_fallback(cfg.resource_dir + "\\IP.Akamai.txt", t4);

        {
            std::unique_lock<std::shared_mutex> lk(mu_);
            resolved_region_ = reg;
            active_isp_ = isp;
            tier1_cn_ = std::move(t1);
            tier2_cn_ = std::move(t2);
            tier3_cn_ = std::move(t3);
            tier4_global_ = std::move(t4);
            app_tier1_ = std::move(a1);
            app_tier2_ = std::move(a2);
            app_tier3_ = std::move(a3);
        }
        return !t1.empty() || !t2.empty() || !t4.empty() || has_any_nodes();
    }

    bool has_any_nodes() const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        return !tier1_cn_.empty() || !tier2_cn_.empty() || !tier4_global_.empty();
    }

    ResolvedRegion current_region() const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        return resolved_region_;
    }

    std::string current_isp() const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        return active_isp_;
    }

    std::vector<Node> copy_cn_tier(Tier t) const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        switch (t) {
            case Tier::Tier1_LocalSameIsp: return tier1_cn_;
            case Tier::Tier2_NationalSameIsp: return tier2_cn_;
            case Tier::Tier3_DomesticCrossIsp: return tier3_cn_;
            case Tier::Tier4_GlobalFallback: return tier4_global_;
        }
        return tier4_global_;
    }

    // Returns true if at least one T4-Global node is untested or passed speedtest (< 9999 ms)
    bool has_healthy_tier4() const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        for (const auto& n : tier4_global_) {
            if (!n.tested || n.latency_ms < 9999) return true;
        }
        return false;
    }

    std::vector<Node> copy_app_tier(int idx) const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        if (idx == 1) return app_tier1_;
        if (idx == 2) return app_tier2_;
        return app_tier3_;
    }

    void replace_cn_tiers(std::vector<Node> t1, std::vector<Node> t2,
                          std::vector<Node> t3, std::vector<Node> t4) {
        std::unique_lock<std::shared_mutex> lk(mu_);
        tier1_cn_ = std::move(t1);
        tier2_cn_ = std::move(t2);
        tier3_cn_ = std::move(t3);
        tier4_global_ = std::move(t4);
    }

    void print_summary() const {
        std::shared_lock<std::shared_mutex> lk(mu_);
        std::ostringstream oss;
        oss << "[NodePool] Region=" << resolved_region_.display_name
            << " ISP=" << active_isp_
            << " | CN1 T1:" << tier1_cn_.size()
            << " T2:" << tier2_cn_.size()
            << " T3:" << tier3_cn_.size()
            << " T4:" << tier4_global_.size()
            << " | App:" << (app_tier1_.size() + app_tier2_.size() + app_tier3_.size());
        log_info(oss.str());

        if (!tier1_cn_.empty()) {
            std::ostringstream s1;
            s1 << TRS("[NodePool] T1 本地优选候选: ", "[NodePool] T1 Local Candidates: ");
            for (size_t i = 0; i < std::min<size_t>(tier1_cn_.size(), 5); ++i)
                s1 << tier1_cn_[i].ip << "(" << tier1_cn_[i].location << ") ";
            log_info(s1.str());
        }
    }

private:
    mutable std::shared_mutex mu_;
    ResolvedRegion resolved_region_;
    std::string active_isp_ = "电信";

    std::vector<Node> tier1_cn_;
    std::vector<Node> tier2_cn_;
    std::vector<Node> tier3_cn_;
    std::vector<Node> tier4_global_;

    std::vector<Node> app_tier1_;
    std::vector<Node> app_tier2_;
    std::vector<Node> app_tier3_;

    static bool is_ipv4(const std::string& s) {
        if (s.find(':') != std::string::npos) return false;
        int dots = 0;
        for (char c : s) {
            if (c == '.') ++dots;
            else if (c < '0' || c > '9') return false;
        }
        return dots == 3 && s.size() >= 7 && s.size() <= 15;
    }

    static std::string extract_prov_key(const std::string& loc) {
        size_t pos = loc.find("中国");
        std::string s = (pos != std::string::npos) ? loc.substr(pos + 6) : loc;
        while (!s.empty() && s[0] == ' ') s.erase(s.begin());
        if (s.size() >= 6) return s.substr(0, 6);
        return s;
    }

    static int nearby_rank(const std::string& loc, const ResolvedRegion& reg) {
        if (!reg.city.empty() && loc.find(reg.city) != std::string::npos) return 0;
        if (!reg.province.empty() && loc.find(reg.province) != std::string::npos) return 1;
        for (size_t i = 0; i < reg.nearby_provinces.size(); ++i) {
            if (loc.find(reg.nearby_provinces[i]) != std::string::npos) {
                return static_cast<int>(2 + i);
            }
        }
        return 50;
    }

    void load_cn1(const std::string& path, const ResolvedRegion& reg, const std::string& local_isp,
                  std::vector<Node>& t1, std::vector<Node>& t2, std::vector<Node>& t3) {
        std::ifstream ifs(path);
        if (!ifs) {
            log_info("[NodePool] Warning: failed to open " + path);
            return;
        }
        std::vector<Node> city_hits;
        std::vector<Node> prov_hits;
        std::vector<Node> other_same_isp;
        std::vector<Node> cross_isp_all;

        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t tab = line.find_first_of(" \t");
            if (tab == std::string::npos) continue;
            std::string ip = line.substr(0, tab);
            if (!is_ipv4(ip)) continue;
            std::string loc = line.substr(tab);
            while (!loc.empty() && (loc[0] == ' ' || loc[0] == '\t' || loc[0] == '(')) loc.erase(loc.begin());
            while (!loc.empty() && (loc.back() == ')' || loc.back() == ' ')) loc.pop_back();

            bool is_same_isp = (loc.find(local_isp) != std::string::npos);
            bool is_city = (!reg.city.empty() && loc.find(reg.city) != std::string::npos);
            bool is_prov = (!reg.province.empty() && loc.find(reg.province) != std::string::npos);

            if (is_same_isp) {
                if (is_city) {
                    city_hits.push_back({ip, loc, "assets2.xboxlive.cn", Tier::Tier1_LocalSameIsp});
                } else if (is_prov) {
                    prov_hits.push_back({ip, loc, "assets2.xboxlive.cn", Tier::Tier1_LocalSameIsp});
                } else {
                    other_same_isp.push_back({ip, loc, "assets2.xboxlive.cn", Tier::Tier2_NationalSameIsp});
                }
            } else if (loc.find("电信") != std::string::npos ||
                       loc.find("联通") != std::string::npos ||
                       loc.find("移动") != std::string::npos) {
                cross_isp_all.push_back({ip, loc, "assets2.xboxlive.cn", Tier::Tier3_DomesticCrossIsp});
            }
        }

        // T1: Exact city first, then same province
        for (auto& n : city_hits) t1.push_back(std::move(n));
        for (auto& n : prov_hits) t1.push_back(std::move(n));

        // Sort other_same_isp by geographic proximity to the user's region
        std::stable_sort(other_same_isp.begin(), other_same_isp.end(), [&](const Node& a, const Node& b) {
            return nearby_rank(a.location, reg) < nearby_rank(b.location, reg);
        });

        // If local province has fewer than 3 IPv4 nodes, promote nearest neighboring nodes into T1
        std::set<std::string> seen_t2_prov;
        for (auto& n : other_same_isp) {
            if (t1.size() < 3 && nearby_rank(n.location, reg) < 10) {
                n.tier = Tier::Tier1_LocalSameIsp;
                t1.push_back(n);
                continue;
            }
            std::string pk = extract_prov_key(n.location);
            if (!pk.empty() && seen_t2_prov.insert(pk).second) {
                t2.push_back(n);
            }
        }

        // T3 Cross-ISP: prioritize user's own city/province/nearby provinces first
        std::stable_sort(cross_isp_all.begin(), cross_isp_all.end(), [&](const Node& a, const Node& b) {
            return nearby_rank(a.location, reg) < nearby_rank(b.location, reg);
        });
        std::set<std::string> seen_t3;
        for (auto& n : cross_isp_all) {
            std::string pk = extract_prov_key(n.location);
            std::string isp_tag = (n.location.find("电信") != std::string::npos) ? "CT"
                                : (n.location.find("联通") != std::string::npos) ? "CU" : "CM";
            if (seen_t3.insert(pk + "_" + isp_tag).second && t3.size() < 20) {
                t3.push_back(n);
            }
        }
    }

    void load_app(const std::string& path, const ResolvedRegion& reg, const std::string& local_isp,
                  std::vector<Node>& a1, std::vector<Node>& a2, std::vector<Node>& a3) {
        std::ifstream ifs(path);
        if (!ifs) return;
        std::set<std::string> seen_t2;
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t tab = line.find_first_of(" \t");
            if (tab == std::string::npos) continue;
            std::string ip = line.substr(0, tab);
            if (!is_ipv4(ip)) continue;
            std::string loc = line.substr(tab);
            while (!loc.empty() && (loc[0] == ' ' || loc[0] == '\t' || loc[0] == '(')) loc.erase(loc.begin());
            while (!loc.empty() && (loc.back() == ')' || loc.back() == ' ')) loc.pop_back();

            bool is_same_isp = (loc.find(local_isp) != std::string::npos);
            bool is_local = (!reg.province.empty() && loc.find(reg.province) != std::string::npos) ||
                            (!reg.city.empty() && loc.find(reg.city) != std::string::npos);
            std::string prov_key = extract_prov_key(loc);

            if (is_local && is_same_isp) {
                a1.push_back({ip, loc, "", Tier::Tier1_LocalSameIsp});
            } else if (is_same_isp && seen_t2.insert(prov_key).second && a2.size() < 12) {
                a2.push_back({ip, loc, "", Tier::Tier2_NationalSameIsp});
            } else if (a3.size() < 10) {
                a3.push_back({ip, loc, "", Tier::Tier3_DomesticCrossIsp});
            }
        }
    }

    void init_global_fallback(const std::string& akamai_path, std::vector<Node>& t4) {
        t4 = {
            {"199.232.210.172", "Fastly-HK-1", "assets2.xboxlive.com", Tier::Tier4_GlobalFallback},
            {"199.232.214.172", "Fastly-HK-2", "assets2.xboxlive.com", Tier::Tier4_GlobalFallback},
            {"23.208.12.166",   "Akamai-HK",   "assets2.xboxlive.com", Tier::Tier4_GlobalFallback},
            {"42.99.140.8",     "Global-Alt",  "assets2.xboxlive.com", Tier::Tier4_GlobalFallback}
        };

        std::ifstream ifs(akamai_path);
        if (!ifs) return;
        std::string line;
        int added = 0;
        while (std::getline(ifs, line) && added < 12) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t tab = line.find_first_of(" \t");
            if (tab == std::string::npos) continue;
            std::string ip = line.substr(0, tab);
            if (!is_ipv4(ip)) continue;
            std::string loc = line.substr(tab);
            while (!loc.empty() && (loc[0] == ' ' || loc[0] == '\t' || loc[0] == '(')) loc.erase(loc.begin());
            while (!loc.empty() && (loc.back() == ')' || loc.back() == ' ')) loc.pop_back();
            if (loc.find("香港") != std::string::npos || loc.find("日本") != std::string::npos ||
                loc.find("新加坡") != std::string::npos || loc.find("台湾") != std::string::npos ||
                loc.find("韩国") != std::string::npos) {
                t4.push_back({ip, "Akamai-" + loc, "assets2.xboxlive.com", Tier::Tier4_GlobalFallback});
                ++added;
            }
        }
    }
};

} // namespace xsp
