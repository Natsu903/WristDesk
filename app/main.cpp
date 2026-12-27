#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <thread>

#include "application/metrics.hpp"
#include "application/settings_model.hpp"
#include "application/view_models.hpp"
#include "domain/anchor.hpp"
#include "domain/desktop_mapping.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"
#include "domain/pose_math.hpp"
#include "platform/capture/wgc_capture.hpp"
#include "platform/graphics/d3d11_renderer.hpp"
#include "platform/ime/rime_engine.hpp"
#include "platform/openvr/openvr_backend.hpp"
#include "platform/osc/vrc_osc_client.hpp"
#include "platform/storage/json_store.hpp"
#include "platform/voice/sherpa_voice_engine.hpp"
#include "platform/win32/win32_utils.hpp"
#include "ui/animator.hpp"
#include "ui/i18n.hpp"
#include "ui/layout.hpp"

#ifndef WRISTDESK_VERSION
#define WRISTDESK_VERSION "1.1.0"
#endif

#ifndef WRISTDESK_APP_KEY
#define WRISTDESK_APP_KEY "org.wristdesk.overlay"
#endif

#ifndef WRISTDESK_OVERLAY_PREFIX
#define WRISTDESK_OVERLAY_PREFIX "org.wristdesk"
#endif

#ifndef WRISTDESK_DATA_SUBFOLDER
#define WRISTDESK_DATA_SUBFOLDER L"WristDesk"
#endif

#ifndef WRISTDESK_MUTEX_NAME
#define WRISTDESK_MUTEX_NAME L"Local\\WristDesk_SingleInstance_Mutex"
#endif

#ifndef WRISTDESK_ACTIVATE_MSG
#define WRISTDESK_ACTIVATE_MSG L"WristDesk_Activate_Existing_Instance"
#endif

namespace {

std::string formatLocalClockHHMM() {
  const auto now = std::chrono::system_clock::now();
  const auto t = std::chrono::system_clock::to_time_t(now);
  std::tm tmLocal{};
  localtime_s(&tmLocal, &t);
  std::ostringstream oss;
  oss << std::put_time(&tmLocal, "%H:%M");
  return oss.str();
}

wd::app::VoiceUiState mapVoiceState(wd::platform::VoiceEngineState state) {
  switch (state) {
    case wd::platform::VoiceEngineState::LoadingModel: return wd::app::VoiceUiState::LoadingModel;
    case wd::platform::VoiceEngineState::Listening: return wd::app::VoiceUiState::Listening;
    case wd::platform::VoiceEngineState::Paused: return wd::app::VoiceUiState::Paused;
    case wd::platform::VoiceEngineState::Recognizing: return wd::app::VoiceUiState::Recognizing;
    case wd::platform::VoiceEngineState::ModelMissing: return wd::app::VoiceUiState::ModelMissing;
    case wd::platform::VoiceEngineState::DownloadingModel: return wd::app::VoiceUiState::DownloadingModel;
    case wd::platform::VoiceEngineState::ExtractingModel: return wd::app::VoiceUiState::ExtractingModel;
    case wd::platform::VoiceEngineState::Error: return wd::app::VoiceUiState::Error;
    case wd::platform::VoiceEngineState::Idle:
    default: return wd::app::VoiceUiState::Idle;
  }
}

struct SharedControlFlags {
  std::atomic<bool> quit{false};
  std::atomic<bool> recallRequested{false};
  std::atomic<bool> togglePauseRequested{false};
  std::atomic<bool> showSettingsRequested{false};
  std::atomic<bool> sessionLocked{false};
  std::atomic<bool> displayChanged{false};
};

// Presented immutable layout snapshot bound to the LAST successfully submitted texture (fixes B01 & Z01!).
// Keeps semantic LayoutRevision separate from paintSerial so visual-only redraws (hover/press/clock/video)
// NEVER cancel an active button press!
struct PresentedPanel {
  wd::ui::PanelLayout layout{};
  bool valid{false};
  std::uint64_t interactionSig{0};
  wd::domain::SourceEpoch sourceEpoch{};
  wd::domain::DeviceEpoch deviceEpoch{};
  wd::domain::KeyboardPage keyboardPage{wd::domain::KeyboardPage::Letters};
  wd::domain::KeyboardOutputTarget outputTarget{wd::domain::KeyboardOutputTarget::Desktop};
  wd::domain::CompositionId compositionId{};
  std::uint64_t editSequence{0};
  std::uint32_t candidatePageNo{0};
};

// Layered grab snapshot separating world desktop placement/width from wrist preview (fixes D02!).
struct DesktopGrabBackup {
  bool valid{false};
  wd::domain::DesktopPlacement placement{wd::domain::DesktopPlacement::Hidden};
  wd::domain::Pose worldPose{wd::domain::Pose::identity()};
  bool hasWorldPose{false};
  float worldWidthMeters{1.05f};
  wd::domain::Hand watchHand{wd::domain::Hand::Left};
  float previewWidthMeters{0.22f};
  wd::domain::Pose previewLocal{wd::domain::Pose::identity()};
  std::uint32_t captureIntervalMs{33};
};

class WristDeskApp {
 public:
  WristDeskApp(
      wd::platform::RotatingLogger& logger,
      wd::platform::JsonSettingsStore& store,
      wd::platform::Win32Shell& shell,
      SharedControlFlags& flags)
      : logger_(logger), store_(store), shell_(shell), flags_(flags) {}

  void run() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    exeDir_ = wd::platform::executableDir();
    dataDir_ = wd::platform::localAppDataDir(WRISTDESK_DATA_SUBFOLDER);
    imeSharedDir_ = wd::platform::wideToUtf8((exeDir_ / L"assets" / L"ime").wstring());
    imeUserDir_ = wd::platform::wideToUtf8((dataDir_ / L"ime_user").wstring());
    manifestPath_ = wd::platform::wideToUtf8((exeDir_ / L"wristdesk.vrmanifest").wstring());

    auto loaded = store_.load();
    if (loaded) {
      settings_ = loaded.value();
      logger_.setVerbose(settings_.diagnostics.verbose);
    } else {
      settings_ = wd::app::makeDefaultSettings();
      lastErrorId_ = loaded.error().messageId;
      logger_.log(wd::app::LogLevel::Warn, "settings", loaded.error().messageId);
    }
    shell_.setLocale(settings_.locale);

    // Initialize offline Rime IME FIRST so availability is known before applying preference (fixes Z05!).
    auto imeRes = ime_.initialize(
        imeSharedDir_, imeUserDir_, settings_.keyboard.schema, settings_.keyboard.learnPersonalWords);
    if (imeRes) {
      logger_.log(wd::app::LogLevel::Info, "ime", "librime initialized v" + ime_.engineVersion());
    } else {
      logger_.log(wd::app::LogLevel::Warn, "ime", "degraded english-only: " + imeRes.error().messageId);
    }
    keyboard_.setImeSessionId(ime_.sessionId());
    keyboard_.setImeAvailable(ime_.isAvailable());
    keyboard_.setChineseModeDirect(settings_.keyboard.language == "zh-Hans");
    vrcOsc_.configure(
        settings_.keyboard.vrcOscHost,
        settings_.keyboard.vrcOscPort,
        settings_.keyboard.vrcOscAutoDiscover);
    keyboard_.setOutputTarget(settings_.keyboard.outputTarget);
    if (settings_.keyboard.outputTarget == wd::domain::KeyboardOutputTarget::VrcOsc) {
      vrcOsc_.ensureStarted();
    }
    quality_.setCustomTarget(
        wd::app::resolveEffectiveFps(settings_.performance),
        wd::app::resolveEffectiveMaxLongEdgePx(settings_.performance));
    inputBackend_.setMode(settings_.desktop.inputMode);

    refreshMonitors(true);

    int vrRetryStep = 0;
    while (!flags_.quit.load(std::memory_order_acquire)) {
      if (!vr_.isReady()) {
        auto initVr = vr_.initialize();
        if (!initVr) {
          logger_.log(wd::app::LogLevel::Warn, "openvr", initVr.error().messageId);
          waitCancellableMs(backoffMs(vrRetryStep++));
          continue;
        }
        vrRetryStep = 0;
        logger_.log(wd::app::LogLevel::Info, "openvr", "connected to SteamVR");
        if (!setupVrSession()) {
          // NEVER run runVrTick() after failed setup! (fixes H11)
          shutdownSession();
          waitCancellableMs(1000);
          continue;
        }
      }

      runVrTick();
    }

    shutdownSession();
    vrcOsc_.shutdown();
    ime_.shutdown();
    if (settingsDirty_ && !settings_.readOnlyUnknownVersion) {
      auto sr = store_.save(settings_);
      if (!sr) logger_.log(wd::app::LogLevel::Warn, "settings", sr.error().messageId);
    }
    winrt::uninit_apartment();
  }

 private:
  static int backoffMs(int step) {
    if (step <= 0) return 250;
    if (step == 1) return 1000;
    return 3000;
  }

  void waitCancellableMs(int totalMs) {
    int waited = 0;
    while (waited < totalMs && !flags_.quit.load(std::memory_order_acquire)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      waited += 50;
    }
  }

  bool setupVrSession() {
    usedTemporaryManifest_ = false;
    auto idRes = appReg_.identifySessionApplication(manifestPath_, WRISTDESK_APP_KEY, usedTemporaryManifest_);
    if (idRes) {
      logger_.log(wd::app::LogLevel::Info, "openvr",
                  std::string("identified app key ") + WRISTDESK_APP_KEY +
                      (usedTemporaryManifest_ ? " (temporary manifest)" : " (installed manifest)"));
    } else {
      logger_.log(wd::app::LogLevel::Warn, "openvr",
                  "identifySessionApplication failed: " + idRes.error().messageId);
    }

    const std::string actionsPath =
        wd::platform::wideToUtf8((exeDir_ / L"assets" / L"vr" / L"actions.json").wstring());
    auto actRes = actions_.loadManifest(actionsPath);
    if (!actRes) {
      logger_.log(wd::app::LogLevel::Warn, "actions", actRes.error().messageId);
    }

    auto adapterIdx = vr_.getRecommendedAdapterIndex();
    auto gfxRes = renderer_.initialize(adapterIdx);
    if (!gfxRes) {
      lastErrorId_ = gfxRes.error().messageId;
      logger_.log(wd::app::LogLevel::Error, "graphics", gfxRes.error().messageId);
      return false;
    }
    capture_.setD3DDevice(renderer_.d3dDevice());

    auto ovRes = overlays_.createOverlays();
    if (!ovRes) {
      lastErrorId_ = ovRes.error().messageId;
      logger_.log(wd::app::LogLevel::Error, "overlay", ovRes.error().messageId);
      return false;
    }

    const auto dashThumbPath = exeDir_ / L"assets" / L"icons" / L"dashboard_thumb.png";
    std::error_code thumbEc;
    if (std::filesystem::exists(dashThumbPath, thumbEc)) {
      overlays_.setDashboardThumbnailFromFile(wd::platform::wideToUtf8(dashThumbPath.wstring()));
    }

    overlays_.setWidthMeters(wd::app::OverlaySlot::Watch, settings_.watch.widthMeters);
    overlays_.setWidthMeters(wd::app::OverlaySlot::Keyboard, settings_.keyboard.widthMeters);
    overlays_.setWidthMeters(wd::app::OverlaySlot::Settings, 0.72f);
    overlays_.setWidthMeters(wd::app::OverlaySlot::Pointer, 0.022f);
    overlays_.setDashboardMouseScale(
        wd::ui::LayoutEngine::kSettingsLogicalWidth,
        wd::ui::LayoutEngine::kSettingsLogicalHeight);

    // Pre-cache both hollow (idle) and solid (pressed) pointer textures (fixes M01).
    if (auto pIdle = renderer_.renderPointerTexture(false)) {
      pointerIdleTex_ = pIdle.value().texture;
      overlays_.submitD3D11Texture(wd::app::OverlaySlot::Pointer, pointerIdleTex_);
    }
    if (auto pPress = renderer_.renderPointerTexture(true)) {
      pointerPressedTex_ = pPress.value().texture;
    }
    pointerShowingPressed_ = false;

    watchAnchorMode_ = (settings_.watch.hand == wd::domain::Hand::Right)
                           ? wd::domain::WatchAnchorMode::AttachedRight
                           : wd::domain::WatchAnchorMode::AttachedLeft;
    applyWatchAnchorTransform();
    refreshRegistrationStatus();

    desktopPlacement_ = wd::domain::DesktopPlacement::Hidden;
    desktopFrameReady_ = false;
    desktopLastSubmitOk_ = false;
    presentedWatch_ = {};
    presentedDesktop_ = {};
    presentedKeyboard_ = {};
    presentedSettings_ = {};
    presentedDashboard_ = {};
    presentedVoiceIsland_ = {};

    overlays_.setVisible(wd::app::OverlaySlot::Desktop, false);
    overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
    overlays_.setVisible(wd::app::OverlaySlot::Settings, false);
    overlays_.setVisible(wd::app::OverlaySlot::Pointer, false);
    overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
    overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
    lastWatchVisibleSent_ = false;
    lastPointerVisibleSent_ = false;
    lastVoiceOverlayVisibleSent_ = false;

    watchDirty_ = true;
    settingsDirtyUi_ = true;
    dashboardDirty_ = true;
    keyboardDirty_ = true;
    voiceIslandDirty_ = true;
    desktopDirtyChrome_ = true;
    desktopRetryCount_ = 0;
    desktopRetryAfter_ = {};
    lastClockMinute_ = -1;
    lastClockText_ = formatLocalClockHHMM();
    return true;
  }

  void resetAllMotionImmediate() {
    watchAnim_.resetImmediate();
    desktopAnim_.resetImmediate();
    keyboardAnim_.resetImmediate();
    settingsAnim_.resetImmediate();
    voiceIslandAnim_.resetImmediate();
    watchFade_.hideImmediate();
    desktopFade_.hideImmediate();
    keyboardFade_.hideImmediate();
    settingsFade_.hideImmediate();
    voiceIslandTrack_.closeImmediate();
    desktopPoseSpring_.cancel();
    keyboardPoseSpring_.cancel();
    settingsPoseSpring_.cancel();
    hoveredGrabberPanel_ = wd::domain::PanelKind::None;
    hoveredDraggablePanel_ = wd::domain::PanelKind::None;
    lastDesktopOverlayVisibleSent_ = false;
    lastKeyboardOverlayVisibleSent_ = false;
    lastSettingsOverlayVisibleSent_ = false;
    lastVoiceOverlayVisibleSent_ = false;
  }

  void closeVoiceIsland(bool immediate, bool unloadModels) {
    voiceIslandOpen_ = false;
    voiceMicPickerOpen_ = false;
    voiceEngine_.stopSession();
    if (unloadModels) {
      voiceEngine_.unloadModelsAsync();
    }
    if (immediate) {
      voiceIslandAnim_.resetImmediate();
      voiceIslandTrack_.closeImmediate();
      overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
      lastVoiceOverlayVisibleSent_ = false;
      presentedVoiceIsland_ = {};
    } else {
      voiceIslandTrack_.close();
      if (!voiceIslandTrack_.isVisible()) {
        overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
        lastVoiceOverlayVisibleSent_ = false;
      }
    }
    voiceIslandDirty_ = true;
    keyboardDirty_ = true;
  }

  void updateVoiceIslandPoseAndWidth() {
    const bool isVrc = (keyboard_.outputTarget() == wd::domain::KeyboardOutputTarget::VrcOsc);
    const float kbLogW = wd::ui::LayoutEngine::kKeyboardLogicalWidth;
    const float kbLogH = isVrc ? wd::ui::LayoutEngine::kKeyboardVrcLogicalHeight
                               : wd::ui::LayoutEngine::kKeyboardLogicalHeight;
    const float kbW = settings_.keyboard.widthMeters;
    const float kbH = kbW * (kbLogH / kbLogW);
    const float metersPerLogPx = kbW / kbLogW;

    const auto micRect = wd::ui::LayoutEngine::keyboardMicButtonRect(isVrc);
    const float micLocalX = ((micRect.x + 0.5f * micRect.width) / kbLogW - 0.5f) * kbW;
    const float micCenterY = (0.5f - (micRect.y + 0.5f * micRect.height) / kbLogH) * kbH;
    const float micBottomY = (0.5f - (micRect.y + micRect.height) / kbLogH) * kbH;

    const float islandLogW = presentedVoiceIsland_.valid
                                 ? presentedVoiceIsland_.layout.logicalSize.x
                                 : wd::ui::LayoutEngine::kVoiceIslandLogicalWidth;
    const float islandLogH = presentedVoiceIsland_.valid
                                 ? presentedVoiceIsland_.layout.logicalSize.y
                                 : wd::ui::LayoutEngine::kVoiceIslandCompactHeight;
    const float targetW = islandLogW * metersPerLogPx;
    const float targetH = islandLogH * metersPerLogPx;
    const float minX = -0.5f * kbW + 0.5f * targetW;
    const float maxX = 0.5f * kbW - 0.5f * targetW;
    const float targetLocalX = (minX <= maxX) ? std::clamp(micLocalX, minX, maxX) : 0.0f;
    const float gapM = 10.0f * metersPerLogPx;
    const float targetLocalY = micBottomY - gapM - 0.5f * targetH;

    const float t = voiceIslandTrack_.progress();
    const float micBtnW = micRect.width * metersPerLogPx;
    const float curW = std::max(0.02f, micBtnW + (targetW - micBtnW) * std::clamp(t, 0.0f, 1.06f));
    const float lx = micLocalX + (targetLocalX - micLocalX) * t;
    const float ly = micCenterY + (targetLocalY - micCenterY) * t;
    const float lz = 0.004f + 0.012f * std::clamp(t, 0.0f, 1.0f);

    worldFromVoiceIsland_ = wd::domain::compose(
        worldFromKeyboard_, wd::domain::Pose{{lx, ly, lz}, wd::domain::Quat::identity()});
    lastVoiceWidthMeters_ = curW;

    overlays_.setTransformAbsolute(wd::app::OverlaySlot::VoiceIsland, worldFromVoiceIsland_);
    overlays_.setWidthMeters(wd::app::OverlaySlot::VoiceIsland, curW);
    overlays_.setAlpha(wd::app::OverlaySlot::VoiceIsland, voiceIslandTrack_.alpha());
  }

  void shutdownSession() {
    cancelInteraction("shutdown");
    closeVoiceIsland(true, true);
    sceneBlockGate_.reset();
    lastBlockDecision_ = {};
    resetAllMotionImmediate();
    capture_.stop();
    renderer_.invalidateDesktopSourceCache();
    // Complete session teardown so hidden panels NEVER re-enter hitList after rebuild (fixes D03!).
    vrcOsc_.setTypingIndicator(false, clock_.now());
    keyboard_.hide();
    ime_.clearComposition();
    settingsVisible_ = false;
    confirmClearLearnOpen_ = false;
    calibratingWrist_ = false;
    desktopPlacement_ = wd::domain::DesktopPlacement::Hidden;
    desktopFrameReady_ = false;
    desktopLastSubmitOk_ = false;
    desktopRetryCount_ = 0;
    desktopRetryAfter_ = {};
    previewTransientPose_.reset();
    recentDesktopTarget_.reset();
    grabbingAttachedWatch_ = false;
    dashboardPressedAction_ = wd::domain::ActionId::None;
    dashboardPressedParam_ = 0;
    dashboardPressedRev_ = {};
    dashboardPressedSuspended_ = false;
    presentedWatch_ = {};
    presentedDesktop_ = {};
    presentedKeyboard_ = {};
    presentedSettings_ = {};
    presentedDashboard_ = {};
    presentedVoiceIsland_ = {};
    lastWatchVisibleSent_ = false;
    lastPointerVisibleSent_ = false;
    lastVoiceOverlayVisibleSent_ = false;
    pointerIdleTex_ = nullptr;
    pointerPressedTex_ = nullptr;
    usedTemporaryManifest_ = false;
    overlays_.destroyOverlays();
    renderer_.shutdown();
    vr_.shutdown();
  }

  static bool pathsEqualCaseInsensitive(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ecA, ecB;
    const auto rawA = std::filesystem::path(wd::platform::utf8ToWide(a));
    const auto rawB = std::filesystem::path(wd::platform::utf8ToWide(b));
    const auto pa = std::filesystem::weakly_canonical(rawA, ecA);
    const auto pb = std::filesystem::weakly_canonical(rawB, ecB);
    const auto normA = (!ecA && !pa.empty()) ? pa.wstring() : rawA.lexically_normal().wstring();
    const auto normB = (!ecB && !pb.empty()) ? pb.wstring() : rawB.lexically_normal().wstring();
    return _wcsicmp(normA.c_str(), normB.c_str()) == 0;
  }

  void refreshRegistrationStatus() {
    regPathMismatch_ = false;
    if (!vr_.isReady()) {
      autoLaunchAvailable_ = false;
      autoLaunchActual_ = false;
      regStatusText_ = "not_connected";
      return;
    }
    if (usedTemporaryManifest_) {
      autoLaunchAvailable_ = false;
      autoLaunchActual_ = false;
      regStatusText_ = "not_registered";
      return;
    }
    const bool installed = appReg_.isRegistered(WRISTDESK_APP_KEY);
    const bool isDash = installed && appReg_.isDashboardOverlayProperty(WRISTDESK_APP_KEY);
    if (!installed || !isDash) {
      autoLaunchAvailable_ = false;
      autoLaunchActual_ = false;
      regStatusText_ = "not_registered";
      return;
    }
    const std::string regBin = appReg_.getRegisteredBinaryPath(WRISTDESK_APP_KEY);
    const std::string curBin = wd::platform::wideToUtf8((exeDir_ / L"WristDesk.exe").wstring());
    if (!regBin.empty() && !pathsEqualCaseInsensitive(regBin, curBin)) {
      regPathMismatch_ = true;
      autoLaunchAvailable_ = true;
      autoLaunchActual_ = appReg_.getAutoLaunch(WRISTDESK_APP_KEY);
      regStatusText_ = "path_mismatch";
      return;
    }
    autoLaunchAvailable_ = true;
    autoLaunchActual_ = appReg_.getAutoLaunch(WRISTDESK_APP_KEY);
    regStatusText_ = autoLaunchActual_ ? "enabled" : "disabled";
  }

  // Fixes B06 & Z04: NEVER fall back to index 0 when a saved OR session-pinned monitor disappears!
  void refreshMonitors(bool initialLoad) {
    monitors_ = monitorCatalog_.enumerate();
    virtualDesktop_ = wd::domain::computeVirtualDesktopRect(monitors_);
    inputBackend_.setVirtualDesktopBounds(virtualDesktop_);

    if (monitors_.empty()) {
      hasValidMonitor_ = false;
      sourceDisconnected_ = true;
      return;
    }

    const std::string targetPath =
        (settings_.desktop.monitorDevicePath && !settings_.desktop.monitorDevicePath->empty())
            ? *settings_.desktop.monitorDevicePath
            : sessionPinnedMonitorPath_;

    if (!targetPath.empty()) {
      for (std::size_t i = 0; i < monitors_.size(); ++i) {
        if (monitors_[i].devicePath == targetPath) {
          activeMonitorIdx_ = i;
          hasValidMonitor_ = true;
          sourceDisconnected_ = false;
          return;
        }
      }
      // Saved or session-pinned monitor is missing -> DO NOT silently switch to primary!
      hasValidMonitor_ = false;
      sourceDisconnected_ = true;
      lastErrorId_ = "monitor_disconnected";
      return;
    }

    // First-time default: pick primary and PIN it for this session (fixes Z04!).
    std::size_t primaryIdx = 0;
    for (std::size_t i = 0; i < monitors_.size(); ++i) {
      if (monitors_[i].isPrimary) {
        primaryIdx = i;
        break;
      }
    }
    activeMonitorIdx_ = primaryIdx;
    sessionPinnedMonitorPath_ = monitors_[primaryIdx].devicePath;
    hasValidMonitor_ = true;
    sourceDisconnected_ = false;
    (void)initialLoad;
  }

  std::string activeControllerType(wd::domain::Hand h) const {
    return (h == wd::domain::Hand::Right) ? lastPoses_.rightControllerType : lastPoses_.leftControllerType;
  }

  std::string watchCalibrationKey(wd::domain::Hand hand) const {
    const auto ct = activeControllerType(hand);
    return wd::app::makeCalibrationKey(ct.empty() ? "default" : ct, hand);
  }

  bool applyWatchAnchorTransform() {
    if (watchAnchorMode_ == wd::domain::WatchAnchorMode::Floating ||
        watchAnchorMode_ == wd::domain::WatchAnchorMode::Calibrating) {
      return overlays_.setTransformAbsolute(wd::app::OverlaySlot::Watch, worldFromWatch_).ok();
    }
    const auto hand = (watchAnchorMode_ == wd::domain::WatchAnchorMode::AttachedRight)
                          ? wd::domain::Hand::Right
                          : wd::domain::Hand::Left;
    const auto key = watchCalibrationKey(hand);
    wd::domain::Pose wristOffset = wd::domain::defaultWristFromWatchPose(hand);
    if (auto it = settings_.watch.calibrationByController.find(key);
        it != settings_.watch.calibrationByController.end()) {
      wristOffset = it->second.wristFromPanel;
    }
    loadedWatchCalibKey_ = key;
    watchLocalFromHand_ = wristOffset;
    return overlays_.setTransformDeviceRelative(wd::app::OverlaySlot::Watch, hand, watchLocalFromHand_).ok();
  }

  bool applyPreviewAnchorTransform() {
    const auto hand = settings_.watch.hand;
    const auto key = watchCalibrationKey(hand);
    wd::domain::Pose previewOffset = wd::domain::defaultWristFromPreviewPose(hand);
    if (auto it = settings_.watch.previewCalibrationByController.find(key);
        it != settings_.watch.previewCalibrationByController.end()) {
      previewOffset = it->second.wristFromPanel;
    }
    loadedPreviewCalibKey_ = key;
    previewLocalFromHand_ = previewOffset;
    return overlays_.setTransformDeviceRelative(
        wd::app::OverlaySlot::Desktop, hand, previewLocalFromHand_).ok();
  }

  // Assigns semantic LayoutRevision ONLY when interaction signature changes (fixes Z01!).
  wd::domain::LayoutRevision assignPanelRevision(
      const PresentedPanel& prev, wd::ui::PanelLayout& next,
      bool forceBump = false) {
    const std::uint64_t sig = wd::ui::computeInteractionSignature(next);
    next.paintSerial = ++paintSerial_;
    if (prev.valid && !forceBump && prev.interactionSig == sig && prev.layout.revision.valid()) {
      next.revision = prev.layout.revision;
    } else {
      layoutRev_ = layoutRev_.next();
      next.revision = layoutRev_;
    }
    return next.revision;
  }

  std::uint32_t effectiveDesktopFps() const {
    return std::max<std::uint32_t>(1u, quality_.currentLevel().fps);
  }

  std::uint32_t effectiveCaptureIntervalMs() const {
    return 1000u / effectiveDesktopFps();
  }

  // Single authoritative cancel/release path draining ALL PointerRouter commands (fixes B04 & Z02!).
  void cancelInteraction(const char* reason) {
    const auto cmds = pointerRouter_.releaseAll(reason);
    for (const auto& cmd : cmds) {
      switch (cmd.kind) {
        case wd::domain::InputCommandKind::UiCancel:
          pressedPanel_ = wd::domain::PanelKind::None;
          pressedAction_ = wd::domain::ActionId::None;
          pressedParam_ = 0;
          keyboard_.endBackspaceHold();
          markPanelDirty(cmd.panel);
          break;
        case wd::domain::InputCommandKind::GrabCancel:
          restoreGrabSnapshot();
          break;
        case wd::domain::InputCommandKind::TouchCancel: {
          auto rc = inputBackend_.touchCancel(lastTouchPxX_, lastTouchPxY_);
          if (rc.fatalFault) {
            lastErrorId_ = "release_failed";
            pointerRouter_.enterFault("release_failed");
            settingsDirtyUi_ = true;
          }
          break;
        }
        case wd::domain::InputCommandKind::MouseButtonUp: {
          const auto btnToRelease = hasActiveMouseDown_ ? lastMouseBtnDown_ : cmd.mouseButton;
          auto rc = inputBackend_.mouseButtonUp(btnToRelease);
          if (rc.errorDomain == wd::domain::ErrorDomain::None) {
            hasActiveMouseDown_ = false;
          } else if (rc.fatalFault) {
            lastErrorId_ = "release_failed";
            pointerRouter_.enterFault("release_failed");
            settingsDirtyUi_ = true;
          }
          break;
        }
        case wd::domain::InputCommandKind::ReleaseAll: {
          activeTextSelectDrag_ = false;
          textSelectHasStart_ = false;
          textSelectMoved_ = false;
          pendingAutoCopy_ = false;
          pendingCopyVerify_ = false;
          auto rc = inputBackend_.releaseAll(cmd.reason);
          if (rc.errorDomain == wd::domain::ErrorDomain::None && inputBackend_.isLedgerEmpty()) {
            hasActiveMouseDown_ = false;
          }
          if (rc.fatalFault || !inputBackend_.isLedgerEmpty()) {
            lastErrorId_ = "release_failed";
            pointerRouter_.enterFault("release_failed");
            settingsDirtyUi_ = true;
          }
          break;
        }
        default:
          break;
      }
    }
    onceRightClickArmed_ = false;
    activeTextSelectDrag_ = false;
    textSelectHasStart_ = false;
    textSelectMoved_ = false;
    pendingAutoCopy_ = false;
    pendingCopyVerify_ = false;
    keyboard_.endBackspaceHold();
    wheelAccumulator_ = 0.0f;
    if (keyboard_.phase() == wd::domain::KeyboardPhase::Hidden &&
        (voiceIslandOpen_ || lastVoiceOverlayVisibleSent_)) {
      closeVoiceIsland(true, false);
    }
  }

  void restoreGrabSnapshot() {
    auto restored = grab_.cancel();
    if (grabPanel_ == wd::domain::PanelKind::Desktop && desktopGrabBackup_.valid) {
      // Restore BOTH world desktop record AND preview relative transform + interval (fixes D02!).
      lastWorldDesktopPose_ = desktopGrabBackup_.worldPose;
      hasDesktopWorldPose_ = desktopGrabBackup_.hasWorldPose;
      settings_.desktop.widthMeters = desktopGrabBackup_.worldWidthMeters;
      desktopPlacement_ = desktopGrabBackup_.placement;
      previewTransientPose_.reset();
      if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
        previewLocalFromHand_ = desktopGrabBackup_.previewLocal;
        settings_.watch.previewWidthMeters = desktopGrabBackup_.previewWidthMeters;
        overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, settings_.watch.previewWidthMeters);
        overlays_.setTransformDeviceRelative(
            wd::app::OverlaySlot::Desktop, desktopGrabBackup_.watchHand, previewLocalFromHand_);
        capture_.setMinUpdateIntervalMs(desktopGrabBackup_.captureIntervalMs);
        overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
        lastWatchVisibleSent_ = false;
      } else {
        overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, desktopGrabBackup_.worldWidthMeters);
        overlays_.setTransformAbsolute(wd::app::OverlaySlot::Desktop, lastWorldDesktopPose_);
        capture_.setMinUpdateIntervalMs(effectiveCaptureIntervalMs());
      }
      desktopGrabBackup_ = {};
      desktopDirtyChrome_ = true;
      grabPanel_ = wd::domain::PanelKind::None;
      return;
    }
    if (!restored) {
      grabPanel_ = wd::domain::PanelKind::None;
      return;
    }
    if (grabPanel_ == wd::domain::PanelKind::Keyboard) {
      worldFromKeyboard_ = restored->worldFromPanel;
      settings_.keyboard.widthMeters = restored->widthMeters;
      overlays_.setWidthMeters(wd::app::OverlaySlot::Keyboard, restored->widthMeters);
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Keyboard, worldFromKeyboard_);
    } else if (grabPanel_ == wd::domain::PanelKind::Watch) {
      grabbingAttachedWatch_ = false;
      worldFromWatch_ = restored->worldFromPanel;
      watchLocalFromHand_ = watchOrigLocalBeforeGrab_;
      settings_.watch.widthMeters = restored->widthMeters;
      watchAnchorMode_ = restored->anchorMode;
      overlays_.setWidthMeters(wd::app::OverlaySlot::Watch, restored->widthMeters);
      applyWatchAnchorTransform();
    } else if (grabPanel_ == wd::domain::PanelKind::Settings) {
      worldFromSettings_ = restored->worldFromPanel;
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Settings, worldFromSettings_);
    }
    grabPanel_ = wd::domain::PanelKind::None;
  }

  void enterPause(const char* reason) {
    suspended_ = true;
    cancelInteraction(reason);
    closeVoiceIsland(true, true);
    sceneBlockGate_.reset();
    lastBlockDecision_ = {};
    resetAllMotionImmediate();
    vrcOsc_.setTypingIndicator(false, clock_.now());
    keyboard_.hide();
    ime_.clearComposition();
    desktopPlacement_ = wd::domain::DesktopPlacement::Hidden;
    desktopFrameReady_ = false;
    desktopLastSubmitOk_ = false;
    desktopRetryCount_ = 0;
    desktopRetryAfter_ = {};
    desktopTipPending_ = false;
    desktopTipId_.clear();
    previewTransientPose_.reset();
    grabbingAttachedWatch_ = false;
    settingsVisible_ = false;
    confirmClearLearnOpen_ = false;
    calibratingWrist_ = false;
    capture_.stop();
    renderer_.invalidateDesktopSourceCache();
    presentedDesktop_ = {};
    presentedKeyboard_ = {};
    presentedSettings_ = {};
    presentedVoiceIsland_ = {};
    overlays_.clearTexture(wd::app::OverlaySlot::Desktop);
    overlays_.setVisible(wd::app::OverlaySlot::Desktop, false);
    overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
    overlays_.setVisible(wd::app::OverlaySlot::Settings, false);
    overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
    overlays_.setVisible(wd::app::OverlaySlot::Pointer, false);
    overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
    lastWatchVisibleSent_ = false;
    lastPointerVisibleSent_ = false;
    lastVoiceOverlayVisibleSent_ = false;
    dashboardDirty_ = true;
    logger_.log(wd::app::LogLevel::Info, "session", std::string("paused: ") + reason);
  }

  void resumeFromPause() {
    // Do NOT clear Fault unless backend ledger is proven empty (fixes Z02!).
    if (!inputBackend_.isLedgerEmpty()) {
      auto rc = inputBackend_.releaseAll("resume_verify");
      if (rc.fatalFault || !inputBackend_.isLedgerEmpty()) {
        lastErrorId_ = "release_failed";
        pointerRouter_.enterFault("release_failed");
        dashboardDirty_ = true;
        settingsDirtyUi_ = true;
        return;
      }
      hasActiveMouseDown_ = false;
    }
    suspended_ = false;
    if (lastErrorId_ == "release_failed") lastErrorId_.clear();
    pointerRouter_.clearFault();
    pointerRouter_.requireFreshRelease();
    watchDirty_ = true;
    dashboardDirty_ = true;
    settingsDirtyUi_ = true;
    logger_.log(wd::app::LogLevel::Info, "session", "resumed (watch only)");
  }

  void openDesktop(wd::domain::DesktopPlacement placement) {
    if (monitors_.empty()) refreshMonitors(false);

    sourceEpoch_ = sourceEpoch_.next();
    desktopFrameReady_ = false;
    desktopLastSubmitOk_ = false;
    desktopRetryCount_ = 0;
    desktopRetryAfter_ = {};
    previewTransientPose_.reset();
    renderer_.invalidateDesktopSourceCache();
    presentedDesktop_ = {};
    capture_.stop();

    if (!hasValidMonitor_ || activeMonitorIdx_ >= monitors_.size()) {
      sourceLost_ = true;
      desktopPlacement_ = placement;
      lastErrorId_ = "monitor_disconnected";
      overlays_.clearTexture(wd::app::OverlaySlot::Desktop);
      overlays_.setVisible(wd::app::OverlaySlot::Desktop, true);
      desktopDirtyChrome_ = true;
      watchDirty_ = true;
      return;
    }

    const auto& mon = monitors_[activeMonitorIdx_];
    desktopSrcW_ = static_cast<std::uint32_t>(std::max(16, mon.boundsPx.width()));
    desktopSrcH_ = static_cast<std::uint32_t>(std::max(16, mon.boundsPx.height()));
    sourceLost_ = false;
    desktopPlacement_ = placement;

    const std::uint32_t minMs = effectiveCaptureIntervalMs();
    const bool captureCursor = (settings_.desktop.inputMode == wd::domain::InputMode::Mouse);

    auto startRes = capture_.start(mon, sourceEpoch_, captureCursor, minMs);
    if (!startRes) {
      sourceLost_ = true;
      lastErrorId_ = startRes.error().messageId;
      logger_.log(wd::app::LogLevel::Warn, "capture", startRes.error().messageId);
    }

    if (placement == wd::domain::DesktopPlacement::WristPreview) {
      overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, settings_.watch.previewWidthMeters);
      applyPreviewAnchorTransform();
      watchFade_.hideImmediate();
      overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
      lastWatchVisibleSent_ = false;
    } else {
      if (!hasDesktopWorldPose_ && lastPoses_.hmdValid) {
        const auto fwd = wd::domain::transformVector(lastPoses_.hmdPose, {0.0f, 0.0f, -1.0f});
        lastWorldDesktopPose_ = wd::domain::makeFacingPose(
            lastPoses_.hmdPose.position, fwd, settings_.desktop.distanceMeters, -0.06f, 0.0f);
        hasDesktopWorldPose_ = true;
      }
      overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, settings_.desktop.widthMeters);
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Desktop, lastWorldDesktopPose_);
    }

    overlays_.setVisible(wd::app::OverlaySlot::Desktop, true);
    desktopFade_.show();
    lastDesktopOverlayVisibleSent_ = true;
    desktopDirtyChrome_ = true;
    watchDirty_ = true;
    if (placement == wd::domain::DesktopPlacement::World &&
        !textSelectHintShownThisSession_ &&
        !settings_.interaction.viewOnly) {
      desktopTipPending_ = true;
    }
  }

  void closeDesktop() {
    cancelInteraction("desktop_closed");
    capture_.stop();
    renderer_.invalidateDesktopSourceCache();
    desktopPlacement_ = wd::domain::DesktopPlacement::Hidden;
    desktopPoseSpring_.cancel();
    desktopFrameReady_ = false;
    desktopLastSubmitOk_ = false;
    desktopRetryCount_ = 0;
    desktopRetryAfter_ = {};
    desktopTipPending_ = false;
    desktopTipId_.clear();
    previewTransientPose_.reset();
    presentedDesktop_ = {};
    desktopAnim_.resetImmediate();
    desktopFade_.hideAnimated();
    if (!desktopFade_.isOverlayVisible()) {
      overlays_.clearTexture(wd::app::OverlaySlot::Desktop);
      overlays_.setVisible(wd::app::OverlaySlot::Desktop, false);
      lastDesktopOverlayVisibleSent_ = false;
    }
    if (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden) {
      closeVoiceIsland(false, true);
      keyboard_.hide();
      ime_.clearComposition();
      presentedKeyboard_ = {};
      keyboardAnim_.resetImmediate();
      keyboardPoseSpring_.cancel();
      keyboardFade_.hideAnimated();
      if (!keyboardFade_.isOverlayVisible()) {
        overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
        lastKeyboardOverlayVisibleSent_ = false;
      }
    }
    watchDirty_ = true;
  }

  float currentDesktopAspect() const {
    if (presentedDesktop_.valid && presentedDesktop_.layout.logicalSize.x > 0.0f) {
      return presentedDesktop_.layout.logicalSize.y / presentedDesktop_.layout.logicalSize.x;
    }
    const float cw = static_cast<float>(std::max<std::uint32_t>(desktopSrcW_, 16));
    const float ch = static_cast<float>(std::max<std::uint32_t>(desktopSrcH_, 16));
    const float pw = std::clamp(cw, 912.0f, 1600.0f);
    const float ph = 64.0f + (pw - 48.0f) * (ch / cw) + 16.0f;
    return ph / pw;
  }

  float currentKeyboardAspect() const {
    const float h = (keyboard_.outputTarget() == wd::domain::KeyboardOutputTarget::VrcOsc)
                        ? wd::ui::LayoutEngine::kKeyboardVrcLogicalHeight
                        : wd::ui::LayoutEngine::kKeyboardLogicalHeight;
    return h / wd::ui::LayoutEngine::kKeyboardLogicalWidth;
  }

  // Moves ONLY keyboard below the user's positioned desktop using ACTUAL aspect ratio (fixes H08!).
  void placeKeyboardBelowDesktop(bool applyTransform = true) {
    if (!hasDesktopWorldPose_ && lastPoses_.hmdValid) {
      const auto fwd = wd::domain::transformVector(lastPoses_.hmdPose, {0.0f, 0.0f, -1.0f});
      worldFromKeyboard_ = wd::domain::makeFacingPose(
          lastPoses_.hmdPose.position, fwd, 0.78f, -0.25f, -0.32f);
    } else {
      const float deskH = settings_.desktop.widthMeters * currentDesktopAspect();
      const float kbH = settings_.keyboard.widthMeters * currentKeyboardAspect();
      worldFromKeyboard_ = wd::domain::makeDefaultKeyboardPose(lastWorldDesktopPose_, deskH, kbH);
    }
    hasKeyboardWorldPose_ = true;
    if (applyTransform) {
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Keyboard, worldFromKeyboard_);
    }
  }

  void positionSettingsInFrontOfHmd(bool applyTransform = true) {
    if (!lastPoses_.hmdValid) return;
    const auto fwd = wd::domain::transformVector(lastPoses_.hmdPose, {0.0f, 0.0f, -1.0f});
    worldFromSettings_ = wd::domain::makeFacingPose(lastPoses_.hmdPose.position, fwd, 0.85f, 0.0f, 0.0f);
    if (applyTransform) {
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Settings, worldFromSettings_);
    }
  }

  void resetDesktopPoseInFrontOfHmd() {
    if (!lastPoses_.hmdValid) return;
    const auto prevPose = lastWorldDesktopPose_;
    const bool hadPose = hasDesktopWorldPose_;
    const auto fwd = wd::domain::transformVector(lastPoses_.hmdPose, {0.0f, 0.0f, -1.0f});
    lastWorldDesktopPose_ = wd::domain::makeFacingPose(
        lastPoses_.hmdPose.position, fwd, settings_.desktop.distanceMeters, -0.06f, 0.0f);
    hasDesktopWorldPose_ = true;
    if (desktopPlacement_ == wd::domain::DesktopPlacement::World) {
      if (hadPose && desktopFade_.isOverlayVisible()) {
        desktopPoseSpring_.start(prevPose, lastWorldDesktopPose_, 0.35f);
      } else {
        desktopPoseSpring_.cancel();
        overlays_.setTransformAbsolute(wd::app::OverlaySlot::Desktop, lastWorldDesktopPose_);
      }
    }
  }

  void recallAllPanels() {
    if (!lastPoses_.hmdValid) return;
    resetDesktopPoseInFrontOfHmd();

    const auto prevKbPose = worldFromKeyboard_;
    const bool kbWasVis = (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden) &&
                          keyboardFade_.isOverlayVisible();
    placeKeyboardBelowDesktop(!kbWasVis);
    if (kbWasVis) {
      keyboardPoseSpring_.start(prevKbPose, worldFromKeyboard_, 0.35f);
    } else {
      keyboardPoseSpring_.cancel();
    }

    const auto prevSettingsPose = worldFromSettings_;
    const bool settingsWasVis = settingsVisible_ && settingsFade_.isOverlayVisible();
    positionSettingsInFrontOfHmd(!settingsWasVis);
    if (settingsWasVis) {
      settingsPoseSpring_.start(prevSettingsPose, worldFromSettings_, 0.35f);
    } else {
      settingsPoseSpring_.cancel();
    }

    // Also recall floating watch back in front of user (fixes H06!).
    if (watchAnchorMode_ == wd::domain::WatchAnchorMode::Floating) {
      const auto fwd = wd::domain::transformVector(lastPoses_.hmdPose, {0.0f, 0.0f, -1.0f});
      worldFromWatch_ = wd::domain::makeFacingPose(lastPoses_.hmdPose.position, fwd, 0.55f, -0.08f, -0.15f);
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Watch, worldFromWatch_);
    }
  }

  void refreshFocusAfterDesktopClick() {
    focusEpoch_ = focusEpoch_.next();
    const bool inVrc = (keyboard_.outputTarget() == wd::domain::KeyboardOutputTarget::VrcOsc);
    auto ticket = focusProbe_.probeCurrentFocus(focusEpoch_);
    if (!ticket) {
      // No focus detected after click -> clear stale target instead of keeping old ticket (fixes D05!).
      recentDesktopTarget_.reset();
      if (!inVrc) ime_.clearComposition();
      keyboard_.clearFocus();
      keyboardDirty_ = true;
      return;
    }
    recentDesktopTarget_ = *ticket;
    if (keyboard_.phase() == wd::domain::KeyboardPhase::AwaitTarget ||
        !keyboard_.focusTicket()) {
      keyboard_.setFocusTicket(*ticket);
    } else if (keyboard_.focusTicket()->topHwnd != ticket->topHwnd ||
               keyboard_.focusTicket()->focusChildHwnd != ticket->focusChildHwnd ||
               keyboard_.focusTicket()->processId != ticket->processId) {
      if (!inVrc) ime_.clearComposition();
      keyboard_.onFocusChanged(*ticket);
    }
    keyboardDirty_ = true;
  }

  void executeUiAction(wd::domain::ActionId action, std::uint32_t param, bool fromDashboard) {
    switch (action) {
      case wd::domain::ActionId::WatchToggleDesktop:
      case wd::domain::ActionId::DesktopCollapse:
        if (desktopPlacement_ == wd::domain::DesktopPlacement::Hidden) {
          openDesktop(wd::domain::DesktopPlacement::World);
        } else {
          closeDesktop();
        }
        break;

      case wd::domain::ActionId::WatchTogglePreview:
      case wd::domain::ActionId::DesktopBackToWatch:
        cancelInteraction("preview_toggle");
        if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
          closeDesktop();
        } else {
          openDesktop(wd::domain::DesktopPlacement::WristPreview);
        }
        break;

      case wd::domain::ActionId::DesktopPullOut:
        cancelInteraction("pull_out");
        openDesktop(wd::domain::DesktopPlacement::World);
        break;

      case wd::domain::ActionId::DesktopTogglePreviewInput:
      case wd::domain::ActionId::SettingsTogglePreviewInput:
        settings_.watch.allowPreviewInput = !settings_.watch.allowPreviewInput;
        markSettingsDirty();
        desktopDirtyChrome_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::WatchToggleKeyboard:
      case wd::domain::ActionId::DesktopToggleKeyboard:
        if (keyboard_.phase() == wd::domain::KeyboardPhase::Hidden) {
          // NEVER move user's desktop when opening keyboard! (fixes H08!)
          if (!hasKeyboardWorldPose_) placeKeyboardBelowDesktop();
          // Reuse most recent EXPLICIT desktop click target if still valid (fixes D05!).
          std::optional<wd::domain::FocusTicket> preserved;
          if (recentDesktopTarget_ && recentDesktopTarget_->valid() &&
              !recentDesktopTarget_->isPasswordField &&
              focusProbe_.validateTicket(*recentDesktopTarget_)) {
            preserved = recentDesktopTarget_;
          }
          keyboard_.show(preserved, ime_.isAvailable());
          overlays_.setTransformAbsolute(wd::app::OverlaySlot::Keyboard, worldFromKeyboard_);
          overlays_.setVisible(wd::app::OverlaySlot::Keyboard, true);
          keyboardFade_.show();
          lastKeyboardOverlayVisibleSent_ = true;
          keyboardDirty_ = true;
        } else {
          closeVoiceIsland(false, true);
          vrcOsc_.setTypingIndicator(false, clock_.now());
          keyboard_.hide();
          ime_.clearComposition();
          presentedKeyboard_ = {};
          keyboardAnim_.resetImmediate();
          keyboardPoseSpring_.cancel();
          keyboardFade_.hideAnimated();
          if (!keyboardFade_.isOverlayVisible()) {
            overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
            lastKeyboardOverlayVisibleSent_ = false;
          }
        }
        watchDirty_ = true;
        desktopDirtyChrome_ = true;
        break;

      case wd::domain::ActionId::KbClose:
        closeVoiceIsland(false, true);
        vrcOsc_.setTypingIndicator(false, clock_.now());
        keyboard_.hide();
        ime_.clearComposition();
        presentedKeyboard_ = {};
        keyboardAnim_.resetImmediate();
        keyboardPoseSpring_.cancel();
        keyboardFade_.hideAnimated();
        if (!keyboardFade_.isOverlayVisible()) {
          overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
          lastKeyboardOverlayVisibleSent_ = false;
        }
        watchDirty_ = true;
        desktopDirtyChrome_ = true;
        break;

      case wd::domain::ActionId::KbToggleOutputTarget: {
        const auto curTarget = keyboard_.outputTarget();
        const auto nextTarget = (curTarget == wd::domain::KeyboardOutputTarget::VrcOsc)
                                    ? wd::domain::KeyboardOutputTarget::Desktop
                                    : wd::domain::KeyboardOutputTarget::VrcOsc;
        if (curTarget == wd::domain::KeyboardOutputTarget::VrcOsc) {
          vrcOsc_.setTypingIndicator(false, clock_.now());
        }
        ime_.clearComposition();
        keyboard_.setOutputTarget(nextTarget);
        if (nextTarget == wd::domain::KeyboardOutputTarget::VrcOsc) {
          vrcOsc_.ensureStarted();
        } else {
          if (recentDesktopTarget_ && recentDesktopTarget_->valid() &&
              !recentDesktopTarget_->isPasswordField &&
              focusProbe_.validateTicket(*recentDesktopTarget_)) {
            keyboard_.setFocusTicket(*recentDesktopTarget_);
          } else {
            keyboard_.clearFocus();
          }
        }
        settings_.keyboard.outputTarget = nextTarget;
        markSettingsDirty();
        keyboardDirty_ = true;
        break;
      }

      case wd::domain::ActionId::KbVrcClear:
        dispatchKeyboardOutput(keyboard_.clearVrcDraft());
        break;

      case wd::domain::ActionId::KbVrcSend:
        dispatchKeyboardOutput(keyboard_.requestVrcSend());
        break;

      case wd::domain::ActionId::WatchRecallAll:
      case wd::domain::ActionId::SettingsRecallAll:
        recallAllPanels();
        break;

      case wd::domain::ActionId::WatchToggleSettings:
        settingsVisible_ = !settingsVisible_;
        if (!settingsVisible_) {
          confirmClearLearnOpen_ = false;
          settingsAnim_.resetImmediate();
          settingsPoseSpring_.cancel();
          settingsFade_.hideAnimated();
          if (!settingsFade_.isOverlayVisible()) {
            overlays_.setVisible(wd::app::OverlaySlot::Settings, false);
            lastSettingsOverlayVisibleSent_ = false;
          }
        } else {
          positionSettingsInFrontOfHmd();
          overlays_.setVisible(wd::app::OverlaySlot::Settings, true);
          settingsFade_.show();
          lastSettingsOverlayVisibleSent_ = true;
        }
        settingsDirtyUi_ = true;
        watchDirty_ = true;
        break;

      case wd::domain::ActionId::SettingsClose:
        // Separate Dashboard from floating Settings toggle (fixes H02 & D07!).
        if (!fromDashboard) {
          settingsVisible_ = false;
          confirmClearLearnOpen_ = false;
          settingsAnim_.resetImmediate();
          settingsPoseSpring_.cancel();
          settingsFade_.hideAnimated();
          if (!settingsFade_.isOverlayVisible()) {
            overlays_.setVisible(wd::app::OverlaySlot::Settings, false);
            lastSettingsOverlayVisibleSent_ = false;
          }
          watchDirty_ = true;
        }
        break;

      case wd::domain::ActionId::WatchSwapHand:
      case wd::domain::ActionId::SettingsHandLeft:
      case wd::domain::ActionId::SettingsHandRight: {
        const auto targetHand = (action == wd::domain::ActionId::SettingsHandLeft)
                                    ? wd::domain::Hand::Left
                                    : (action == wd::domain::ActionId::SettingsHandRight)
                                          ? wd::domain::Hand::Right
                                          : wd::domain::otherHand(settings_.watch.hand);
        if (calibratingWrist_) {
          // Do not switch wearing hand mid-calibration (fixes D06!).
          lastErrorId_ = "cancel_calibration_first";
          settingsDirtyUi_ = true;
          break;
        }
        const bool targetConnected = (targetHand == wd::domain::Hand::Right)
                                         ? lastPoses_.rightConnected
                                         : lastPoses_.leftConnected;
        if (!targetConnected && watchAnchorMode_ != wd::domain::WatchAnchorMode::Floating) {
          swapPending_ = true;
          lastErrorId_ = "target_hand_disconnected";
          watchDirty_ = true;
          settingsDirtyUi_ = true;
          break;
        }
        const auto prevHand = settings_.watch.hand;
        const auto prevMode = watchAnchorMode_;
        swapPending_ = false;
        cancelInteraction("swap_hand");
        settings_.watch.hand = targetHand;
        watchAnchorMode_ = (targetHand == wd::domain::Hand::Right)
                               ? wd::domain::WatchAnchorMode::AttachedRight
                               : wd::domain::WatchAnchorMode::AttachedLeft;
        // Persist hand switch ONLY after transform succeeds (fixes D06!).
        if (!applyWatchAnchorTransform()) {
          settings_.watch.hand = prevHand;
          watchAnchorMode_ = prevMode;
          lastErrorId_ = "target_hand_disconnected";
          watchDirty_ = true;
          settingsDirtyUi_ = true;
          dashboardDirty_ = true;
          break;
        }
        if (lastErrorId_ == "target_hand_disconnected") lastErrorId_.clear();
        if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
          applyPreviewAnchorTransform();
        }
        markSettingsDirty();
        watchDirty_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      }

      // D06: Formal Calibrating state (disables snap, keeps backup, verifies hand & bounds before save!)
      case wd::domain::ActionId::SettingsCalibrateWrist: {
        const auto hand = settings_.watch.hand;
        const bool handValid = (hand == wd::domain::Hand::Right)
                                   ? lastPoses_.rightPoseValid
                                   : lastPoses_.leftPoseValid;
        if (!calibratingWrist_) {
          calibOrigMode_ = watchAnchorMode_;
          calibOrigWorldPose_ = worldFromWatch_;
          calibOrigLocalPose_ = watchLocalFromHand_;
          calibOrigHand_ = hand;
          calibratingWrist_ = true;
          watchAnchorMode_ = wd::domain::WatchAnchorMode::Calibrating;
          snapGate_.reset();
          overlays_.setTransformAbsolute(wd::app::OverlaySlot::Watch, worldFromWatch_);
          settingsDirtyUi_ = true;
          dashboardDirty_ = true;
        } else {
          if (!handValid || hand != calibOrigHand_) {
            lastErrorId_ = "target_hand_disconnected";
            settingsDirtyUi_ = true;
            dashboardDirty_ = true;
            break;
          }
          const auto& hp = (hand == wd::domain::Hand::Right)
                               ? lastPoses_.rightControllerPose
                               : lastPoses_.leftControllerPose;
          const auto wristFromWatch =
              wd::domain::compose(wd::domain::rigidInverse(hp), worldFromWatch_);
          if (!wd::domain::isValidCalibrationPose(wristFromWatch)) {
            lastErrorId_ = "calib_out_of_bounds";
            settingsDirtyUi_ = true;
            dashboardDirty_ = true;
            break;
          }
          const auto prevCalib = watchLocalFromHand_;
          watchLocalFromHand_ = wristFromWatch;
          if (!overlays_.setTransformDeviceRelative(wd::app::OverlaySlot::Watch, hand, wristFromWatch).ok()) {
            watchLocalFromHand_ = prevCalib;
            lastErrorId_ = "calib_apply_failed";
            settingsDirtyUi_ = true;
            dashboardDirty_ = true;
            break;
          }
          const auto key = watchCalibrationKey(hand);
          settings_.watch.calibrationByController[key] = {wristFromWatch, 1};
          loadedWatchCalibKey_ = key;
          calibratingWrist_ = false;
          watchAnchorMode_ = (hand == wd::domain::Hand::Right)
                                 ? wd::domain::WatchAnchorMode::AttachedRight
                                 : wd::domain::WatchAnchorMode::AttachedLeft;
          markSettingsDirty();
          settingsDirtyUi_ = true;
          dashboardDirty_ = true;
        }
        break;
      }

      // H04: Reset ONLY current hand/controller calibration
      case wd::domain::ActionId::SettingsResetHand: {
        const auto hand = settings_.watch.hand;
        const auto key = watchCalibrationKey(hand);
        settings_.watch.calibrationByController.erase(key);
        settings_.watch.previewCalibrationByController.erase(key);
        calibratingWrist_ = false;
        watchAnchorMode_ = (hand == wd::domain::Hand::Right)
                               ? wd::domain::WatchAnchorMode::AttachedRight
                               : wd::domain::WatchAnchorMode::AttachedLeft;
        applyWatchAnchorTransform();
        if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
          applyPreviewAnchorTransform();
        }
        markSettingsDirty();
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      }

      // H04: Reset desktop pose ONLY (never touches keyboard!)
      case wd::domain::ActionId::SettingsResetDesktopPose:
        resetDesktopPoseInFrontOfHmd();
        break;

      case wd::domain::ActionId::DesktopToggleInputMode:
        cancelInteraction("mode_toggle");
        settings_.desktop.inputMode =
            (settings_.desktop.inputMode == wd::domain::InputMode::Touch)
                ? wd::domain::InputMode::Mouse
                : wd::domain::InputMode::Touch;
        inputBackend_.setMode(settings_.desktop.inputMode);
        capture_.setCaptureCursor(settings_.desktop.inputMode == wd::domain::InputMode::Mouse);
        markSettingsDirty();
        desktopDirtyChrome_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::SettingsInputTouch:
        cancelInteraction("mode_touch");
        settings_.desktop.inputMode = wd::domain::InputMode::Touch;
        inputBackend_.setMode(wd::domain::InputMode::Touch);
        capture_.setCaptureCursor(false);
        markSettingsDirty();
        desktopDirtyChrome_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::SettingsInputMouse:
        cancelInteraction("mode_mouse");
        settings_.desktop.inputMode = wd::domain::InputMode::Mouse;
        inputBackend_.setMode(wd::domain::InputMode::Mouse);
        capture_.setCaptureCursor(true);
        markSettingsDirty();
        desktopDirtyChrome_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::DesktopSwitchMonitor:
        if (!monitors_.empty()) {
          activeMonitorIdx_ = (activeMonitorIdx_ + 1) % monitors_.size();
          hasValidMonitor_ = true;
          sourceDisconnected_ = false;
          settings_.desktop.monitorDevicePath = monitors_[activeMonitorIdx_].devicePath;
          recentDesktopTarget_.reset();
          ime_.clearComposition();
          keyboard_.clearFocus();
          markSettingsDirty();
          if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
            openDesktop(desktopPlacement_);
          }
          desktopDirtyChrome_ = true;
          keyboardDirty_ = true;
          settingsDirtyUi_ = true;
          dashboardDirty_ = true;
        }
        break;

      // H01: One-shot right click arms next click; never clicks old cursor position!
      case wd::domain::ActionId::DesktopOnceRightClick:
        if (settings_.desktop.inputMode == wd::domain::InputMode::Mouse && !settings_.interaction.viewOnly) {
          onceRightClickArmed_ = !onceRightClickArmed_;
          desktopDirtyChrome_ = true;
        }
        break;

      // Z05: Toggle language works even when keyboard is Hidden & never writes stale en-US!
      case wd::domain::ActionId::SettingsToggleLang: {
        const bool prevPref = keyboard_.preferredChineseMode();
        const bool wantChinese = !prevPref;
        if (keyboard_.setPreferredChineseMode(wantChinese)) {
          const std::string nextLang = keyboard_.preferredChineseMode() ? "zh-Hans" : "en-US";
          if (nextLang != settings_.keyboard.language) {
            settings_.keyboard.language = nextLang;
            markSettingsDirty();
          }
        }
        keyboardDirty_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      }

      // H04/D05: Toggle personal word learning (re-initializes Rime, updates sessionId, rolls back on failure!)
      case wd::domain::ActionId::SettingsToggleLearn: {
        const bool prev = settings_.keyboard.learnPersonalWords;
        const bool next = !prev;
        keyboard_.clearFocus();
        auto res = ime_.initialize(imeSharedDir_, imeUserDir_, settings_.keyboard.schema, next);
        if (res) {
          settings_.keyboard.learnPersonalWords = next;
          keyboard_.setImeSessionId(ime_.sessionId());
          keyboard_.setImeAvailable(true);
          markSettingsDirty();
        } else {
          lastErrorId_ = res.error().messageId;
          ime_.initialize(imeSharedDir_, imeUserDir_, settings_.keyboard.schema, prev);
          keyboard_.setImeSessionId(ime_.sessionId());
          keyboard_.setImeAvailable(ime_.isAvailable());
        }
        keyboardDirty_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      }

      // H04/D05: Two-step confirmed clear learning data
      case wd::domain::ActionId::SettingsClearLearnData: {
        if (!confirmClearLearnOpen_) {
          confirmClearLearnOpen_ = true;
        } else {
          confirmClearLearnOpen_ = false;
          keyboard_.clearFocus();
          auto cr = ime_.clearUserData(imeUserDir_);
          if (!cr) {
            lastErrorId_ = cr.error().messageId;
          }
          auto ri = ime_.initialize(
              imeSharedDir_, imeUserDir_, settings_.keyboard.schema, settings_.keyboard.learnPersonalWords);
          keyboard_.setImeSessionId(ime_.sessionId());
          keyboard_.setImeAvailable(ri.ok());
          keyboardDirty_ = true;
        }
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      }

      case wd::domain::ActionId::ConfirmCancel:
        if (calibratingWrist_) {
          calibratingWrist_ = false;
          watchAnchorMode_ = calibOrigMode_;
          worldFromWatch_ = calibOrigWorldPose_;
          watchLocalFromHand_ = calibOrigLocalPose_;
          applyWatchAnchorTransform();
        }
        confirmClearLearnOpen_ = false;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::ConfirmKeepAndCommit:
        dispatchKeyboardOutput(keyboard_.confirmModeSwitchKeepAndCommit());
        break;

      case wd::domain::ActionId::ConfirmDiscardAndSwitch:
        ime_.clearComposition();
        keyboard_.confirmModeSwitchDiscard();
        settings_.keyboard.language = keyboard_.chineseMode() ? "zh-Hans" : "en-US";
        markSettingsDirty();
        keyboardDirty_ = true;
        settingsDirtyUi_ = true;
        break;

      case wd::domain::ActionId::ConfirmContinuePinyin:
        keyboard_.cancelModeSwitchPrompt();
        keyboardDirty_ = true;
        break;

      case wd::domain::ActionId::KbCommitRawPreedit: {
        wd::domain::KeyIntent ki{wd::domain::KeyIntentKind::CommitRawPreedit};
        dispatchKeyboardOutput(keyboard_.handleKey(ki));
        break;
      }

      case wd::domain::ActionId::KbCtrlToggle:
        dispatchKeyboardOutput(keyboard_.handleKey({wd::domain::KeyIntentKind::CtrlToggle}));
        keyboardDirty_ = true;
        break;

      case wd::domain::ActionId::KbVoiceToggle:
        if (!voiceIslandOpen_) {
          voiceIslandOpen_ = true;
          voiceMicPickerOpen_ = false;
          voiceIslandTrack_.open();
          voiceEngine_.startSession(settings_.keyboard.voiceMicDeviceId);
          lastVoiceAnimDraw_ = {};
          voiceIslandDirty_ = true;
          keyboardDirty_ = true;
        } else {
          closeVoiceIsland(false, false);
        }
        break;

      case wd::domain::ActionId::VoiceToggleListen:
        voiceEngine_.togglePaused();
        voiceIslandDirty_ = true;
        break;

      case wd::domain::ActionId::VoiceToggleMicList:
        voiceMicPickerOpen_ = !voiceMicPickerOpen_;
        if (voiceMicPickerOpen_) {
          voiceEngine_.refreshDevices();
        }
        voiceIslandDirty_ = true;
        break;

      case wd::domain::ActionId::VoiceDownloadModel:
        voiceEngine_.startModelDownload();
        voiceIslandDirty_ = true;
        break;

      case wd::domain::ActionId::VoiceClose:
        closeVoiceIsland(false, false);
        break;

      case wd::domain::ActionId::VoiceBackspace:
        dispatchKeyboardOutput(keyboard_.handleKey({wd::domain::KeyIntentKind::Backspace}));
        break;

      case wd::domain::ActionId::VoiceSelectMic0:
      case wd::domain::ActionId::VoiceSelectMic1:
      case wd::domain::ActionId::VoiceSelectMic2:
      case wd::domain::ActionId::VoiceSelectMic3:
      case wd::domain::ActionId::VoiceSelectMic4:
      case wd::domain::ActionId::VoiceSelectMic5: {
        const std::size_t idx =
            static_cast<std::size_t>(action) -
            static_cast<std::size_t>(wd::domain::ActionId::VoiceSelectMic0);
        const auto snap = voiceEngine_.snapshot();
        if (idx < snap.devices.size()) {
          const std::string chosenId = snap.devices[idx].idUtf8;
          settings_.keyboard.voiceMicDeviceId = chosenId;
          markSettingsDirty();
          voiceEngine_.selectMicrophone(chosenId);
          voiceMicPickerOpen_ = false;
          voiceIslandDirty_ = true;
        }
        break;
      }

      case wd::domain::ActionId::SettingsTabWear:
        settingsTab_ = wd::app::SettingsTab::Wear;
        confirmClearLearnOpen_ = false;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      case wd::domain::ActionId::SettingsTabDesktop:
        settingsTab_ = wd::app::SettingsTab::Desktop;
        confirmClearLearnOpen_ = false;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      case wd::domain::ActionId::SettingsTabKeyboard:
        settingsTab_ = wd::app::SettingsTab::Keyboard;
        confirmClearLearnOpen_ = false;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      case wd::domain::ActionId::SettingsTabSystem:
        settingsTab_ = wd::app::SettingsTab::System;
        confirmClearLearnOpen_ = false;
        refreshRegistrationStatus();
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::SettingsToggleDetach:
        if (watchAnchorMode_ == wd::domain::WatchAnchorMode::Floating) {
          watchAnchorMode_ = (settings_.watch.hand == wd::domain::Hand::Right)
                                 ? wd::domain::WatchAnchorMode::AttachedRight
                                 : wd::domain::WatchAnchorMode::AttachedLeft;
        } else {
          watchAnchorMode_ = wd::domain::WatchAnchorMode::Floating;
        }
        applyWatchAnchorTransform();
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;

      case wd::domain::ActionId::SettingsDesktopFpsDown:
      case wd::domain::ActionId::SettingsDesktopFpsUp: {
        const int delta = (action == wd::domain::ActionId::SettingsDesktopFpsUp) ? 1 : -1;
        const std::uint32_t curFps = quality_.currentLevel().fps;
        const std::uint32_t nextFps = wd::app::stepDesktopFps(curFps, delta);
        const std::uint32_t lockedEdge = quality_.currentLevel().maxLongEdgePx;
        settings_.performance.customFps = nextFps;
        settings_.performance.customMaxLongEdgePx = lockedEdge;
        settings_.performance.adaptive = false;
        quality_.setCustomTarget(nextFps, lockedEdge);
        loopCpuSampler_.clear();
        gpuSampler_.clear();
        frameAgeSampler_.clear();
        if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
          capture_.setMinUpdateIntervalMs(effectiveCaptureIntervalMs());
        }
        desktopDirtyChrome_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        markSettingsDirty();
        break;
      }

      case wd::domain::ActionId::SettingsDesktopResDown:
      case wd::domain::ActionId::SettingsDesktopResUp: {
        const int delta = (action == wd::domain::ActionId::SettingsDesktopResUp) ? 1 : -1;
        const std::uint32_t lockedFps = quality_.currentLevel().fps;
        const std::uint32_t curEdge = quality_.currentLevel().maxLongEdgePx;
        const std::uint32_t nextEdge = wd::app::stepDesktopLongEdge(curEdge, delta);
        settings_.performance.customFps = lockedFps;
        settings_.performance.customMaxLongEdgePx = nextEdge;
        settings_.performance.adaptive = false;
        quality_.setCustomTarget(lockedFps, nextEdge);
        loopCpuSampler_.clear();
        gpuSampler_.clear();
        frameAgeSampler_.clear();
        if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
          capture_.setMinUpdateIntervalMs(effectiveCaptureIntervalMs());
        }
        desktopDirtyChrome_ = true;
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        markSettingsDirty();
        break;
      }

      case wd::domain::ActionId::SettingsLocaleZhCn:
      case wd::domain::ActionId::SettingsLocaleZhTw:
      case wd::domain::ActionId::SettingsLocaleEnUs: {
        const std::string nextLocale = (action == wd::domain::ActionId::SettingsLocaleZhTw)
                                           ? "zh-TW"
                                           : (action == wd::domain::ActionId::SettingsLocaleEnUs)
                                                 ? "en-US"
                                                 : "zh-CN";
        if (settings_.locale != nextLocale) {
          settings_.locale = nextLocale;
          shell_.setLocale(settings_.locale);
          markSettingsDirty();
          watchDirty_ = true;
          desktopDirtyChrome_ = true;
          keyboardDirty_ = true;
          settingsDirtyUi_ = true;
          dashboardDirty_ = true;
        }
        break;
      }

      // H03/D07: Register manifest if missing OR path mismatched, then toggle autolaunch with readback!
      case wd::domain::ActionId::SettingsToggleAutoLaunch: {
        if (!vr_.isReady()) {
          regStatusText_ = "not_connected";
        } else {
          const bool needRepair = usedTemporaryManifest_ ||
                                  regPathMismatch_ ||
                                  !appReg_.isRegistered(WRISTDESK_APP_KEY) ||
                                  !appReg_.isDashboardOverlayProperty(WRISTDESK_APP_KEY) ||
                                  !appReg_.hasBuiltinSource(WRISTDESK_APP_KEY);
          const bool wantEnable = needRepair ? true : !autoLaunchActual_;
          if (needRepair) {
            auto rr = appReg_.ensureRegistered(manifestPath_, WRISTDESK_APP_KEY);
            if (!rr) {
              lastErrorId_ = rr.error().messageId;
              regStatusText_ = "register_failed";
              settingsDirtyUi_ = true;
              dashboardDirty_ = true;
              break;
            }
            usedTemporaryManifest_ = false;
            refreshRegistrationStatus();
            if (regPathMismatch_) {
              lastErrorId_ = "reg.path_mismatch";
              settingsDirtyUi_ = true;
              dashboardDirty_ = true;
              break;
            }
          }
          refreshRegistrationStatus();
          if (autoLaunchAvailable_) {
            const bool next = wantEnable;
            auto sr = appReg_.setAutoLaunch(WRISTDESK_APP_KEY, next);
            if (sr) {
              autoLaunchActual_ = appReg_.getAutoLaunch(WRISTDESK_APP_KEY);
              regStatusText_ = autoLaunchActual_ ? "enabled" : "disabled";
              if (lastErrorId_ == "reg.path_mismatch" ||
                  lastErrorId_ == "reg.add_manifest_failed" ||
                  lastErrorId_ == "reg.set_autolaunch_failed" ||
                  lastErrorId_ == "reg.autolaunch_mismatch") {
                lastErrorId_.clear();
              }
            } else {
              lastErrorId_ = sr.error().messageId;
              regStatusText_ = "action_failed";
            }
          }
        }
        settingsDirtyUi_ = true;
        dashboardDirty_ = true;
        break;
      }

      case wd::domain::ActionId::SettingsPauseAll:
        if (suspended_) resumeFromPause();
        break;

      case wd::domain::ActionId::SettingsQuit:
        flags_.quit.store(true, std::memory_order_release);
        break;

      case wd::domain::ActionId::KbPrevPage: {
        wd::domain::KeyIntent ki{};
        ki.kind = wd::domain::KeyIntentKind::PagePrev;
        ki.expectedPage = presentedKeyboard_.candidatePageNo;
        ki.expectedEditSeq = presentedKeyboard_.editSequence;
        dispatchKeyboardOutput(keyboard_.handleKey(ki));
        break;
      }
      case wd::domain::ActionId::KbNextPage: {
        wd::domain::KeyIntent ki{};
        ki.kind = wd::domain::KeyIntentKind::PageNext;
        ki.expectedPage = presentedKeyboard_.candidatePageNo;
        ki.expectedEditSeq = presentedKeyboard_.editSequence;
        dispatchKeyboardOutput(keyboard_.handleKey(ki));
        break;
      }
      case wd::domain::ActionId::KbCandidate0:
      case wd::domain::ActionId::KbCandidate1:
      case wd::domain::ActionId::KbCandidate2:
      case wd::domain::ActionId::KbCandidate3:
      case wd::domain::ActionId::KbCandidate4: {
        const std::uint32_t idx =
            static_cast<std::uint32_t>(action) -
            static_cast<std::uint32_t>(wd::domain::ActionId::KbCandidate0);
        // Use PRESENTED snapshot page/editSeq (fixes B01!).
        wd::domain::KeyIntent ki{};
        ki.kind = wd::domain::KeyIntentKind::SelectCandidate;
        ki.candidateIndex = idx;
        ki.expectedPage = presentedKeyboard_.candidatePageNo;
        ki.expectedEditSeq = presentedKeyboard_.editSequence;
        dispatchKeyboardOutput(keyboard_.handleKey(ki));
        break;
      }
      case wd::domain::ActionId::KbKey: {
        // Resolve key ONLY from the PRESENTED keyboard page (fixes B01!).
        const auto pageToUse = presentedKeyboard_.valid
                                   ? presentedKeyboard_.keyboardPage
                                   : keyboard_.page();
        if (auto kd = layoutEngine_.resolveKey(pageToUse, param)) {
          wd::domain::KeyIntent ki{};
          ki.kind = kd->kind;
          ki.textUtf8 = kd->textUtf8;
          dispatchKeyboardOutput(keyboard_.handleKey(ki));
        }
        break;
      }
      default:
        break;
    }
  }

  void dispatchKeyboardOutput(const wd::domain::KeyboardStateMachine::Output& out) {
    auto dispatchOneCommand = [&](const wd::domain::TextDispatchCommand& cmd) {
      switch (cmd.kind) {
        case wd::domain::TextDispatchKind::VrcChatboxSend: {
          const auto st = vrcOsc_.sendChatboxInput(
              cmd.textUtf8, true, cmd.playNotificationSfx, clock_.now());
          if (st == wd::app::VrcOscSendStatus::Sent) {
            keyboard_.onVrcSendCompleted(!cmd.textUtf8.empty());
          } else if (st == wd::app::VrcOscSendStatus::RateLimited) {
            keyboard_.setStatusHint("vrc_osc_rate_limited");
          } else {
            keyboard_.setStatusHint("vrc_osc_send_failed");
            lastErrorId_ = "vrc_osc_send_failed";
          }
          break;
        }
        case wd::domain::TextDispatchKind::VrcChatboxTyping:
          vrcOsc_.setTypingIndicator(cmd.typingActive, clock_.now());
          break;
        default: {
          auto rc = textCommitter_.commit(cmd, focusProbe_);
          if (rc.errorDomain != wd::domain::ErrorDomain::None) {
            lastErrorId_ = rc.operation;
          }
          break;
        }
      }
    };

    if (out.clearImeComposition) {
      ime_.clearComposition();
    }

    if (out.forwardToIme && ime_.isAvailable()) {
      const auto t0 = clock_.now();
      auto imeRes = ime_.processIntent(out.imeIntent);
      imeSampler_.pushMs(wd::domain::toMilliseconds(clock_.now() - t0));
      if (auto commitCmd = keyboard_.onImeResult(imeRes)) {
        dispatchOneCommand(*commitCmd);
      }
    }
    for (const auto& cmd : out.textCommands) {
      dispatchOneCommand(cmd);
    }
    const std::string prevLang = settings_.keyboard.language;
    const std::string nextLang = keyboard_.preferredChineseMode() ? "zh-Hans" : "en-US";
    if (nextLang != prevLang) {
      settings_.keyboard.language = nextLang;
      markSettingsDirty();  // Fixes Z05: toggling Chinese inside keyboard now persists!
    }
    keyboardDirty_ = true;
    settingsDirtyUi_ = true;
  }

  void markSettingsDirty() {
    settingsDirty_ = true;
    lastSettingsChange_ = clock_.now();
  }

  void markPanelDirty(wd::domain::PanelKind panel) {
    switch (panel) {
      case wd::domain::PanelKind::Watch: watchDirty_ = true; break;
      case wd::domain::PanelKind::Desktop: desktopDirtyChrome_ = true; break;
      case wd::domain::PanelKind::Keyboard: keyboardDirty_ = true; break;
      case wd::domain::PanelKind::VoiceIsland: voiceIslandDirty_ = true; break;
      case wd::domain::PanelKind::Settings: settingsDirtyUi_ = true; dashboardDirty_ = true; break;
      default: break;
    }
  }

  wd::domain::DesktopMapping buildCurrentDesktopMapping() const {
    wd::domain::DesktopMapping m{};
    if (!hasValidMonitor_ || activeMonitorIdx_ >= monitors_.size() || !presentedDesktop_.valid ||
        !presentedDesktop_.layout.contentRect.valid()) {
      return m;
    }
    m.sourceEpoch = presentedDesktop_.sourceEpoch;
    m.monitorBoundsPx = monitors_[activeMonitorIdx_].boundsPx;
    m.virtualDesktopPx = virtualDesktop_;
    m.logicalPanelSize = presentedDesktop_.layout.logicalSize;
    m.contentRectLogical = presentedDesktop_.layout.contentRect;
    m.inverseRotation = wd::domain::DisplayRotation::Deg0;
    m.valid = desktopFrameReady_ && !sourceLost_ && desktopLastSubmitOk_ &&
              presentedDesktop_.sourceEpoch == sourceEpoch_;
    return m;
  }

  void runVrTick() {
    const auto loopStart = clock_.now();
    const float dtSec = std::clamp(
        lastLoopStart_.count() > 0 ? static_cast<float>(wd::domain::toSeconds(loopStart - lastLoopStart_)) : 0.014f,
        0.0f, 0.1f);
    lastLoopStart_ = loopStart;

    if (keyboard_.outputTarget() == wd::domain::KeyboardOutputTarget::VrcOsc) {
      vrcOsc_.tick(loopStart);
    }

    if (voiceEngine_.isSessionOpen() || voiceIslandTrack_.isVisible()) {
      auto texts = voiceEngine_.pollCommittedTexts();
      for (const auto& txt : texts) {
        if (!txt.empty()) {
          dispatchKeyboardOutput(keyboard_.injectVoiceText(txt));
          keyboardDirty_ = true;
          voiceIslandDirty_ = true;
        }
      }
    }

    // 1. Poll OpenVR events even when locked/paused so QuitRequested is honored promptly (fixes H11!).
    for (const auto& ev : vr_.pollEvents(64)) {
      switch (ev.kind) {
        case wd::app::RuntimeEvent::Kind::QuitRequested:
          cancelInteraction("vr_quit");
          vr_.acknowledgeQuitExiting();
          flags_.quit.store(true, std::memory_order_release);
          return;
        case wd::app::RuntimeEvent::Kind::DashboardActivated:
          dashboardActive_ = true;
          dashboardDirty_ = true;
          cancelInteraction("dashboard_activated");
          closeVoiceIsland(true, false);
          sceneBlockGate_.reset();
          lastBlockDecision_ = {};
          resetAllMotionImmediate();
          overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
          overlays_.setVisible(wd::app::OverlaySlot::Desktop, false);
          overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
          overlays_.setVisible(wd::app::OverlaySlot::Settings, false);
          overlays_.setVisible(wd::app::OverlaySlot::Pointer, false);
          overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
          lastWatchVisibleSent_ = false;
          lastPointerVisibleSent_ = false;
          lastVoiceOverlayVisibleSent_ = false;
          vrcOsc_.setTypingIndicator(false, clock_.now());
          ime_.clearComposition();
          keyboard_.clearFocus();
          keyboardDirty_ = true;
          break;
        case wd::app::RuntimeEvent::Kind::DashboardDeactivated:
          dashboardActive_ = false;
          dashboardPressedAction_ = wd::domain::ActionId::None;
          dashboardPressedParam_ = 0;
          dashboardPressedRev_ = {};
          pointerRouter_.requireFreshRelease();
          if (!suspended_ && lastPoses_.hmdValid) {
            if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
              desktopFade_.show();
              overlays_.setVisible(wd::app::OverlaySlot::Desktop, true);
              lastDesktopOverlayVisibleSent_ = true;
            }
            if (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden) {
              keyboardFade_.show();
              overlays_.setVisible(wd::app::OverlaySlot::Keyboard, true);
              lastKeyboardOverlayVisibleSent_ = true;
            }
            if (settingsVisible_) {
              settingsFade_.show();
              overlays_.setVisible(wd::app::OverlaySlot::Settings, true);
              lastSettingsOverlayVisibleSent_ = true;
            }
          }
          break;
        case wd::app::RuntimeEvent::Kind::ActionBindingsChanged:
          actions_.resetBindingState();
          cancelInteraction("bindings_reloaded");
          break;
        case wd::app::RuntimeEvent::Kind::TrackedDeviceRoleChanged:
        case wd::app::RuntimeEvent::Kind::DeviceActivated:
        case wd::app::RuntimeEvent::Kind::DeviceDeactivated:
          applyWatchAnchorTransform();
          if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
            applyPreviewAnchorTransform();
          }
          break;
        case wd::app::RuntimeEvent::Kind::ChaperoneChanged:
          recallAllPanels();
          break;
        default:
          break;
      }
    }

    // 2. Check D3D device removal (fixes H11).
    std::int32_t removedReason = 0;
    if (renderer_.checkDeviceRemoved(removedReason)) {
      logger_.log(wd::app::LogLevel::Error, "graphics", "device removed hr=" + std::to_string(removedReason));
      cancelInteraction("device_removed");
      capture_.stop();
      renderer_.invalidateDesktopSourceCache();
      shutdownSession();
      waitCancellableMs(250);
      return;
    }

    // 3. High-priority session lock & tray commands
    if (flags_.sessionLocked.load()) {
      if (!suspended_) enterPause("session_locked");
      vr_.waitFrameSync(50);
      return;
    }
    if (flags_.togglePauseRequested.exchange(false)) {
      if (suspended_) resumeFromPause();
      else enterPause("tray_pause");
    }
    if (flags_.recallRequested.exchange(false)) {
      if (suspended_) resumeFromPause();
      recallAllPanels();
    }
    if (flags_.showSettingsRequested.exchange(false)) {
      if (suspended_) resumeFromPause();
      settingsVisible_ = true;
      positionSettingsInFrontOfHmd();
      overlays_.setVisible(wd::app::OverlaySlot::Settings, true);
      settingsDirtyUi_ = true;
    }
    if (flags_.displayChanged.exchange(false)) {
      // Cancel touch (OS already dropped it), explicitly release any held mouse buttons (fixes B04/B06!).
      inputBackend_.onSystemDisplayChange();
      cancelInteraction("display_change");
      refreshMonitors(false);
      if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
        openDesktop(desktopPlacement_);
      }
    }

    // 4. Poll Dashboard events EVEN WHEN PAUSED so headset recovery works (fixes H02 & D07!).
    for (const auto& dm : overlays_.pollDashboardEvents(32)) {
      // NEVER fall back to uncommitted settingsLayout_ (fixes D07!).
      if (!presentedDashboard_.valid) continue;
      auto hit = wd::ui::hitTestLayout(presentedDashboard_.layout, dm.uv, 1.0f);
      if (dm.kind == wd::app::DashboardMouseEvent::Kind::Down) {
        dashboardPressedAction_ = (hit && hit->valid() && hit->actionId != wd::domain::ActionId::None)
                                      ? hit->actionId
                                      : wd::domain::ActionId::None;
        dashboardPressedParam_ = (hit && hit->valid()) ? hit->controlParam : 0;
        dashboardPressedRev_ = presentedDashboard_.layout.revision;
        dashboardPressedSuspended_ = suspended_;
        dashboardDirty_ = true;
      } else if (dm.kind == wd::app::DashboardMouseEvent::Kind::Up) {
        const bool sameCtrl =
            hit && hit->valid() && hit->actionId != wd::domain::ActionId::None &&
            hit->actionId == dashboardPressedAction_ &&
            hit->controlParam == dashboardPressedParam_ &&
            presentedDashboard_.layout.revision == dashboardPressedRev_ &&
            suspended_ == dashboardPressedSuspended_;
        const auto fireAction = dashboardPressedAction_;
        const auto fireParam = dashboardPressedParam_;
        dashboardPressedAction_ = wd::domain::ActionId::None;
        dashboardPressedParam_ = 0;
        dashboardPressedRev_ = {};
        dashboardDirty_ = true;
        if (sameCtrl) {
          executeUiAction(fireAction, fireParam, true);
        }
      }
    }

    // Render Dashboard recovery screen if paused and dirty
    if (suspended_) {
      if (dashboardDirty_ || !presentedDashboard_.valid) {
        wd::app::SettingsViewModel svm{};
        svm.locale = settings_.locale;
        svm.versionText = WRISTDESK_VERSION;
        svm.suspended = true;
        svm.isDashboard = true;
        svm.pressedAction = dashboardPressedAction_;
        auto layout = layoutEngine_.buildSettingsLayout(svm, presentedDashboard_.layout.revision);
        assignPanelRevision(presentedDashboard_, layout);
        if (auto surf = renderer_.renderLayout(wd::app::OverlaySlot::Dashboard, layout, 1080, 690)) {
          if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::Dashboard, surf.value().texture)) {
            presentedDashboard_.interactionSig = wd::ui::computeInteractionSignature(layout);
            presentedDashboard_.layout = std::move(layout);
            presentedDashboard_.valid = true;
            dashboardDirty_ = false;
          }
        }
      }
      vr_.waitFrameSync(50);
      return;
    }

    // 5. Sample poses & check capture health UPFRONT BEFORE any input/repeat (fixes Z04!).
    lastPoses_ = vr_.samplePoses();
    if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
      const auto capStatus = capture_.status();
      if (capStatus.state == wd::app::CaptureStatus::State::Lost) {
        if (!sourceLost_) {
          cancelInteraction("capture_lost");
          renderer_.invalidateDesktopSourceCache();
          sourceLost_ = true;
          desktopFrameReady_ = false;
          desktopLastSubmitOk_ = false;
          desktopRetryCount_ = 0;
          desktopDirtyChrome_ = true;
        }
      } else if (capStatus.state == wd::app::CaptureStatus::State::Resizing) {
        cancelInteraction("capture_resizing");
        refreshMonitors(false);
        openDesktop(desktopPlacement_);
      }
    }

    const wd::domain::Hand wHand = settings_.watch.hand;
    const bool watchHandValid = (wHand == wd::domain::Hand::Right)
                                    ? lastPoses_.rightPoseValid
                                    : lastPoses_.leftPoseValid;
    const auto curCt = activeControllerType(wHand);
    const bool isAttachedWatch = (watchAnchorMode_ == wd::domain::WatchAnchorMode::AttachedLeft ||
                                  watchAnchorMode_ == wd::domain::WatchAnchorMode::AttachedRight);
    if (!curCt.empty() && isAttachedWatch) {
      const auto expectedKey = watchCalibrationKey(wHand);
      if (expectedKey != loadedWatchCalibKey_) {
        applyWatchAnchorTransform();
      }
    }
    if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview && !curCt.empty()) {
      const auto expectedKey = watchCalibrationKey(wHand);
      if (expectedKey != loadedPreviewCalibKey_) {
        applyPreviewAnchorTransform();
      }
    }
    if (isAttachedWatch && watchHandValid && !grabbingAttachedWatch_) {
      const auto& handPose = (wHand == wd::domain::Hand::Right)
                                 ? lastPoses_.rightControllerPose
                                 : lastPoses_.leftControllerPose;
      worldFromWatch_ = wd::domain::compose(handPose, watchLocalFromHand_);
    }

    // Floating or Calibrating watch stays visible even if wearing hand disconnects! (fixes H05/D06)
    const bool isFloatingOrCalib = (watchAnchorMode_ == wd::domain::WatchAnchorMode::Floating ||
                                    watchAnchorMode_ == wd::domain::WatchAnchorMode::Calibrating);
    const bool keepWatch = isFloatingOrCalib || (grab_.active() && grabPanel_ == wd::domain::PanelKind::Watch);
    if (!lastPoses_.hmdValid &&
        (lastWatchVisibleSent_ || lastDesktopOverlayVisibleSent_ ||
         lastKeyboardOverlayVisibleSent_ || lastSettingsOverlayVisibleSent_ ||
         lastVoiceOverlayVisibleSent_)) {
      resetAllMotionImmediate();
      overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
      overlays_.setVisible(wd::app::OverlaySlot::Desktop, false);
      overlays_.setVisible(wd::app::OverlaySlot::Keyboard, false);
      overlays_.setVisible(wd::app::OverlaySlot::Settings, false);
      overlays_.setVisible(wd::app::OverlaySlot::Pointer, false);
      overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
      lastWatchVisibleSent_ = false;
      lastPointerVisibleSent_ = false;
      lastVoiceOverlayVisibleSent_ = false;
    }

    const bool watchFacingVisible =
        lastPoses_.hmdValid &&
        !dashboardActive_ &&
        !suspended_ &&
        (isFloatingOrCalib || watchHandValid) &&
        desktopPlacement_ != wd::domain::DesktopPlacement::WristPreview &&
        facingGate_.update(worldFromWatch_, lastPoses_.hmdPose, loopStart, keepWatch);
    if (watchFacingVisible) {
      if (!lastWatchVisibleSent_) {
        watchFade_.show();
        if (overlays_.setVisible(wd::app::OverlaySlot::Watch, true)) {
          lastWatchVisibleSent_ = true;
        }
      }
    } else if (lastWatchVisibleSent_) {
      if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview || !lastPoses_.hmdValid) {
        watchFade_.hideImmediate();
        watchAnim_.resetImmediate();
        overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
        lastWatchVisibleSent_ = false;
      } else {
        watchFade_.hideAnimated();
        if (!watchFade_.isOverlayVisible()) {
          watchAnim_.resetImmediate();
          overlays_.setVisible(wd::app::OverlaySlot::Watch, false);
          lastWatchVisibleSent_ = false;
        }
      }
    }

    // 6. Actions + per-hand long-press 0.8s recall gesture (fixes H06 & D07!).
    const bool panelActive = !dashboardActive_ && lastPoses_.hmdValid &&
                             (watchFacingVisible ||
                              desktopPlacement_ != wd::domain::DesktopPlacement::Hidden ||
                              keyboard_.phase() != wd::domain::KeyboardPhase::Hidden ||
                              voiceIslandTrack_.isVisible() ||
                              settingsVisible_);
    const auto af = actions_.update(
        panelActive || lastBlockDecision_.keepPanelSetActive(),
        lastPoses_,
        lastBlockDecision_.blockLeft,
        lastBlockDecision_.blockRight,
        lastBlockDecision_.blockScrollRight);

    auto updateRecallHand = [&](bool held, bool& active, bool& fired, wd::domain::TimePoint& since) {
      if (held) {
        if (!active) {
          active = true;
          fired = false;
          since = loopStart;
        } else if (!fired && wd::domain::toMilliseconds(loopStart - since) >= 800.0) {
          fired = true;
          recallAllPanels();
        }
      } else {
        active = false;
        fired = false;
      }
    };
    updateRecallHand(af.recallHeldLeft, recallLeftActive_, recallLeftFired_, recallLeftSince_);
    updateRecallHand(af.recallHeldRight, recallRightActive_, recallRightFired_, recallRightSince_);

    // 7. Hit-test ONLY against PRESENTED layouts (fixes B01, Z03, D03!).
    std::vector<wd::ui::PanelHitCandidate> hitList;
    hitList.reserve(5);
    if (voiceIslandOpen_ && voiceIslandTrack_.isVisible() && presentedVoiceIsland_.valid &&
        keyboard_.phase() != wd::domain::KeyboardPhase::Hidden) {
      const float vh = lastVoiceWidthMeters_ *
                       (presentedVoiceIsland_.layout.logicalSize.y /
                        std::max(1.0f, presentedVoiceIsland_.layout.logicalSize.x));
      hitList.push_back({&presentedVoiceIsland_.layout, worldFromVoiceIsland_, lastVoiceWidthMeters_, vh, 45u});
    }
    if (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden && presentedKeyboard_.valid) {
      const float kh = settings_.keyboard.widthMeters *
                       (presentedKeyboard_.layout.logicalSize.y /
                        std::max(1.0f, presentedKeyboard_.layout.logicalSize.x));
      hitList.push_back({&presentedKeyboard_.layout, worldFromKeyboard_, settings_.keyboard.widthMeters, kh, 40});
    }
    if (settingsVisible_ && presentedSettings_.valid) {
      hitList.push_back({&presentedSettings_.layout, worldFromSettings_, 0.72f, 0.46f, 30});
    }
    if (watchFacingVisible && presentedWatch_.valid) {
      hitList.push_back({&presentedWatch_.layout, worldFromWatch_, settings_.watch.widthMeters,
                         settings_.watch.widthMeters * (277.0f / 528.0f), 20});
    }
    // Derive preview pose separately (sharing transient pose during grab, fixes H07 & D02!).
    wd::domain::Pose effectiveDesktopPose = lastWorldDesktopPose_;
    float effectiveDesktopW = settings_.desktop.widthMeters;
    const bool previewHandOk = (desktopPlacement_ != wd::domain::DesktopPlacement::WristPreview) || watchHandValid;
    if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden && presentedDesktop_.valid && previewHandOk) {
      if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
        if (previewTransientPose_) {
          effectiveDesktopPose = *previewTransientPose_;
        } else {
          const auto& hp = (settings_.watch.hand == wd::domain::Hand::Right)
                               ? lastPoses_.rightControllerPose
                               : lastPoses_.leftControllerPose;
          effectiveDesktopPose = wd::domain::compose(hp, previewLocalFromHand_);
        }
        effectiveDesktopW = settings_.watch.previewWidthMeters;
      }
      const float dh = effectiveDesktopW *
                       (presentedDesktop_.layout.logicalSize.y /
                        std::max(1.0f, presentedDesktop_.layout.logicalSize.x));
      hitList.push_back({&presentedDesktop_.layout, effectiveDesktopPose, effectiveDesktopW, dh, 10});
    }

    const auto leftHit = (af.left.poseValid && !hitList.empty())
                             ? wd::ui::hitTestPanels(hitList, af.left.aimRay)
                             : std::nullopt;
    const auto rightHit = (af.right.poseValid && !hitList.empty())
                              ? wd::ui::hitTestPanels(hitList, af.right.aimRay)
                              : std::nullopt;

    wd::domain::PointerRouter::Context pctx{};
    // Z04: HMD invalidation immediately stops new Downs & releases active interaction!
    pctx.interactiveAllowed = !dashboardActive_ && !suspended_ && lastPoses_.hmdValid;
    pctx.viewOnly = settings_.interaction.viewOnly;
    // Strict interactiveReady gate (fixes B02 & Z04!)
    const auto curCapState = (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden)
                                 ? capture_.status().state
                                 : wd::app::CaptureStatus::State::Stopped;
    pctx.desktopFrameReady = desktopFrameReady_ && !sourceLost_ && desktopLastSubmitOk_ &&
                             curCapState != wd::app::CaptureStatus::State::Lost &&
                             curCapState != wd::app::CaptureStatus::State::Resizing &&
                             previewHandOk &&
                             presentedDesktop_.valid &&
                             presentedDesktop_.sourceEpoch == sourceEpoch_ &&
                             renderer_.hasValidDesktopCache(sourceEpoch_);
    pctx.allowPreviewInput = settings_.watch.allowPreviewInput;
    pctx.desktopIsPreview = (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview);
    // D06: Floating/Calibrating watch can be operated by either hand (including original wearing hand).
    pctx.watchHand = isFloatingOrCalib ? wd::domain::Hand::None : settings_.watch.hand;
    pctx.inputMode = settings_.desktop.inputMode;
    pctx.currentSourceEpoch = sourceEpoch_;
    pctx.dashboardActive = dashboardActive_;
    pctx.suspended = suspended_;

    const auto stepRes = pointerRouter_.step(pctx, af.left, af.right, leftHit, rightHit);

    const wd::domain::Hand effectiveWatchHand = pctx.watchHand;
    const bool leftHoveringPanel =
        leftHit.has_value() && leftHit->occludes() &&
        !(leftHit->panel == wd::domain::PanelKind::Watch && effectiveWatchHand == wd::domain::Hand::Left);
    const bool rightHoveringPanel =
        rightHit.has_value() && rightHit->occludes() &&
        !(rightHit->panel == wd::domain::PanelKind::Watch && effectiveWatchHand == wd::domain::Hand::Right);
    const bool hoveringDesktopContent =
        (leftHoveringPanel && leftHit->valid() && leftHit->controlKind == wd::domain::ControlKind::DesktopContent) ||
        (rightHoveringPanel && rightHit->valid() && rightHit->controlKind == wd::domain::ControlKind::DesktopContent);

    wd::domain::SceneInputBlockGate::Input blockIn{};
    blockIn.now = loopStart;
    blockIn.runtimeActive = !dashboardActive_ && !suspended_ && lastPoses_.hmdValid;
    blockIn.panelVisible = panelActive;
    blockIn.leftHovering = leftHoveringPanel;
    blockIn.rightHovering = rightHoveringPanel;
    blockIn.hoveringDesktopContent = hoveringDesktopContent;
    blockIn.grabActive = (stepRes.phase == wd::domain::PointerPhase::GrabPanel);
    blockIn.ownerHand = stepRes.ownerHand;
    blockIn.leftButtonsHeld = af.left.selectDown || af.left.grabDown || af.left.secondaryDown;
    blockIn.rightButtonsHeld = af.right.selectDown || af.right.grabDown || af.right.secondaryDown || af.right.textSelectDown;

    const auto nextBlock = sceneBlockGate_.update(blockIn);
    if (nextBlock.blockLeft != lastBlockDecision_.blockLeft ||
        nextBlock.blockRight != lastBlockDecision_.blockRight ||
        nextBlock.blockScrollRight != lastBlockDecision_.blockScrollRight) {
      std::ostringstream oss;
      oss << "scene_block left=" << (nextBlock.blockLeft ? 1 : 0)
          << " right=" << (nextBlock.blockRight ? 1 : 0)
          << " scrollRight=" << (nextBlock.blockScrollRight ? 1 : 0)
          << " hoverDesk=" << (hoveringDesktopContent ? 1 : 0)
          << " panelVis=" << (panelActive ? 1 : 0);
      logger_.log(wd::app::LogLevel::Info, "input", oss.str());
    }
    lastBlockDecision_ = nextBlock;

    // D01: Backspace hold-repeat MUST be gated on activePress hitting the exact Backspace key!
    if (keyboard_.backspaceHeld()) {
      const bool isKbBsHeld =
          pressedPanel_ == wd::domain::PanelKind::Keyboard &&
          pressedAction_ == wd::domain::ActionId::KbKey &&
          stepRes.activeHit.has_value() && stepRes.activeHit->valid() &&
          stepRes.activeHit->panel == wd::domain::PanelKind::Keyboard &&
          stepRes.activeHit->actionId == wd::domain::ActionId::KbKey &&
          stepRes.activeHit->controlParam == pressedParam_;
      const bool isVoiceBsHeld =
          pressedPanel_ == wd::domain::PanelKind::VoiceIsland &&
          pressedAction_ == wd::domain::ActionId::VoiceBackspace &&
          stepRes.activeHit.has_value() && stepRes.activeHit->valid() &&
          stepRes.activeHit->panel == wd::domain::PanelKind::VoiceIsland &&
          stepRes.activeHit->actionId == wd::domain::ActionId::VoiceBackspace;
      const bool hasBsTarget =
          (keyboard_.outputTarget() == wd::domain::KeyboardOutputTarget::VrcOsc) ||
          keyboard_.focusTicket().has_value();
      const bool stillOnBackspace =
          lastPoses_.hmdValid && !dashboardActive_ && !suspended_ &&
          stepRes.phase == wd::domain::PointerPhase::PressUi &&
          (isKbBsHeld || isVoiceBsHeld) &&
          hasBsTarget;
      if (!stillOnBackspace) {
        keyboard_.endBackspaceHold();
      } else if (keyboard_.tickBackspaceHold(loopStart)) {
        wd::domain::KeyIntent bs{wd::domain::KeyIntentKind::Backspace};
        dispatchKeyboardOutput(keyboard_.handleKey(bs));
      }
    }

    // 8. Update hover pointer ring using ACTIVE panel geometry (fixes H07 & M01!).
    auto isPanelDraggable = [&](wd::domain::PanelKind p) -> bool {
      switch (p) {
        case wd::domain::PanelKind::Desktop:
        case wd::domain::PanelKind::Keyboard:
        case wd::domain::PanelKind::Settings:
        case wd::domain::PanelKind::Watch:
          return true;
        default:
          return false;
      }
    };

    const auto& ptrHit = stepRes.activeHit ? stepRes.activeHit : stepRes.hoverHit;
    const bool wantPtrVis = ptrHit.has_value() && ptrHit->occludes();
    if (wantPtrVis) {
      const wd::domain::PanelKind newDraggablePanel =
          isPanelDraggable(ptrHit->panel) ? ptrHit->panel : wd::domain::PanelKind::None;
      if (newDraggablePanel != hoveredDraggablePanel_) {
        markPanelDirty(hoveredDraggablePanel_);
        hoveredDraggablePanel_ = newDraggablePanel;
        markPanelDirty(hoveredDraggablePanel_);
      }
      const wd::domain::PanelKind newGrabberPanel =
          (ptrHit->valid() && ptrHit->controlKind == wd::domain::ControlKind::GrabHandle)
              ? ptrHit->panel
              : wd::domain::PanelKind::None;
      if (newGrabberPanel != hoveredGrabberPanel_) {
        markPanelDirty(hoveredGrabberPanel_);
        hoveredGrabberPanel_ = newGrabberPanel;
        markPanelDirty(hoveredGrabberPanel_);
      }
      const wd::domain::ActionId nextHoverAction =
          ptrHit->valid() ? ptrHit->actionId : wd::domain::ActionId::None;
      const std::uint32_t nextHoverParam = ptrHit->valid() ? ptrHit->controlParam : 0u;
      if (ptrHit->panel != hoveredPanel_ || nextHoverAction != hoveredAction_ ||
          nextHoverParam != hoveredParam_) {
        markPanelDirty(hoveredPanel_);
        hoveredPanel_ = ptrHit->panel;
        hoveredAction_ = nextHoverAction;
        hoveredParam_ = nextHoverParam;
        markPanelDirty(hoveredPanel_);
      }

      wd::domain::Pose targetPanelPose = effectiveDesktopPose;
      float pw = effectiveDesktopW;
      float ph = pw * (presentedDesktop_.layout.logicalSize.y /
                       std::max(1.0f, presentedDesktop_.layout.logicalSize.x));
      if (ptrHit->panel == wd::domain::PanelKind::Watch) {
        targetPanelPose = worldFromWatch_;
        pw = settings_.watch.widthMeters;
        ph = pw * (277.0f / 528.0f);
      } else if (ptrHit->panel == wd::domain::PanelKind::Keyboard) {
        targetPanelPose = worldFromKeyboard_;
        pw = settings_.keyboard.widthMeters;
        ph = pw * (presentedKeyboard_.layout.logicalSize.y /
                   std::max(1.0f, presentedKeyboard_.layout.logicalSize.x));
      } else if (ptrHit->panel == wd::domain::PanelKind::VoiceIsland) {
        targetPanelPose = worldFromVoiceIsland_;
        pw = lastVoiceWidthMeters_;
        ph = pw * (presentedVoiceIsland_.layout.logicalSize.y /
                   std::max(1.0f, presentedVoiceIsland_.layout.logicalSize.x));
      } else if (ptrHit->panel == wd::domain::PanelKind::Settings) {
        targetPanelPose = worldFromSettings_;
        pw = 0.72f;
        ph = 0.46f;
      }

      const wd::domain::Vec3 localPt{
          (ptrHit->panelUv.x - 0.5f) * pw,
          (0.5f - ptrHit->panelUv.y) * ph,
          0.002f};
      wd::domain::Pose ptrPose{wd::domain::transformPoint(targetPanelPose, localPt), targetPanelPose.rotation};
      overlays_.setTransformAbsolute(wd::app::OverlaySlot::Pointer, ptrPose);

      const bool wantSolid = (stepRes.phase == wd::domain::PointerPhase::PressUi ||
                              stepRes.phase == wd::domain::PointerPhase::TouchContact ||
                              stepRes.phase == wd::domain::PointerPhase::MouseDrag ||
                              stepRes.phase == wd::domain::PointerPhase::GrabPanel);
      if (wantSolid != pointerShowingPressed_) {
        auto* tex = wantSolid ? pointerPressedTex_ : pointerIdleTex_;
        if (tex) overlays_.submitD3D11Texture(wd::app::OverlaySlot::Pointer, tex);
        pointerShowingPressed_ = wantSolid;
      }
    } else {
      if (hoveredDraggablePanel_ != wd::domain::PanelKind::None) {
        markPanelDirty(hoveredDraggablePanel_);
        hoveredDraggablePanel_ = wd::domain::PanelKind::None;
      }
      if (hoveredGrabberPanel_ != wd::domain::PanelKind::None) {
        markPanelDirty(hoveredGrabberPanel_);
        hoveredGrabberPanel_ = wd::domain::PanelKind::None;
      }
      if (hoveredPanel_ != wd::domain::PanelKind::None) {
        markPanelDirty(hoveredPanel_);
        hoveredPanel_ = wd::domain::PanelKind::None;
        hoveredAction_ = wd::domain::ActionId::None;
        hoveredParam_ = 0;
      }
    }
    if (wantPtrVis != lastPointerVisibleSent_) {
      overlays_.setVisible(wd::app::OverlaySlot::Pointer, wantPtrVis);
      lastPointerVisibleSent_ = wantPtrVis;
    }

    // 9. Execute routed commands with transaction abort & receipt verification (fixes Z02, D01, D02, D06!).
    std::uint64_t failedTxId = 0;
    bool needDeferredCancel = false;
    const char* deferredCancelReason = nullptr;
    bool hadWheelCmd = false;

    for (const auto& cmd : stepRes.commands) {
      const bool isCleanupCmd =
          (cmd.kind == wd::domain::InputCommandKind::TouchCancel ||
           cmd.kind == wd::domain::InputCommandKind::MouseButtonUp ||
           cmd.kind == wd::domain::InputCommandKind::ReleaseAll ||
           cmd.kind == wd::domain::InputCommandKind::UiCancel ||
           cmd.kind == wd::domain::InputCommandKind::GrabCancel);
      if (failedTxId != 0 && cmd.transactionId == failedTxId && !isCleanupCmd) {
        continue;  // Abort remaining new inputs in the failed transaction! (fixes Z02!)
      }
      if (needDeferredCancel && !isCleanupCmd) {
        continue;
      }

      if (cmd.emitHaptic && settings_.interaction.haptics) {
        actions_.triggerHaptic(cmd.hand, 0.018f, 160.0f, 0.45f);
      }
      switch (cmd.kind) {
        case wd::domain::InputCommandKind::UiPress:
          pressedPanel_ = cmd.panel;
          pressedAction_ = cmd.actionId;
          pressedParam_ = cmd.controlParam;
          if (cmd.panel == wd::domain::PanelKind::Keyboard && cmd.actionId == wd::domain::ActionId::KbKey) {
            if (auto kd = layoutEngine_.resolveKey(presentedKeyboard_.keyboardPage, cmd.controlParam)) {
              if (kd->kind == wd::domain::KeyIntentKind::Backspace) {
                keyboard_.beginBackspaceHold(loopStart);
              }
            }
          } else if (cmd.panel == wd::domain::PanelKind::VoiceIsland &&
                     cmd.actionId == wd::domain::ActionId::VoiceBackspace) {
            keyboard_.beginBackspaceHold(loopStart);
          }
          markPanelDirty(cmd.panel);
          break;

        case wd::domain::InputCommandKind::UiRelease: {
          const bool isKbBs =
              (cmd.panel == wd::domain::PanelKind::Keyboard &&
               cmd.actionId == wd::domain::ActionId::KbKey);
          const bool isVoiceBs =
              (cmd.panel == wd::domain::PanelKind::VoiceIsland &&
               cmd.actionId == wd::domain::ActionId::VoiceBackspace);
          const bool wasBackspaceRepeated =
              (isKbBs || isVoiceBs) && keyboard_.backspaceRepeated();
          pressedPanel_ = wd::domain::PanelKind::None;
          pressedAction_ = wd::domain::ActionId::None;
          pressedParam_ = 0;
          keyboard_.endBackspaceHold();
          if (isVoiceBs) {
            if (cmd.insideControl && !wasBackspaceRepeated) {
              dispatchKeyboardOutput(keyboard_.handleKey({wd::domain::KeyIntentKind::Backspace}));
            }
          } else if (cmd.insideControl && !wasBackspaceRepeated) {
            // Suppress duplicate short-press delete after hold repeat already fired (fixes D01!).
            executeUiAction(cmd.actionId, cmd.controlParam, false);
          }
          markPanelDirty(cmd.panel);
          break;
        }

        case wd::domain::InputCommandKind::UiCancel:
          pressedPanel_ = wd::domain::PanelKind::None;
          pressedAction_ = wd::domain::ActionId::None;
          pressedParam_ = 0;
          keyboard_.endBackspaceHold();
          markPanelDirty(cmd.panel);
          break;

        case wd::domain::InputCommandKind::GrabBegin: {
          grabPanel_ = cmd.panel;
          if (cmd.panel == wd::domain::PanelKind::Desktop) desktopPoseSpring_.cancel();
          else if (cmd.panel == wd::domain::PanelKind::Keyboard) keyboardPoseSpring_.cancel();
          else if (cmd.panel == wd::domain::PanelKind::Settings) settingsPoseSpring_.cancel();
          markPanelDirty(cmd.panel);
          const auto& hp = (cmd.hand == wd::domain::Hand::Right)
                               ? lastPoses_.rightControllerPose
                               : lastPoses_.leftControllerPose;
          if (cmd.panel == wd::domain::PanelKind::Desktop) {
            // Save layered world + preview backup (fixes D02!).
            desktopGrabBackup_.valid = true;
            desktopGrabBackup_.placement = desktopPlacement_;
            desktopGrabBackup_.worldPose = lastWorldDesktopPose_;
            desktopGrabBackup_.hasWorldPose = hasDesktopWorldPose_;
            desktopGrabBackup_.worldWidthMeters = settings_.desktop.widthMeters;
            desktopGrabBackup_.watchHand = settings_.watch.hand;
            desktopGrabBackup_.previewWidthMeters = settings_.watch.previewWidthMeters;
            previewOrigLocalBeforeGrab_ = previewLocalFromHand_;
            desktopGrabBackup_.previewLocal = previewLocalFromHand_;
            desktopGrabBackup_.captureIntervalMs = effectiveCaptureIntervalMs();
            grab_.begin(cmd.hand, hp, effectiveDesktopPose, effectiveDesktopW,
                        currentDesktopAspect(), cmd.panelUv, watchAnchorMode_, desktopPlacement_);
            previewTransientPose_.reset();
          } else if (cmd.panel == wd::domain::PanelKind::Keyboard) {
            grab_.begin(cmd.hand, hp, worldFromKeyboard_, settings_.keyboard.widthMeters,
                        currentKeyboardAspect(), cmd.panelUv);
          } else if (cmd.panel == wd::domain::PanelKind::Watch) {
            watchOrigLocalBeforeGrab_ = watchLocalFromHand_;
            grab_.begin(cmd.hand, hp, worldFromWatch_, settings_.watch.widthMeters,
                        277.0f / 528.0f, cmd.panelUv, watchAnchorMode_);
            grabbingAttachedWatch_ = (watchAnchorMode_ == wd::domain::WatchAnchorMode::AttachedLeft ||
                                      watchAnchorMode_ == wd::domain::WatchAnchorMode::AttachedRight);
            snapGate_.reset();
          } else if (cmd.panel == wd::domain::PanelKind::Settings) {
            grab_.begin(cmd.hand, hp, worldFromSettings_, 0.72f, 460.0f / 720.0f, cmd.panelUv);
          }
          break;
        }

        case wd::domain::InputCommandKind::GrabUpdate: {
          const auto& hp = (cmd.hand == wd::domain::Hand::Right)
                               ? lastPoses_.rightControllerPose
                               : lastPoses_.leftControllerPose;
          wd::domain::PanelSizeLimits lim{};
          if (grabPanel_ == wd::domain::PanelKind::Desktop &&
              desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
            lim.minWidth = 0.14f;
            lim.maxWidth = 0.45f;
          } else if (grabPanel_ == wd::domain::PanelKind::Keyboard) {
            lim.minWidth = 0.50f;
            lim.maxWidth = 1.40f;
          } else if (grabPanel_ == wd::domain::PanelKind::Watch) {
            lim.minWidth = 0.10f;
            lim.maxWidth = 0.24f;
          }
          const float curW = (grabPanel_ == wd::domain::PanelKind::Desktop)
                                 ? (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview
                                        ? settings_.watch.previewWidthMeters
                                        : settings_.desktop.widthMeters)
                             : (grabPanel_ == wd::domain::PanelKind::Keyboard) ? settings_.keyboard.widthMeters
                             : (grabPanel_ == wd::domain::PanelKind::Watch) ? settings_.watch.widthMeters
                                                                            : 0.72f;
          if (auto upd = grab_.update(hp, cmd.axis, dtSec, lastPoses_.hmdPose.position, lim, curW)) {
            if (grabPanel_ == wd::domain::PanelKind::Desktop) {
              // Free drag & scale anywhere around hand/wrist/forearm (0.45m envelope), matching Watch.
              if (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
                settings_.watch.previewWidthMeters = upd->widthMeters;
                overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, upd->widthMeters);
                const auto wH = settings_.watch.hand;
                const bool wValid = (wH == wd::domain::Hand::Right) ? lastPoses_.rightPoseValid
                                                                    : lastPoses_.leftPoseValid;
                wd::domain::Pose nextPreviewWorld = upd->worldFromPanel;
                if (wValid) {
                  const auto& anchorHand = (wH == wd::domain::Hand::Right)
                                               ? lastPoses_.rightControllerPose
                                               : lastPoses_.leftControllerPose;
                  const auto local = wd::domain::compose(wd::domain::rigidInverse(anchorHand), upd->worldFromPanel);
                  if (auto clamped = wd::domain::clampWatchArmOffset(local, 0.45f)) {
                    nextPreviewWorld = wd::domain::compose(anchorHand, *clamped);
                  }
                }
                previewTransientPose_ = nextPreviewWorld;
                overlays_.setTransformAbsolute(wd::app::OverlaySlot::Desktop, nextPreviewWorld);
              } else {
                lastWorldDesktopPose_ = upd->worldFromPanel;
                hasDesktopWorldPose_ = true;
                settings_.desktop.widthMeters = upd->widthMeters;
                overlays_.setTransformAbsolute(wd::app::OverlaySlot::Desktop, lastWorldDesktopPose_);
                overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, upd->widthMeters);
              }
            } else if (grabPanel_ == wd::domain::PanelKind::Keyboard) {
              worldFromKeyboard_ = upd->worldFromPanel;
              settings_.keyboard.widthMeters = upd->widthMeters;
              overlays_.setTransformAbsolute(wd::app::OverlaySlot::Keyboard, worldFromKeyboard_);
              overlays_.setWidthMeters(wd::app::OverlaySlot::Keyboard, upd->widthMeters);
            } else if (grabPanel_ == wd::domain::PanelKind::Watch) {
              settings_.watch.widthMeters = upd->widthMeters;
              overlays_.setWidthMeters(wd::app::OverlaySlot::Watch, upd->widthMeters);
              if (grabbingAttachedWatch_) {
                // Free drag anywhere around hand/wrist/forearm (0.45m envelope), preserving user orientation.
                const auto wH = settings_.watch.hand;
                const bool wValid = (wH == wd::domain::Hand::Right) ? lastPoses_.rightPoseValid
                                                                    : lastPoses_.leftPoseValid;
                if (wValid) {
                  const auto& anchorHand = (wH == wd::domain::Hand::Right)
                                               ? lastPoses_.rightControllerPose
                                               : lastPoses_.leftControllerPose;
                  const auto local = wd::domain::compose(wd::domain::rigidInverse(anchorHand), upd->worldFromPanel);
                  if (auto clamped = wd::domain::clampWatchArmOffset(local, 0.45f)) {
                    worldFromWatch_ = wd::domain::compose(anchorHand, *clamped);
                  } else {
                    worldFromWatch_ = upd->worldFromPanel;
                  }
                } else {
                  worldFromWatch_ = upd->worldFromPanel;
                }
                overlays_.setTransformAbsolute(wd::app::OverlaySlot::Watch, worldFromWatch_);
              } else {
                worldFromWatch_ = upd->worldFromPanel;
                overlays_.setTransformAbsolute(wd::app::OverlaySlot::Watch, worldFromWatch_);
              }
            } else if (grabPanel_ == wd::domain::PanelKind::Settings) {
              worldFromSettings_ = upd->worldFromPanel;
              overlays_.setTransformAbsolute(wd::app::OverlaySlot::Settings, worldFromSettings_);
            }
          }
          break;
        }

        case wd::domain::InputCommandKind::GrabEnd:
          if (grabPanel_ == wd::domain::PanelKind::Desktop &&
              desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview) {
            const auto wH = desktopGrabBackup_.valid ? desktopGrabBackup_.watchHand : settings_.watch.hand;
            const bool wValid = (wH == wd::domain::Hand::Right) ? lastPoses_.rightPoseValid
                                                                : lastPoses_.leftPoseValid;
            if (previewTransientPose_ && wValid) {
              const auto& anchorHand = (wH == wd::domain::Hand::Right)
                                           ? lastPoses_.rightControllerPose
                                           : lastPoses_.leftControllerPose;
              const auto local = wd::domain::compose(wd::domain::rigidInverse(anchorHand), *previewTransientPose_);
              if (auto clamped = wd::domain::clampWatchArmOffset(local, 0.45f)) {
                previewLocalFromHand_ = *clamped;
                const auto key = watchCalibrationKey(wH);
                settings_.watch.previewCalibrationByController[key] = {previewLocalFromHand_, 1};
                loadedPreviewCalibKey_ = key;
              }
            }
            previewTransientPose_.reset();
            overlays_.setWidthMeters(wd::app::OverlaySlot::Desktop, settings_.watch.previewWidthMeters);
            overlays_.setTransformDeviceRelative(wd::app::OverlaySlot::Desktop, wH, previewLocalFromHand_);
          } else if (grabPanel_ == wd::domain::PanelKind::Watch) {
            if (watchAnchorMode_ != wd::domain::WatchAnchorMode::Calibrating) {
              const auto wH = settings_.watch.hand;
              const bool wValid = (wH == wd::domain::Hand::Right) ? lastPoses_.rightPoseValid
                                                                  : lastPoses_.leftPoseValid;
              if (wValid) {
                const auto& anchorHand = (wH == wd::domain::Hand::Right)
                                             ? lastPoses_.rightControllerPose
                                             : lastPoses_.leftControllerPose;
                const auto local = wd::domain::compose(wd::domain::rigidInverse(anchorHand), worldFromWatch_);
                if (grabbingAttachedWatch_) {
                  if (auto clamped = wd::domain::clampWatchArmOffset(local, 0.45f)) {
                    watchLocalFromHand_ = *clamped;
                    const auto key = watchCalibrationKey(wH);
                    settings_.watch.calibrationByController[key] = {watchLocalFromHand_, 1};
                    loadedWatchCalibKey_ = key;
                    markSettingsDirty();
                  }
                  watchAnchorMode_ = (wH == wd::domain::Hand::Right)
                                         ? wd::domain::WatchAnchorMode::AttachedRight
                                         : wd::domain::WatchAnchorMode::AttachedLeft;
                  overlays_.setTransformDeviceRelative(wd::app::OverlaySlot::Watch, wH, watchLocalFromHand_);
                } else if (watchAnchorMode_ == wd::domain::WatchAnchorMode::Floating &&
                           wd::domain::isValidCalibrationPose(local)) {
                  watchLocalFromHand_ = wd::domain::normalizePose(local);
                  const auto key = watchCalibrationKey(wH);
                  settings_.watch.calibrationByController[key] = {watchLocalFromHand_, 1};
                  loadedWatchCalibKey_ = key;
                  watchAnchorMode_ = (wH == wd::domain::Hand::Right)
                                         ? wd::domain::WatchAnchorMode::AttachedRight
                                         : wd::domain::WatchAnchorMode::AttachedLeft;
                  markSettingsDirty();
                  overlays_.setTransformDeviceRelative(wd::app::OverlaySlot::Watch, wH, watchLocalFromHand_);
                  settingsDirtyUi_ = true;
                }
              } else if (grabbingAttachedWatch_) {
                applyWatchAnchorTransform();
              }
            }
            grabbingAttachedWatch_ = false;
            markPanelDirty(wd::domain::PanelKind::Watch);
          }
          desktopGrabBackup_ = {};
          grab_.end();
          markPanelDirty(grabPanel_);
          grabPanel_ = wd::domain::PanelKind::None;
          if (watchAnchorMode_ != wd::domain::WatchAnchorMode::Calibrating) {
            markSettingsDirty();
          }
          break;

        case wd::domain::InputCommandKind::GrabCancel:
          markPanelDirty(grabPanel_);
          restoreGrabSnapshot();
          break;

        case wd::domain::InputCommandKind::TouchDown: {
          const auto capSt = capture_.status().state;
          if (capSt == wd::app::CaptureStatus::State::Lost ||
              capSt == wd::app::CaptureStatus::State::Resizing ||
              !lastPoses_.hmdValid) {
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "source_invalid_at_down";
            break;
          }
          auto pt = wd::domain::mapPanelUvToDesktop(buildCurrentDesktopMapping(), cmd.panelUv, false);
          if (!pt) {
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "touch_map_failed";
            break;
          }
          lastTouchPxX_ = pt->screenX;
          lastTouchPxY_ = pt->screenY;
          auto rc = inputBackend_.touchDown(pt->screenX, pt->screenY);
          if (rc.errorDomain != wd::domain::ErrorDomain::None || rc.succeeded != 1) {
            logger_.log(wd::app::LogLevel::Warn, "input",
                        "touchDown failed op=" + rc.operation +
                            " err=" + std::to_string(rc.nativeError) +
                            " pt=(" + std::to_string(pt->screenX) + "," + std::to_string(pt->screenY) + ")");
            lastErrorId_ = "touch_down";
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "touch_down_failed";
            settingsDirtyUi_ = true;
            desktopDirtyChrome_ = true;
          }
          break;
        }

        case wd::domain::InputCommandKind::TouchMove: {
          if (auto pt = wd::domain::mapPanelUvToDesktop(buildCurrentDesktopMapping(), cmd.panelUv, true)) {
            lastTouchPxX_ = pt->screenX;
            lastTouchPxY_ = pt->screenY;
            auto rc = inputBackend_.touchMove(pt->screenX, pt->screenY);
            if (rc.errorDomain != wd::domain::ErrorDomain::None) {
              logger_.log(wd::app::LogLevel::Warn, "input",
                          "touchMove failed op=" + rc.operation +
                              " err=" + std::to_string(rc.nativeError));
            }
            if (rc.fatalFault) {
              lastErrorId_ = "touch_fault";
              needDeferredCancel = true;
              deferredCancelReason = "touch_move_failed";
              settingsDirtyUi_ = true;
            }
          }
          break;
        }

        case wd::domain::InputCommandKind::TouchUp: {
          bool upOk = false;
          if (auto pt = wd::domain::mapPanelUvToDesktop(buildCurrentDesktopMapping(), cmd.panelUv, true)) {
            auto rc = inputBackend_.touchUp(pt->screenX, pt->screenY);
            upOk = (rc.errorDomain == wd::domain::ErrorDomain::None && rc.succeeded == 1);
            if (!upOk) {
              logger_.log(wd::app::LogLevel::Warn, "input",
                          "touchUp failed op=" + rc.operation +
                              " err=" + std::to_string(rc.nativeError));
            }
            if (!upOk && rc.fatalFault) {
              lastErrorId_ = "touch_fault";
              needDeferredCancel = true;
              deferredCancelReason = "touch_up_failed";
            }
          }
          if (upOk) refreshFocusAfterDesktopClick();
          break;
        }

        case wd::domain::InputCommandKind::TouchCancel:
          if (auto pt = wd::domain::mapPanelUvToDesktop(buildCurrentDesktopMapping(), cmd.panelUv, true)) {
            auto rc = inputBackend_.touchCancel(pt->screenX, pt->screenY);
            if (rc.fatalFault) {
              lastErrorId_ = "release_failed";
              pointerRouter_.enterFault("release_failed");
            }
          }
          break;

        case wd::domain::InputCommandKind::MouseMove: {
          auto pt = wd::domain::mapPanelUvToDesktop(buildCurrentDesktopMapping(), cmd.panelUv, true);
          if (!pt) {
            lastErrorId_ = "mouse_move_failed";
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "mouse_map_failed";
            desktopDirtyChrome_ = true;
            break;
          }
          auto rc = inputBackend_.mouseMove(pt->mouseAbsX, pt->mouseAbsY);
          if (rc.errorDomain != wd::domain::ErrorDomain::None || rc.succeeded != 1) {
            lastErrorId_ = "mouse_move_failed";
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "mouse_move_failed";
            desktopDirtyChrome_ = true;
          } else {
            lastMappedMouseScreenX_ = pt->screenX;
            lastMappedMouseScreenY_ = pt->screenY;
            if (activeTextSelectDrag_ && cmd.textSelectCopy && textSelectHasStart_) {
              const int dx = pt->screenX - textSelectStartX_;
              const int dy = pt->screenY - textSelectStartY_;
              if (std::abs(dx) >= 3 || std::abs(dy) >= 3) {
                textSelectMoved_ = true;
              }
            }
          }
          break;
        }

        case wd::domain::InputCommandKind::MouseButtonDown: {
          const auto capSt = capture_.status().state;
          if (capSt == wd::app::CaptureStatus::State::Lost ||
              capSt == wd::app::CaptureStatus::State::Resizing ||
              !lastPoses_.hmdValid) {
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "source_invalid_at_down";
            break;
          }
          // One-shot right click overrides primary down into secondary click and disarms (fixes H01!).
          // Text-select drag (Right A + Trigger) MUST always stay primary button drag.
          auto btn = cmd.mouseButton;
          if (!cmd.textSelectCopy && onceRightClickArmed_ && btn == wd::domain::MouseButton::Primary) {
            btn = wd::domain::MouseButton::Secondary;
            onceRightClickArmed_ = false;
            desktopDirtyChrome_ = true;
          }
          auto rc = inputBackend_.mouseButtonDown(btn);
          if (rc.errorDomain == wd::domain::ErrorDomain::None && rc.succeeded == 1) {
            lastMouseBtnDown_ = btn;
            hasActiveMouseDown_ = true;
            activeTextSelectDrag_ = cmd.textSelectCopy;
            if (cmd.textSelectCopy) {
              textSelectStartX_ = lastMappedMouseScreenX_;
              textSelectStartY_ = lastMappedMouseScreenY_;
              textSelectHasStart_ = true;
              textSelectMoved_ = false;
              pendingAutoCopy_ = false;
              pendingCopyVerify_ = false;
            }
          } else {
            lastErrorId_ = "mouse_down_failed";
            failedTxId = cmd.transactionId;
            needDeferredCancel = true;
            deferredCancelReason = "mouse_down_failed";
            desktopDirtyChrome_ = true;
          }
          break;
        }

        case wd::domain::InputCommandKind::MouseButtonUp: {
          const auto btnToRelease = hasActiveMouseDown_ ? lastMouseBtnDown_ : cmd.mouseButton;
          const bool shouldAutoCopy =
              activeTextSelectDrag_ && cmd.textSelectCopy && textSelectMoved_;
          activeTextSelectDrag_ = false;
          textSelectHasStart_ = false;
          textSelectMoved_ = false;
          auto rc = inputBackend_.mouseButtonUp(btnToRelease);
          if (rc.errorDomain == wd::domain::ErrorDomain::None) {
            hasActiveMouseDown_ = false;
            // Only probe focus when an actual release event was sent (fixes Z02: reject 0/0!).
            if (rc.succeeded > 0) {
              refreshFocusAfterDesktopClick();
              if (shouldAutoCopy &&
                  desktopPlacement_ == wd::domain::DesktopPlacement::World &&
                  !dashboardActive_ && !suspended_ && !settings_.interaction.viewOnly &&
                  lastPoses_.hmdValid) {
                // Defer Ctrl+C briefly so the target app finishes processing WM_LBUTTONUP.
                pendingAutoCopy_ = true;
                pendingAutoCopyAt_ = loopStart + wd::domain::fromMilliseconds(50.0);
                pendingAutoCopySeqBefore_ = wd::platform::clipboardSequenceNumber();
              }
            }
          } else if (rc.fatalFault) {
            lastErrorId_ = "release_failed";
            pointerRouter_.enterFault("release_failed");
          }
          break;
        }

        case wd::domain::InputCommandKind::MouseWheel: {
          hadWheelCmd = true;
          const auto capSt = capture_.status().state;
          if (capSt == wd::app::CaptureStatus::State::Lost ||
              capSt == wd::app::CaptureStatus::State::Resizing ||
              !lastPoses_.hmdValid) {
            break;
          }
          // Position cursor at ray UV AND integrate smoothly over dtSec (fixes H01 & Z02!).
          if (auto pt = wd::domain::mapPanelUvToDesktop(buildCurrentDesktopMapping(), cmd.panelUv, false)) {
            auto mv = inputBackend_.mouseMove(pt->mouseAbsX, pt->mouseAbsY);
            if (mv.errorDomain == wd::domain::ErrorDomain::None && mv.succeeded == 1) {
              wheelAccumulator_ += cmd.axis.y * 480.0f * dtSec;
              const int steps = static_cast<int>(wheelAccumulator_ / 120.0f);
              if (steps != 0) {
                wheelAccumulator_ -= static_cast<float>(steps) * 120.0f;
                auto wr = inputBackend_.mouseWheel(steps * 120);
                if (wr.errorDomain != wd::domain::ErrorDomain::None || wr.succeeded != 1) {
                  lastErrorId_ = "mouse_wheel_failed";
                  desktopDirtyChrome_ = true;
                }
              }
            }
          }
          break;
        }

        case wd::domain::InputCommandKind::PasteShortcut: {
          const auto capSt = capture_.status().state;
          if (desktopPlacement_ == wd::domain::DesktopPlacement::World &&
              !dashboardActive_ && !suspended_ && !settings_.interaction.viewOnly &&
              lastPoses_.hmdValid &&
              capSt != wd::app::CaptureStatus::State::Lost &&
              capSt != wd::app::CaptureStatus::State::Resizing &&
              wd::platform::hasClipboardContent()) {
            auto pasteRc = wd::platform::sendPasteShortcut();
            if (pasteRc.errorDomain == wd::domain::ErrorDomain::None &&
                pasteRc.succeeded == pasteRc.requested) {
              desktopTipId_ = "pasted_from_clipboard";
              desktopTipUntil_ = loopStart + wd::domain::fromMilliseconds(1500.0);
              desktopDirtyChrome_ = true;
            } else if (pasteRc.fatalFault) {
              lastErrorId_ = "release_failed";
              pointerRouter_.enterFault("release_failed");
              desktopDirtyChrome_ = true;
            }
          }
          break;
        }

        case wd::domain::InputCommandKind::ReleaseAll: {
          activeTextSelectDrag_ = false;
          textSelectHasStart_ = false;
          textSelectMoved_ = false;
          pendingAutoCopy_ = false;
          pendingCopyVerify_ = false;
          auto rc = inputBackend_.releaseAll(cmd.reason);
          if (rc.errorDomain == wd::domain::ErrorDomain::None && inputBackend_.isLedgerEmpty()) {
            hasActiveMouseDown_ = false;
          }
          if (rc.fatalFault) {
            lastErrorId_ = "release_failed";
            pointerRouter_.enterFault("release_failed");
          }
          break;
        }
        default:
          break;
      }
    }

    if (!hadWheelCmd) {
      wheelAccumulator_ = 0.0f;
    }

    if (needDeferredCancel) {
      cancelInteraction(deferredCancelReason ? deferredCancelReason : "command_failed");
    }

    auto tickRc = inputBackend_.tick(loopStart);
    if (tickRc.fatalFault) {
      lastErrorId_ = "touch_fault";
      cancelInteraction("touch_tick_failed");
    }

    // Non-blocking deferred Ctrl+C after Right-A + Trigger drag selection finishes.
    if (pendingAutoCopy_ && loopStart >= pendingAutoCopyAt_) {
      pendingAutoCopy_ = false;
      if (desktopPlacement_ == wd::domain::DesktopPlacement::World &&
          !dashboardActive_ && !suspended_ && !settings_.interaction.viewOnly &&
          lastPoses_.hmdValid && !activeTextSelectDrag_) {
        pendingAutoCopySeqBefore_ = wd::platform::clipboardSequenceNumber();
        auto copyRc = wd::platform::sendCopyShortcut();
        if (copyRc.errorDomain == wd::domain::ErrorDomain::None &&
            copyRc.succeeded == copyRc.requested) {
          pendingCopyVerify_ = true;
          pendingCopyVerifyAt_ = loopStart + wd::domain::fromMilliseconds(180.0);
        } else if (copyRc.fatalFault) {
          lastErrorId_ = "release_failed";
          pointerRouter_.enterFault("release_failed");
          desktopDirtyChrome_ = true;
        }
      }
    }
    if (pendingCopyVerify_ && loopStart >= pendingCopyVerifyAt_) {
      pendingCopyVerify_ = false;
      if (wd::platform::clipboardSequenceNumber() != pendingAutoCopySeqBefore_ &&
          desktopPlacement_ == wd::domain::DesktopPlacement::World) {
        desktopTipId_ = "text_copied_to_clipboard";
        desktopTipUntil_ = loopStart + wd::domain::fromMilliseconds(2000.0);
        desktopDirtyChrome_ = true;
      }
    }

    // 9.5 Advance lightweight motion system (zero idle redraw: only mark dirty when advance() returns true!).
    const double animDtSec = static_cast<double>(dtSec);
    const bool degradedAnim =
        (loopCpuSampler_.compute().p95Ms > 10.0) ||
        (gpuSampler_.compute().p95Ms > 2.5);

    auto stepPanelAnim = [&](wd::domain::PanelKind panel, wd::ui::PanelAnimator& anim, bool& dirtyFlag) {
      wd::ui::ControlAnimKey hKey{};
      const wd::ui::ControlAnimKey* hPtr = nullptr;
      if (hoveredPanel_ == panel && hoveredAction_ != wd::domain::ActionId::None &&
          hoveredGrabberPanel_ != panel) {
        hKey = {hoveredAction_,
                (hoveredAction_ == wd::domain::ActionId::KbKey ? hoveredParam_ : 0u),
                false};
        hPtr = &hKey;
      }
      wd::ui::ControlAnimKey pKey{};
      const wd::ui::ControlAnimKey* pPtr = nullptr;
      if (pressedPanel_ == panel && pressedAction_ != wd::domain::ActionId::None) {
        pKey = {pressedAction_,
                (pressedAction_ == wd::domain::ActionId::KbKey ? pressedParam_ : 0u),
                false};
        pPtr = &pKey;
      }
      const bool dragHover =
          (hoveredDraggablePanel_ == panel) ||
          (grabPanel_ == panel && isPanelDraggable(panel));
      anim.setDegraded(degradedAnim);
      anim.setTargets(hPtr, pPtr, (hoveredGrabberPanel_ == panel) || dragHover, grabPanel_ == panel, dragHover);
      if (anim.advance(animDtSec)) {
        dirtyFlag = true;
      }
    };

    if (watchFacingVisible || watchAnim_.hasActive()) {
      stepPanelAnim(wd::domain::PanelKind::Watch, watchAnim_, watchDirty_);
    }
    if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden || desktopAnim_.hasActive()) {
      stepPanelAnim(wd::domain::PanelKind::Desktop, desktopAnim_, desktopDirtyChrome_);
    }
    if (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden || keyboardAnim_.hasActive()) {
      stepPanelAnim(wd::domain::PanelKind::Keyboard, keyboardAnim_, keyboardDirty_);
    }
    if (voiceIslandTrack_.isVisible() || voiceIslandAnim_.hasActive()) {
      stepPanelAnim(wd::domain::PanelKind::VoiceIsland, voiceIslandAnim_, voiceIslandDirty_);
    }
    if (settingsVisible_ || settingsAnim_.hasActive()) {
      stepPanelAnim(wd::domain::PanelKind::Settings, settingsAnim_, settingsDirtyUi_);
    }

    auto stepFade = [&](wd::app::OverlaySlot slot,
                        wd::ui::PanelFadeTrack& fade,
                        float baseWidthMeters,
                        bool& sentVisible,
                        bool clearOnHide) {
      if (fade.advance(animDtSec)) {
        overlays_.setAlpha(slot, fade.alpha());
        overlays_.setWidthMeters(slot, baseWidthMeters * fade.scale());
      }
      if (sentVisible && !fade.isOverlayVisible()) {
        overlays_.setVisible(slot, false);
        if (clearOnHide) overlays_.clearTexture(slot);
        sentVisible = false;
      }
    };
    const float deskBaseW = (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview)
                                ? settings_.watch.previewWidthMeters
                                : settings_.desktop.widthMeters;
    stepFade(wd::app::OverlaySlot::Watch, watchFade_, settings_.watch.widthMeters, lastWatchVisibleSent_, false);
    stepFade(wd::app::OverlaySlot::Desktop, desktopFade_, deskBaseW, lastDesktopOverlayVisibleSent_, true);
    stepFade(wd::app::OverlaySlot::Keyboard, keyboardFade_, settings_.keyboard.widthMeters, lastKeyboardOverlayVisibleSent_, false);
    stepFade(wd::app::OverlaySlot::Settings, settingsFade_, 0.72f, lastSettingsOverlayVisibleSent_, false);

    if (grabPanel_ != wd::domain::PanelKind::Desktop && desktopPoseSpring_.isActive()) {
      wd::domain::Pose p{};
      if (desktopPoseSpring_.advance(animDtSec, p)) {
        lastWorldDesktopPose_ = p;
        overlays_.setTransformAbsolute(wd::app::OverlaySlot::Desktop, lastWorldDesktopPose_);
      }
    }
    if (grabPanel_ != wd::domain::PanelKind::Keyboard && keyboardPoseSpring_.isActive()) {
      wd::domain::Pose p{};
      if (keyboardPoseSpring_.advance(animDtSec, p)) {
        worldFromKeyboard_ = p;
        overlays_.setTransformAbsolute(wd::app::OverlaySlot::Keyboard, worldFromKeyboard_);
      }
    }
    if (grabPanel_ != wd::domain::PanelKind::Settings && settingsPoseSpring_.isActive()) {
      wd::domain::Pose p{};
      if (settingsPoseSpring_.advance(animDtSec, p)) {
        worldFromSettings_ = p;
        overlays_.setTransformAbsolute(wd::app::OverlaySlot::Settings, worldFromSettings_);
      }
    }

    voiceIslandTrack_.advance(animDtSec);
    if (voiceIslandTrack_.isVisible() && lastPoses_.hmdValid && !dashboardActive_ && !suspended_) {
      updateVoiceIslandPoseAndWidth();
      if (!lastVoiceOverlayVisibleSent_ && presentedVoiceIsland_.valid) {
        if (overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, true)) {
          lastVoiceOverlayVisibleSent_ = true;
        }
      }
    } else if (lastVoiceOverlayVisibleSent_) {
      overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, false);
      lastVoiceOverlayVisibleSent_ = false;
    }

    // 10. Render dirty UI layers -> promote pending -> presented ONLY after submit succeeds (fixes B01 & Z01!).
    const auto nowSysT = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tmLocalCheck{};
    localtime_s(&tmLocalCheck, &nowSysT);
    if (tmLocalCheck.tm_min != lastClockMinute_) {
      lastClockMinute_ = tmLocalCheck.tm_min;
      lastClockText_ = formatLocalClockHHMM();
      watchDirty_ = true;
    }

    if (watchFacingVisible && (watchDirty_ || !presentedWatch_.valid)) {
      wd::app::WatchViewModel wvm{};
      wvm.locale = settings_.locale;
      wvm.clockText = lastClockText_;
      wvm.desktopOpen = (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden);
      wvm.previewActive = (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview);
      wvm.keyboardOpen = (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden);
      wvm.settingsOpen = settingsVisible_;
      wvm.swapPending = swapPending_;
      wvm.hand = settings_.watch.hand;
      wvm.actionsBound = af.actionsBound;
      wvm.viewOnly = settings_.interaction.viewOnly;
      wvm.hoveredAction = (hoveredPanel_ == wd::domain::PanelKind::Watch) ? hoveredAction_ : wd::domain::ActionId::None;
      wvm.pressedAction = (pressedPanel_ == wd::domain::PanelKind::Watch) ? pressedAction_ : wd::domain::ActionId::None;
      wvm.grabberHovered = (hoveredGrabberPanel_ == wd::domain::PanelKind::Watch);
      wvm.draggableHover = (hoveredDraggablePanel_ == wd::domain::PanelKind::Watch) ||
                           (grabPanel_ == wd::domain::PanelKind::Watch);
      wvm.grabbing = (grabPanel_ == wd::domain::PanelKind::Watch);
      auto layout = layoutEngine_.buildWatchLayout(wvm, presentedWatch_.layout.revision);
      assignPanelRevision(presentedWatch_, layout);
      const auto wSnap = watchAnim_.snapshot();
      if (auto surf = renderer_.renderLayout(wd::app::OverlaySlot::Watch, layout, 1056, 554, {}, &wSnap)) {
        if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::Watch, surf.value().texture)) {
          presentedWatch_.interactionSig = wd::ui::computeInteractionSignature(layout);
          presentedWatch_.layout = std::move(layout);
          presentedWatch_.valid = true;
          watchDirty_ = false;
        } else {
          lastErrorId_ = "overlay.set_texture_failed";
        }
      }
    }

    if (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden &&
        (keyboardDirty_ || !presentedKeyboard_.valid)) {
      wd::app::KeyboardViewModel kvm{};
      kvm.locale = settings_.locale;
      kvm.phase = keyboard_.phase();
      kvm.page = keyboard_.page();
      kvm.shiftMode = keyboard_.shiftMode();
      kvm.chineseMode = keyboard_.chineseMode();
      kvm.imeAvailable = keyboard_.imeAvailable();
      kvm.ctrlArmed = keyboard_.ctrlArmed();
      kvm.voiceActive = voiceIslandOpen_;
      kvm.targetAppName = keyboard_.focusTicket() ? keyboard_.focusTicket()->appShortName : "";
      kvm.preeditUtf8 = keyboard_.snapshot().preeditUtf8;
      kvm.candidates = keyboard_.snapshot().candidates;
      kvm.pageNo = keyboard_.snapshot().pageNo;
      kvm.isLastPage = keyboard_.snapshot().isLastPage;
      kvm.statusHint = keyboard_.statusHint();
      kvm.modeSwitchConfirmOpen = keyboard_.modeSwitchPrompt().active;
      kvm.outputTarget = keyboard_.outputTarget();
      kvm.vrcDraftUtf8 = keyboard_.vrcDraftUtf8();
      kvm.vrcCaretCodePoints = keyboard_.vrcCaretCodePoints();
      kvm.vrcDraftCodePointCount = keyboard_.vrcDraftCodePointCount();
      const auto ep = vrcOsc_.activeEndpoint();
      kvm.vrcTargetPort = ep.port;
      kvm.vrcPortDiscovered = ep.discoveredViaDnsSd;
      kvm.hoveredAction = (hoveredPanel_ == wd::domain::PanelKind::Keyboard) ? hoveredAction_ : wd::domain::ActionId::None;
      kvm.hoveredParam = (hoveredPanel_ == wd::domain::PanelKind::Keyboard) ? hoveredParam_ : 0;
      kvm.pressedAction = (pressedPanel_ == wd::domain::PanelKind::Keyboard) ? pressedAction_ : wd::domain::ActionId::None;
      kvm.pressedParam = (pressedPanel_ == wd::domain::PanelKind::Keyboard) ? pressedParam_ : 0;
      kvm.grabberHovered = (hoveredGrabberPanel_ == wd::domain::PanelKind::Keyboard);
      kvm.draggableHover = (hoveredDraggablePanel_ == wd::domain::PanelKind::Keyboard) ||
                           (grabPanel_ == wd::domain::PanelKind::Keyboard);
      kvm.grabbing = (grabPanel_ == wd::domain::PanelKind::Keyboard);
      auto layout = layoutEngine_.buildKeyboardLayout(kvm, presentedKeyboard_.layout.revision);
      const bool semanticFlip =
          presentedKeyboard_.valid &&
          (presentedKeyboard_.keyboardPage != kvm.page ||
           presentedKeyboard_.outputTarget != kvm.outputTarget ||
           presentedKeyboard_.compositionId != keyboard_.snapshot().compositionId ||
           presentedKeyboard_.editSequence != keyboard_.snapshot().editSequence ||
           presentedKeyboard_.candidatePageNo != kvm.pageNo);
      assignPanelRevision(presentedKeyboard_, layout, semanticFlip);
      const auto kSnap = keyboardAnim_.snapshot();
      const std::uint32_t kbRenderH = static_cast<std::uint32_t>(
          std::lround(1800.0f * (layout.logicalSize.y / std::max(1.0f, layout.logicalSize.x))));
      if (auto surf = renderer_.renderLayout(
              wd::app::OverlaySlot::Keyboard, layout, 1800, kbRenderH, kvm.preeditUtf8, &kSnap)) {
        if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::Keyboard, surf.value().texture)) {
          presentedKeyboard_.interactionSig = wd::ui::computeInteractionSignature(layout);
          presentedKeyboard_.layout = std::move(layout);
          presentedKeyboard_.valid = true;
          presentedKeyboard_.keyboardPage = kvm.page;
          presentedKeyboard_.outputTarget = kvm.outputTarget;
          presentedKeyboard_.compositionId = keyboard_.snapshot().compositionId;
          presentedKeyboard_.editSequence = keyboard_.snapshot().editSequence;
          presentedKeyboard_.candidatePageNo = kvm.pageNo;
          keyboardDirty_ = false;
        } else {
          lastErrorId_ = "overlay.set_texture_failed";
        }
      }
    }

    if (voiceIslandTrack_.isVisible()) {
      const auto vStatus = voiceEngine_.snapshot();
      const std::uint32_t dlPct = static_cast<std::uint32_t>(
          std::lround(std::clamp(vStatus.downloadProgress, 0.0f, 1.0f) * 100.0f));
      const std::string sublineCache =
          vStatus.lastPreviewUtf8 + "|" + vStatus.errorId + "|" + vStatus.activeMicName +
          (vStatus.speechDetected ? "|1" : "|0");
      const bool metaChanged =
          (vStatus.state != lastVoiceStateCache_) ||
          (dlPct != lastVoiceDownloadPctCache_) ||
          (sublineCache != lastVoiceSublineCache_);
      const bool waveAnimating =
          (vStatus.state == wd::platform::VoiceEngineState::Listening ||
           vStatus.state == wd::platform::VoiceEngineState::Recognizing);
      const bool waveDue =
          waveAnimating &&
          (lastVoiceAnimDraw_.count() == 0 ||
           wd::domain::toMilliseconds(loopStart - lastVoiceAnimDraw_) >= 33.0);

      if (voiceIslandDirty_ || !presentedVoiceIsland_.valid || metaChanged || waveDue) {
        wd::app::VoiceIslandViewModel vvm{};
        vvm.locale = settings_.locale;
        vvm.visible = voiceIslandOpen_;
        vvm.state = mapVoiceState(vStatus.state);
        vvm.morphT = voiceIslandTrack_.progress();
        vvm.downloadProgress = vStatus.downloadProgress;
        vvm.waveBars = vStatus.waveBars;
        vvm.speechDetected = vStatus.speechDetected;
        vvm.micPickerOpen = voiceMicPickerOpen_;
        vvm.activeMicLabel = vStatus.activeMicName;
        vvm.statusHintCode = vStatus.errorId;
        vvm.livePreviewUtf8 = vStatus.lastPreviewUtf8;
        const std::size_t devCount = std::min<std::size_t>(6u, vStatus.devices.size());
        vvm.devices.reserve(devCount);
        for (std::size_t i = 0; i < devCount; ++i) {
          const auto& dev = vStatus.devices[i];
          wd::app::VoiceMicChoice choice{};
          choice.idUtf8 = dev.idUtf8;
          choice.labelUtf8 = dev.nameUtf8;
          choice.isDefault = dev.isDefault;
          choice.selected = (dev.idUtf8 == vStatus.activeMicId);
          vvm.devices.push_back(std::move(choice));
        }
        vvm.hoveredAction = (hoveredPanel_ == wd::domain::PanelKind::VoiceIsland)
                                ? hoveredAction_
                                : wd::domain::ActionId::None;
        vvm.pressedAction = (pressedPanel_ == wd::domain::PanelKind::VoiceIsland)
                                ? pressedAction_
                                : wd::domain::ActionId::None;

        auto layout = layoutEngine_.buildVoiceIslandLayout(vvm, presentedVoiceIsland_.layout.revision);
        const bool sizeChanged =
            !presentedVoiceIsland_.valid ||
            std::fabs(layout.logicalSize.y - presentedVoiceIsland_.layout.logicalSize.y) > 0.5f;
        assignPanelRevision(presentedVoiceIsland_, layout);
        const auto vSnap = voiceIslandAnim_.snapshot();
        const std::uint32_t renderW = 870u;
        const std::uint32_t renderH = static_cast<std::uint32_t>(
            std::lround(static_cast<float>(renderW) *
                        (layout.logicalSize.y / std::max(1.0f, layout.logicalSize.x))));
        if (auto surf = renderer_.renderLayout(
                wd::app::OverlaySlot::VoiceIsland, layout, renderW, renderH, {}, &vSnap)) {
          if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::VoiceIsland, surf.value().texture)) {
            presentedVoiceIsland_.interactionSig = wd::ui::computeInteractionSignature(layout);
            presentedVoiceIsland_.layout = std::move(layout);
            presentedVoiceIsland_.valid = true;
            voiceIslandDirty_ = false;
            lastVoiceAnimDraw_ = loopStart;
            lastVoiceStateCache_ = vStatus.state;
            lastVoiceDownloadPctCache_ = dlPct;
            lastVoiceSublineCache_ = sublineCache;
            if (lastPoses_.hmdValid && !dashboardActive_ && !suspended_) {
              if (sizeChanged) {
                updateVoiceIslandPoseAndWidth();
              }
              if (!lastVoiceOverlayVisibleSent_) {
                if (overlays_.setVisible(wd::app::OverlaySlot::VoiceIsland, true)) {
                  lastVoiceOverlayVisibleSent_ = true;
                }
              }
            }
          } else {
            lastErrorId_ = "overlay.set_texture_failed";
          }
        }
      }
    }

    if ((settingsVisible_ && (settingsDirtyUi_ || !presentedSettings_.valid)) ||
        (dashboardActive_ && (dashboardDirty_ || !presentedDashboard_.valid))) {
      const wd::ui::UiLocale uiLoc = wd::ui::parseUiLocale(settings_.locale);
      wd::app::SettingsViewModel svm{};
      svm.locale = settings_.locale;
      svm.versionText = WRISTDESK_VERSION;
      svm.visible = settingsVisible_;
      svm.tab = settingsTab_;
      svm.watchHand = settings_.watch.hand;
      svm.watchFloating = (watchAnchorMode_ == wd::domain::WatchAnchorMode::Floating);
      svm.calibratingWrist = calibratingWrist_;
      svm.monitorLabel = (hasValidMonitor_ && activeMonitorIdx_ < monitors_.size())
                             ? wd::ui::formatMonitorLabel(uiLoc, activeMonitorIdx_ + 1)
                             : wd::ui::tr(uiLoc, wd::ui::StrId::MonitorDisconnected);
      svm.desktopWidthMeters = settings_.desktop.widthMeters;
      svm.inputMode = settings_.desktop.inputMode;
      svm.allowPreviewInput = settings_.watch.allowPreviewInput;
      svm.viewOnly = settings_.interaction.viewOnly;
      svm.chineseMode = keyboard_.preferredChineseMode();
      svm.learnPersonalWords = settings_.keyboard.learnPersonalWords;
      svm.desktopTargetFps = quality_.currentLevel().fps;
      svm.desktopMaxLongEdgePx = quality_.currentLevel().maxLongEdgePx;
      svm.autoLaunchActual = autoLaunchActual_;
      svm.autoLaunchAvailable = autoLaunchAvailable_;
      svm.registrationPathMismatch = regPathMismatch_;
      svm.registrationStatusText = regStatusText_;
      svm.actionsBound = af.actionsBound;
      svm.leftHandBound = af.leftReady;
      svm.rightHandBound = af.rightReady;
      svm.ledgerEmpty = inputBackend_.isLedgerEmpty();
      svm.lastErrorId = lastErrorId_;
      svm.confirmClearLearnOpen = confirmClearLearnOpen_;
      svm.hoveredAction = (hoveredPanel_ == wd::domain::PanelKind::Settings) ? hoveredAction_ : wd::domain::ActionId::None;
      svm.pressedAction = (pressedPanel_ == wd::domain::PanelKind::Settings) ? pressedAction_ : wd::domain::ActionId::None;
      svm.grabberHovered = (hoveredGrabberPanel_ == wd::domain::PanelKind::Settings);
      svm.draggableHover = (hoveredDraggablePanel_ == wd::domain::PanelKind::Settings) ||
                           (grabPanel_ == wd::domain::PanelKind::Settings);
      svm.grabbing = (grabPanel_ == wd::domain::PanelKind::Settings);

      if (settingsVisible_ && (settingsDirtyUi_ || !presentedSettings_.valid)) {
        auto layout = layoutEngine_.buildSettingsLayout(svm, presentedSettings_.layout.revision);
        assignPanelRevision(presentedSettings_, layout);
        const auto sSnap = settingsAnim_.snapshot();
        if (auto surf = renderer_.renderLayout(wd::app::OverlaySlot::Settings, layout, 1080, 690, {}, &sSnap)) {
          if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::Settings, surf.value().texture)) {
            presentedSettings_.interactionSig = wd::ui::computeInteractionSignature(layout);
            presentedSettings_.layout = std::move(layout);
            presentedSettings_.valid = true;
            settingsDirtyUi_ = false;
          }
        }
      }
      if (dashboardActive_ && (dashboardDirty_ || !presentedDashboard_.valid)) {
        svm.isDashboard = true;
        svm.pressedAction = dashboardPressedAction_;
        auto dashLayout = layoutEngine_.buildSettingsLayout(svm, presentedDashboard_.layout.revision);
        assignPanelRevision(presentedDashboard_, dashLayout);
        if (auto surf = renderer_.renderLayout(wd::app::OverlaySlot::Dashboard, dashLayout, 1080, 690)) {
          if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::Dashboard, surf.value().texture)) {
            presentedDashboard_.interactionSig = wd::ui::computeInteractionSignature(dashLayout);
            presentedDashboard_.layout = std::move(dashLayout);
            presentedDashboard_.valid = true;
            dashboardDirty_ = false;
          }
        }
      }
    }

    // 11. Consume latest capture frame with STRICT sourceEpoch filtering & bounded submit retry (fixes B02/D04/Q02!).
    if (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) {
      std::optional<wd::app::FrameLease> acceptedLease;
      if (auto candidate = capture_.takeLatestFrame()) {
        if (candidate->sourceEpoch == sourceEpoch_ && !sourceLost_) {
          desktopSrcW_ = candidate->width;
          desktopSrcH_ = candidate->height;
          if (loopStart >= candidate->systemRelativeTime) {
            const auto ageMs = wd::domain::toMilliseconds(loopStart - candidate->systemRelativeTime);
            frameAgeSampler_.pushMs(ageMs);
          }
          acceptedLease = std::move(candidate);
        } else {
          // Stale epoch lease discarded immediately (fixes B07!).
          candidate.reset();
        }
      }

      if (desktopTipPending_ &&
          desktopPlacement_ == wd::domain::DesktopPlacement::World &&
          desktopFrameReady_ && !sourceLost_ && !settings_.interaction.viewOnly) {
        desktopTipPending_ = false;
        textSelectHintShownThisSession_ = true;
        desktopTipId_ = "text_select_hint";
        desktopTipUntil_ = loopStart + wd::domain::fromMilliseconds(4500.0);
        desktopDirtyChrome_ = true;
      }
      if (!desktopTipId_.empty() && loopStart >= desktopTipUntil_) {
        desktopTipId_.clear();
        desktopDirtyChrome_ = true;
      }

      const bool retryDue =
          !desktopLastSubmitOk_ && desktopRetryCount_ > 0 && desktopRetryCount_ <= 3 &&
          loopStart >= desktopRetryAfter_;
      const bool shouldCompose =
          acceptedLease.has_value() || desktopDirtyChrome_ || !presentedDesktop_.valid || retryDue;
      if (shouldCompose) {
        const wd::ui::UiLocale uiLoc = wd::ui::parseUiLocale(settings_.locale);
        wd::app::DesktopChromeViewModel dvm{};
        dvm.locale = settings_.locale;
        dvm.monitorLabel = (hasValidMonitor_ && activeMonitorIdx_ < monitors_.size())
                               ? wd::ui::formatMonitorLabel(uiLoc, activeMonitorIdx_ + 1)
                               : wd::ui::tr(uiLoc, wd::ui::StrId::MonitorDisconnected);
        dvm.isPreview = (desktopPlacement_ == wd::domain::DesktopPlacement::WristPreview);
        dvm.allowPreviewInput = settings_.watch.allowPreviewInput;
        dvm.frameReady = acceptedLease.has_value() || renderer_.hasValidDesktopCache(sourceEpoch_);
        dvm.sourceLost = sourceLost_;
        dvm.keyboardOpen = (keyboard_.phase() != wd::domain::KeyboardPhase::Hidden);
        dvm.onceRightClickArmed = onceRightClickArmed_;
        dvm.canSwitchMonitor = monitors_.size() > 1;
        dvm.inputMode = settings_.desktop.inputMode;
        dvm.viewOnly = settings_.interaction.viewOnly;
        dvm.statusBanner = lastErrorId_;
        dvm.infoToast = desktopTipId_;
        dvm.hoveredAction = (hoveredPanel_ == wd::domain::PanelKind::Desktop) ? hoveredAction_ : wd::domain::ActionId::None;
        dvm.pressedAction = (pressedPanel_ == wd::domain::PanelKind::Desktop) ? pressedAction_ : wd::domain::ActionId::None;
        dvm.grabberHovered = (hoveredGrabberPanel_ == wd::domain::PanelKind::Desktop);
        dvm.draggableHover = (hoveredDraggablePanel_ == wd::domain::PanelKind::Desktop) ||
                             (grabPanel_ == wd::domain::PanelKind::Desktop);
        dvm.grabbing = (grabPanel_ == wd::domain::PanelKind::Desktop);

        auto dLayout = layoutEngine_.buildDesktopLayout(
            dvm, desktopSrcW_, desktopSrcH_, presentedDesktop_.layout.revision);
        const bool sourceEpochFlip =
            presentedDesktop_.valid && presentedDesktop_.sourceEpoch != sourceEpoch_;
        assignPanelRevision(presentedDesktop_, dLayout, sourceEpochFlip);

        // Allow native pixel density up to preset long edge cap (fixes Q02!).
        const std::uint32_t maxEdge = dvm.isPreview ? 800u : quality_.currentLevel().maxLongEdgePx;
        const auto [outW, outH] = dvm.isPreview
                                      ? wd::ui::computeAspectScaledOutputSize(
                                            dLayout.logicalSize.x, dLayout.logicalSize.y, maxEdge)
                                      : wd::ui::computeDesktopOutputSize(
                                            dLayout.logicalSize.x, dLayout.logicalSize.y,
                                            desktopSrcW_, desktopSrcH_, maxEdge);

        std::optional<double> gpuMs;
        const auto dSnap = desktopAnim_.snapshot();
        auto surf = renderer_.composeDesktop(
            acceptedLease ? &(*acceptedLease) : nullptr,
            sourceEpoch_, dLayout, outW, outH, sourceLost_, gpuMs, &dSnap);
        if (surf) {
          if (overlays_.submitD3D11Texture(wd::app::OverlaySlot::Desktop, surf.value().texture)) {
            presentedDesktop_.interactionSig = wd::ui::computeInteractionSignature(dLayout);
            presentedDesktop_.layout = std::move(dLayout);
            presentedDesktop_.valid = true;
            presentedDesktop_.sourceEpoch = sourceEpoch_;
            presentedDesktop_.deviceEpoch = renderer_.deviceEpoch();
            desktopFrameReady_ = renderer_.hasValidDesktopCache(sourceEpoch_);
            desktopLastSubmitOk_ = true;
            desktopDirtyChrome_ = false;
            desktopRetryCount_ = 0;
            desktopRetryAfter_ = {};
            if (lastErrorId_ == "overlay.set_texture_failed") lastErrorId_.clear();
            if (gpuMs) gpuSampler_.pushMs(*gpuMs);
          } else {
            desktopLastSubmitOk_ = false;
            lastErrorId_ = "overlay.set_texture_failed";
            // Schedule bounded retry: 30ms, 100ms, 300ms (fixes D04!).
            static constexpr double kBackoffsMs[3] = {30.0, 100.0, 300.0};
            if (desktopRetryCount_ < 3) {
              desktopRetryAfter_ = loopStart + wd::domain::fromMilliseconds(kBackoffsMs[desktopRetryCount_]);
              ++desktopRetryCount_;
            } else {
              desktopRetryCount_ = 4;  // Exhausted; stop auto-retry until next frame or user action.
            }
          }
        } else {
          desktopLastSubmitOk_ = false;
          lastErrorId_ = surf.error().messageId;
          desktopRetryCount_ = 4;
        }
      }
    }

    // 12. Debounced settings save (only clear dirty on SUCCESS! fixes M07).
    if (settingsDirty_ && !settings_.readOnlyUnknownVersion &&
        wd::domain::toMilliseconds(clock_.now() - lastSettingsChange_) >= 500.0) {
      auto sr = store_.save(settings_);
      if (sr) {
        settingsDirty_ = false;
      } else {
        lastErrorId_ = "settings.save_failed";
        lastSettingsChange_ = clock_.now();  // Retry after cooldown
        settingsDirtyUi_ = true;
      }
    }

    // 13. Check 2s evaluation window BEFORE sorting percentiles (fixes M05!).
    const double activeCpuMs = wd::domain::toMilliseconds(clock_.now() - loopStart);
    loopCpuSampler_.pushMs(activeCpuMs);
    if (quality_.shouldEvaluate(clock_.now())) {
      const bool changed = quality_.evaluate(
          clock_.now(),
          loopCpuSampler_.compute().p95Ms,
          gpuSampler_.compute().p95Ms,
          frameAgeSampler_.compute().p95Ms);
      if (changed && desktopPlacement_ == wd::domain::DesktopPlacement::World) {
        capture_.setMinUpdateIntervalMs(1000u / std::max(1u, quality_.currentLevel().fps));
      }
    }

    const bool busy = (desktopPlacement_ != wd::domain::DesktopPlacement::Hidden) ||
                      watchFacingVisible ||
                      keyboard_.phase() != wd::domain::KeyboardPhase::Hidden ||
                      voiceIslandTrack_.isVisible() ||
                      settingsVisible_;
    const std::uint32_t busyWaitMs = std::clamp<std::uint32_t>(effectiveCaptureIntervalMs(), 4u, 14u);
    if (!vr_.waitFrameSync(busy ? busyWaitMs : 33u)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(busy ? 4 : 25));
    }
  }

  wd::platform::RotatingLogger& logger_;
  wd::platform::JsonSettingsStore& store_;
  wd::platform::Win32Shell& shell_;
  SharedControlFlags& flags_;
  wd::domain::SystemClock clock_{};
  std::filesystem::path exeDir_;
  std::filesystem::path dataDir_;
  std::string imeSharedDir_;
  std::string imeUserDir_;
  std::string manifestPath_;

  wd::platform::OpenVrSession vr_{};
  wd::platform::OpenVrOverlayHost overlays_{WRISTDESK_OVERLAY_PREFIX};
  wd::platform::SteamVrActions actions_{};
  wd::platform::OpenVrAppRegistration appReg_{};
  wd::platform::D3D11Renderer renderer_{};
  wd::platform::Win32MonitorCatalog monitorCatalog_{};
  wd::platform::WgcCaptureSource capture_{nullptr};
  wd::platform::Win32InputBackend inputBackend_{wd::domain::InputMode::Touch};
  wd::platform::Win32FocusProbe focusProbe_{};
  wd::platform::Win32TextCommitter textCommitter_{};
  wd::platform::RimeEngine ime_{};
  wd::platform::VrcOscClient vrcOsc_{&logger_};
  wd::platform::SherpaVoiceEngine voiceEngine_{WRISTDESK_DATA_SUBFOLDER};

  wd::app::Settings settings_{};
  wd::app::AdaptiveQualityController quality_{};
  wd::app::RingLatencySampler<256> loopCpuSampler_{};
  wd::app::RingLatencySampler<256> gpuSampler_{};
  wd::app::RingLatencySampler<256> frameAgeSampler_{};
  wd::app::RingLatencySampler<256> imeSampler_{};

  wd::domain::WristFacingGate facingGate_{};
  wd::domain::WristSnapGate snapGate_{0.08f, 0.13f};
  wd::domain::GrabManipulator grab_{};
  wd::domain::PointerRouter pointerRouter_{};
  wd::domain::SceneInputBlockGate sceneBlockGate_{};
  wd::domain::SceneInputBlockDecision lastBlockDecision_{};
  wd::domain::KeyboardStateMachine keyboard_{};
  wd::ui::LayoutEngine layoutEngine_{};

  std::vector<wd::domain::MonitorDescriptor> monitors_;
  wd::domain::RectI virtualDesktop_{};
  std::size_t activeMonitorIdx_{0};
  std::string sessionPinnedMonitorPath_;
  bool hasValidMonitor_{false};
  bool sourceDisconnected_{false};

  wd::app::PoseFrame lastPoses_{};
  wd::domain::WatchAnchorMode watchAnchorMode_{wd::domain::WatchAnchorMode::AttachedLeft};
  wd::domain::WatchAnchorMode calibOrigMode_{wd::domain::WatchAnchorMode::AttachedLeft};
  wd::domain::Hand calibOrigHand_{wd::domain::Hand::Left};
  wd::domain::Pose calibOrigWorldPose_{wd::domain::Pose::identity()};
  wd::domain::Pose calibOrigLocalPose_{wd::domain::Pose::identity()};
  wd::domain::DesktopPlacement desktopPlacement_{wd::domain::DesktopPlacement::Hidden};
  wd::domain::PanelKind grabPanel_{wd::domain::PanelKind::None};
  DesktopGrabBackup desktopGrabBackup_{};
  std::optional<wd::domain::Pose> previewTransientPose_{};
  std::optional<wd::domain::FocusTicket> recentDesktopTarget_{};
  wd::domain::Pose worldFromWatch_{wd::domain::Pose::identity()};
  wd::domain::Pose watchLocalFromHand_{wd::domain::Pose::identity()};
  wd::domain::Pose watchOrigLocalBeforeGrab_{wd::domain::Pose::identity()};
  std::string loadedWatchCalibKey_;
  wd::domain::Pose previewLocalFromHand_{wd::domain::Pose::identity()};
  wd::domain::Pose previewOrigLocalBeforeGrab_{wd::domain::Pose::identity()};
  std::string loadedPreviewCalibKey_;
  wd::domain::Pose lastWorldDesktopPose_{wd::domain::Pose::identity()};
  wd::domain::Pose worldFromKeyboard_{wd::domain::Pose::identity()};
  wd::domain::Pose worldFromSettings_{wd::domain::Pose::identity()};
  bool hasDesktopWorldPose_{false};
  bool hasKeyboardWorldPose_{false};
  std::uint32_t desktopSrcW_{1920};
  std::uint32_t desktopSrcH_{1080};

  // Presented immutable snapshots (fixes B01 & Z01!)
  PresentedPanel presentedWatch_{};
  PresentedPanel presentedDesktop_{};
  PresentedPanel presentedKeyboard_{};
  PresentedPanel presentedSettings_{};
  PresentedPanel presentedDashboard_{};
  PresentedPanel presentedVoiceIsland_{};
  wd::ui::PanelLayout settingsLayout_{};

  wd::domain::LayoutRevision layoutRev_{1};
  std::uint64_t paintSerial_{0};
  wd::domain::SourceEpoch sourceEpoch_{1};
  wd::domain::FocusEpoch focusEpoch_{1};

  wd::app::SettingsTab settingsTab_{wd::app::SettingsTab::Wear};
  bool settingsVisible_{false};
  bool calibratingWrist_{false};
  bool grabbingAttachedWatch_{false};
  bool confirmClearLearnOpen_{false};
  bool swapPending_{false};
  bool dashboardActive_{false};
  bool suspended_{false};
  bool desktopFrameReady_{false};
  bool desktopLastSubmitOk_{false};
  std::uint32_t desktopRetryCount_{0};
  wd::domain::TimePoint desktopRetryAfter_{};
  bool sourceLost_{false};
  bool onceRightClickArmed_{false};
  bool hasActiveMouseDown_{false};
  wd::domain::MouseButton lastMouseBtnDown_{wd::domain::MouseButton::Primary};
  bool activeTextSelectDrag_{false};
  bool textSelectHasStart_{false};
  bool textSelectMoved_{false};
  std::int32_t lastMappedMouseScreenX_{0};
  std::int32_t lastMappedMouseScreenY_{0};
  std::int32_t textSelectStartX_{0};
  std::int32_t textSelectStartY_{0};
  bool pendingAutoCopy_{false};
  wd::domain::TimePoint pendingAutoCopyAt_{};
  std::uint32_t pendingAutoCopySeqBefore_{0};
  bool pendingCopyVerify_{false};
  wd::domain::TimePoint pendingCopyVerifyAt_{};
  bool desktopTipPending_{false};
  bool textSelectHintShownThisSession_{false};
  std::string desktopTipId_;
  wd::domain::TimePoint desktopTipUntil_{};
  std::int32_t lastTouchPxX_{0};
  std::int32_t lastTouchPxY_{0};
  float wheelAccumulator_{0.0f};

  bool autoLaunchAvailable_{false};
  bool autoLaunchActual_{false};
  bool regPathMismatch_{false};
  bool usedTemporaryManifest_{false};
  std::string regStatusText_{"not_connected"};

  bool watchDirty_{true};
  bool desktopDirtyChrome_{true};
  bool keyboardDirty_{true};
  bool settingsDirtyUi_{true};
  bool dashboardDirty_{true};
  bool settingsDirty_{false};
  bool lastWatchVisibleSent_{false};
  bool lastDesktopOverlayVisibleSent_{false};
  bool lastKeyboardOverlayVisibleSent_{false};
  bool lastSettingsOverlayVisibleSent_{false};
  bool lastPointerVisibleSent_{false};
  wd::ui::PanelAnimator watchAnim_{};
  wd::ui::PanelAnimator desktopAnim_{};
  wd::ui::PanelAnimator keyboardAnim_{};
  wd::ui::PanelAnimator settingsAnim_{};
  wd::ui::PanelFadeTrack watchFade_{};
  wd::ui::PanelFadeTrack desktopFade_{};
  wd::ui::PanelFadeTrack keyboardFade_{};
  wd::ui::PanelFadeTrack settingsFade_{};
  wd::ui::PoseSpringTrack desktopPoseSpring_{};
  wd::ui::PoseSpringTrack keyboardPoseSpring_{};
  wd::ui::PoseSpringTrack settingsPoseSpring_{};
  bool voiceIslandOpen_{false};
  bool voiceMicPickerOpen_{false};
  bool voiceIslandDirty_{true};
  bool lastVoiceOverlayVisibleSent_{false};
  wd::ui::PanelAnimator voiceIslandAnim_{};
  wd::ui::DynamicIslandTrack voiceIslandTrack_{};
  wd::domain::Pose worldFromVoiceIsland_{wd::domain::Pose::identity()};
  float lastVoiceWidthMeters_{0.41f};
  wd::domain::TimePoint lastVoiceAnimDraw_{};
  std::string lastVoiceSublineCache_;
  wd::platform::VoiceEngineState lastVoiceStateCache_{wd::platform::VoiceEngineState::Idle};
  std::uint32_t lastVoiceDownloadPctCache_{999};
  wd::domain::PanelKind hoveredGrabberPanel_{wd::domain::PanelKind::None};
  wd::domain::PanelKind hoveredDraggablePanel_{wd::domain::PanelKind::None};
  bool pointerShowingPressed_{false};
  ID3D11Texture2D* pointerIdleTex_{nullptr};
  ID3D11Texture2D* pointerPressedTex_{nullptr};

  bool recallLeftActive_{false};
  bool recallLeftFired_{false};
  wd::domain::TimePoint recallLeftSince_{};
  bool recallRightActive_{false};
  bool recallRightFired_{false};
  wd::domain::TimePoint recallRightSince_{};
  wd::domain::TimePoint lastSettingsChange_{};
  wd::domain::TimePoint lastLoopStart_{};
  int lastClockMinute_{-1};
  std::string lastClockText_;
  std::string lastErrorId_;

  wd::domain::PanelKind hoveredPanel_{wd::domain::PanelKind::None};
  wd::domain::ActionId hoveredAction_{wd::domain::ActionId::None};
  std::uint32_t hoveredParam_{0};
  wd::domain::PanelKind pressedPanel_{wd::domain::PanelKind::None};
  wd::domain::ActionId pressedAction_{wd::domain::ActionId::None};
  std::uint32_t pressedParam_{0};
  wd::domain::ActionId dashboardPressedAction_{wd::domain::ActionId::None};
  std::uint32_t dashboardPressedParam_{0};
  wd::domain::LayoutRevision dashboardPressedRev_{};
  bool dashboardPressedSuspended_{false};
};

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR lpCmdLine, int) {
  if (lpCmdLine && wcsstr(lpCmdLine, L"--unregister-steamvr") != nullptr) {
    const auto exeDir = wd::platform::executableDir();
    const std::string manifestPath =
        wd::platform::wideToUtf8((exeDir / L"wristdesk.vrmanifest").wstring());
    wd::platform::unregisterSteamVrApplicationOnUninstall(manifestPath, WRISTDESK_APP_KEY);
    return 0;
  }

  wd::platform::SingleInstanceGuard guard(WRISTDESK_MUTEX_NAME);
  if (!guard.isPrimary()) {
    const UINT actMsg = RegisterWindowMessageW(WRISTDESK_ACTIVATE_MSG);
    if (actMsg != 0) PostMessageW(HWND_BROADCAST, actMsg, 0, 0);
    return 0;
  }

  const auto dataDir = wd::platform::localAppDataDir(WRISTDESK_DATA_SUBFOLDER);
  wd::platform::RotatingLogger logger(dataDir / L"logs", false);
  wd::platform::JsonSettingsStore store(dataDir / L"settings.json");
  SharedControlFlags flags{};

  wd::platform::Win32Shell shell;
  wd::platform::Win32Shell::Callbacks cbs{};
  cbs.onRecall = [&]() { flags.recallRequested.store(true); };
  cbs.onTogglePause = [&]() { flags.togglePauseRequested.store(true); };
  cbs.onShowSettings = [&]() { flags.showSettingsRequested.store(true); };
  cbs.onExit = [&]() { flags.quit.store(true); };
  cbs.onSessionLockChanged = [&](bool locked) { flags.sessionLocked.store(locked); };
  cbs.onDisplayChanged = [&]() { flags.displayChanged.store(true); };
  auto shellRes = shell.create(std::move(cbs), WRISTDESK_ACTIVATE_MSG);
  if (!shellRes) {
    logger.log(wd::app::LogLevel::Warn, "shell", shellRes.error().messageId);
  } else if (!shell.hasTrayIcon()) {
    logger.log(wd::app::LogLevel::Warn, "shell", "tray icon registration failed");
  }

  logger.log(wd::app::LogLevel::Info, "app", "WristDesk starting");

  std::jthread worker([&]() {
    WristDeskApp app(logger, store, shell, flags);
    app.run();
  });

  while (!flags.quit.load(std::memory_order_acquire)) {
    shell.pumpMessages();
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }

  worker.join();
  shell.destroy();
  logger.log(wd::app::LogLevel::Info, "app", "WristDesk exited cleanly");
  return 0;
}
