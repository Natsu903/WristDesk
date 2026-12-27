#include "application/settings_model.hpp"

#include <algorithm>

namespace wd::app {

PerformanceTarget targetForPreset(PerformancePreset preset) {
  switch (preset) {
    case PerformancePreset::Saver:
      return {1280, 24, 15, 10, 15};
    case PerformancePreset::Clear:
      return {2560, 60, 30, 15, 30};
    case PerformancePreset::Balanced:
    default:
      return {1600, 45, 30, 12, 24};
  }
}

Settings makeDefaultSettings() {
  return Settings{};
}

Settings clampSettings(Settings s) {
  if (s.locale != "zh-CN" && s.locale != "zh-TW" && s.locale != "en-US") {
    s.locale = "zh-CN";
  }
  if (s.watch.hand != domain::Hand::Left && s.watch.hand != domain::Hand::Right) {
    s.watch.hand = domain::Hand::Left;
  }
  s.watch.widthMeters = std::clamp(
      domain::isFinite(s.watch.widthMeters) ? s.watch.widthMeters : 0.145f, 0.10f, 0.24f);
  s.watch.previewWidthMeters = std::clamp(
      domain::isFinite(s.watch.previewWidthMeters) ? s.watch.previewWidthMeters : 0.22f,
      0.14f, 0.40f);

  // Drop invalid calibrations silently and guide user to recalibrate (spec Ch. 16).
  for (auto it = s.watch.calibrationByController.begin();
       it != s.watch.calibrationByController.end();) {
    if (it->first.empty() || !domain::isValidCalibrationPose(it->second.wristFromPanel)) {
      it = s.watch.calibrationByController.erase(it);
    } else {
      it->second.wristFromPanel = domain::normalizePose(it->second.wristFromPanel);
      ++it;
    }
  }
  for (auto it = s.watch.previewCalibrationByController.begin();
       it != s.watch.previewCalibrationByController.end();) {
    if (it->first.empty() || !domain::isValidCalibrationPose(it->second.wristFromPanel)) {
      it = s.watch.previewCalibrationByController.erase(it);
    } else {
      it->second.wristFromPanel = domain::normalizePose(it->second.wristFromPanel);
      ++it;
    }
  }

  s.desktop.widthMeters = std::clamp(
      domain::isFinite(s.desktop.widthMeters) ? s.desktop.widthMeters : 1.05f, 0.35f, 2.50f);
  s.desktop.distanceMeters = std::clamp(
      domain::isFinite(s.desktop.distanceMeters) ? s.desktop.distanceMeters : 1.10f, 0.35f, 3.50f);

  if (s.keyboard.widthMeters < 0.50f || s.keyboard.widthMeters > 1.40f ||
      !domain::isFinite(s.keyboard.widthMeters)) {
    s.keyboard.widthMeters = std::clamp(
        domain::isFinite(s.keyboard.widthMeters) ? s.keyboard.widthMeters : 0.85f, 0.50f, 1.40f);
  }
  if (!isAllowedSchemaId(s.keyboard.schema)) {
    s.keyboard.schema = "wristdesk_pinyin";
  }
  if (s.keyboard.language != "zh-Hans" && s.keyboard.language != "en-US") {
    s.keyboard.language = "zh-Hans";
  }
  if (s.keyboard.outputTarget != domain::KeyboardOutputTarget::Desktop &&
      s.keyboard.outputTarget != domain::KeyboardOutputTarget::VrcOsc) {
    s.keyboard.outputTarget = domain::KeyboardOutputTarget::Desktop;
  }
  {
    bool hostValid = !s.keyboard.vrcOscHost.empty() && s.keyboard.vrcOscHost.size() <= 64;
    if (hostValid) {
      for (unsigned char ch : s.keyboard.vrcOscHost) {
        if (ch <= 0x20u || ch == 0x7Fu) {
          hostValid = false;
          break;
        }
      }
    }
    if (!hostValid) {
      s.keyboard.vrcOscHost = "127.0.0.1";
    }
  }
  if (s.keyboard.vrcOscPort < 1024u) {
    s.keyboard.vrcOscPort = 9000u;
  }
  if (s.keyboard.voiceMicDeviceId.size() > 512u) {
    s.keyboard.voiceMicDeviceId.clear();
  }

  if (s.performance.customFps != 0) {
    s.performance.customFps = clampAllowedDesktopFps(s.performance.customFps);
  }
  if (s.performance.customMaxLongEdgePx != 0) {
    s.performance.customMaxLongEdgePx = clampAllowedDesktopLongEdge(s.performance.customMaxLongEdgePx);
  }
  if (isCustomPerformance(s.performance)) {
    s.performance.adaptive = false;
  }
  return s;
}

std::string makeCalibrationKey(const std::string& controllerType, domain::Hand hand) {
  const std::string ct = controllerType.empty() ? "unknown" : controllerType;
  const std::string h = (hand == domain::Hand::Right) ? "right" : "left";
  return ct + ":" + h;
}

bool isAllowedSchemaId(const std::string& schemaId) {
  return schemaId == "wristdesk_pinyin";
}

namespace {

template <std::size_t N>
std::uint32_t snapToNearest(const std::array<std::uint32_t, N>& table, std::uint32_t value) {
  std::uint32_t best = table[0];
  std::uint32_t bestDiff = (value > best) ? (value - best) : (best - value);
  for (std::size_t i = 1; i < N; ++i) {
    const std::uint32_t cand = table[i];
    const std::uint32_t diff = (value > cand) ? (value - cand) : (cand - value);
    if (diff < bestDiff) {
      best = cand;
      bestDiff = diff;
    }
  }
  return best;
}

template <std::size_t N>
std::uint32_t stepInTable(const std::array<std::uint32_t, N>& table, std::uint32_t current, int delta) {
  const std::uint32_t snapped = snapToNearest(table, current);
  std::ptrdiff_t idx = 0;
  for (std::size_t i = 0; i < N; ++i) {
    if (table[i] == snapped) {
      idx = static_cast<std::ptrdiff_t>(i);
      break;
    }
  }
  const std::ptrdiff_t maxIdx = static_cast<std::ptrdiff_t>(N - 1);
  const std::ptrdiff_t nextIdx = std::clamp(idx + static_cast<std::ptrdiff_t>(delta), std::ptrdiff_t{0}, maxIdx);
  return table[static_cast<std::size_t>(nextIdx)];
}

}  // namespace

bool isCustomPerformance(const Settings::Performance& perf) {
  return perf.customFps > 0 || perf.customMaxLongEdgePx > 0;
}

std::uint32_t clampAllowedDesktopFps(std::uint32_t fps) {
  return snapToNearest(kAllowedDesktopFps, fps);
}

std::uint32_t clampAllowedDesktopLongEdge(std::uint32_t edgePx) {
  return snapToNearest(kAllowedDesktopLongEdges, edgePx);
}

std::uint32_t resolveEffectiveFps(const Settings::Performance& perf) {
  return perf.customFps > 0 ? clampAllowedDesktopFps(perf.customFps)
                            : targetForPreset(perf.preset).activeFps;
}

std::uint32_t resolveEffectiveMaxLongEdgePx(const Settings::Performance& perf) {
  return perf.customMaxLongEdgePx > 0 ? clampAllowedDesktopLongEdge(perf.customMaxLongEdgePx)
                                      : targetForPreset(perf.preset).maxLongEdgePx;
}

std::uint32_t stepDesktopFps(std::uint32_t currentFps, int delta) {
  return stepInTable(kAllowedDesktopFps, currentFps, delta);
}

std::uint32_t stepDesktopLongEdge(std::uint32_t currentEdgePx, int delta) {
  return stepInTable(kAllowedDesktopLongEdges, currentEdgePx, delta);
}

std::string formatDesktopLongEdgeLabel(std::uint32_t edgePx) {
  switch (edgePx) {
    case 1280: return "720p";
    case 1600: return "900p";
    case 1920: return "1080p";
    case 2560: return "2K";
    case 3840: return "4K原画";
    default: return std::to_string(edgePx) + "px";
  }
}

}  // namespace wd::app
