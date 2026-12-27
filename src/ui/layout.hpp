#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "application/view_models.hpp"
#include "domain/desktop_mapping.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"
#include "domain/pose_math.hpp"
#include "domain/types.hpp"
#include "ui/i18n.hpp"
#include "ui/theme.hpp"

namespace wd::ui {

struct KeyDef {
  std::string label;
  domain::KeyIntentKind kind{domain::KeyIntentKind::Char};
  std::string textUtf8;
  bool accent{false};
  bool confirmStyle{false};
};

enum class ItemStyle : std::uint8_t {
  Glass = 0,
  Filled,
  Plain,
  Destructive,
  DestructiveFilled,
  Key,
  KeyFunction,
  Grabber,
  Segment,
  SegmentTrack,
  Toggle,
  GroupCard,
  Separator,
  StatusPill,
  AlertBackdrop,
  AlertCard,
  Toast,
  TextLabel,
  VoiceIslandMicRow,
};

enum class IconPlacement : std::uint8_t {
  Leading = 0,
  LeadingCentered,
  TopCentered,
  IconOnly,
};

// Single source of truth control element used by BOTH rendering and HitTester (spec 5.2, 8.2).
struct LayoutItem {
  domain::RectF rect{};
  float cornerRadius{14.0f};
  domain::ControlKind kind{domain::ControlKind::Button};
  domain::ActionId actionId{domain::ActionId::None};
  std::uint32_t param{0};
  std::string label;
  std::string secondaryLabel;  // Right-side value/subtitle on settings rows.
  std::string iconName;        // Lucide canonical icon name matching src/ui/icon_paths.hpp.
  std::string trailingIconName;
  ItemStyle style{ItemStyle::Glass};
  IconPlacement iconPlacement{IconPlacement::LeadingCentered};
  float iconSize{24.0f};
  float visualWidth{0.0f};     // Compact visual capsule width inside Grabber hit rect.
  float visualHeight{0.0f};    // Compact visual capsule height inside Grabber hit rect.
  Color bg{theme::kFillControl};
  Color fg{theme::kLabelPrimary};
  Color border{theme::kTransparent};
  float fontSize{20.0f};
  bool bold{false};
  bool enabled{true};
  bool selected{false};
  bool hovered{false};
  bool pressed{false};
  bool centered{true};
  bool toggleOn{false};
  bool active{false};
  bool useSquircle{true};
  bool hasStatusDot{false};
  Color statusDotColor{theme::kGreen};
};

struct PanelLayout {
  domain::PanelKind panel{domain::PanelKind::None};
  domain::LayoutRevision revision{};
  std::uint64_t paintSerial{0};  // Monotonic visual paint counter (distinct from interaction revision! fixes Z01).
  domain::Vec2 logicalSize{};
  float cornerRadius{22.0f};
  domain::RectF contentRect{};  // Desktop screen area only.
  float contentCornerRadius{0.0f};
  domain::RectF preeditRect{138.0f, 16.0f, 134.0f, 52.0f};
  domain::RectF vrcDraftRect{};
  std::string vrcDraftDisplayUtf8;
  std::string vrcDraftPlaceholderUtf8;
  std::vector<LayoutItem> items;
  std::string headerText;
  std::string statusText;
  bool statusIsError{false};
  bool draggableHover{false};
  bool grabbing{false};

  // Voice Dynamic Island rendering metadata
  bool isDynamicIsland{false};
  std::array<float, 7> voiceWaveBars{0.15f, 0.15f, 0.15f, 0.15f, 0.15f, 0.15f, 0.15f};
  bool voiceWaveActive{false};
  bool voiceSpeechDetected{false};
  bool voicePaused{false};
  domain::RectF voiceWaveRect{};
  float voiceProgressBarValue{-1.0f};  // >= 0.0f renders Dynamic Island progress bar
  domain::RectF voiceProgressRect{};
  std::string voiceSublineUtf8;
  domain::RectF voiceSublineRect{};
};

// Friendly localized message translation for internal status/error IDs (fixes M01 & Q01).
std::string translateStatusHint(const std::string& code);

// Constrains the longest edge of a logical panel size to maxLongEdgePx (fixes M06 / E12).
std::pair<std::uint32_t, std::uint32_t> computeAspectScaledOutputSize(
    float logicalWidth, float logicalHeight, std::uint32_t maxLongEdgePx);

// Computes desktop texture resolution allowing higher pixel density than logical UI units
// when source monitor native resolution supports it (fixes Q02!).
std::pair<std::uint32_t, std::uint32_t> computeDesktopOutputSize(
    float logicalWidth,
    float logicalHeight,
    std::uint32_t srcWidthPx,
    std::uint32_t srcHeightPx,
    std::uint32_t maxLongEdgePx);

// Computes a deterministic semantic interaction signature of a PanelLayout.
// Visual-only changes (hover, press, header clock, paintSerial) do NOT change this hash (fixes Z01!).
std::uint64_t computeInteractionSignature(const PanelLayout& layout);

// Generates deterministic layouts matching WristDesk-UI.svg and spec Ch. 3.2.
class LayoutEngine {
 public:
  static constexpr float kKeyboardLogicalWidth = 1200.0f;
  static constexpr float kKeyboardLogicalHeight = 336.0f;
  static constexpr float kKeyboardVrcLogicalHeight = 396.0f;
  static constexpr float kWatchLogicalWidth = 528.0f;
  static constexpr float kWatchLogicalHeight = 277.0f;
  static constexpr float kSettingsLogicalWidth = 720.0f;
  static constexpr float kSettingsLogicalHeight = 460.0f;
  static constexpr float kVoiceIslandLogicalWidth = 580.0f;
  static constexpr float kVoiceIslandCompactHeight = 86.0f;

  // Single source of truth for Keyboard Mic button rect (used by layout & 3D anchoring).
  static domain::RectF keyboardMicButtonRect(bool isVrc);

  PanelLayout buildWatchLayout(
      const app::WatchViewModel& vm, domain::LayoutRevision rev) const;

  PanelLayout buildDesktopLayout(
      const app::DesktopChromeViewModel& vm,
      std::uint32_t contentWidthPx,
      std::uint32_t contentHeightPx,
      domain::LayoutRevision rev) const;

  PanelLayout buildKeyboardLayout(
      const app::KeyboardViewModel& vm, domain::LayoutRevision rev) const;

  PanelLayout buildSettingsLayout(
      const app::SettingsViewModel& vm, domain::LayoutRevision rev) const;

  PanelLayout buildVoiceIslandLayout(
      const app::VoiceIslandViewModel& vm, domain::LayoutRevision rev) const;

  // Resolves a key index (stored in Hit::controlParam) to its KeyDef for the given page.
  const std::vector<KeyDef>& keysForPage(domain::KeyboardPage page) const;
  std::optional<KeyDef> resolveKey(domain::KeyboardPage page, std::uint32_t keyIndex) const;
};

// Pure hit-testing against a PanelLayout. Shares exact geometry with rendering.
// Checks corner transparency rejection and priority: Button/Key/Candidate -> GrabHandle -> Content.
std::optional<domain::Hit> hitTestLayout(
    const PanelLayout& layout,
    const domain::Vec2& panelUv,
    float distance);

// Tests a ray against multiple visible panels sorted by distance & overlay priority.
struct PanelHitCandidate {
  const PanelLayout* layout{nullptr};
  domain::Pose worldFromPanel{domain::Pose::identity()};
  float widthMeters{1.0f};
  float heightMeters{0.5f};
  std::uint32_t zPriority{0};  // Higher wins on coplanar tie: Confirm > Keyboard > Settings > Watch > Desktop
};

std::optional<domain::Hit> hitTestPanels(
    const std::vector<PanelHitCandidate>& panels,
    const domain::Ray& ray,
    float maxRayDistance = 5.0f);

}  // namespace wd::ui
