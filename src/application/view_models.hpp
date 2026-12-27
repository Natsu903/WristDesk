#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "application/settings_model.hpp"
#include "domain/anchor.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"

namespace wd::app {

enum class AppLifecycle : std::uint8_t {
  Starting = 0,
  WaitingRuntime,
  Ready,
  Recovering,
  Stopping,
  Stopped,
};

enum class SessionInteraction : std::uint8_t {
  Passive = 0,
  Interactive,
  Dashboard,
  Suspended,
};

enum class SettingsTab : std::uint8_t {
  Wear = 0,
  Desktop,
  Keyboard,
  System,
};

struct WatchViewModel {
  std::string locale{"zh-CN"};
  std::string clockText{"00:00"};
  bool desktopOpen{false};
  bool previewActive{false};
  bool keyboardOpen{false};
  bool settingsOpen{false};
  bool swapPending{false};
  domain::Hand hand{domain::Hand::Left};
  bool runtimeReady{true};
  bool actionsBound{true};
  bool viewOnly{false};
  domain::ActionId hoveredAction{domain::ActionId::None};
  domain::ActionId pressedAction{domain::ActionId::None};
  bool grabberHovered{false};
  bool draggableHover{false};
  bool grabbing{false};
};

struct DesktopChromeViewModel {
  std::string locale{"zh-CN"};
  std::string monitorLabel{"显示器 1"};
  bool isPreview{false};
  bool allowPreviewInput{false};
  bool frameReady{false};
  bool sourceLost{false};
  bool keyboardOpen{false};
  bool onceRightClickArmed{false};
  bool canSwitchMonitor{true};
  domain::InputMode inputMode{domain::InputMode::Touch};
  bool viewOnly{false};
  std::string statusBanner;
  std::string infoToast;
  std::uint32_t contentWidthPx{1920};
  std::uint32_t contentHeightPx{1080};
  domain::ActionId hoveredAction{domain::ActionId::None};
  domain::ActionId pressedAction{domain::ActionId::None};
  bool grabberHovered{false};
  bool draggableHover{false};
  bool grabbing{false};
};

struct KeyboardViewModel {
  std::string locale{"zh-CN"};
  domain::KeyboardPhase phase{domain::KeyboardPhase::Hidden};
  domain::KeyboardPage page{domain::KeyboardPage::Letters};
  domain::ShiftMode shiftMode{domain::ShiftMode::Off};
  bool chineseMode{true};
  bool imeAvailable{false};
  bool ctrlArmed{false};
  bool voiceActive{false};
  std::string targetAppName;
  std::string preeditUtf8;
  std::vector<domain::ImeCandidate> candidates;
  std::uint32_t pageNo{0};
  bool isLastPage{true};
  std::string statusHint;
  bool modeSwitchConfirmOpen{false};
  std::string modeSwitchPreviewUtf8;
  domain::KeyboardOutputTarget outputTarget{domain::KeyboardOutputTarget::Desktop};
  std::string vrcDraftUtf8;
  std::size_t vrcCaretCodePoints{0};
  std::size_t vrcDraftCodePointCount{0};
  std::uint16_t vrcTargetPort{9000};
  bool vrcPortDiscovered{false};
  domain::ActionId hoveredAction{domain::ActionId::None};
  std::uint32_t hoveredParam{0};
  domain::ActionId pressedAction{domain::ActionId::None};
  std::uint32_t pressedParam{0};
  bool grabberHovered{false};
  bool draggableHover{false};
  bool grabbing{false};
};

struct SettingsViewModel {
  std::string locale{"zh-CN"};
  bool visible{false};
  SettingsTab tab{SettingsTab::Wear};
  domain::Hand watchHand{domain::Hand::Left};
  bool watchFloating{false};
  bool calibratingWrist{false};
  std::string monitorLabel;
  float desktopWidthMeters{1.05f};
  domain::InputMode inputMode{domain::InputMode::Touch};
  bool allowPreviewInput{false};
  bool viewOnly{false};
  bool chineseMode{true};
  bool learnPersonalWords{false};
  std::uint32_t desktopTargetFps{45};
  std::uint32_t desktopMaxLongEdgePx{1600};
  bool autoLaunchActual{false};
  bool autoLaunchAvailable{false};
  bool registrationPathMismatch{false};
  std::string registrationStatusText{"未连接 SteamVR"};
  bool adapterMatched{true};
  bool actionsBound{true};
  bool leftHandBound{false};
  bool rightHandBound{false};
  bool ledgerEmpty{true};
  std::string lastErrorId;
  std::string versionText{"1.4.0"};
  bool confirmClearLearnOpen{false};
  bool suspended{false};
  bool isDashboard{false};
  domain::ActionId hoveredAction{domain::ActionId::None};
  domain::ActionId pressedAction{domain::ActionId::None};
  bool grabberHovered{false};
  bool draggableHover{false};
  bool grabbing{false};
};

struct DiagnosticsSnapshot {
  AppLifecycle lifecycle{AppLifecycle::Starting};
  SessionInteraction interaction{SessionInteraction::Passive};
  bool runtimeReady{false};
  bool autoLaunchActual{false};
  bool actionsBound{false};
  domain::Hand watchHand{domain::Hand::Left};
  domain::DesktopPlacement desktopPlacement{domain::DesktopPlacement::Hidden};
  domain::KeyboardPhase keyboardPhase{domain::KeyboardPhase::Hidden};
  domain::PointerPhase pointerPhase{domain::PointerPhase::Idle};
  bool imeAvailable{false};
  bool ledgerEmpty{true};
  std::string monitorSummary;
  std::string lastErrorId;
  std::uint64_t framesArrived{0};
  std::uint64_t framesSubmitted{0};
};

enum class VoiceUiState : std::uint8_t {
  Idle = 0,
  LoadingModel,
  Listening,
  Paused,
  Recognizing,
  ModelMissing,
  DownloadingModel,
  ExtractingModel,
  Error,
};

struct VoiceMicChoice {
  std::string idUtf8;
  std::string labelUtf8;
  bool isDefault{false};
  bool selected{false};
};

struct VoiceIslandViewModel {
  std::string locale{"zh-CN"};
  bool visible{false};
  VoiceUiState state{VoiceUiState::Idle};
  float morphT{1.0f};             // 0..1 spring expansion progress from Mic button
  float downloadProgress{0.0f};   // 0..1
  std::array<float, 7> waveBars{0.15f, 0.15f, 0.15f, 0.15f, 0.15f, 0.15f, 0.15f};
  bool speechDetected{false};
  bool micPickerOpen{false};
  std::string activeMicLabel;
  std::string statusHintCode;     // optional error/hint code
  std::string livePreviewUtf8;    // short snippet of last recognized text
  std::vector<VoiceMicChoice> devices;  // up to 6 shown in picker
  domain::ActionId hoveredAction{domain::ActionId::None};
  domain::ActionId pressedAction{domain::ActionId::None};
};

}  // namespace wd::app
