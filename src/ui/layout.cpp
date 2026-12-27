#include "ui/layout.hpp"

#include <algorithm>
#include <cmath>

#include "domain/osc_codec.hpp"
#include "ui/i18n.hpp"

namespace wd::ui {

std::string translateStatusHint(const std::string& code) {
  return translateStatusHint(code, UiLocale::ZhCn);
}

std::pair<std::uint32_t, std::uint32_t> computeAspectScaledOutputSize(
    float logicalWidth, float logicalHeight, std::uint32_t maxLongEdgePx) {
  const float lw = std::max(logicalWidth, 16.0f);
  const float lh = std::max(logicalHeight, 16.0f);
  const float longEdge = std::max(lw, lh);
  const float cap = static_cast<float>(std::max<std::uint32_t>(maxLongEdgePx, 128));
  const float scale = std::min(1.0f, cap / longEdge);
  const auto outW = std::max<std::uint32_t>(64u, static_cast<std::uint32_t>(std::lround(lw * scale)));
  const auto outH = std::max<std::uint32_t>(64u, static_cast<std::uint32_t>(std::lround(lh * scale)));
  return {outW, outH};
}

std::pair<std::uint32_t, std::uint32_t> computeDesktopOutputSize(
    float logicalWidth,
    float logicalHeight,
    std::uint32_t srcWidthPx,
    std::uint32_t srcHeightPx,
    std::uint32_t maxLongEdgePx) {
  const float lw = std::max(logicalWidth, 16.0f);
  const float lh = std::max(logicalHeight, 16.0f);
  const float longEdge = std::max(lw, lh);
  const float cap = static_cast<float>(std::max<std::uint32_t>(maxLongEdgePx, 128));
  // Allow upscaling above logical UI units ONLY up to source native resolution + chrome margin (fixes Q02!).
  const float srcLongEdge = static_cast<float>(std::max<std::uint32_t>({srcWidthPx, srcHeightPx, 16u}));
  const float targetLongEdge = std::min(cap, std::max(longEdge, srcLongEdge + 48.0f));
  const float scale = targetLongEdge / longEdge;
  const auto outW = std::max<std::uint32_t>(64u, static_cast<std::uint32_t>(std::lround(lw * scale)));
  const auto outH = std::max<std::uint32_t>(64u, static_cast<std::uint32_t>(std::lround(lh * scale)));
  return {outW, outH};
}

std::uint64_t computeInteractionSignature(const PanelLayout& layout) {
  // FNV-1a 64-bit over ONLY interaction-relevant fields.
  // Purely decorative ControlKind::None items and all visual fields are excluded (fixes Z01!).
  std::uint64_t h = 14695981039346656037ULL;
  auto mix = [&](std::uint64_t v) {
    h ^= v;
    h *= 1099511628211ULL;
  };
  auto mixFloat = [&](float f) {
    std::int32_t q = static_cast<std::int32_t>(std::lround(f * 100.0f));
    mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(q)));
  };
  mix(static_cast<std::uint64_t>(layout.panel));
  mixFloat(layout.logicalSize.x);
  mixFloat(layout.logicalSize.y);
  mixFloat(layout.cornerRadius);
  mixFloat(layout.contentRect.x);
  mixFloat(layout.contentRect.y);
  mixFloat(layout.contentRect.width);
  mixFloat(layout.contentRect.height);

  std::uint64_t interactiveCount = 0;
  for (const auto& it : layout.items) {
    if (it.kind != domain::ControlKind::None) {
      ++interactiveCount;
    }
  }
  mix(interactiveCount);

  for (const auto& it : layout.items) {
    if (it.kind == domain::ControlKind::None) continue;
    mixFloat(it.rect.x);
    mixFloat(it.rect.y);
    mixFloat(it.rect.width);
    mixFloat(it.rect.height);
    mixFloat(it.cornerRadius);
    mix(static_cast<std::uint64_t>(it.kind));
    mix(static_cast<std::uint64_t>(it.actionId));
    mix(static_cast<std::uint64_t>(it.param));
    mix(it.enabled ? 1ULL : 0ULL);
    // Include candidate/key label so changing candidates at the same slot invalidates held presses (V03!).
    if (it.kind == domain::ControlKind::CandidateItem || it.actionId == domain::ActionId::KbKey) {
      for (unsigned char c : it.label) mix(c);
    }
  }
  return h;
}

namespace {

bool insideRoundedRect(const domain::RectF& r, float radius, float px, float py) {
  if (!r.contains(px, py)) return false;
  const float rad = std::clamp(radius, 0.0f, 0.5f * std::min(r.width, r.height));
  if (rad <= 0.0f) return true;

  float cx = px;
  float cy = py;
  if (px < r.x + rad) cx = r.x + rad;
  else if (px > r.right() - rad) cx = r.right() - rad;
  else return true;

  if (py < r.y + rad) cy = r.y + rad;
  else if (py > r.bottom() - rad) cy = r.bottom() - rad;
  else return true;

  const float dx = px - cx;
  const float dy = py - cy;
  return (dx * dx + dy * dy) <= (rad * rad);
}

// 37 KbKey slots matching WristDesk-UI-Apple.svg (plus KbClose button on row 4).
const std::vector<KeyDef>& letterKeys() {
  static const std::vector<KeyDef> kKeys = {
      // Row 1 (0..10): Q..P + Backspace
      {"Q", domain::KeyIntentKind::Char, "q", false, false},
      {"W", domain::KeyIntentKind::Char, "w", false, false},
      {"E", domain::KeyIntentKind::Char, "e", false, false},
      {"R", domain::KeyIntentKind::Char, "r", false, false},
      {"T", domain::KeyIntentKind::Char, "t", false, false},
      {"Y", domain::KeyIntentKind::Char, "y", false, false},
      {"U", domain::KeyIntentKind::Char, "u", false, false},
      {"I", domain::KeyIntentKind::Char, "i", false, false},
      {"O", domain::KeyIntentKind::Char, "o", false, false},
      {"P", domain::KeyIntentKind::Char, "p", false, false},
      {"", domain::KeyIntentKind::Backspace, "", true, false},
      // Row 2 (11..20): A..L + Enter
      {"A", domain::KeyIntentKind::Char, "a", false, false},
      {"S", domain::KeyIntentKind::Char, "s", false, false},
      {"D", domain::KeyIntentKind::Char, "d", false, false},
      {"F", domain::KeyIntentKind::Char, "f", false, false},
      {"G", domain::KeyIntentKind::Char, "g", false, false},
      {"H", domain::KeyIntentKind::Char, "h", false, false},
      {"J", domain::KeyIntentKind::Char, "j", false, false},
      {"K", domain::KeyIntentKind::Char, "k", false, false},
      {"L", domain::KeyIntentKind::Char, "l", false, false},
      {"", domain::KeyIntentKind::Enter, "", true, false},
      // Row 3 (21..31): Shift + Z..M + ， 。 + Shift
      {"", domain::KeyIntentKind::ShiftToggle, "", true, false},
      {"Z", domain::KeyIntentKind::Char, "z", false, false},
      {"X", domain::KeyIntentKind::Char, "x", false, false},
      {"C", domain::KeyIntentKind::Char, "c", false, false},
      {"V", domain::KeyIntentKind::Char, "v", false, false},
      {"B", domain::KeyIntentKind::Char, "b", false, false},
      {"N", domain::KeyIntentKind::Char, "n", false, false},
      {"M", domain::KeyIntentKind::Char, "m", false, false},
      {"，", domain::KeyIntentKind::Char, "，", false, false},
      {"。", domain::KeyIntentKind::Char, "。", false, false},
      {"", domain::KeyIntentKind::ShiftToggle, "", true, false},
      // Row 4 (32..36): 123, 中/英, Space, Left, Right
      {"123", domain::KeyIntentKind::ToggleSymbolsPage, "", true, false},
      {"中/英", domain::KeyIntentKind::ToggleChinese, "", true, true},
      {"空格 / 选首词", domain::KeyIntentKind::Space, " ", false, false},
      {"", domain::KeyIntentKind::ArrowLeft, "", true, false},
      {"", domain::KeyIntentKind::ArrowRight, "", true, false},
  };
  return kKeys;
}

const std::vector<KeyDef>& symbolKeys() {
  static const std::vector<KeyDef> kKeys = {
      // Row 1 (0..10): 1..0 + Backspace
      {"1", domain::KeyIntentKind::Char, "1", false, false},
      {"2", domain::KeyIntentKind::Char, "2", false, false},
      {"3", domain::KeyIntentKind::Char, "3", false, false},
      {"4", domain::KeyIntentKind::Char, "4", false, false},
      {"5", domain::KeyIntentKind::Char, "5", false, false},
      {"6", domain::KeyIntentKind::Char, "6", false, false},
      {"7", domain::KeyIntentKind::Char, "7", false, false},
      {"8", domain::KeyIntentKind::Char, "8", false, false},
      {"9", domain::KeyIntentKind::Char, "9", false, false},
      {"0", domain::KeyIntentKind::Char, "0", false, false},
      {"", domain::KeyIntentKind::Backspace, "", true, false},
      // Row 2 (11..20): ! @ # ? : ( ) / - + Enter
      {"!", domain::KeyIntentKind::Char, "!", false, false},
      {"@", domain::KeyIntentKind::Char, "@", false, false},
      {"#", domain::KeyIntentKind::Char, "#", false, false},
      {"?", domain::KeyIntentKind::Char, "?", false, false},
      {":", domain::KeyIntentKind::Char, ":", false, false},
      {"(", domain::KeyIntentKind::Char, "(", false, false},
      {")", domain::KeyIntentKind::Char, ")", false, false},
      {"/", domain::KeyIntentKind::Char, "/", false, false},
      {"-", domain::KeyIntentKind::Char, "-", false, false},
      {"", domain::KeyIntentKind::Enter, "", true, false},
      // Row 3 (21..31): _ + ' " , . ; ！ ？ + （ ） + Cancel
      {"_", domain::KeyIntentKind::Char, "_", false, false},
      {"'", domain::KeyIntentKind::Char, "'", false, false},
      {"\"", domain::KeyIntentKind::Char, "\"", false, false},
      {",", domain::KeyIntentKind::Char, ",", false, false},
      {".", domain::KeyIntentKind::Char, ".", false, false},
      {";", domain::KeyIntentKind::Char, ";", false, false},
      {"！", domain::KeyIntentKind::Char, "！", false, false},
      {"？", domain::KeyIntentKind::Char, "？", false, false},
      {"（", domain::KeyIntentKind::Char, "（", false, false},
      {"）", domain::KeyIntentKind::Char, "）", false, false},
      {"", domain::KeyIntentKind::Cancel, "", true, false},
      // Row 4 (32..36): ABC, 中/英, Space, Left, Right
      {"ABC", domain::KeyIntentKind::ToggleSymbolsPage, "", true, false},
      {"中/英", domain::KeyIntentKind::ToggleChinese, "", true, true},
      {"空格", domain::KeyIntentKind::Space, " ", false, false},
      {"", domain::KeyIntentKind::ArrowLeft, "", true, false},
      {"", domain::KeyIntentKind::ArrowRight, "", true, false},
  };
  return kKeys;
}

void applyInteractionState(LayoutItem& item, domain::ActionId hovered, domain::ActionId pressed,
                           std::uint32_t hoveredParam = 0, std::uint32_t pressedParam = 0) {
  const bool matchHover = (item.actionId != domain::ActionId::None && item.actionId == hovered &&
                           (item.actionId != domain::ActionId::KbKey || item.param == hoveredParam));
  const bool matchPress = (item.actionId != domain::ActionId::None && item.actionId == pressed &&
                           (item.actionId != domain::ActionId::KbKey || item.param == pressedParam));
  item.hovered = matchHover && item.enabled;
  item.pressed = matchPress && item.enabled;
}

LayoutItem makeGrabber(domain::RectF hitRect, float visW, float visH, float radius,
                       bool hovered, bool grabbing) {
  LayoutItem grab{};
  grab.rect = hitRect;
  grab.cornerRadius = radius;
  grab.visualWidth = visW;
  grab.visualHeight = visH;
  grab.useSquircle = false;
  grab.kind = domain::ControlKind::GrabHandle;
  grab.style = ItemStyle::Grabber;
  grab.bg = grabbing ? theme::kGrabberActive
                     : (hovered ? theme::kGrabberHover : theme::kGrabberIdle);
  grab.hovered = hovered;
  grab.active = grabbing;
  return grab;
}

std::string truncateUtf8DisplayCols(const std::string& utf8, std::size_t maxCols) {
  std::size_t cols = 0;
  std::size_t i = 0;
  while (i < utf8.size()) {
    const unsigned char c = static_cast<unsigned char>(utf8[i]);
    std::size_t seqLen = 1;
    std::size_t charCols = 1;
    if (c < 0x80u) {
      seqLen = 1;
      charCols = 1;
    } else if ((c & 0xE0u) == 0xC0u) {
      seqLen = 2;
      charCols = 1;
    } else if ((c & 0xF0u) == 0xE0u) {
      seqLen = 3;
      charCols = 2;
    } else if ((c & 0xF8u) == 0xF0u) {
      seqLen = 4;
      charCols = 2;
    }
    if (i + seqLen > utf8.size()) break;
    if (cols + charCols > maxCols) {
      return utf8.substr(0, i) + "\xE2\x80\xA6";
    }
    cols += charCols;
    i += seqLen;
  }
  return utf8;
}

}  // namespace

domain::RectF LayoutEngine::keyboardMicButtonRect(bool isVrc) {
  return {788.0f, 265.0f + (isVrc ? 60.0f : 0.0f), 68.0f, 55.0f};
}

const std::vector<KeyDef>& LayoutEngine::keysForPage(domain::KeyboardPage page) const {
  return (page == domain::KeyboardPage::NumbersAndSymbols) ? symbolKeys() : letterKeys();
}

std::optional<KeyDef> LayoutEngine::resolveKey(domain::KeyboardPage page, std::uint32_t keyIndex) const {
  const auto& keys = keysForPage(page);
  if (keyIndex >= keys.size()) return std::nullopt;
  return keys[keyIndex];
}

PanelLayout LayoutEngine::buildWatchLayout(
    const app::WatchViewModel& vm, domain::LayoutRevision rev) const {
  const UiLocale loc = parseUiLocale(vm.locale);
  PanelLayout out{};
  out.panel = domain::PanelKind::Watch;
  out.revision = rev;
  out.logicalSize = {kWatchLogicalWidth, kWatchLogicalHeight};
  out.cornerRadius = 38.0f;
  out.headerText = vm.clockText;
  out.draggableHover = vm.draggableHover;
  out.grabbing = vm.grabbing;

  // Compact top grabber capsule (96x8 visual inside 136x24 hit rect)
  out.items.push_back(makeGrabber(
      {196.0f, 4.0f, 136.0f, 24.0f}, 96.0f, 8.0f, 4.0f,
      vm.grabberHovered || vm.draggableHover, vm.grabbing));

  // Row 1 (y=18, h=52): swap hand capsule on right; clock is drawn by renderer at x=20, y=18..70
  LayoutItem swap{};
  swap.rect = {394.0f, 22.0f, 116.0f, 44.0f};
  swap.cornerRadius = 22.0f;
  swap.useSquircle = false;
  swap.kind = domain::ControlKind::Button;
  swap.style = ItemStyle::Plain;
  swap.actionId = domain::ActionId::WatchSwapHand;
  swap.iconName = "arrow-left-right";
  swap.iconSize = 22.0f;
  swap.iconPlacement = IconPlacement::LeadingCentered;
  swap.label = vm.swapPending ? tr(loc, StrId::WatchSwapPending) : tr(loc, StrId::WatchSwapHand);
  swap.fontSize = 18.0f;
  swap.bold = true;
  swap.fg = theme::kLabelPrimary;
  applyInteractionState(swap, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(swap);

  // Row 2 (y=82, h=88): two 240x88 squircle tiles, gap 12
  LayoutItem desk{};
  desk.rect = {18.0f, 82.0f, 240.0f, 88.0f};
  desk.cornerRadius = 20.0f;
  desk.useSquircle = true;
  desk.kind = domain::ControlKind::Button;
  desk.style = vm.desktopOpen ? ItemStyle::Filled : ItemStyle::Glass;
  desk.actionId = domain::ActionId::WatchToggleDesktop;
  desk.iconName = "monitor";
  desk.iconSize = 30.0f;
  desk.iconPlacement = IconPlacement::LeadingCentered;
  desk.label = vm.desktopOpen ? tr(loc, StrId::WatchHideDesktop) : tr(loc, StrId::WatchOpenDesktop);
  desk.fontSize = 24.0f;
  desk.bold = true;
  desk.bg = vm.desktopOpen ? theme::kAccent : theme::kFillControl;
  desk.fg = theme::kLabelPrimary;
  applyInteractionState(desk, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(desk);

  LayoutItem kb{};
  kb.rect = {270.0f, 82.0f, 240.0f, 88.0f};
  kb.cornerRadius = 20.0f;
  kb.useSquircle = true;
  kb.kind = domain::ControlKind::Button;
  kb.style = vm.keyboardOpen ? ItemStyle::Filled : ItemStyle::Glass;
  kb.actionId = domain::ActionId::WatchToggleKeyboard;
  kb.iconName = "keyboard";
  kb.iconSize = 30.0f;
  kb.iconPlacement = IconPlacement::LeadingCentered;
  kb.label = vm.keyboardOpen ? tr(loc, StrId::WatchHideKeyboard) : tr(loc, StrId::WatchOpenKeyboard);
  kb.fontSize = 24.0f;
  kb.bold = true;
  kb.bg = vm.keyboardOpen ? theme::kAccent : theme::kFillControl;
  kb.fg = theme::kLabelPrimary;
  applyInteractionState(kb, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(kb);

  // Row 3 (y=182, h=76): three 156x76 squircle tiles, gap 12
  LayoutItem prev{};
  prev.rect = {18.0f, 182.0f, 156.0f, 76.0f};
  prev.cornerRadius = 20.0f;
  prev.useSquircle = true;
  prev.kind = domain::ControlKind::Button;
  prev.style = vm.previewActive ? ItemStyle::Filled : ItemStyle::Glass;
  prev.actionId = domain::ActionId::WatchTogglePreview;
  prev.iconName = "picture-in-picture-2";
  prev.iconSize = 26.0f;
  prev.iconPlacement = IconPlacement::TopCentered;
  prev.label = vm.previewActive ? tr(loc, StrId::WatchReturnWatch) : tr(loc, StrId::WatchOpenPreview);
  prev.fontSize = 16.0f;
  prev.bold = false;
  prev.bg = vm.previewActive ? theme::kAccent : theme::kFillControl;
  prev.fg = vm.previewActive ? theme::kLabelPrimary : theme::kLabelSecondaryBright;
  applyInteractionState(prev, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(prev);

  LayoutItem recall{};
  recall.rect = {186.0f, 182.0f, 156.0f, 76.0f};
  recall.cornerRadius = 20.0f;
  recall.useSquircle = true;
  recall.kind = domain::ControlKind::Button;
  recall.style = ItemStyle::Glass;
  recall.actionId = domain::ActionId::WatchRecallAll;
  recall.iconName = "locate-fixed";
  recall.iconSize = 26.0f;
  recall.iconPlacement = IconPlacement::TopCentered;
  recall.label = tr(loc, StrId::WatchRecall);
  recall.fontSize = 16.0f;
  recall.bold = false;
  recall.bg = theme::kFillControl;
  recall.fg = theme::kLabelSecondaryBright;
  applyInteractionState(recall, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(recall);

  LayoutItem settings{};
  settings.rect = {354.0f, 182.0f, 156.0f, 76.0f};
  settings.cornerRadius = 20.0f;
  settings.useSquircle = true;
  settings.kind = domain::ControlKind::Button;
  settings.style = vm.settingsOpen ? ItemStyle::Filled : ItemStyle::Glass;
  settings.actionId = domain::ActionId::WatchToggleSettings;
  settings.iconName = "settings";
  settings.iconSize = 26.0f;
  settings.iconPlacement = IconPlacement::TopCentered;
  settings.label = tr(loc, StrId::WatchSettings);
  settings.fontSize = 16.0f;
  settings.bold = false;
  settings.bg = vm.settingsOpen ? theme::kAccent : theme::kFillControl;
  settings.fg = vm.settingsOpen ? theme::kLabelPrimary : theme::kLabelSecondaryBright;
  applyInteractionState(settings, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(settings);

  return out;
}

PanelLayout LayoutEngine::buildDesktopLayout(
    const app::DesktopChromeViewModel& vm,
    std::uint32_t contentWidthPx,
    std::uint32_t contentHeightPx,
    domain::LayoutRevision rev) const {
  const UiLocale loc = parseUiLocale(vm.locale);
  PanelLayout out{};
  out.panel = domain::PanelKind::Desktop;
  out.revision = rev;
  out.cornerRadius = 28.0f;
  out.contentCornerRadius = 14.0f;
  out.statusText = translateStatusHint(vm.statusBanner, loc);
  out.draggableHover = vm.draggableHover;
  out.grabbing = vm.grabbing;

  const float cw = static_cast<float>(std::max<std::uint32_t>(contentWidthPx, 16));
  const float ch = static_cast<float>(std::max<std::uint32_t>(contentHeightPx, 16));

  constexpr float kContentTop = 68.0f;
  constexpr float kPad = 16.0f;
  constexpr float kBottomPad = 16.0f;

  // Preserve exact aspect ratio of source monitor without stretching (spec 3.2).
  const float panelW = vm.isPreview ? 800.0f : std::clamp(cw, 912.0f, 1600.0f);
  const float availW = panelW - 2.0f * kPad;
  const float scaledH = availW * (ch / cw);
  const float panelH = kContentTop + scaledH + kBottomPad;

  out.logicalSize = {panelW, panelH};
  out.contentRect = {kPad, kContentTop, availW, scaledH};

  if (vm.isPreview) {
    LayoutItem pullOut{};
    pullOut.rect = {16.0f, 10.0f, 120.0f, 44.0f};
    pullOut.cornerRadius = 22.0f;
    pullOut.useSquircle = false;
    pullOut.kind = domain::ControlKind::Button;
    pullOut.style = ItemStyle::Filled;
    pullOut.actionId = domain::ActionId::DesktopPullOut;
    pullOut.iconName = "maximize-2";
    pullOut.iconSize = 22.0f;
    pullOut.iconPlacement = IconPlacement::LeadingCentered;
    pullOut.label = tr(loc, StrId::DesktopPullOut);
    pullOut.fontSize = 18.0f;
    pullOut.bold = true;
    pullOut.bg = theme::kAccent;
    pullOut.fg = theme::kLabelPrimary;
    applyInteractionState(pullOut, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(pullOut);

    out.items.push_back(makeGrabber(
        {panelW * 0.5f - 76.0f, 16.0f, 152.0f, 32.0f},
        120.0f, 8.0f, 4.0f, vm.grabberHovered || vm.draggableHover, vm.grabbing));

    LayoutItem back{};
    back.rect = {panelW - 168.0f, 10.0f, 152.0f, 44.0f};
    back.cornerRadius = 22.0f;
    back.useSquircle = false;
    back.kind = domain::ControlKind::Button;
    back.style = ItemStyle::Glass;
    back.actionId = domain::ActionId::DesktopBackToWatch;
    back.iconName = "watch";
    back.iconSize = 22.0f;
    back.iconPlacement = IconPlacement::LeadingCentered;
    back.label = tr(loc, StrId::DesktopBackToWatch);
    back.fontSize = 18.0f;
    back.bold = false;
    back.bg = theme::kFillControl;
    back.fg = theme::kLabelPrimary;
    applyInteractionState(back, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(back);
  } else {
    // Left monitor selector capsule
    const float monW = (panelW < 1040.0f) ? 186.0f : 212.0f;
    LayoutItem monBtn{};
    monBtn.rect = {16.0f, 10.0f, monW, 44.0f};
    monBtn.cornerRadius = 22.0f;
    monBtn.useSquircle = false;
    monBtn.kind = domain::ControlKind::Button;
    monBtn.style = ItemStyle::Glass;
    monBtn.actionId = domain::ActionId::DesktopSwitchMonitor;
    monBtn.iconName = "monitor";
    monBtn.trailingIconName = vm.canSwitchMonitor ? "chevrons-up-down" : "";
    monBtn.iconSize = 22.0f;
    monBtn.iconPlacement = IconPlacement::Leading;
    monBtn.centered = true;
    monBtn.label = vm.monitorLabel;
    monBtn.fontSize = 19.0f;
    monBtn.bold = false;
    monBtn.enabled = vm.canSwitchMonitor;
    monBtn.bg = theme::kFillControl;
    monBtn.fg = vm.canSwitchMonitor ? theme::kLabelPrimary : theme::kLabelSecondary;
    applyInteractionState(monBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(monBtn);
    float leftEnd = monBtn.rect.right() + 10.0f;

    if (vm.inputMode == domain::InputMode::Mouse && !vm.viewOnly) {
      const float rcW = (panelW < 1040.0f) ? 106.0f : 124.0f;
      LayoutItem rcBtn{};
      rcBtn.rect = {leftEnd, 10.0f, rcW, 44.0f};
      rcBtn.cornerRadius = 22.0f;
      rcBtn.useSquircle = false;
      rcBtn.kind = domain::ControlKind::Button;
      rcBtn.style = vm.onceRightClickArmed ? ItemStyle::Filled : ItemStyle::Glass;
      rcBtn.actionId = domain::ActionId::DesktopOnceRightClick;
      rcBtn.label = vm.onceRightClickArmed ? tr(loc, StrId::DesktopRightClickArmed)
                                           : tr(loc, StrId::DesktopOnceRightClick);
      rcBtn.fontSize = 16.0f;
      rcBtn.bold = vm.onceRightClickArmed;
      rcBtn.bg = vm.onceRightClickArmed ? theme::kAccent : theme::kFillControl;
      rcBtn.fg = theme::kLabelPrimary;
      applyInteractionState(rcBtn, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(rcBtn);
      leftEnd = rcBtn.rect.right() + 10.0f;
    }

    // Right cluster aligned to panelW - 16.0f
    float rightStart = 0.0f;
    if (vm.viewOnly) {
      rightStart = panelW - 246.0f;
      LayoutItem viewOnlyPill{};
      viewOnlyPill.rect = {rightStart, 10.0f, 122.0f, 44.0f};
      viewOnlyPill.cornerRadius = 22.0f;
      viewOnlyPill.useSquircle = false;
      viewOnlyPill.kind = domain::ControlKind::Button;
      viewOnlyPill.style = ItemStyle::Glass;
      viewOnlyPill.actionId = domain::ActionId::DesktopToggleInputMode;
      viewOnlyPill.iconName = "triangle-alert";
      viewOnlyPill.iconSize = 20.0f;
      viewOnlyPill.iconPlacement = IconPlacement::LeadingCentered;
      viewOnlyPill.label = tr(loc, StrId::DesktopViewOnly);
      viewOnlyPill.fontSize = 16.0f;
      viewOnlyPill.bold = false;
      viewOnlyPill.enabled = false;
      viewOnlyPill.bg = theme::kFillControl;
      viewOnlyPill.fg = theme::kOrange;
      out.items.push_back(viewOnlyPill);
    } else {
      rightStart = panelW - 288.0f;
      LayoutItem track{};
      track.rect = {rightStart, 10.0f, 164.0f, 44.0f};
      track.cornerRadius = 22.0f;
      track.useSquircle = false;
      track.kind = domain::ControlKind::None;
      track.style = ItemStyle::SegmentTrack;
      track.bg = theme::kFillTrack;
      track.enabled = false;
      out.items.push_back(track);

      const bool isTouch = (vm.inputMode == domain::InputMode::Touch);
      LayoutItem touchSeg{};
      touchSeg.rect = {rightStart + 3.0f, 13.0f, 79.0f, 38.0f};
      touchSeg.cornerRadius = 19.0f;
      touchSeg.useSquircle = false;
      touchSeg.kind = domain::ControlKind::Button;
      touchSeg.style = ItemStyle::Segment;
      touchSeg.actionId = domain::ActionId::SettingsInputTouch;
      touchSeg.selected = isTouch;
      touchSeg.iconName = "pointer";
      touchSeg.iconSize = 18.0f;
      touchSeg.iconPlacement = IconPlacement::LeadingCentered;
      touchSeg.label = tr(loc, StrId::DesktopTouch);
      touchSeg.fontSize = 16.0f;
      touchSeg.bold = isTouch;
      touchSeg.bg = isTouch ? theme::kFillSegmentActive : theme::kTransparent;
      touchSeg.fg = isTouch ? theme::kLabelPrimary : theme::kLabelSecondary;
      applyInteractionState(touchSeg, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(touchSeg);

      const bool isMouse = (vm.inputMode == domain::InputMode::Mouse);
      LayoutItem mouseSeg{};
      mouseSeg.rect = {rightStart + 82.0f, 13.0f, 79.0f, 38.0f};
      mouseSeg.cornerRadius = 19.0f;
      mouseSeg.useSquircle = false;
      mouseSeg.kind = domain::ControlKind::Button;
      mouseSeg.style = ItemStyle::Segment;
      mouseSeg.actionId = domain::ActionId::SettingsInputMouse;
      mouseSeg.selected = isMouse;
      mouseSeg.iconName = "mouse-pointer-2";
      mouseSeg.iconSize = 18.0f;
      mouseSeg.iconPlacement = IconPlacement::LeadingCentered;
      mouseSeg.label = tr(loc, StrId::DesktopMouse);
      mouseSeg.fontSize = 16.0f;
      mouseSeg.bold = isMouse;
      mouseSeg.bg = isMouse ? theme::kFillSegmentActive : theme::kTransparent;
      mouseSeg.fg = isMouse ? theme::kLabelPrimary : theme::kLabelSecondary;
      applyInteractionState(mouseSeg, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(mouseSeg);
    }

    LayoutItem kbBtn{};
    kbBtn.rect = {panelW - 114.0f, 10.0f, 44.0f, 44.0f};
    kbBtn.cornerRadius = 22.0f;
    kbBtn.useSquircle = false;
    kbBtn.kind = domain::ControlKind::Button;
    kbBtn.style = vm.keyboardOpen ? ItemStyle::Filled : ItemStyle::Glass;
    kbBtn.actionId = domain::ActionId::DesktopToggleKeyboard;
    kbBtn.iconName = "keyboard";
    kbBtn.iconPlacement = IconPlacement::IconOnly;
    kbBtn.iconSize = 22.0f;
    kbBtn.bg = vm.keyboardOpen ? theme::kAccent : theme::kFillControl;
    kbBtn.fg = theme::kLabelPrimary;
    applyInteractionState(kbBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(kbBtn);

    LayoutItem closeBtn{};
    closeBtn.rect = {panelW - 60.0f, 10.0f, 44.0f, 44.0f};
    closeBtn.cornerRadius = 22.0f;
    closeBtn.useSquircle = false;
    closeBtn.kind = domain::ControlKind::Button;
    closeBtn.style = ItemStyle::Glass;
    closeBtn.actionId = domain::ActionId::DesktopCollapse;
    closeBtn.iconName = "chevron-down";
    closeBtn.iconPlacement = IconPlacement::IconOnly;
    closeBtn.iconSize = 22.0f;
    closeBtn.bg = theme::kFillControl;
    closeBtn.fg = theme::kLabelPrimary;
    applyInteractionState(closeBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(closeBtn);

    // Center grabber strictly between leftEnd+12 and rightStart-12
    const float freeLeft = leftEnd + 12.0f;
    const float freeRight = rightStart - 12.0f;
    const float freeW = std::max(60.0f, freeRight - freeLeft);
    const float grabHitW = std::min(180.0f, freeW);
    const float grabVisW = std::min(160.0f, freeW);
    const float grabX = freeLeft + 0.5f * (freeW - grabHitW);
    out.items.push_back(makeGrabber(
        {grabX, 16.0f, grabHitW, 32.0f},
        grabVisW, 10.0f, 5.0f, vm.grabberHovered || vm.draggableHover, vm.grabbing));
  }

  // Content region as hit-test target
  LayoutItem content{};
  content.rect = out.contentRect;
  content.cornerRadius = 14.0f;
  content.kind = domain::ControlKind::DesktopContent;
  content.enabled = vm.frameReady && !vm.sourceLost && !vm.viewOnly &&
                    (!vm.isPreview || vm.allowPreviewInput);
  out.items.push_back(content);

  // Decorative Toast overlay near bottom of panel when statusText (error) or infoToast is non-empty
  auto estimateToastWidth = [](const std::string& utf8, float fontSize) -> float {
    float units = 0.0f;
    for (std::size_t i = 0; i < utf8.size();) {
      const unsigned char c = static_cast<unsigned char>(utf8[i]);
      if (c < 0x80u) {
        units += 0.56f;
        ++i;
      } else if ((c & 0xE0u) == 0xC0u) {
        units += 0.90f;
        i += 2;
      } else if ((c & 0xF0u) == 0xE0u) {
        units += 1.05f;
        i += 3;
      } else {
        units += 1.15f;
        i += 4;
      }
    }
    return units * fontSize;
  };

  if (!out.statusText.empty()) {
    const float toastW = std::clamp(
        76.0f + estimateToastWidth(out.statusText, 16.0f), 220.0f, panelW - 80.0f);
    LayoutItem toast{};
    toast.rect = {0.5f * (panelW - toastW), panelH - 72.0f, toastW, 44.0f};
    toast.cornerRadius = 22.0f;
    toast.useSquircle = false;
    toast.kind = domain::ControlKind::None;
    toast.style = ItemStyle::Toast;
    toast.iconName = "triangle-alert";
    toast.iconSize = 20.0f;
    toast.iconPlacement = IconPlacement::LeadingCentered;
    toast.fg = theme::kOrange;
    toast.bg = theme::kGlassOverlay;
    toast.label = out.statusText;
    toast.fontSize = 16.0f;
    toast.bold = false;
    toast.enabled = false;
    out.items.push_back(toast);
  } else if (!vm.infoToast.empty()) {
    const std::string infoText = translateStatusHint(vm.infoToast, loc);
    const float toastW = std::clamp(
        76.0f + estimateToastWidth(infoText, 16.0f), 180.0f, panelW - 80.0f);
    const bool isPositive =
        (vm.infoToast == "text_copied_to_clipboard" || vm.infoToast == "pasted_from_clipboard");
    LayoutItem toast{};
    toast.rect = {0.5f * (panelW - toastW), panelH - 72.0f, toastW, 42.0f};
    toast.cornerRadius = 21.0f;
    toast.useSquircle = false;
    toast.kind = domain::ControlKind::None;
    toast.style = ItemStyle::Toast;
    toast.iconName = isPositive ? "check" : "mouse-pointer-2";
    toast.iconSize = 18.0f;
    toast.iconPlacement = IconPlacement::LeadingCentered;
    toast.fg = isPositive ? theme::kGreen : theme::kAccent;
    toast.bg = theme::kGlassOverlay;
    toast.label = infoText;
    toast.fontSize = 16.0f;
    toast.bold = false;
    toast.enabled = false;
    out.items.push_back(toast);
  }

  return out;
}

PanelLayout LayoutEngine::buildKeyboardLayout(
    const app::KeyboardViewModel& vm, domain::LayoutRevision rev) const {
  const UiLocale loc = parseUiLocale(vm.locale);
  const bool isVrc = (vm.outputTarget == domain::KeyboardOutputTarget::VrcOsc);
  const float yOff = isVrc ? 60.0f : 0.0f;

  PanelLayout out{};
  out.panel = domain::PanelKind::Keyboard;
  out.revision = rev;
  out.logicalSize = {kKeyboardLogicalWidth, isVrc ? kKeyboardVrcLogicalHeight : kKeyboardLogicalHeight};
  out.cornerRadius = 30.0f;
  out.preeditRect = {138.0f, 16.0f + yOff, 134.0f, 52.0f};
  out.headerText = "";  // Target app is rendered via StatusPill.
  out.statusText = translateStatusHint(vm.statusHint, loc);
  out.draggableHover = vm.draggableHover;
  out.grabbing = vm.grabbing;

  // Compact top grabber capsule (120x8 visual inside 160x16 hit rect)
  out.items.push_back(makeGrabber(
      {520.0f, 0.0f, 160.0f, 16.0f}, 120.0f, 8.0f, 4.0f,
      vm.grabberHovered || vm.draggableHover, vm.grabbing));

  // VRC Chatbox Draft Bar (y=20, h=48) when in VRC OSC mode.
  if (isVrc) {
    LayoutItem draftCard{};
    draftCard.rect = {16.0f, 20.0f, 914.0f, 48.0f};
    draftCard.cornerRadius = 16.0f;
    draftCard.useSquircle = true;
    draftCard.kind = domain::ControlKind::None;
    draftCard.style = ItemStyle::GroupCard;
    draftCard.bg = theme::kFillTrack;
    draftCard.enabled = false;
    out.items.push_back(draftCard);

    out.vrcDraftRect = {30.0f, 20.0f, 804.0f, 48.0f};
    if (vm.vrcDraftUtf8.empty()) {
      out.vrcDraftDisplayUtf8.clear();
      out.vrcDraftPlaceholderUtf8 = tr(loc, StrId::KbVrcPlaceholder);
    } else {
      const std::size_t totalCp = domain::countUtf8CodePoints(vm.vrcDraftUtf8);
      const std::size_t caretCp = std::min(vm.vrcCaretCodePoints, totalCp);
      constexpr std::size_t kWindowMaxCp = 34;
      constexpr std::size_t kWindowMaxAfter = 8;

      std::size_t winStart = 0;
      std::size_t winEnd = totalCp;
      if (totalCp > kWindowMaxCp) {
        const std::size_t after = std::min(kWindowMaxAfter, totalCp - caretCp);
        const std::size_t beforeMax = kWindowMaxCp - after;
        if (caretCp > beforeMax) {
          winStart = caretCp - beforeMax;
        }
        winEnd = std::min(totalCp, winStart + kWindowMaxCp);
      }

      const std::size_t startByte = domain::utf8CodePointToByteOffset(vm.vrcDraftUtf8, winStart);
      const std::size_t caretByte = domain::utf8CodePointToByteOffset(vm.vrcDraftUtf8, caretCp);
      const std::size_t endByte = domain::utf8CodePointToByteOffset(vm.vrcDraftUtf8, winEnd);

      std::string disp;
      if (winStart > 0) disp += "\xE2\x80\xA6";
      disp.append(vm.vrcDraftUtf8, startByte, caretByte - startByte);
      disp.push_back('|');
      disp.append(vm.vrcDraftUtf8, caretByte, endByte - caretByte);
      if (winEnd < totalCp) disp += "\xE2\x80\xA6";
      out.vrcDraftDisplayUtf8 = std::move(disp);
      out.vrcDraftPlaceholderUtf8.clear();
    }

    LayoutItem counter{};
    counter.rect = {838.0f, 20.0f, 84.0f, 48.0f};
    counter.cornerRadius = 0.0f;
    counter.useSquircle = false;
    counter.kind = domain::ControlKind::None;
    counter.style = ItemStyle::TextLabel;
    counter.label = std::to_string(vm.vrcDraftCodePointCount) + "/144";
    counter.fontSize = 15.0f;
    counter.centered = true;
    counter.fg = (vm.vrcDraftCodePointCount >= 144)
                     ? theme::kRed
                     : ((vm.vrcDraftCodePointCount >= 120) ? theme::kOrange : theme::kLabelSecondary);
    counter.bg = theme::kTransparent;
    counter.enabled = false;
    out.items.push_back(counter);

    LayoutItem clearBtn{};
    clearBtn.rect = {940.0f, 22.0f, 104.0f, 44.0f};
    clearBtn.cornerRadius = 22.0f;
    clearBtn.useSquircle = false;
    clearBtn.kind = domain::ControlKind::Button;
    clearBtn.style = ItemStyle::Glass;
    clearBtn.actionId = domain::ActionId::KbVrcClear;
    clearBtn.iconName = "x";
    clearBtn.iconSize = 18.0f;
    clearBtn.iconPlacement = IconPlacement::LeadingCentered;
    clearBtn.label = tr(loc, StrId::KbVrcClear);
    clearBtn.fontSize = 17.0f;
    clearBtn.enabled = !vm.vrcDraftUtf8.empty();
    clearBtn.bg = theme::kFillControl;
    clearBtn.fg = theme::kLabelPrimary;
    applyInteractionState(clearBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(clearBtn);

    LayoutItem sendBtn{};
    sendBtn.rect = {1052.0f, 22.0f, 132.0f, 44.0f};
    sendBtn.cornerRadius = 22.0f;
    sendBtn.useSquircle = false;
    sendBtn.kind = domain::ControlKind::Button;
    sendBtn.style = ItemStyle::Filled;
    sendBtn.actionId = domain::ActionId::KbVrcSend;
    sendBtn.iconName = "send";
    sendBtn.iconSize = 18.0f;
    sendBtn.iconPlacement = IconPlacement::LeadingCentered;
    sendBtn.label = vm.vrcDraftUtf8.empty() ? tr(loc, StrId::KbVrcClearBox) : tr(loc, StrId::KbVrcSend);
    sendBtn.fontSize = 18.0f;
    sendBtn.bold = true;
    sendBtn.enabled = vm.preeditUtf8.empty();
    sendBtn.bg = theme::kAccent;
    sendBtn.fg = theme::kLabelPrimary;
    applyInteractionState(sendBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(sendBtn);
  }

  // Candidate row (y=16+yOff, h=52): Target App Pill + Preedit (renderer) + Separator + Candidates + Pagination
  LayoutItem pill{};
  pill.rect = {16.0f, 22.0f + yOff, 114.0f, 40.0f};
  pill.cornerRadius = 20.0f;
  pill.useSquircle = false;
  pill.kind = domain::ControlKind::None;
  pill.style = ItemStyle::StatusPill;
  pill.hasStatusDot = true;
  if (isVrc) {
    pill.statusDotColor = theme::kGreen;
    pill.label = tr(loc, StrId::KbVrcPill);
  } else {
    pill.statusDotColor = vm.targetAppName.empty() ? theme::kLabelTertiary : theme::kGreen;
    pill.label = vm.targetAppName.empty() ? tr(loc, StrId::KbNoTarget) : vm.targetAppName;
  }
  pill.fontSize = 17.0f;
  pill.bold = false;
  pill.bg = theme::kFillControl;
  pill.fg = theme::kLabelPrimary;
  pill.enabled = false;
  out.items.push_back(pill);

  if (!vm.preeditUtf8.empty()) {
    LayoutItem sep{};
    sep.rect = {278.0f, 28.0f + yOff, 1.0f, 28.0f};
    sep.cornerRadius = 0.0f;
    sep.useSquircle = false;
    sep.kind = domain::ControlKind::None;
    sep.style = ItemStyle::Separator;
    sep.bg = theme::kSeparator;
    sep.enabled = false;
    out.items.push_back(sep);
  }

  // Middle area (x=288..1076)
  if (vm.modeSwitchConfirmOpen) {
    float cx = 288.0f;
    if (!vm.candidates.empty()) {
      LayoutItem keep{};
      keep.rect = {cx, 20.0f + yOff, 220.0f, 44.0f};
      keep.cornerRadius = 22.0f;
      keep.useSquircle = false;
      keep.kind = domain::ControlKind::Button;
      keep.style = ItemStyle::Filled;
      keep.actionId = domain::ActionId::ConfirmKeepAndCommit;
      const std::string targetWord = vm.candidates[0].textUtf8;
      keep.label = formatModeSwitchKeepWord(loc, targetWord);
      keep.fontSize = 17.0f;
      keep.bold = true;
      keep.bg = theme::kAccent;
      keep.fg = theme::kLabelPrimary;
      applyInteractionState(keep, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(keep);
      cx = keep.rect.right() + 10.0f;
    } else if (!vm.preeditUtf8.empty()) {
      LayoutItem rawBtn{};
      rawBtn.rect = {cx, 20.0f + yOff, 170.0f, 44.0f};
      rawBtn.cornerRadius = 22.0f;
      rawBtn.useSquircle = false;
      rawBtn.kind = domain::ControlKind::Button;
      rawBtn.style = ItemStyle::Filled;
      rawBtn.actionId = domain::ActionId::KbCommitRawPreedit;
      rawBtn.label = tr(loc, StrId::KbModeSwitchRawText);
      rawBtn.fontSize = 17.0f;
      rawBtn.bold = true;
      rawBtn.bg = theme::kAccent;
      rawBtn.fg = theme::kLabelPrimary;
      applyInteractionState(rawBtn, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(rawBtn);
      cx = rawBtn.rect.right() + 10.0f;
    }

    LayoutItem discard{};
    discard.rect = {cx, 20.0f + yOff, 160.0f, 44.0f};
    discard.cornerRadius = 22.0f;
    discard.useSquircle = false;
    discard.kind = domain::ControlKind::Button;
    discard.style = ItemStyle::Destructive;
    discard.actionId = domain::ActionId::ConfirmDiscardAndSwitch;
    discard.label = tr(loc, StrId::KbModeSwitchDiscard);
    discard.fontSize = 17.0f;
    discard.bold = false;
    discard.bg = theme::kFillControl;
    discard.fg = theme::kRed;
    applyInteractionState(discard, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(discard);
    cx = discard.rect.right() + 10.0f;

    LayoutItem cont{};
    cont.rect = {cx, 20.0f + yOff, 140.0f, 44.0f};
    cont.cornerRadius = 22.0f;
    cont.useSquircle = false;
    cont.kind = domain::ControlKind::Button;
    cont.style = ItemStyle::Glass;
    cont.actionId = domain::ActionId::ConfirmContinuePinyin;
    cont.label = tr(loc, StrId::KbModeSwitchContinue);
    cont.fontSize = 17.0f;
    cont.bold = false;
    cont.bg = theme::kFillControl;
    cont.fg = theme::kLabelPrimary;
    applyInteractionState(cont, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(cont);
  } else {
    for (std::uint32_t i = 0; i < 5; ++i) {
      LayoutItem cand{};
      cand.rect = {288.0f + static_cast<float>(i) * 156.0f, 20.0f + yOff, 148.0f, 44.0f};
      cand.cornerRadius = 22.0f;
      cand.useSquircle = false;
      cand.kind = domain::ControlKind::CandidateItem;
      cand.actionId = static_cast<domain::ActionId>(
          static_cast<std::uint32_t>(domain::ActionId::KbCandidate0) + i);
      cand.param = i;
      if (i < vm.candidates.size()) {
        cand.label = vm.candidates[i].textUtf8;
        cand.enabled = true;
        cand.fontSize = 24.0f;
        cand.bold = (i == 0);
        cand.style = (i == 0) ? ItemStyle::Glass : ItemStyle::Plain;
        cand.bg = (i == 0) ? theme::kFillCandidatePrimary : theme::kTransparent;
        cand.fg = (i == 0) ? theme::kLabelPrimary : theme::kLabelSecondaryBright;
      } else {
        cand.label = "";
        cand.enabled = false;
        cand.style = ItemStyle::Plain;
        cand.bg = theme::kTransparent;
      }
      applyInteractionState(cand, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(cand);
    }

    if (!vm.preeditUtf8.empty() && vm.candidates.empty()) {
      LayoutItem rawBtn{};
      rawBtn.rect = {288.0f, 20.0f + yOff, 180.0f, 44.0f};
      rawBtn.cornerRadius = 22.0f;
      rawBtn.useSquircle = false;
      rawBtn.kind = domain::ControlKind::Button;
      rawBtn.style = ItemStyle::Filled;
      rawBtn.actionId = domain::ActionId::KbCommitRawPreedit;
      rawBtn.label = tr(loc, StrId::KbModeSwitchRawText);
      rawBtn.fontSize = 18.0f;
      rawBtn.bold = true;
      rawBtn.bg = theme::kAccent;
      rawBtn.fg = theme::kLabelPrimary;
      applyInteractionState(rawBtn, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(rawBtn);
    } else if (vm.preeditUtf8.empty() && !out.statusText.empty()) {
      LayoutItem hint{};
      hint.rect = {288.0f, 20.0f + yOff, 780.0f, 44.0f};
      hint.cornerRadius = 0.0f;
      hint.useSquircle = false;
      hint.kind = domain::ControlKind::None;
      hint.style = ItemStyle::TextLabel;
      hint.centered = false;
      const bool isPositiveHint =
          (vm.statusHint == "vrc_chatbox_sent" || vm.statusHint == "vrc_chatbox_cleared");
      hint.iconName = isPositiveHint ? "check" : "triangle-alert";
      hint.iconSize = 18.0f;
      hint.iconPlacement = IconPlacement::Leading;
      hint.fg = isPositiveHint ? theme::kGreen : theme::kLabelSecondary;
      hint.bg = theme::kTransparent;
      hint.fontSize = 17.0f;
      hint.bold = false;
      hint.label = out.statusText;
      hint.enabled = false;
      out.items.push_back(hint);
    }
  }

  // Pagination capsules (right side of candidate row)
  LayoutItem prev{};
  prev.rect = {1088.0f, 20.0f + yOff, 44.0f, 44.0f};
  prev.cornerRadius = 22.0f;
  prev.useSquircle = false;
  prev.kind = domain::ControlKind::Button;
  prev.style = ItemStyle::Glass;
  prev.actionId = domain::ActionId::KbPrevPage;
  prev.iconName = "chevron-left";
  prev.iconPlacement = IconPlacement::IconOnly;
  prev.iconSize = 22.0f;
  prev.label = "";
  prev.enabled = !vm.preeditUtf8.empty() && vm.pageNo > 0 && !vm.modeSwitchConfirmOpen;
  prev.bg = theme::kFillControl;
  prev.fg = prev.enabled ? theme::kLabelPrimary : theme::kLabelDisabled;
  applyInteractionState(prev, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(prev);

  LayoutItem next{};
  next.rect = {1140.0f, 20.0f + yOff, 44.0f, 44.0f};
  next.cornerRadius = 22.0f;
  next.useSquircle = false;
  next.kind = domain::ControlKind::Button;
  next.style = ItemStyle::Glass;
  next.actionId = domain::ActionId::KbNextPage;
  next.iconName = "chevron-right";
  next.iconPlacement = IconPlacement::IconOnly;
  next.iconSize = 22.0f;
  next.label = "";
  next.enabled = !vm.preeditUtf8.empty() && !vm.isLastPage && !vm.modeSwitchConfirmOpen;
  next.bg = theme::kFillControl;
  next.fg = next.enabled ? theme::kLabelPrimary : theme::kLabelDisabled;
  applyInteractionState(next, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(next);

  // 4 Key rows matching WristDesk-UI-Apple.svg: y = 76, 139, 202, 265; h = 55; r = 14 squircle
  const auto& keys = keysForPage(vm.page);
  std::uint32_t idx = 0;
  auto pushKey = [&](float x, float y, float w, float h) {
    if (idx >= keys.size()) return;
    const KeyDef& kd = keys[idx];
    LayoutItem it{};
    it.rect = {x, y, w, h};
    it.cornerRadius = 14.0f;
    it.useSquircle = true;
    it.kind = domain::ControlKind::KeyButton;
    it.actionId = domain::ActionId::KbKey;
    it.param = idx;
    it.label = kd.label;
    it.fontSize = 26.0f;
    it.bold = false;
    it.style = ItemStyle::Key;
    it.bg = theme::kFillKey;
    it.fg = theme::kLabelPrimary;

    switch (kd.kind) {
      case domain::KeyIntentKind::Backspace:
        it.style = ItemStyle::KeyFunction;
        it.bg = theme::kFillKeyFunction;
        it.iconName = "delete";
        it.iconPlacement = IconPlacement::IconOnly;
        it.iconSize = 26.0f;
        it.label = "";
        break;
      case domain::KeyIntentKind::Enter:
        if (isVrc && vm.preeditUtf8.empty()) {
          it.style = ItemStyle::Filled;
          it.bg = theme::kAccent;
          it.fg = theme::kLabelPrimary;
          it.iconName = "send";
          it.iconPlacement = IconPlacement::LeadingCentered;
          it.iconSize = 20.0f;
          it.label = vm.vrcDraftUtf8.empty() ? tr(loc, StrId::KbVrcClearBox) : tr(loc, StrId::KbVrcSend);
          it.fontSize = 19.0f;
          it.bold = true;
        } else {
          it.style = ItemStyle::KeyFunction;
          it.bg = theme::kFillKeyFunction;
          it.iconName = "corner-down-left";
          it.iconPlacement = IconPlacement::IconOnly;
          it.iconSize = 26.0f;
          it.label = "";
        }
        break;
      case domain::KeyIntentKind::ShiftToggle:
        it.style = (vm.shiftMode != domain::ShiftMode::Off) ? ItemStyle::Filled : ItemStyle::KeyFunction;
        it.bg = (vm.shiftMode != domain::ShiftMode::Off) ? theme::kAccent : theme::kFillKeyFunction;
        it.iconName = "arrow-big-up";
        it.iconPlacement = IconPlacement::IconOnly;
        it.iconSize = 26.0f;
        it.label = "";
        break;
      case domain::KeyIntentKind::Cancel:
        it.style = ItemStyle::KeyFunction;
        it.bg = theme::kFillKeyFunction;
        it.iconName = "x";
        it.iconPlacement = IconPlacement::IconOnly;
        it.iconSize = 24.0f;
        it.label = "";
        break;
      case domain::KeyIntentKind::ToggleSymbolsPage:
        it.style = ItemStyle::KeyFunction;
        it.bg = theme::kFillKeyFunction;
        it.fg = theme::kLabelSecondaryBright;
        it.fontSize = 18.0f;
        break;
      case domain::KeyIntentKind::ToggleChinese:
        it.style = ItemStyle::KeyFunction;
        it.bg = theme::kFillKeyFunction;
        it.fg = theme::kLabelPrimary;
        it.iconName = "languages";
        it.iconSize = 22.0f;
        it.iconPlacement = IconPlacement::LeadingCentered;
        it.label = vm.chineseMode ? tr(loc, StrId::KbLangZh) : tr(loc, StrId::KbLangEn);
        it.fontSize = 17.0f;
        break;
      case domain::KeyIntentKind::Space:
        it.style = ItemStyle::Key;
        it.bg = theme::kFillKey;
        it.fg = theme::kLabelSecondary;
        it.label = vm.chineseMode ? tr(loc, StrId::KbSpacePick) : tr(loc, StrId::KbSpace);
        it.fontSize = 18.0f;
        break;
      case domain::KeyIntentKind::ArrowLeft:
        it.style = ItemStyle::KeyFunction;
        it.bg = theme::kFillKeyFunction;
        it.iconName = "chevron-left";
        it.iconPlacement = IconPlacement::IconOnly;
        it.iconSize = 24.0f;
        it.label = "";
        break;
      case domain::KeyIntentKind::ArrowRight:
        it.style = ItemStyle::KeyFunction;
        it.bg = theme::kFillKeyFunction;
        it.iconName = "chevron-right";
        it.iconPlacement = IconPlacement::IconOnly;
        it.iconSize = 24.0f;
        it.label = "";
        break;
      default:
        if (!vm.chineseMode && vm.page == domain::KeyboardPage::Letters) {
          if (kd.label == "，") it.label = ",";
          else if (kd.label == "。") it.label = ".";
        }
        break;
    }

    applyInteractionState(it, vm.hoveredAction, vm.pressedAction, vm.hoveredParam, vm.pressedParam);
    out.items.push_back(it);
    ++idx;
  };

  // Row 1 (y=76+yOff): 10 char keys + Backspace
  for (int i = 0; i < 10; ++i) pushKey(16.0f + static_cast<float>(i) * 104.0f, 76.0f + yOff, 96.0f, 55.0f);
  pushKey(1056.0f, 76.0f + yOff, 128.0f, 55.0f);

  // Row 2 (y=139+yOff): 9 char keys + Enter
  for (int i = 0; i < 9; ++i) pushKey(16.0f + static_cast<float>(i) * 110.0f, 139.0f + yOff, 102.0f, 55.0f);
  pushKey(1006.0f, 139.0f + yOff, 178.0f, 55.0f);

  // Row 3 (y=202+yOff): Left fn + 7 char keys + 2 punct keys + Right fn
  pushKey(16.0f, 202.0f + yOff, 128.0f, 55.0f);
  for (int i = 0; i < 7; ++i) pushKey(152.0f + static_cast<float>(i) * 106.0f, 202.0f + yOff, 98.0f, 55.0f);
  pushKey(894.0f, 202.0f + yOff, 78.0f, 55.0f);
  pushKey(980.0f, 202.0f + yOff, 78.0f, 55.0f);
  pushKey(1066.0f, 202.0f + yOff, 118.0f, 55.0f);

  // Row 4 (y=265+yOff, x=16..1184): Ctrl, 123, 中/英, 桌面/VRC, Space, Mic, Left, Right, 收起
  // All 37 KbKey indices (0..36) remain UNCHANGED.
  LayoutItem ctrlBtn{};
  ctrlBtn.rect = {16.0f, 265.0f + yOff, 78.0f, 55.0f};
  ctrlBtn.cornerRadius = 14.0f;
  ctrlBtn.useSquircle = true;
  ctrlBtn.kind = domain::ControlKind::Button;
  ctrlBtn.actionId = domain::ActionId::KbCtrlToggle;
  ctrlBtn.style = vm.ctrlArmed ? ItemStyle::Filled : ItemStyle::KeyFunction;
  ctrlBtn.bg = vm.ctrlArmed ? theme::kAccent : theme::kFillKeyFunction;
  ctrlBtn.fg = theme::kLabelPrimary;
  ctrlBtn.label = tr(loc, StrId::KbCtrl);
  ctrlBtn.fontSize = 18.0f;
  ctrlBtn.bold = vm.ctrlArmed;
  applyInteractionState(ctrlBtn, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(ctrlBtn);

  pushKey(102.0f, 265.0f + yOff, 78.0f, 55.0f);   // idx 32: ToggleSymbolsPage
  pushKey(188.0f, 265.0f + yOff, 102.0f, 55.0f);  // idx 33: ToggleChinese

  LayoutItem targetBtn{};
  targetBtn.rect = {298.0f, 265.0f + yOff, 124.0f, 55.0f};
  targetBtn.cornerRadius = 14.0f;
  targetBtn.useSquircle = true;
  targetBtn.kind = domain::ControlKind::Button;
  targetBtn.actionId = domain::ActionId::KbToggleOutputTarget;
  targetBtn.iconSize = 18.0f;
  targetBtn.iconPlacement = IconPlacement::LeadingCentered;
  targetBtn.fontSize = 16.0f;
  if (isVrc) {
    targetBtn.style = ItemStyle::Filled;
    targetBtn.bg = theme::kAccent;
    targetBtn.fg = theme::kLabelPrimary;
    targetBtn.iconName = "message-square";
    targetBtn.label = tr(loc, StrId::KbTargetVrc);
    targetBtn.bold = true;
  } else {
    targetBtn.style = ItemStyle::KeyFunction;
    targetBtn.bg = theme::kFillKeyFunction;
    targetBtn.fg = theme::kLabelPrimary;
    targetBtn.iconName = "monitor";
    targetBtn.label = tr(loc, StrId::KbTargetDesktop);
    targetBtn.bold = false;
  }
  applyInteractionState(targetBtn, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(targetBtn);

  pushKey(430.0f, 265.0f + yOff, 350.0f, 55.0f);  // idx 34: Space

  LayoutItem micBtn{};
  micBtn.rect = keyboardMicButtonRect(isVrc);
  micBtn.cornerRadius = 14.0f;
  micBtn.useSquircle = true;
  micBtn.kind = domain::ControlKind::Button;
  micBtn.actionId = domain::ActionId::KbVoiceToggle;
  micBtn.iconName = "mic";
  micBtn.iconPlacement = IconPlacement::IconOnly;
  micBtn.iconSize = 24.0f;
  micBtn.style = vm.voiceActive ? ItemStyle::Filled : ItemStyle::KeyFunction;
  micBtn.bg = vm.voiceActive ? theme::kAccent : theme::kFillKeyFunction;
  micBtn.fg = theme::kLabelPrimary;
  applyInteractionState(micBtn, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(micBtn);

  pushKey(864.0f, 265.0f + yOff, 76.0f, 55.0f);   // idx 35: ArrowLeft
  pushKey(948.0f, 265.0f + yOff, 76.0f, 55.0f);   // idx 36: ArrowRight

  LayoutItem close{};
  close.rect = {1032.0f, 265.0f + yOff, 152.0f, 55.0f};
  close.cornerRadius = 14.0f;
  close.useSquircle = true;
  close.kind = domain::ControlKind::Button;
  close.style = ItemStyle::KeyFunction;
  close.actionId = domain::ActionId::KbClose;
  close.iconName = "chevron-down";
  close.iconPlacement = IconPlacement::LeadingCentered;
  close.iconSize = 22.0f;
  close.label = tr(loc, StrId::KbHide);
  close.fontSize = 18.0f;
  close.bold = false;
  close.bg = theme::kFillKeyFunction;
  close.fg = theme::kLabelSecondaryBright;
  applyInteractionState(close, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(close);

  return out;
}

PanelLayout LayoutEngine::buildSettingsLayout(
    const app::SettingsViewModel& vm, domain::LayoutRevision rev) const {
  const UiLocale loc = parseUiLocale(vm.locale);
  PanelLayout out{};
  out.panel = domain::PanelKind::Settings;
  out.revision = rev;
  out.logicalSize = {kSettingsLogicalWidth, kSettingsLogicalHeight};
  out.cornerRadius = 40.0f;
  out.headerText = vm.suspended ? tr(loc, StrId::SettingsHeaderPaused)
                                : tr(loc, StrId::SettingsHeaderNormal);
  out.draggableHover = vm.draggableHover;
  out.grabbing = vm.grabbing;

  // Top grabber capsule (120x8 visual inside 140x20 hit rect)
  out.items.push_back(makeGrabber(
      {290.0f, 2.0f, 140.0f, 20.0f}, 120.0f, 8.0f, 4.0f,
      vm.grabberHovered || vm.draggableHover, vm.grabbing));

  const bool bgEnabled = !vm.confirmClearLearnOpen;

  if (!vm.isDashboard && !vm.confirmClearLearnOpen) {
    LayoutItem close{};
    close.rect = {656.0f, 22.0f, 40.0f, 40.0f};
    close.cornerRadius = 20.0f;
    close.useSquircle = false;
    close.kind = domain::ControlKind::Button;
    close.style = ItemStyle::Glass;
    close.actionId = domain::ActionId::SettingsClose;
    close.iconName = "x";
    close.iconPlacement = IconPlacement::IconOnly;
    close.iconSize = 20.0f;
    close.bg = theme::kFillControl;
    close.fg = theme::kLabelPrimary;
    applyInteractionState(close, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(close);
  }

  // Dedicated recovery view when paused (fixes H02!)
  if (vm.suspended) {
    LayoutItem card{};
    card.rect = {96.0f, 108.0f, 528.0f, 256.0f};
    card.cornerRadius = 20.0f;
    card.useSquircle = true;
    card.kind = domain::ControlKind::None;
    card.style = ItemStyle::GroupCard;
    card.bg = theme::kFillControl;
    card.enabled = false;
    out.items.push_back(card);

    LayoutItem desc{};
    desc.rect = {120.0f, 126.0f, 480.0f, 44.0f};
    desc.cornerRadius = 0.0f;
    desc.useSquircle = false;
    desc.kind = domain::ControlKind::None;
    desc.style = ItemStyle::TextLabel;
    desc.centered = true;
    desc.fontSize = 16.0f;
    desc.bold = false;
    desc.fg = theme::kLabelSecondary;
    desc.bg = theme::kTransparent;
    desc.label = tr(loc, StrId::SettingsPausedDesc);
    desc.enabled = false;
    out.items.push_back(desc);

    LayoutItem resume{};
    resume.rect = {160.0f, 186.0f, 400.0f, 56.0f};
    resume.cornerRadius = 28.0f;
    resume.useSquircle = false;
    resume.kind = domain::ControlKind::Button;
    resume.style = ItemStyle::Filled;
    resume.actionId = domain::ActionId::SettingsPauseAll;
    resume.label = tr(loc, StrId::SettingsPausedResume);
    resume.bg = theme::kAccent;
    resume.fg = theme::kLabelPrimary;
    resume.fontSize = 22.0f;
    resume.bold = true;
    applyInteractionState(resume, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(resume);

    LayoutItem quit{};
    quit.rect = {160.0f, 260.0f, 400.0f, 52.0f};
    quit.cornerRadius = 26.0f;
    quit.useSquircle = false;
    quit.kind = domain::ControlKind::Button;
    quit.style = ItemStyle::Destructive;
    quit.actionId = domain::ActionId::SettingsQuit;
    quit.iconName = "power";
    quit.iconSize = 20.0f;
    quit.iconPlacement = IconPlacement::LeadingCentered;
    quit.label = tr(loc, StrId::SettingsPausedQuit);
    quit.bg = theme::kFillControl;
    quit.fg = theme::kRed;
    quit.fontSize = 20.0f;
    quit.bold = false;
    applyInteractionState(quit, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(quit);

    out.statusText = "";
    return out;
  }

  // Segmented 4-tab bar: y=68, h=44, x=24, w=672, r=22
  LayoutItem tabTrack{};
  tabTrack.rect = {24.0f, 68.0f, 672.0f, 44.0f};
  tabTrack.cornerRadius = 22.0f;
  tabTrack.useSquircle = false;
  tabTrack.kind = domain::ControlKind::None;
  tabTrack.style = ItemStyle::SegmentTrack;
  tabTrack.bg = theme::kFillTrack;
  tabTrack.enabled = false;
  out.items.push_back(tabTrack);

  const char* tabNames[4] = {
      tr(loc, StrId::SettingsTabWear),
      tr(loc, StrId::SettingsTabDesktop),
      tr(loc, StrId::SettingsTabKeyboard),
      tr(loc, StrId::SettingsTabSystem),
  };
  const domain::ActionId tabIds[4] = {
      domain::ActionId::SettingsTabWear,
      domain::ActionId::SettingsTabDesktop,
      domain::ActionId::SettingsTabKeyboard,
      domain::ActionId::SettingsTabSystem,
  };
  for (int i = 0; i < 4; ++i) {
    LayoutItem t{};
    t.rect = {27.0f + static_cast<float>(i) * 166.5f, 71.0f, 166.5f, 38.0f};
    t.cornerRadius = 19.0f;
    t.useSquircle = false;
    t.kind = domain::ControlKind::Button;
    t.style = ItemStyle::Segment;
    t.actionId = tabIds[i];
    t.label = tabNames[i];
    t.fontSize = 18.0f;
    const bool selected = (static_cast<int>(vm.tab) == i);
    t.selected = selected;
    t.bold = selected;
    t.enabled = bgEnabled;
    t.bg = selected ? theme::kFillSegmentActive : theme::kTransparent;
    t.fg = selected ? theme::kLabelPrimary : theme::kLabelSecondary;
    applyInteractionState(t, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(t);
  }

  // Helpers for Inset Grouped List (x=24, w=672, y=128, row h=52, card r=16 squircle)
  constexpr float kCardX = 24.0f;
  constexpr float kCardY = 128.0f;
  constexpr float kCardW = 672.0f;
  constexpr float kRowH = 52.0f;

  auto pushGroupCard = [&](int rowCount) {
    LayoutItem card{};
    card.rect = {kCardX, kCardY, kCardW, kRowH * static_cast<float>(rowCount)};
    card.cornerRadius = 16.0f;
    card.useSquircle = true;
    card.kind = domain::ControlKind::None;
    card.style = ItemStyle::GroupCard;
    card.bg = theme::kFillControl;
    card.enabled = false;
    out.items.push_back(card);

    for (int r = 1; r < rowCount; ++r) {
      LayoutItem sep{};
      sep.rect = {40.0f, kCardY + kRowH * static_cast<float>(r), 656.0f, 1.0f};
      sep.cornerRadius = 0.0f;
      sep.useSquircle = false;
      sep.kind = domain::ControlKind::None;
      sep.style = ItemStyle::Separator;
      sep.bg = theme::kSeparator;
      sep.enabled = false;
      out.items.push_back(sep);
    }
  };

  auto pushRowLabel = [&](int row, const std::string& label, const std::string& secondary = "",
                          float width = 0.0f) {
    LayoutItem lbl{};
    lbl.rect = {kCardX, kCardY + kRowH * static_cast<float>(row), width > 0.0f ? width : kCardW, kRowH};
    lbl.cornerRadius = 0.0f;
    lbl.useSquircle = false;
    lbl.kind = domain::ControlKind::None;
    lbl.style = ItemStyle::TextLabel;
    lbl.iconPlacement = IconPlacement::Leading;
    lbl.centered = false;
    lbl.label = label;
    lbl.secondaryLabel = secondary;
    lbl.fontSize = 18.0f;
    lbl.bold = false;
    lbl.fg = theme::kLabelPrimary;
    lbl.bg = theme::kTransparent;
    lbl.enabled = false;
    out.items.push_back(lbl);
  };

  auto pushRowButton = [&](int row, ItemStyle style, domain::ActionId id, const std::string& label,
                           const std::string& secondary = "", const std::string& icon = "",
                           const std::string& trailingIcon = "", bool toggleOn = false) {
    LayoutItem b{};
    b.rect = {kCardX, kCardY + kRowH * static_cast<float>(row), kCardW, kRowH};
    b.cornerRadius = 0.0f;
    b.useSquircle = false;
    b.kind = domain::ControlKind::Button;
    b.style = style;
    b.actionId = id;
    b.centered = false;
    b.label = label;
    b.secondaryLabel = secondary;
    b.iconName = icon;
    b.iconSize = 20.0f;
    b.iconPlacement = IconPlacement::Leading;
    b.trailingIconName = trailingIcon;
    b.toggleOn = toggleOn;
    b.fontSize = 18.0f;
    b.bold = false;
    b.bg = theme::kTransparent;
    b.fg = (style == ItemStyle::Destructive) ? theme::kRed : theme::kLabelPrimary;
    b.enabled = bgEnabled;
    applyInteractionState(b, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(b);
  };

  auto pushSegmentTrack = [&](float x, float y, float w, float h) {
    LayoutItem tr{};
    tr.rect = {x, y, w, h};
    tr.cornerRadius = 0.5f * h;
    tr.useSquircle = false;
    tr.kind = domain::ControlKind::None;
    tr.style = ItemStyle::SegmentTrack;
    tr.bg = theme::kFillTrack;
    tr.enabled = false;
    out.items.push_back(tr);
  };

  auto pushSegmentBtn = [&](float x, float y, float w, float h, domain::ActionId id,
                            const std::string& label, bool selected) {
    LayoutItem s{};
    s.rect = {x, y, w, h};
    s.cornerRadius = 0.5f * h;
    s.useSquircle = false;
    s.kind = domain::ControlKind::Button;
    s.style = ItemStyle::Segment;
    s.actionId = id;
    s.label = label;
    s.fontSize = 16.0f;
    s.selected = selected;
    s.bold = selected;
    s.bg = selected ? theme::kFillSegmentActive : theme::kTransparent;
    s.fg = selected ? theme::kLabelPrimary : theme::kLabelSecondary;
    s.enabled = bgEnabled;
    applyInteractionState(s, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(s);
  };

  auto pushCapsule = [&](float x, float y, float w, float h, ItemStyle style,
                         domain::ActionId id, const std::string& label, float fontSize = 16.0f) {
    LayoutItem c{};
    c.rect = {x, y, w, h};
    c.cornerRadius = 0.5f * h;
    c.useSquircle = false;
    c.kind = domain::ControlKind::Button;
    c.style = style;
    c.actionId = id;
    c.label = label;
    c.fontSize = fontSize;
    c.bold = (style == ItemStyle::Filled || style == ItemStyle::DestructiveFilled);
    c.bg = (style == ItemStyle::Filled) ? theme::kAccent
         : (style == ItemStyle::DestructiveFilled) ? theme::kRed
         : theme::kFillControl;
    c.fg = theme::kLabelPrimary;
    c.enabled = bgEnabled;
    applyInteractionState(c, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(c);
  };

  if (vm.tab == app::SettingsTab::Wear) {
    pushGroupCard(4);
    // Row 0: Watch Hand + 2-segment control
    pushRowLabel(0, tr(loc, StrId::SettingsWatchHand));
    pushSegmentTrack(492.0f, 134.0f, 188.0f, 40.0f);
    pushSegmentBtn(495.0f, 137.0f, 91.0f, 34.0f, domain::ActionId::SettingsHandLeft,
                   tr(loc, StrId::SettingsHandLeft), vm.watchHand == domain::Hand::Left);
    pushSegmentBtn(586.0f, 137.0f, 91.0f, 34.0f, domain::ActionId::SettingsHandRight,
                   tr(loc, StrId::SettingsHandRight), vm.watchHand == domain::Hand::Right);

    // Row 1: Wrist Offset + right action capsules
    pushRowLabel(1, tr(loc, StrId::SettingsWristOffset));
    if (vm.calibratingWrist) {
      pushCapsule(392.0f, 188.0f, 86.0f, 36.0f, ItemStyle::Filled,
                  domain::ActionId::SettingsCalibrateWrist, tr(loc, StrId::SettingsSave));
      pushCapsule(486.0f, 188.0f, 86.0f, 36.0f, ItemStyle::Glass,
                  domain::ActionId::ConfirmCancel, tr(loc, StrId::SettingsCancel));
      pushCapsule(580.0f, 188.0f, 100.0f, 36.0f, ItemStyle::Glass,
                  domain::ActionId::SettingsResetHand, tr(loc, StrId::SettingsDefaultShort));
    } else {
      pushCapsule(472.0f, 188.0f, 92.0f, 36.0f, ItemStyle::Glass,
                  domain::ActionId::SettingsCalibrateWrist, tr(loc, StrId::SettingsCalibrate));
      pushCapsule(572.0f, 188.0f, 108.0f, 36.0f, ItemStyle::Glass,
                  domain::ActionId::SettingsResetHand, tr(loc, StrId::SettingsResetDefault));
    }

    // Row 2: Floating watch toggle
    pushRowButton(2, ItemStyle::Toggle, domain::ActionId::SettingsToggleDetach,
                  tr(loc, StrId::SettingsFloatingWatch), "", "", "", vm.watchFloating);

    // Row 3: Recall all panels
    pushRowButton(3, ItemStyle::Plain, domain::ActionId::SettingsRecallAll,
                  tr(loc, StrId::SettingsRecallAll), "", "", "chevron-right");
  } else if (vm.tab == app::SettingsTab::Desktop) {
    constexpr float kDeskCardY = 122.0f;
    constexpr float kDeskRowH = 44.0f;

    LayoutItem card{};
    card.rect = {kCardX, kDeskCardY, kCardW, kDeskRowH * 6.0f};
    card.cornerRadius = 16.0f;
    card.useSquircle = true;
    card.kind = domain::ControlKind::None;
    card.style = ItemStyle::GroupCard;
    card.bg = theme::kFillControl;
    card.enabled = false;
    out.items.push_back(card);

    for (int r = 1; r < 6; ++r) {
      LayoutItem sep{};
      sep.rect = {40.0f, kDeskCardY + kDeskRowH * static_cast<float>(r), 656.0f, 1.0f};
      sep.cornerRadius = 0.0f;
      sep.useSquircle = false;
      sep.kind = domain::ControlKind::None;
      sep.style = ItemStyle::Separator;
      sep.bg = theme::kSeparator;
      sep.enabled = false;
      out.items.push_back(sep);
    }

    auto pushDeskRowLabel = [&](int row, const std::string& label, const std::string& secondary = "",
                                float width = 0.0f) {
      LayoutItem lbl{};
      lbl.rect = {kCardX, kDeskCardY + kDeskRowH * static_cast<float>(row),
                  width > 0.0f ? width : kCardW, kDeskRowH};
      lbl.cornerRadius = 0.0f;
      lbl.useSquircle = false;
      lbl.kind = domain::ControlKind::None;
      lbl.style = ItemStyle::TextLabel;
      lbl.iconPlacement = IconPlacement::Leading;
      lbl.centered = false;
      lbl.label = label;
      lbl.secondaryLabel = secondary;
      lbl.fontSize = 17.0f;
      lbl.bold = false;
      lbl.fg = theme::kLabelPrimary;
      lbl.bg = theme::kTransparent;
      lbl.enabled = false;
      out.items.push_back(lbl);
    };

    auto pushDeskRowButton = [&](int row, ItemStyle style, domain::ActionId id, const std::string& label,
                                 const std::string& secondary = "", const std::string& trailingIcon = "",
                                 bool toggleOn = false) {
      LayoutItem b{};
      b.rect = {kCardX, kDeskCardY + kDeskRowH * static_cast<float>(row), kCardW, kDeskRowH};
      b.cornerRadius = 0.0f;
      b.useSquircle = false;
      b.kind = domain::ControlKind::Button;
      b.style = style;
      b.actionId = id;
      b.centered = false;
      b.label = label;
      b.secondaryLabel = secondary;
      b.iconSize = 20.0f;
      b.iconPlacement = IconPlacement::Leading;
      b.trailingIconName = trailingIcon;
      b.toggleOn = toggleOn;
      b.fontSize = 17.0f;
      b.bold = false;
      b.bg = theme::kTransparent;
      b.fg = theme::kLabelPrimary;
      b.enabled = bgEnabled;
      applyInteractionState(b, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(b);
    };

    auto pushDeskStepper = [&](int row,
                               const std::string& label,
                               const std::string& valueText,
                               domain::ActionId downId,
                               bool canDown,
                               domain::ActionId upId,
                               bool canUp) {
      const float rowY = kDeskCardY + kDeskRowH * static_cast<float>(row);
      pushDeskRowLabel(row, label, "", 452.0f);
      pushSegmentTrack(476.0f, rowY + 5.0f, 204.0f, 34.0f);

      LayoutItem downBtn{};
      downBtn.rect = {479.0f, rowY + 8.0f, 40.0f, 28.0f};
      downBtn.cornerRadius = 14.0f;
      downBtn.useSquircle = false;
      downBtn.kind = domain::ControlKind::Button;
      downBtn.style = ItemStyle::Glass;
      downBtn.actionId = downId;
      downBtn.iconName = "chevron-left";
      downBtn.iconPlacement = IconPlacement::IconOnly;
      downBtn.iconSize = 18.0f;
      downBtn.bg = theme::kFillControl;
      downBtn.fg = canDown ? theme::kLabelPrimary : theme::kLabelDisabled;
      downBtn.enabled = bgEnabled && canDown;
      applyInteractionState(downBtn, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(downBtn);

      LayoutItem valLbl{};
      valLbl.rect = {519.0f, rowY + 5.0f, 118.0f, 34.0f};
      valLbl.cornerRadius = 0.0f;
      valLbl.useSquircle = false;
      valLbl.kind = domain::ControlKind::None;
      valLbl.style = ItemStyle::TextLabel;
      valLbl.centered = true;
      valLbl.iconPlacement = IconPlacement::LeadingCentered;
      valLbl.fontSize = 16.0f;
      valLbl.bold = true;
      valLbl.fg = theme::kLabelPrimary;
      valLbl.bg = theme::kTransparent;
      valLbl.label = valueText;
      valLbl.enabled = false;
      out.items.push_back(valLbl);

      LayoutItem upBtn{};
      upBtn.rect = {637.0f, rowY + 8.0f, 40.0f, 28.0f};
      upBtn.cornerRadius = 14.0f;
      upBtn.useSquircle = false;
      upBtn.kind = domain::ControlKind::Button;
      upBtn.style = ItemStyle::Glass;
      upBtn.actionId = upId;
      upBtn.iconName = "chevron-right";
      upBtn.iconPlacement = IconPlacement::IconOnly;
      upBtn.iconSize = 18.0f;
      upBtn.bg = theme::kFillControl;
      upBtn.fg = canUp ? theme::kLabelPrimary : theme::kLabelDisabled;
      upBtn.enabled = bgEnabled && canUp;
      applyInteractionState(upBtn, vm.hoveredAction, vm.pressedAction);
      out.items.push_back(upBtn);
    };

    // Row 0: Monitor
    pushDeskRowButton(0, ItemStyle::Plain, domain::ActionId::DesktopSwitchMonitor,
                      tr(loc, StrId::SettingsMonitor), vm.monitorLabel, "chevrons-up-down");

    // Row 1: Input Mode + 2-segment control
    pushDeskRowLabel(1, tr(loc, StrId::SettingsInputMode), "", 452.0f);
    pushSegmentTrack(476.0f, 171.0f, 204.0f, 34.0f);
    pushSegmentBtn(479.0f, 174.0f, 99.0f, 28.0f, domain::ActionId::SettingsInputTouch,
                   tr(loc, StrId::DesktopTouch), vm.inputMode == domain::InputMode::Touch);
    out.items.back().fontSize = 15.0f;
    pushSegmentBtn(578.0f, 174.0f, 99.0f, 28.0f, domain::ActionId::SettingsInputMouse,
                   tr(loc, StrId::DesktopMouse), vm.inputMode == domain::InputMode::Mouse);
    out.items.back().fontSize = 15.0f;

    // Row 2: Target FPS stepper
    pushDeskStepper(
        2,
        tr(loc, StrId::SettingsTargetFps),
        std::to_string(vm.desktopTargetFps) + " FPS",
        domain::ActionId::SettingsDesktopFpsDown,
        vm.desktopTargetFps > app::kAllowedDesktopFps.front(),
        domain::ActionId::SettingsDesktopFpsUp,
        vm.desktopTargetFps < app::kAllowedDesktopFps.back());

    // Row 3: Resolution Cap stepper
    pushDeskStepper(
        3,
        tr(loc, StrId::SettingsResolutionCap),
        formatResolutionLabel(loc, vm.desktopMaxLongEdgePx),
        domain::ActionId::SettingsDesktopResDown,
        vm.desktopMaxLongEdgePx > app::kAllowedDesktopLongEdges.front(),
        domain::ActionId::SettingsDesktopResUp,
        vm.desktopMaxLongEdgePx < app::kAllowedDesktopLongEdges.back());

    // Row 4: Interactive Preview toggle
    pushDeskRowButton(4, ItemStyle::Toggle, domain::ActionId::SettingsTogglePreviewInput,
                      tr(loc, StrId::SettingsInteractivePreview), "", "", vm.allowPreviewInput);

    // Row 5: Reset Desktop Position
    pushDeskRowButton(5, ItemStyle::Plain, domain::ActionId::SettingsResetDesktopPose,
                      tr(loc, StrId::SettingsResetDesktopPos), "", "chevron-right");
  } else if (vm.tab == app::SettingsTab::Keyboard) {
    pushGroupCard(3);
    // Row 0: Pinyin Input toggle
    pushRowButton(0, ItemStyle::Toggle, domain::ActionId::SettingsToggleLang,
                  tr(loc, StrId::SettingsPinyinInput),
                  vm.chineseMode ? tr(loc, StrId::SettingsLangCn) : tr(loc, StrId::SettingsLangEn),
                  "", "", vm.chineseMode);

    // Row 1: Personal Word Learning toggle
    pushRowButton(1, ItemStyle::Toggle, domain::ActionId::SettingsToggleLearn,
                  tr(loc, StrId::SettingsPersonalLearning), "", "", "", vm.learnPersonalWords);

    // Row 2: Clear Learning Data destructive row
    pushRowButton(2, ItemStyle::Destructive, domain::ActionId::SettingsClearLearnData,
                  tr(loc, StrId::SettingsClearLearnData), "", "", "chevron-right");
  } else {
    pushGroupCard(3);
    // Row 0 (y=128..180): Language 3-segment switcher
    pushRowLabel(0, tr(loc, StrId::SettingsLanguage), "", 300.0f);
    pushSegmentTrack(336.0f, 134.0f, 344.0f, 40.0f);
    pushSegmentBtn(339.0f, 137.0f, 112.0f, 34.0f, domain::ActionId::SettingsLocaleZhCn,
                   "简体中文", loc == UiLocale::ZhCn);
    out.items.back().fontSize = 15.0f;
    pushSegmentBtn(452.0f, 137.0f, 112.0f, 34.0f, domain::ActionId::SettingsLocaleZhTw,
                   "繁體中文", loc == UiLocale::ZhTw);
    out.items.back().fontSize = 15.0f;
    pushSegmentBtn(565.0f, 137.0f, 112.0f, 34.0f, domain::ActionId::SettingsLocaleEnUs,
                   "English", loc == UiLocale::EnUs);
    out.items.back().fontSize = 15.0f;

    // Row 1 (y=180..232): Launch with SteamVR + status + capsule button
    pushRowLabel(1, tr(loc, StrId::SettingsLaunchWithSteamVr),
                 translateRegStatus(loc, vm.registrationStatusText), 488.0f);
    const std::string regBtnLabel = vm.registrationPathMismatch
                                        ? tr(loc, StrId::SettingsRepairReg)
                                        : (!vm.autoLaunchAvailable
                                               ? tr(loc, StrId::SettingsRegisterAndOn)
                                               : (vm.autoLaunchActual ? tr(loc, StrId::SettingsDisable)
                                                                      : tr(loc, StrId::SettingsEnable)));
    const ItemStyle regStyle =
        (vm.autoLaunchActual && !vm.registrationPathMismatch) ? ItemStyle::Filled : ItemStyle::Glass;
    pushCapsule(518.0f, 188.0f, 162.0f, 36.0f, regStyle,
                domain::ActionId::SettingsToggleAutoLaunch, regBtnLabel, 15.0f);

    // Row 2 (y=232..284): Quit WristDesk
    pushRowButton(2, ItemStyle::Destructive, domain::ActionId::SettingsQuit,
                  tr(loc, StrId::SettingsQuitApp), "", "power", "chevron-right");
  }

  // Alert Modal Overlay (§6.11) when confirming clear learn data
  if (vm.confirmClearLearnOpen) {
    LayoutItem backdrop{};
    backdrop.rect = {0.0f, 0.0f, 720.0f, 460.0f};
    backdrop.cornerRadius = 40.0f;
    backdrop.useSquircle = false;
    backdrop.kind = domain::ControlKind::None;
    backdrop.style = ItemStyle::AlertBackdrop;
    backdrop.bg = theme::kGlassDim;
    backdrop.enabled = false;
    out.items.push_back(backdrop);

    LayoutItem card{};
    card.rect = {140.0f, 118.0f, 440.0f, 224.0f};
    card.cornerRadius = 28.0f;
    card.useSquircle = true;
    card.kind = domain::ControlKind::None;
    card.style = ItemStyle::AlertCard;
    card.bg = theme::kGlassOverlay;
    card.enabled = false;
    out.items.push_back(card);

    LayoutItem title{};
    title.rect = {164.0f, 140.0f, 392.0f, 38.0f};
    title.cornerRadius = 0.0f;
    title.useSquircle = false;
    title.kind = domain::ControlKind::None;
    title.style = ItemStyle::TextLabel;
    title.centered = true;
    title.fontSize = 26.0f;
    title.bold = true;
    title.fg = theme::kLabelPrimary;
    title.bg = theme::kTransparent;
    title.label = tr(loc, StrId::ConfirmClearTitle);
    title.enabled = false;
    out.items.push_back(title);

    LayoutItem body{};
    body.rect = {164.0f, 186.0f, 392.0f, 64.0f};
    body.cornerRadius = 0.0f;
    body.useSquircle = false;
    body.kind = domain::ControlKind::None;
    body.style = ItemStyle::TextLabel;
    body.centered = true;
    body.fontSize = 17.0f;
    body.bold = false;
    body.fg = theme::kLabelSecondary;
    body.bg = theme::kTransparent;
    body.label = tr(loc, StrId::ConfirmClearBody);
    body.enabled = false;
    out.items.push_back(body);

    LayoutItem cancelBtn{};
    cancelBtn.rect = {164.0f, 276.0f, 188.0f, 44.0f};
    cancelBtn.cornerRadius = 22.0f;
    cancelBtn.useSquircle = false;
    cancelBtn.kind = domain::ControlKind::Button;
    cancelBtn.style = ItemStyle::Glass;
    cancelBtn.actionId = domain::ActionId::ConfirmCancel;
    cancelBtn.label = tr(loc, StrId::ConfirmClearCancel);
    cancelBtn.fontSize = 18.0f;
    cancelBtn.bold = false;
    cancelBtn.bg = theme::kFillControl;
    cancelBtn.fg = theme::kLabelPrimary;
    cancelBtn.enabled = true;
    applyInteractionState(cancelBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(cancelBtn);

    LayoutItem confirmBtn{};
    confirmBtn.rect = {368.0f, 276.0f, 188.0f, 44.0f};
    confirmBtn.cornerRadius = 22.0f;
    confirmBtn.useSquircle = false;
    confirmBtn.kind = domain::ControlKind::Button;
    confirmBtn.style = ItemStyle::DestructiveFilled;
    confirmBtn.actionId = domain::ActionId::SettingsClearLearnData;
    confirmBtn.label = tr(loc, StrId::ConfirmClearOk);
    confirmBtn.fontSize = 18.0f;
    confirmBtn.bold = true;
    confirmBtn.bg = theme::kRed;
    confirmBtn.fg = theme::kLabelPrimary;
    confirmBtn.enabled = true;
    applyInteractionState(confirmBtn, vm.hoveredAction, vm.pressedAction);
    out.items.push_back(confirmBtn);
  }

  // Error takes priority over weak status info; avoid conflicting "无按键保持 + 释放按键失败" (fixes Q01!).
  if (!vm.lastErrorId.empty()) {
    out.statusText = translateStatusHint(vm.lastErrorId, loc);
    out.statusIsError = true;
  } else {
    const std::string handStatus =
        (vm.leftHandBound && vm.rightHandBound) ? tr(loc, StrId::FooterBothHands)
        : (vm.leftHandBound ? tr(loc, StrId::FooterLeftHand)
           : (vm.rightHandBound ? tr(loc, StrId::FooterRightHand)
              : (vm.actionsBound ? tr(loc, StrId::FooterControllersReady)
                                 : tr(loc, StrId::FooterBindingsIncomplete))));
    out.statusText = handStatus + "  ·  " +
                     (vm.ledgerEmpty ? tr(loc, StrId::FooterIdle) : tr(loc, StrId::FooterKeysHeld)) +
                     "  ·  v" + vm.versionText;
    out.statusIsError = false;
  }
  return out;
}

PanelLayout LayoutEngine::buildVoiceIslandLayout(
    const app::VoiceIslandViewModel& vm, domain::LayoutRevision rev) const {
  const UiLocale loc = parseUiLocale(vm.locale);
  const std::size_t shownDevices = std::min<std::size_t>(6u, vm.devices.size());
  const float totalH = vm.micPickerOpen
                           ? (126.0f + static_cast<float>(std::max<std::size_t>(1u, shownDevices)) * 46.0f + 12.0f)
                           : kVoiceIslandCompactHeight;

  PanelLayout out{};
  out.panel = domain::PanelKind::VoiceIsland;
  out.revision = rev;
  out.logicalSize = {kVoiceIslandLogicalWidth, totalH};
  out.cornerRadius = vm.micPickerOpen ? 28.0f : 38.0f;
  out.isDynamicIsland = true;
  out.voiceWaveBars = vm.waveBars;
  out.voiceWaveActive = (vm.state == app::VoiceUiState::Listening ||
                         vm.state == app::VoiceUiState::Recognizing);
  out.voiceSpeechDetected = vm.speechDetected && out.voiceWaveActive;
  out.voicePaused = (vm.state == app::VoiceUiState::Paused);
  out.voiceWaveRect = {14.0f, 12.0f, 46.0f, 46.0f};
  out.voiceSublineRect = {22.0f, 61.0f, 536.0f, 20.0f};

  // Left circular waveform / listen toggle button
  LayoutItem listenBtn{};
  listenBtn.rect = out.voiceWaveRect;
  listenBtn.cornerRadius = 23.0f;
  listenBtn.useSquircle = false;
  listenBtn.kind = domain::ControlKind::Button;
  listenBtn.style = ItemStyle::Glass;
  listenBtn.actionId = domain::ActionId::VoiceToggleListen;
  listenBtn.iconPlacement = IconPlacement::IconOnly;
  listenBtn.iconSize = 20.0f;
  if (out.voicePaused) {
    listenBtn.iconName = "mic-off";
    listenBtn.bg = Color::rgba(0xFF, 0xFF, 0xFF, 0x16);
    listenBtn.fg = theme::kLabelSecondaryBright;
  } else if (out.voiceWaveActive) {
    // Renderer draws the crisp 7-bar reactive waveform inside voiceWaveRect.
    listenBtn.iconName = "";
    listenBtn.bg = out.voiceSpeechDetected
                       ? Color::rgba(0x30, 0xD1, 0x58, 0x26)
                       : Color::rgba(0x0A, 0x84, 0xFF, 0x24);
    listenBtn.fg = out.voiceSpeechDetected ? theme::kGreen : theme::kAccent;
  } else {
    listenBtn.iconName = "mic";
    listenBtn.bg = theme::kFillControl;
    listenBtn.fg = (vm.state == app::VoiceUiState::Error) ? theme::kOrange : theme::kLabelPrimary;
  }
  listenBtn.enabled = (vm.state != app::VoiceUiState::DownloadingModel &&
                       vm.state != app::VoiceUiState::ExtractingModel &&
                       vm.state != app::VoiceUiState::ModelMissing);
  applyInteractionState(listenBtn, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(listenBtn);

  // Center pill: Download button when model missing, otherwise Mic selector dropdown
  LayoutItem center{};
  center.rect = {70.0f, 12.0f, 336.0f, 46.0f};
  center.cornerRadius = 23.0f;
  center.useSquircle = false;
  center.kind = domain::ControlKind::Button;
  if (vm.state == app::VoiceUiState::ModelMissing) {
    center.style = ItemStyle::Filled;
    center.actionId = domain::ActionId::VoiceDownloadModel;
    center.iconName = "mic";
    center.iconSize = 18.0f;
    center.iconPlacement = IconPlacement::LeadingCentered;
    center.label = tr(loc, StrId::VoiceModelMissing);
    center.fontSize = 17.0f;
    center.bold = true;
    center.bg = theme::kAccent;
    center.fg = theme::kLabelPrimary;
  } else {
    center.style = ItemStyle::Glass;
    center.actionId = domain::ActionId::VoiceToggleMicList;
    center.iconName = "mic";
    center.iconSize = 18.0f;
    center.trailingIconName = "chevrons-up-down";
    center.iconPlacement = IconPlacement::Leading;
    center.centered = false;
    const std::string micRaw = vm.activeMicLabel.empty()
                                   ? std::string(tr(loc, StrId::VoiceDefaultMic))
                                   : vm.activeMicLabel;
    center.label = truncateUtf8DisplayCols(micRaw, 22u);
    center.fontSize = 16.5f;
    center.bold = false;
    center.bg = vm.micPickerOpen ? theme::kFillControlPressed : theme::kFillControl;
    center.fg = theme::kLabelPrimary;
  }
  applyInteractionState(center, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(center);

  // Right-1 Backspace pill
  LayoutItem bs{};
  bs.rect = {416.0f, 12.0f, 98.0f, 46.0f};
  bs.cornerRadius = 23.0f;
  bs.useSquircle = false;
  bs.kind = domain::ControlKind::Button;
  bs.style = ItemStyle::Glass;
  bs.actionId = domain::ActionId::VoiceBackspace;
  bs.iconName = "delete";
  bs.iconSize = 19.0f;
  bs.iconPlacement = IconPlacement::LeadingCentered;
  bs.label = tr(loc, StrId::VoiceBackspace);
  bs.fontSize = 16.0f;
  bs.bold = false;
  bs.bg = theme::kFillControl;
  bs.fg = theme::kLabelPrimary;
  applyInteractionState(bs, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(bs);

  // Right-2 Close circle
  LayoutItem close{};
  close.rect = {522.0f, 12.0f, 44.0f, 44.0f};
  close.cornerRadius = 22.0f;
  close.useSquircle = false;
  close.kind = domain::ControlKind::Button;
  close.style = ItemStyle::Plain;
  close.actionId = domain::ActionId::VoiceClose;
  close.iconName = "x";
  close.iconPlacement = IconPlacement::IconOnly;
  close.iconSize = 20.0f;
  close.fg = theme::kLabelSecondaryBright;
  applyInteractionState(close, vm.hoveredAction, vm.pressedAction);
  out.items.push_back(close);

  // Bottom micro status / preview / download progress row
  if (vm.state == app::VoiceUiState::DownloadingModel) {
    const float pct = std::clamp(vm.downloadProgress, 0.0f, 1.0f);
    const int pctInt = static_cast<int>(std::lround(pct * 100.0f));
    out.voiceProgressBarValue = pct;
    out.voiceProgressRect = {70.0f, 67.0f, 336.0f, 6.0f};
    out.voiceSublineUtf8 = std::string(tr(loc, StrId::VoiceDownloading)) + " " + std::to_string(pctInt) + "%";
  } else if (vm.state == app::VoiceUiState::Error) {
    out.statusIsError = true;
    out.voiceSublineUtf8 = vm.statusHintCode.empty()
                               ? translateStatusHint("voice.model_load_failed", loc)
                               : translateStatusHint(vm.statusHintCode, loc);
  } else if (vm.state == app::VoiceUiState::ModelMissing) {
    out.voiceSublineUtf8 = tr(loc, StrId::VoiceModelMissingHint);
  } else if (vm.state == app::VoiceUiState::ExtractingModel) {
    out.voiceSublineUtf8 = tr(loc, StrId::VoiceExtracting);
  } else if (vm.state == app::VoiceUiState::LoadingModel) {
    out.voiceSublineUtf8 = tr(loc, StrId::VoiceLoadingModel);
  } else if (vm.state == app::VoiceUiState::Recognizing) {
    out.voiceSublineUtf8 = vm.livePreviewUtf8.empty()
                               ? std::string(tr(loc, StrId::VoiceRecognizing))
                               : truncateUtf8DisplayCols(vm.livePreviewUtf8, 36u);
  } else if (vm.state == app::VoiceUiState::Paused) {
    out.voiceSublineUtf8 = tr(loc, StrId::VoicePaused);
  } else if (!vm.statusHintCode.empty()) {
    out.statusIsError = true;
    out.voiceSublineUtf8 = translateStatusHint(vm.statusHintCode, loc);
  } else if (!vm.livePreviewUtf8.empty()) {
    out.voiceSublineUtf8 = truncateUtf8DisplayCols(vm.livePreviewUtf8, 36u);
  } else {
    out.voiceSublineUtf8 = tr(loc, StrId::VoiceListening);
  }

  // Expandable mic picker list
  if (vm.micPickerOpen) {
    LayoutItem sep{};
    sep.rect = {20.0f, 88.0f, 540.0f, 1.0f};
    sep.cornerRadius = 0.0f;
    sep.useSquircle = false;
    sep.kind = domain::ControlKind::None;
    sep.style = ItemStyle::Separator;
    sep.bg = theme::kSeparator;
    sep.enabled = false;
    out.items.push_back(sep);

    LayoutItem header{};
    header.rect = {20.0f, 94.0f, 540.0f, 24.0f};
    header.cornerRadius = 0.0f;
    header.useSquircle = false;
    header.kind = domain::ControlKind::None;
    header.style = ItemStyle::TextLabel;
    header.centered = false;
    header.label = tr(loc, StrId::VoiceSelectMicHeader);
    header.fontSize = 13.5f;
    header.bold = false;
    header.fg = theme::kLabelSecondary;
    header.bg = theme::kTransparent;
    header.enabled = false;
    out.items.push_back(header);

    if (shownDevices == 0) {
      LayoutItem emptyRow{};
      emptyRow.rect = {16.0f, 122.0f, 548.0f, 40.0f};
      emptyRow.cornerRadius = 14.0f;
      emptyRow.useSquircle = true;
      emptyRow.kind = domain::ControlKind::None;
      emptyRow.style = ItemStyle::TextLabel;
      emptyRow.centered = true;
      emptyRow.label = tr(loc, StrId::VoiceNoMic);
      emptyRow.fontSize = 15.5f;
      emptyRow.fg = theme::kLabelTertiary;
      emptyRow.bg = theme::kTransparent;
      emptyRow.enabled = false;
      out.items.push_back(emptyRow);
    } else {
      for (std::size_t i = 0; i < shownDevices; ++i) {
        const auto& dev = vm.devices[i];
        LayoutItem row{};
        row.rect = {16.0f, 122.0f + static_cast<float>(i) * 46.0f, 548.0f, 40.0f};
        row.cornerRadius = 14.0f;
        row.useSquircle = true;
        row.kind = domain::ControlKind::Button;
        row.style = ItemStyle::VoiceIslandMicRow;
        row.actionId = static_cast<domain::ActionId>(
            static_cast<std::uint32_t>(domain::ActionId::VoiceSelectMic0) + static_cast<std::uint32_t>(i));
        row.param = static_cast<std::uint32_t>(i);
        row.centered = false;
        row.selected = dev.selected;
        row.hasStatusDot = dev.selected;
        row.statusDotColor = theme::kGreen;
        row.trailingIconName = dev.selected ? "check" : "";
        row.iconPlacement = IconPlacement::Leading;
        const std::string devLabel = dev.labelUtf8.empty()
                                         ? std::string(tr(loc, StrId::VoiceDefaultMic))
                                         : dev.labelUtf8;
        row.label = truncateUtf8DisplayCols(devLabel, 38u);
        if (dev.isDefault && devLabel != tr(loc, StrId::VoiceDefaultMic)) {
          row.secondaryLabel = tr(loc, StrId::VoiceDefaultMic);
        }
        row.fontSize = 16.0f;
        row.bold = dev.selected;
        row.fg = theme::kLabelPrimary;
        row.enabled = true;
        applyInteractionState(row, vm.hoveredAction, vm.pressedAction);
        out.items.push_back(row);
      }
    }
  }

  return out;
}

std::optional<domain::Hit> hitTestLayout(
    const PanelLayout& layout,
    const domain::Vec2& panelUv,
    float distance) {
  if (panelUv.x < 0.0f || panelUv.x > 1.0f || panelUv.y < 0.0f || panelUv.y > 1.0f) {
    return std::nullopt;
  }

  const float lx = panelUv.x * layout.logicalSize.x;
  const float ly = panelUv.y * layout.logicalSize.y;

  const domain::RectF panelBounds{0.0f, 0.0f, layout.logicalSize.x, layout.logicalSize.y};
  if (!insideRoundedRect(panelBounds, layout.cornerRadius, lx, ly)) {
    return std::nullopt;
  }

  auto makeHit = [&](const LayoutItem& it) {
    domain::Hit h{};
    h.outcome = domain::HitOutcome::Actionable;
    h.panel = layout.panel;
    h.controlKind = it.kind;
    h.actionId = it.actionId;
    h.controlParam = it.param;
    h.distance = distance;
    h.panelUv = panelUv;
    h.logicalPos = {lx, ly};
    h.layoutRevision = layout.revision;
    return h;
  };

  for (const auto& it : layout.items) {
    if ((it.kind == domain::ControlKind::Button ||
         it.kind == domain::ControlKind::KeyButton ||
         it.kind == domain::ControlKind::CandidateItem) &&
        insideRoundedRect(it.rect, it.cornerRadius, lx, ly)) {
      if (it.enabled) {
        return makeHit(it);
      }
      // Visible disabled buttons (including icon-only buttons) block clicks and don't fall through to drag.
      if (!it.label.empty() || !it.iconName.empty()) {
        domain::Hit occ{};
        occ.outcome = domain::HitOutcome::Occluded;
        occ.panel = layout.panel;
        occ.controlKind = domain::ControlKind::None;
        occ.actionId = domain::ActionId::None;
        occ.distance = distance;
        occ.panelUv = panelUv;
        occ.logicalPos = {lx, ly};
        occ.layoutRevision = layout.revision;
        return occ;
      }
    }
  }
  for (const auto& it : layout.items) {
    if (it.kind == domain::ControlKind::GrabHandle &&
        insideRoundedRect(it.rect, it.cornerRadius, lx, ly)) {
      return makeHit(it);
    }
  }
  for (const auto& it : layout.items) {
    if (it.kind == domain::ControlKind::DesktopContent &&
        it.enabled && it.rect.contains(lx, ly)) {
      return makeHit(it);
    }
  }

  // Anywhere else inside the panel's rounded bounds acts as a grab region so users can drag
  // windows freely without hunting for the narrow top handle, while STILL occluding panels behind (Z03!).
  domain::Hit grab{};
  grab.outcome = domain::HitOutcome::Actionable;
  grab.panel = layout.panel;
  grab.controlKind = domain::ControlKind::GrabHandle;
  grab.actionId = domain::ActionId::None;
  grab.controlParam = 0;
  grab.distance = distance;
  grab.panelUv = panelUv;
  grab.logicalPos = {lx, ly};
  grab.layoutRevision = layout.revision;
  return grab;
}

std::optional<domain::Hit> hitTestPanels(
    const std::vector<PanelHitCandidate>& panels,
    const domain::Ray& ray,
    float maxRayDistance) {
  std::optional<domain::Hit> best;
  std::uint32_t bestPriority = 0;

  for (const auto& c : panels) {
    if (!c.layout) continue;
    const auto plane = domain::intersectRayPanel(
        c.worldFromPanel, c.widthMeters, c.heightMeters, ray, false, maxRayDistance);
    if (!plane) continue;

    // Both Actionable AND Occluded hits participate in front-most occlusion (fixes Z03!).
    const auto hit = hitTestLayout(*c.layout, plane->uv, plane->distance);
    if (!hit) continue;

    if (!best) {
      best = hit;
      bestPriority = c.zPriority;
    } else {
      const float diff = hit->distance - best->distance;
      if (diff < -0.005f || (std::fabs(diff) <= 0.005f && c.zPriority > bestPriority)) {
        best = hit;
        bestPriority = c.zPriority;
      }
    }
  }
  return best;
}

}  // namespace wd::ui
