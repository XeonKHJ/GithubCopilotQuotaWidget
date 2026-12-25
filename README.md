# Copilot Quota · Windows 11 小组件

开发与维护：[贡献指南](CONTRIBUTING.md) · [架构](docs/architecture.md) · [Agent 指南](AGENTS.md)

在 **Win+W** 的小组件面板里查看 GitHub Copilot 额度，布局对应 GitHub AI usage 页面：

- **Included credits**（所有尺寸）：大号已用数字 + “/ 总额 AI credits”、细进度条、重置日期。
- **Additional usage**（中号、大号）：本月超额花费 / 预算（如 “$0 / $10 budget”）、进度条和 Enabled/Disabled 状态。花费优先取账单接口的 `netAmount`，否则用 overage credits × $0.01；预算来自账号额度里的 overage 额度（credits × $0.01），修改请上 GitHub 网页。
- **Model usage**（仅大号）：本月全部模型按 credits 排序，每页 4 个，显示 credits、金额和比例条，用 **‹ Prev / Next ›** 翻页（面板不支持卡片内滚动）；未连接时可点 **Connect**。

底部居中显示上次刷新时间、**Refresh** 链接和 **GitHub token usage** 链接。整个应用只有这张卡片：没有独立窗口，也不出现在开始菜单。`CopilotQuota.exe` 只作为 Windows 要求的后台小组件提供程序，由面板按需启动。卡片由 Windows 小组件面板以 Adaptive Card 原生渲染，不嵌入网页；面板不支持提供程序注入自定义 WinUI 控件，进度条由原生 Adaptive Card 列实现。

## 安装

需要 Windows 11 x64（22H2 或更新版本）、最新版 Windows Web Experience Pack、**Windows App Runtime 2.7.2** 或更新的 2.x 版本，以及一个 GitHub 账号授权（固定卡片后点 **Connect GitHub**，见下文）。不需要 Copilot CLI；小组件不读取浏览器 Cookie、不需要另配 PAT，也不发起模型会话。如果机器尚未安装运行时，可从 [Windows App SDK 下载页](https://learn.microsoft.com/windows/apps/windows-app-sdk/downloads) 安装 x64 版。

本地开发安装需要在 Windows 设置中启用开发人员模式，并安装 Visual Studio 或 Build Tools 的“使用 C++ 的桌面开发”工作负载（含 Windows 11 SDK）。在项目目录运行：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test -Register
```

按 **Win+W → 添加小组件 → Copilot Quota**。如果看不到小组件面板，请检查 **设置 → 个性化 → 任务栏 → 小组件**。若 Windows 支持该面板但快捷键未打开，也可以试 `Start-Process 'ms-widgetboard:'`。本地注册后请保留 `out\package-<版本>`；构建也会生成 `out\CopilotQuota.msix`，分发时需用与清单发布者一致且受信任的证书签名。卸载：`Get-AppxPackage CopilotQuotaWidget | Remove-AppxPackage`。

## 数据与刷新

原生 C++/WinRT COM 提供程序向 Windows 交付 Adaptive Card，由系统面板渲染；没有自带的 WebView、Electron、.NET 运行时或常驻轮询。所有数据都用下面的 GitHub 授权读取。打开面板或点击 **Refresh** 时（最多每 60 秒一次），提供程序请求 `api.github.com/copilot_internal/user` 读取已用、总额、重置时间和超额预算。这是 GitHub Copilot 客户端使用的**未公开接口**，可能随时变化；它失败时卡片改用官方账单报表估算：只显示本月已用 credits（标注 “Total allowance unavailable”），不显示总额和预算。提供程序会在系统释放它后退出。更新失败时，同一提供程序进程内已有且未过期的读数会标为缓存；读不到额度时不会当作零。较老的固定请求套餐会显示请求数而非 AI credits。已连接账单时，提供程序最多每 5 分钟（或手动刷新时）请求一次本月账单报表。

## 连接 GitHub 与按模型查看

在卡片上点击 **Connect GitHub**（任意尺寸）：卡片里会显示授权码（已复制到剪贴板），浏览器同时打开 GitHub 设备授权页，粘贴并点 **Authorize** 即可；也可点卡片里的 **Open GitHub sign-in** 或 **Cancel**。授权完成后卡片自动刷新。授权使用本项目的 GitHub App（Client ID `Iv23liMP4cA89oXogYqq`），只申请 **Plan: Read-only** 权限，用于读取 Copilot 额度和[个人 AI credit 账单报表](https://docs.github.com/en/rest/billing/usage#get-billing-ai-credit-usage-report-for-a-user)。令牌约 8 小时过期，会自动用刷新令牌续期，保存在 Windows 凭据管理器（`CopilotQuotaWidget.GitHubBilling`）中。要登出，在卡片右上角 **⋯ → 自定义小组件** 点 **Sign out**（删除本机保存的令牌），再点 **Done** 返回；该页面也可重新 **Connect GitHub**，并有 **Authorized GitHub Apps** 链接，可在 GitHub 上一并撤销授权。旧版保存的 classic PAT 仍可使用。未连接或授权过期时，卡片显示 “Not connected” / “Sign-in expired” 和连接入口，不会显示为零。

Model usage 列出 GitHub 为该个人账单返回的本月（UTC）所有模型，按折扣前 credits 排序；翻页只重绘卡片，不重新请求。折扣前用量不等于计划额度扣减，且账单数据可能延迟；组织代付的模型明细不会出现在个人报表里。

`.\build.ps1 -Test` 运行额度解析、账单回退和卡片数据测试；`.\build.ps1 -Live` 额外用已保存的 GitHub 授权读取真实额度，只打印成功状态、耗时和诊断进程的峰值内存，不输出账号或余额。

注册后、固定卡片前，可运行 `.\out\QuotaTests.exe --registration` 检查 Windows 是否发现了小组件扩展，并测量 COM 提供程序的内存和退出行为。`.\out\QuotaTests.exe --platform` 通过 Windows 启动已安装的应用，验证 `IWidgetProvider`、Widgets API 和已注册应用的真实额度读取。

实际界面需在解锁的 Windows 桌面上验证：在 **Win+W → 添加小组件** 确认图标和预览，固定后切换小号、中号和大号，确认内容没有被裁切。点击 **Refresh** 检查更新时间；点击底部的 **GitHub token usage** 应打开 GitHub AI usage 明细页。
