#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include "i18n.hpp"
#include "node_pool.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace xsp {

class AppConfigManager {
public:
    static std::string exe_dir() {
        char buf[MAX_PATH]{};
        DWORD len = GetModuleFileNameA(nullptr, buf, MAX_PATH);
        std::string p(buf, len);
        size_t slash = p.find_last_of("\\/");
        return (slash != std::string::npos) ? p.substr(0, slash) : ".";
    }

    static std::string exe_path() {
        char buf[MAX_PATH]{};
        DWORD len = GetModuleFileNameA(nullptr, buf, MAX_PATH);
        return std::string(buf, len);
    }

    static std::string default_config_path() {
        return exe_dir() + "\\config.ini";
    }

    static bool is_admin() {
        BOOL admin = FALSE;
        SID_IDENTIFIER_AUTHORITY nt_auth = SECURITY_NT_AUTHORITY;
        PSID admin_group = nullptr;
        if (AllocateAndInitializeSid(&nt_auth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                     DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &admin_group)) {
            CheckTokenMembership(nullptr, admin_group, &admin);
            FreeSid(admin_group);
        }
        return admin != FALSE;
    }

    // Detect primary LAN IPv4 by asking OS routing table for route to 223.5.5.5
    static std::string detect_lan_ip() {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return "127.0.0.1";
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "223.5.5.5", &dst.sin_addr);
        std::string ip = "127.0.0.1";
        if (connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0) {
            sockaddr_in local{};
            int len = sizeof(local);
            if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) == 0) {
                char buf[64]{};
                if (inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf))) {
                    ip = buf;
                }
            }
        }
        closesocket(s);
        return ip;
    }

    static bool load(const std::string& path, ProxyConfig& cfg) {
        std::ifstream ifs(path);
        if (!ifs) return false;
        std::string line;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = RegionDb::trim(line.substr(0, eq));
            std::string v = RegionDb::trim(line.substr(eq + 1));
            if (k == "region" || k == "province") cfg.local_region = v;
            else if (k == "isp") cfg.local_isp = RegionDb::normalize_isp(v);
            else if (k == "listen_ip") cfg.listen_ip = v;
            else if (k == "listen_port") { try { cfg.listen_port = static_cast<uint16_t>(std::stoi(v)); } catch (...) {} }
            else if (k == "enable_dns") cfg.enable_dns = (v == "1" || v == "true" || v == "yes");
            else if (k == "dns_port") { try { cfg.dns_port = static_cast<uint16_t>(std::stoi(v)); } catch (...) {} }
            else if (k == "proxy_ip") cfg.proxy_ip = v;
            else if (k == "upstream_dns") cfg.upstream_dns = v;
            else if (k == "resource_dir") cfg.resource_dir = v;
            else if (k == "ip_base_url") cfg.ip_base_url = v;
            else if (k == "domains_file") cfg.domains_file = v;
            else if (k == "min_speed") { try { cfg.min_first_chunk_mbs = std::stod(v); } catch (...) {} }
            else if (k == "auto_speedtest") cfg.auto_speedtest = (v == "1" || v == "true" || v == "yes");
            else if (k == "enable_notifications") cfg.enable_notifications = (v == "1" || v == "true" || v == "yes");
            else if (k == "auto_restart_gaming_services") cfg.auto_restart_gaming_services = (v == "1" || v == "true" || v == "yes");
            else if (k == "language") cfg.language = v;
        }
        return true;
    }

    static bool save(const std::string& path, const ProxyConfig& cfg) {
        std::ofstream ofs(path);
        if (!ofs) return false;
        ofs << "# XboxSmartProxy configuration (UTF-8)\n"
            << "region=" << cfg.local_region << "\n"
            << "isp=" << cfg.local_isp << "\n"
            << "listen_ip=" << cfg.listen_ip << "\n"
            << "listen_port=" << cfg.listen_port << "\n"
            << "enable_dns=" << (cfg.enable_dns ? "true" : "false") << "\n"
            << "dns_port=" << cfg.dns_port << "\n"
            << "proxy_ip=" << cfg.proxy_ip << "\n"
            << "upstream_dns=" << cfg.upstream_dns << "\n"
            << "resource_dir=" << cfg.resource_dir << "\n"
            << "ip_base_url=" << cfg.ip_base_url << "\n"
            << "domains_file=" << cfg.domains_file << "\n"
            << "min_speed=" << cfg.min_first_chunk_mbs << "\n"
            << "auto_speedtest=" << (cfg.auto_speedtest ? "true" : "false") << "\n"
            << "enable_notifications=" << (cfg.enable_notifications ? "true" : "false") << "\n"
            << "auto_restart_gaming_services=" << (cfg.auto_restart_gaming_services ? "true" : "false") << "\n"
            << "language=" << cfg.language << "\n";
        return true;
    }

    // Run hidden process and return exit code
    static int run_hidden_cmd(const std::string& cmdline) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, cmdline.c_str(), -1, nullptr, 0);
        if (wlen <= 0) return -1;
        std::vector<wchar_t> mutable_cmd(static_cast<size_t>(wlen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, cmdline.c_str(), -1, mutable_cmd.data(), wlen);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return -1;
        }
        WaitForSingleObject(pi.hProcess, 8000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return static_cast<int>(code);
    }

    static bool is_autostart_enabled() {
        return run_hidden_cmd("schtasks.exe /Query /TN \"XboxSmartProxy\"") == 0;
    }

    static bool set_autostart(bool enable) {
        if (enable) {
            std::string tr = "\\\"" + exe_path() + "\\\" --tray";
            std::string cmd = "schtasks.exe /Create /TN \"XboxSmartProxy\" /TR \"" + tr +
                              "\" /SC ONLOGON /RL HIGHEST /F";
            return run_hidden_cmd(cmd) == 0;
        } else {
            return run_hidden_cmd("schtasks.exe /Delete /TN \"XboxSmartProxy\" /F") == 0;
        }
    }

    static void restart_gaming_services() {
        log_info(TRS("[Service] 正在重启 GamingServices / GamingServicesNet 以清除旧连接缓存...",
                     "[Service] Restarting GamingServices / GamingServicesNet to clear old cache..."));
        run_hidden_cmd("cmd.exe /c \"net stop GamingServicesNet /y >nul 2>&1 & net stop GamingServices /y >nul 2>&1 & net start GamingServices >nul 2>&1 & net start GamingServicesNet >nul 2>&1\"");
        log_info(TRS("[Service] GamingServices 重启完成，Xbox 下载将自动走智能分层代理。",
                     "[Service] GamingServices restarted. Xbox downloads will now route through Smart Proxy."));
    }

    // Remove the 3 temporary hosts entries added during earlier troubleshooting
    static bool clean_legacy_hosts(int* removed_count = nullptr) {
        const std::string hosts_path = R"(C:\Windows\System32\drivers\etc\hosts)";
        std::ifstream ifs(hosts_path);
        if (!ifs) return false;
        std::vector<std::string> kept;
        std::string line;
        int removed = 0;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            bool is_temp =
                (line.find("# XboxDownload supplement") != std::string::npos) ||
                (line.find("msedge.b.tlu.dl.delivery.mp.microsoft.com") != std::string::npos) ||
                (line.find("14.tlu.dl.delivery.mp.microsoft.com") != std::string::npos) ||
                (line.find("msedge.f.tlu.dl.delivery.mp.microsoft.com") != std::string::npos);
            if (is_temp) {
                ++removed;
            } else {
                kept.push_back(line);
            }
        }
        ifs.close();
        // Trim trailing empty lines left behind
        while (!kept.empty() && kept.back().empty()) kept.pop_back();

        if (removed_count) *removed_count = removed;
        if (removed == 0) return true;

        std::ofstream ofs(hosts_path, std::ios::trunc);
        if (!ofs) return false;
        for (const auto& l : kept) ofs << l << "\n";
        return true;
    }
};

// Automatically takes over the active NIC's IPv4 DNS on startup and restores it cleanly on exit
class SystemDnsManager {
public:
    ~SystemDnsManager() { restore(); }

    // Step 1 (read-only): detect active NIC and original upstream DNS without touching system settings
    bool detect_original_dns(const std::string& listen_ip, std::string& out_upstream_dns) {
        if (!find_interface_for_ip(listen_ip)) return false;
        if (!orig_dns_list_.empty() && orig_dns_list_[0] != listen_ip && orig_dns_list_[0] != "127.0.0.1") {
            out_upstream_dns = orig_dns_list_[0];
        }
        return true;
    }

    // Step 2 (write): only call AFTER LocalDnsServer has successfully bound UDP port 53
    bool apply_takeover(const std::string& listen_ip) {
        if (iface_name_.empty() && !find_interface_for_ip(listen_ip)) return false;

        // If NIC DNS was already stuck at listen_ip / 127.0.0.1 from a prior crash, still mark taken_over_
        // and restore to DHCP on exit so the PC is never left stranded without DNS.
        if (!orig_dns_list_.empty() && (orig_dns_list_[0] == listen_ip || orig_dns_list_[0] == "127.0.0.1")) {
            was_dhcp_ = true;
            taken_over_ = true;
            log_info(std::string(TRS("[SysDNS] 检测到网卡 \"", "[SysDNS] Detected leftover DNS on NIC \"")) + iface_name_ +
                     TRS("\" 已指向本机，退出时将自动还原为 DHCP", "\" pointing to local IP; will restore to DHCP on exit"));
            return true;
        }

        std::string cmd = "netsh interface ipv4 set dnsservers name=\"" + iface_name_ +
                          "\" static " + listen_ip + " primary validate=no";
        if (AppConfigManager::run_hidden_cmd(cmd) == 0) {
            AppConfigManager::run_hidden_cmd("ipconfig /flushdns");
            taken_over_ = true;
            if (was_dhcp_ || orig_dns_list_.empty()) {
                log_info(std::string(TRS("[SysDNS] 已自动接管网卡 \"", "[SysDNS] Auto-configured NIC \"")) + iface_name_ +
                         TRS("\" DNS -> ", "\" DNS -> ") + listen_ip +
                         TRS(" (退出时自动还原为 DHCP)", " (will restore to DHCP on exit)"));
            } else {
                log_info(std::string(TRS("[SysDNS] 已自动接管网卡 \"", "[SysDNS] Auto-configured NIC \"")) + iface_name_ +
                         TRS("\" DNS -> ", "\" DNS -> ") + listen_ip +
                         TRS(" (原静态 DNS ", " (original static DNS ") + orig_dns_list_[0] +
                         TRS(" 已设为上游，退出时自动还原)", " set as upstream; will restore on exit)"));
            }
            return true;
        }
        return false;
    }

    bool detect_and_takeover(const std::string& listen_ip, std::string& out_upstream_dns) {
        if (!detect_original_dns(listen_ip, out_upstream_dns)) return false;
        return apply_takeover(listen_ip);
    }

    void restore() {
        if (!taken_over_ || iface_name_.empty()) return;
        taken_over_ = false;
        if (was_dhcp_ || orig_dns_list_.empty()) {
            AppConfigManager::run_hidden_cmd(
                "netsh interface ipv4 set dnsservers name=\"" + iface_name_ + "\" dhcp");
        } else {
            AppConfigManager::run_hidden_cmd(
                "netsh interface ipv4 set dnsservers name=\"" + iface_name_ +
                "\" static " + orig_dns_list_[0] + " primary validate=no");
            for (size_t i = 1; i < orig_dns_list_.size(); ++i) {
                AppConfigManager::run_hidden_cmd(
                    "netsh interface ipv4 add dnsservers name=\"" + iface_name_ +
                    "\" " + orig_dns_list_[i] + " index=" + std::to_string(i + 1) + " validate=no");
            }
        }
        AppConfigManager::run_hidden_cmd("ipconfig /flushdns");
    }

private:
    std::string iface_name_;
    std::vector<std::string> orig_dns_list_;
    bool was_dhcp_ = false;
    bool taken_over_ = false;

    static std::string wide_to_utf8_local(const wchar_t* w) {
        if (!w || !*w) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) return {};
        std::string out(n - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
        return out;
    }

    bool find_interface_for_ip(const std::string& target_ip) {
        ULONG buf_len = 16384;
        std::vector<uint8_t> buf(buf_len);
        ULONG ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr,
                                         reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &buf_len);
        if (ret == ERROR_BUFFER_OVERFLOW) {
            buf.resize(buf_len);
            ret = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr,
                                       reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &buf_len);
        }
        if (ret != NO_ERROR) return false;

        for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) {
            bool ip_match = false;
            for (auto* ua = a->FirstUnicastAddress; ua; ua = ua->Next) {
                if (ua->Address.lpSockaddr && ua->Address.lpSockaddr->sa_family == AF_INET) {
                    auto* sin = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
                    char ipbuf[64]{};
                    if (inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf)) && target_ip == ipbuf) {
                        ip_match = true;
                        break;
                    }
                }
            }
            if (!ip_match) continue;

            iface_name_ = wide_to_utf8_local(a->FriendlyName);
            was_dhcp_ = is_adapter_dns_dhcp(a->AdapterName);
            orig_dns_list_.clear();
            for (auto* da = a->FirstDnsServerAddress; da; da = da->Next) {
                if (da->Address.lpSockaddr && da->Address.lpSockaddr->sa_family == AF_INET) {
                    auto* sin = reinterpret_cast<sockaddr_in*>(da->Address.lpSockaddr);
                    char ipbuf[64]{};
                    if (inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf))) {
                        orig_dns_list_.emplace_back(ipbuf);
                    }
                }
            }
            return !iface_name_.empty();
        }
        return false;
    }

    static bool is_adapter_dns_dhcp(const char* adapter_guid) {
        if (!adapter_guid || !*adapter_guid) return true;
        std::string subkey = "SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\";
        subkey += adapter_guid;
        HKEY hk = nullptr;
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_READ, &hk) != ERROR_SUCCESS) {
            return true;
        }
        char buf[256]{};
        DWORD sz = sizeof(buf);
        DWORD type = 0;
        LONG rc = RegQueryValueExA(hk, "NameServer", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
        RegCloseKey(hk);
        // Empty or missing NameServer means DNS is obtained automatically via DHCP
        return (rc != ERROR_SUCCESS || buf[0] == '\0');
    }
};

} // namespace xsp
