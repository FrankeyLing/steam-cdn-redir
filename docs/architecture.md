# 架构说明

## 目标与边界

Steam CDN Redirector 是一个本机 HTTP/HTTPS **重定向控制面**：

- 只返回 `302` 和 `Location`，不缓存、不代理文件块，下载数据始终直连 CDN。
- 单个 GUI 进程 + Qt 事件循环，不启动子进程、不嵌入浏览器、不需要 Node/Python 运行时。
- 平台层仅面向 Windows 10/11，管理员权限用于 hosts、绑定 80/443 和安装 CA。

## 模块

```
src/
  main.cpp                 入口：提权、CLI、QSS、窗口
  core/
    AppPaths               数据/日志/证书/Steam 路径解析
    Logger                 内存环形日志 + app.log 轮转 + UI 信号
    TargetCatalog          8 个 CDN 目标定义与默认值
    HostsFile              hosts 托管块生成、备份、原子写入、恢复
    TargetSelector         平滑加权轮询 + 健康降级
    HealthMonitor          首次 depot 触发、每 30 秒 Range 探测
    RedirectServer         HTTP/HTTPS 监听、请求解析、302 生成、token 拼接
    SteamTokenClient       Steam CM WebSocket 登录、DC 列表、统一服务取 token
    CertificateStore       CryptoAPI RSA/CA/证书生成、加载、安装
    ServiceController      应用服务门面：模式/目标/生命周期/快照
    WindowsAdmin           UAC 提权、管理员检测
  ui/
    MainWindow.ui          四个页面的全部控件与布局（Designer 单一事实源）
    MainWindow.h/.cpp      只绑定控件、连接信号、更新页面
resources/
  resources.qrc            图标、样式表
  styles/app.qss           全部视觉样式（动态属性选择器）
  icons/                   app / chevron-down / check SVG
tests/                     4 个 Qt Test 可执行文件
```

### 依赖方向

`MainWindow → ServiceController → {HostsFile, CertificateStore, RedirectServer, HealthMonitor, SteamTokenClient}`；`RedirectServer` 只依赖 `TargetSelector` 与注入的 token 请求回调，不直接依赖网络登录；`TargetCatalog`/`TargetSelector` 不触碰 Qt Widgets。核心模块可独立测试。

## 请求数据流

1. Steam 解析 `*.steamcontent.com`（或 `*.steamcontent.com` 的 SteamCache 域名，取决于模式）到 `127.0.0.1`。
2. Steam 向本机 80/443 端口发 `GET /depot/<id>/chunk/<hash>` 或 manifest 请求。
3. `RedirectServer` 解析 `Host` 与 path，通过 `depotFromPath` 识别 depot，并发出 `depotObserved` 供健康探测使用。
4. `TargetSelector::select` 按当前已选目标、健康状态与权重选出目标。
5. 若目标需要 token，`RedirectServer` 调用 `SteamTokenClient::getToken`；多个并发请求会合并到同一个 pending 队列，同一 `depot|host` 的 token 在有效期内缓存。
6. 返回 `302 Found`，`Location` 为 `http://<targetHost><原始 path><token 查询串>`；保留 GET/HEAD，其它方法返回 405。
7. 取 token 失败时回退到不需要 token 的目标；全部不可用则回退原始目标，保证请求不会因本机重定向而中断。
8. 客户端关闭时清理连接；keep-alive 连接可连续处理请求，避免旧 Python 实现逐 chunk 串行握手的问题。

HTTPS 路径使用自签名本地 CA 生成的服务器证书，覆盖目标与 SteamCache 所需域名（SAN 18 项）。`RedirectServer` 只负责 TLS 终止与同样的 HTTP 解析逻辑；证书只在本机使用。

## 目标选择与健康

- `TargetCatalog` 是目标列表的唯一来源：key、显示名、主机、鉴权标记、权重、是否国内目标。
- 默认启用：`baishan`、`clngaa`、`aliyun`；阿里云 SteamPipe 默认不勾选。
- `TargetSelector` 以 `TargetHealth` 记录测量结果；如果某目标测得的耗时明显高于同组最佳目标（默认超过 5% 阈值），其有效权重降为 0，其余目标按权重轮询。全部不可用时退回配置权重，避免零选择。
- `HealthMonitor` 在首次观察到 depot 时启动一次探测，之后每 30 秒运行；每个目标发起带 Range 的 HEAD/GET 探测，最多跟随 3 次 302。探测结果通过 `HealthMonitor::healthChanged` 回到 UI/选择器。
- 健康探测使用异步 socket 与超时；不阻塞 GUI 线程上的服务处理。

## Token 流程

仅在用户明确同意并二次选定账号后才执行：

```
用户同意读取 → 列出本机可用 Steam 账号 → 用户选择账号（或选择不使用）
local.vdf ConnectCache[CRC32(account) + "1"]
  → DPAPI 解密 refresh token
  → 明文 WebSocket 连接 Steam CM
  → ClientLogon (CMsgClientLogon)
  → 读取 ClientCMList 的 DC 列表
  → 统一服务 ContentServerDirectory.GetCDNAuthToken#1
  → token 结果只在内存中缓存，拼接为 CDN URL 查询串
```

- CM 连接当前接受未启用 channel 加密的 proto 帧；若未来 Steam 要求 channel 加密，需要在 `SteamTokenClient` 中增加 Crypto handshake（接口已集中在该类）。
- `Multi` 压缩消息通过 Qt 内置 zlib 解压，不依赖外部程序。
- 日志只记录账号名、目标主机、token 长度/可用性，不记录 token 明文或 refresh token。
- 未授权、未选择账号或未登录 Steam 时，程序不读取本机凭据，需要 token 的目标自动跳过，不影响免 token 目标。
- `SteamTokenClient` 不在构造、`status()` 或 `getToken()` 中隐式读取凭据；`discoverAccounts()` 只在用户同意后调用，`useAccount()` 只激活所选账号，`clearAccount()` 立即清空内存中的凭据与 token 缓存。

## hosts 生命周期

- 修改前将干净 hosts 保存到 `<data>/hosts.backup`（仅在首次且当前 hosts 无托管块时）。
- 写入使用临时文件 + `QSaveFile` 风格原子替换，追加/替换托管块：
  `# >>> steam-cdn-redir managed block >>>` … `# <<< steam-cdn-redir managed block <<<`
- 智能模式保留 `国内源直连保留` 的域名不重定向；强制模式全部转入托管块。
- 启用 CA 时额外生成 SteamCache 节点域名（`cacheN-*` 与 `lxy` 等）映射到 127.0.0.1；未安装 CA 时不加入这些域名，避免 TLS 校验失败。
- 停止服务或正常退出时按备份恢复；`恢复 hosts` 按钮可手动清理残留块。

## 性能与轻量化取舍

- **零外部运行时**：C++20 + Qt 6 Core/Network/WebSockets/Widgets/Svg；无 Chromium/QML/Node/Python。
- **不转发数据面**：每个 chunk 只有一次本地 302，数据流量不经过本进程；避免把本机变成带宽瓶颈。
- **事件驱动**：Qt 信号/槽驱动 HTTP/TLS/探测/登录，无每请求线程；线程内操作保持短小，不使用阻塞 DNS（IP 直连目标域名由客户端解析，服务端不做上游数据请求）。
- **连接复用**：HTTP/1.1 keep-alive；解析缓冲按需截断；仅对请求头/单请求 body 做必要拷贝。
- **低频 UI**：窗口每 500 ms 汇总一次快照，刷新计数/速率/健康，不把每个网络事件转成重绘。
- **延迟初始化**：健康探测仅在首次观察到 depot 后开始；token 客户端按需首次请求才登录 CM。
- **样式分离**：所有 QSS 在资源文件中，无运行时 web 渲染；SVG 图标只嵌入少量小资源。

## 数据目录

`%LOCALAPPDATA%\SteamCdnRedirector`（可用 `STEAM_CDN_REDIRECTOR_HOME` 覆盖，测试使用临时目录）：

```
certs/
  ca.crt / ca.key / ca.native
  server.crt / server.key / server.fullchain.crt
logs/app.log
hosts.backup
```

`ca.native` 是 CryptoAPI 导出的 `PRIVATEKEYBLOB` 原始字节，用于重建 `ca.key`；`server.fullchain.crt` 用于 TLS 握手。证书和 token 都不写入日志。
