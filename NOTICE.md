# 版权与修改声明 / Notice

## 原始项目 / Original project

- 名称：MacDock v3.2.0
- 作者：**爱运动的Cc**
- 仓库：https://github.com/wanghcongcong-lulu/MacDock
- 许可证：MIT（见 [LICENSE](LICENSE)）
- 版权声明：Copyright (c) 2026 爱运动的Cc

## 本仓库 / This repository

本仓库是上述项目的**非官方修复分支**（unofficial patch fork），与原作者无隶属关系，
不代表原作者对修改内容作任何背书。

- 修改日期：2026-12-06
- 修改内容：
  1. 修复 Dock 拖拽释放事件丢失时图标停留在拖拽层造成的“设置图标悬空”。
  2. 修复点击 Dock 应用时在 UI 线程同步执行 ShellExecuteEx / UWP 激活 / AttachThreadInput
     导致的桌面卡死；UWP 应用优先走 IApplicationActivationManager。
  3. 增加 Windows 10 `TrayNotify\IconStreams`（ROT13）回退，修复 Win10 下托盘应用不显示。
- 详细说明：[修复说明.md](修复说明.md)
- 本文档未改动原始 MIT 许可证与版权声明。本分支的修改部分同样按 MIT 许可证发布。

## MIT License

完整许可证文本见 [LICENSE](LICENSE)。按 MIT 许可证要求，在任何再分发中必须保留
上述版权声明与许可声明。
