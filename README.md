# Steam CDN Redirector

一个轻量、可维护、数据面直连的 Steam CDN 重定向工具。当前实现为 **C++20 + Qt 6 Widgets** 原生桌面程序，使用单线程事件循环；不运行 Node、Python、QML 或 Web 前端，也不把下载流量代理经过本机。

程序只做一件事：截获 Steam 发出的 CDN 请求，在 **302** 响应里把它改写为更合适的 CDN 节点，之后 Steam 直接与 CDN 传输数据。

![控制台](docs/images/ui-0.png)

## 特性

- **两种模式**：智能模式仅拦截 `steamcontent.com` / SteamCache 域名，保留已解析的国内 CDN 直连；强制模式把全部 CDN 域名转给本机。
- **多 CDN 目标**：国内/海外 8 个候选源，支持多选、平滑加权轮询和按目标排除失败回退。
- **动态健康探测**：首次看到 depot 时开始探测所选目标，之后每 30 秒用 Range 请求验证；明显慢于最佳节点的目标自动降权。探测会跟随最多 3 次 302，需要 token 的目标先取 token。
- **真实 Steam token（显式授权）**：默认不读取本机 Steam 凭据。只有用户明确同意后才会列出本机可用 Steam 账号，再由用户二次选择使用哪一个账号或选择不使用；选中后才向 Steam CM 通过统一服务 `ContentServerDirectory.GetCDNAuthToken#1` 请求 CDN token。
- **本地 HTTPS 与 CA**：CryptoAPI 生成 RSA 2048 的本地 CA 与服务器证书，支持把 SteamCache HTTPS 请求纳入拦截；证书/密钥只保存在用户数据目录。
- **单文件 Designer 界面**：四个页面全部位于 `src/ui/MainWindow.ui`，窗口代码只查找并驱动 `.ui` 中已有的控件。
- **可验证**：主机文件、目标选择、HTTP/HTTPS 重定向、证书链均有独立 Qt Test 测试。

![CDN 目标](docs/images/ui-1.png)

![运行日志](docs/images/ui-2.png)

![关于](docs/images/ui-3.png)

## 构建

要求 Windows 10/11、MSVC 2022、CMake ≥ 3.21、Qt 6.5+（Core、Widgets、Network、WebSockets、Svg、Test）。请在已加载 MSVC 环境的 “x64 Native Tools Command Prompt for VS 2022” 中执行：

```powershell
cmake -S . -B build -G Ninja `
  -DCMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64 `
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 8
```

GitHub Release 提供两种 Windows 包：

- **便携版** `SteamCdnRedirector-1.0.1-win-x64-portable.zip`：解压即用，不写注册表或快捷方式。
- **安装版** `SteamCdnRedirector-1.0.1-win-x64-setup.exe`：安装到 Program Files，注册开始菜单、可选桌面快捷方式和系统卸载条目。

首次启动会请求管理员权限（写入 hosts / 安装 CA 需要），随后可按需点击“安装本地 CA 证书”。完整构建/打包/开发约定见 [docs/development.md](docs/development.md)。

## 使用

1. 启动程序：首次使用会先询问是否允许读取本机 Steam 凭据；同意后才列出可用账号，并进行第二次确认选择账号或“不使用”。也可以随时点右侧“Steam 凭据授权 / 管理”修改或撤销。
2. 选择“工作模式”和“CDN 目标”。
3. 点击“启动重定向”。服务会先绑定本机 127.0.0.1 的 80/443 端口，再写入 hosts 托管块。
4. 暂停并继续 Steam 下载，或重新打开 Steam，让它重新解析 CDN 域名。
5. 停止服务会恢复 hosts；退出程序同样会尝试恢复。

> 修改模式或目标前请先停止服务。程序会备份首次修改前的 hosts 到用户数据目录；停止服务或正常退出会恢复。若进程被强制结束留下托管块，可重新打开程序后点击“恢复 hosts 文件”。

### 工作模式

| 模式 | 拦截对象 | 适用场景 |
| --- | --- | --- |
| 智能模式 | 仅 Steam CDN 与 SteamCache 域名；国内目标保留直连 | 日常推荐 |
| 强制模式 | 全部 CDN 域名都交给本地重定向 | 需要强制选路/排查时 |

### CDN 目标

| 目标 | 主机 | 鉴权 | 默认权重 | 默认勾选 |
| --- | --- | --- | --- | --- |
| 白山云 | `st.dl.bscstorage.net` | 免 token | 100 | 是 |
| 金山云 / 新流云 | `dl.steam.clngaa.com` | 需 token | 100 | 是 |
| 阿里云 | `xz.pphimalayanrt.com` | 需 token | 100 | 是 |
| 白山云 eccdnx | `st.dl.eccdnx.com` | 需 token | 100 | 否 |
| 阿里云 SteamPipe | `alibaba.cdn.steampipe.steamcontent.com` | 免 token（实测很慢） | 0.5 | 否 |
| Google Cloud CDN | `google2.cdn.steampipe.steamcontent.com` | 免 token | 10 | 否 |
| Akamai Partner | `steampipe-partner.akamaized.net` | 免 token | 5 | 否 |
| Akamai KR | `steampipe-kr.akamaized.net` | 免 token | 5 | 否 |

## 数据与安全

- 数据目录：`%LOCALAPPDATA%\SteamCdnRedirector`（可用 `STEAM_CDN_REDIRECTOR_HOME` 覆盖，测试也用它隔离）。
- 目录内容：`logs/app.log`、`hosts.backup`、`certs/`。
- 默认完全不接触 Steam 凭据。只有经用户明确授权并选定账号后，才从本机 `local.vdf` 的 `ConnectCache` 读取并 DPAPI 解密对应凭据；凭据和 CDN token 只保存在内存，不写日志。授权状态与所选账号名保存在应用设置中，可随时撤销。
- 本地 CA 私钥保存在数据目录的 `certs/ca.key`；CA 证书安装到当前机器的“受信任的根证书颁发机构”。安装 CA 会降低本机对持有该私钥者的证书校验强度，请只在受信任的个人电脑上启用。
- 重定向失败时回退 302 到原目标，不代理数据面；程序没有遥测。

## 命令行

```text
SteamCdnRedirector.exe                        # 正常启动（需要时自动提权）
SteamCdnRedirector.exe --no-elevate           # 不提权启动，便于开发/截图
SteamCdnRedirector.exe --no-consent-prompt    # 不弹出首次凭据授权询问（自动化用）
SteamCdnRedirector.exe --verbose              # 日志同时输出到 stderr
SteamCdnRedirector.exe --diagnose-token       # 用本机 Steam 凭据诊断 token 获取
SteamCdnRedirector.exe --generate-certs       # 在数据目录生成/检查本地证书
SteamCdnRedirector.exe --screenshot out.png [--page 0..3]
SteamCdnRedirector.exe --ui-smoke             # 打开窗口约 1.2 秒后自动退出
```

## 测试

```powershell
$env:PATH = "C:\Qt\6.8.3\msvc2022_64\bin;$env:PATH"
ctest --test-dir build --output-on-failure
```

测试覆盖 hosts 托管块/备份恢复/domain 展开，目标默认值与平滑轮询，HTTP 重定向/回退与本地 CA HTTPS 拦截，以及证书生成/加载/密钥匹配。

## 开发与架构

- [架构说明](docs/architecture.md)：模块边界、请求/探测/token 数据流、性能取舍。
- [开发指南](docs/development.md)：构建测试、命令行、Qt Designer 契约、QSS 动态属性、扩展步骤与提交规范。
