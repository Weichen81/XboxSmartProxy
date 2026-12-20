# XboxSmartProxy

[中文说明](#中文说明) | [English](#english)

---

<a id="中文说明"></a>
## 中文说明

纯 C++20 原生 Win32 编写的 Xbox / Microsoft Store 智能分层 CDN 加速代理与内置 UDP DNS 服务器（零 .NET / Go / 第三方运行库依赖）。

### 为什么需要 XboxSmartProxy？

使用传统 hosts 或静态 DNS 将下载域名固定指向国内 CDN 节点时，经常出现**前 1~2 GB 满速，超过 2 GB 后骤降至几百 KB/s 甚至停滞**的现象。其根本原因是国内 CDN 边缘节点通常仅缓存热门游戏的前半部分分片，冷门分片回源缓慢。

**XboxSmartProxy** 通过 **4 层智能调度 + 后台静默回切** 解决这一问题：
- **4 层自动故障转移**：`T1 本地同运营商` → `T2 全国同运营商` → `T3 国内跨运营商` → `T4 全球高速节点（Fastly / Akamai）`。
- **智能水位记忆**：单文件某偏移量后国内全部未命中时，后续分片直接走 T4 全球高速节点满速下载，避免逐个分片等待国内超时。
- **后台静默探测（每 2 分钟 / 每 4 GB）**：在后台独立线程静默探测国内节点，对正在下载的连接零影响；一旦国内恢复缓存即自动切回。

### 快速上手

1. **运行程序**
   - 从 [Releases](https://github.com/Weichen81/XboxSmartProxy/releases) 下载 `XboxSmartProxy.exe`（或按下方说明自行编译）。
   - **右键 → 以管理员身份运行**（需管理员权限绑定 UDP 53 / TCP 80、自动配置网卡 DNS 及重启游戏服务）。
   - 启动前请确保 53 与 80 端口未被其他本地代理或 Web 服务占用。
2. **自动接管与还原 DNS（免手动配置）**
   - 启动时自动识别本机局域网 IP（例如 `192.168.x.x`），将活动网卡 IPv4 DNS 自动指向本机代理 IP，并保留原 DNS 作为上游。
   - **完全退出程序**（右键系统托盘图标 → 退出）时自动还原原始网卡 DNS（或 DHCP）并刷新 DNS 缓存。
3. **选择地区与一键测速**
   - 在界面选择或输入城市（支持中文与拼音，如 `上海` / `shanghai`、`厦门` / `xiamen`）及运营商（`电信` / `联通` / `移动`），点击 **「应用地区」** 即可自动按地理邻近度重排节点并测速优选。
   - 可随时点击 **「一键测速优选」** 或 **「更新 IP 库」** 刷新节点列表。
4. **开始下载**
   - 打开 Xbox App 或 Microsoft Store 开始/继续下载游戏。勾选 **「切地区重启游戏服务」** 后，启动及切换地区时会自动重启 `GamingServices` / `GamingServicesNet` 以清除旧连接缓存。

### 界面功能说明

| 模块 | 说明 |
| :--- | :--- |
| **顶部实时速度卡片** | 展示实时速度（`MB/s` / `Mbps`）、累计流量、活跃连接、T1~T4 分层命中统计、当前节点，以及 **60 秒实时速度折线面积图**。 |
| **控制栏** | 地区/运营商切换、**应用地区**、**一键测速优选**、**更新 IP 库**、**域名规则 (`domains.txt`)**、**清理 hosts**、**清空日志**、**EN / 中文** 实时切换。 |
| **开关选项** | **开机自启(管理员)**（通过计划任务管理员静默托盘启动）、**托盘通知弹窗**、**切地区重启游戏服务**。 |
| **漏网域名实时列表（上半区）** | 纯事件驱动（零定时轮询），实时列出游戏下载服务未劫持的 HTTP 80 域名，勾选后点击 **「将勾选加入 domains.txt」** 即可热加载生效。 |
| **实时日志（下半区）** | 输出 `[DNS]` 劫持、`[Serve]` 分层命中、`[Failover]` 切换与 `[BgProbe]` 静默回切日志。右上角提供 **「自动滚到底部」** 复选框，取消勾选可锁定滚动位置方便查阅历史日志。 |
| **系统托盘** | 点击主窗口关闭按钮最小化到托盘继续运行；双击图标恢复界面，右键可测速、切换语言或完全退出并还原 DNS。 |

### 配置文件与命令行

- `config.ini`（首次运行自动生成）：
  ```ini
  listen_ip=auto
  listen_port=80
  proxy_ip=auto
  dns_port=53
  upstream_dns=223.5.5.5
  local_region=上海
  local_isp=电信
  auto_speedtest=true
  enable_notifications=true
  auto_restart_gaming_services=true
  language=auto          # auto（跟随系统语言）| zh | en
  ```
- `domains.txt`：自定义劫持域名规则，每行一条，支持通配符（如 `*.dl.delivery.mp.microsoft.com`），保存后热加载生效。
- 常用命令行参数：
  ```powershell
  XboxSmartProxy.exe --tray              # 静默启动到系统托盘
  XboxSmartProxy.exe --cli               # 纯命令行模式
  XboxSmartProxy.exe --region shanghai   # 指定地区（中文/拼音）
  XboxSmartProxy.exe --isp 电信          # 指定运营商
  XboxSmartProxy.exe --speedtest         # 仅执行测速优选
  XboxSmartProxy.exe --clean-hosts       # 清理系统 hosts 中的临时记录
  ```

### 常见问题

- **为什么需要监听 80 / 53 端口？** 透明 DNS 劫持只能重定向 IP 无法改变端口，Xbox / Microsoft Store 游戏下载固定使用 HTTP 80 端口，系统 DNS 固定使用 53 端口。本程序默认仅绑定局域网 IP，不与 `127.0.0.1:80` 冲突。
- **为什么不劫持 443 端口域名？** HTTPS 443 用于账号登录、授权和商店元数据并校验 TLS 证书，劫持会导致登录失败；漏网列表已自动过滤 443 端口连接。
- **异常断电后如何恢复 DNS？** 在 Windows 网卡 IPv4 属性中改回「自动获得 DNS 服务器地址」或原本的 DNS 即可。

---

<a id="english"></a>
## English

Pure C++20 native Win32 smart tiered CDN reverse proxy and built-in UDP DNS server for Xbox / Microsoft Store PC downloads (zero .NET, Go, or external runtime dependencies).

### Why XboxSmartProxy?

When pinning Xbox / Microsoft Store download domains to domestic CDN IPs via static hosts or DNS, downloads often run at full speed for the first 1–2 GB and then plummet to a few hundred KB/s. Domestic edge nodes typically cache only the beginning of popular packages and stall when fetching uncached chunks.

**XboxSmartProxy** solves this with **4-tier automatic failover + silent background re-probing**:
- **4-Tier Routing**: `T1 Local Same-ISP` → `T2 National Same-ISP` → `T3 Domestic Cross-ISP` → `T4 Global (Fastly / Akamai)`.
- **Per-File Cache Miss Watermark**: Once domestic tiers miss beyond a given byte offset, subsequent chunks route directly to T4 Global at full speed without stalling on repeated domestic timeouts.
- **Silent Background Re-probe (Every 2 min / 4 GB)**: A separate background thread silently checks domestic tiers with zero impact on active download connections and seamlessly switches back once domestic cache recovers.

### Quick Start

1. **Run as Administrator**
   - Download `XboxSmartProxy.exe` from [Releases](https://github.com/Weichen81/XboxSmartProxy/releases) (or build from source below).
   - Right-click → **Run as administrator** (required to bind UDP 53 / TCP 80, configure NIC DNS, and optionally restart `GamingServices`).
   - Make sure no other local DNS server or web server is occupying port 53 or 80 on your LAN IP.
2. **Automatic NIC DNS Takeover & Restore**
   - On startup, automatically detects your LAN IPv4 (e.g., `192.168.x.x`), sets the active adapter's DNS to the local proxy, and preserves your previous DNS as upstream.
   - On full exit (right-click tray icon → **Exit XboxSmartProxy**), automatically restores your original DNS settings (or DHCP) and flushes the DNS cache.
3. **Select Region & Speed Test**
   - Pick or type your city (e.g., `Shanghai`, `Xiamen`, `Beijing`) and ISP (`China Telecom`, `China Unicom`, `China Mobile`), then click **Apply Region** to rank nearby nodes and run a concurrent benchmark.
   - Use **Speed Test** or **Update IPs** anytime to refresh node rankings.
4. **Start Downloading**
   - Start or resume your download in the Xbox App or Microsoft Store. Enabling **Restart GamingSvc** automatically restarts `GamingServices` / `GamingServicesNet` on startup and region changes to clear stale direct connections.

### Dashboard Overview

| Panel | Description |
| :--- | :--- |
| **Live Telemetry Card** | Real-time speed (`MB/s` & `Mbps`), total transferred GB, active connections, T1–T4 hit counters, active node, and a **60-second live speed area chart**. |
| **Controls** | Region/ISP selectors, **Apply Region**, **Speed Test**, **Update IPs**, **Domains (`domains.txt`)**, **Clean Hosts**, **Clear Log**, and live **EN / 中文** switcher. |
| **Toggles** | **Autostart (Admin)** via Task Scheduler (silent tray launch), **Tray Alerts**, and **Restart GamingSvc**. |
| **Bypassed Domains (Upper Split)** | Event-driven (zero polling) list of un-hijacked HTTP:80 domains from `GamingServices` / `GamingServicesNet`. Check any domain and click **Add Checked to domains.txt** to hot-reload immediately. |
| **Live Log (Lower Split)** | Real-time `[DNS]`, `[Serve]`, `[Failover]`, and `[BgProbe]` logs. Uncheck **Auto-scroll** in the top-right corner to lock the scroll position while reading history. |
| **System Tray** | Closing the window minimizes to the system tray; double-click to restore, right-click for quick actions or clean exit. |

### Build from Source

Requires Windows + **LLVM-MinGW (UCRT 64-bit)** (`clang++` and `llvm-windres`):

```bat
build.bat
```

Or manually:

```powershell
llvm-windres app.rc -O coff -o app.res
clang++ -O3 -std=c++20 -mwindows -Wall -Wextra main.cpp app.res -o XboxSmartProxy.exe -lws2_32 -lwinhttp -lcomctl32 -lgdi32 -lshell32 -ladvapi32 -liphlpapi
```

### FAQ

- **Why ports 80 and 53?** Transparent DNS redirection only changes the target IP, not the port; Xbox / Microsoft Store HTTP downloads always use port 80 and system DNS uses port 53. Binding strictly to your LAN IP avoids conflicts with `127.0.0.1:80`.
- **Why are HTTPS port 443 domains excluded?** Port 443 carries TLS-verified sign-in, auth, and store metadata APIs; hijacking them breaks sign-in. The bypassed domain list automatically filters out port 443 connections.
- **How do I restore DNS after an unexpected power loss?** Open Windows Network Adapter IPv4 Properties and switch DNS back to **Obtain DNS server address automatically** (or your router's DNS).
