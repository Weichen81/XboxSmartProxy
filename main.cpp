#include "config.hpp"
#include "dns_server.hpp"
#include "http_proxy.hpp"
#include "ip_updater.hpp"
#include "logger.hpp"
#include "speed_tester.hpp"
#include "tray_ui.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

static xsp::SmartHttpProxy* g_proxy = nullptr;
static xsp::LocalDnsServer* g_dns = nullptr;
static xsp::TrayDashboardApp* g_ui = nullptr;
static std::atomic<bool> g_running{true};

static BOOL WINAPI console_handler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_CLOSE_EVENT) {
        g_running = false;
        if (g_ui) g_ui->request_quit();
        if (g_dns) g_dns->stop();
        if (g_proxy) g_proxy->stop();
        return TRUE;
    }
    return FALSE;
}

static void attach_parent_console_if_needed() {
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD ft = h_out ? GetFileType(h_out) : FILE_TYPE_UNKNOWN;
    if (ft == FILE_TYPE_UNKNOWN && GetConsoleWindow() == nullptr) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* f = nullptr;
            freopen_s(&f, "CONOUT$", "w", stdout);
            freopen_s(&f, "CONOUT$", "w", stderr);
        }
    }
    SetConsoleOutputCP(CP_UTF8);
}

static void print_usage(const char* argv0) {
    std::cout << "Usage: " << argv0 << " [options]\n"
              << "  --region <city/prov>  Local city or province in CN/Pinyin (e.g. 上海, shanghai, 厦门, xiamen)\n"
              << "  --isp <name>          Local ISP: 电信 / 联通 / 移动 (or telecom / unicom / mobile)\n"
              << "  --listen <ip>         HTTP listen IP (default: auto LAN IP)\n"
              << "  --port <port>         HTTP listen port (default: 80)\n"
              << "  --dns / --no-dns      Enable/disable built-in UDP DNS server (default: enabled)\n"
              << "  --dns-port <port>     DNS listen port (default: 53)\n"
              << "  --proxy-ip <ip>       IP returned by DNS for redirected domains (default: auto LAN IP)\n"
              << "  --upstream-dns <ip>   Upstream DNS server (default: 202.96.209.133)\n"
              << "  --res <dir>           IP list cache dir (default: D:\\Applications\\XboxDownload\\Resource)\n"
              << "  --ip-url <base_url>   Base URL for IP.*.txt (default: raw.githubusercontent.com/...)\n"
              << "  --update-ips          Force re-download IP lists via WinHTTP (follows HTTP redirects)\n"
              << "  --speedtest           Run concurrent speedtest & auto-select best nodes, then exit (with --cli)\n"
              << "  --no-speedtest        Skip automatic startup speedtest\n"
              << "  --domains <file>      Custom domain redirect rules file\n"
              << "  --add-domain <pat>    Add an extra redirect domain/wildcard (repeatable)\n"
              << "  --tray                Start minimized to system tray\n"
              << "  --cli                 Run headless in console without GUI window\n"
              << "  --autostart           Enable Admin logon autostart via Task Scheduler and exit\n"
              << "  --no-autostart        Disable logon autostart and exit\n"
              << "  --clean-hosts         Clean the 3 temporary hosts entries and exit\n"
              << "  --quiet               Suppress per-request logs\n"
              << "  --help                Show this help\n";
}

int main(int argc, char* argv[]) {
    SetConsoleCtrlHandler(console_handler, TRUE);
    xsp::Logger::instance().enable_file_logging(xsp::AppConfigManager::exe_dir() + "\\XboxSmartProxy.log");

    std::string cfg_path = xsp::AppConfigManager::default_config_path();
    xsp::ProxyConfig cfg;
    bool loaded_cfg = xsp::AppConfigManager::load(cfg_path, cfg);

    std::vector<std::string> extra_domains;
    bool speedtest_only = false;
    bool do_autostart_on = false;
    bool do_autostart_off = false;
    bool do_clean_hosts = false;
    bool show_help = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if ((arg == "--region" || arg == "--province") && i + 1 < argc) cfg.local_region = argv[++i];
        else if (arg == "--isp" && i + 1 < argc) cfg.local_isp = xsp::RegionDb::normalize_isp(argv[++i]);
        else if (arg == "--listen" && i + 1 < argc) cfg.listen_ip = argv[++i];
        else if (arg == "--port" && i + 1 < argc) cfg.listen_port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--res" && i + 1 < argc) cfg.resource_dir = argv[++i];
        else if (arg == "--ip-url" && i + 1 < argc) cfg.ip_base_url = argv[++i];
        else if (arg == "--update-ips") cfg.update_ips = true;
        else if (arg == "--min-speed" && i + 1 < argc) cfg.min_first_chunk_mbs = std::stod(argv[++i]);
        else if (arg == "--dns") cfg.enable_dns = true;
        else if (arg == "--no-dns") cfg.enable_dns = false;
        else if (arg == "--dns-port" && i + 1 < argc) cfg.dns_port = static_cast<uint16_t>(std::stoi(argv[++i]));
        else if (arg == "--proxy-ip" && i + 1 < argc) cfg.proxy_ip = argv[++i];
        else if (arg == "--upstream-dns" && i + 1 < argc) cfg.upstream_dns = argv[++i];
        else if (arg == "--domains" && i + 1 < argc) cfg.domains_file = argv[++i];
        else if (arg == "--add-domain" && i + 1 < argc) extra_domains.push_back(argv[++i]);
        else if (arg == "--tray") cfg.start_hidden_tray = true;
        else if (arg == "--cli") cfg.cli_only = true;
        else if (arg == "--speedtest") { cfg.auto_speedtest = true; speedtest_only = true; }
        else if (arg == "--no-speedtest") cfg.auto_speedtest = false;
        else if (arg == "--autostart") do_autostart_on = true;
        else if (arg == "--no-autostart") do_autostart_off = true;
        else if (arg == "--clean-hosts") do_clean_hosts = true;
        else if (arg == "--quiet") cfg.verbose = false;
        else if (arg == "--help" || arg == "-h") show_help = true;
    }

    if (cfg.cli_only || show_help || do_autostart_on || do_autostart_off || do_clean_hosts || speedtest_only) {
        attach_parent_console_if_needed();
    } else {
        xsp::Logger::instance().set_console_echo(false);
    }

    if (show_help) {
        print_usage(argv[0]);
        return 0;
    }

    if (do_clean_hosts) {
        int removed = 0;
        bool ok = xsp::AppConfigManager::clean_legacy_hosts(&removed);
        std::cout << (ok ? "[Hosts] Cleaned " + std::to_string(removed) + " temporary entries.\n"
                         : "[Hosts] Failed to clean hosts (run as Administrator).\n");
        return ok ? 0 : 1;
    }

    if (do_autostart_on || do_autostart_off) {
        bool ok = xsp::AppConfigManager::set_autostart(do_autostart_on);
        std::cout << (ok ? "[Startup] Updated autostart task successfully.\n"
                         : "[Startup] Failed to update autostart task (run as Administrator).\n");
        return ok ? 0 : 1;
    }

    // Initialize UI & Log language early (follows OS language by default unless set in config.ini)
    xsp::I18n::instance().init_from_config(cfg.language);

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        xsp::log_info("[Init] WSAStartup failed");
        return 1;
    }

    // Single-instance guard (GUI mode): bring existing window to front instead of double-launching
    HANDLE h_single_mutex = nullptr;
    if (!cfg.cli_only) {
        h_single_mutex = CreateMutexW(nullptr, TRUE, L"Global\\XboxSmartProxy_SingleInstance_v01");
        if (!h_single_mutex) {
            h_single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\XboxSmartProxy_SingleInstance_v01");
        }
        if (h_single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(L"XboxSmartProxyMainWnd", nullptr);
            if (existing) {
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            CloseHandle(h_single_mutex);
            return 0;
        }
    }
    struct MutexGuard {
        HANDLE h;
        ~MutexGuard() { if (h) CloseHandle(h); }
    } single_guard{h_single_mutex};

    // Auto-detect LAN IP if set to "auto"
    std::string lan_ip = xsp::AppConfigManager::detect_lan_ip();
    if (cfg.listen_ip == "auto" || cfg.listen_ip.empty()) cfg.listen_ip = lan_ip;
    if (cfg.proxy_ip == "auto" || cfg.proxy_ip.empty()) cfg.proxy_ip = cfg.listen_ip;
    if (!loaded_cfg) xsp::AppConfigManager::save(cfg_path, cfg);

    // If running as Admin, silently clean up any leftover temporary hosts lines
    if (xsp::AppConfigManager::is_admin()) {
        int removed = 0;
        if (xsp::AppConfigManager::clean_legacy_hosts(&removed) && removed > 0) {
            xsp::log_info("[Hosts] 已自动清理先前测试写入系统 hosts 的 " + std::to_string(removed) + " 条临时记录。");
        }
    }

    // Sync missing IP files (or force update if --update-ips) via WinHTTP direct HTTP redirect
    xsp::IpUpdater::sync_ip_lists(cfg.ip_base_url, cfg.resource_dir, cfg.update_ips);

    xsp::NodePool pool;
    if (!pool.load(cfg)) {
        xsp::log_info("[Init] Failed to load any nodes from " + cfg.resource_dir);
        WSACleanup();
        return 1;
    }
    pool.print_summary();

    if (speedtest_only && cfg.cli_only) {
        xsp::SpeedTester::run_and_optimize(pool);
        WSACleanup();
        return 0;
    }

    xsp::DomainRouter router;
    router.ensure_config_file(cfg.domains_file);
    for (const auto& d : extra_domains) router.add_custom_rule(d);

    xsp::BypassTracker bypass_tracker;
    xsp::SystemDnsManager sys_dns;
    std::unique_ptr<xsp::LocalDnsServer> dns_server;
    if (cfg.enable_dns) {
        // Read original NIC DNS first (read-only), bind UDP port 53, and ONLY take over NIC DNS on success
        if (cfg.dns_port == 53 && xsp::AppConfigManager::is_admin()) {
            sys_dns.detect_original_dns(cfg.listen_ip, cfg.upstream_dns);
        }
        dns_server = std::make_unique<xsp::LocalDnsServer>(
            cfg.listen_ip, cfg.dns_port, cfg.proxy_ip, cfg.upstream_dns, router, &bypass_tracker);
        if (!dns_server->start_async()) {
            xsp::log_info(std::string(xsp::TRS("[DNS] 启动失败（端口 ", "[DNS] Failed to start (port ")) +
                          std::to_string(cfg.dns_port) +
                          xsp::TRS(" 可能被其他程序占用或需要管理员权限）", " may be in use or require Administrator)"));
        } else {
            g_dns = dns_server.get();
            if (cfg.dns_port == 53 && xsp::AppConfigManager::is_admin()) {
                sys_dns.apply_takeover(cfg.listen_ip);
                if (cfg.auto_restart_gaming_services) {
                    std::thread([]() { xsp::AppConfigManager::restart_gaming_services(); }).detach();
                }
            }
            xsp::log_info(std::string(xsp::TRS("[DNS] 内置 UDP DNS 已启动: ", "[DNS] Built-in UDP DNS started: ")) +
                          cfg.listen_ip + ":" + std::to_string(cfg.dns_port) +
                          xsp::TRS(" -> 劫持域名指向 ", " -> Hijack target ") + cfg.proxy_ip +
                          xsp::TRS(" | 上游 ", " | Upstream ") + cfg.upstream_dns);
        }
    }

    xsp::CacheTracker tracker;
    xsp::ProxyStats stats;
    xsp::SmartHttpProxy proxy(cfg, pool, tracker, stats);
    g_proxy = &proxy;

    if (cfg.cli_only) {
        if (cfg.auto_speedtest) {
            xsp::SpeedTester::run_and_optimize(pool);
        }
        std::thread monitor([&]() {
            uint64_t prev_bytes = 0;
            while (g_running) {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                if (!g_running) break;
                uint64_t cur_bytes = stats.bytes_forwarded.load(std::memory_order_relaxed);
                uint64_t delta = cur_bytes - prev_bytes;
                prev_bytes = cur_bytes;
                double mbs = (delta / 1048576.0) / 2.0;
                uint64_t active = stats.active_conns.load(std::memory_order_relaxed);
                if (active > 0 || delta > 0) {
                    std::ostringstream oss;
                    oss << "[Stats] Speed: " << std::fixed << std::setprecision(2) << mbs << " MB/s"
                        << " | Active: " << active
                        << " | Total: " << std::setprecision(1) << (cur_bytes / 1048576.0) << " MB"
                        << " | T1:" << stats.tier1_hits.load()
                        << " T2:" << stats.tier2_hits.load()
                        << " T3:" << stats.tier3_hits.load()
                        << " T4:" << stats.tier4_hits.load()
                        << " Failovers:" << stats.failovers.load();
                    xsp::log_info(oss.str());
                }
            }
        });

        bool ok = proxy.start();
        g_running = false;
        if (dns_server) dns_server->stop();
        sys_dns.restore();
        if (monitor.joinable()) monitor.join();
        WSACleanup();
        return ok ? 0 : 1;
    }

    // GUI + System Tray mode: run HTTP proxy in background thread, Win32 UI loop on main thread
    std::thread proxy_thread([&]() {
        if (!proxy.start()) {
            xsp::log_info(std::string(xsp::TRS("[Proxy] 启动失败！端口 ", "[Proxy] Failed to start! Port ")) +
                          std::to_string(cfg.listen_port) +
                          xsp::TRS(" 可能被其他程序占用或需要以管理员身份运行。", " may be in use or require Administrator."));
        }
    });

    xsp::TrayDashboardApp ui(cfg, pool, tracker, stats, router, bypass_tracker, cfg_path);
    g_ui = &ui;
    ui.run(cfg.start_hidden_tray);
    g_ui = nullptr;

    g_running = false;
    sys_dns.restore();
    proxy.stop();
    if (dns_server) dns_server->stop();
    if (proxy_thread.joinable()) proxy_thread.join();

    WSACleanup();
    return 0;
}
