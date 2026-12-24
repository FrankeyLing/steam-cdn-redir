# 实测记录（2026-12-25）

环境：Windows，Steam 客户端，Counter-Strike 2（AppID 730，60,977,159,024 字节下载量），
安装库 `C:\Program Files (x86)\Steam\steamapps\downloading\730`。

## Steam `content_log.txt` 速率摘录

```text
[2026-12-25 00:03:30] Current download rate: 230.652 Mbps
[2026-12-25 00:04:30] Current download rate: 481.995 Mbps
[2026-12-25 00:05:31] Current download rate: 527.001 Mbps
[2026-12-25 00:06:31] Current download rate: 521.158 Mbps
[2026-12-25 00:07:32] Current download rate: 444.016 Mbps
[2026-12-25 00:08:33] Current download rate: 467.819 Mbps
[2026-12-25 00:09:33] Current download rate: 864.511 Mbps
[2026-12-25 00:10:34] Current download rate: 878.606 Mbps
[2026-12-25 00:11:34] Current download rate: 910.542 Mbps
[2026-12-25 00:12:35] Current download rate: 872.470 Mbps
[2026-12-25 00:13:35] Current download rate: 820.278 Mbps
[2026-12-25 00:14:36] Current download rate: 832.747 Mbps
[2026-12-25 00:15:37] Current download rate: 0.000 Mbps
```

- 00:03:30–00:08:33：直连阶段（期间 00:06:55–00:08:17 曾以智能模式运行，未拦截国内源，0 请求）。
- 00:08:31：启动强制模式 `--mode force --targets baishan`，hosts 把 `dl.steam.clngaa.com`、`xz.pphimalayanrt.com`、`st.dl.eccdnx.com` 指到 `127.0.0.1`。
- 00:09:33 起六个连续采样：864.5 / 878.6 / 910.5 / 872.5 / 820.3 / 832.7 Mbps。
- 00:15:37 速率归零，因为 CS2 下载完成；manifest 显示 `BytesToDownload = 60977159024`、`BytesDownloaded = 60977159024`、`StateFlags = 4`（Fully Installed）。
- 重定向器 00:27:42 停止时累计 46,908 次请求，全部 `baishan`，错误 0；停止后 hosts 托管块已移除。

## 重定向器 CLI 输出摘录（强制模式）

```text
目标 CDN: st.dl.bscstorage.net
[00:08:33] 请求 81   (40/s)  分布 baishan=81   HTTP:80 HTTPS:443
[00:08:37] 请求 293  (71/s)  分布 baishan=293  HTTP:80 HTTPS:443
[00:08:41] 请求 698  (115/s) 分布 baishan=698  HTTP:80 HTTPS:443
[00:08:49] 请求 1735 (122/s) 分布 baishan=1735 HTTP:80 HTTPS:443
[00:09:33] 请求 7291 (131/s) 分布 baishan=7291 HTTP:80 HTTPS:443
[00:10:01] 请求 10894 (136/s) 分布 baishan=10894 HTTP:80 HTTPS:443
```

## 连接观察（强制模式运行期间）

```text
Count Name
----- ----
   16 127.0.0.1, 80
    8 198.18.1.71, 80
```

- `127.0.0.1:80` 的 16 条连接属于 Steam → 本地重定向器。
- `198.18.1.71:80` 的 8 条连接属于重定向后 Steam → 目标 CDN 节点。

## 本地压测（Redirector keep-alive，HTTP）

```text
conns= 1: 2000 req in 0.345s -> 5,802 req/s (172.4 us/req avg)
conns=16: 32000 req in 5.385s -> 5,942 req/s (168.3 us/req avg)
conns=64: 64000 req in 13.195s -> 4,850 req/s (206.2 us/req avg)
stats requests 98100 errors 0 by_target {'clngaa': 24525, 'aliyun': 24525, 'baishan': 24525, 'alibaba': 24525}
```

（该压测在修改目标目录之前运行，四个目标均匀轮询；修改后目录为五个免 token 目标。）

## 旧版天花板证据（来自本机此前分析）

- `Werkzeug 3.0.3` 每次响应 `Connection: close`，禁用 HTTP/1.1 keep-alive。
- 旧版每个 chunk 请求经过 Flask 开发服务器 + 单管道 Node.js stdin/stdout 往返。
- 旧版所有 302 固定指向 `cdn_use.txt` 中唯一域名，单源速率可能只有约 90–100 Mbps。
- 2026-12-24 直连日志：`xz.pphimalayanrt.com` 281–342 Mbps、`dl.steam.clngaa.com` 429 Mbps、`st.dl.eccdnx.com` 93 Mbps。

## Token 型 CDN 复测（2026-12-25 01:00 左右）

- 旧路径：`node-steam-user` 5.0.9 的 `getCDNAuthToken`（旧 EMsg `ClientGetCDNAuthToken = 5546`）匿名和真实账号登录均超时。
- 真实账号 refresh token 来自 `%LOCALAPPDATA%\Steam\local.vdf` 的 `ConnectCache`，用当前用户 DPAPI + ASCII 账号名 entropy 解密，只放在内存中。
- 现代统一服务 `ContentServerDirectory.GetCDNAuthToken#1` 返回：

```text
depot 2347770  dl.steam.clngaa.com   token len 48   fetch 206 1 byte (Range 0-0)
depot 2347770  xz.pphimalayanrt.com   token len 75   fetch 206 1 byte
depot 2347770  st.dl.eccdnx.com       token len 74   fetch 206 1 byte
depot 2347770  st.dl.bscstorage.net   token len 0    fetch 206 1 byte (no token needed)
```

- `app_id` 字段使用 553850 / 1245620 / 2347770 均能取到同类 token；token 和 depot 绑定更关键。
- 本地重定向服务集成后，请求 `/depot/2347770/chunk/950b13e9f699f9726bb2575d583690d82c3c077e` 得到：
  - `st.dl.bscstorage.net` 无 token，HTTP 206；
  - `dl.steam.clngaa.com` 带 `?t=...&k=...`，HTTP 206；
  - `xz.pphimalayanrt.com` 带 `?auth_key=...`，HTTP 206。
