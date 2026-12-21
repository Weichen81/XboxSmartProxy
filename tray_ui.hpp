#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include "bypass_tracker.hpp"
#include "cache_tracker.hpp"
#include "config.hpp"
#include "dns_server.hpp"
#include "i18n.hpp"
#include "ip_updater.hpp"
#include "logger.hpp"
#include "node_pool.hpp"
#include "speed_tester.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <deque>
#include <iomanip>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace xsp {

class TrayDashboardApp {
public:
    static constexpr UINT WM_TRAYICON = WM_APP + 1;
    static constexpr UINT WM_APPEND_LOG = WM_APP + 2;
    static constexpr UINT WM_SPEEDTEST_DONE = WM_APP + 3;
    static constexpr UINT WM_BYPASS_UPDATE = WM_APP + 4;
    static constexpr UINT TIMER_STATS_ID = 1001;

    // Palette: Xbox Dark Fluent Theme
    static constexpr COLORREF COL_BG          = RGB(18, 21, 27);   // #12151B
    static constexpr COLORREF COL_CARD        = RGB(27, 32, 42);   // #1B202A
    static constexpr COLORREF COL_CARD_BORDER = RGB(44, 53, 68);   // #2C3544
    static constexpr COLORREF COL_LOG_BG      = RGB(11, 14, 19);   // #0B0E13
    static constexpr COLORREF COL_LOG_TEXT    = RGB(203, 213, 225);// #CBD5E1
    static constexpr COLORREF COL_TEXT        = RGB(241, 245, 249);// #F1F5F9
    static constexpr COLORREF COL_MUTED       = RGB(148, 163, 184);// #94A3B8
    static constexpr COLORREF COL_GREEN       = RGB(34, 197, 94);  // #22C55E
    static constexpr COLORREF COL_XBOX        = RGB(16, 124, 16);  // #107C10
    static constexpr COLORREF COL_XBOX_HOV    = RGB(22, 163, 74);  // #16A34A
    static constexpr COLORREF COL_BTN         = RGB(38, 45, 59);   // #262D3B
    static constexpr COLORREF COL_BTN_HOV     = RGB(52, 62, 82);   // #343E52
    static constexpr COLORREF COL_BTN_BORDER  = RGB(64, 76, 98);   // #404C62
    static constexpr COLORREF COL_AMBER       = RGB(217, 119, 6);  // #D97706
    static constexpr COLORREF COL_AMBER_HOV   = RGB(245, 158, 11); // #F59E0B
    static constexpr COLORREF COL_CHART_GRID  = RGB(38, 47, 62);   // #262F3E
    static constexpr COLORREF COL_CHART_FILL  = RGB(19, 68, 42);   // soft emerald fill

    enum CtrlId : int {
        IDC_COMBO_REGION = 2001,
        IDC_COMBO_ISP = 2002,
        IDC_BTN_APPLY_REGION = 2003,
        IDC_BTN_SPEEDTEST = 2004,
        IDC_BTN_UPDATE_IPS = 2005,
        IDC_BTN_LANG = 2019,
        IDC_BTN_DOMAINS = 2006,
        IDC_BTN_BYPASS = 2018,
        IDC_BTN_CLEAN_HOSTS = 2007,
        IDC_BTN_CLEAR_LOG = 2008,
        IDC_CHK_AUTOSTART = 2009,
        IDC_CHK_NOTIFY = 2016,
        IDC_CHK_RESTART_GS = 2017,
        IDC_CHK_AUTOSCROLL = 2020,
        IDC_EDIT_LOG = 2010,

        IDM_SHOW = 3001,
        IDM_SPEEDTEST = 3002,
        IDM_UPDATE_IPS = 3003,
        IDM_DOMAINS = 3004,
        IDM_BYPASS = 3008,
        IDM_AUTOSTART = 3005,
        IDM_NOTIFY = 3007,
        IDM_LANG = 3009,
        IDM_EXIT = 3006,

        IDC_BYPASS_LIST = 4001,
        IDC_BYPASS_REFRESH = 4002,
        IDC_BYPASS_ADD = 4003,
        IDC_BYPASS_CLOSE = 4004,
        IDC_BYPASS_STATUS = 4005
    };

    TrayDashboardApp(ProxyConfig& cfg, NodePool& pool, CacheTracker& tracker,
                     ProxyStats& stats, DomainRouter& router, BypassTracker& bypass,
                     std::string config_path)
        : cfg_(cfg), pool_(pool), tracker_(tracker), stats_(stats),
          router_(router), bypass_(bypass), config_path_(std::move(config_path)) {}

    ~TrayDashboardApp() {
        cleanup_resources();
    }

    static std::wstring utf8_to_wide(const std::string& s) {
        if (s.empty()) return L"";
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring out(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
        return out;
    }

    static std::string wide_to_utf8(const std::wstring& w) {
        if (w.empty()) return "";
        int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string out(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
        return out;
    }

    int run(bool start_hidden) {
        I18n::instance().init_from_config(cfg_.language);
        enable_high_dpi();

        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&icc);

        br_bg_ = CreateSolidBrush(COL_BG);
        br_card_ = CreateSolidBrush(COL_CARD);
        br_log_bg_ = CreateSolidBrush(COL_LOG_BG);

        HINSTANCE hinst = GetModuleHandleW(nullptr);
        tray_icon_ = create_app_icon();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wnd_proc_thunk;
        wc.hInstance = hinst;
        wc.hIcon = tray_icon_;
        wc.hIconSm = tray_icon_;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hbrBackground = br_bg_;
        wc.lpszClassName = L"XboxSmartProxyMainWnd";
        RegisterClassExW(&wc);

        dpi_ = get_system_dpi();
        int win_w = S(1040);
        int win_h = S(780);

        hwnd_ = CreateWindowExW(
            0, wc.lpszClassName,
            TRW(L"XboxSmartProxy v0.1 — 智能分层 CDN 加速引擎", L"XboxSmartProxy v0.1 — Smart Tiered CDN Accelerator"),
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h,
            nullptr, nullptr, hinst, this);
        if (!hwnd_) return 1;

        enable_dark_titlebar(hwnd_);

        dpi_ = get_window_dpi(hwnd_);
        rebuild_fonts();
        create_controls(hinst);
        layout_controls();
        add_tray_icon();

        Logger::instance().set_sink([this](const std::string& line) {
            {
                std::lock_guard<std::mutex> lk(log_mu_);
                pending_logs_.push_back(line);
                if (pending_logs_.size() > 500) pending_logs_.pop_front();
            }
            if (hwnd_) PostMessageW(hwnd_, WM_APPEND_LOG, 0, 0);
        });

        for (const auto& line : Logger::instance().snapshot()) {
            append_log_text(line);
        }

        // Pure event-driven bypass notification (zero timer polling!)
        bypass_.set_on_update([this]() {
            if (hwnd_) PostMessageW(hwnd_, WM_BYPASS_UPDATE, 0, 0);
        });
        run_bypass_scan_tick();

        SetTimer(hwnd_, TIMER_STATS_ID, 1000, nullptr);

        if (!start_hidden) {
            ShowWindow(hwnd_, SW_SHOW);
            UpdateWindow(hwnd_);
        } else {
            show_tray_balloon(L"XboxSmartProxy 已在后台运行", L"双击托盘图标可打开实时速度与日志面板。");
        }

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        Logger::instance().set_sink(nullptr);
        bypass_.set_on_update(nullptr);
        remove_tray_icon();
        return 0;
    }

    void request_quit() {
        if (hwnd_) {
            quitting_ = true;
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        }
    }

private:
    ProxyConfig& cfg_;
    NodePool& pool_;
    CacheTracker& tracker_;
    ProxyStats& stats_;
    DomainRouter& router_;
    BypassTracker& bypass_;
    std::string config_path_;

    HWND hwnd_ = nullptr;
    HWND bypass_hwnd_ = nullptr;
    HWND bypass_list_ = nullptr;
    HWND bypass_status_ = nullptr;
    std::vector<BypassEntry> bypass_items_;
    std::set<std::string> bypass_checked_domains_;
    int live_bypass_unhijacked_ = 0;
    std::wstring last_bypass_scan_time_ = L"--:--:--";
    std::wstring live_bypass_preview_;

    HICON tray_icon_ = nullptr;
    NOTIFYICONDATAW nid_{};
    bool tray_added_ = false;
    bool quitting_ = false;
    std::atomic<bool> busy_task_{false};

    UINT dpi_ = 96;
    HFONT font_ui_ = nullptr;
    HFONT font_ui_bold_ = nullptr;
    HFONT font_small_ = nullptr;
    HFONT font_speed_ = nullptr;
    HFONT font_mono_ = nullptr;

    HBRUSH br_bg_ = nullptr;
    HBRUSH br_card_ = nullptr;
    HBRUSH br_log_bg_ = nullptr;

    int hover_ctrl_id_ = 0;

    // Live telemetry state (painted double-buffered in Header Card)
    double cur_mbs_ = 0.0;
    double cur_mbps_ = 0.0;
    std::deque<double> speed_history_; // up to 60 samples (1/sec)
    uint64_t prev_bytes_ = 0;
    std::chrono::steady_clock::time_point prev_tick_ = std::chrono::steady_clock::now();

    // Child Controls
    HWND cmb_region_ = nullptr;
    HWND cmb_isp_ = nullptr;
    HWND btn_apply_ = nullptr;
    HWND btn_speedtest_ = nullptr;
    HWND btn_update_ = nullptr;
    HWND btn_lang_ = nullptr;
    HWND btn_domains_ = nullptr;
    HWND btn_bypass_refresh_ = nullptr;
    HWND btn_bypass_add_ = nullptr;
    HWND btn_clean_hosts_ = nullptr;
    HWND btn_clear_log_ = nullptr;
    HWND chk_autostart_ = nullptr;
    HWND chk_notify_ = nullptr;
    HWND chk_restart_gs_ = nullptr;
    HWND chk_autoscroll_ = nullptr;
    HWND edit_log_ = nullptr;
    bool auto_scroll_log_ = true;

    std::mutex log_mu_;
    std::deque<std::string> pending_logs_;

    // DPI scale helper
    int S(int dip) const { return MulDiv(dip, static_cast<int>(dpi_), 96); }

    static void enable_high_dpi() {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        if (u32) {
            using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
            auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
            if (fn && fn(reinterpret_cast<HANDLE>(-4))) return;
            using SetDpiAwareFn = BOOL(WINAPI*)();
            auto fn2 = reinterpret_cast<SetDpiAwareFn>(GetProcAddress(u32, "SetProcessDPIAware"));
            if (fn2) fn2();
        }
    }

    static void enable_dark_titlebar(HWND hwnd) {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (!dwm) return;
        using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        auto fn = reinterpret_cast<DwmSetAttrFn>(GetProcAddress(dwm, "DwmSetWindowAttribute"));
        if (fn) {
            BOOL dark = TRUE;
            // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win11 / Win10 20H1+), fallback 19
            if (FAILED(fn(hwnd, 20, &dark, sizeof(dark)))) {
                fn(hwnd, 19, &dark, sizeof(dark));
            }
        }
        FreeLibrary(dwm);
    }

    static void apply_dark_explorer_theme(HWND ctrl) {
        HMODULE ux = LoadLibraryW(L"uxtheme.dll");
        if (!ux) return;
        using SetThemeFn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
        auto fn = reinterpret_cast<SetThemeFn>(GetProcAddress(ux, "SetWindowTheme"));
        if (fn) fn(ctrl, L"DarkMode_Explorer", nullptr);
        FreeLibrary(ux);
    }

    static UINT get_system_dpi() {
        HDC hdc = GetDC(nullptr);
        UINT d = hdc ? static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX)) : 96;
        if (hdc) ReleaseDC(nullptr, hdc);
        return d > 0 ? d : 96;
    }

    static UINT get_window_dpi(HWND hwnd) {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        if (u32) {
            using GetDpiForWndFn = UINT(WINAPI*)(HWND);
            auto fn = reinterpret_cast<GetDpiForWndFn>(GetProcAddress(u32, "GetDpiForWindow"));
            if (fn) {
                UINT d = fn(hwnd);
                if (d > 0) return d;
            }
        }
        return get_system_dpi();
    }

    void cleanup_fonts() {
        if (font_ui_) { DeleteObject(font_ui_); font_ui_ = nullptr; }
        if (font_ui_bold_) { DeleteObject(font_ui_bold_); font_ui_bold_ = nullptr; }
        if (font_small_) { DeleteObject(font_small_); font_small_ = nullptr; }
        if (font_speed_) { DeleteObject(font_speed_); font_speed_ = nullptr; }
        if (font_mono_) { DeleteObject(font_mono_); font_mono_ = nullptr; }
    }

    void cleanup_resources() {
        cleanup_fonts();
        if (br_bg_) { DeleteObject(br_bg_); br_bg_ = nullptr; }
        if (br_card_) { DeleteObject(br_card_); br_card_ = nullptr; }
        if (br_log_bg_) { DeleteObject(br_log_bg_); br_log_bg_ = nullptr; }
        if (tray_icon_) { DestroyIcon(tray_icon_); tray_icon_ = nullptr; }
    }

    void rebuild_fonts() {
        cleanup_fonts();
        auto mk = [&](int pt, int weight, const wchar_t* face) {
            int h = -MulDiv(pt, static_cast<int>(dpi_), 72);
            return CreateFontW(h, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_DONTCARE, face);
        };
        font_ui_ = mk(10, FW_NORMAL, L"Microsoft YaHei UI");
        font_ui_bold_ = mk(10, FW_SEMIBOLD, L"Microsoft YaHei UI");
        font_small_ = mk(9, FW_NORMAL, L"Microsoft YaHei UI");
        font_speed_ = mk(24, FW_BOLD, L"Segoe UI");
        font_mono_ = mk(9, FW_NORMAL, L"Consolas");
    }

    void apply_fonts() {
        HWND ui_ctrls[] = {
            cmb_region_, cmb_isp_, btn_apply_, btn_speedtest_,
            btn_update_, btn_lang_, btn_domains_, btn_bypass_refresh_, btn_bypass_add_,
            btn_clean_hosts_, btn_clear_log_,
            chk_autostart_, chk_notify_, chk_restart_gs_, chk_autoscroll_, bypass_list_
        };
        for (HWND c : ui_ctrls) {
            if (c) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);
        }
        if (edit_log_) SendMessageW(edit_log_, WM_SETFONT, reinterpret_cast<WPARAM>(font_mono_), TRUE);
    }

    // 64x64 anti-aliased glossy Xbox sphere icon
    static HICON create_app_icon() {
        const int sz = 64;
        BITMAPV5HEADER bi{};
        bi.bV5Size = sizeof(bi);
        bi.bV5Width = sz;
        bi.bV5Height = -sz;
        bi.bV5Planes = 1;
        bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000;
        bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF;
        bi.bV5AlphaMask = 0xFF000000;

        void* bits = nullptr;
        HDC hdc = GetDC(nullptr);
        HBITMAP hbmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
        ReleaseDC(nullptr, hdc);
        if (!hbmp || !bits) return LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));

        auto* px = static_cast<uint32_t*>(bits);
        const float cx = (sz - 1) * 0.5f, cy = (sz - 1) * 0.5f, R = sz * 0.46f;
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                float nx = (x - cx) / R, ny = (y - cy) / R;
                float r = std::sqrt(nx * nx + ny * ny);
                float edge = std::clamp((1.0f - r) * R * 1.1f + 0.5f, 0.0f, 1.0f);
                if (edge <= 0.0f) { px[y * sz + x] = 0; continue; }

                float shade = std::clamp(1.0f - 0.35f * r * r + 0.18f * (-ny - 0.3f * nx), 0.55f, 1.15f);
                float gr = 16.0f * shade, gg = 136.0f * shade, gb = 24.0f * shade;

                float ax = std::abs(nx);
                float y_curve = -0.35f + 1.15f * ax * ax - 0.18f * ax;
                float y_curve2 = -0.18f + 0.92f * (ax - 0.28f) * (ax - 0.28f) + 0.25f * ax;
                float d1 = std::abs(ny - y_curve), d2 = std::abs(ny - y_curve2);
                bool in_top_arc = (ny > -0.75f && ny < 0.58f && ax > 0.04f && ax < 0.88f);
                float w1 = 0.105f * (1.0f - 0.35f * std::abs(ax - 0.32f));
                float stroke1 = in_top_arc ? std::clamp((w1 - d1) * R * 0.9f + 0.5f, 0.0f, 1.0f) : 0.0f;
                bool in_low_arc = (ny > -0.25f && ny < 0.80f && ax < 0.72f);
                float w2 = 0.09f * (1.0f - 0.3f * ax);
                float stroke2 = in_low_arc ? std::clamp((w2 - d2) * R * 0.9f + 0.5f, 0.0f, 1.0f) : 0.0f;

                float s = std::max(stroke1, stroke2) * std::clamp((0.94f - r) * 8.0f, 0.0f, 1.0f);
                uint8_t cr = static_cast<uint8_t>(std::clamp(gr * (1.0f - s) + 245.0f * s, 0.0f, 255.0f));
                uint8_t cg = static_cast<uint8_t>(std::clamp(gg * (1.0f - s) + 252.0f * s, 0.0f, 255.0f));
                uint8_t cb = static_cast<uint8_t>(std::clamp(gb * (1.0f - s) + 245.0f * s, 0.0f, 255.0f));
                uint8_t ca = static_cast<uint8_t>(edge * 255.0f);
                px[y * sz + x] = (static_cast<uint32_t>(ca) << 24) | (static_cast<uint32_t>(cr) << 16) |
                                 (static_cast<uint32_t>(cg) << 8) | cb;
            }
        }
        HBITMAP hmask = CreateBitmap(sz, sz, 1, 1, nullptr);
        ICONINFO ii{TRUE, 0, 0, hmask, hbmp};
        HICON ico = CreateIconIndirect(&ii);
        DeleteObject(hmask);
        DeleteObject(hbmp);
        return ico;
    }

    // Button subclass to track mouse hover smoothly
    static LRESULT CALLBACK btn_hover_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR uid, DWORD_PTR ref) {
        auto* self = reinterpret_cast<TrayDashboardApp*>(ref);
        if (msg == WM_MOUSEMOVE) {
            if (self->hover_ctrl_id_ != static_cast<int>(uid)) {
                self->hover_ctrl_id_ = static_cast<int>(uid);
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (msg == WM_MOUSELEAVE) {
            if (self->hover_ctrl_id_ == static_cast<int>(uid)) {
                self->hover_ctrl_id_ = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return DefSubclassProc(hwnd, msg, wp, lp);
    }

    HWND make_modern_btn(HINSTANCE hinst, HWND parent, const wchar_t* text, int id) {
        HWND b = CreateWindowExW(0, L"BUTTON", text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 0, 0, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
        SetWindowSubclass(b, btn_hover_proc, static_cast<UINT_PTR>(id), reinterpret_cast<DWORD_PTR>(this));
        return b;
    }

    HWND make_modern_chk(HINSTANCE hinst, HWND parent, const wchar_t* text, int id, bool checked) {
        HWND c = CreateWindowExW(0, L"BUTTON", text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 0, 0, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst, nullptr);
        SetWindowLongPtrW(c, GWLP_USERDATA, checked ? 1 : 0);
        SetWindowSubclass(c, btn_hover_proc, static_cast<UINT_PTR>(id), reinterpret_cast<DWORD_PTR>(this));
        return c;
    }

    static bool is_chk_checked(HWND c) { return GetWindowLongPtrW(c, GWLP_USERDATA) != 0; }
    static void set_chk_checked(HWND c, bool v) {
        SetWindowLongPtrW(c, GWLP_USERDATA, v ? 1 : 0);
        InvalidateRect(c, nullptr, FALSE);
    }

    static std::wstring localized_city_name(const std::string& zh_city) {
        static const std::pair<const char*, const wchar_t*> kMap[] = {
            {"上海", L"Shanghai"}, {"北京", L"Beijing"}, {"广州", L"Guangzhou"}, {"深圳", L"Shenzhen"},
            {"厦门", L"Xiamen"}, {"杭州", L"Hangzhou"}, {"南京", L"Nanjing"}, {"苏州", L"Suzhou"},
            {"成都", L"Chengdu"}, {"武汉", L"Wuhan"}, {"重庆", L"Chongqing"}, {"西安", L"Xi'an"},
            {"天津", L"Tianjin"}, {"长沙", L"Changsha"}, {"郑州", L"Zhengzhou"}, {"青岛", L"Qingdao"},
            {"福州", L"Fuzhou"}, {"合肥", L"Hefei"}, {"沈阳", L"Shenyang"}, {"大连", L"Dalian"}
        };
        if (I18n::instance().is_en()) {
            for (const auto& kv : kMap) {
                if (zh_city == kv.first) return kv.second;
            }
        }
        return utf8_to_wide(zh_city);
    }

    static std::wstring localized_isp_name(const std::string& zh_isp) {
        std::string norm = RegionDb::normalize_isp(zh_isp);
        if (I18n::instance().is_en()) {
            if (norm == "联通") return L"China Unicom";
            if (norm == "移动") return L"China Mobile";
            return L"China Telecom";
        }
        return utf8_to_wide(norm);
    }

    void populate_region_isp_combos() {
        if (!cmb_region_ || !cmb_isp_) return;
        SendMessageW(cmb_region_, CB_RESETCONTENT, 0, 0);
        static const char* kCitiesZh[] = {
            "上海", "北京", "广州", "深圳", "厦门", "杭州", "南京",
            "苏州", "成都", "武汉", "重庆", "西安", "天津", "长沙",
            "郑州", "青岛", "福州", "合肥", "沈阳", "大连"
        };
        for (const char* c : kCitiesZh) {
            std::wstring label = localized_city_name(c);
            SendMessageW(cmb_region_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        }
        SetWindowTextW(cmb_region_, localized_city_name(cfg_.local_region).c_str());

        SendMessageW(cmb_isp_, CB_RESETCONTENT, 0, 0);
        if (I18n::instance().is_en()) {
            const wchar_t* isps[] = {L"China Telecom", L"China Unicom", L"China Mobile", L"Auto"};
            for (auto* isp : isps) SendMessageW(cmb_isp_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(isp));
        } else {
            const wchar_t* isps[] = {L"电信", L"联通", L"移动", L"自动"};
            for (auto* isp : isps) SendMessageW(cmb_isp_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(isp));
        }
        std::wstring cur_isp = localized_isp_name(cfg_.local_isp);
        int isp_idx = static_cast<int>(SendMessageW(cmb_isp_, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(cur_isp.c_str())));
        SendMessageW(cmb_isp_, CB_SETCURSEL, isp_idx >= 0 ? isp_idx : 0, 0);
    }

    void create_controls(HINSTANCE hinst) {
        cmb_region_ = CreateWindowExW(0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_COMBO_REGION), hinst, nullptr);

        cmb_isp_ = CreateWindowExW(0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_COMBO_ISP), hinst, nullptr);

        populate_region_isp_combos();

        btn_apply_ = make_modern_btn(hinst, hwnd_, TRW(L"应用地区", L"Apply Region"), IDC_BTN_APPLY_REGION);
        btn_speedtest_ = make_modern_btn(hinst, hwnd_, TRW(L"一键测速优选", L"Speed Test"), IDC_BTN_SPEEDTEST);
        btn_update_ = make_modern_btn(hinst, hwnd_, TRW(L"更新 IP 库", L"Update IPs"), IDC_BTN_UPDATE_IPS);
        btn_lang_ = make_modern_btn(hinst, hwnd_, TRW(L"EN", L"中文"), IDC_BTN_LANG);

        btn_domains_ = make_modern_btn(hinst, hwnd_, TRW(L"域名规则", L"Domains"), IDC_BTN_DOMAINS);
        btn_clean_hosts_ = make_modern_btn(hinst, hwnd_, TRW(L"清理 hosts", L"Clean Hosts"), IDC_BTN_CLEAN_HOSTS);
        btn_clear_log_ = make_modern_btn(hinst, hwnd_, TRW(L"清空日志", L"Clear Log"), IDC_BTN_CLEAR_LOG);

        bool auto_on = AppConfigManager::is_autostart_enabled();
        chk_autostart_ = make_modern_chk(hinst, hwnd_, TRW(L"开机自启(管理员)", L"Autostart (Admin)"), IDC_CHK_AUTOSTART, auto_on);
        chk_notify_ = make_modern_chk(hinst, hwnd_, TRW(L"托盘通知弹窗", L"Tray Alerts"), IDC_CHK_NOTIFY, cfg_.enable_notifications);
        chk_restart_gs_ = make_modern_chk(hinst, hwnd_, TRW(L"切地区重启游戏服务", L"Restart GamingSvc"), IDC_CHK_RESTART_GS, cfg_.auto_restart_gaming_services);

        // Embedded Upper-Log Card: Real-time Bypassed Domain ListView + inline action buttons
        btn_bypass_refresh_ = make_modern_btn(hinst, hwnd_, TRW(L"刷新连接", L"Refresh"), IDC_BYPASS_REFRESH);
        btn_bypass_add_ = make_modern_btn(hinst, hwnd_, TRW(L"将勾选加入 domains.txt", L"Add Checked to domains.txt"), IDC_BYPASS_ADD);

        bypass_list_ = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SHOWSELALWAYS,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_BYPASS_LIST), hinst, nullptr);
        ListView_SetExtendedListViewStyle(bypass_list_, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        ListView_SetBkColor(bypass_list_, COL_LOG_BG);
        ListView_SetTextBkColor(bypass_list_, COL_LOG_BG);
        ListView_SetTextColor(bypass_list_, COL_TEXT);
        apply_dark_explorer_theme(bypass_list_);

        auto add_col = [&](int idx, const wchar_t* title, int width) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.pszText = const_cast<LPWSTR>(title);
            col.cx = S(width);
            col.iSubItem = idx;
            SendMessageW(bypass_list_, LVM_INSERTCOLUMNW, static_cast<WPARAM>(idx), reinterpret_cast<LPARAM>(&col));
        };
        add_col(0, TRW(L"域名 (勾选加入 domains.txt)", L"Domain (Check to add to domains.txt)"), 340);
        add_col(1, TRW(L"远程 IP:端口", L"Remote IP:Port"), 170);
        add_col(2, TRW(L"来源 / 进程", L"Source / Process"), 260);
        add_col(3, TRW(L"状态", L"Status"), 120);

        chk_autoscroll_ = make_modern_chk(hinst, hwnd_, TRW(L"自动滚到底部", L"Auto-scroll"), IDC_CHK_AUTOSCROLL, auto_scroll_log_);

        edit_log_ = CreateWindowExW(0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_EDIT_LOG), hinst, nullptr);
        SendMessageW(edit_log_, EM_SETLIMITTEXT, 256 * 1024, 0);
        apply_dark_explorer_theme(edit_log_);

        apply_fonts();
    }

    // Layout geometry helpers (shared between layout_controls and WM_PAINT cards)
    RECT rect_header_card_{}, rect_ctrl_card_{}, rect_bypass_card_{}, rect_log_card_{};

    void layout_controls() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        int W = rc.right - rc.left;
        int H = rc.bottom - rc.top;
        int pad = S(16);
        int gap = S(12);

        // Card 1: Telemetry Header + Live Speed Chart
        int hdr_h = S(138);
        rect_header_card_ = {pad, pad, W - pad, pad + hdr_h};

        // Card 2: Controls
        int ctrl_top = rect_header_card_.bottom + gap;
        int ctrl_h = S(98);
        rect_ctrl_card_ = {pad, ctrl_top, W - pad, ctrl_top + ctrl_h};

        // Row 1 inside Control Card
        int cx = rect_ctrl_card_.left + S(16);
        int cy = rect_ctrl_card_.top + S(12);
        int rh = S(32);
        int bgap = S(10);

        MoveWindow(cmb_region_, cx + S(74), cy + S(2), S(146), S(240), TRUE);
        int x2 = cx + S(74) + S(146) + S(14);
        MoveWindow(cmb_isp_, x2 + S(52), cy + S(2), S(132), S(180), TRUE);
        int bx = x2 + S(52) + S(132) + S(14);

        MoveWindow(btn_apply_, bx, cy, S(106), rh, TRUE); bx += S(106) + bgap;
        MoveWindow(btn_speedtest_, bx, cy, S(130), rh, TRUE); bx += S(130) + bgap;
        MoveWindow(btn_update_, bx, cy, S(102), rh, TRUE);
        MoveWindow(btn_lang_, rect_ctrl_card_.right - S(16) - S(64), cy, S(64), rh, TRUE);

        // Row 2 inside Control Card
        int cy2 = cy + rh + S(10);
        int rx = rect_ctrl_card_.left + S(16);
        MoveWindow(btn_domains_, rx, cy2, S(92), rh, TRUE); rx += S(92) + bgap;
        MoveWindow(btn_clean_hosts_, rx, cy2, S(92), rh, TRUE); rx += S(92) + bgap;
        MoveWindow(btn_clear_log_, rx, cy2, S(92), rh, TRUE); rx += S(92) + S(22);

        MoveWindow(chk_autostart_, rx, cy2, S(154), rh, TRUE); rx += S(160);
        MoveWindow(chk_notify_, rx, cy2, S(126), rh, TRUE); rx += S(132);
        MoveWindow(chk_restart_gs_, rx, cy2, S(174), rh, TRUE);

        // Split lower area into Card 3 (Bypassed Domains) + Card 4 (Live Log)
        int split_top = rect_ctrl_card_.bottom + gap;
        int avail_h = std::max<int>(S(240), H - pad - split_top);
        int bypass_h = std::clamp<int>(static_cast<int>(avail_h * 0.42), S(150), S(240));

        rect_bypass_card_ = {pad, split_top, W - pad, split_top + bypass_h};
        int bp_pad = S(10);
        int bp_hdr = S(38);
        int bh = S(26);
        int by = rect_bypass_card_.top + S(6);
        MoveWindow(btn_bypass_add_, rect_bypass_card_.right - bp_pad - S(196), by, S(196), bh, TRUE);
        MoveWindow(btn_bypass_refresh_, rect_bypass_card_.right - bp_pad - S(196) - S(8) - S(84), by, S(84), bh, TRUE);
        MoveWindow(bypass_list_,
            rect_bypass_card_.left + bp_pad,
            rect_bypass_card_.top + bp_hdr,
            (rect_bypass_card_.right - rect_bypass_card_.left) - bp_pad * 2,
            std::max<int>(S(60), bypass_h - bp_hdr - bp_pad),
            TRUE);

        // Card 4: Dark Terminal Log Card (lower half)
        int log_top = rect_bypass_card_.bottom + gap;
        rect_log_card_ = {pad, log_top, W - pad, H - pad};
        int log_pad = S(10);
        int log_hdr = S(30);
        MoveWindow(chk_autoscroll_, rect_log_card_.right - log_pad - S(124), rect_log_card_.top + S(3), S(124), S(24), TRUE);
        MoveWindow(edit_log_,
            rect_log_card_.left + log_pad,
            rect_log_card_.top + log_hdr,
            (rect_log_card_.right - rect_log_card_.left) - log_pad * 2,
            std::max<int>(S(80), static_cast<int>((rect_log_card_.bottom - rect_log_card_.top) - log_hdr - log_pad)),
            TRUE);

        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    static void draw_round_card(HDC hdc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
        HBRUSH br = CreateSolidBrush(fill);
        HPEN pen = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ ob = SelectObject(hdc, br);
        HGDIOBJ op = SelectObject(hdc, pen);
        RoundRect(hdc, r.left, r.top, r.right, r.bottom, radius, radius);
        SelectObject(hdc, op);
        SelectObject(hdc, ob);
        DeleteObject(pen);
        DeleteObject(br);
    }

    void paint_main_window(HDC hdc) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        int W = rc.right - rc.left;
        int H = rc.bottom - rc.top;
        if (W <= 0 || H <= 0) return;

        // Double-buffered painting to eliminate all flicker
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
        HGDIOBJ obmp = SelectObject(mem, bmp);

        FillRect(mem, &rc, br_bg_);
        SetBkMode(mem, TRANSPARENT);

        int rad = S(12);
        // 1. Header Card
        draw_round_card(mem, rect_header_card_, rad, COL_CARD, COL_CARD_BORDER);
        paint_header_content(mem, rect_header_card_);

        // 2. Control Card + inline labels
        draw_round_card(mem, rect_ctrl_card_, rad, COL_CARD, COL_CARD_BORDER);
        SelectObject(mem, font_ui_);
        SetTextColor(mem, COL_MUTED);
        int cx = rect_ctrl_card_.left + S(16);
        int cy = rect_ctrl_card_.top + S(12);
        RECT lr{cx, cy, cx + S(70), cy + S(32)};
        DrawTextW(mem, TRW(L"地区/城市", L"Region"), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        int x2 = cx + S(74) + S(146) + S(14);
        RECT li{x2, cy, x2 + S(50), cy + S(32)};
        DrawTextW(mem, TRW(L"运营商", L"ISP"), -1, &li, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // 3. Upper-Log Card: Real-time Bypassed Domains Card
        draw_round_card(mem, rect_bypass_card_, rad, COL_CARD, COL_CARD_BORDER);
        SelectObject(mem, font_ui_bold_);
        RECT bh{rect_bypass_card_.left + S(14), rect_bypass_card_.top + S(6),
                rect_bypass_card_.right - S(300), rect_bypass_card_.top + S(32)};
        SetTextColor(mem, live_bypass_unhijacked_ > 0 ? COL_AMBER_HOV : COL_TEXT);
        std::wstring bp_title = I18n::instance().is_en()
            ? (L"Bypassed Domains — Live (" + std::to_wstring(live_bypass_unhijacked_) + L" unhijacked · Updated " + last_bypass_scan_time_ + L")")
            : (L"漏网域名实时列表 (未劫持 " + std::to_wstring(live_bypass_unhijacked_) + L" 个 · 最近更新 " + last_bypass_scan_time_ + L")");
        DrawTextW(mem, bp_title.c_str(), -1, &bh, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // 4. Lower-Log Card: Dark Terminal Log
        draw_round_card(mem, rect_log_card_, rad, COL_LOG_BG, COL_CARD_BORDER);
        SelectObject(mem, font_small_);
        SetTextColor(mem, COL_MUTED);
        RECT lh{rect_log_card_.left + S(14), rect_log_card_.top + S(4), rect_log_card_.right - S(14), rect_log_card_.top + S(24)};
        DrawTextW(mem, TRW(L"实时下载与 DNS 调度日志", L"Live Download & DNS Routing Log"), -1, &lh, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        BitBlt(hdc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
        SelectObject(mem, obmp);
        DeleteObject(bmp);
        DeleteDC(mem);
    }

    void paint_header_content(HDC hdc, const RECT& card) {
        int pad = S(18);
        int left = card.left + pad;
        int top = card.top + S(12);
        int chart_w = std::max(S(240), static_cast<int>((card.right - card.left) * 0.38));
        int info_right = card.right - chart_w - pad * 2;

        // Big Speed Number
        std::wostringstream sp;
        sp << std::fixed << std::setprecision(2) << cur_mbs_ << L" MB/s";
        SelectObject(hdc, font_speed_);
        SetTextColor(hdc, cur_mbs_ > 0.05 ? COL_GREEN : COL_MUTED);
        RECT rsp{left, top, left + S(230), top + S(44)};
        DrawTextW(hdc, sp.str().c_str(), -1, &rsp, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Mbps Pill Badge
        std::wostringstream mbps;
        mbps << std::fixed << std::setprecision(1) << cur_mbps_ << L" Mbps";
        RECT rpill{left + S(232), top + S(10), left + S(332), top + S(36)};
        draw_round_card(hdc, rpill, S(10), RGB(20, 56, 36), RGB(34, 139, 72));
        SelectObject(hdc, font_ui_bold_);
        SetTextColor(hdc, COL_GREEN);
        DrawTextW(hdc, mbps.str().c_str(), -1, &rpill, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Active Node & Listen line
        uint64_t total_bytes = stats_.bytes_forwarded.load();
        std::wostringstream stats_line;
        if (I18n::instance().is_en()) {
            stats_line << L"Total: " << std::fixed << std::setprecision(2)
                       << (total_bytes / (1024.0 * 1024.0 * 1024.0)) << L" GB   ·   Conns: "
                       << stats_.active_conns.load() << L"   ·   Tiers T1:" << stats_.tier1_hits.load()
                       << L"  T2:" << stats_.tier2_hits.load() << L"  T3:" << stats_.tier3_hits.load()
                       << L"  T4:" << stats_.tier4_hits.load()
                       << L"   ·   Failovers: " << stats_.failovers.load();
        } else {
            stats_line << L"累计流量: " << std::fixed << std::setprecision(2)
                       << (total_bytes / (1024.0 * 1024.0 * 1024.0)) << L" GB   ·   活跃连接: "
                       << stats_.active_conns.load() << L"   ·   分层命中 T1:" << stats_.tier1_hits.load()
                       << L"  T2:" << stats_.tier2_hits.load() << L"  T3:" << stats_.tier3_hits.load()
                       << L"  T4:" << stats_.tier4_hits.load()
                       << L"   ·   切换: " << stats_.failovers.load();
        }

        SelectObject(hdc, font_ui_);
        SetTextColor(hdc, COL_TEXT);
        RECT rs{left, top + S(52), info_right, top + S(76)};
        DrawTextW(hdc, stats_line.str().c_str(), -1, &rs, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        std::string node_desc = stats_.get_last_node();
        std::string node_line = I18n::instance().is_en()
            ? ("Node: " + node_desc + "   ·   Region: " + cfg_.local_region + "/" + RegionDb::normalize_isp(cfg_.local_isp) +
               "   ·   Listen: " + cfg_.listen_ip + ":" + std::to_string(cfg_.listen_port))
            : ("当前节点: " + node_desc + "   ·   地区: " + cfg_.local_region + "/" + RegionDb::normalize_isp(cfg_.local_isp) +
               "   ·   监听: " + cfg_.listen_ip + ":" + std::to_string(cfg_.listen_port));
        SelectObject(hdc, font_small_);
        SetTextColor(hdc, COL_MUTED);
        RECT rn{left, top + S(80), info_right, top + S(104)};
        DrawTextW(hdc, utf8_to_wide(node_line).c_str(), -1, &rn, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // 60-Second Real-Time Speed Area Chart on Right
        RECT cr{card.right - chart_w - pad, card.top + S(14), card.right - pad, card.bottom - S(14)};
        draw_round_card(hdc, cr, S(8), COL_LOG_BG, COL_CARD_BORDER);

        int cl = cr.left + S(10), crt = cr.top + S(20), crr = cr.right - S(10), crb = cr.bottom - S(8);
        int cw = std::max(10, crr - cl);
        int ch = std::max(10, crb - crt);

        double peak = 10.0;
        for (double v : speed_history_) if (v > peak) peak = v;
        peak = std::ceil(peak / 10.0) * 10.0;

        // Horizontal grid lines
        HPEN gpen = CreatePen(PS_SOLID, 1, COL_CHART_GRID);
        HGDIOBJ op = SelectObject(hdc, gpen);
        for (int i = 0; i <= 2; ++i) {
            int gy = crt + (ch * i) / 2;
            MoveToEx(hdc, cl, gy, nullptr);
            LineTo(hdc, crr, gy);
        }
        SelectObject(hdc, op);
        DeleteObject(gpen);

        // Chart title + Y-axis max
        SelectObject(hdc, font_small_);
        SetTextColor(hdc, COL_MUTED);
        RECT ct{cr.left + S(10), cr.top + S(2), cr.right - S(10), cr.top + S(18)};
        std::wostringstream ctitle;
        if (I18n::instance().is_en()) {
            ctitle << L"60s Live Speed  (Peak " << static_cast<int>(peak) << L" MB/s)";
        } else {
            ctitle << L"60秒实时速度曲线  (峰值 " << static_cast<int>(peak) << L" MB/s)";
        }
        DrawTextW(hdc, ctitle.str().c_str(), -1, &ct, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        if (speed_history_.size() >= 2) {
            const size_t N = speed_history_.size();
            const size_t max_pts = 60;
            std::vector<POINT> poly;
            poly.reserve(N + 2);
            for (size_t i = 0; i < N; ++i) {
                double norm_x = static_cast<double>(max_pts - N + i) / static_cast<double>(max_pts - 1);
                double norm_y = std::clamp(speed_history_[i] / peak, 0.0, 1.0);
                int px = cl + static_cast<int>(norm_x * cw);
                int py = crb - static_cast<int>(norm_y * ch);
                poly.push_back({px, py});
            }

            // Filled area polygon
            std::vector<POINT> area = poly;
            area.push_back({poly.back().x, crb});
            area.push_back({poly.front().x, crb});
            HBRUSH fbr = CreateSolidBrush(COL_CHART_FILL);
            HPEN nullp = CreatePen(PS_NULL, 0, 0);
            HGDIOBJ ob = SelectObject(hdc, fbr);
            HGDIOBJ opn = SelectObject(hdc, nullp);
            Polygon(hdc, area.data(), static_cast<int>(area.size()));
            SelectObject(hdc, opn);
            SelectObject(hdc, ob);
            DeleteObject(fbr);
            DeleteObject(nullp);

            // Bright Xbox green curve line
            HPEN lpen = CreatePen(PS_SOLID, std::max(2, S(2)), COL_GREEN);
            HGDIOBJ olp = SelectObject(hdc, lpen);
            Polyline(hdc, poly.data(), static_cast<int>(poly.size()));
            SelectObject(hdc, olp);
            DeleteObject(lpen);
        }
    }

    void draw_owner_control(const DRAWITEMSTRUCT* dis) {
        if (!dis) return;
        int id = static_cast<int>(dis->CtlID);
        HDC hdc = dis->hDC;
        RECT r = dis->rcItem;
        bool hover = (hover_ctrl_id_ == id);
        bool pressed = (dis->itemState & ODS_SELECTED) != 0;
        bool disabled = (dis->itemState & ODS_DISABLED) != 0;

        wchar_t buf[128]{};
        GetWindowTextW(dis->hwndItem, buf, 127);

        // Checkboxes
        if (id == IDC_CHK_AUTOSTART || id == IDC_CHK_NOTIFY || id == IDC_CHK_RESTART_GS || id == IDC_CHK_AUTOSCROLL) {
            FillRect(hdc, &r, id == IDC_CHK_AUTOSCROLL ? br_log_bg_ : br_card_);
            bool checked = is_chk_checked(dis->hwndItem);
            int box = S(16);
            int by = r.top + ((r.bottom - r.top) - box) / 2;
            RECT br{r.left + S(2), by, r.left + S(2) + box, by + box};
            COLORREF fill = checked ? COL_XBOX : (hover ? COL_BTN_HOV : COL_BTN);
            COLORREF border = checked ? COL_GREEN : (hover ? COL_MUTED : COL_BTN_BORDER);
            draw_round_card(hdc, br, S(4), fill, border);
            if (checked) {
                HPEN cp = CreatePen(PS_SOLID, std::max(2, S(2)), RGB(255, 255, 255));
                HGDIOBJ op = SelectObject(hdc, cp);
                MoveToEx(hdc, br.left + S(3), br.top + S(8), nullptr);
                LineTo(hdc, br.left + S(7), br.bottom - S(4));
                LineTo(hdc, br.right - S(3), br.top + S(4));
                SelectObject(hdc, op);
                DeleteObject(cp);
            }
            SetBkMode(hdc, TRANSPARENT);
            SelectObject(hdc, font_ui_);
            SetTextColor(hdc, hover ? COL_TEXT : COL_LOG_TEXT);
            RECT tr{br.right + S(7), r.top, r.right, r.bottom};
            DrawTextW(hdc, buf, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            return;
        }

        // Modern Rounded Buttons
        bool is_primary = (id == IDC_BTN_SPEEDTEST || id == IDC_BTN_APPLY_REGION || id == IDC_BYPASS_ADD);
        bool is_alert = (id == IDC_BTN_BYPASS && live_bypass_unhijacked_ > 0);

        COLORREF bg = COL_BTN, bd = COL_BTN_BORDER, fg = COL_TEXT;
        if (disabled) {
            bg = RGB(30, 35, 46); bd = RGB(44, 52, 66); fg = COL_MUTED;
        } else if (is_alert) {
            bg = pressed ? RGB(180, 83, 9) : (hover ? COL_AMBER_HOV : COL_AMBER);
            bd = RGB(251, 191, 36);
            fg = RGB(255, 255, 255);
        } else if (is_primary) {
            bg = pressed ? RGB(12, 98, 12) : (hover ? COL_XBOX_HOV : COL_XBOX);
            bd = COL_GREEN;
            fg = RGB(255, 255, 255);
        } else {
            bg = pressed ? RGB(28, 34, 46) : (hover ? COL_BTN_HOV : COL_BTN);
            bd = hover ? COL_MUTED : COL_BTN_BORDER;
        }

        // Paint parent background behind corners
        HBRUSH pbr = (GetParent(dis->hwndItem) == bypass_hwnd_) ? br_bg_ : br_card_;
        FillRect(hdc, &r, pbr);
        draw_round_card(hdc, r, S(8), bg, bd);

        SetBkMode(hdc, TRANSPARENT);
        SelectObject(hdc, (is_primary || is_alert) ? font_ui_bold_ : font_ui_);
        SetTextColor(hdc, fg);
        DrawTextW(hdc, buf, -1, const_cast<LPRECT>(&r), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    void add_tray_icon() {
        nid_.cbSize = sizeof(nid_);
        nid_.hWnd = hwnd_;
        nid_.uID = 1;
        nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid_.uCallbackMessage = WM_TRAYICON;
        nid_.hIcon = tray_icon_;
        wcscpy_s(nid_.szTip, L"XboxSmartProxy — 智能分层 CDN 加速");
        Shell_NotifyIconW(NIM_ADD, &nid_);
        tray_added_ = true;
    }

    void remove_tray_icon() {
        if (tray_added_) {
            Shell_NotifyIconW(NIM_DELETE, &nid_);
            tray_added_ = false;
        }
    }

    void show_tray_balloon(const wchar_t* title, const wchar_t* text) {
        if (!tray_added_ || !cfg_.enable_notifications) return;
        nid_.uFlags = NIF_INFO;
        wcsncpy_s(nid_.szInfoTitle, title, _TRUNCATE);
        wcsncpy_s(nid_.szInfo, text, _TRUNCATE);
        nid_.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &nid_);
    }

    void show_tray_menu() {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, IDM_SHOW, TRW(L"打开实时速度与日志面板", L"Open Dashboard"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_SPEEDTEST, TRW(L"一键测速优选节点", L"Speed Test & Optimize Nodes"));
        AppendMenuW(menu, MF_STRING, IDM_UPDATE_IPS, TRW(L"更新官方节点 IP 库", L"Update Official IP Lists"));
        AppendMenuW(menu, MF_STRING, IDM_DOMAINS, TRW(L"编辑自定义域名规则 (domains.txt)", L"Edit Custom Domains (domains.txt)"));
        std::wstring bitem = I18n::instance().is_en()
            ? (L"Bypassed Domains (" + std::to_wstring(live_bypass_unhijacked_) + L")")
            : (L"漏网域名实时列表 (当前 " + std::to_wstring(live_bypass_unhijacked_) + L" 个)");
        AppendMenuW(menu, MF_STRING, IDM_BYPASS, bitem.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        UINT auto_flg = AppConfigManager::is_autostart_enabled() ? MF_CHECKED : MF_UNCHECKED;
        AppendMenuW(menu, MF_STRING | auto_flg, IDM_AUTOSTART, TRW(L"开机自启 (管理员静默托盘)", L"Autostart (Admin, Tray)"));
        UINT ntf_flg = cfg_.enable_notifications ? MF_CHECKED : MF_UNCHECKED;
        AppendMenuW(menu, MF_STRING | ntf_flg, IDM_NOTIFY, TRW(L"启用托盘通知弹窗", L"Tray Notifications"));
        AppendMenuW(menu, MF_STRING, IDM_LANG, TRW(L"切换语言: English", L"Switch Language: 中文"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_EXIT, TRW(L"完全退出 XboxSmartProxy", L"Exit XboxSmartProxy"));

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd_);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
    }

    void update_stats_ui() {
        auto now = std::chrono::steady_clock::now();
        uint64_t cur_bytes = stats_.bytes_forwarded.load();
        double dt = std::chrono::duration<double>(now - prev_tick_).count();
        cur_mbs_ = (dt > 0.05) ? ((cur_bytes - prev_bytes_) / (1024.0 * 1024.0) / dt) : 0.0;
        cur_mbps_ = cur_mbs_ * 8.0;
        prev_bytes_ = cur_bytes;
        prev_tick_ = now;

        speed_history_.push_back(cur_mbs_);
        if (speed_history_.size() > 60) speed_history_.pop_front();

        if (tray_added_) {
            std::wostringstream tip;
            tip << L"XboxSmartProxy: " << std::fixed << std::setprecision(1) << cur_mbs_ << L" MB/s (" << cur_mbps_ << L" Mbps)";
            nid_.uFlags = NIF_TIP;
            wcsncpy_s(nid_.szTip, tip.str().c_str(), _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY, &nid_);
        }

        InvalidateRect(hwnd_, &rect_header_card_, FALSE);
    }

    // 1-second real-time bypassed domain scanner tick
    void run_bypass_scan_tick() {
        auto items = bypass_.collect_bypassed(cfg_.proxy_ip);
        int unhijacked = 0;
        std::vector<std::string> preview_names;
        for (const auto& e : items) {
            std::string dummy;
            if (!e.domain.empty() && !router_.match(e.domain, cfg_.proxy_ip, dummy)) {
                unhijacked++;
                if (preview_names.size() < 4) preview_names.push_back(e.domain);
            } else if (e.domain.empty() && e.conn_count > 0 && e.remote_port == 80) {
                unhijacked++;
                if (preview_names.size() < 4) preview_names.push_back(e.remote_ip + ":80");
            }
        }
        live_bypass_unhijacked_ = unhijacked;
        std::string preview;
        for (size_t i = 0; i < preview_names.size(); ++i) {
            if (i > 0) preview += ", ";
            preview += preview_names[i];
        }
        if (unhijacked > static_cast<int>(preview_names.size())) {
            preview += " (+" + std::to_string(unhijacked - static_cast<int>(preview_names.size())) + ")";
        }
        live_bypass_preview_ = utf8_to_wide(preview);

        // Current timestamp HH:MM:SS
        std::time_t tt = std::time(nullptr);
        std::tm lt{};
        localtime_s(&lt, &tt);
        wchar_t tbuf[32]{};
        swprintf_s(tbuf, L"%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
        last_bypass_scan_time_ = tbuf;

        if (bypass_list_) {
            populate_bypass_listview(items);
        }
        RECT hdr{rect_bypass_card_.left, rect_bypass_card_.top, rect_bypass_card_.right - S(295), rect_bypass_card_.top + S(36)};
        InvalidateRect(hwnd_, &hdr, FALSE);
    }

    void append_wide_log_chunk(const std::wstring& w) {
        if (!edit_log_ || w.empty()) return;
        if (auto_scroll_log_) {
            int len = GetWindowTextLengthW(edit_log_);
            if (len > 180000) {
                SendMessageW(edit_log_, EM_SETSEL, 0, 90000);
                SendMessageW(edit_log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
                len = GetWindowTextLengthW(edit_log_);
            }
            SendMessageW(edit_log_, EM_SETSEL, len, len);
            SendMessageW(edit_log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(w.c_str()));
            SendMessageW(edit_log_, EM_SCROLLCARET, 0, 0);
        } else {
            // Preserve exact viewport scroll position while user is reading history
            SendMessageW(edit_log_, WM_SETREDRAW, FALSE, 0);
            int top_line = static_cast<int>(SendMessageW(edit_log_, EM_GETFIRSTVISIBLELINE, 0, 0));
            DWORD sel_s = 0, sel_e = 0;
            SendMessageW(edit_log_, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_s), reinterpret_cast<LPARAM>(&sel_e));
            int len = GetWindowTextLengthW(edit_log_);
            if (len > 220000) {
                SendMessageW(edit_log_, EM_SETSEL, 0, 60000);
                SendMessageW(edit_log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
                len = GetWindowTextLengthW(edit_log_);
            }
            SendMessageW(edit_log_, EM_SETSEL, len, len);
            SendMessageW(edit_log_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(w.c_str()));
            SendMessageW(edit_log_, EM_SETSEL, sel_s, sel_e);
            int cur_top = static_cast<int>(SendMessageW(edit_log_, EM_GETFIRSTVISIBLELINE, 0, 0));
            if (cur_top != top_line) {
                SendMessageW(edit_log_, EM_LINESCROLL, 0, top_line - cur_top);
            }
            SendMessageW(edit_log_, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(edit_log_, nullptr, FALSE);
        }
    }

    void append_log_text(const std::string& line) {
        append_wide_log_chunk(utf8_to_wide(line + "\r\n"));
    }

    void flush_pending_logs() {
        std::deque<std::string> batch;
        {
            std::lock_guard<std::mutex> lk(log_mu_);
            batch.swap(pending_logs_);
        }
        if (batch.empty() || !edit_log_) return;
        std::string combined;
        for (const auto& s : batch) { combined += s; combined += "\r\n"; }
        append_wide_log_chunk(utf8_to_wide(combined));
    }

    void set_busy(bool busy) {
        busy_task_ = busy;
        EnableWindow(btn_apply_, !busy);
        EnableWindow(btn_speedtest_, !busy);
        EnableWindow(btn_update_, !busy);
        InvalidateRect(btn_apply_, nullptr, FALSE);
        InvalidateRect(btn_speedtest_, nullptr, FALSE);
        InvalidateRect(btn_update_, nullptr, FALSE);
    }

    void handle_apply_region() {
        if (busy_task_) return;
        wchar_t rbuf[128]{}, ibuf[64]{};
        GetWindowTextW(cmb_region_, rbuf, 127);
        GetWindowTextW(cmb_isp_, ibuf, 63);

        std::string raw_region = wide_to_utf8(rbuf);
        std::string raw_isp = wide_to_utf8(ibuf);
        auto info = RegionDb::resolve(raw_region);
        cfg_.local_region = info.city.empty() ? info.province : info.city;
        cfg_.local_isp = RegionDb::normalize_isp(raw_isp);
        SetWindowTextW(cmb_region_, localized_city_name(cfg_.local_region).c_str());

        pool_.load(cfg_);
        tracker_.clear();
        AppConfigManager::save(config_path_, cfg_);

        log_info(std::string(TRS("[Region] 已切换地区为: ", "[Region] Switched region to: ")) + cfg_.local_region + " (" + info.province + ") / " + cfg_.local_isp);
        if (cfg_.auto_restart_gaming_services && AppConfigManager::is_admin()) {
            std::thread([]() { AppConfigManager::restart_gaming_services(); }).detach();
        }
        show_tray_balloon(TRW(L"地区设置已生效", L"Region Applied"),
            utf8_to_wide(std::string(TRS("已自动优选 ", "Auto-selected ")) + cfg_.local_region + " (" + cfg_.local_isp + ")" +
                         TRS(" 周边节点，正在测速验证...", " nearby nodes, running speed test...")).c_str());
        handle_speedtest();
    }

    void handle_speedtest() {
        if (busy_task_) return;
        set_busy(true);
        std::thread([this]() {
            SpeedTester::run_and_optimize(pool_);
            tracker_.clear();
            if (hwnd_) PostMessageW(hwnd_, WM_SPEEDTEST_DONE, 0, 0);
        }).detach();
    }

    void handle_update_ips() {
        if (busy_task_) return;
        set_busy(true);
        std::thread([this]() {
            log_info(TRS("[Updater] 正在通过 HTTP 重定向拉取最新官方节点库...",
                         "[Updater] Fetching latest official CDN node lists via HTTP redirect..."));
            if (IpUpdater::sync_ip_lists(cfg_.ip_base_url, cfg_.resource_dir, true)) {
                pool_.load(cfg_);
                tracker_.clear();
                log_info(TRS("[Updater] IP 库已热重载完成！", "[Updater] IP lists hot-reloaded successfully!"));
            } else {
                log_info(TRS("[Updater] IP 库更新失败，请检查网络。", "[Updater] Failed to update IP lists. Check network."));
            }
            if (hwnd_) PostMessageW(hwnd_, WM_SPEEDTEST_DONE, 1, 0);
        }).detach();
    }

    void handle_toggle_autostart() {
        bool target = !is_chk_checked(chk_autostart_);
        if (AppConfigManager::set_autostart(target)) {
            set_chk_checked(chk_autostart_, target);
            log_info(target ? TRS("[Autostart] 已开启开机自启 (管理员静默托盘)", "[Autostart] Enabled Admin silent tray autostart")
                            : TRS("[Autostart] 已关闭开机自启", "[Autostart] Disabled autostart"));
        } else {
            log_info(TRS("[Autostart] 设置失败（请确认以管理员身份运行本程序）",
                         "[Autostart] Failed (please run as Administrator)"));
        }
    }

    void handle_toggle_notify() {
        cfg_.enable_notifications = !cfg_.enable_notifications;
        set_chk_checked(chk_notify_, cfg_.enable_notifications);
        AppConfigManager::save(config_path_, cfg_);
        log_info(cfg_.enable_notifications
            ? TRS("[UI] 已开启托盘通知弹窗", "[UI] Tray notifications enabled")
            : TRS("[UI] 已关闭托盘通知弹窗", "[UI] Tray notifications disabled"));
    }

    void handle_toggle_restart_gs() {
        cfg_.auto_restart_gaming_services = !cfg_.auto_restart_gaming_services;
        set_chk_checked(chk_restart_gs_, cfg_.auto_restart_gaming_services);
        AppConfigManager::save(config_path_, cfg_);
        log_info(cfg_.auto_restart_gaming_services
            ? TRS("[Service] 已开启：切换地区/添加规则时自动重启 GamingServices",
                  "[Service] Enabled: Auto-restart GamingServices on region/rule change")
            : TRS("[Service] 已关闭：切换地区时不重启 GamingServices",
                  "[Service] Disabled: Do not auto-restart GamingServices"));
    }

    void apply_language_to_ui() {
        SetWindowTextW(hwnd_, TRW(L"XboxSmartProxy v0.1 — 智能分层 CDN 加速引擎",
                                  L"XboxSmartProxy v0.1 — Smart Tiered CDN Accelerator"));
        SetWindowTextW(btn_apply_, TRW(L"应用地区", L"Apply Region"));
        SetWindowTextW(btn_speedtest_, TRW(L"一键测速优选", L"Speed Test"));
        SetWindowTextW(btn_update_, TRW(L"更新 IP 库", L"Update IPs"));
        SetWindowTextW(btn_lang_, TRW(L"EN", L"中文"));
        SetWindowTextW(btn_domains_, TRW(L"域名规则", L"Domains"));
        SetWindowTextW(btn_clean_hosts_, TRW(L"清理 hosts", L"Clean Hosts"));
        SetWindowTextW(btn_clear_log_, TRW(L"清空日志", L"Clear Log"));
        SetWindowTextW(chk_autostart_, TRW(L"开机自启(管理员)", L"Autostart (Admin)"));
        SetWindowTextW(chk_notify_, TRW(L"托盘通知弹窗", L"Tray Alerts"));
        SetWindowTextW(chk_restart_gs_, TRW(L"切地区重启游戏服务", L"Restart GamingSvc"));
        SetWindowTextW(chk_autoscroll_, TRW(L"自动滚到底部", L"Auto-scroll"));
        SetWindowTextW(btn_bypass_refresh_, TRW(L"刷新连接", L"Refresh"));
        SetWindowTextW(btn_bypass_add_, TRW(L"将勾选加入 domains.txt", L"Add Checked to domains.txt"));

        populate_region_isp_combos();

        auto set_col = [&](int idx, const wchar_t* title) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT;
            col.pszText = const_cast<LPWSTR>(title);
            SendMessageW(bypass_list_, LVM_SETCOLUMNW, static_cast<WPARAM>(idx), reinterpret_cast<LPARAM>(&col));
        };
        set_col(0, TRW(L"域名 (勾选加入 domains.txt)", L"Domain (Check to add to domains.txt)"));
        set_col(1, TRW(L"远程 IP:端口", L"Remote IP:Port"));
        set_col(2, TRW(L"来源 / 进程", L"Source / Process"));
        set_col(3, TRW(L"状态", L"Status"));

        run_bypass_scan_tick();
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void handle_toggle_lang() {
        I18n::instance().toggle();
        cfg_.language = I18n::instance().lang_code();
        AppConfigManager::save(config_path_, cfg_);
        apply_language_to_ui();
        log_info(TRS("[UI] 界面语言已切换为: 中文", "[UI] Display language switched to: English"));
    }

    void handle_clean_hosts() {
        int removed = 0;
        if (AppConfigManager::clean_legacy_hosts(&removed)) {
            if (removed > 0) {
                log_info("[Hosts] 已清理 " + std::to_string(removed) + " 条临时 hosts 记录！");
                MessageBoxW(hwnd_, L"已成功清理系统 hosts 中的临时记录！", L"清理完成", MB_ICONINFORMATION | MB_OK);
            } else {
                log_info("[Hosts] 系统 hosts 很干净，没有残留的临时记录。");
                MessageBoxW(hwnd_, L"系统 hosts 中没有检测到临时记录。", L"提示", MB_ICONINFORMATION | MB_OK);
            }
        } else {
            log_info("[Hosts] 清理 hosts 失败（需要管理员权限）。");
            MessageBoxW(hwnd_, L"清理 hosts 失败，请以管理员身份运行本程序。", L"权限不足", MB_ICONWARNING | MB_OK);
        }
    }

    // --- Dark-Themed Real-Time Bypassed Domain Scanner Window (5s auto-refresh) ---
    void open_bypass_dialog() {
        if (bypass_hwnd_ && IsWindow(bypass_hwnd_)) {
            run_bypass_scan_tick();
            ShowWindow(bypass_hwnd_, SW_SHOW);
            SetForegroundWindow(bypass_hwnd_);
            return;
        }

        HINSTANCE hinst = GetModuleHandleW(nullptr);
        static bool reg = false;
        if (!reg) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = bypass_wnd_proc_thunk;
            wc.hInstance = hinst;
            wc.hIcon = tray_icon_;
            wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
            wc.hbrBackground = br_bg_;
            wc.lpszClassName = L"XboxSmartProxyBypassWnd";
            RegisterClassExW(&wc);
            reg = true;
        }

        int dw = S(820), dh = S(500);
        RECT pr{};
        GetWindowRect(hwnd_, &pr);
        int x = pr.left + ((pr.right - pr.left) - dw) / 2;
        int y = pr.top + ((pr.bottom - pr.top) - dh) / 2;

        bypass_hwnd_ = CreateWindowExW(
            0, L"XboxSmartProxyBypassWnd",
            L"漏网域名实时检测 (DNS 放行事件即时更新 · 零定时轮询)",
            WS_OVERLAPPEDWINDOW,
            x, y, dw, dh, hwnd_, nullptr, hinst, this);
        if (!bypass_hwnd_) return;

        enable_dark_titlebar(bypass_hwnd_);

        bypass_status_ = CreateWindowExW(0, L"STATIC", L"事件实时监听中：有新放行域名时自动更新",
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            S(16), S(12), dw - S(50), S(22),
            bypass_hwnd_, reinterpret_cast<HMENU>(IDC_BYPASS_STATUS), hinst, nullptr);
        SendMessageW(bypass_status_, WM_SETFONT, reinterpret_cast<WPARAM>(font_small_), TRUE);

        bypass_list_ = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_BORDER | LVS_REPORT | LVS_SHOWSELALWAYS,
            S(16), S(40), dw - S(48), dh - S(142),
            bypass_hwnd_, reinterpret_cast<HMENU>(IDC_BYPASS_LIST), hinst, nullptr);
        ListView_SetExtendedListViewStyle(bypass_list_, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        ListView_SetBkColor(bypass_list_, COL_CARD);
        ListView_SetTextBkColor(bypass_list_, COL_CARD);
        ListView_SetTextColor(bypass_list_, COL_TEXT);
        apply_dark_explorer_theme(bypass_list_);
        SendMessageW(bypass_list_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

        auto add_col = [&](int idx, const wchar_t* title, int width) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
            col.pszText = const_cast<LPWSTR>(title);
            col.cx = S(width);
            col.iSubItem = idx;
            SendMessageW(bypass_list_, LVM_INSERTCOLUMNW, static_cast<WPARAM>(idx), reinterpret_cast<LPARAM>(&col));
        };
        add_col(0, L"域名 (勾选后加入 domains.txt)", 310);
        add_col(1, L"远程 IP:端口", 155);
        add_col(2, L"来源 / 进程", 200);
        add_col(3, L"状态", 95);

        int by = dh - S(90);
        HWND b_ref = make_modern_btn(hinst, bypass_hwnd_, L"立即扫描", IDC_BYPASS_REFRESH);
        HWND b_add = make_modern_btn(hinst, bypass_hwnd_, L"将勾选域名加入 domains.txt", IDC_BYPASS_ADD);
        HWND b_cls = make_modern_btn(hinst, bypass_hwnd_, L"关闭", IDC_BYPASS_CLOSE);
        MoveWindow(b_ref, S(16), by, S(104), S(34), TRUE);
        MoveWindow(b_add, S(130), by, S(236), S(34), TRUE);
        MoveWindow(b_cls, dw - S(132), by, S(96), S(34), TRUE);
        SendMessageW(b_ref, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);
        SendMessageW(b_add, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_bold_), TRUE);
        SendMessageW(b_cls, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

        run_bypass_scan_tick();
        ShowWindow(bypass_hwnd_, SW_SHOW);
        UpdateWindow(bypass_hwnd_);
    }

    void save_current_bypass_checks() {
        if (!bypass_list_) return;
        int n = ListView_GetItemCount(bypass_list_);
        for (int i = 0; i < n && i < static_cast<int>(bypass_items_.size()); ++i) {
            const std::string& dom = bypass_items_[i].domain;
            if (dom.empty()) continue;
            if (ListView_GetCheckState(bypass_list_, i)) {
                bypass_checked_domains_.insert(dom);
            } else {
                bypass_checked_domains_.erase(dom);
            }
        }
    }

    void populate_bypass_listview(const std::vector<BypassEntry>& items) {
        if (!bypass_list_) return;
        // Preserve user's checked selections before refreshing
        save_current_bypass_checks();

        SendMessageW(bypass_list_, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(bypass_list_);
        bypass_items_ = items;

        for (size_t i = 0; i < bypass_items_.size(); ++i) {
            const auto& e = bypass_items_[i];
            std::wstring wdom = e.domain.empty()
                ? TRW(L"<旧缓存连接/未经过本机DNS>", L"<Cached conn / bypassed local DNS>")
                : utf8_to_wide(e.domain);
            std::wstring wip = utf8_to_wide(e.remote_ip + ":" + std::to_string(e.remote_port));
            std::wstring wsrc = utf8_to_wide(e.source);

            std::string dummy;
            bool already = !e.domain.empty() && router_.match(e.domain, cfg_.proxy_ip, dummy);
            std::wstring wstat = e.domain.empty()
                ? TRW(L"建议重启服务", L"Restart Svc")
                : (already ? TRW(L"已在规则中", L"In Rules") : TRW(L"未劫持", L"Bypassed"));

            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            item.pszText = const_cast<LPWSTR>(wdom.c_str());
            SendMessageW(bypass_list_, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
            auto set_sub = [&](int sub, const std::wstring& txt) {
                LVITEMW s{};
                s.iSubItem = sub;
                s.pszText = const_cast<LPWSTR>(txt.c_str());
                SendMessageW(bypass_list_, LVM_SETITEMTEXTW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&s));
            };
            set_sub(1, wip);
            set_sub(2, wsrc);
            set_sub(3, wstat);

            if (!e.domain.empty()) {
                bool should_check = bypass_checked_domains_.count(e.domain) > 0;
                if (should_check) {
                    ListView_SetCheckState(bypass_list_, static_cast<int>(i), TRUE);
                }
            }
        }
        SendMessageW(bypass_list_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(bypass_list_, nullptr, FALSE);

        if (bypass_status_) {
            std::wstring st = L"事件实时监听中 (零定时轮询)   ·   最近更新: " + last_bypass_scan_time_ +
                              L"   ·   共 " + std::to_wstring(items.size()) + L" 条记录 (" +
                              std::to_wstring(live_bypass_unhijacked_) + L" 个未劫持)";
            SetWindowTextW(bypass_status_, st.c_str());
        }
    }

    void apply_selected_bypass_domains() {
        if (!bypass_list_) return;
        save_current_bypass_checks();

        std::vector<std::string> selected(bypass_checked_domains_.begin(), bypass_checked_domains_.end());
        if (selected.empty()) {
            MessageBoxW(hwnd_, L"请先勾选至少一个有效的域名（跳过“未经过本机DNS”的旧连接项）。",
                        L"提示", MB_ICONINFORMATION | MB_OK);
            return;
        }

        int added = BypassTracker::append_domains_to_file(cfg_.domains_file, selected);
        bypass_checked_domains_.clear();
        router_.reload_if_changed(true);
        AppConfigManager::run_hidden_cmd("ipconfig /flushdns");
        log_info(std::string(TRS("[Bypass] 已将 ", "[Bypass] Added ")) + std::to_string(added) +
                 TRS(" 个漏网域名加入 domains.txt 并热加载生效！", " bypassed domain(s) to domains.txt and hot-reloaded!"));
        if (cfg_.auto_restart_gaming_services && AppConfigManager::is_admin()) {
            std::thread([]() { AppConfigManager::restart_gaming_services(); }).detach();
        }
        run_bypass_scan_tick();
        MessageBoxW(hwnd_,
                    utf8_to_wide("已成功添加 " + std::to_string(added) + " 个域名到 domains.txt 并立即生效！").c_str(),
                    L"添加成功", MB_ICONINFORMATION | MB_OK);
    }

    static LRESULT CALLBACK bypass_wnd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        TrayDashboardApp* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<TrayDashboardApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<TrayDashboardApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            switch (msg) {
                case WM_CTLCOLORSTATIC: {
                    HDC hdc = reinterpret_cast<HDC>(wp);
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, COL_MUTED);
                    return reinterpret_cast<LRESULT>(self->br_bg_);
                }
                case WM_DRAWITEM:
                    self->draw_owner_control(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                    return TRUE;
                case WM_COMMAND: {
                    int id = LOWORD(wp);
                    if (id == IDC_BYPASS_REFRESH) { self->run_bypass_scan_tick(); return 0; }
                    if (id == IDC_BYPASS_ADD) { self->apply_selected_bypass_domains(); return 0; }
                    if (id == IDC_BYPASS_CLOSE) { DestroyWindow(hwnd); return 0; }
                    break;
                }
                case WM_DESTROY:
                    self->bypass_hwnd_ = nullptr;
                    self->bypass_list_ = nullptr;
                    self->bypass_status_ = nullptr;
                    return 0;
                default:
                    break;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK wnd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        TrayDashboardApp* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<TrayDashboardApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<TrayDashboardApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->wnd_proc(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_ERASEBKGND:
                return 1; // handled by double-buffered WM_PAINT
            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hwnd, &ps);
                paint_main_window(hdc);
                EndPaint(hwnd, &ps);
                return 0;
            }
            case WM_DRAWITEM:
                draw_owner_control(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wp);
                HWND ctrl = reinterpret_cast<HWND>(lp);
                if (ctrl == edit_log_) {
                    SetTextColor(hdc, COL_LOG_TEXT);
                    SetBkColor(hdc, COL_LOG_BG);
                    return reinterpret_cast<LRESULT>(br_log_bg_);
                }
                SetTextColor(hdc, COL_TEXT);
                SetBkColor(hdc, COL_CARD);
                return reinterpret_cast<LRESULT>(br_card_);
            }
            case WM_SIZE:
                if (wp != SIZE_MINIMIZED) layout_controls();
                return 0;
            case WM_DPICHANGED: {
                dpi_ = HIWORD(wp);
                rebuild_fonts();
                apply_fonts();
                auto* nr = reinterpret_cast<RECT*>(lp);
                SetWindowPos(hwnd, nullptr, nr->left, nr->top,
                             nr->right - nr->left, nr->bottom - nr->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                layout_controls();
                return 0;
            }
            case WM_TIMER:
                if (wp == TIMER_STATS_ID) update_stats_ui();
                return 0;
            case WM_BYPASS_UPDATE:
                run_bypass_scan_tick();
                return 0;
            case WM_APPEND_LOG:
                flush_pending_logs();
                return 0;
            case WM_SPEEDTEST_DONE:
                set_busy(false);
                if (wp == 0) {
                    show_tray_balloon(L"节点测速优选完成", L"已自动将最快节点排至首选梯队！");
                }
                return 0;
            case WM_COMMAND: {
                int id = LOWORD(wp);
                switch (id) {
                    case IDC_BTN_APPLY_REGION: handle_apply_region(); break;
                    case IDC_BTN_SPEEDTEST:
                    case IDM_SPEEDTEST: handle_speedtest(); break;
                    case IDC_BTN_UPDATE_IPS:
                    case IDM_UPDATE_IPS: handle_update_ips(); break;
                    case IDC_BTN_LANG:
                    case IDM_LANG: handle_toggle_lang(); break;
                    case IDC_BTN_DOMAINS:
                    case IDM_DOMAINS:
                        ShellExecuteW(nullptr, L"open", L"notepad.exe",
                                      utf8_to_wide(cfg_.domains_file).c_str(), nullptr, SW_SHOW);
                        break;
                    case IDC_BYPASS_REFRESH: run_bypass_scan_tick(); break;
                    case IDC_BYPASS_ADD: apply_selected_bypass_domains(); break;
                    case IDM_BYPASS:
                        run_bypass_scan_tick();
                        ShowWindow(hwnd, SW_SHOW);
                        ShowWindow(hwnd, SW_RESTORE);
                        SetForegroundWindow(hwnd);
                        break;
                    case IDC_BTN_CLEAN_HOSTS: handle_clean_hosts(); break;
                    case IDC_BTN_CLEAR_LOG:
                        if (edit_log_) SetWindowTextW(edit_log_, L"");
                        break;
                    case IDC_CHK_AUTOSTART:
                    case IDM_AUTOSTART: handle_toggle_autostart(); break;
                    case IDC_CHK_NOTIFY:
                    case IDM_NOTIFY: handle_toggle_notify(); break;
                    case IDC_CHK_RESTART_GS: handle_toggle_restart_gs(); break;
                    case IDC_CHK_AUTOSCROLL:
                        auto_scroll_log_ = !auto_scroll_log_;
                        set_chk_checked(chk_autoscroll_, auto_scroll_log_);
                        if (auto_scroll_log_ && edit_log_) {
                            int len = GetWindowTextLengthW(edit_log_);
                            SendMessageW(edit_log_, EM_SETSEL, len, len);
                            SendMessageW(edit_log_, EM_SCROLLCARET, 0, 0);
                        }
                        break;
                    case IDM_SHOW:
                        ShowWindow(hwnd, SW_SHOW);
                        ShowWindow(hwnd, SW_RESTORE);
                        SetForegroundWindow(hwnd);
                        break;
                    case IDM_EXIT:
                        quitting_ = true;
                        DestroyWindow(hwnd);
                        break;
                    default: break;
                }
                return 0;
            }
            case WM_TRAYICON:
                if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
                    ShowWindow(hwnd, SW_SHOW);
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                } else if (lp == WM_RBUTTONUP) {
                    show_tray_menu();
                }
                return 0;
            case WM_ENDSESSION:
                if (wp) DestroyWindow(hwnd);
                return 0;
            case WM_CLOSE:
                if (!quitting_) {
                    ShowWindow(hwnd, SW_HIDE);
                    show_tray_balloon(L"已最小化到系统托盘", L"加速服务仍在后台运行，右键托盘图标可完全退出。");
                    return 0;
                }
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                KillTimer(hwnd, TIMER_STATS_ID);
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(hwnd, msg, wp, lp);
        }
    }
};

} // namespace xsp
