#include "platform/openvr/openvr_backend.hpp"

#include <openvr.h>
#include <nlohmann/json.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <thread>
#include <unordered_set>

#include "platform/win32/win32_utils.hpp"

namespace wd::platform {

namespace {

vr::HmdMatrix34_t toVrMatrix(const domain::Pose& p) {
  const auto m = domain::poseToMatrix34(p);
  vr::HmdMatrix34_t out{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 4; ++c) {
      out.m[r][c] = m.m[r][c];
    }
  }
  return out;
}

std::optional<domain::Pose> fromVrMatrix(const vr::HmdMatrix34_t& m) {
  domain::Matrix34 in{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 4; ++c) {
      in.m[r][c] = m.m[r][c];
    }
  }
  return domain::matrix34ToPose(in);
}

std::string getTrackedStringProp(vr::TrackedDeviceIndex_t idx, vr::ETrackedDeviceProperty prop) {
  if (!vr::VRSystem()) return {};
  char buf[256]{};
  vr::ETrackedPropertyError err = vr::TrackedProp_Success;
  vr::VRSystem()->GetStringTrackedDeviceProperty(idx, prop, buf, sizeof(buf), &err);
  if (err != vr::TrackedProp_Success) return {};
  return std::string(buf);
}

domain::Ray aimRayFromPose(const domain::Pose& p) {
  const domain::Vec3 fwd = domain::transformVector(p, {0.0f, 0.0f, -1.0f});
  return {p.position, fwd};
}

}  // namespace

OpenVrSession::~OpenVrSession() {
  shutdown();
}

domain::VoidResult OpenVrSession::initialize() {
  if (ready_) return domain::okVoid();
  vr::EVRInitError err = vr::VRInitError_None;
  vr::IVRSystem* sys = vr::VR_Init(&err, vr::VRApplication_Overlay);
  if (err != vr::VRInitError_None || !sys) {
    return domain::Error::make(
        domain::ErrorDomain::Runtime,
        "openvr.init_failed",
        static_cast<std::int32_t>(err),
        domain::RecoveryKind::ReconnectRuntime,
        vr::VR_GetVRInitErrorAsEnglishDescription(err));
  }
  if (!vr::VROverlay() || !vr::VRInput() || !vr::VRApplications()) {
    vr::VR_Shutdown();
    return domain::Error::make(
        domain::ErrorDomain::Runtime,
        "openvr.missing_interface",
        0,
        domain::RecoveryKind::UserActionRequired);
  }
  epoch_ = domain::RuntimeEpoch{nextEpoch_++};
  ready_ = true;
  return domain::okVoid();
}

void OpenVrSession::shutdown() {
  if (ready_) {
    vr::VR_Shutdown();
    ready_ = false;
  }
}

std::optional<std::int32_t> OpenVrSession::getRecommendedAdapterIndex() const {
  if (!ready_ || !vr::VRSystem()) return std::nullopt;
  int32_t idx = -1;
  vr::VRSystem()->GetDXGIOutputInfo(&idx);
  if (idx < 0) return std::nullopt;
  return idx;
}

std::vector<app::RuntimeEvent> OpenVrSession::pollEvents(std::uint32_t maxEvents) {
  std::vector<app::RuntimeEvent> out;
  if (!ready_ || !vr::VRSystem()) return out;

  vr::VREvent_t ev{};
  std::uint32_t count = 0;
  while (count < maxEvents && vr::VRSystem()->PollNextEvent(&ev, sizeof(ev))) {
    ++count;
    app::RuntimeEvent re{};
    re.deviceIndex = ev.trackedDeviceIndex;
    switch (ev.eventType) {
      case vr::VREvent_Quit:
        re.kind = app::RuntimeEvent::Kind::QuitRequested;
        out.push_back(re);
        break;
      case vr::VREvent_DashboardActivated:
        re.kind = app::RuntimeEvent::Kind::DashboardActivated;
        out.push_back(re);
        break;
      case vr::VREvent_DashboardDeactivated:
        re.kind = app::RuntimeEvent::Kind::DashboardDeactivated;
        out.push_back(re);
        break;
      case vr::VREvent_TrackedDeviceActivated:
        re.kind = app::RuntimeEvent::Kind::DeviceActivated;
        out.push_back(re);
        break;
      case vr::VREvent_TrackedDeviceDeactivated:
        re.kind = app::RuntimeEvent::Kind::DeviceDeactivated;
        out.push_back(re);
        break;
      case vr::VREvent_TrackedDeviceRoleChanged:
        re.kind = app::RuntimeEvent::Kind::TrackedDeviceRoleChanged;
        out.push_back(re);
        break;
      case vr::VREvent_ActionBindingReloaded:
        re.kind = app::RuntimeEvent::Kind::ActionBindingsChanged;
        out.push_back(re);
        break;
      case vr::VREvent_ChaperoneUniverseHasChanged:
      case vr::VREvent_StandingZeroPoseReset:
        re.kind = app::RuntimeEvent::Kind::ChaperoneChanged;
        out.push_back(re);
        break;
      default:
        break;
    }
  }
  return out;
}

void OpenVrSession::acknowledgeQuitExiting() {
  if (ready_ && vr::VRSystem()) {
    vr::VRSystem()->AcknowledgeQuit_Exiting();
  }
}

app::PoseFrame OpenVrSession::samplePoses() {
  app::PoseFrame pf{};
  pf.runtimeEpoch = epoch_;
  pf.sampleTime = domain::SystemClock{}.now();
  if (!ready_ || !vr::VRSystem()) return pf;

  vr::ETrackedPropertyError pErr = vr::TrackedProp_Success;
  const float freq = vr::VRSystem()->GetFloatTrackedDeviceProperty(
      vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float, &pErr);
  if (pErr == vr::TrackedProp_Success && freq >= 40.0f && freq <= 240.0f) {
    pf.hmdRefreshHz = freq;
  }

  vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount]{};
  vr::VRSystem()->GetDeviceToAbsoluteTrackingPose(
      vr::TrackingUniverseStanding, 0.0f, poses, vr::k_unMaxTrackedDeviceCount);

  const auto& hmd = poses[vr::k_unTrackedDeviceIndex_Hmd];
  if (hmd.bDeviceIsConnected && hmd.bPoseIsValid) {
    if (auto p = fromVrMatrix(hmd.mDeviceToAbsoluteTracking)) {
      pf.hmdValid = true;
      pf.hmdPose = *p;
    }
  }

  const auto leftIdx = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
      vr::TrackedControllerRole_LeftHand);
  if (leftIdx < vr::k_unMaxTrackedDeviceCount) {
    const auto& lp = poses[leftIdx];
    pf.leftConnected = lp.bDeviceIsConnected;
    pf.leftControllerType = getTrackedStringProp(leftIdx, vr::Prop_ControllerType_String);
    if (lp.bPoseIsValid) {
      if (auto p = fromVrMatrix(lp.mDeviceToAbsoluteTracking)) {
        pf.leftPoseValid = true;
        pf.leftControllerPose = *p;
      }
    }
  }

  const auto rightIdx = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(
      vr::TrackedControllerRole_RightHand);
  if (rightIdx < vr::k_unMaxTrackedDeviceCount) {
    const auto& rp = poses[rightIdx];
    pf.rightConnected = rp.bDeviceIsConnected;
    pf.rightControllerType = getTrackedStringProp(rightIdx, vr::Prop_ControllerType_String);
    if (rp.bPoseIsValid) {
      if (auto p = fromVrMatrix(rp.mDeviceToAbsoluteTracking)) {
        pf.rightPoseValid = true;
        pf.rightControllerPose = *p;
      }
    }
  }
  return pf;
}

bool OpenVrSession::waitFrameSync(std::uint32_t timeoutMs) {
  if (!ready_ || !vr::VROverlay()) return false;
  return vr::VROverlay()->WaitFrameSync(timeoutMs) == vr::VROverlayError_None;
}

OpenVrOverlayHost::OpenVrOverlayHost(std::string keyPrefix) : keyPrefix_(std::move(keyPrefix)) {}

OpenVrOverlayHost::~OpenVrOverlayHost() {
  destroyOverlays();
}

domain::VoidResult OpenVrOverlayHost::createOverlays() {
  if (!vr::VROverlay()) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.runtime_missing");
  }
  destroyOverlays();

  auto createNormal = [&](app::OverlaySlot slot, const char* suffix, const char* name) -> domain::VoidResult {
    vr::VROverlayHandle_t h = vr::k_ulOverlayHandleInvalid;
    const std::string key = keyPrefix_ + suffix;
    const auto err = vr::VROverlay()->CreateOverlay(key.c_str(), name, &h);
    if (err != vr::VROverlayError_None || h == vr::k_ulOverlayHandleInvalid) {
      return domain::Error::make(
          domain::ErrorDomain::Overlay, "overlay.create_failed", static_cast<std::int32_t>(err),
          domain::RecoveryKind::ReconnectRuntime, key);
    }
    // Normal panels use our own ray hit-testing (spec 7.1.7).
    vr::VROverlay()->SetOverlayInputMethod(h, vr::VROverlayInputMethod_None);
    vr::VROverlay()->HideOverlay(h);
    handles_[static_cast<std::size_t>(slot)] = h;
    return domain::okVoid();
  };

  if (auto r = createNormal(app::OverlaySlot::Desktop, ".desktop", "WristDesk Desktop"); !r) return r;
  if (auto r = createNormal(app::OverlaySlot::Watch, ".watch", "WristDesk Watch"); !r) return r;
  if (auto r = createNormal(app::OverlaySlot::Keyboard, ".keyboard", "WristDesk Keyboard"); !r) return r;
  if (auto r = createNormal(app::OverlaySlot::Settings, ".settings", "WristDesk Settings"); !r) return r;
  if (auto r = createNormal(app::OverlaySlot::Pointer, ".pointer", "WristDesk Pointer"); !r) return r;
  if (auto r = createNormal(app::OverlaySlot::VoiceIsland, ".voice_island", "WristDesk Voice Island"); !r) return r;

  // Dashboard overlay pair
  vr::VROverlayHandle_t dashMain = vr::k_ulOverlayHandleInvalid;
  vr::VROverlayHandle_t dashThumb = vr::k_ulOverlayHandleInvalid;
  const std::string dashKey = keyPrefix_ + ".dashboard";
  const auto derr = vr::VROverlay()->CreateDashboardOverlay(
      dashKey.c_str(), "WristDesk", &dashMain, &dashThumb);
  if (derr != vr::VROverlayError_None || dashMain == vr::k_ulOverlayHandleInvalid) {
    return domain::Error::make(
        domain::ErrorDomain::Overlay, "overlay.dashboard_create_failed", static_cast<std::int32_t>(derr));
  }
  vr::VROverlay()->SetOverlayInputMethod(dashMain, vr::VROverlayInputMethod_Mouse);
  vr::VROverlay()->SetOverlayWidthInMeters(dashMain, 1.5f);
  handles_[static_cast<std::size_t>(app::OverlaySlot::Dashboard)] = dashMain;
  dashboardThumbHandle_ = dashThumb;
  dashboardScaleX_ = 1.0f;
  dashboardScaleY_ = 1.0f;

  // Deterministic sort order (spec 8.2.2)
  setSortOrder(app::OverlaySlot::Desktop, 10);
  setSortOrder(app::OverlaySlot::Watch, 20);
  setSortOrder(app::OverlaySlot::Settings, 30);
  setSortOrder(app::OverlaySlot::Keyboard, 40);
  setSortOrder(app::OverlaySlot::VoiceIsland, 45);
  setSortOrder(app::OverlaySlot::Pointer, 60);
  return domain::okVoid();
}

void OpenVrOverlayHost::destroyOverlays() {
  if (!vr::VROverlay()) {
    handles_.fill(0);
    dashboardThumbHandle_ = 0;
    return;
  }
  for (std::size_t i = 0; i < handles_.size(); ++i) {
    const auto h = static_cast<vr::VROverlayHandle_t>(handles_[i]);
    if (h != vr::k_ulOverlayHandleInvalid) {
      vr::VROverlay()->HideOverlay(h);
      vr::VROverlay()->ClearOverlayTexture(h);
      vr::VROverlay()->DestroyOverlay(h);
      handles_[i] = vr::k_ulOverlayHandleInvalid;
    }
  }
  dashboardThumbHandle_ = vr::k_ulOverlayHandleInvalid;
}

domain::VoidResult OpenVrOverlayHost::setVisible(app::OverlaySlot slot, bool visible) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle");
  }
  const auto err = visible ? vr::VROverlay()->ShowOverlay(h) : vr::VROverlay()->HideOverlay(h);
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.visibility_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setWidthMeters(app::OverlaySlot slot, float widthMeters) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle");
  }
  const auto err = vr::VROverlay()->SetOverlayWidthInMeters(h, widthMeters);
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.width_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setAlpha(app::OverlaySlot slot, float alpha) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle");
  }
  const auto err = vr::VROverlay()->SetOverlayAlpha(h, std::clamp(alpha, 0.0f, 1.0f));
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.alpha_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setTransformAbsolute(app::OverlaySlot slot, const domain::Pose& worldFromPanel) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle");
  }
  vr::HmdMatrix34_t mat = toVrMatrix(worldFromPanel);
  const auto err = vr::VROverlay()->SetOverlayTransformAbsolute(h, vr::TrackingUniverseStanding, &mat);
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.transform_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setTransformDeviceRelative(
    app::OverlaySlot slot, domain::Hand hand, const domain::Pose& handFromPanel) {
  if (!vr::VROverlay() || !vr::VRSystem()) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  }
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid) return domain::okVoid();

  const auto role = (hand == domain::Hand::Right) ? vr::TrackedControllerRole_RightHand
                                                  : vr::TrackedControllerRole_LeftHand;
  const auto devIdx = vr::VRSystem()->GetTrackedDeviceIndexForControllerRole(role);
  if (devIdx == vr::k_unTrackedDeviceIndexInvalid) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.controller_missing");
  }
  vr::HmdMatrix34_t mat = toVrMatrix(handFromPanel);
  const auto err = vr::VROverlay()->SetOverlayTransformTrackedDeviceRelative(h, devIdx, &mat);
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.rel_transform_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setSortOrder(app::OverlaySlot slot, std::uint32_t sortOrder) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid) return domain::okVoid();
  vr::VROverlay()->SetOverlaySortOrder(h, sortOrder);
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::clearTexture(app::OverlaySlot slot) {
  if (!vr::VROverlay()) return domain::okVoid();
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h != vr::k_ulOverlayHandleInvalid) {
    vr::VROverlay()->ClearOverlayTexture(h);
  }
  return domain::okVoid();
}

std::vector<app::DashboardMouseEvent> OpenVrOverlayHost::pollDashboardEvents(std::uint32_t maxEvents) {
  std::vector<app::DashboardMouseEvent> out;
  if (!vr::VROverlay()) return out;
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(app::OverlaySlot::Dashboard)]);
  if (h == vr::k_ulOverlayHandleInvalid) return out;

  vr::VREvent_t ev{};
  std::uint32_t count = 0;
  const float sx = dashboardScaleX_ > 0.0f ? dashboardScaleX_ : 1.0f;
  const float sy = dashboardScaleY_ > 0.0f ? dashboardScaleY_ : 1.0f;
  while (count < maxEvents && vr::VROverlay()->PollNextOverlayEvent(h, &ev, sizeof(ev))) {
    ++count;
    // Normalize VREvent_Mouse_t by actual configured mouse scale AND flip Y from bottom-left (fixes H02!).
    const float u = ev.data.mouse.x / sx;
    const float v = 1.0f - (ev.data.mouse.y / sy);
    if (ev.eventType == vr::VREvent_MouseMove) {
      out.push_back({app::DashboardMouseEvent::Kind::Move, {u, v}});
    } else if (ev.eventType == vr::VREvent_MouseButtonDown) {
      if (ev.data.mouse.button == vr::VRMouseButton_Left) {
        out.push_back({app::DashboardMouseEvent::Kind::Down, {u, v}});
      }
    } else if (ev.eventType == vr::VREvent_MouseButtonUp) {
      if (ev.data.mouse.button == vr::VRMouseButton_Left) {
        out.push_back({app::DashboardMouseEvent::Kind::Up, {u, v}});
      }
    }
  }
  return out;
}

void OpenVrOverlayHost::showDashboard() {
  if (!vr::VROverlay()) return;
  const std::string dashKey = keyPrefix_ + ".dashboard";
  vr::VROverlay()->ShowDashboard(dashKey.c_str());
}

domain::VoidResult OpenVrOverlayHost::submitD3D11Texture(
    app::OverlaySlot slot, ID3D11Texture2D* texture, bool isLinearColor) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(slot)]);
  if (h == vr::k_ulOverlayHandleInvalid || !texture) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle_or_tex");
  }
  vr::Texture_t tex{};
  tex.handle = texture;
  tex.eType = vr::TextureType_DirectX;
  tex.eColorSpace = isLinearColor ? vr::ColorSpace_Linear : vr::ColorSpace_Gamma;
  const auto err = vr::VROverlay()->SetOverlayTexture(h, &tex);
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Overlay, "overlay.set_texture_failed", static_cast<std::int32_t>(err),
        domain::RecoveryKind::RebuildResource);
  }
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setDashboardMouseScale(float width, float height) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  const auto h = static_cast<vr::VROverlayHandle_t>(handles_[static_cast<std::size_t>(app::OverlaySlot::Dashboard)]);
  if (h == vr::k_ulOverlayHandleInvalid) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle");
  }
  vr::HmdVector2_t scale{width, height};
  const auto err = vr::VROverlay()->SetOverlayMouseScale(h, &scale);
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.mouse_scale_failed", static_cast<std::int32_t>(err));
  }
  dashboardScaleX_ = (width > 0.0f) ? width : 1.0f;
  dashboardScaleY_ = (height > 0.0f) ? height : 1.0f;
  return domain::okVoid();
}

domain::VoidResult OpenVrOverlayHost::setDashboardThumbnailFromFile(const std::string& absUtf8Path) {
  if (!vr::VROverlay()) return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.no_runtime");
  if (dashboardThumbHandle_ == vr::k_ulOverlayHandleInvalid || absUtf8Path.empty()) {
    return domain::Error::make(domain::ErrorDomain::Overlay, "overlay.invalid_handle");
  }
  const auto err = vr::VROverlay()->SetOverlayFromFile(
      static_cast<vr::VROverlayHandle_t>(dashboardThumbHandle_), absUtf8Path.c_str());
  if (err != vr::VROverlayError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Overlay, "overlay.thumbnail_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

std::uint64_t OpenVrOverlayHost::rawHandle(app::OverlaySlot slot) const {
  return handles_[static_cast<std::size_t>(slot)];
}

domain::VoidResult SteamVrActions::loadManifest(const std::string& absoluteUtf8Path) {
  if (!vr::VRInput()) {
    return domain::Error::make(domain::ErrorDomain::Actions, "actions.no_runtime");
  }
  const auto err = vr::VRInput()->SetActionManifestPath(absoluteUtf8Path.c_str());
  if (err != vr::VRInputError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Actions, "actions.manifest_failed", static_cast<std::int32_t>(err));
  }
  vr::VRInput()->GetActionSetHandle("/actions/base", &setBase_);
  vr::VRInput()->GetActionSetHandle("/actions/panel", &setPanel_);
  vr::VRInput()->GetActionSetHandle("/actions/scroll", &setScroll_);
  vr::VRInput()->GetActionSetHandle("/actions/panel_aux", &setPanelAux_);
  vr::VRInput()->GetInputSourceHandle("/user/hand/left", &srcLeft_);
  vr::VRInput()->GetInputSourceHandle("/user/hand/right", &srcRight_);
  vr::VRInput()->GetActionHandle("/actions/base/in/aim", &actAim_);
  vr::VRInput()->GetActionHandle("/actions/base/in/recall", &actRecall_);
  vr::VRInput()->GetActionHandle("/actions/panel/in/select", &actSelect_);
  vr::VRInput()->GetActionHandle("/actions/panel/in/select_value", &actSelectValue_);
  vr::VRInput()->GetActionHandle("/actions/panel/in/grab", &actGrab_);
  vr::VRInput()->GetActionHandle("/actions/panel/in/grab_value", &actGrabValue_);
  vr::VRInput()->GetActionHandle("/actions/panel/out/tick", &actTick_);
  vr::VRInput()->GetActionHandle("/actions/scroll/in/axis", &actAxis_);
  vr::VRInput()->GetActionHandle("/actions/panel_aux/in/secondary", &actSecondary_);
  vr::VRInput()->GetActionHandle("/actions/panel_aux/in/cancel", &actCancel_);
  vr::VRInput()->GetActionHandle("/actions/panel_aux/in/text_select", &actTextSelect_);
  prevBlockedPanelLeft_ = false;
  prevBlockedPanelRight_ = false;
  prevBlockedScrollLeft_ = false;
  prevBlockedScrollRight_ = false;
  loaded_ = (setBase_ != 0 && setPanel_ != 0 && setScroll_ != 0 && actAim_ != 0 && actSelect_ != 0);
  return loaded_ ? domain::okVoid()
                 : domain::Error::make(domain::ErrorDomain::Actions, "actions.handles_missing");
}

app::ActionFrame SteamVrActions::update(
    bool activatePanelSet,
    const app::PoseFrame& poses,
    bool blockSceneLeft,
    bool blockSceneRight,
    bool blockScrollRight) {
  app::ActionFrame out{};
  out.left.hand = domain::Hand::Left;
  out.right.hand = domain::Hand::Right;
  out.left.connected = poses.leftConnected;
  out.right.connected = poses.rightConnected;
  if (!loaded_ || !vr::VRInput()) return out;

  const bool wantScrollRightBlock = blockSceneRight || blockScrollRight;
  const bool needReleasePanelLeft = prevBlockedPanelLeft_ && !blockSceneLeft;
  const bool needReleasePanelRight = prevBlockedPanelRight_ && !blockSceneRight;
  const bool needReleaseScrollLeft = prevBlockedScrollLeft_ && !blockSceneLeft;
  const bool needReleaseScrollRight = prevBlockedScrollRight_ && !wantScrollRightBlock;
  const bool anyReleaseFrame =
      needReleasePanelLeft || needReleasePanelRight ||
      needReleaseScrollLeft || needReleaseScrollRight;
  const bool panelSetNeeded =
      activatePanelSet || blockSceneLeft || blockSceneRight || wantScrollRightBlock || anyReleaseFrame;

  vr::VRActiveActionSet_t sets[6]{};
  sets[0].ulActionSet = setBase_;
  sets[0].ulRestrictedToDevice = vr::k_ulInvalidInputValueHandle;
  sets[0].nPriority = 0;
  uint32_t setCount = 1;
  if (panelSetNeeded) {
    if (activatePanelSet || blockSceneLeft || needReleasePanelLeft) {
      sets[setCount].ulActionSet = setPanel_;
      sets[setCount].ulRestrictedToDevice = srcLeft_;
      sets[setCount].nPriority = blockSceneLeft ? vr::k_nActionSetOverlayGlobalPriorityMin : 0;
      ++setCount;
    }
    if (activatePanelSet || blockSceneRight || needReleasePanelRight) {
      sets[setCount].ulActionSet = setPanel_;
      sets[setCount].ulRestrictedToDevice = srcRight_;
      sets[setCount].nPriority = blockSceneRight ? vr::k_nActionSetOverlayGlobalPriorityMin : 0;
      ++setCount;
    }
    if (setScroll_ != 0) {
      if (activatePanelSet || blockSceneLeft || needReleaseScrollLeft) {
        sets[setCount].ulActionSet = setScroll_;
        sets[setCount].ulRestrictedToDevice = srcLeft_;
        sets[setCount].nPriority = blockSceneLeft ? vr::k_nActionSetOverlayGlobalPriorityMin : 0;
        ++setCount;
      }
      if (activatePanelSet || wantScrollRightBlock || needReleaseScrollRight) {
        sets[setCount].ulActionSet = setScroll_;
        sets[setCount].ulRestrictedToDevice = srcRight_;
        sets[setCount].nPriority = wantScrollRightBlock ? vr::k_nActionSetOverlayGlobalPriorityMin : 0;
        ++setCount;
      }
    }
    if (setPanelAux_ != 0 && activatePanelSet) {
      // Never elevate auxiliary buttons (B/X/A) to global overlay priority so OVRAS stays free.
      sets[setCount].ulActionSet = setPanelAux_;
      sets[setCount].ulRestrictedToDevice = vr::k_ulInvalidInputValueHandle;
      sets[setCount].nPriority = 0;
      ++setCount;
    }
  }
  if (vr::VRInput()->UpdateActionState(sets, sizeof(vr::VRActiveActionSet_t), setCount) !=
      vr::VRInputError_None) {
    return out;
  }
  prevBlockedPanelLeft_ = blockSceneLeft;
  prevBlockedPanelRight_ = blockSceneRight;
  prevBlockedScrollLeft_ = blockSceneLeft;
  prevBlockedScrollRight_ = wantScrollRightBlock;

  bool anyAimBound = false;
  bool anySelectBound = false;

  auto readHand = [&](domain::Hand hand, std::uint64_t src, bool poseFallbackOk,
                      const domain::Pose& fallbackPose, bool& prevAnalogDown,
                      bool& prevAnalogGrab,
                      domain::HandActionState& dst, bool& recallHeld) {
    vr::InputPoseActionData_t aimData{};
    const auto perr = vr::VRInput()->GetPoseActionDataRelativeToNow(
        actAim_, vr::TrackingUniverseStanding, 0.0f, &aimData, sizeof(aimData), src);
    if (perr == vr::VRInputError_None && aimData.bActive && aimData.pose.bPoseIsValid) {
      if (auto p = fromVrMatrix(aimData.pose.mDeviceToAbsoluteTracking)) {
        dst.poseValid = true;
        dst.aimBound = true;
        dst.handPose = *p;
        dst.aimRay = aimRayFromPose(*p);
        anyAimBound = true;
      }
    } else if (poseFallbackOk) {
      dst.poseValid = true;
      dst.handPose = fallbackPose;
      dst.aimRay = aimRayFromPose(fallbackPose);
    }

    vr::InputDigitalActionData_t rec{};
    if (actRecall_ && vr::VRInput()->GetDigitalActionData(actRecall_, &rec, sizeof(rec), src) == vr::VRInputError_None) {
      recallHeld = rec.bActive && rec.bState;
    }

    if (panelSetNeeded) {
      vr::InputDigitalActionData_t sel{};
      bool hasDigitalSel = false;
      if (vr::VRInput()->GetDigitalActionData(actSelect_, &sel, sizeof(sel), src) == vr::VRInputError_None &&
          sel.bActive) {
        hasDigitalSel = true;
        dst.selectBound = true;
        dst.neutralSampleValid = true;
        dst.selectDown = sel.bState;
        dst.selectJustPressed = sel.bChanged && sel.bState;
        dst.selectJustReleased = sel.bChanged && !sel.bState;
        anySelectBound = true;
      }
      if (!hasDigitalSel && actSelectValue_) {
        vr::InputAnalogActionData_t av{};
        if (vr::VRInput()->GetAnalogActionData(actSelectValue_, &av, sizeof(av), src) == vr::VRInputError_None &&
            av.bActive) {
          const bool nextDown = prevAnalogDown ? (av.x > 0.45f) : (av.x >= 0.75f);
          dst.selectBound = true;
          dst.neutralSampleValid = true;
          dst.selectDown = nextDown;
          dst.selectJustPressed = !prevAnalogDown && nextDown;
          dst.selectJustReleased = prevAnalogDown && !nextDown;
          prevAnalogDown = nextDown;
          anySelectBound = true;
        }
      }

      vr::InputDigitalActionData_t grp{};
      bool hasDigitalGrab = false;
      if (actGrab_ &&
          vr::VRInput()->GetDigitalActionData(actGrab_, &grp, sizeof(grp), src) == vr::VRInputError_None &&
          grp.bActive) {
        hasDigitalGrab = true;
        dst.grabBound = true;
        dst.grabDown = grp.bState;
        dst.grabJustPressed = grp.bChanged && grp.bState;
        dst.grabJustReleased = grp.bChanged && !grp.bState;
      }
      if (!hasDigitalGrab && actGrabValue_) {
        vr::InputAnalogActionData_t gv{};
        if (vr::VRInput()->GetAnalogActionData(actGrabValue_, &gv, sizeof(gv), src) == vr::VRInputError_None &&
            gv.bActive) {
          const bool nextDown = prevAnalogGrab ? (gv.x > 0.40f) : (gv.x >= 0.60f);
          dst.grabBound = true;
          dst.grabDown = nextDown;
          dst.grabJustPressed = !prevAnalogGrab && nextDown;
          dst.grabJustReleased = prevAnalogGrab && !nextDown;
          prevAnalogGrab = nextDown;
        }
      }

      vr::InputDigitalActionData_t sec{};
      if (actSecondary_ && vr::VRInput()->GetDigitalActionData(actSecondary_, &sec, sizeof(sec), src) == vr::VRInputError_None && sec.bActive) {
        dst.secondaryDown = sec.bState;
        dst.secondaryJustPressed = sec.bChanged && sec.bState;
        dst.secondaryJustReleased = sec.bChanged && !sec.bState;
      }

      vr::InputDigitalActionData_t can{};
      if (actCancel_ && vr::VRInput()->GetDigitalActionData(actCancel_, &can, sizeof(can), src) == vr::VRInputError_None && can.bActive) {
        dst.cancelJustPressed = can.bChanged && can.bState;
      }

      vr::InputDigitalActionData_t ts{};
      if (actTextSelect_ && vr::VRInput()->GetDigitalActionData(actTextSelect_, &ts, sizeof(ts), src) == vr::VRInputError_None && ts.bActive) {
        dst.textSelectDown = ts.bState;
      }

      vr::InputAnalogActionData_t ax{};
      if (actAxis_ && vr::VRInput()->GetAnalogActionData(actAxis_, &ax, sizeof(ax), src) == vr::VRInputError_None && ax.bActive) {
        dst.axis = {ax.x, ax.y};
      }
    }
    (void)hand;
  };

  readHand(domain::Hand::Left, srcLeft_, poses.leftPoseValid, poses.leftControllerPose,
           prevAnalogDownLeft_, prevAnalogGrabLeft_, out.left, out.recallHeldLeft);
  readHand(domain::Hand::Right, srcRight_, poses.rightPoseValid, poses.rightControllerPose,
           prevAnalogDownRight_, prevAnalogGrabRight_, out.right, out.recallHeldRight);
  // Per-hand readiness so Left(aim)+Right(select) never falsely reports ready (fixes D07!).
  out.leftReady = out.left.aimBound && (!panelSetNeeded || out.left.selectBound);
  out.rightReady = out.right.aimBound && (!panelSetNeeded || out.right.selectBound);
  if (panelSetNeeded) {
    bound_ = out.leftReady || out.rightReady;
  } else {
    bound_ = anyAimBound;
  }
  out.panelSetActive = panelSetNeeded;
  out.actionsBound = bound_;
  (void)anySelectBound;
  return out;
}

void SteamVrActions::resetBindingState() {
  prevAnalogDownLeft_ = false;
  prevAnalogDownRight_ = false;
  prevAnalogGrabLeft_ = false;
  prevAnalogGrabRight_ = false;
  prevBlockedPanelLeft_ = false;
  prevBlockedPanelRight_ = false;
  prevBlockedScrollLeft_ = false;
  prevBlockedScrollRight_ = false;
  bound_ = false;
}

void SteamVrActions::triggerHaptic(domain::Hand hand, float durationSec, float frequencyHz, float amplitude) {
  if (!loaded_ || !actTick_ || !vr::VRInput()) return;
  const auto src = (hand == domain::Hand::Right) ? srcRight_ : srcLeft_;
  vr::VRInput()->TriggerHapticVibrationAction(actTick_, 0.0f, durationSec, frequencyHz, amplitude, src);
}

namespace {

std::wstring normalizePathKeyLower(const std::string& utf8Path) {
  if (utf8Path.empty()) return {};
  std::filesystem::path p(utf8ToWide(utf8Path));
  std::error_code ec;
  auto canonical = std::filesystem::weakly_canonical(p, ec);
  std::wstring norm = (!ec && !canonical.empty()) ? canonical.wstring() : p.lexically_normal().wstring();
  for (auto& ch : norm) {
    if (ch == L'/') ch = L'\\';
    ch = static_cast<wchar_t>(std::towlower(ch));
  }
  while (norm.size() > 3 && norm.back() == L'\\') {
    norm.pop_back();
  }
  return norm;
}

bool samePathCaseInsensitive(const std::string& a, const std::string& b) {
  const auto ka = normalizePathKeyLower(a);
  const auto kb = normalizePathKeyLower(b);
  return !ka.empty() && ka == kb;
}

bool manifestFileDefinesAppKey(const std::filesystem::path& manifestPath, const std::string& appKey) {
  std::ifstream ifs(manifestPath, std::ios::binary);
  if (!ifs.is_open()) return false;
  std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  const auto j = nlohmann::json::parse(raw, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return false;
  const auto appsIt = j.find("applications");
  if (appsIt == j.end() || !appsIt->is_array()) return false;
  for (const auto& entry : *appsIt) {
    if (!entry.is_object()) continue;
    const auto keyIt = entry.find("app_key");
    if (keyIt != entry.end() && keyIt->is_string() && keyIt->get<std::string>() == appKey) {
      return true;
    }
  }
  return false;
}

std::vector<std::filesystem::path> discoverSteamVrConfigDirs() {
  std::vector<std::filesystem::path> out;
  std::unordered_set<std::wstring> seen;
  auto pushUnique = [&](const std::filesystem::path& dir) {
    if (dir.empty()) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    const auto key = normalizePathKeyLower(wideToUtf8(dir.wstring()));
    if (!key.empty() && seen.insert(key).second) {
      out.push_back(dir);
    }
  };

  // 1. Official OpenVR path registry: %LOCALAPPDATA%\openvr\openvrpaths.vrpath
  const auto vrpathFile = localAppDataDir(L"openvr") / L"openvrpaths.vrpath";
  {
    std::ifstream ifs(vrpathFile, std::ios::binary);
    if (ifs.is_open()) {
      std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
      const auto j = nlohmann::json::parse(raw, nullptr, false);
      if (!j.is_discarded() && j.is_object()) {
        const auto cfgIt = j.find("config");
        if (cfgIt != j.end() && cfgIt->is_array()) {
          for (const auto& dirVal : *cfgIt) {
            if (!dirVal.is_string()) continue;
            pushUnique(std::filesystem::path(utf8ToWide(dirVal.get<std::string>())));
          }
        }
      }
    }
  }

  // 2. Fallback: HKCU\Software\Valve\Steam -> SteamPath\config
  HKEY hKey = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
    wchar_t buf[1024]{};
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    if (RegQueryValueExW(hKey, L"SteamPath", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
      pushUnique(std::filesystem::path(buf) / L"config");
    }
    RegCloseKey(hKey);
  }

  return out;
}

std::vector<std::filesystem::path> discoverSteamVrAppConfigPaths() {
  std::vector<std::filesystem::path> out;
  for (const auto& dir : discoverSteamVrConfigDirs()) {
    const auto cfg = dir / L"appconfig.json";
    std::error_code ec;
    if (std::filesystem::is_regular_file(cfg, ec)) {
      out.push_back(cfg);
    }
  }
  return out;
}

std::optional<bool> readSteamVrAutoLaunchAnyDir(const std::string& appKey) {
  for (const auto& dir : discoverSteamVrConfigDirs()) {
    if (auto val = readSteamVrAutoLaunchFromConfigDir(dir, appKey)) {
      return val;
    }
  }
  return std::nullopt;
}

bool isProcessRunningByName(const wchar_t* exeName) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  bool found = false;
  if (Process32FirstW(snap, &pe)) {
    do {
      if (_wcsicmp(pe.szExeFile, exeName) == 0) {
        found = true;
        break;
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  return found;
}

void removeManifestBestEffort(const std::string& manifestPath) {
  if (manifestPath.empty() || !vr::VRApplications()) return;
  const auto err = vr::VRApplications()->RemoveApplicationManifest(manifestPath.c_str());
  if (err == vr::VRApplicationError_None) return;

  // Try alternate path separator form in case OpenVR stored slashes differently.
  std::string alt = manifestPath;
  if (alt.find('\\') != std::string::npos) {
    std::replace(alt.begin(), alt.end(), '\\', '/');
  } else if (alt.find('/') != std::string::npos) {
    std::replace(alt.begin(), alt.end(), '/', '\\');
  }
  if (alt != manifestPath) {
    vr::VRApplications()->RemoveApplicationManifest(alt.c_str());
  }
}

std::string getRegisteredWorkingDir(const std::string& appKey) {
  if (!vr::VRApplications()) return {};
  char buf[1024]{};
  vr::EVRApplicationError err = vr::VRApplicationError_None;
  const uint32_t len = vr::VRApplications()->GetApplicationPropertyString(
      appKey.c_str(), vr::VRApplicationProperty_WorkingDirectory_String, buf, sizeof(buf), &err);
  if (err != vr::VRApplicationError_None || len == 0) return {};
  return std::string(buf);
}

}  // namespace

SteamVrManifestMatches findManifestEntriesInAppConfig(
    const std::filesystem::path& appConfigJsonPath,
    const std::string& targetManifestAbsPath,
    const std::string& appKey) {
  SteamVrManifestMatches result{};
  std::ifstream ifs(appConfigJsonPath, std::ios::binary);
  if (!ifs.is_open()) return result;

  std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  const auto j = nlohmann::json::parse(raw, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return result;

  const auto listIt = j.find("manifest_paths");
  if (listIt == j.end() || !listIt->is_array()) return result;

  for (const auto& item : *listIt) {
    if (!item.is_string()) continue;
    const std::string entry = item.get<std::string>();
    if (entry.empty()) continue;

    if (samePathCaseInsensitive(entry, targetManifestAbsPath)) {
      result.matchingTargetPaths.push_back(entry);
      continue;
    }

    const std::filesystem::path entryPath(utf8ToWide(entry));
    std::error_code ec;
    if (std::filesystem::is_regular_file(entryPath, ec)) {
      if (manifestFileDefinesAppKey(entryPath, appKey)) {
        result.staleManifestPaths.push_back(entry);
      }
    } else if (appKey == "org.wristdesk.overlay") {
      // Clean up orphaned/deleted wristdesk.vrmanifest entries pointing to moved folders.
      std::wstring fname = entryPath.filename().wstring();
      for (auto& ch : fname) ch = static_cast<wchar_t>(std::towlower(ch));
      if (fname == L"wristdesk.vrmanifest") {
        result.staleManifestPaths.push_back(entry);
      }
    }
  }
  return result;
}

std::optional<bool> readSteamVrAutoLaunchFromConfigDir(
    const std::filesystem::path& steamConfigDir,
    const std::string& appKey) {
  if (steamConfigDir.empty() || appKey.empty()) return std::nullopt;
  const auto cfgPath = steamConfigDir / L"vrappconfig" / utf8ToWide(appKey + ".vrappconfig");
  std::ifstream ifs(cfgPath, std::ios::binary);
  if (!ifs.is_open()) return std::nullopt;
  std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  const auto j = nlohmann::json::parse(raw, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return std::nullopt;
  const auto it = j.find("autolaunch");
  if (it != j.end() && it->is_boolean()) {
    return it->get<bool>();
  }
  return std::nullopt;
}

bool cleanupSteamVrRegistrationInConfigDir(
    const std::filesystem::path& steamConfigDir,
    const std::string& targetManifestAbsPath,
    const std::string& appKey) {
  if (steamConfigDir.empty() || appKey.empty()) return false;
  bool anyChanged = false;
  std::error_code ec;

  // 1. Delete `<steamConfigDir>/vrappconfig/<appKey>.vrappconfig` to clear SteamVR auto-launch.
  const auto vrAppCfg = steamConfigDir / L"vrappconfig" / utf8ToWide(appKey + ".vrappconfig");
  if (std::filesystem::exists(vrAppCfg, ec)) {
    if (std::filesystem::remove(vrAppCfg, ec)) {
      anyChanged = true;
    }
  }

  // 2. Remove matching `appKey` manifest entries from `<steamConfigDir>/appconfig.json`.
  const auto appCfgPath = steamConfigDir / L"appconfig.json";
  std::ifstream ifs(appCfgPath, std::ios::binary);
  if (!ifs.is_open()) return anyChanged;

  std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  ifs.close();
  auto j = nlohmann::json::parse(raw, nullptr, false);
  if (j.is_discarded() || !j.is_object()) return anyChanged;

  auto listIt = j.find("manifest_paths");
  if (listIt == j.end() || !listIt->is_array()) return anyChanged;

  nlohmann::json filtered = nlohmann::json::array();
  bool removedAny = false;
  for (const auto& item : *listIt) {
    if (!item.is_string()) {
      filtered.push_back(item);
      continue;
    }
    const std::string entry = item.get<std::string>();
    bool shouldRemove = false;
    if (!targetManifestAbsPath.empty() && samePathCaseInsensitive(entry, targetManifestAbsPath)) {
      shouldRemove = true;
    } else {
      const std::filesystem::path entryPath(utf8ToWide(entry));
      std::error_code fec;
      if (std::filesystem::is_regular_file(entryPath, fec)) {
        if (manifestFileDefinesAppKey(entryPath, appKey)) {
          shouldRemove = true;
        }
      } else if (appKey == "org.wristdesk.overlay") {
        std::wstring fname = entryPath.filename().wstring();
        for (auto& ch : fname) ch = static_cast<wchar_t>(std::towlower(ch));
        if (fname == L"wristdesk.vrmanifest") {
          shouldRemove = true;
        }
      }
    }
    if (shouldRemove) {
      removedAny = true;
    } else {
      filtered.push_back(item);
    }
  }

  if (removedAny) {
    j["manifest_paths"] = std::move(filtered);
    const std::string updated = j.dump(3) + "\n";
    auto tmpPath = appCfgPath;
    tmpPath += L".wristdesk.tmp";
    {
      std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
      if (ofs.is_open()) {
        ofs.write(updated.data(), static_cast<std::streamsize>(updated.size()));
        ofs.flush();
      }
    }
    if (MoveFileExW(tmpPath.c_str(), appCfgPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      anyChanged = true;
    } else {
      std::filesystem::remove(tmpPath, ec);
    }
  }
  return anyChanged;
}

void unregisterSteamVrApplicationOnUninstall(
    const std::string& manifestAbsPath,
    const std::string& appKey) {
  if (appKey.empty()) return;

  // 1. If SteamVR (vrserver.exe) is currently running, unregister via OpenVR Utility API first
  //    so vrserver updates its in-memory state immediately (never starts SteamVR if not running!).
  if (isProcessRunningByName(L"vrserver.exe") && vr::VR_IsRuntimeInstalled()) {
    vr::EVRInitError initErr = vr::VRInitError_None;
    vr::VR_Init(&initErr, vr::VRApplication_Utility);
    if (initErr == vr::VRInitError_None && vr::VRApplications()) {
      vr::VRApplications()->SetApplicationAutoLaunch(appKey.c_str(), false);

      std::vector<std::string> toRemove;
      std::unordered_set<std::wstring> seen;
      auto pushRemove = [&](const std::string& p) {
        if (p.empty()) return;
        const auto k = normalizePathKeyLower(p);
        if (!k.empty() && seen.insert(k).second) toRemove.push_back(p);
      };

      pushRemove(manifestAbsPath);
      for (const auto& appCfg : discoverSteamVrAppConfigPaths()) {
        const auto m = findManifestEntriesInAppConfig(appCfg, manifestAbsPath, appKey);
        for (const auto& s : m.staleManifestPaths) pushRemove(s);
        for (const auto& t : m.matchingTargetPaths) pushRemove(t);
      }
      for (const auto& p : toRemove) {
        removeManifestBestEffort(p);
      }
      vr::VR_Shutdown();
    }
  }

  // 2. Always clean up vrappconfig/<appKey>.vrappconfig & appconfig.json on disk
  //    (handles uninstalls while SteamVR is closed, and ensures zero lingering entries).
  for (const auto& dir : discoverSteamVrConfigDirs()) {
    cleanupSteamVrRegistrationInConfigDir(dir, manifestAbsPath, appKey);
  }
}

domain::VoidResult OpenVrAppRegistration::ensureRegistered(
    const std::string& manifestAbsPath, const std::string& appKey) {
  if (!vr::VRApplications()) {
    return domain::Error::make(domain::ErrorDomain::Runtime, "reg.no_runtime");
  }

  std::vector<std::string> stalePaths;
  std::vector<std::string> targetAliases;
  std::unordered_set<std::wstring> seenStale;
  std::unordered_set<std::wstring> seenTarget;

  auto addStale = [&](const std::string& path) {
    if (path.empty() || samePathCaseInsensitive(path, manifestAbsPath)) return;
    const auto key = normalizePathKeyLower(path);
    if (!key.empty() && seenStale.insert(key).second) {
      stalePaths.push_back(path);
    }
  };
  auto addTargetAlias = [&](const std::string& path) {
    if (path.empty()) return;
    const auto key = normalizePathKeyLower(path);
    if (!key.empty() && seenTarget.insert(key).second) {
      targetAliases.push_back(path);
    }
  };

  // 1. Collect stale/duplicate manifest entries from SteamVR's appconfig.json (read-only).
  for (const auto& appCfg : discoverSteamVrAppConfigPaths()) {
    const auto matches = findManifestEntriesInAppConfig(appCfg, manifestAbsPath, appKey);
    for (const auto& s : matches.staleManifestPaths) addStale(s);
    for (const auto& t : matches.matchingTargetPaths) addTargetAlias(t);
  }

  // 2. Also derive candidate old manifest path from OpenVR's currently registered BinaryPath / WorkingDirectory.
  const std::string regBin = getRegisteredBinaryPath(appKey);
  if (!regBin.empty()) {
    const auto derived = std::filesystem::path(utf8ToWide(regBin)).parent_path() / L"wristdesk.vrmanifest";
    addStale(wideToUtf8(derived.wstring()));
  }
  const std::string regWorkDir = getRegisteredWorkingDir(appKey);
  if (!regWorkDir.empty()) {
    const auto derived = std::filesystem::path(utf8ToWide(regWorkDir)) / L"wristdesk.vrmanifest";
    addStale(wideToUtf8(derived.wstring()));
  }

  // 3. Remove all stale manifests first so SteamVR no longer resolves `appKey` to an older path.
  for (const auto& stale : stalePaths) {
    removeManifestBestEffort(stale);
  }

  // 4. Cycle target manifest removal if it was already registered (or appKey still cached) so
  //    SteamVR freshly reloads `appKey` from `manifestAbsPath` without requiring a SteamVR restart.
  const bool hadExistingTarget = !targetAliases.empty();
  for (const auto& alias : targetAliases) {
    removeManifestBestEffort(alias);
  }
  if (!hadExistingTarget && vr::VRApplications()->IsApplicationInstalled(appKey.c_str())) {
    removeManifestBestEffort(manifestAbsPath);
  }

  const auto err = vr::VRApplications()->AddApplicationManifest(manifestAbsPath.c_str(), false);
  if (err != vr::VRApplicationError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Runtime, "reg.add_manifest_failed", static_cast<std::int32_t>(err));
  }
  if (!vr::VRApplications()->IsApplicationInstalled(appKey.c_str())) {
    return domain::Error::make(domain::ErrorDomain::Runtime, "reg.verify_failed");
  }
  // Re-bind the running process to the freshly registered appKey entry.
  vr::VRApplications()->IdentifyApplication(/*unProcessId=*/0, appKey.c_str());
  return domain::okVoid();
}

bool OpenVrAppRegistration::isRegistered(const std::string& appKey) const {
  if (!vr::VRApplications()) return false;
  return vr::VRApplications()->IsApplicationInstalled(appKey.c_str());
}

bool OpenVrAppRegistration::isDashboardOverlayProperty(const std::string& appKey) const {
  if (!vr::VRApplications()) return false;
  vr::EVRApplicationError err = vr::VRApplicationError_None;
  const bool isDash = vr::VRApplications()->GetApplicationPropertyBool(
      appKey.c_str(), vr::VRApplicationProperty_IsDashboardOverlay_Bool, &err);
  return err == vr::VRApplicationError_None && isDash;
}

bool OpenVrAppRegistration::hasBuiltinSource(const std::string& appKey) const {
  if (!vr::VRApplications()) return false;
  char buf[128]{};
  vr::EVRApplicationError err = vr::VRApplicationError_None;
  const uint32_t len = vr::VRApplications()->GetApplicationPropertyString(
      appKey.c_str(), vr::VRApplicationProperty_Source_String, buf, sizeof(buf), &err);
  return err == vr::VRApplicationError_None && len > 0 && _stricmp(buf, "builtin") == 0;
}

bool OpenVrAppRegistration::getAutoLaunch(const std::string& appKey) const {
  if (!vr::VRApplications()) return false;
  if (vr::VRApplications()->GetApplicationAutoLaunch(appKey.c_str())) {
    // Cross-check disk vrappconfig in case runtime cache is lagging behind a recent disable.
    if (auto diskVal = readSteamVrAutoLaunchAnyDir(appKey)) {
      return *diskVal;
    }
    return true;
  }
  // SteamVR's client cache frequently returns false immediately after AddApplicationManifest
  // even when SetApplicationAutoLaunch succeeded and persisted autolaunch=true to vrappconfig.
  if (isRegistered(appKey)) {
    if (auto diskVal = readSteamVrAutoLaunchAnyDir(appKey)) {
      return *diskVal;
    }
  }
  return false;
}

domain::VoidResult OpenVrAppRegistration::setAutoLaunch(const std::string& appKey, bool enable) {
  if (!vr::VRApplications()) {
    return domain::Error::make(domain::ErrorDomain::Runtime, "reg.no_runtime");
  }
  if (!isRegistered(appKey) || !isDashboardOverlayProperty(appKey)) {
    return domain::Error::make(domain::ErrorDomain::Runtime, "reg.not_dashboard_app");
  }
  const auto err = vr::VRApplications()->SetApplicationAutoLaunch(appKey.c_str(), enable);
  if (err != vr::VRApplicationError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Runtime, "reg.set_autolaunch_failed", static_cast<std::int32_t>(err));
  }
  // Read back actual state from runtime (with brief retry for vrclient IPC sync) and disk vrappconfig.
  for (int attempt = 0; attempt < 10; ++attempt) {
    if (vr::VRApplications()->GetApplicationAutoLaunch(appKey.c_str()) == enable) {
      return domain::okVoid();
    }
    if (auto diskVal = readSteamVrAutoLaunchAnyDir(appKey); diskVal && *diskVal == enable) {
      return domain::okVoid();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  return domain::Error::make(domain::ErrorDomain::Runtime, "reg.autolaunch_mismatch");
}

domain::VoidResult OpenVrAppRegistration::removeRegistration(const std::string& manifestAbsPath) {
  if (!vr::VRApplications()) {
    return domain::Error::make(domain::ErrorDomain::Runtime, "reg.no_runtime");
  }
  const auto err = vr::VRApplications()->RemoveApplicationManifest(manifestAbsPath.c_str());
  if (err != vr::VRApplicationError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Runtime, "reg.remove_failed", static_cast<std::int32_t>(err));
  }
  return domain::okVoid();
}

std::string OpenVrAppRegistration::getRegisteredBinaryPath(const std::string& appKey) const {
  if (!vr::VRApplications()) return {};
  char buf[1024]{};
  vr::EVRApplicationError err = vr::VRApplicationError_None;
  const uint32_t len = vr::VRApplications()->GetApplicationPropertyString(
      appKey.c_str(), vr::VRApplicationProperty_BinaryPath_String, buf, sizeof(buf), &err);
  if (err != vr::VRApplicationError_None || len == 0) return {};
  return std::string(buf);
}

domain::VoidResult OpenVrAppRegistration::identifySessionApplication(
    const std::string& manifestAbsPath,
    const std::string& appKey,
    bool& outUsedTemporaryManifest) {
  outUsedTemporaryManifest = false;
  if (!vr::VRApplications()) {
    return domain::Error::make(domain::ErrorDomain::Runtime, "reg.no_runtime");
  }
  const bool alreadyInstalled = vr::VRApplications()->IsApplicationInstalled(appKey.c_str());
  if (!alreadyInstalled && !manifestAbsPath.empty()) {
    const auto addErr = vr::VRApplications()->AddApplicationManifest(manifestAbsPath.c_str(), /*bTemporary=*/true);
    if (addErr != vr::VRApplicationError_None) {
      return domain::Error::make(
          domain::ErrorDomain::Runtime, "reg.temp_manifest_failed", static_cast<std::int32_t>(addErr));
    }
    outUsedTemporaryManifest = true;
  }
  const auto idErr = vr::VRApplications()->IdentifyApplication(/*unProcessId=*/0, appKey.c_str());
  if (idErr != vr::VRApplicationError_None) {
    return domain::Error::make(
        domain::ErrorDomain::Runtime, "reg.identify_failed", static_cast<std::int32_t>(idErr));
  }
  return domain::okVoid();
}

}  // namespace wd::platform
