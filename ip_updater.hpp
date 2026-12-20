#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace xsp {

class IpUpdater {
public:
    static constexpr const char* kDefaultBaseUrl =
        "https://raw.githubusercontent.com/skydevil88/XboxDownload/master/IP/";

    static bool download_file(const std::string& url, const std::string& save_path) {
        std::wstring wurl(url.begin(), url.end());

        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t host_buf[256]{};
        wchar_t path_buf[2048]{};
        uc.lpszHostName = host_buf;
        uc.dwHostNameLength = static_cast<DWORD>(std::size(host_buf));
        uc.lpszUrlPath = path_buf;
        uc.dwUrlPathLength = static_cast<DWORD>(std::size(path_buf));

        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
            std::cerr << "[IpUpdater] Invalid URL: " << url << "\n";
            return false;
        }

        HINTERNET hSession = WinHttpOpen(L"XboxSmartProxy/1.0",
                                         WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME,
                                         WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) return false;

        // Automatically follow HTTP 301/302/307/308 redirects (no GitHub REST API needed)
        DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
        WinHttpSetTimeouts(hSession, 5000, 5000, 8000, 10000);

        HINTERNET hConnect = WinHttpConnect(hSession, uc.lpszHostName, uc.nPort, 0);
        if (!hConnect) {
            WinHttpCloseHandle(hSession);
            return false;
        }

        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", uc.lpszUrlPath,
                                                nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!hRequest) {
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return false;
        }

        bool ok = false;
        if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hRequest, nullptr)) {
            DWORD status = 0;
            DWORD status_len = sizeof(status);
            WinHttpQueryHeaders(hRequest,
                                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_len,
                                WINHTTP_NO_HEADER_INDEX);
            if (status == 200) {
                std::filesystem::create_directories(std::filesystem::path(save_path).parent_path());
                std::string tmp_path = save_path + ".tmp";
                std::ofstream ofs(tmp_path, std::ios::binary);
                char buf[16384];
                DWORD read_bytes = 0;
                size_t total = 0;
                while (WinHttpReadData(hRequest, buf, sizeof(buf), &read_bytes) && read_bytes > 0) {
                    ofs.write(buf, read_bytes);
                    total += read_bytes;
                }
                ofs.close();
                if (total > 100) {
                    std::error_code ec;
                    std::filesystem::rename(tmp_path, save_path, ec);
                    if (ec) {
                        std::filesystem::remove(save_path, ec);
                        std::filesystem::rename(tmp_path, save_path, ec);
                    }
                    ok = !ec;
                } else {
                    std::error_code ec;
                    std::filesystem::remove(tmp_path, ec);
                }
            } else {
                std::cerr << "[IpUpdater] HTTP " << status << " for " << url << "\n";
            }
        }

        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return ok;
    }

    static bool sync_ip_lists(const std::string& base_url, const std::string& target_dir, bool force_update) {
        std::string prefix = base_url;
        if (!prefix.empty() && prefix.back() != '/') prefix.push_back('/');

        const std::vector<std::string> files = {
            "IP.XboxCn1.txt",
            "IP.XboxApp.txt",
            "IP.Akamai.txt",
            "IP.XboxCn2.txt"
        };

        int downloaded = 0;
        for (const auto& name : files) {
            std::string dst = target_dir + "\\" + name;
            if (!force_update && std::filesystem::exists(dst) && std::filesystem::file_size(dst) > 100) {
                continue;
            }
            std::string url = prefix + name;
            std::cout << "[IpUpdater] Downloading " << url << " ...\n";
            if (download_file(url, dst)) {
                std::cout << "[IpUpdater] Saved -> " << dst << "\n";
                ++downloaded;
            } else {
                std::cerr << "[IpUpdater] Failed to download " << name << " (will use existing local file if present)\n";
            }
        }
        return downloaded > 0;
    }
};

} // namespace xsp
