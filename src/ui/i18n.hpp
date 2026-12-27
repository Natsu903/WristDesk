#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace wd::ui {

enum class UiLocale : std::uint8_t {
  ZhCn = 0,
  ZhTw,
  EnUs,
};

enum class StrId : std::uint16_t {
  // Watch
  WatchSwapHand = 0,
  WatchSwapPending,
  WatchOpenDesktop,
  WatchHideDesktop,
  WatchOpenKeyboard,
  WatchHideKeyboard,
  WatchOpenPreview,
  WatchReturnWatch,
  WatchRecall,
  WatchSettings,

  // Desktop toolbar
  MonitorDisconnected,
  DesktopPullOut,
  DesktopBackToWatch,
  DesktopOnceRightClick,
  DesktopRightClickArmed,
  DesktopViewOnly,
  DesktopTouch,
  DesktopMouse,

  // Keyboard
  KbNoTarget,
  KbVrcPill,
  KbVrcPlaceholder,
  KbVrcClear,
  KbVrcSend,
  KbVrcClearBox,
  KbTargetDesktop,
  KbTargetVrc,
  KbLangZh,
  KbLangEn,
  KbSpacePick,
  KbSpace,
  KbHide,
  KbModeSwitchPickEmpty,
  KbModeSwitchRawText,
  KbModeSwitchDiscard,
  KbModeSwitchContinue,
  KbCtrl,

  // Voice Dynamic Island
  VoiceListening,
  VoicePaused,
  VoiceRecognizing,
  VoiceLoadingModel,
  VoiceModelMissing,
  VoiceModelMissingHint,
  VoiceDownloading,
  VoiceExtracting,
  VoiceDefaultMic,
  VoiceNoMic,
  VoiceBackspace,
  VoiceSelectMicHeader,

  // Settings header & paused recovery
  SettingsHeaderNormal,
  SettingsHeaderPaused,
  SettingsPausedDesc,
  SettingsPausedResume,
  SettingsPausedQuit,

  // Settings tabs
  SettingsTabWear,
  SettingsTabDesktop,
  SettingsTabKeyboard,
  SettingsTabSystem,

  // Settings -> Wear
  SettingsWatchHand,
  SettingsHandLeft,
  SettingsHandRight,
  SettingsWristOffset,
  SettingsCalibrate,
  SettingsResetDefault,
  SettingsSave,
  SettingsCancel,
  SettingsDefaultShort,
  SettingsFloatingWatch,
  SettingsRecallAll,

  // Settings -> Desktop
  SettingsMonitor,
  SettingsInputMode,
  SettingsTargetFps,
  SettingsResolutionCap,
  SettingsInteractivePreview,
  SettingsResetDesktopPos,

  // Settings -> Keyboard
  SettingsPinyinInput,
  SettingsLangCn,
  SettingsLangEn,
  SettingsPersonalLearning,
  SettingsClearLearnData,

  // Settings -> System
  SettingsLanguage,
  SettingsLaunchWithSteamVr,
  SettingsRepairReg,
  SettingsRegisterAndOn,
  SettingsDisable,
  SettingsEnable,
  SettingsQuitApp,

  // Confirm Clear Learn Dialog
  ConfirmClearTitle,
  ConfirmClearBody,
  ConfirmClearCancel,
  ConfirmClearOk,

  // Settings Footer
  FooterBothHands,
  FooterLeftHand,
  FooterRightHand,
  FooterControllersReady,
  FooterBindingsIncomplete,
  FooterIdle,
  FooterKeysHeld,

  // Tray menu
  TrayRecall,
  TrayPauseResume,
  TraySettings,
  TrayQuit,

  // Fallback
  Count,
};

UiLocale parseUiLocale(std::string_view code);
const char* uiLocaleCode(UiLocale loc);

const char* tr(UiLocale loc, StrId id);

std::string formatMonitorLabel(UiLocale loc, std::size_t index1Based);
std::string formatResolutionLabel(UiLocale loc, std::uint32_t edgePx);
std::string formatModeSwitchKeepWord(UiLocale loc, std::string_view word);
std::string translateRegStatus(UiLocale loc, std::string_view code);
std::string translateStatusHint(const std::string& code, UiLocale locale);

}  // namespace wd::ui
