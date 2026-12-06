<div align="center">

<img src="docs/images/og-cover.jpg" alt="MacDock v3.2 旗舰封面" width="100%" />

# MacDock v3.2 — Windows 原生 iOS 26 液态玻璃 macOS 桌面套件

**纯原生 C++20 · Direct3D 11 · Direct2D 1.1 · Windows.UI.Composition · 零 Electron · 仅 1.48 MB · 静止 0% CPU**

[![Release](https://img.shields.io/badge/Version-v3.2.0-0A84FF?style=for-the-badge)](https://github.com/wanghcongcong-lulu/MacDock/releases/latest)
[![Stars](https://img.shields.io/github/stars/wanghcongcong-lulu/MacDock?style=for-the-badge&color=FF9F0A)](https://github.com/wanghcongcong-lulu/MacDock/stargazers)
[![Platform](https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-5E5CE6?style=for-the-badge)](https://macdock-win.pages.dev)
[![Binary Size](https://img.shields.io/badge/Core-1.48%20MB-30D158?style=for-the-badge)](#原生架构与性能优势)
[![CPU](https://img.shields.io/badge/Idle%20CPU-0.0%25-30D158?style=for-the-badge)](#原生架构与性能优势)
[![License](https://img.shields.io/badge/License-MIT-BF5AF2?style=for-the-badge)](LICENSE)

[🌐 官方主页与在线体验](https://macdock-win.pages.dev) · [⬇️ GitHub Releases 下载](https://github.com/wanghcongcong-lulu/MacDock/releases/latest) · [🎬 观看 60fps 宣传片](https://macdock-win.pages.dev/#promo-video) · [English README](README_EN.md)

> 独立开发与版权署名：**爱运动的Cc**

</div>

> ⚠️ **非官方修复分支（Unofficial patch fork）**
> 本仓库 fork 自 [wanghcongcong-lulu/MacDock](https://github.com/wanghcongcong-lulu/MacDock) v3.2.0，原作者 **爱运动的Cc**，采用 MIT 许可证。
> 本分支仅包含以下 bug 修复：设置图标悬空、点击 Dock 应用卡死、Windows 10 托盘应用不显示。
> 修改详情见 [修复说明.md](修复说明.md) 与 [NOTICE.md](NOTICE.md)。与原作者无隶属关系，不对原项目作任何商业背书。


---

## ✨ 为什么选择 MacDock？

市面上的桌面美化软件动辄上百 MB，套壳浏览器吃内存、玩游戏掉帧，甚至修改系统底层文件引发兼容问题。

**MacDock v3.2** 全链路采用 **原生 C++20 + Win32 + Direct3D 11 + Direct2D 1.1 + Windows.UI.Composition** 与静态 CRT (`/MT`) 编译，**零外部 DLL 依赖、核心单文件仅 ~1.5 MB、静止时 0.0% CPU 占用**，原生适配 **60Hz / 120Hz / 144Hz / 240Hz** 高刷新率屏幕，且支持随时一键无损退出还原。

---

## 🖼️ 旗舰特性一览（v3.2.0）

| iOS 26 液态玻璃主桌面 & 鱼眼程序坞 | 原色全量后台托盘 & 贴顶直出控制中心 |
| :---: | :---: |
| ![主桌面与程序坞](docs/images/hero-desktop.jpg) | ![原色后台托盘与控制中心](docs/images/control-center-tray.jpg) |

| 双形态灵动岛（胶囊/刘海屏）& 右上角通知接管 | 无边框 3D 台前调度 & 丝滑 Genie 神奇漏斗 |
| :---: | :---: |
| ![双形态灵动岛与通知](docs/images/dynamic-island-notif.jpg) | ![3D台前调度](docs/images/stage-manager-3d.jpg) |

| 「咻」一下 VSync 神奇漏斗最小化 | Dock 右侧拖拽编辑 & 8 款交互桌面小组件 |
| :---: | :---: |
| ![神奇漏斗特效](docs/images/genie-minimize.jpg) | ![桌面组件与右侧可编辑Dock](docs/images/widgets-dock-edit.jpg) |

---

## 🚀 v3.2.0 十大核心亮点

1. **iOS 26 液态玻璃（Liquid Glass）视觉体系**：多层实时模糊折射、边缘高光轮廓与物理阻尼交互反馈，覆盖程序坞、顶部菜单栏、控制中心、通知卡片与桌面组件。
2. **全量原色后台托盘 + 一键收缩与自由固定**：即使隐藏 Windows 原生任务栏，仍能完整枚举并按软件原本色彩高清展示常驻后台图标，支持通过收缩箭头折叠多余图标、右键自由固定常用后台应用到顶栏。
3. **双形态灵动岛（胶囊 / MacBook 刘海屏）+ 右上角通知接管**：支持 iPhone 灵动胶囊与 MacBook 贴顶刘海屏自由切换，内置实时彩色声波频谱与悬停音乐控台；底层自动拦截 Win11 原生右下角弹窗，统一改为从右上角 Dock/菜单栏区域优雅弹出。
4. **控制中心与菜单栏弹窗正下方弹出**：点击顶部栏控制中心、Wi-Fi、蓝牙、电池或托盘按钮时，液态玻璃面板直接在对应按钮正下方贴顶展开；电池图标内嵌剩余电量数字，可查看实时功率与预计充满时间。
5. **1:1 无边框 3D 透视台前调度（Stage Manager）**：左侧壁纸悬浮 3D 侧倾实时窗口预览与左下角应用徽标，点击即可丝滑切换主舞台，并支持替代原生 `Alt + Tab`。
6. **原生 VSync 高帧率「咻」一下神奇最小化（Genie Effect）**：重构渲染管线消除掉帧卡顿，窗口最小化瞬间化作柔滑漏斗曲线丝滑吸入目标 Dock 图标。
7. **Dock 全面可编辑（含右侧功能区自由拖拽重排）**：不仅支持应用拖拽排序、烟雾移除与 5 套外观皮肤（冰晶玻璃 / 黑曜石 / 凝霜白 / 赛博极光 / 无底托悬浮），v3.2 还支持对右侧下载/托盘/电源等功能区模块自由编辑与拖动移动，并内置全套 1:1 macOS 原生超椭圆图标美化。
8. **网易云音乐双引擎实时同步歌词**：直连国内高速网易云音乐时间轴歌词引擎 + 全球 LRCLIB 双保险匹配；点击 Dock 音乐胶囊可直接唤起网易云音乐或自定义播放器。
9. **8 款可交互桌面小组件**：仿真指针时钟、实时城市天气、翻页月历、CPU/内存系统监控、**桌面直接点击中文打字的快捷便签**、电池健康、旋转黑胶同步歌词、专注番茄钟。
10. **丝滑 GPU 缓存启动台 + Spotlight 聚焦搜索 + 全局窗口红黄绿**：支持中英文及拼音首字母秒搜、右键直接打开文件位置或一键卸载软件；按 `Alt + Q` 呼出 Spotlight 搜索与实时四则计算器；可选开启全局窗口左上角红/黄/绿三色按钮（退出 100% 无损还原）。

---

## 📦 下载安装（Windows 10 1903+ / Windows 11 x64）

| 版本 | 文件名 | 大小 | 说明 |
|---|---|---|---|
| **推荐安装版** | `MacDock-Setup-3.2.0-x64.exe` | **1.85 MB** | 原生安装向导，自动升级旧版并保留配置，支持控制面板一键卸载 |
| **绿色便携版** | `MacDock-v3.2.0-win64-portable.zip` | **738 KB** | 单文件免安装，解压双击即用 |

- 🌐 **官网高速直链下载**：[https://macdock-win.pages.dev/#download](https://macdock-win.pages.dev/#download)
- 🔐 **SHA-256 校验值**：
  - `MacDock-Setup-3.2.0-x64.exe`: `C94EC7717A6328B5D7D6948F4E0947DC6EA8EBCEAB23D3F129A510849991D4C4`
  - `MacDock-v3.2.0-win64-portable.zip`: `DB4507D271ECD6A6D3FF2B9236644896DEDB1D2FCA595E7ACF1072BF0FC60BD0`

---

## ⌨️ 默认效率快捷键（可在偏好设置中自由修改）

| 快捷键 | 功能 |
|---|---|
| `Alt + Space` | 打开丝滑启动台（中英文/拼音首字母搜索、右键定位/卸载） |
| `Alt + Q` | 打开 Spotlight 聚焦搜索与实时数学计算器 |
| `Ctrl + Alt + ↑` | 打开调度中心（Mission Control） |
| `Ctrl + Alt + S` | 开关 3D 台前调度（Stage Manager） |
| `Ctrl + Alt + C` | 打开 iOS 26 液态玻璃控制中心 |
| `Ctrl + Alt + N` | 打开右上角通知中心 |
| `Ctrl + Alt + T` | 临时显示 / 隐藏 Windows 原生任务栏 |

---

## ⚡ 原生架构与性能优势

![原生 C++20 性能指标](docs/images/native-cpp-specs.jpg)

- **技术栈**：C++20 · Win32 API · Direct3D 11 · Direct2D 1.1 · DirectWrite · Windows.UI.Composition · Static CRT (`/MT`)
- **目录结构**：
  - `src/core/`：配置持久化、弹簧物理引擎、热键、媒体与双引擎歌词核心
  - `src/ui/`：Dock、顶部菜单栏、iOS 26 液态玻璃控制中心、双形态灵动岛、3D 台前调度、Genie 漏斗、8 款桌面小组件、启动台与 Spotlight
  - `src/shell/`：Windows 任务栏控制、全量托盘图标枚举、通知拦截、开机自启与无损还原
  - `installer/`：原生 Win32 静默/向导单文件安装程序
  - `website/`：官方主页与在线交互演示舞台源码

---

## 🛠️ 从源码编译

### 环境要求
- Windows 10 / 11 (x64)
- Visual Studio 2022（或 Visual Studio 2022 Build Tools，含「使用 C++ 的桌面开发」与 Windows 10/11 SDK）
- CMake 3.24+ & Ninja

### 一键编译与打包
```powershell
# 清理并编译 Release 版本（生成 dist\MacDock.exe）
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Clean

# 打包正式安装包与便携压缩包（位于 dist\ 目录）
powershell -ExecutionPolicy Bypass -File .\package_release.ps1 -Version 3.2.0 -Clean
```

---

## 📄 开源协议与致谢

本项目基于 [MIT License](LICENSE) 开源发布。  
如果 **MacDock** 让你的 Windows 桌面更加赏心悦目，欢迎点亮右上角的 **⭐ Star** 并分享给更多朋友！

> 开发者与版权署名：**爱运动的Cc** · 官方网站：[https://macdock-win.pages.dev](https://macdock-win.pages.dev)
