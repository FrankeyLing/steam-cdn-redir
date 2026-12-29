# 开发指南

## 环境

- Windows 10/11（x64）
- Visual Studio 2022 Build Tools（MSVC，`cl`）
- CMake ≥ 3.21 + Ninja
- Qt 6.5+：`Core`、`Widgets`、`Network`、`WebSockets`、`Svg`、`Test`（参考版本 6.8.3）

把 Qt 的 `bin` 加入 `PATH`，或在 CMake 中通过 `CMAKE_PREFIX_PATH` 指向 Qt 安装目录：

```powershell
$env:PATH = "C:\Qt\6.8.3\msvc2022_64\bin;$env:PATH"
cmake -S . -B build -G Ninja `
  -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/msvc2022_64 `
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 8
```

在普通 PowerShell 中，MSVC 环境需要先初始化（`vcvars64.bat`）。也可以使用 “x64 Native Tools Command Prompt for VS 2022” 或 VS/CLion 选择对应 Kit。

## 测试

```powershell
$env:PATH = "C:\Qt\6.8.3\msvc2022_64\bin;$env:PATH"
ctest --test-dir build --output-on-failure
```

也可以单独运行：

```powershell
.\build\test_hosts.exe
.\build\test_target_selector.exe
.\build\test_redirect_server.exe
.\build\test_certificate_store.exe
```

测试均使用临时目录（部分测试不触碰真实 hosts/系统证书库）。`test_redirect_server` 使用本地 CA 启动 HTTPS 监听并验证 302 响应；`test_certificate_store` 验证证书生成与导入/加载。

## 命令行

| 参数 | 说明 |
| --- | --- |
| `--no-elevate` | 跳过 UAC 提权。GUI 需要写 hosts/安装 CA 时仍可能需要管理员权限 |
| `--no-consent-prompt` | 不在启动时弹出首次 Steam 凭据授权询问（自动化/截图用） |
| `--verbose` | 日志同时输出到 stderr（调试时使用） |
| `--diagnose-token` | 用本机 Steam 凭据逐个诊断需要 token 的三个主机，打印 token 长度/前缀，不打印完整 token |
| `--generate-certs` | 在数据目录生成/检查本地 CA 与服务器证书，输出证书目录后退出 |
| `--screenshot <path> [--page 0..3]` | 启动窗口，约 900 ms 后截图并退出（0 控制台 / 1 CDN 目标 / 2 运行日志 / 3 关于） |
| `--ui-smoke` | 打开窗口约 1.2 秒后自动退出，用于 UI 冒烟验证 |

命令行参数在 `QApplication` 构造前用原始 `argc/argv` 判断是否需要提权；新增会改变启动流程的参数时，记得同步 `main.cpp` 中 `noElevate` 判断（否则会弹出 UAC 或参数在提权后失效）。

### Steam 凭据授权契约

- 默认不读取本机 Steam 凭据。首次启动时 `MainWindow` 先询问是否允许读取；同意后才调用 `ServiceController::discoverSteamAccounts()` 列出可用账号，再由 `QInputDialog` 让用户二次选择账号或“不使用 Steam 凭据”。
- 选择结果（授权状态与账号名，不含任何 token）保存在 `QSettings`；右侧“Steam 凭据授权 / 管理”按钮可随时重新选择或撤销授权。
- `SteamTokenClient` 只在显式调用 `discoverAccounts()` 时接触 `local.vdf`；`useAccount()` 激活所选账号，`clearAccount()` 清空内存中的凭据和 token 缓存。
- `--screenshot`、`--ui-smoke`、`--no-consent-prompt` 不会弹授权对话框；`--diagnose-token` 是显式的诊断命令，会主动列出并使用最近一个本地账号。

截图和 smoke 模式可能异步返回（Windows GUI 子系统），脚本中请检查文件生成而不是只看 PowerShell 立即返回。

## Qt Designer 契约

`src/ui/MainWindow.ui` 是界面控件和布局的唯一事实源。`MainWindow.cpp` 不创建控件、不写内联样式、不保存独立 `QWidget*` 新对象；它只完成：

1. `setupUi(this)` 绑定 `.ui`；
2. 用 `ui->...` 引用已有控件，连接信号/槽；
3. 用 `setText`、`setEnabled`、`setChecked`、`setDynamicProperty` 等更新状态；
4. 把服务数据写入 `.ui` 已有的控件（日志框 `appendPlainText`、表格行标签等）。

因此新增界面元素时：

- 直接在 Qt Designer 打开 `src/ui/MainWindow.ui` 编辑，保存即可；构建时 AUTOUIC 会生成 `ui_MainWindow.h`，**不要提交**生成文件（只在 `build/` 下）。
- 需要新的动态样式时，在 Designer 控件属性里添加动态属性（`stdset=0`，如 `role`、`kind`、`variant`、`state`），或在代码里用 `setDynamicProperty` 设置后刷新样式；不得用 `setStyleSheet` 分散写样式。
- 颜色、圆角、间距、按钮变体统一放在 `resources/styles/app.qss`，图标放 `resources/icons/` 并登记到 `resources/resources.qrc`。
- 四页导航对应 `btnNavDashboard`、`btnNavTargets`、`btnNavLog`、`btnNavAbout` 与 `stackedWidget`；切换页面统一走 `MainWindow::showPage(int)`。

### 目标表的固定行

目标页的八行卡片在 `MainWindow.ui` 中已经存在（设计器可见、可调整布局和字体）。每行由三部分组成：

- `chkTarget<Key>` 复选框（用户选择、可多选）
- `lblHealth<Key>` 健康状态标签（`role=health`，运行时设置 `state=ok/bad/idle`）
- 主机名、鉴权徽章等只读标签

`MainWindow::bindTargetRows()` 用固定映射把 `TargetCatalog` 的 key 绑定到这些 `ui->` 指针。**不要用代码动态创建行控件**；扩展步骤：

1. 在 `TargetCatalog.cpp` 增加目标（key、显示名、host、description、weight、needsToken、domestic）。
2. 在 `MainWindow.ui` 复制一行，按命名约定设置控件 objectName，并用 Designer 调整布局。
3. 在 `bindTargetRows()` 增加映射项；检查默认勾选逻辑与 `TargetCatalog::defaultKeys()`/`domesticKeys()`。
4. 若需要新徽章颜色，在 `.ui` 设置 `role=badge`、`kind=...`，在 `app.qss` 增加对应选择器，并同步 `bindTargetRows()` 中的样式状态。
5. 补充 `test_target_selector`/`test_hosts` 中受影响的目标断言，再运行全部测试与一次 `--screenshot`。

### QSS 动态属性

| 属性 | 取值示例 | 所在控件 |
| --- | --- | --- |
| `role` | `nav`、`pageTitle`、`pageSubtitle`、`sectionTitle`、`mutedNote`、`badge`、`health`、`statLabel`、`statValue`、`targetHost`/`monoText`、`targetHeader`、`aboutName`、`aboutBody`、`link` | `.ui` 初始化 |
| `state` | `running`/`stopped`、`ok`/`bad`/`idle` | `MainWindow` 运行时 |
| `kind` | `free`、`token`、`slow` | `.ui` 初始化（鉴权徽章） |
| `variant` | `start`、`stop` | `btnToggleService` 运行时 |

当前 `app.qss` 的卡片/统计卡背景规则使用 objectName（`QFrame#modeCard` 等），因为 Qt 6.8 的 `QFrame` 上只按动态 `role` 选择背景在部分场景未生效；新增卡片请优先沿用 objectName 规则或先验证后修改。动态属性变化后需要重新 polish 才会立即触发 QSS 选择器，`MainWindow` 中的 `setDynamicProperty` 已包含重新 polish 逻辑。

## 资源与日志

- 资源：`resources/resources.qrc` 内嵌 `styles/app.qss`、`icons/app.svg`、`icons/chevron-down.svg`、`icons/check.svg`。修改 qrc 后重新构建以重新生成 rcc 数据。
- 数据目录：`%LOCALAPPDATA%\SteamCdnRedirector`；测试或截图可用环境变量 `STEAM_CDN_REDIRECTOR_HOME` 指向临时目录。
- 日志：`logs/app.log`，超过 2 MB 轮转为 `app.log.1`；UI 日志页保留最近 1000 条，`--verbose` 同时输出 stderr。
- 日志不得输出 token、refresh token、证书私钥或解密后的凭据；未获用户同意时不得读取或解密 Steam 凭据。

## 性能与代码约束

- 不引入 QML/WebEngine/Chromium/Node/Python 运行时或需要常驻子进程的依赖；保持原生 C++/Qt Widgets。
- 数据面不代理：`RedirectServer` 只做解析与 302；不要为了“加速”把 Chunk 下载经由本进程。
- 网络与文件操作使用异步 Qt API；不要在 GUI 线程里 `waitFor*`/sleep 等待网络。`ipconfig /flushdns` 是启动/停止时的一次性短进程。
- 每个请求只做必要的拷贝与解析；避免逐请求创建新线程或长期未释放的 socket。
- 面向 UI 的统计以 500 ms 定时聚合；新增页面刷新也遵守低频刷新。
- 证书私钥由 CryptoAPI 生成并仅在本地使用；不要在代码中硬编码密钥或上传任何遥测。

## 打包运行

发布包有两种，均在 GitHub Release 提供：

- **便携版** `SteamCdnRedirector-<version>-win-x64-portable.zip`：解压即用，不写注册表、不创建快捷方式。
- **安装版** `SteamCdnRedirector-<version>-win-x64-setup.exe`：基于 NSIS，默认安装到 `%ProgramFiles%\SteamCdnRedirector`，注册开始菜单项、可选的桌面快捷方式以及“设置 → 应用 → 安装的应用”卸载条目；卸载时只删除安装目录与快捷方式，保留 `%LOCALAPPDATA%\SteamCdnRedirector` 中的用户数据。

一键生成两个包（在已加载 MSVC 环境的 “x64 Native Tools Command Prompt for VS 2022” 中执行，需安装 NSIS 3.x）：

```powershell
powershell -ExecutionPolicy Bypass -File .\packaging\windows\build-release.ps1 -Version 1.0.1
```

脚本先复制 Release 可执行文件，调用 `windeployqt --release --compiler-runtime --no-translations` 部署 Qt 运行库和插件，生成便携版 zip，再调用 `packaging\windows\SteamCdnRedirector.nsi` 生成安装版 EXE。图标见 `packaging\windows\app.ico`。部署目录中不要把 `certs/`、`hosts.backup`、`logs/` 一并当应用文件分发；运行时数据在用户数据目录。

调试 token 路径：

```powershell
.\build\SteamCdnRedirector.exe --diagnose-token --no-elevate --verbose
```

需要本机已登录 Steam 且 `local.vdf` 中存在 `ConnectCache` 条目。当前统一服务返回的 token 会显示长度和前缀（`?t=`、`?auth_key=`、`?exp`），不会打印完整 token。

## Git 提交规范

使用 Conventional Commits，一个提交只包含一个逻辑变化：

```text
feat(core): add Steam token client for CDN auth
fix(redirect): fall back to tokenless target when token is unavailable
feat(ui): bind Designer target rows to catalog
test: cover local CA HTTPS interception
docs: document Designer contract and build flow
build: link Qt WebSockets and Windows crypto libraries
```

- 类型：`feat`、`fix`、`refactor`、`perf`、`test`、`docs`、`build`、`chore`。
- 破坏性变更在类型后加 `!` 并在正文说明 `BREAKING CHANGE:`。
- 提交前运行 `ctest` 并检查 `git status` 不包含 `build/`、用户证书、日志等生成文件。
- 文档、`.ui` 交互与代码行为保持同一提交或相邻提交，避免文档与实现漂移。

## 已知限制

- 当前目标是 Windows；hosts/证书/提权路径依赖 Win32 API，非 Windows 平台即使能部分编译也不会注册系统 hosts/证书。
- 修改模式/目标需要先停止服务；运行中切换被 UI 和 `ServiceController` 双重拒绝。
- CM 登录目前依赖 Steam 允许明文 proto 帧；若 Valve 强制 channel 加密，需要扩展 `SteamTokenClient`。
- 健康探测是按 depot 的轻量 Range 探测，不等价于 Steam 实际大文件吞吐；极端网络环境下仍以实测为准。
- 本工作树未重新执行 Steam 客户端大规模真实下载；`--diagnose-token` 与本地 HTTP/HTTPS 测试分别覆盖 token 和重定向路径。正式使用前建议在一台已登录 Steam 的机器上做一次游戏下载验证。
