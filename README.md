# Steam CDN Redirector 2.0

纯 Python + PyQt6 重写的 Steam 下载 CDN 重定向工具。  
没有 Node.js，没有 Flask，不依赖 Steam 登录；核心是 asyncio keep-alive 本地重定向服务。

![PyQt6 界面](docs/gui.png)

## 为什么重写

旧版（`f698a5c` 及之前）在 Steam 下载时只有约 100 Mbps，静态分析结论是两层天花板叠加：

1. **逐 chunk 经过 Flask 开发服务器**：旧版把每个 Steam 下载源解析到 `127.0.0.1:443`，每个 chunk 的请求都要过本机换 302。  
   Werkzeug 3.0.3 在每次响应里强制 `Connection: close`，所以每个 chunk 都是新 TCP + 新 TLS 握手；TLS 握手串行在单个 accept 线程里；每个连接一个线程；每个请求还要同步走一次 Node.js 的 stdin/stdout JSON 往返并写控制台日志。  
   本地压测里这种栈的 chunk 请求处理能力只有百级 req/s，chunk 越小越慢。
2. **所有源被收敛成单个 CDN 域名**：旧版只允许 `cdn_use.txt` 一个域名，302 永远指向它。  
   Steam 原本是多源并行（每个源 1 条连接，多源叠加），单源速率可能只有 90–100 Mbps。

新版把这两层都改掉：

- 本地重定向服务改为 asyncio + HTTP/1.1 keep-alive，所有请求在线程池驱动的 asyncio 事件循环内处理；单机压测 **约 4,850–5,940 req/s**（旧版 Flask + Node 管道栈的耗时主要在逐 chunk 同步往返与握手，估算在百级 req/s）。
- 支持 **多目标加权轮询**：一个 chunk 请求按权重分给多个 CDN 目标；首次 chunk 请求触发后台 128 KB Range 探测，每 30 秒复测，实测低于最佳目标 5% 的目标会被临时权重归零，避免慢目标拖垮整体速度。
- 目标静态权重：白山云 100、Google 10、Akamai 5、阿里云 SteamPipe 0.5（实测近乎不可用），探测完成前也不会把一半请求发给慢目标。
- 支持 **智能模式**：国内 CDN 源保持直连，只拦截境外 / SteamCache 源；Steam 原生多源并行不受影响。
- 支持 **强制模式**：所有 CDN 源都重定向到所选目标。

## 2026 年的一个现实变化

旧版通过 Node.js 的 `node-steam-user` 匿名登录 Steam CM，调用 `ClientGetCDNAuthToken` 获取 `dl.steam.clngaa.com` / `xz.pphimalayanrt.com` 等需要 token 的 CDN 凭证。

2026-12 实测：

- 本仓库自带的 `node-steam-user` 5.0.9（原项目依赖）匿名登录成功后，`getCDNAuthToken()` 三个 CDN 全部 `Request timed out`。
- 纯 Python 的 WebSocket CM 客户端也验证了同样结果：匿名登录 `EResult.OK`，`ClientGetCDNAuthToken` 无响应。
- 旧版依赖的 token 型目标（新流云 `dl.steam.clngaa.com`、阿里云 `xz.pphimalayanrt.com`、白山 `st.dl.eccdnx.com`）无法再由第三方客户端强制指定。

因此新版只用**免 token 的 CDN 主机**作为重定向目标：

| 目标 | 主机 | 说明 |
| --- | --- | --- |
| 白山云 | `st.dl.bscstorage.net` | 国内，直接 206 返回，默认目标 |
| 阿里云 SteamPipe | `alibaba.cdn.steampipe.steamcontent.com` | 国内，免 token，实测较慢 |
| Google Cloud CDN | `google2.cdn.steampipe.steamcontent.com` | 海外，免 token |
| Akamai Partner | `steampipe-partner.akamaized.net` | 海外，免 token |
| Akamai KR | `steampipe-kr.akamaized.net` | 海外，免 token |

> 说明：`dl.steam.clngaa.com`、`xz.pphimalayanrt.com`、`st.dl.eccdnx.com` 仍保留在“智能模式”的国内白名单里（保持直连，不拦截），但不能再作为强制重定向目标。

## 工作模式

### 智能模式（默认，推荐）

- 国内 CDN 白名单（`dl.steam.clngaa.com`、`xz.pphimalayanrt.com`、`st.dl.eccdnx.com`、`st.dl.bscstorage.net`、`alibaba...`、Steam China 等）保持直连。
- 只把境外 CDN 和 SteamCache（`cacheN-*.steamcontent.com`）重定向到所选免 token 目标。
- Steam 原生多源并行完整保留；如果 Steam 已经选了国内源，重定向器收到 0 个请求，速度与直连一致。

### 强制模式

- 所有 Steam CDN 源（包括国内源）都解析到 `127.0.0.1`，由本地服务 302 到所选目标。
- 多选目标时按请求轮询。
- 适合验证“强制锚定”行为；实际速度取决于所选目标 CDN 的当前质量。

## 架构

```
Steam 下载器
  │  hosts: 需要拦截的 CDN 域名 → 127.0.0.1
  ▼
本地 asyncio 重定向服务（127.0.0.1:80 / :443，HTTP/1.1 keep-alive）
  │  解析 /depot/<id>/...，按请求轮询选择目标
  │  302 Location: http://<target-host>/depot/<id>/...
  ▼
目标 CDN（数据直连，不经过本机）
```

- `src/steam_cdn_redir/core/config.py`：CDN 目录、模式、hosts 条目生成
- `src/steam_cdn_redir/core/hosts.py`：hosts 托管块、备份、恢复、DNS 刷新
- `src/steam_cdn_redir/core/certs.py`：本地 CA / 服务器证书生成，Windows 根证书安装
- `src/steam_cdn_redir/core/redirector.py`：asyncio HTTP/HTTPS keep-alive 重定向服务
- `src/steam_cdn_redir/core/service.py`：生命周期、状态、日志
- `src/steam_cdn_redir/gui/app.py`：PyQt6 界面
- `src/steam_cdn_redir/__main__.py`：GUI / CLI 入口、管理员提权

## 安装与运行

```powershell
pip install -r requirements.txt
python run.py                 # 启动 PyQt6 界面（自动请求管理员权限）
python run.py --cli --mode force --targets baishan   # 控制台模式
```

也可以双击 `start.bat`。

常用参数：

```text
--cli                         不启动 GUI，在控制台运行
--mode smart|force            工作模式，默认 smart
--targets baishan,alibaba,... 逗号分隔的目标 key
--install-ca                  生成并安装本地 CA 证书后退出
--restore-hosts               只恢复 hosts 并退出
--no-cache-hosts              不拦截 SteamCache 的 cacheN 域名
--no-elevate                  不自动请求管理员权限
--http-port / --https-port    本地监听端口，默认 80 / 443
--home                        数据目录（证书、备份、日志）
--hosts-file                  自定义 hosts 路径（测试用）
```

### 管理员权限

修改 hosts 需要管理员权限。GUI 或 CLI 在 Windows 下启动时会通过 `ShellExecuteW("runas")` 自动提权。  
提权后控制台窗口会重新打开一次。

### hosts 安全

- 只在 hosts 中追加一个托管块：
  ```
  # >>> steam-cdn-redir managed block >>>
  ...
  # <<< steam-cdn-redir managed block <<<
  ```
- 启动前把原始 hosts 备份到 `%LOCALAPPDATA%\SteamCdnRedir\hosts.backup`。
- 停止、退出、`atexit` 都会移除托管块；异常退出后下次启动会先清理旧块。
- 任何情况下都可以执行 `python run.py --restore-hosts` 手动恢复。
- 修改后会执行 `ipconfig /flushdns`。

### HTTPS 与 CA 证书

- 现代 Steam 的 CDN 源（`dl`、`xz`、`st` 等）走 HTTP:80，智能模式 / 强制模式都不需要安装 CA。
- 如果 Steam 使用 HTTPS 的 SteamCache 源（`cacheN-*.steamcontent.com:443`），需要拦截 HTTPS：
  1. GUI 点击“安装 CA 证书”，或执行 `python run.py --install-ca`；
  2. 证书生成在 `%LOCALAPPDATA%\SteamCdnRedir\certs\`，CA 安装到 `LocalMachine\Root`；
  3. 安装后启动服务才会把 `cacheN` 域名加入 hosts 托管块。
- CA 未安装时只拦截 HTTP 源，不会拦截 `cacheN` 域名，避免 HTTPS 请求失败。

### 启动后让 Steam 生效

Steam 会缓存 CDN 域名解析和连接。启动重定向后，如果下载没有立刻变化：

- 暂停并继续下载；或
- 退出并重新打开 Steam。

## 实测结果（2026-12-25，本机，Counter-Strike 2 / AppID 730，60.9 GB）

测试方式：通过 `steam://install/730` 安装 CS2，读取 `C:\Program Files (x86)\Steam\logs\content_log.txt` 的每分钟 `Current download rate`，并用 `Get-NetTCPConnection` 观察 Steam 的 TCP 连接。

| 阶段 | 时间 | Steam 下载速率 | 本地重定向器 |
| --- | --- | --- | --- |
| 直连（未启动工具） | 00:05–00:08 | 444–527 Mbps | 未运行 |
| 智能模式（baishan 目标） | 00:06:55–00:08:17 | 444–527 Mbps | 0 请求（国内源直连，不干预） |
| 强制模式（baishan 目标） | 00:08:31–00:14:36 | 864.5 / 878.6 / 910.5 / 872.5 / 820.3 / 832.7 Mbps | 约 100–130 请求/s，全部转 baishan，0 错误；结束时共 46,908 次请求 |

强制模式运行到 00:15:37 时 Steam 报告 0 Mbps，因为 CS2 已经下载完（`BytesDownloaded = 60,977,159,024`，等于 `BytesToDownload`）。

强制模式下的连接观察：

- Steam → `127.0.0.1:80`：16 条连接（多源并行经过本地重定向器）
- Steam → 目标 CDN 节点（bscstorage 解析地址）：8 条连接
- 重定向器本地压测（asyncio + keep-alive，1 / 16 / 64 连接）：约 5,800 / 5,940 / 4,850 req/s

详细日志摘录见 [docs/test-results.md](docs/test-results.md)。

## 开发与测试

```powershell
pip install -r requirements.txt
python -m pytest -q
```

当前测试覆盖：

- hosts 托管块应用 / 重复应用 / 恢复 / 残留清理
- 智能模式 / 强制模式的 hosts 条目生成
- 重定向服务 302 路径、轮询、keep-alive、HTTPS 证书与 2000 请求并发冒烟
- Service 启动 / 停止 / hosts 恢复

## 已知限制

- 仅针对 Windows（hosts 路径、管理员提权、证书存储、`ipconfig /flushdns`）。
- 需要 token 的 CDN 不能再被强制指定（原因见上）。
- 目标 CDN 的速度会随网络、时段变化；健康探测每 30 秒才复测一次，可能有短暂滞后。
- 只重定向 `/depot/...` 等路径的请求；数据面不经过本机。
- 安装 CS2 用于实测后，测试结束保留了安装结果，如不需要可在 Steam 中卸载。
