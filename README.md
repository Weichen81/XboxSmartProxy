# XboxSmartProxy

Pure C++20 native Win32 smart tiered CDN reverse proxy and built-in UDP DNS server for Xbox / Microsoft Store PC downloads (zero external runtime dependencies).

## Key Features

- **Smart 4-Tier CDN Failover**: Automatically routes downloads across `T1 Local Same-ISP` → `T2 National Same-ISP` → `T3 Domestic Cross-ISP` → `T4 Global (Fastly / Akamai)` to eliminate the common 2 GB domestic CDN cache-miss slowdown.
- **Silent Background Domestic Re-probe**: When on T4 Global, silently probes domestic tiers every **2 minutes or 4 GB** in a background thread with zero impact on active download connections, switching back automatically when domestic cache recovers.
- **Built-in UDP DNS & Auto NIC Takeover**: Automatically takes over the active adapter's IPv4 DNS to local proxy IP, preserves original DNS as upstream, and restores cleanly on exit.
- **Event-Driven Bypassed Domain Detector**: Real-time HTTP:80 bypassed domain list embedded directly in the main dashboard — check domains and add them to `domains.txt` with hot-reload in one click.
- **Xbox Dark Fluent UI (4K Per-Monitor DPI v2)**: Double-buffered 60-second live speed curve, rounded dark cards, system tray icon, auto-scroll log toggle, and Admin Task Scheduler autostart.
- **Bilingual (中文 / English)**: Defaults to Windows UI language (`language=auto`) with instant live `EN / 中文` switching.

## Build (Windows, LLVM-MinGW UCRT 64-bit)

```bat
build.bat
```

Or manually:

```powershell
llvm-windres app.rc -O coff -o app.res
clang++ -O3 -std=c++20 -mwindows -Wall -Wextra main.cpp app.res -o XboxSmartProxy.exe -lws2_32 -lwinhttp -lcomctl32 -lgdi32 -lshell32 -ladvapi32 -liphlpapi
```

## Usage

Run `XboxSmartProxy.exe` as **Administrator** (required for binding UDP port 53, TCP port 80, NIC DNS takeover, and optional `GamingServices` restart).
