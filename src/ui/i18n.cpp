#include "ui/i18n.hpp"

#include <array>
#include <cstddef>

namespace wd::ui {

UiLocale parseUiLocale(std::string_view code) {
  if (code == "zh-TW") return UiLocale::ZhTw;
  if (code == "en-US") return UiLocale::EnUs;
  return UiLocale::ZhCn;
}

const char* uiLocaleCode(UiLocale loc) {
  switch (loc) {
    case UiLocale::ZhTw:
      return "zh-TW";
    case UiLocale::EnUs:
      return "en-US";
    case UiLocale::ZhCn:
    default:
      return "zh-CN";
  }
}

namespace {

struct TriText {
  const char* zhCn;
  const char* zhTw;
  const char* enUs;
};

constexpr std::array<TriText, static_cast<std::size_t>(StrId::Count)> kStrings = {{
    // Watch
    {"换手", "換手", "Swap"},
    {"待连接", "待連線", "Wait"},
    {"展开桌面", "展開桌面", "Desktop"},
    {"收起桌面", "收起桌面", "Hide Desk"},
    {"中文键盘", "中文鍵盤", "Keyboard"},
    {"收起键盘", "收起鍵盤", "Hide KB"},
    {"腕上预览", "腕上預覽", "Preview"},
    {"返回腕表", "返回腕錶", "Watch"},
    {"召回", "召回", "Recall"},
    {"设置", "設定", "Settings"},

    // Desktop toolbar
    {"已断开", "已中斷", "Disconnected"},
    {"拉出", "拉出", "Expand"},
    {"返回腕表", "返回腕錶", "Watch"},
    {"一次右键", "單次右鍵", "1× Right"},
    {"点右键目标", "點右鍵目標", "Tap Target"},
    {"仅查看", "僅檢視", "View Only"},
    {"触控", "觸控", "Touch"},
    {"鼠标", "滑鼠", "Mouse"},

    // Keyboard
    {"未选定", "未選定", "No Target"},
    {"VRC OSC", "VRC OSC", "VRC OSC"},
    {"输入文字后点 发送，直接显示在 VRChat 聊天框",
     "輸入文字後點 傳送，直接顯示在 VRChat 聊天框",
     "Type a message and press Send to VRChat Chatbox"},
    {"清空", "清空", "Clear"},
    {"发送", "傳送", "Send"},
    {"清空框", "清空框", "Clear Box"},
    {"输到桌面", "輸到桌面", "Desktop"},
    {"VRC聊天", "VRC聊天", "VRC Chat"},
    {"中/英", "中/英", "CN/EN"},
    {"英/中", "英/中", "EN/CN"},
    {"空格 / 选首词", "空白 / 選首詞", "Space / Pick"},
    {"空格", "空白", "Space"},
    {"收起", "收起", "Hide"},
    {"选首词并切换", "選首詞並切換", "Pick & Switch"},
    {"按原文输入", "按原文輸入", "Raw Text"},
    {"清空并切换", "清空並切換", "Discard"},
    {"继续输入", "繼續輸入", "Continue"},
    {"Ctrl", "Ctrl", "Ctrl"},

    // Voice Dynamic Island
    {"正在聆听 · 直接说话", "正在聆聽 · 直接說話", "Listening · Speak now"},
    {"已暂停 · 点击继续", "已暫停 · 點擊繼續", "Paused · Tap to resume"},
    {"识别中...", "辨識中...", "Recognizing..."},
    {"正在加载语音模型...", "正在載入語音模型...", "Loading voice model..."},
    {"下载离线语音模型", "下載離線語音模型", "Download Voice Model"},
    {"首次使用需下载 ~155MB 离线模型", "首次使用需下載 ~155MB 離線模型", "One-time ~155MB offline model"},
    {"下载模型中", "下載模型中", "Downloading model"},
    {"正在解压模型...", "正在解壓模型...", "Extracting model..."},
    {"默认麦克风", "預設麥克風", "Default Mic"},
    {"未检测到麦克风", "未偵測到麥克風", "No Microphone"},
    {"退格", "退格", "Del"},
    {"选择输入麦克风", "選擇輸入麥克風", "Select Input Microphone"},

    // Settings header & paused recovery
    {"WristDesk 设置", "WristDesk 設定", "WristDesk Settings"},
    {"WristDesk 已暂停", "WristDesk 已暫停", "WristDesk Paused"},
    {"所有桌面采集与输入已停止，恢复后仅显示腕表",
     "所有桌面擷取與輸入已停止，恢復後僅顯示腕錶",
     "Capture and input paused. Resuming shows the watch only."},
    {"恢复腕表", "恢復腕錶", "Resume Watch"},
    {"退出 WristDesk", "退出 WristDesk", "Quit WristDesk"},

    // Settings tabs
    {"佩戴", "佩戴", "Wear"},
    {"桌面", "桌面", "Desktop"},
    {"键盘", "鍵盤", "Keyboard"},
    {"系统", "系統", "System"},

    // Settings -> Wear
    {"佩戴手", "佩戴手", "Watch Hand"},
    {"左手", "左手", "Left"},
    {"右手", "右手", "Right"},
    {"佩戴偏移", "佩戴偏移", "Wrist Offset"},
    {"校准", "校準", "Calibrate"},
    {"恢复默认", "恢復預設", "Reset"},
    {"保存", "儲存", "Save"},
    {"取消", "取消", "Cancel"},
    {"默认", "預設", "Reset"},
    {"腕表悬浮（脱离手腕）", "腕錶懸浮（脫離手腕）", "Floating Watch (Detach)"},
    {"召回全部面板", "召回全部面板", "Recall All Panels"},

    // Settings -> Desktop
    {"当前显示器", "目前顯示器", "Monitor"},
    {"默认交互模式", "預設互動模式", "Input Mode"},
    {"目标帧率", "目標幀率", "Target FPS"},
    {"分辨率上限", "解析度上限", "Resolution Cap"},
    {"腕上预览可操作", "腕上預覽可操作", "Interactive Preview"},
    {"恢复桌面默认位置", "恢復桌面預設位置", "Reset Desktop Position"},

    // Settings -> Keyboard
    {"简体拼音输入", "簡體拼音輸入", "Pinyin Input"},
    {"中文", "中文", "CN"},
    {"英文", "英文", "EN"},
    {"本机个人词频学习", "本機個人詞頻學習", "Personal Word Learning"},
    {"清理学习数据", "清理學習資料", "Clear Learning Data"},

    // Settings -> System
    {"界面语言", "介面語言", "Language"},
    {"随 SteamVR 启动", "隨 SteamVR 啟動", "Launch with SteamVR"},
    {"修复注册", "修復註冊", "Repair Reg"},
    {"注册并开启", "註冊並開啟", "Register & On"},
    {"关闭自启", "關閉自啟", "Disable"},
    {"开启自启", "開啟自啟", "Enable"},
    {"退出程序", "退出程式", "Quit WristDesk"},

    // Confirm Clear Learn Dialog
    {"确认清理学习数据？", "確認清理學習資料？", "Clear Learning Data?"},
    {"将清除本机保存的个人词频记录，操作不可撤销。",
     "將清除本機儲存的個人詞頻記錄，操作無法復原。",
     "This deletes local word frequency data and cannot be undone."},
    {"取消", "取消", "Cancel"},
    {"确认清理", "確認清理", "Clear Data"},

    // Settings Footer
    {"双手可操作", "雙手可操作", "Both Hands Ready"},
    {"左手可操作", "左手可操作", "Left Hand Ready"},
    {"右手可操作", "右手可操作", "Right Hand Ready"},
    {"手柄已就绪", "控制器已就緒", "Controllers Ready"},
    {"手柄未完全绑定", "控制器未完全綁定", "Bindings Incomplete"},
    {"无按键保持", "無按鍵保持", "Idle"},
    {"有活动按键", "有活動按鍵", "Keys Held"},

    // Tray menu
    {"召回腕表与桌面", "召回腕錶與桌面", "Recall Watch & Desktop"},
    {"暂停全部 / 恢复", "暫停全部 / 恢復", "Pause All / Resume"},
    {"设置 / 诊断", "設定 / 診斷", "Settings / Diagnostics"},
    {"退出 WristDesk", "退出 WristDesk", "Quit WristDesk"},
}};

const char* pick(UiLocale loc, const TriText& t) {
  switch (loc) {
    case UiLocale::ZhTw:
      return t.zhTw;
    case UiLocale::EnUs:
      return t.enUs;
    case UiLocale::ZhCn:
    default:
      return t.zhCn;
  }
}

}  // namespace

const char* tr(UiLocale loc, StrId id) {
  const auto idx = static_cast<std::size_t>(id);
  if (idx >= kStrings.size()) return "";
  return pick(loc, kStrings[idx]);
}

std::string formatMonitorLabel(UiLocale loc, std::size_t index1Based) {
  switch (loc) {
    case UiLocale::ZhTw:
      return "顯示器 " + std::to_string(index1Based);
    case UiLocale::EnUs:
      return "Monitor " + std::to_string(index1Based);
    case UiLocale::ZhCn:
    default:
      return "显示器 " + std::to_string(index1Based);
  }
}

std::string formatResolutionLabel(UiLocale loc, std::uint32_t edgePx) {
  switch (edgePx) {
    case 1280:
      return "720p";
    case 1600:
      return "900p";
    case 1920:
      return "1080p";
    case 2560:
      return "2K";
    case 3840:
      return pick(loc, {"4K原画", "4K 原畫", "4K Native"});
    default:
      return std::to_string(edgePx) + "px";
  }
}

std::string formatModeSwitchKeepWord(UiLocale loc, std::string_view word) {
  if (word.empty()) {
    return tr(loc, StrId::KbModeSwitchPickEmpty);
  }
  switch (loc) {
    case UiLocale::ZhTw:
      return "選「" + std::string(word) + "」切換";
    case UiLocale::EnUs:
      return "Use \"" + std::string(word) + "\"";
    case UiLocale::ZhCn:
    default:
      return "选“" + std::string(word) + "”切换";
  }
}

std::string translateRegStatus(UiLocale loc, std::string_view code) {
  if (code == "not_connected") return pick(loc, {"未连接 SteamVR", "未連線 SteamVR", "SteamVR Offline"});
  if (code == "not_registered") return pick(loc, {"尚未注册", "尚未註冊", "Not Registered"});
  if (code == "path_mismatch") return pick(loc, {"已注册其他路径版本", "已註冊其他路徑版本", "Path Mismatch"});
  if (code == "enabled") return pick(loc, {"已开启", "已開啟", "Enabled"});
  if (code == "disabled") return pick(loc, {"已关闭", "已關閉", "Disabled"});
  if (code == "register_failed") return pick(loc, {"注册失败", "註冊失敗", "Register Failed"});
  if (code == "action_failed") return pick(loc, {"操作失败", "操作失敗", "Failed"});
  return std::string(code);
}

std::string translateStatusHint(const std::string& code, UiLocale locale) {
  if (code.empty()) return {};
  auto s = [locale](const char* cn, const char* tw, const char* en) -> std::string {
    return pick(locale, {cn, tw, en});
  };
  if (code == "click_target_input") {
    return s("请先点电脑上的输入框", "請先點電腦上的輸入框", "Click a text field on your desktop first");
  }
  if (code == "target_changed_reclick") {
    return s("输入位置已变，请重新点选", "輸入位置已變，請重新點選", "Input target changed, click it again");
  }
  if (code == "password_field_paused") {
    return s("密码框已暂停输入", "密碼框已暫停輸入", "Input paused for password field");
  }
  if (code == "select_candidate_first") {
    return s("请先选词，再输入标点", "請先選詞，再輸入標點", "Pick a candidate before punctuation");
  }
  if (code == "no_candidate_fix_pinyin") {
    return s("无匹配候选，请修改拼音", "無符合候選，請修改拼音", "No match, edit pinyin");
  }
  if (code == "no_candidate_commit_raw_hint") {
    return s("无匹配候选，可点击“原文输入”", "無符合候選，可點擊「原文輸入」", "No match, tap Raw Text");
  }
  if (code == "preedit_limit_reached") {
    return s("拼音已达上限，请先选词", "拼音已達上限，請先選詞", "Pinyin limit reached, pick a word");
  }
  if (code == "finish_composition_before_tab") {
    return s("请先完成选词，再按 Tab", "請先完成選詞，再按 Tab", "Finish composition before Tab");
  }
  if (code == "ime_unavailable_english_only") {
    return s("中文词库未就绪，当前可输入英文", "中文詞庫未就緒，目前可輸入英文", "Pinyin unavailable, English only");
  }
  if (code == "modifier_conflict") {
    return s("请先松开电脑上的组合键", "請先放開電腦上的組合鍵", "Release held modifier keys on PC");
  }
  if (code == "focus_ticket_invalid") {
    return s("原窗口不再是当前窗口，已停止输入", "原視窗不再是目前視窗，已停止輸入", "Target window lost focus, input stopped");
  }
  if (code == "touch.init_failed") {
    return s("触控不可用，请切换为鼠标", "觸控不可用，請切換為滑鼠", "Touch unavailable, switch to Mouse");
  }
  if (code == "touch_down") {
    return s("触控未生效，可切换为鼠标", "觸控未生效，可切換為滑鼠", "Touch failed, try Mouse mode");
  }
  if (code == "touch_fault") {
    return s("触控发生异常，已暂停输入，可切换鼠标", "觸控發生異常，已暫停輸入，可切換滑鼠", "Touch fault, paused; switch to Mouse");
  }
  if (code == "mouse_move_failed") {
    return s("鼠标定位失败，已中止点击", "滑鼠定位失敗，已中止點擊", "Mouse move failed, click cancelled");
  }
  if (code == "mouse_down_failed") {
    return s("鼠标按下失败，已中止操作", "滑鼠按下失敗，已中止操作", "Mouse press failed, cancelled");
  }
  if (code == "mouse_wheel_failed") {
    return s("滚轮输入失败", "滾輪輸入失敗", "Mouse scroll failed");
  }
  if (code == "text_partial_failed") {
    return s("部分文字可能已输入，请检查目标框", "部分文字可能已輸入，請檢查目標框", "Partial text sent, check target field");
  }
  if (code == "text_send_failed") {
    return s("文字输入失败，请检查目标框焦点", "文字輸入失敗，請檢查目標框焦點", "Text send failed, check focus");
  }
  if (code == "utf8_decode_failed") {
    return s("文字编码无效，已取消发送", "文字編碼無效，已取消傳送", "Invalid text encoding, cancelled");
  }
  if (code == "release_failed") {
    return s("释放按键失败，已暂停输入，请检查电脑键鼠",
             "放開按鍵失敗，已暫停輸入，請檢查電腦鍵鼠",
             "Release failed, paused; check PC input");
  }
  if (code == "monitor_disconnected") {
    return s("原显示器已断开，请重新选择显示器", "原顯示器已中斷，請重新選擇顯示器", "Monitor disconnected, select another");
  }
  if (code == "target_hand_disconnected") {
    return s("目标手柄未连接，请先唤醒手柄", "目標控制器未連線，請先喚醒控制器", "Target controller offline, wake it");
  }
  if (code == "overlay.set_texture_failed") {
    return s("画面更新失败，已暂停点击", "畫面更新失敗，已暫停點擊", "Texture update failed, input paused");
  }
  if (code == "overlay.create_failed" || code == "overlay.dashboard_create_failed") {
    return s("创建 VR 图层失败，请检查 SteamVR", "建立 VR 圖層失敗，請檢查 SteamVR", "Overlay creation failed, check SteamVR");
  }
  if (code == "wgc.item_closed" || code == "wgc.winrt_error") {
    return s("桌面采集已中断，请重新展开桌面", "桌面擷取已中斷，請重新展開桌面", "Capture interrupted, reopen desktop");
  }
  if (code == "reg.not_dashboard_app") {
    return s("尚未注册到 SteamVR", "尚未註冊到 SteamVR", "Not registered in SteamVR");
  }
  if (code == "reg.add_manifest_failed") {
    return s("注册到 SteamVR 失败", "註冊到 SteamVR 失敗", "SteamVR registration failed");
  }
  if (code == "reg.remove_failed") {
    return s("注销 SteamVR 启动项失败", "註銷 SteamVR 啟動項失敗", "Failed to remove SteamVR autolaunch");
  }
  if (code == "reg.path_mismatch") {
    return s("已注册的是其他路径版本，请修复注册", "已註冊的是其他路徑版本，請修復註冊", "Registered path mismatch, repair it");
  }
  if (code == "reg.autolaunch_mismatch") {
    return s("自启状态回读不一致", "自啟狀態回讀不一致", "Autolaunch status mismatch");
  }
  if (code == "settings.save_failed" || code == "settings.backup_failed") {
    return s("本次设置未保存，请检查磁盘权限", "本次設定未儲存，請檢查磁碟權限", "Settings not saved, check permissions");
  }
  if (code == "settings.parse_corrupt") {
    return s("配置文件损坏，已使用默认设置", "設定檔損壞，已使用預設設定", "Settings corrupt, defaults restored");
  }
  if (code == "vrc_chatbox_sent") {
    return s("已发送到 VRChat 聊天框", "已傳送到 VRChat 聊天框", "Sent to VRChat Chatbox");
  }
  if (code == "vrc_chatbox_cleared") {
    return s("已清空 VRChat 聊天框", "已清空 VRChat 聊天框", "VRChat Chatbox cleared");
  }
  if (code == "vrc_draft_limit_reached") {
    return s("已达 VRChat 144 字上限", "已達 VRChat 144 字上限", "VRChat 144-char limit reached");
  }
  if (code == "vrc_osc_rate_limited") {
    return s("发送过快，请稍候再试", "傳送過快，請稍候再試", "Sending too fast, please wait");
  }
  if (code == "vrc_osc_send_failed") {
    return s("OSC 发送失败，请检查 VRChat OSC 设置", "OSC 傳送失敗，請檢查 VRChat OSC 設定", "OSC send failed, check VRChat OSC");
  }
  if (code == "text_select_hint") {
    return s("右手 A+扳机拖动复制，点按 B 粘贴（仅悬浮窗生效）",
             "右手 A+扳機拖曳複製，點按 B 貼上（僅懸浮窗生效）",
             "Right A+Trigger drag to copy, tap B to paste (floating window)");
  }
  if (code == "text_copied_to_clipboard") {
    return s("已复制到剪贴板", "已複製到剪貼簿", "Copied to clipboard");
  }
  if (code == "pasted_from_clipboard") {
    return s("已粘贴", "已貼上", "Pasted");
  }
  if (code == "voice.dll_missing") {
    return s("缺少语音运行库组件", "缺少語音執行庫元件", "Voice runtime DLL missing");
  }
  if (code == "voice.mic_disconnected") {
    return s("麦克风已断开，请重新选择", "麥克風已中斷，請重新選擇", "Microphone disconnected");
  }
  if (code == "voice.no_mic_device") {
    return s("未检测到可用麦克风", "未偵測到可用麥克風", "No microphone detected");
  }
  if (code == "voice.mic_open_failed" || code == "voice.mic_unavailable" ||
      code == "voice.mic_init_failed" || code == "voice.mic_start_failed" ||
      code == "voice.mic_format_failed" || code == "voice.unsupported_format" ||
      code == "voice.capture_client_failed" || code == "voice.mic_start_timeout" ||
      code == "voice.mic_error" || code == "voice.com_init_failed" ||
      code == "voice.enumerator_failed" || code == "voice.event_create_failed") {
    return s("无法打开所选麦克风", "無法開啟所選麥克風", "Failed to open microphone");
  }
  if (code == "voice.download_cancelled") {
    return s("已取消模型下载", "已取消模型下載", "Model download cancelled");
  }
  if (code == "voice.download_failed") {
    return s("模型下载失败，请检查网络", "模型下載失敗，請檢查網路", "Model download failed");
  }
  if (code == "voice.extract_failed") {
    return s("模型解压失败，请重试", "模型解壓失敗，請重試", "Model extraction failed");
  }
  if (code == "voice.model_load_failed" || code == "voice.recognizer_init_failed" ||
      code == "voice.vad_init_failed") {
    return s("语音模型加载失败", "語音模型載入失敗", "Failed to load voice model");
  }
  return s("操作异常，请重试", "操作異常，請重試", "Action failed, please retry");
}

}  // namespace wd::ui
