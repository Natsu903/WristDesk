#include "domain/anchor.hpp"

#include <cmath>

namespace wd::domain {

bool isValidCalibrationPose(const Pose& p) {
  if (!isValidPose(p)) return false;
  return length(p.position) <= 0.45f;
}

std::optional<Pose> clampWatchArmOffset(const Pose& localFromHand, float maxRadiusMeters) {
  if (!isValidPose(localFromHand) || !isFinite(maxRadiusMeters) || maxRadiusMeters <= 0.0f) {
    return std::nullopt;
  }
  Pose out = normalizePose(localFromHand);
  const float dist = length(out.position);
  if (dist > maxRadiusMeters && dist > 1e-6f) {
    out.position = out.position * (maxRadiusMeters / dist);
  }
  if (!isValidPose(out)) {
    return std::nullopt;
  }
  return out;
}

void GrabManipulator::begin(
    Hand hand,
    const Pose& worldFromHand,
    const Pose& worldFromPanel,
    float currentWidthMeters,
    float aspectHeightOverWidth,
    const Vec2& grabUv,
    WatchAnchorMode anchorMode,
    DesktopPlacement desktopPlacement) {
  if (!isValidPose(worldFromHand) || !isValidPose(worldFromPanel) || !(currentWidthMeters > 0.0f)) {
    session_.active = false;
    return;
  }

  session_.active = true;
  session_.hand = hand;
  session_.handFromPanel = compose(rigidInverse(worldFromHand), worldFromPanel);
  session_.originalPanelPose = worldFromPanel;
  session_.originalWidthMeters = currentWidthMeters;
  session_.aspectHeightOverWidth =
      (aspectHeightOverWidth > 0.05f && aspectHeightOverWidth < 10.0f) ? aspectHeightOverWidth
                                                                       : 0.5625f;
  session_.grabLocalUv = {std::clamp(grabUv.x, 0.0f, 1.0f), std::clamp(grabUv.y, 0.0f, 1.0f)};
  session_.originalAnchorMode = anchorMode;
  session_.originalDesktopPlacement = desktopPlacement;
}

std::optional<GrabManipulator::UpdateResult> GrabManipulator::update(
    const Pose& worldFromHandNow,
    const Vec2& axisInput,
    float dtSeconds,
    const Vec3& eyePosition,
    const PanelSizeLimits& limits,
    float currentWidthMeters) {
  if (!session_.active || !isValidPose(worldFromHandNow)) {
    return std::nullopt;
  }

  const float clampedDt = std::clamp(isFinite(dtSeconds) ? dtSeconds : 0.0f, 0.0f, 0.1f);
  constexpr float kDeadzone = 0.22f;

  // Dominant-axis lock (spec 8.3): scale OR push/pull per frame.
  const float ax = std::fabs(axisInput.x) >= kDeadzone ? axisInput.x : 0.0f;
  const float ay = std::fabs(axisInput.y) >= kDeadzone ? axisInput.y : 0.0f;

  float nextWidth = std::clamp(currentWidthMeters, limits.minWidth, limits.maxWidth);
  Pose handFromPanel = session_.handFromPanel;

  if (clampedDt > 0.0f && (ax != 0.0f || ay != 0.0f)) {
    if (std::fabs(ay) >= std::fabs(ax)) {
      // Push/pull perpendicular to the panel front normal (+Z in panel local frame), capped at 0.8 m/s.
      const Vec3 panelNormalInHand = rotate(handFromPanel.rotation, {0.0f, 0.0f, 1.0f});
      const float dz = -ay * 0.8f * clampedDt;
      Pose nextHfp = handFromPanel;
      nextHfp.position += panelNormalInHand * dz;

      const Pose currentWorld = compose(worldFromHandNow, handFromPanel);
      const float curDistEye = length(currentWorld.position - eyePosition);
      const Pose candidateWorld = compose(worldFromHandNow, nextHfp);
      const float distEye = length(candidateWorld.position - eyePosition);
      const bool inRange =
          (distEye >= limits.minDistanceFromEye && distEye <= limits.maxDistanceFromEye);
      const bool movingTowardRange =
          (curDistEye < limits.minDistanceFromEye && distEye > curDistEye) ||
          (curDistEye > limits.maxDistanceFromEye && distEye < curDistEye);
      if (inRange || movingTowardRange) {
        handFromPanel = nextHfp;
      }
    } else {
      // Exponential scaling around the fixed grab point (max ~1.5x/sec).
      const float oldWidth = nextWidth;
      const float rate = std::log(1.5f);
      nextWidth = std::clamp(oldWidth * std::exp(ax * rate * clampedDt), limits.minWidth, limits.maxWidth);

      const float oldHeight = oldWidth * session_.aspectHeightOverWidth;
      const float newHeight = nextWidth * session_.aspectHeightOverWidth;

      const Vec3 oldLocalGrab{
          (session_.grabLocalUv.x - 0.5f) * oldWidth,
          (0.5f - session_.grabLocalUv.y) * oldHeight,
          0.0f,
      };
      const Vec3 newLocalGrab{
          (session_.grabLocalUv.x - 0.5f) * nextWidth,
          (0.5f - session_.grabLocalUv.y) * newHeight,
          0.0f,
      };

      // Keep the world-space grab point pinned while width changes.
      const Vec3 grabInHand = transformPoint(handFromPanel, oldLocalGrab);
      handFromPanel.position = grabInHand - rotate(handFromPanel.rotation, newLocalGrab);
    }
  }

  session_.handFromPanel = handFromPanel;
  const Pose worldFromPanel = compose(worldFromHandNow, session_.handFromPanel);
  if (!isValidPose(worldFromPanel)) {
    return std::nullopt;
  }

  return UpdateResult{worldFromPanel, nextWidth};
}

std::optional<GrabManipulator::CancelResult> GrabManipulator::cancel() {
  if (!session_.active) return std::nullopt;
  CancelResult res{
      session_.originalPanelPose,
      session_.originalWidthMeters,
      session_.originalAnchorMode,
      session_.originalDesktopPlacement,
  };
  session_.active = false;
  session_.hand = Hand::None;
  return res;
}

void GrabManipulator::end() {
  session_.active = false;
  session_.hand = Hand::None;
}

bool WristFacingGate::update(
    const Pose& worldFromWatch,
    const Pose& worldFromHmd,
    TimePoint now,
    bool forceKeepVisible) {
  if (forceKeepVisible) {
    visible_ = true;
    showCandidateSince_.reset();
    hideCandidateSince_.reset();
    return visible_;
  }

  const auto facing = panelFacingDot(worldFromWatch, worldFromHmd.position);
  bool inRange = false;
  bool inFrustum = false;
  if (facing && isValidPose(worldFromHmd)) {
    const Vec3 delta = worldFromWatch.position - worldFromHmd.position;
    const float dist = length(delta);
    inRange = (dist >= params_.minDistanceMeters && dist <= params_.maxDistanceMeters);
    const Vec3 hmdFwd = transformVector(worldFromHmd, {0.0f, 0.0f, -1.0f});
    if (auto dir = normalize(delta)) {
      inFrustum = dot(hmdFwd, *dir) >= params_.minEyeForwardDot;
    }
  }

  const bool wantShow = facing.has_value() && inRange && inFrustum && *facing >= params_.showThreshold;
  const bool wantHide = !facing.has_value() || !inRange || !inFrustum || *facing <= params_.hideThreshold;

  if (!visible_) {
    hideCandidateSince_.reset();
    if (wantShow) {
      if (!showCandidateSince_) {
        showCandidateSince_ = now;
      } else if (toMilliseconds(now - *showCandidateSince_) >= params_.showHoldMs) {
        visible_ = true;
        showCandidateSince_.reset();
      }
    } else {
      showCandidateSince_.reset();
    }
  } else {
    showCandidateSince_.reset();
    if (wantHide) {
      if (!hideCandidateSince_) {
        hideCandidateSince_ = now;
      } else if (toMilliseconds(now - *hideCandidateSince_) >= params_.hideHoldMs) {
        visible_ = false;
        hideCandidateSince_.reset();
      }
    } else {
      hideCandidateSince_.reset();
    }
  }
  return visible_;
}

void WristFacingGate::reset(bool visible) {
  visible_ = visible;
  showCandidateSince_.reset();
  hideCandidateSince_.reset();
}

bool WristSnapGate::update(const Vec3& panelPos, const Vec3& targetAnchorPos) {
  if (!isFinite(panelPos) || !isFinite(targetAnchorPos)) {
    snapped_ = false;
    return false;
  }
  const float dist = length(panelPos - targetAnchorPos);
  if (!snapped_ && dist <= enterMeters_) {
    snapped_ = true;
  } else if (snapped_ && dist >= exitMeters_) {
    snapped_ = false;
  }
  return snapped_;
}

Pose defaultWristFromWatchPose(Hand hand) {
  // Positioned slightly on the inner/top wrist area facing up/back toward the user.
  const float sign = (hand == Hand::Right) ? -1.0f : 1.0f;
  const Vec3 pos{sign * 0.065f, 0.025f, 0.065f};
  const Quat qYaw = fromAxisAngle({0.0f, 1.0f, 0.0f}, sign * 1.15f);
  const Quat qPitch = fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.35f);
  return {pos, normalize(mul(qYaw, qPitch)).value_or(Quat::identity())};
}

Pose defaultWristFromPreviewPose(Hand hand) {
  const float sign = (hand == Hand::Right) ? -1.0f : 1.0f;
  const Vec3 pos{sign * 0.11f, 0.065f, 0.055f};
  const Quat qYaw = fromAxisAngle({0.0f, 1.0f, 0.0f}, sign * 1.15f);
  const Quat qPitch = fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.25f);
  return {pos, normalize(mul(qYaw, qPitch)).value_or(Quat::identity())};
}

Pose makeDefaultKeyboardPose(
    const Pose& worldFromDesktop,
    float desktopHeightMeters,
    float keyboardHeightMeters,
    float gapMeters) {
  const float downOffset = 0.5f * desktopHeightMeters + gapMeters + 0.5f * keyboardHeightMeters;
  const Vec3 localPos{0.0f, -downOffset, 0.06f};
  const Quat localTilt = fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.32f);
  return compose(worldFromDesktop, Pose{localPos, localTilt});
}

}  // namespace wd::domain
