# WristDesk v1.4.0 使用说明

**WristDesk** 是面向 SteamVR（含 PC 串流的 VRChat）的原生 Windows x64 桌面、VRChat OSC 聊天框与离线简体中文拼音/语音键盘覆盖层工具。

## v1.4.0 主要更新
- **离线语音转文字 + 苹果灵动岛风格微浮窗**：
  - 键盘第 4 行空格右侧新增 `🎤` 麦克风按钮，点击后从按钮位置带弹簧动效平滑展开深黑磨砂灵动岛胶囊（独立高优先级浮窗，不遮挡按键、随键盘移动刚性跟随）。
  - 内置实时 7 柱声波律动 / 暂停继续、WASAPI 麦克风列表下拉热切换（自动持久化到 `settings.json`）、带长按连发的 `⌫ 退格` 键与关闭按钮，同时支持桌面输入框与 VRChat OSC 草稿模式。
  - 采用 `sherpa-onnx` v2.0.4 + 阿里原版 `SenseVoice-Small INT8 (2024-07-17)` + `Silero VAD`，支持中英日韩粤混输与自动标点/数字规范化；**严格懒加载**（平时待机 0 额外内存/CPU 开销），关闭灵动岛 45 秒空闲或收起键盘后**自动卸载模型释放约 274MB 内存**。
- **两态单次生效 `Ctrl` 键**：键盘左下角新增 `Ctrl` 键，点按一次高亮生效，再按任意组合键（`C/V/A/Z/X/S/F`、数字、方向键、回车、退格、Tab 等）自动发送 `Ctrl + 键` 并取消高亮；中文模式下自动绕过 Rime 拼音。
- **拼音组词态 `Enter` 直接上屏英文字母**：输入拼音后按 `Enter` 直接提交原始英文字母并清空组词会话（不发送换行），按 `Space` 仍选第一候选词，符合主流中文输入法习惯。
- **双版本安装包**：
  - **`WristDesk-1.4.0-Setup.exe`（轻量在线版）**：不含大体积语音模型，安装包轻巧；首次点击 `🎤` 灵动岛时可一键自动联网下载模型到 `%LOCALAPPDATA%\WristDesk\models\sense-voice\` 并热加载。
  - **`WristDesk-1.4.0-Full-Setup.exe`（离线全量版）**：完整内置 VC++ 运行库、`sherpa-onnx` 运行库与 SenseVoice INT8 模型，安装即 100% 离线开箱即用。

## v1.3.0 主要更新
- **悬浮窗一键框选复制与粘贴**：仅在空间悬浮窗（非腕上预览）且手柄焦点位于桌面内容区时生效：
  - **按住右手柄 A 键 + 扳机拖动**选中文字，松开扳机自动复制（`Ctrl+C`）并弹出绿色「已复制到剪贴板」气泡（触控与鼠标模式均支持）。
  - **点按右手柄 B 键**自动粘贴（`Ctrl+V`）并弹出绿色「已粘贴」气泡（鼠标模式右键继续使用顶部「一次右键」按钮）。
  - **每次重启软件后首次打开悬浮窗**会弹出简短操作提示气泡，约 `4.5s` 后自动消失。
- **无残留升级安装**：`WristDesk-1.3.0-Setup.exe` 会自动静默清理旧版本（含不同安装路径残留）再覆盖安装，同时保留 `%LOCALAPPDATA%\WristDesk\` 用户设置，不再出现双版本共存。

## v1.2.0 既有功能亮点
- **修复随 SteamVR 启动与路径修复注册**：`wristdesk.vrmanifest` 补齐 `"source": "builtin"` 及多语描述；点击「修复注册 / 开启自启」会自动从 SteamVR `appconfig.json` 清除旧路径清单并重新加载当前安装目录清单。
- **三语界面与安装向导**：支持 **简体中文 / 繁體中文 / English**，可在「设置 → 系统」实时切换并自动保存。
- **VRChat OSC 聊天框一键直发（零冲突）**：键盘第 4 行一键切换「输到桌面 / VRC聊天」，含 144 字草稿编辑栏、光标移动、清空/发送/清空框、typing 状态同步与限流保稿。采用只发不收未绑定临时 UDP 套接字 + 被动只读 DNS-SD，绝不占用 `9000` / `9001` / `5353`，不启 OSCQuery 服务、不接触 `VRChat.exe` 进程，与 VRCFaceTracking / VRCOSC 等软件零冲突。支持在 `settings.json` 自定义 `vrcOscHost` / `vrcOscPort`。
- **OVR Advanced Settings（OVRAS）兼容**：清空 `/actions/base` 默认键位（不再默认占用左 `Y` / Index `B`），精细拆分 `/actions/panel`、`/actions/scroll`、`/actions/panel_aux`，避免与 OVRAS 社区空间拖拽绑定冲突。
- **交互与画质**：腕表与腕上预览支持 `0.45 m` 手臂自由拖动与就地吸附（修复腕上预览爆大屏问题）；设置页可实时调整帧率（`15–90 FPS`）与分辨率上限（`720p–4K`）；25 个 Lucide 矢量图标（新增 `message-square`、`send`）。

## 快速上手
1. 先启动 SteamVR（或确认通过 Steam Link / Virtual Desktop / Quest Link 经 SteamVR 运行）。
2. 启动 `WristDesk.exe`（普通权限，无需管理员，无需安装驱动）。
3. 默认仅启动左手腕表并处于隐藏/待机状态，**不会**自动开启桌面采集。
4. 抬起左手腕面向眼睛，腕表亮起：
   - **展开桌面 / 收起桌面**：打开或关闭空间桌面覆盖层。
   - **中文键盘**：打开离线简体拼音键盘（依赖随包 `rime.dll` 与 `assets/ime/`；若缺失则自动降级为纯英文模式）；第 4 行可一键切换「输到桌面 / VRC聊天」。
   - **腕上预览 / 返回腕表**：将桌面紧凑挂载在手腕附近，默认只看不操作，避免误点。
   - **换手**：切换左手/右手佩戴，分别记住各自校准偏移。
   - **召回**：将空间面板召回至当前视线前方（为兼容 OVRAS，已不再默认占用左 `Y` / Index `B`，可通过腕表、设置、托盘或 SteamVR Dashboard 召回，或自行映射按键）。
   - **设置**：切换 佩戴 / 桌面 / 键盘 / 系统 四组设置（系统页支持简/繁/英三语切换）。
5. **在窗口任意位置按住手柄腰部键（Grip）**移动 VR 面板（不会向电脑发送点击）；**在桌面内容区扣扳机**发送触控或鼠标操作。
6. 任何时候都可通过系统托盘图标或 SteamVR Dashboard 中的 **WristDesk** 召回面板、打开设置或退出。

## 诊断与实验工具
- `WristDeskDiag.exe`：独立 Win32 输入诊断窗口，提供 3×3 靶点、滚动列表、可拖动方块、双输入框与事件日志。
- `WristDeskSpikes.exe`：
  - `WristDeskSpikes.exe --probe`：只读检测显示器、WGC、SteamVR、D3D11/D2D/DWrite 状态。
  - `WristDeskSpikes.exe --test-ime`：离线测试 `librime` + `wristdesk_pinyin` 语料。
  - `WristDeskSpikes.exe --p0a-card`：在 SteamVR 中展示 5 秒四角彩色校准卡后自动销毁。

## 隐私与安全说明
- 默认关闭随 SteamVR 自动启动，默认关闭个人词频学习。
- 日志仅记录版本、错误码、资源尺寸与聚合性能指标，不记录按键序列、输入正文、候选词、窗口标题或截图。
- OSC 聊天框发送采用未绑定临时 UDP 套接字 + 被动只读 DNS-SD，不监听端口，不接触 `VRChat.exe` 进程。
- 配置文件位于 `%LOCALAPPDATA%\WristDesk\settings.json`（支持自定义 `vrcOscHost` / `vrcOscPort`）。

## 卸载
1. 通过 Windows「设置 → 应用 → 已安装的应用」或安装目录下的卸载程序卸载 **WristDesk**（卸载程序会自动移除 SteamVR 开机自启动与清单注册）。
2. 卸载向导可选择是否同时删除 `%LOCALAPPDATA%\WristDesk\` 中的个人配置与日志。

## 开源许可
第三方许可文本位于 `licenses/` 目录（OpenVR BSD-3-Clause、librime BSD-3-Clause、rime-pinyin-simp Apache-2.0、sherpa-onnx Apache-2.0、nlohmann/json MIT、Lucide Icons ISC）。
