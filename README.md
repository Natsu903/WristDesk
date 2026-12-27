<p align="center">
  <img src="assets/icons/app_icon.png" width="96" height="96" alt="WristDesk icon" />
</p>

<h1 align="center">WristDesk</h1>

<p align="center">
  原生 Windows x64 的 SteamVR 桌面、VRChat OSC 聊天框与离线简体中文拼音键盘覆盖层工具
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Version-v1.4.0-0A84FF?style=flat-square" alt="v1.4.0" />
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-0A84FF?style=flat-square" alt="Windows x64" />
  <img src="https://img.shields.io/badge/Runtime-SteamVR%20%2F%20OpenVR-1C1C1E?style=flat-square" alt="SteamVR" />
  <img src="https://img.shields.io/badge/C%2B%2B-20%20%7C%20Direct3D%2011-0A84FF?style=flat-square" alt="C++20" />
  <img src="https://img.shields.io/badge/IME-librime%20Offline%20Pinyin-34C759?style=flat-square" alt="Offline Pinyin" />
  <img src="https://img.shields.io/badge/i18n-%E7%AE%80%20%2F%20%E7%B9%81%20%2F%20EN-5856D6?style=flat-square" alt="Trilingual" />
  <img src="https://img.shields.io/badge/License-PolyForm%20Noncommercial%201.0.0-orange?style=flat-square" alt="License" />
</p>

---

## 为什么做这个项目

之前一直在 VR（SteamVR / VRChat）里用 **XSOverlay** 看电脑屏幕和打字，但最近几次更新用起来实在很难受。既然核心需求其实很纯粹——**在 VR 里顺手看电脑屏幕、点操作、打中文发聊天框**——我干脆借助 AI 从头用原生 C++20 重写了一份自己的桌面覆盖层，这就是 **WristDesk**。

它没有臃肿的后台服务，不需要管理员权限，也不需要安装额外驱动；开箱只做好「腕表唤出、看桌面、操作电脑、离线打中文、OSC 直发 VRChat 聊天框」这几件日常高频的事，并尽量贴合在 VRChat 等场景里的操作直觉。

---

## 能做到的事（v1.4.0）

- **离线语音转文字 + 苹果灵动岛风格微浮窗**
  - 键盘第 4 行空格右侧新增 `🎤` 麦克风按钮，点击后从该按钮处以弹簧动效展开深黑磨砂**灵动岛胶囊**（不遮挡按键、微前凸 3D 景深、随键盘刚性跟随）。
  - 支持 **7 柱实时声波律动 / 暂停继续**、**WASAPI 麦克风下拉列表热切换**（自动记住选择）、**带长按连发的 `⌫ 退格` 键**，同时适配桌面焦点与 VRChat OSC 草稿模式。
  - 内置 `sherpa-onnx` v2.0.4 + 阿里原版 `SenseVoice-Small INT8` + `Silero VAD`（中英混输 + 自动标点/ITN）；**严格懒加载**（未开语音时 0 额外占用），关闭灵动岛 45 秒空闲或收起键盘后**自动卸载模型归还约 274MB 内存**。
- **键盘 `Ctrl` 键与拼音 `Enter` 上屏英文**
  - 键盘左下角新增两态单次生效 **`Ctrl` 键**（点一次高亮，按任意组合键后自动取消；中文模式下自动绕过拼音发送 `Ctrl+C/V/A/Z/X/S` 等快捷键；VRC 模式下 `Ctrl+Backspace` 清空草稿）。
  - 拼音组词状态下按 **`Enter`** 直接上屏对应原始英文字母（不发换行），按 **`Space`** 仍选第一候选词。

- **悬浮窗快捷框选复制与粘贴**
  - 仅在空间悬浮窗（非腕上预览）且手柄焦点位于桌面内容区时生效，触控与鼠标模式均可使用：
  - **按住右手柄 A 键 + 扳机拖动**直接框选文字，松开扳机自动复制（`Ctrl+C`）并弹出绿色「已复制到剪贴板」气泡。
  - **点按右手柄 B 键**粘贴（`Ctrl+V`）并弹出绿色「已粘贴」气泡（鼠标模式右键继续使用顶部「一次右键」按钮）。
  - **每次重启软件后首次打开悬浮窗**弹出简短操作提示气泡，约 `4.5s` 后自动消失。

- **三语界面切换**
  - 支持**简体中文 / 繁體中文 / English**，可在「设置 → 系统」实时切换并自动保存；安装向导同样支持简/繁/英三语。
- **VRChat OSC 聊天框一键直发（零冲突）**
  - 键盘第 4 行一键切换「输到桌面 / VRC聊天」，无需先点电脑输入框即可用离线 Rime 拼音输入中文直发 VRChat 聊天框（含 144 字草稿编辑栏、光标移动、清空/发送/清空框、typing 状态同步与限流保稿）。
  - 底层采用**只发不收未绑定临时 UDP 套接字 + 被动只读 DNS-SD**（绝不占用 `9000` / `9001` / `5353`，不启 OSCQuery 服务、不接触 `VRChat.exe` 进程），与 VRCFaceTracking / VRCOSC 等软件完全零冲突。
  - 支持在 `%LOCALAPPDATA%\WristDesk\settings.json` 中自定义 `vrcOscHost` / `vrcOscPort`。
- **OVR Advanced Settings（OVRAS）兼容**
  - 采用会话级临时清单声明身份、清空 `/actions/base` 默认键位并精细拆分 `/actions/panel`、`/actions/scroll`、`/actions/panel_aux`，避免与 OVRAS 社区空间拖拽绑定冲突。
- **抬腕即用（腕表 + 腕上预览）**
  - 默认挂载在左手腕表上，抬腕面向眼睛即可操作；支持一键**换手**（左/右手分别记忆佩戴偏移）。
  - 支持**腕上预览**，把电脑画面缩小挂在手臂附近边玩边看；默认仅查看防误点，需要时可在设置中开启「腕上预览可操作」，也可随时点击「拉出」展开为空间大屏。
  - **腕表与腕上预览均支持手臂自由拖动**：在手腕/前臂 `0.45 m` 范围内用握持键（Grip）6DoF 自由拖动与缩放，松手即就地吸附跟随并自动保存位置（已修复腕上预览爆大屏问题）；拖出范围也可悬浮摆放，拖回范围内自动吸附。
- **低延迟桌面采集与自定义画质**
  - 基于 Windows Graphics Capture（WGC）+ Direct3D 11 合成渲染。
  - 支持多显示器切换（自动锁定会话显示器，防止拓扑变化误切屏）。
  - 在设置页直接调节**目标帧率**（`15 / 24 / 30 / 45 / 60 / 72 / 90 FPS`）与**分辨率上限**（`720p / 900p / 1080p / 2K / 4K`），实时生效。
- **顺手的 VR 交互与防透传**
  - **握持键（Grip）全窗抓取**：射线落在窗口任意位置按下腰部握持键即可拖动，悬停与抓取时有柔和蓝色边缘微光提示；扳机键只负责点击/操作，不再误拖。
  - **正面法线推拉**：抓取窗口时上下拨动摇杆，沿屏幕正面垂直法线方向直进直出推拉（消除手柄倾斜导致的斜飘），左右拨动缩放大小。
  - **VRChat 透传屏蔽**：指针悬停或操作 WristDesk 窗口时，通过 OpenVR Overlay 全局优先级与释放尾缓冲拦截对应手柄的扳机/握持/摇杆操作，避免误触发 VRChat 场景点击或转向；未指向窗口的另一只手仍保持自由活动。
  - **末次操控手双光标仲裁**：双手同时指向窗口时，自动显示最近一次操控的手柄光标。
  - **触控 / 鼠标双模式**：支持触控与鼠标切换、**一次右键**、以及在触控模式下用**右摇杆上下平滑滚轮**。
- **离线简体中文拼音键盘**
  - 内置 `librime 1.18.0` + `rime-pinyin-simp` 词库，完全离线输入中文（无词库时自动降级为纯英文模式）。
  - 支持选词、翻页、长按退格连发、中英切换、按原文输入、以及密码框自动暂停输入保护。
- **简洁现代的深色玻璃 UI**
  - 连续圆角（Squircle）拟态玻璃面板、25 个 Lucide 矢量图标（新增 `message-square`、`send`）、DirectWrite 排版（腕表等宽数字时钟）、HLSL SDF 桌面圆角遮罩。
  - 轻量动效（静止状态零重绘），尽量减少对 VR 帧率的影响。
- **系统集成与精简系统页**
  - 集成 SteamVR Dashboard 入口（**WristDesk**）与 Windows 系统托盘菜单。
  - 支持在设置中手动开启/关闭「随 SteamVR 启动」（默认关闭，v1.2.0 已补齐 `"source": "builtin"` 清单标识并在「修复注册 / 开启自启」时自动清理旧路径残留并刷新清单）；精简系统页保持界面清爽。

---

## 系统要求

- **操作系统**：Windows 10 / Windows 11（x64，推荐 Windows 11 以获得更好的 WGC 捕获与触控/字体体验）
- **VR 运行时**：SteamVR（支持通过 Steam Link、Virtual Desktop、Quest Link 等接入 SteamVR）
- **默认手柄绑定**：已内置 `pico_controller`、`oculus_touch`、`knuckles` 默认绑定，其他手柄也可在 SteamVR 绑定界面自行映射

---

## 安装与升级方法

### 方式一：安装包安装（推荐，提供双版本）

1. 前往 GitHub [Releases](../../releases) 页面按需选择下载：
   - **`WristDesk-1.4.0-Setup.exe`（轻量在线版）**：不含 ~226MB 离线语音模型，下载体积小巧；首次点击键盘 `🎤` 按钮时可在灵动岛内一键自动联网下载模型并热加载。
   - **`WristDesk-1.4.0-Full-Setup.exe`（离线全量版）**：完整预置 `vc_redist.x64.exe`、`sherpa-onnx` 与阿里原版 `SenseVoice-Small INT8` 离线语音模型，安装后 100% 离线开箱即用。
2. 双击运行安装向导，选择语言（简体中文 / 繁體中文 / English），按提示选择安装目录（**请使用纯英文路径**，如默认 `C:\Program Files\WristDesk`，避免 SteamVR 自启动遇到非 ASCII 路径问题）。
3. **自动升级清理**：两个安装包均会在安装前自动静默清理旧版本（含不同安装路径与旧版注册表残留），再干净覆盖安装，并完整保留 `%LOCALAPPDATA%\WristDesk\` 中的用户配置。
4. 先启动 **SteamVR**，再从桌面/开始菜单启动 **WristDesk**。

### 方式二：从源码编译

下载 **`WristDesk-1.4.0-source.zip`** 或克隆仓库。源码包已精简保留了 Windows x64 编译所需的最小第三方依赖（`OpenVR`、`librime`、`sherpa-onnx` 运行库与头文件、`nlohmann_json`、`rime-pinyin-simp`），无需额外下载即可直接构建。

**前置工具**：
- Visual Studio 2022 / 2026（勾选「使用 C++ 的桌面开发」，含 MSVC x64 与 Windows SDK）
- CMake ≥ 3.28（Visual Studio 自带即可）
- Ninja
- Python 3（用于在构建期校验并暂存 VR/IME/图标资源）

**编译与测试命令**（在「x64 Native Tools Command Prompt for VS」中执行）：

```powershell
# 配置 Release/Debug 多配置工程
cmake --preset windows-x64

# 编译 Release 版本
cmake --build --preset x64-release

# （可选）运行单元测试与契约测试
ctest --preset x64-unit
ctest --preset x64-contract

# 安装并打包到 out/stage/
cmake --install out/build/windows-x64 --config Release --prefix out/stage
```

编译完成后，直接运行 `out/stage/WristDesk.exe` 即可。

---

## 使用方法

### 快速上手

1. 先启动 **SteamVR**（确保通过串流或头显已正常进入 SteamVR）。
2. 启动 **WristDesk**（普通权限运行，无需管理员）。
3. 启动后默认只加载左手腕表并保持待机，**不会**自动开启桌面采集。
4. 抬起左手腕面向眼睛，腕表亮起：
   - **展开桌面 / 收起桌面**：打开或关闭空间桌面覆盖层。
   - **中文键盘**：弹出或收起离线简体中文拼音键盘（第 4 行可一键切换「输到桌面 / VRC聊天」）。
   - **腕上预览 / 返回腕表**：将桌面紧凑挂载在手臂附近预览（默认仅查看防误点）。
   - **换手**：切换左手/右手佩戴，分别记住各自校准偏移。
   - **召回**：将空间面板召回至当前视线前方。
   - **设置**：打开四页设置面板。
5. 任何时候都可以从 **Windows 系统托盘图标** 或 **SteamVR Dashboard → WristDesk** 进行：
   - 召回腕表与桌面
   - 暂停全部 / 恢复
   - 设置 / 诊断
   - 退出 WristDesk

### 默认手柄按键映射

| 操作 | PICO 手柄 | Oculus / Meta Touch | Valve Index Knuckles |
| --- | --- | --- | --- |
| 指针瞄准 | 左/右手柄食指方向 | 左/右手柄食指方向 | 左/右手柄食指方向 |
| 点击 / 触控确认 | 左/右扳机（Trigger） | 左/右扳机（Trigger） | 左/右扳机（Trigger） |
| 抓取 / 移动窗口（任意位置） | 左/右握持键（Grip） | 左/右握持键（Grip） | 左/右握持键（Grip） |
| 推拉距离 / 缩放（抓取时） | 左/右摇杆 | 左/右摇杆 | 左/右摇杆 |
| 网页/列表滚轮（悬停桌面时） | 右摇杆上下 | 右摇杆上下 | 右摇杆上下 |
| 右键点击 / 取消校准 | 右 `B` | 右 `B` | 右 `B` |
| 取消抓取 / 清空拼音组合 | 左 `X` | 左 `X` | 左 `A` |
| 召回腕表与桌面 | 不再默认占用左 `Y` | 不再默认占用左 `Y` | 不再默认占用左 `B` |

> **说明**：为兼容 OVR Advanced Settings（OVRAS）社区空间拖拽绑定，`/actions/base` 已清空默认键位，不再默认占用左 `Y`（Index `B`）。召回操作可通过**腕表按钮 / 设置面板 / 系统托盘 / SteamVR Dashboard** 完成；如需手柄快捷键，也可在 **SteamVR 设置 → 控制器 → 管理控制器绑定** 中为 `WristDesk` 自行映射。
>
> **提示**：如果你之前运行过旧版本，SteamVR 可能会缓存旧的手柄绑定配置。如遇按键不生效、射线角度不对或握持键无法抓取，请在 **SteamVR 设置 → 控制器 → 管理控制器绑定** 中将 `WristDesk` 重置为默认绑定。

### 设置面板说明

- **佩戴**：切换左/右手佩戴、校准/恢复本手默认偏移（同时重置腕表与腕上预览偏移）、开关「腕表悬浮」、一键召回全部面板。
- **桌面**：切换当前显示器、默认交互模式（触控 / 鼠标）、目标帧率（`15–90 FPS`）、分辨率上限（`720p–4K`）、开关「腕上预览可操作」、恢复桌面默认位置。
- **键盘**：开关简体拼音输入、开关本机个人词频学习、清理学习数据。
- **系统**：实时切换界面语言（简体中文 / 繁體中文 / English）、注册/开启/关闭「随 SteamVR 启动」（路径变动时支持「修复注册」）、退出程序。

---

## 附带诊断工具

安装目录中还包含两个轻量级辅助工具，方便排查问题：

- `WristDeskDiag.exe`：独立 Win32 输入诊断窗口（含 3×3 靶点、滚动列表、可拖动方块、双输入框与事件日志）。
- `WristDeskSpikes.exe`：
  - `WristDeskSpikes.exe --probe`：只读检测显示器、WGC、SteamVR、D3D11/D2D/DWrite 环境状态。
  - `WristDeskSpikes.exe --test-ime`：离线测试 `librime` + 简体拼音词库是否工作正常。
  - `WristDeskSpikes.exe --p0a-card`：在 SteamVR 中显示 5 秒四角校准测试卡后自动销毁。

---

## 隐私与安全

- **默认不自启、不学习词频**：随 SteamVR 启动和个人词频学习默认均为关闭状态。
- **不记录输入隐私**：日志仅记录版本、错误码、资源尺寸与聚合性能指标，不记录按键序列、输入正文、候选词、窗口标题或截图。
- **密码框保护**：检测到系统标准密码输入框（`ES_PASSWORD`）时自动暂停输入。
- **OSC 零冲突且只发不收**：仅使用未绑定临时 UDP 套接字与被动只读 DNS-SD 发送聊天框消息，绝不占用 `9000` / `9001` / `5353` 端口，不启动 OSCQuery 服务，不接触 `VRChat.exe` 进程。
- **普通权限运行**：不请求管理员权限，不安装内核或虚拟输入驱动。
- **配置路径**：`%LOCALAPPDATA%\WristDesk\settings.json`（含 `.bak` 损坏保护备份，可自定义 `vrcOscHost` / `vrcOscPort`）。

---

## 卸载方法

1. 通过 Windows「设置 → 应用 → 已安装的应用」或安装目录下的卸载程序卸载 **WristDesk**（卸载程序会**自动移除 SteamVR 开机自启动与清单注册**，无需手动操作，也不会拉起 SteamVR）。
2. 卸载向导会询问是否一并删除 `%LOCALAPPDATA%\WristDesk\` 中的个人配置与日志。

---

## 目录结构（源码）

```text
app/            # 程序入口与主循环调度
src/
  domain/       # 纯 C++20 核心领域逻辑（姿态、锚定、坐标映射、输入/键盘状态机、OSC 编解码）
  application/  # 接口抽象、配置模型与性能统计
  ui/           # 视觉令牌、布局、三语 i18n、矢量图标路径与轻量动效
  platform/     # OpenVR、D3D11/D2D/DirectWrite、WGC 捕获、librime、OSC 发送、JSON 存储与 Win32 工具
assets/         # VR 动作/绑定清单、IME 词库配置、应用与托盘图标
cmake/          # 资源校验与暂存脚本
packaging/      # 安装脚本（Inno Setup）、简/繁语言包、发行说明与第三方许可
tests/          # 单元测试与契约测试
tools/          # 诊断工具、探针工具与图标构建脚本
third_party/    # 最小化 Windows x64 构建依赖
```

---

## 开源协议

本项目基于 **PolyForm Noncommercial License 1.0.0** 发布，详见 [LICENSE](LICENSE)。

- **允许**：个人学习、研究、测试、日常使用、修改源代码以及**非商业用途**的再分发（需保留本许可声明或链接）。
- **禁止**：未经作者单独授权，不得将本项目用于任何商业用途。

### 第三方开源组件

完整许可文本位于 `packaging/licenses/`（安装后位于安装目录 `licenses/`）：

- [OpenVR](https://github.com/ValveSoftware/openvr)（BSD-3-Clause）
- [librime](https://github.com/rime/librime)（BSD-3-Clause）
- [rime-pinyin-simp](https://github.com/rime/rime-pinyin-simp)（Apache-2.0）
- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx)（Apache-2.0）
- [nlohmann/json](https://github.com/nlohmann/json)（MIT）
- [Lucide Icons](https://lucide.dev/)（ISC）

---

## 致谢与说明

- 本项目为个人使用 AI 辅助重写的非官方工具，与 XSOverlay 及 Valve / SteamVR 无任何关联。
- 当前已在 PICO 串流环境下重点调校；不同头显和手柄的默认绑定可能仍有细节差异，欢迎提交 Issue 反馈使用体验或改进建议！

---

## English Overview & Quick Start

**WristDesk v1.4.0** is a lightweight native Windows x64 SteamVR overlay for viewing/controlling your desktop in VR, typing Chinese offline with `librime`, dictating offline with `sherpa-onnx` SenseVoice, and sending messages directly to the **VRChat OSC chatbox**.

### Key Highlights (v1.4.0)
- **Offline Speech-to-Text + Apple Dynamic Island Popover**: Tap the `🎤` mic key next to Space to spring-morph a dark frosted Dynamic Island capsule anchored to the mic key, featuring a live 7-bar reactive waveform (pause/resume), expandable WASAPI microphone picker (persisted to `settings.json`), hold-to-repeat Backspace, and seamless Desktop & VRChat OSC draft support. Powered by `sherpa-onnx` v2.0.4 + Alibaba `SenseVoice-Small INT8` + `Silero VAD` with strict lazy loading (0 idle overhead) and automatic model unload (~274 MB reclaimed after 45s idle or hiding the keyboard).
- **One-Shot `Ctrl` Key & Raw-English `Enter` in Pinyin**: Two-state one-shot `Ctrl` modifier on row 4 (bypasses Rime in Chinese mode to send `Ctrl+C/V/A/Z/X/S`, arrows, etc.; `Ctrl+Backspace` clears VRC draft). Pressing `Enter` while composing pinyin now commits the raw English/ASCII letters directly without a newline (`Space` still selects the 1st candidate).
- **Two Installer Editions**: **`WristDesk-1.4.0-Setup.exe`** (lightweight; downloads the ~155 MB offline model on demand inside the Dynamic Island) and **`WristDesk-1.4.0-Full-Setup.exe`** (all-in-one offline installer with SenseVoice INT8 pre-bundled).
- **Floating-Window Text Select Copy & Paste**: Active only on the floating desktop window (not wrist preview) when controller focus is over desktop content (both Touch and Mouse modes). Hold **Right A + Trigger drag** to select text and auto-copy on release (`Ctrl+C`), or tap **Right B** to paste (`Ctrl+V`). A brief hint bubble pops up on the first floating-window open after each restart and auto-dismisses after ~4.5s.
- **Trilingual UI & Installer**: Switch between **简体中文 / 繁體中文 / English** live under **Settings → System** (saved automatically). The Inno Setup installer also supports all three languages.
- **Zero-Conflict VRChat OSC Chatbox**: Toggle **Desktop / VRC Chat** right from row 4 of the VR keyboard. Compose up to 144 characters with cursor navigation, clear/send/clear-box, typing indicator sync, and rate-limited draft preservation. Uses a send-only unbound ephemeral UDP socket + passive read-only DNS-SD (never binds ports `9000` / `9001` / `5353`, no OSCQuery server, never touches `VRChat.exe`), fully compatible with VRCFaceTracking and VRCOSC. Override `vrcOscHost` / `vrcOscPort` in `%LOCALAPPDATA%\WristDesk\settings.json` if needed.
- **Reliable SteamVR Auto-Launch & Repair**: Manifest includes `"source": "builtin"` and multi-locale descriptions; **Repair Reg / Enable** automatically unregisters stale path manifests from SteamVR's `appconfig.json` before reloading the active install path.
- **OVR Advanced Settings (OVRAS) Friendly**: Uses a session-scoped manifest, clears `/actions/base` defaults (no longer binds left `Y` / Index `B` by default), and splits `/actions/panel`, `/actions/scroll`, and `/actions/panel_aux` to avoid conflicts with OVRAS space-drag bindings.
- **Wrist-First Ergonomics & Custom Quality**: Grip anywhere to grab/move windows (with soft blue edge glow and normal-axis push/pull), `0.45 m` free-drag & snap on both the watch and wrist preview, configurable FPS (`15–90`) and resolution cap (`720p–4K`), 25 Lucide vector icons, and no-conflict VRChat input blocking.

### Quick Start
1. Download either **`WristDesk-1.4.0-Setup.exe`** (lightweight, on-demand voice model download) or **`WristDesk-1.4.0-Full-Setup.exe`** (offline all-in-one with pre-bundled voice model) from [Releases](../../releases) and run it. Upgrading automatically removes older WristDesk installations silently while preserving `%LOCALAPPDATA%\WristDesk\`.
2. Start **SteamVR** first, then launch **WristDesk** (no admin privileges required).
3. Raise your left wrist to open the watch menu: expand the desktop, toggle the keyboard (Desktop / VRC Chat), switch hands, recall panels, or open **Settings**.
4. To recall panels without a default controller binding, use the watch button, Settings, Windows tray menu, or SteamVR Dashboard — or assign your own binding under **SteamVR Settings → Controllers → Manage Controller Bindings**.
5. For building from source, extract **`WristDesk-1.4.0-source.zip`**, run `cmake --preset windows-x64`, `cmake --build --preset x64-release`, and `cmake --install out/build/windows-x64 --config Release --prefix out/stage`.
