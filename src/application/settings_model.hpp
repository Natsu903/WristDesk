#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "domain/anchor.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"

namespace wd::app {

enum class PerformancePreset : std::uint8_t {
  Saver = 0,
  Balanced,
  Clear,
};

struct PerformanceTarget {
  std::uint32_t maxLongEdgePx{1600};
  std::uint32_t activeFps{45};
  std::uint32_t idleFps{30};
  std::uint32_t previewFps{12};
  std::uint32_t composingFps{24};
};

inline constexpr std::array<std::uint32_t, 7> kAllowedDesktopFps = {15, 24, 30, 45, 60, 72, 90};
inline constexpr std::array<std::uint32_t, 5> kAllowedDesktopLongEdges = {1280, 1600, 1920, 2560, 3840};

PerformanceTarget targetForPreset(PerformancePreset preset);

// Persisted user configuration (spec Ch. 16).
// Forbidden fields are structurally absent: HWND, device index, runtime handles,
// transient grab poses, pressed states, preedit, candidates, titles, screenshots.
struct Settings {
  std::uint32_t schemaVersion{1};
  std::string locale{"zh-CN"};

  struct Watch {
    domain::Hand hand{domain::Hand::Left};
    float widthMeters{0.145f};
    float previewWidthMeters{0.22f};
    bool allowPreviewInput{false};
    // Key format: "<controller_type>:<left|right>"
    std::map<std::string, domain::CalibrationEntry> calibrationByController;
    // Key format: "<controller_type>:<left|right>"
    std::map<std::string, domain::CalibrationEntry> previewCalibrationByController;
  } watch;

  struct Desktop {
    std::optional<std::string> monitorDevicePath;
    float widthMeters{1.05f};
    float distanceMeters{1.10f};
    domain::InputMode inputMode{domain::InputMode::Touch};
  } desktop;

  struct Keyboard {
    float widthMeters{0.85f};
    std::string language{"zh-Hans"};
    std::string schema{"wristdesk_pinyin"};
    bool learnPersonalWords{false};
    domain::KeyboardOutputTarget outputTarget{domain::KeyboardOutputTarget::Desktop};
    std::string vrcOscHost{"127.0.0.1"};
    std::uint16_t vrcOscPort{9000};
    bool vrcOscAutoDiscover{true};
    std::string voiceMicDeviceId;  // empty string = Windows system default microphone
  } keyboard;

  struct Performance {
    PerformancePreset preset{PerformancePreset::Balanced};
    bool adaptive{true};
    std::uint32_t customFps{0};
    std::uint32_t customMaxLongEdgePx{0};
  } performance;

  struct Interaction {
    bool haptics{true};
    bool viewOnly{false};
  } interaction;

  struct Diagnostics {
    bool verbose{false};
  } diagnostics;

  bool readOnlyUnknownVersion{false};
};

Settings makeDefaultSettings();
Settings clampSettings(Settings s);
std::string makeCalibrationKey(const std::string& controllerType, domain::Hand hand);
bool isAllowedSchemaId(const std::string& schemaId);
bool isCustomPerformance(const Settings::Performance& perf);
std::uint32_t resolveEffectiveFps(const Settings::Performance& perf);
std::uint32_t resolveEffectiveMaxLongEdgePx(const Settings::Performance& perf);
std::uint32_t clampAllowedDesktopFps(std::uint32_t fps);
std::uint32_t clampAllowedDesktopLongEdge(std::uint32_t edgePx);
std::uint32_t stepDesktopFps(std::uint32_t currentFps, int delta);
std::uint32_t stepDesktopLongEdge(std::uint32_t currentEdgePx, int delta);
std::string formatDesktopLongEdgeLabel(std::uint32_t edgePx);

}  // namespace wd::app
