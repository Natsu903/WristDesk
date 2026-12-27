#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifdef near
#undef near
#endif

#include "application/metrics.hpp"
#include "application/settings_model.hpp"
#include "domain/anchor.hpp"
#include "domain/desktop_mapping.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"
#include "domain/osc_codec.hpp"
#include "domain/pose_math.hpp"
#include "platform/openvr/openvr_backend.hpp"
#include "platform/osc/vrc_osc_client.hpp"
#include "platform/storage/json_store.hpp"
#include "platform/win32/win32_utils.hpp"
#include "ui/animator.hpp"
#include "ui/i18n.hpp"
#include "ui/icon_paths.hpp"
#include "ui/layout.hpp"

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const char* name, int line) {
  if (cond) {
    ++g_passed;
  } else {
    ++g_failed;
    std::cerr << "FAIL [line " << line << "]: " << name << "\n";
  }
}

std::filesystem::path makeUniqueTempDir(const char* prefix) {
  static std::atomic<std::uint64_t> s_seq{1};
  const auto pid = static_cast<std::uint64_t>(GetCurrentProcessId());
  const auto ts = static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
  const auto seq = s_seq.fetch_add(1, std::memory_order_relaxed);
  const auto dir = std::filesystem::temp_directory_path() /
                   (std::string(prefix) + "_" + std::to_string(pid) + "_" +
                    std::to_string(ts) + "_" + std::to_string(seq));
  std::filesystem::create_directories(dir);
  return dir;
}

#define CHECK(cond) check((cond), #cond, __LINE__)

bool near(float a, float b, float eps = 1e-4f) {
  return std::fabs(a - b) <= eps;
}

void testPoseMathAndRayPlane() {
  using namespace wd::domain;
  // Base case from spec 8.2: eye at origin, panel at (0,0,-1) facing eye, ray -Z -> UV (0.5, 0.5) at 1m.
  Pose panel{{0.0f, 0.0f, -1.0f}, Quat::identity()};
  Ray ray{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}};
  auto hit = intersectRayPanel(panel, 1.0f, 0.5f, ray);
  CHECK(hit.has_value());
  CHECK(near(hit->distance, 1.0f, 1e-5f));
  CHECK(near(hit->uv.x, 0.5f, 1e-5f));
  CHECK(near(hit->uv.y, 0.5f, 1e-5f));

  // Corner check: top-left (+Y, -X) -> UV (0, 0)
  Ray tlRay{{0.0f, 0.0f, 0.0f}, {-0.5f, 0.25f, -1.0f}};
  auto tlHit = intersectRayPanel(panel, 1.0f, 0.5f, tlRay);
  CHECK(tlHit.has_value());
  CHECK(near(tlHit->uv.x, 0.0f, 1e-5f));
  CHECK(near(tlHit->uv.y, 0.0f, 1e-5f));

  // Back-face rejection
  Pose flipped{{0.0f, 0.0f, -1.0f}, fromAxisAngle({0.0f, 1.0f, 0.0f}, 3.14159265f)};
  CHECK(!intersectRayPanel(flipped, 1.0f, 0.5f, ray).has_value());

  // Parallel ray rejection
  Ray par{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}};
  CHECK(!intersectRayPanel(panel, 1.0f, 0.5f, par).has_value());

  // Out-of-range rejection (> 5m)
  Pose farPanel{{0.0f, 0.0f, -6.0f}, Quat::identity()};
  CHECK(!intersectRayPanel(farPanel, 2.0f, 2.0f, ray).has_value());

  // NaN rejection
  Pose nanPose{{std::nanf(""), 0.0f, -1.0f}, Quat::identity()};
  CHECK(!intersectRayPanel(nanPose, 1.0f, 0.5f, ray).has_value());

  // Matrix34 round-trip
  Pose p{{0.35f, -0.12f, -1.25f}, normalize(mul(fromAxisAngle({0, 1, 0}, 0.4f), fromAxisAngle({1, 0, 0}, -0.2f))).value()};
  auto mat = poseToMatrix34(p);
  auto rt = matrix34ToPose(mat);
  CHECK(rt.has_value());
  CHECK(length(rt->position - p.position) < 1e-5f);

  // Mirror / negative determinant matrix rejected
  Matrix34 mirrored = mat;
  mirrored.m[0][0] = -mirrored.m[0][0];
  mirrored.m[1][0] = -mirrored.m[1][0];
  mirrored.m[2][0] = -mirrored.m[2][0];
  CHECK(!matrix34ToPose(mirrored).has_value());
}

void testGrabAndHysteresis() {
  using namespace wd::domain;
  GrabManipulator gm;
  Pose handStart{{0.2f, 0.0f, -0.4f}, Quat::identity()};
  Pose panelStart{{0.0f, 0.0f, -1.0f}, Quat::identity()};
  gm.begin(Hand::Right, handStart, panelStart, 1.0f, 0.5f, {0.2f, 0.3f});

  // Zero motion round-trip error <= 0.1 mm
  PanelSizeLimits lim{};
  auto u0 = gm.update(handStart, {0, 0}, 0.016f, {0, 0, 0}, lim, 1.0f);
  CHECK(u0.has_value());
  CHECK(length(u0->worldFromPanel.position - panelStart.position) < 1e-4f);

  // Fixed grab-point scaling: world grab point must stay pinned while scaling!
  const Vec3 localGrabOld{(0.2f - 0.5f) * 1.0f, (0.5f - 0.3f) * 0.5f, 0.0f};
  const Vec3 worldGrabBefore = transformPoint(panelStart, localGrabOld);
  auto u1 = gm.update(handStart, {1.0f, 0.0f}, 0.1f, {0, 0, 0}, lim, 1.0f);
  CHECK(u1.has_value());
  CHECK(u1->widthMeters > 1.0f);
  const float newH = u1->widthMeters * 0.5f;
  const Vec3 localGrabNew{(0.2f - 0.5f) * u1->widthMeters, (0.5f - 0.3f) * newH, 0.0f};
  const Vec3 worldGrabAfter = transformPoint(u1->worldFromPanel, localGrabNew);
  CHECK(length(worldGrabAfter - worldGrabBefore) < 1e-4f);

  // Cancel restores original pose and width
  auto canceled = gm.cancel();
  CHECK(canceled.has_value());
  CHECK(length(canceled->worldFromPanel.position - panelStart.position) < 1e-5f);
  CHECK(near(canceled->widthMeters, 1.0f));

  // WristFacingGate hysteresis (0.70/120ms show, 0.45/250ms hide)
  WristFacingGate gate;
  Pose hmd{{0, 0, 0}, Quat::identity()};
  Pose watchFacing{{0, 0, -0.4f}, Quat::identity()};
  CHECK(!gate.update(watchFacing, hmd, fromMilliseconds(0), false));
  CHECK(!gate.update(watchFacing, hmd, fromMilliseconds(100), false));
  CHECK(gate.update(watchFacing, hmd, fromMilliseconds(130), false));

  Pose watchAway{{0, 0, -0.4f}, fromAxisAngle({0, 1, 0}, 2.0f)};
  CHECK(gate.update(watchAway, hmd, fromMilliseconds(200), false));
  CHECK(gate.update(watchAway, hmd, fromMilliseconds(400), false));
  CHECK(!gate.update(watchAway, hmd, fromMilliseconds(460), false));

  // WristSnapGate hysteresis (8cm enter, 13cm exit)
  WristSnapGate snap(0.08f, 0.13f);
  CHECK(!snap.update({0.10f, 0, 0}, {0, 0, 0}));
  CHECK(snap.update({0.07f, 0, 0}, {0, 0, 0}));
  CHECK(snap.update({0.11f, 0, 0}, {0, 0, 0}));
  CHECK(!snap.update({0.14f, 0, 0}, {0, 0, 0}));

  // Calibration bounds validation
  CHECK(isValidCalibrationPose({{0.05f, 0.02f, 0.05f}, Quat::identity()}));
  CHECK(!isValidCalibrationPose({{1.5f, 0.0f, 0.0f}, Quat::identity()}));
  CHECK(!isValidCalibrationPose({{0.0f, 0.0f, 0.0f}, {0, 0, 0, 0}}));
}

void testDesktopMappingMultiMonitor() {
  using namespace wd::domain;
  // Exact spec 9.1 example: left secondary [-1920,0,0,1080), primary [0,0,2560,1440)
  MonitorDescriptor leftMon{};
  leftMon.boundsPx = {-1920, 0, 0, 1080};
  MonitorDescriptor primaryMon{};
  primaryMon.boundsPx = {0, 0, 2560, 1440};
  primaryMon.isPrimary = true;
  const RectI vdesk = computeVirtualDesktopRect({leftMon, primaryMon});
  CHECK(vdesk.left == -1920 && vdesk.right == 2560 && vdesk.top == 0 && vdesk.bottom == 1440);

  DesktopMapping m{};
  m.sourceEpoch = SourceEpoch{1};
  m.monitorBoundsPx = leftMon.boundsPx;
  m.virtualDesktopPx = vdesk;
  m.logicalPanelSize = {1000.0f, 600.0f};
  m.contentRectLogical = {50.0f, 60.0f, 900.0f, 500.0f};
  m.valid = true;

  // Top-left of content rect -> (-1920, 0)
  auto tl = mapPanelUvToDesktop(m, {50.0f / 1000.0f, 60.0f / 600.0f}, false);
  CHECK(tl.has_value());
  CHECK(tl->screenX == -1920 && tl->screenY == 0);
  CHECK(tl->mouseAbsX == 0 && tl->mouseAbsY == 0);

  // Bottom-right of content rect -> (-1, 1079), MUST NOT spill onto primary (0, 1079)
  auto br = mapPanelUvToDesktop(m, {950.0f / 1000.0f, 560.0f / 600.0f}, false);
  CHECK(br.has_value());
  CHECK(br->screenX == -1 && br->screenY == 1079);

  // Outside content rect (toolbar region) rejected when clamp=false
  CHECK(!mapPanelUvToDesktop(m, {0.5f, 0.02f}, false).has_value());
  // Clamped when clamp=true (active drag)
  auto clamped = mapPanelUvToDesktop(m, {0.5f, 0.02f}, true);
  CHECK(clamped.has_value() && clamped->clamped && clamped->screenY == 0);
}

void testPointerRouterInvariants() {
  using namespace wd::domain;
  PointerRouter router;
  PointerRouter::Context ctx{};
  ctx.desktopFrameReady = true;
  ctx.currentSourceEpoch = SourceEpoch{1};
  ctx.watchHand = Hand::Left;

  Hit watchHit{};
  watchHit.panel = PanelKind::Watch;
  watchHit.controlKind = ControlKind::Button;
  watchHit.actionId = ActionId::WatchToggleDesktop;
  watchHit.distance = 0.4f;

  // Wearing hand (left) must NOT activate its own watch
  HandActionState left{};
  left.hand = Hand::Left; left.connected = true; left.poseValid = true;
  left.selectDown = true; left.selectJustPressed = true;
  HandActionState right{};
  right.hand = Hand::Right; right.connected = true; right.poseValid = true;
  auto r1 = router.step(ctx, left, right, watchHit, std::nullopt);
  CHECK(r1.commands.empty());

  // Both hands press same frame on Desktop content -> prefer non-watch hand (Right)
  Hit deskHit{};
  deskHit.outcome = HitOutcome::Actionable;
  deskHit.panel = PanelKind::Desktop;
  deskHit.controlKind = ControlKind::DesktopContent;
  deskHit.panelUv = {0.5f, 0.5f};
  deskHit.distance = 1.0f;

  right.selectDown = true; right.selectJustPressed = true;
  auto r2 = router.step(ctx, left, right, deskHit, deskHit);
  CHECK(r2.phase == PointerPhase::TouchContact);
  CHECK(r2.ownerHand == Hand::Right);
  CHECK(r2.commands.size() == 1 && r2.commands[0].kind == InputCommandKind::TouchDown);

  // Source invalidation during touch must force cancel + releaseAll
  ctx.currentSourceEpoch = SourceEpoch{2};
  right.selectJustPressed = false;
  auto r3 = router.step(ctx, left, right, deskHit, deskHit);
  CHECK(r3.phase == PointerPhase::Idle);
  CHECK(r3.commands.size() == 2 && r3.commands[0].kind == InputCommandKind::TouchCancel);

  // Held trigger after releaseAll must NOT turn into new click until released (may hover, zero commands)
  right.selectJustPressed = true;
  auto r4 = router.step(ctx, left, right, std::nullopt, deskHit);
  CHECK(r4.phase != PointerPhase::TouchContact && r4.commands.empty());

  // Once released, fresh press works again
  right.selectDown = false; right.selectJustPressed = false;
  router.step(ctx, left, right, std::nullopt, deskHit);
  right.selectDown = true; right.selectJustPressed = true;
  auto r5 = router.step(ctx, left, right, std::nullopt, deskHit);
  CHECK(r5.phase == PointerPhase::TouchContact);

  // Dashboard activation releases active input immediately
  ctx.dashboardActive = true;
  right.selectJustPressed = false;
  auto r6 = router.step(ctx, left, right, std::nullopt, deskHit);
  CHECK(r6.phase == PointerPhase::Idle);
  CHECK(!r6.commands.empty() && r6.commands.back().kind == InputCommandKind::ReleaseAll);
}

void testKeyboardAndUtf8() {
  using namespace wd::domain;
  // Valid UTF-8 CJK + non-BMP surrogate pairs (spec 19.3)
  auto ok1 = decodeUtf8ToUtf16(reinterpret_cast<const char*>(u8"你好，世界！𠮷🙂"));
  CHECK(ok1.ok());
  CHECK(encodeUtf16ToUtf8(ok1.value()) == std::string(reinterpret_cast<const char*>(u8"你好，世界！𠮷🙂")));
  // 6 BMP chars + 2 surrogate pairs (4 UTF-16 units) = 10 UTF-16 units
  CHECK(ok1.value().size() == 10);

  // Reject invalid UTF-8 sequences
  CHECK(!decodeUtf8ToUtf16("\xC0\xAF").ok());       // overlong
  CHECK(!decodeUtf8ToUtf16("\xE4\xBD").ok());       // truncated
  CHECK(!decodeUtf8ToUtf16("\xED\xA0\x80").ok());   // lone surrogate U+D800
  CHECK(!decodeUtf8ToUtf16("\xFF").ok());           // invalid lead

  // Byte offset -> UTF-16 offset
  std::string s = "你好";
  CHECK(utf8ByteOffsetToUtf16(s, 3) == 1);
  CHECK(utf8ByteOffsetToUtf16(s, 6) == 2);

  KeyboardStateMachine kb;
  FocusTicket t{FocusEpoch{1}, 100, 101, 42, 43, "notepad", false};
  kb.show(t, true);
  CHECK(kb.phase() == KeyboardPhase::Ready);

  // Typing 'n' forwards to IME
  auto outN = kb.handleKey({KeyIntentKind::Char, "n"});
  CHECK(outN.forwardToIme && outN.textCommands.empty());

  // Simulate IME snapshot with candidate "你"
  ImeResult res{};
  res.snapshot.compositionId = CompositionId{1};
  res.snapshot.editSequence = 1;
  res.snapshot.preeditUtf8 = "ni";
  res.snapshot.candidates = {{"你", ""}, {"泥", ""}};
  CHECK(!kb.onImeResult(res).has_value());
  CHECK(kb.phase() == KeyboardPhase::Composing);

  // Tab blocked while composing
  auto outTab = kb.handleKey({KeyIntentKind::Tab});
  CHECK(outTab.textCommands.empty() && kb.focusTicket().has_value());

  // Space while composing still selects first candidate, NEVER sends VK_RETURN
  auto outSpace = kb.handleKey({KeyIntentKind::Space});
  CHECK(outSpace.forwardToIme && outSpace.imeIntent.kind == KeyIntentKind::SelectCandidate &&
        outSpace.imeIntent.candidateIndex == 0u);
  CHECK(outSpace.textCommands.empty());

  // Duplicate CommitId deduplicated
  ImeResult commit{};
  commit.commitId = CommitId{5};
  commit.commitUtf8 = "你";
  commit.snapshot.compositionId = CompositionId{1};
  commit.snapshot.editSequence = 2;
  CHECK(kb.onImeResult(commit).has_value());
  CHECK(!kb.onImeResult(commit).has_value());

  // Enter while composing commits raw ASCII letters directly as UnicodeText without newline
  kb.handleKey({KeyIntentKind::Char, "e"});
  kb.handleKey({KeyIntentKind::Char, "n"});
  ImeResult res2{};
  res2.snapshot.compositionId = CompositionId{2};
  res2.snapshot.editSequence = 1;
  res2.snapshot.preeditUtf8 = "en";
  res2.snapshot.candidates = {{"嗯", ""}};
  CHECK(!kb.onImeResult(res2).has_value());
  CHECK(kb.phase() == KeyboardPhase::Composing);

  auto outEnter = kb.handleKey({KeyIntentKind::Enter});
  CHECK(!outEnter.forwardToIme && outEnter.clearImeComposition);
  CHECK(!kb.hasPendingComposition() && kb.phase() == KeyboardPhase::Ready);
  CHECK(outEnter.textCommands.size() == 1u);
  CHECK(outEnter.textCommands[0].kind == TextDispatchKind::UnicodeText);
  CHECK(outEnter.textCommands[0].textUtf8 == "en");

  // Enter when NOT composing sends VK_RETURN (0x0D) in Desktop mode and VrcChatboxSend in VRC mode
  auto outIdleEnter = kb.handleKey({KeyIntentKind::Enter});
  CHECK(!outIdleEnter.forwardToIme && outIdleEnter.textCommands.size() == 1u);
  CHECK(outIdleEnter.textCommands[0].kind == TextDispatchKind::VirtualKey);
  CHECK(outIdleEnter.textCommands[0].vkCode == 0x0Du);
  {
    KeyboardStateMachine vrcKb;
    vrcKb.setOutputTarget(KeyboardOutputTarget::VrcOsc);
    vrcKb.show(std::nullopt, true);
    auto vrcIdleEnter = vrcKb.handleKey({KeyIntentKind::Enter});
    CHECK(vrcIdleEnter.textCommands.size() == 1u);
    CHECK(vrcIdleEnter.textCommands[0].kind == TextDispatchKind::VrcChatboxSend);
  }

  // Focus change discards pending state & rejects stale commit
  FocusTicket t2{FocusEpoch{2}, 200, 201, 99, 100, "browser", false};
  kb.onFocusChanged(t2);
  CHECK(kb.phase() == KeyboardPhase::TargetChanged);
  ImeResult staleCommit{};
  staleCommit.commitId = CommitId{6};
  staleCommit.commitUtf8 = "旧词";
  CHECK(!kb.onImeResult(staleCommit).has_value());

  // Backspace repeat timing: 400ms initial, 80ms interval
  kb.beginBackspaceHold(fromMilliseconds(0));
  CHECK(!kb.tickBackspaceHold(fromMilliseconds(399)));
  CHECK(kb.tickBackspaceHold(fromMilliseconds(400)));
  CHECK(!kb.tickBackspaceHold(fromMilliseconds(470)));
  CHECK(kb.tickBackspaceHold(fromMilliseconds(480)));
}

void testLayoutAndSettingsAndMetrics() {
  using namespace wd::ui;
  using namespace wd::app;
  LayoutEngine eng;
  WatchViewModel wvm{};
  wvm.clockText = "20:16";
  auto wl = eng.buildWatchLayout(wvm, wd::domain::LayoutRevision{1});
  // Transparent outer corner rejected
  CHECK(!hitTestLayout(wl, {0.0f, 0.0f}, 0.5f).has_value());
  // Center of WatchToggleDesktop button hits
  auto bh = hitTestLayout(wl, {138.0f / 528.0f, 126.0f / 277.0f}, 0.5f);
  CHECK(bh.has_value() && bh->actionId == wd::domain::ActionId::WatchToggleDesktop);

  // Settings persistence round-trip + corrupt backup + unknown higher version read-only
  const auto tmpDir = makeUniqueTempDir("wristdesk_unit");
  const auto cfgPath = tmpDir / "settings.json";
  wd::platform::JsonSettingsStore store(cfgPath);

  Settings s = makeDefaultSettings();
  s.watch.hand = wd::domain::Hand::Right;
  s.desktop.widthMeters = 9.9f;  // Should clamp to 2.50
  CHECK(store.save(s).ok());
  auto loaded = store.load();
  CHECK(loaded.ok());
  CHECK(loaded.value().watch.hand == wd::domain::Hand::Right);
  CHECK(near(loaded.value().desktop.widthMeters, 2.50f));

  // Unknown higher schema version opens read-only and refuses overwrite
  {
    std::ofstream ofs(cfgPath, std::ios::trunc);
    ofs << R"({"schemaVersion": 99})";
  }
  auto hv = store.load();
  CHECK(hv.ok() && hv.value().readOnlyUnknownVersion);
  CHECK(!store.save(hv.value()).ok());

  // Corrupt JSON preserved as .corrupt
  {
    std::ofstream ofs(cfgPath, std::ios::trunc);
    ofs << "{bad json";
  }
  auto bad = store.load();
  CHECK(!bad.ok());
  CHECK(std::filesystem::exists(tmpDir / "settings.json.corrupt"));
  std::filesystem::remove_all(tmpDir);

  // Adaptive quality controller: 3 consecutive overload windows degrade FPS first
  AdaptiveQualityController qc;
  qc.setUserPreset(PerformancePreset::Balanced, true);
  CHECK(qc.currentLevel().fps == 45);
  CHECK(!qc.evaluate(wd::domain::fromMilliseconds(0), 2.0, 0.5, 10.0));
  CHECK(!qc.evaluate(wd::domain::fromMilliseconds(2100), 2.0, 0.5, 10.0));
  CHECK(qc.evaluate(wd::domain::fromMilliseconds(4200), 2.0, 0.5, 10.0));
  CHECK(qc.currentLevel().fps == 30);
}

void testAuditRegressions() {
  using namespace wd::domain;
  using namespace wd::ui;
  using namespace wd::app;

  // R01 / B01: UiRelease cancels if LayoutRevision changed mid-press (no cross-page click!)
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.watchHand = Hand::Left;
    Hit btnRev1{};
    btnRev1.outcome = HitOutcome::Actionable;
    btnRev1.panel = PanelKind::Settings;
    btnRev1.controlKind = ControlKind::Button;
    btnRev1.actionId = ActionId::SettingsResetDesktopPose;
    btnRev1.layoutRevision = LayoutRevision{1};
    Hit btnRev2 = btnRev1;
    btnRev2.actionId = ActionId::SettingsQuit;
    btnRev2.layoutRevision = LayoutRevision{2};

    HandActionState left{Hand::Left, true, true};
    HandActionState right{Hand::Right, true, true};
    right.selectDown = true; right.selectJustPressed = true;
    auto p1 = router.step(ctx, left, right, std::nullopt, btnRev1);
    CHECK(p1.phase == PointerPhase::PressUi);

    right.selectDown = false; right.selectJustPressed = false; right.selectJustReleased = true;
    auto p2 = router.step(ctx, left, right, std::nullopt, btnRev2);
    CHECK(p2.commands.size() == 1 && p2.commands[0].kind == InputCommandKind::UiCancel);
  }

  // R08 / B05: setFocusTicket with a DIFFERENT target while composing MUST NOT migrate pinyin!
  {
    KeyboardStateMachine kb;
    FocusTicket tA{FocusEpoch{1}, 100, 101, 42, 43, "notepadA", false};
    kb.show(tA, true);
    kb.handleKey({KeyIntentKind::Char, "n"});
    ImeResult r{};
    r.snapshot.compositionId = CompositionId{1};
    r.snapshot.editSequence = 1;
    r.snapshot.preeditUtf8 = "ni hao";
    r.snapshot.candidates = {{"你好", ""}};
    kb.onImeResult(r);
    CHECK(kb.hasPendingComposition());

    FocusTicket tB{FocusEpoch{2}, 200, 201, 91, 92, "notepadB", false};
    kb.setFocusTicket(tB);
    CHECK(kb.phase() == KeyboardPhase::TargetChanged);
    CHECK(!kb.hasPendingComposition());
    CHECK(!kb.focusTicket().has_value());
  }

  // R18 / H09: confirmModeSwitchKeepAndCommit forwards SelectCandidate to IME instead of raw text
  {
    KeyboardStateMachine kb;
    FocusTicket t{FocusEpoch{1}, 10, 11, 10, 11, "edit", false};
    kb.show(t, true);
    kb.handleKey({KeyIntentKind::Char, "n"});
    ImeResult r{};
    r.snapshot.compositionId = CompositionId{1};
    r.snapshot.editSequence = 1;
    r.snapshot.preeditUtf8 = "nihao";
    r.snapshot.candidates = {{"你好", ""}};
    kb.onImeResult(r);
    auto ask = kb.handleKey({KeyIntentKind::ToggleChinese});
    CHECK(ask.needModeSwitchConfirm);
    auto confirm = kb.confirmModeSwitchKeepAndCommit();
    CHECK(confirm.forwardToIme && confirm.imeIntent.kind == KeyIntentKind::SelectCandidate);
    CHECK(confirm.textCommands.empty());
  }

  // R13 / H02: Dashboard pixel-scale normalization hits SettingsQuit on System row 2; paused view exposes Resume/Quit
  {
    LayoutEngine eng;
    SettingsViewModel svm{};
    svm.tab = SettingsTab::System;
    auto sl = eng.buildSettingsLayout(svm, LayoutRevision{1});
    // Raw event (124, 202) on 720x460 mouse scale -> normalized (124/720, 1 - 202/460) = (124, 258) inside row 2 (y=232..284)
    Vec2 normUv{124.0f / 720.0f, 1.0f - (202.0f / 460.0f)};
    auto dh = hitTestLayout(sl, normUv, 1.0f);
    CHECK(dh.has_value() && dh->actionId == ActionId::SettingsQuit);

    bool hasAutoLaunch = false, hasQuit = false, hasPause = false;
    bool hasPresetSaver = false, hasPresetBalanced = false, hasPresetClear = false;
    for (const auto& it : sl.items) {
      if (it.actionId == ActionId::SettingsToggleAutoLaunch) hasAutoLaunch = true;
      if (it.actionId == ActionId::SettingsQuit) hasQuit = true;
      if (it.actionId == ActionId::SettingsPauseAll) hasPause = true;
      if (it.actionId == ActionId::SettingsPresetSaver) hasPresetSaver = true;
      if (it.actionId == ActionId::SettingsPresetBalanced) hasPresetBalanced = true;
      if (it.actionId == ActionId::SettingsPresetClear) hasPresetClear = true;
    }
    CHECK(hasAutoLaunch && hasQuit);
    CHECK(!hasPause && !hasPresetSaver && !hasPresetBalanced && !hasPresetClear);

    SettingsViewModel pausedVm{};
    pausedVm.suspended = true;
    auto pl = eng.buildSettingsLayout(pausedVm, LayoutRevision{2});
    bool hasResume = false, hasPausedQuit = false;
    for (const auto& it : pl.items) {
      if (it.actionId == ActionId::SettingsPauseAll) hasResume = true;
      if (it.actionId == ActionId::SettingsQuit) hasPausedQuit = true;
    }
    CHECK(hasResume && hasPausedQuit);
  }

  // R23 / M06: Portrait output constrains LONGEST edge (never 1128x1999 for maxEdge=1600!)
  {
    LayoutEngine eng;
    DesktopChromeViewModel dvm{};
    dvm.inputMode = InputMode::Mouse;
    dvm.frameReady = true;
    auto pLayout = eng.buildDesktopLayout(dvm, 1080, 1920, LayoutRevision{1});
    auto [ow, oh] = computeAspectScaledOutputSize(pLayout.logicalSize.x, pLayout.logicalSize.y, 1600);
    CHECK(ow <= 1600 && oh <= 1600);

    // Narrow 912-wide desktop toolbar: onceRightClick and GrabHandle MUST NOT overlap!
    auto nLayout = eng.buildDesktopLayout(dvm, 912, 600, LayoutRevision{2});
    RectF rcRect{}, grabRect{};
    for (const auto& it : nLayout.items) {
      if (it.actionId == ActionId::DesktopOnceRightClick) rcRect = it.rect;
      if (it.kind == ControlKind::GrabHandle) grabRect = it.rect;
    }
    CHECK(rcRect.valid() && grabRect.valid());
    CHECK(rcRect.right() <= grabRect.x);
  }

  // R23 / M01: Status hint translation returns friendly Chinese text
  CHECK(translateStatusHint("select_candidate_first") == "请先选词，再输入标点");
  CHECK(translateStatusHint("click_target_input") == "请先点电脑上的输入框");

  // R19 / H10: Disconnected hand does NOT clear waitRelease gate
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.currentSourceEpoch = SourceEpoch{1};
    Hit h{}; h.panel = PanelKind::Desktop; h.controlKind = ControlKind::DesktopContent; h.panelUv = {0.5f, 0.5f};
    router.requireFreshRelease();
    HandActionState left{Hand::Left, false, false};
    HandActionState right{Hand::Right, false, false};
    router.step(ctx, left, right, std::nullopt, h);
    right.connected = true; right.poseValid = true; right.selectDown = true; right.selectJustPressed = true;
    auto res = router.step(ctx, left, right, std::nullopt, h);
    CHECK(res.commands.empty());
  }

  // R24 / M07 / D08 / V20: Repeated corrupt -> recover -> save -> corrupt -> recover sequence!
  {
    const auto uniqueDir = makeUniqueTempDir("wd_unit_bak");
    const auto cfg = uniqueDir / "settings.json";
    wd::platform::JsonSettingsStore st(cfg);
    Settings good = makeDefaultSettings();
    good.watch.hand = Hand::Right;
    CHECK(st.save(good).ok());
    good.desktop.widthMeters = 1.42f;
    CHECK(st.save(good).ok());  // Generates settings.json.bak with Hand::Right!
    for (int round = 0; round < 3; ++round) {
      {
        std::ofstream ofs(cfg, std::ios::trunc);
        ofs << "{corrupt_round_" << round;
      }
      auto recovered = st.load();
      CHECK(recovered.ok());
      CHECK(st.loadedFromBackup());
      CHECK(recovered.value().watch.hand == Hand::Right);
      CHECK(std::filesystem::exists(uniqueDir / "settings.json.corrupt"));
      // Saving after recovery MUST preserve good .bak instead of copying corrupt primary!
      CHECK(st.save(recovered.value()).ok());
    }
    std::filesystem::remove_all(uniqueDir);
  }

  // V01 / V02 / V03: Semantic interaction signature ignores hover/press/clock, changes on page/candidate!
  {
    LayoutEngine eng;
    WatchViewModel w1{}, w2{};
    w1.clockText = "10:00";
    w2.clockText = "10:01";
    w2.hoveredAction = ActionId::WatchToggleDesktop;
    w2.pressedAction = ActionId::WatchToggleDesktop;
    auto wl1 = eng.buildWatchLayout(w1, LayoutRevision{1});
    auto wl2 = eng.buildWatchLayout(w2, LayoutRevision{1});
    CHECK(computeInteractionSignature(wl1) == computeInteractionSignature(wl2));

    KeyboardViewModel k1{}, k2{};
    k1.preeditUtf8 = "ni";
    k1.candidates = {{"你", ""}};
    k2 = k1;
    k2.pressedAction = ActionId::KbKey;
    k2.pressedParam = 0;
    CHECK(computeInteractionSignature(eng.buildKeyboardLayout(k1, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildKeyboardLayout(k2, LayoutRevision{1})));
    k2.candidates = {{"您", ""}};
    CHECK(computeInteractionSignature(eng.buildKeyboardLayout(k1, LayoutRevision{1})) !=
          computeInteractionSignature(eng.buildKeyboardLayout(k2, LayoutRevision{1})));
    k2.candidates = k1.candidates;
    k2.page = KeyboardPage::NumbersAndSymbols;
    CHECK(computeInteractionSignature(eng.buildKeyboardLayout(k1, LayoutRevision{1})) !=
          computeInteractionSignature(eng.buildKeyboardLayout(k2, LayoutRevision{1})));
  }

  // V05: PointerRouter links MouseMove + MouseButtonDown with matching transactionId
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.inputMode = InputMode::Mouse;
    ctx.currentSourceEpoch = SourceEpoch{1};
    Hit h{};
    h.outcome = HitOutcome::Actionable;
    h.panel = PanelKind::Desktop;
    h.controlKind = ControlKind::DesktopContent;
    h.panelUv = {0.5f, 0.5f};
    HandActionState left{Hand::Left, false, false};
    HandActionState right{Hand::Right, true, true};
    right.neutralSampleValid = true;
    right.selectBound = true;
    right.selectDown = true;
    right.selectJustPressed = true;
    auto r = router.step(ctx, left, right, std::nullopt, h);
    CHECK(r.commands.size() == 2);
    CHECK(r.commands[0].kind == InputCommandKind::MouseMove);
    CHECK(r.commands[1].kind == InputCommandKind::MouseButtonDown);
    CHECK(r.commands[0].transactionId != 0);
    CHECK(r.commands[0].transactionId == r.commands[1].transactionId);
  }

  // V07 / Z03 + free window dragging:
  // Foreground Settings blank space MUST occlude background Desktop (no fall-through!) AND act as GrabHandle.
  // Disabled visible buttons return Occluded (neither click through nor drag accidentally).
  {
    LayoutEngine eng;
    SettingsViewModel svm{};
    svm.tab = SettingsTab::Wear;
    auto settingsLayout = eng.buildSettingsLayout(svm, LayoutRevision{1});
    DesktopChromeViewModel dvm{};
    dvm.frameReady = true;
    auto deskLayout = eng.buildDesktopLayout(dvm, 1280, 720, LayoutRevision{2});
    std::vector<PanelHitCandidate> panels{
        {&settingsLayout, Pose{{0, 0, -0.8f}, Quat::identity()}, 0.72f, 0.46f, 30},
        {&deskLayout, Pose{{0, 0, -1.0f}, Quat::identity()}, 1.0f, 0.6f, 10},
    };
    const float lx = (0.5f - 0.5f) * 0.72f;
    const float ly = (0.5f - 388.0f / 460.0f) * 0.46f;
    auto bgHit = hitTestPanels(panels, Ray{{lx, ly, 0.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(bgHit.has_value());
    CHECK(bgHit->panel == PanelKind::Settings);
    CHECK(bgHit->controlKind == ControlKind::GrabHandle);
    CHECK(bgHit->actionId == ActionId::None);
    // Disabled visible icon-only button (Keyboard KbPrevPage when empty preedit) returns Occluded
    KeyboardViewModel kvm{};
    auto kbLayout = eng.buildKeyboardLayout(kvm, LayoutRevision{3});
    auto disHit = hitTestLayout(kbLayout, {1110.0f / kbLayout.logicalSize.x, 42.0f / kbLayout.logicalSize.y}, 0.7f);
    CHECK(disHit.has_value());
    CHECK(disHit->outcome == HitOutcome::Occluded);
    CHECK(!disHit->valid());
    // Rounded corner outside Settings passes through to Desktop!
    const float cornerX = -0.359f;
    const float cornerY = 0.229f;
    auto passHit = hitTestPanels(panels, Ray{{cornerX, cornerY, 0.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(passHit.has_value() && passHit->panel == PanelKind::Desktop && passHit->valid());
  }

  // V10 / V11 / Z05: Chinese preference decoupled from imeAvailable & works while Hidden
  {
    KeyboardStateMachine kb;
    kb.setChineseModeDirect(true);  // Before engine ready!
    kb.setImeAvailable(true);
    CHECK(kb.chineseMode());
    CHECK(kb.preferredChineseMode());
    kb.setImeAvailable(false);  // Temporary fallback
    CHECK(!kb.chineseMode());
    CHECK(kb.preferredChineseMode());
    kb.setImeAvailable(true);  // Restores preference!
    CHECK(kb.chineseMode());
    kb.hide();
    CHECK(kb.setPreferredChineseMode(false));  // Works while Hidden!
    CHECK(!kb.preferredChineseMode());
    CHECK(!kb.chineseMode());
  }

  // V12 / D01: Backspace hold stops instead of crossing from composition to committed text
  {
    KeyboardStateMachine kb;
    kb.setImeAvailable(true);
    kb.setImeSessionId(1);
    kb.show(FocusTicket{FocusEpoch{1}, 1, 2, 10, 20, "app", false}, true);
    kb.handleKey({KeyIntentKind::Char, "n"});
    ImeResult ir{};
    ir.imeSessionId = 1;
    ir.snapshot.compositionId = CompositionId{1};
    ir.snapshot.editSequence = 1;
    ir.snapshot.preeditUtf8 = "n";
    kb.onImeResult(ir);
    kb.beginBackspaceHold(fromMilliseconds(0));
    CHECK(kb.tickBackspaceHold(fromMilliseconds(410)));
    CHECK(kb.backspaceRepeated());
    // Simulate composition ending after deleting last pinyin char
    ir.snapshot.preeditUtf8.clear();
    ir.snapshot.editSequence = 2;
    kb.onImeResult(ir);
    CHECK(!kb.tickBackspaceHold(fromMilliseconds(500)));
    CHECK(!kb.backspaceHeld());
  }

  // V16 / D05: Delayed commit from old composition A MUST be rejected after rebinding B!
  {
    KeyboardStateMachine kb;
    kb.setImeAvailable(true);
    kb.setImeSessionId(1);
    kb.show(FocusTicket{FocusEpoch{1}, 101, 102, 10, 11, "fake-A", false}, true);
    kb.handleKey({KeyIntentKind::Char, "n"});
    ImeResult prev{};
    prev.imeSessionId = 1;
    prev.snapshot.compositionId = CompositionId{1};
    prev.snapshot.editSequence = 1;
    prev.snapshot.preeditUtf8 = "ni";
    prev.snapshot.candidates = {{"你", ""}};
    kb.onImeResult(prev);
    kb.onFocusChanged(FocusTicket{FocusEpoch{2}, 201, 202, 12, 13, "fake-B", false});
    kb.setFocusTicket(FocusTicket{FocusEpoch{3}, 201, 202, 12, 13, "fake-B", false});
    prev.commitId = CommitId{9};
    prev.commitUtf8 = "你";
    CHECK(!kb.onImeResult(prev).has_value());
  }

  // V22 / Q02: Clear (2560) desktop output exceeds Balanced (1600) on 2560x1600 source!
  {
    LayoutEngine eng;
    DesktopChromeViewModel dvm{};
    dvm.frameReady = true;
    auto dl = eng.buildDesktopLayout(dvm, 2560, 1600, LayoutRevision{1});
    auto [sw, sh] = computeDesktopOutputSize(dl.logicalSize.x, dl.logicalSize.y, 2560, 1600, 1280);
    auto [bw, bh] = computeDesktopOutputSize(dl.logicalSize.x, dl.logicalSize.y, 2560, 1600, 1600);
    auto [cw, ch] = computeDesktopOutputSize(dl.logicalSize.x, dl.logicalSize.y, 2560, 1600, 2560);
    CHECK(sw == 1280 && bw == 1600 && cw == 2560);
    CHECK(cw > bw && ch > bh);
  }

  // V23 / Q03: AdaptiveQualityController::shouldEvaluate skips when adaptive == false
  {
    AdaptiveQualityController qc;
    qc.setUserPreset(PerformancePreset::Balanced, false);
    CHECK(!qc.shouldEvaluate(fromMilliseconds(5000)));
  }

  // V09 / D07: Aim-bound without select-bound does NOT falsely clear waitRelease gate
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.currentSourceEpoch = SourceEpoch{1};
    Hit h{};
    h.outcome = HitOutcome::Actionable;
    h.panel = PanelKind::Desktop;
    h.controlKind = ControlKind::DesktopContent;
    h.panelUv = {0.5f, 0.5f};
    router.requireFreshRelease();
    HandActionState left{Hand::Left, false, false};
    HandActionState right{Hand::Right, true, true};
    right.aimBound = true;
    right.selectBound = false;
    right.neutralSampleValid = false;
    router.step(ctx, left, right, std::nullopt, h);
    right.selectBound = true;
    right.neutralSampleValid = true;
    right.selectDown = true;
    right.selectJustPressed = true;
    auto blocked = router.step(ctx, left, right, std::nullopt, h);
    CHECK(blocked.commands.empty());
  }

  // U1/U2: Concentric corner radii across all panels
  {
    LayoutEngine eng;
    auto wl = eng.buildWatchLayout(WatchViewModel{}, LayoutRevision{1});
    CHECK(near(wl.cornerRadius, 38.0f));
    bool foundWatchTile = false;
    for (const auto& it : wl.items) {
      if (it.actionId == ActionId::WatchToggleDesktop) {
        CHECK(near(it.cornerRadius, 20.0f));
        CHECK(it.useSquircle);
        foundWatchTile = true;
      }
    }
    CHECK(foundWatchTile);

    auto kl = eng.buildKeyboardLayout(KeyboardViewModel{}, LayoutRevision{1});
    CHECK(near(kl.cornerRadius, 30.0f));
    bool foundKey = false;
    for (const auto& it : kl.items) {
      if (it.kind == ControlKind::KeyButton) {
        CHECK(near(it.cornerRadius, 14.0f));
        CHECK(it.useSquircle);
        foundKey = true;
      }
    }
    CHECK(foundKey);

    auto sl = eng.buildSettingsLayout(SettingsViewModel{}, LayoutRevision{1});
    CHECK(near(sl.cornerRadius, 40.0f));
    bool foundGroupCard = false;
    for (const auto& it : sl.items) {
      if (it.style == ItemStyle::GroupCard) {
        CHECK(near(it.cornerRadius, 16.0f));
        CHECK(it.useSquircle);
        foundGroupCard = true;
      }
    }
    CHECK(foundGroupCard);

    DesktopChromeViewModel dvm{};
    dvm.frameReady = true;
    auto dl = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    CHECK(near(dl.cornerRadius, 28.0f));
    CHECK(near(dl.contentCornerRadius, 14.0f));
  }

  // U1/U2: computeInteractionSignature ignores pure-visual changes (grabber, toast, hover, clock)
  // and changes on tab/modal/page/candidate changes
  {
    LayoutEngine eng;
    WatchViewModel w1{}, w2{};
    w1.clockText = "09:15";
    w2.clockText = "09:16";
    w2.hoveredAction = ActionId::WatchToggleKeyboard;
    w2.pressedAction = ActionId::WatchToggleKeyboard;
    w2.grabberHovered = true;
    w2.grabbing = true;
    CHECK(computeInteractionSignature(eng.buildWatchLayout(w1, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildWatchLayout(w2, LayoutRevision{1})));

    DesktopChromeViewModel d1{}, d2{};
    d1.frameReady = true;
    d2.frameReady = true;
    d2.statusBanner = "touch_down";  // Adds decorative Toast (ControlKind::None)
    d2.grabberHovered = true;
    d2.grabbing = true;
    CHECK(computeInteractionSignature(eng.buildDesktopLayout(d1, 1280, 720, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildDesktopLayout(d2, 1280, 720, LayoutRevision{1})));

    SettingsViewModel s1{}, s2{};
    s1.tab = SettingsTab::Wear;
    s2.tab = SettingsTab::Desktop;
    CHECK(computeInteractionSignature(eng.buildSettingsLayout(s1, LayoutRevision{1})) !=
          computeInteractionSignature(eng.buildSettingsLayout(s2, LayoutRevision{1})));

    SettingsViewModel sm1{}, sm2{};
    sm1.tab = SettingsTab::Keyboard;
    sm2 = sm1;
    sm2.confirmClearLearnOpen = true;
    CHECK(computeInteractionSignature(eng.buildSettingsLayout(sm1, LayoutRevision{1})) !=
          computeInteractionSignature(eng.buildSettingsLayout(sm2, LayoutRevision{1})));
  }

  // U1/U2: Narrow 912px Desktop toolbar has zero horizontal overlap among all interactive controls
  {
    LayoutEngine eng;
    DesktopChromeViewModel dvm{};
    dvm.inputMode = InputMode::Mouse;
    dvm.canSwitchMonitor = true;
    dvm.frameReady = true;
    auto dl = eng.buildDesktopLayout(dvm, 912, 600, LayoutRevision{1});
    std::vector<RectF> barItems;
    for (const auto& it : dl.items) {
      if (it.kind != ControlKind::None && it.kind != ControlKind::DesktopContent) {
        barItems.push_back(it.rect);
      }
    }
    CHECK(barItems.size() == 7);  // monitor, onceRightClick, grab, touch, mouse, keyboard, collapse
    for (std::size_t i = 0; i < barItems.size(); ++i) {
      for (std::size_t j = i + 1; j < barItems.size(); ++j) {
        const RectF& a = barItems[i];
        const RectF& b = barItems[j];
        const bool overlapX = (a.x < b.right()) && (b.x < a.right());
        const bool overlapY = (a.y < b.bottom()) && (b.y < a.bottom());
        CHECK(!(overlapX && overlapY));
      }
    }
  }

  // U1/U2: Settings Alert modal exposes Cancel + Confirm and disables background controls
  {
    LayoutEngine eng;
    SettingsViewModel svm{};
    svm.tab = SettingsTab::Keyboard;
    svm.confirmClearLearnOpen = true;
    auto sl = eng.buildSettingsLayout(svm, LayoutRevision{1});
    bool hasBackdrop = false, hasCard = false, hasCancel = false, hasConfirm = false;
    int enabledCount = 0;
    for (const auto& it : sl.items) {
      if (it.style == ItemStyle::AlertBackdrop) hasBackdrop = true;
      if (it.style == ItemStyle::AlertCard) hasCard = true;
      if (it.kind == ControlKind::Button && it.enabled) {
        ++enabledCount;
        if (it.actionId == ActionId::ConfirmCancel) hasCancel = true;
        if (it.actionId == ActionId::SettingsClearLearnData && it.style == ItemStyle::DestructiveFilled) {
          hasConfirm = true;
        }
      }
    }
    CHECK(hasBackdrop && hasCard && hasCancel && hasConfirm);
    CHECK(enabledCount == 2);
  }

  // U1/U2: resolveKey succeeds for every key button on both Letters and Symbols pages
  {
    LayoutEngine eng;
    for (KeyboardPage page : {KeyboardPage::Letters, KeyboardPage::NumbersAndSymbols}) {
      KeyboardViewModel kvm{};
      kvm.page = page;
      auto kl = eng.buildKeyboardLayout(kvm, LayoutRevision{1});
      std::size_t keyBtnCount = 0;
      for (const auto& it : kl.items) {
        if (it.kind == ControlKind::KeyButton) {
          ++keyBtnCount;
          CHECK(eng.resolveKey(page, it.param).has_value());
        }
      }
      CHECK(keyBtnCount == eng.keysForPage(page).size());
    }
  }
}

void testU5MotionSystem() {
  using namespace wd::domain;
  using namespace wd::ui;

  // 1. Easing curve: cubic-bezier(0.2, 0.8, 0.2, 1.0)
  {
    CHECK(std::fabs(evalEaseOutCubicBezier(0.0f) - 0.0f) < 1e-5f);
    CHECK(std::fabs(evalEaseOutCubicBezier(1.0f) - 1.0f) < 1e-5f);
    CHECK(evalEaseOutCubicBezier(-0.5f) == 0.0f);
    CHECK(evalEaseOutCubicBezier(1.5f) == 1.0f);
    CHECK(evalEaseOutCubicBezier(0.5f) > 0.7f);
    float prev = 0.0f;
    for (int i = 1; i <= 20; ++i) {
      const float cur = evalEaseOutCubicBezier(static_cast<float>(i) / 20.0f);
      CHECK(cur >= prev - 1e-5f);
      prev = cur;
    }
  }

  // 2. PanelAnimator: hover enter (120ms), leave (180ms), press (80ms), release (220ms), zero idle redraw
  {
    PanelAnimator anim;
    const ControlAnimKey btnKey{ActionId::WatchToggleDesktop, 0u, false};
    LayoutItem btn{};
    btn.actionId = ActionId::WatchToggleDesktop;
    btn.enabled = true;

    CHECK(!anim.hasActive());
    CHECK(!anim.advance(0.016));

    // Hover enter reaches 1.03 by 120ms
    anim.setTargets(&btnKey, nullptr, false, false);
    CHECK(anim.advance(0.060));
    auto snapMid = anim.snapshot();
    CHECK(snapMid.lookup(btn).hoverT > 0.0f && snapMid.lookup(btn).hoverT < 1.0f);
    CHECK(anim.advance(0.060));
    auto snapHover = anim.snapshot();
    CHECK(std::fabs(snapHover.lookup(btn).hoverT - 1.0f) < 1e-3f);
    CHECK(std::fabs(snapHover.lookup(btn).scale - 1.03f) < 1e-3f);
    CHECK(!anim.hasActive());
    CHECK(!anim.advance(0.016));

    // Press reaches 0.97 by 80ms
    anim.setTargets(&btnKey, &btnKey, false, false);
    CHECK(anim.advance(0.080));
    auto snapPress = anim.snapshot();
    CHECK(std::fabs(snapPress.lookup(btn).pressT - 1.0f) < 1e-3f);
    CHECK(std::fabs(snapPress.lookup(btn).scale - 0.97f) < 1e-3f);
    CHECK(!anim.hasActive());

    // Release rebounds by 220ms (stays hovered -> 1.03)
    anim.setTargets(&btnKey, nullptr, false, false);
    CHECK(anim.advance(0.080));
    CHECK(anim.hasActive());
    CHECK(anim.advance(0.080));
    CHECK(anim.advance(0.060));
    auto snapRebound = anim.snapshot();
    CHECK(std::fabs(snapRebound.lookup(btn).pressT - 0.0f) < 1e-3f);
    CHECK(std::fabs(snapRebound.lookup(btn).scale - 1.03f) < 1e-3f);
    CHECK(!anim.hasActive());

    // Hover leave settles to 1.00 by 180ms and erases track (zero idle redraw)
    anim.setTargets(nullptr, nullptr, false, false);
    CHECK(anim.advance(0.090));
    CHECK(anim.advance(0.090));
    auto snapIdle = anim.snapshot();
    CHECK(std::fabs(snapIdle.lookup(btn).hoverT - 0.0f) < 1e-3f);
    CHECK(std::fabs(snapIdle.lookup(btn).scale - 1.00f) < 1e-3f);
    CHECK(!anim.hasActive());
    CHECK(snapIdle.controls.empty());
    CHECK(!anim.advance(0.016));
  }

  // 3. PanelAnimator degraded mode: hoverT animates to 1.0, scale pinned to 1.0f
  {
    PanelAnimator anim;
    const ControlAnimKey btnKey{ActionId::WatchToggleSettings, 0u, false};
    LayoutItem btn{};
    btn.actionId = ActionId::WatchToggleSettings;
    btn.enabled = true;

    anim.setDegraded(true);
    anim.setTargets(&btnKey, nullptr, false, false);
    CHECK(anim.advance(0.060));
    CHECK(anim.advance(0.060));
    auto snap = anim.snapshot();
    CHECK(snap.degraded);
    CHECK(std::fabs(snap.lookup(btn).hoverT - 1.0f) < 1e-3f);
    CHECK(std::fabs(snap.lookup(btn).scale - 1.0f) < 1e-5f);
  }

  // 4. PanelFadeTrack: show 200ms, hideAnimated 140ms, hideImmediate 0ms
  {
    PanelFadeTrack fade;
    CHECK(!fade.isOverlayVisible());
    CHECK(!fade.isActive());

    fade.show();
    CHECK(fade.isOverlayVisible());
    CHECK(fade.isActive());
    CHECK(fade.advance(0.100));
    CHECK(fade.alpha() > 0.0f && fade.alpha() < 1.0f);
    CHECK(fade.scale() >= 0.96f && fade.scale() <= 1.0f);
    CHECK(fade.advance(0.100));
    CHECK(std::fabs(fade.alpha() - 1.0f) < 1e-3f);
    CHECK(std::fabs(fade.scale() - 1.0f) < 1e-3f);
    CHECK(!fade.isActive());
    CHECK(!fade.advance(0.016));

    fade.hideAnimated();
    CHECK(fade.isOverlayVisible());
    CHECK(fade.isActive());
    CHECK(fade.advance(0.070));
    CHECK(fade.alpha() > 0.0f && fade.alpha() < 1.0f);
    CHECK(fade.advance(0.070));
    CHECK(std::fabs(fade.alpha() - 0.0f) < 1e-3f);
    CHECK(!fade.isOverlayVisible());
    CHECK(!fade.isActive());

    fade.show();
    CHECK(fade.advance(0.100));
    fade.hideImmediate();
    CHECK(fade.alpha() == 0.0f);
    CHECK(!fade.isOverlayVisible());
    CHECK(!fade.isActive());
  }

  // 5. PoseSpringTrack: critically damped 0m -> 1m within 0.5s, zero overshoot, settles cleanly
  {
    PoseSpringTrack spring;
    Pose from{{0.0f, 0.0f, 0.0f}, Quat::identity()};
    Pose to{{1.0f, 0.0f, 0.0f}, fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.5f)};
    spring.start(from, to, 0.35f);
    CHECK(spring.isActive());

    Pose cur = from;
    float maxX = 0.0f;
    for (int i = 0; i < 40; ++i) {
      if (!spring.advance(0.016, cur)) break;
      if (cur.position.x > maxX) maxX = cur.position.x;
    }
    CHECK(maxX <= 1.001f);
    CHECK(std::fabs(cur.position.x - 1.0f) < 0.01f);

    // Continue to full settle (within ~1.0s total)
    for (int i = 0; i < 60 && spring.isActive(); ++i) {
      spring.advance(0.016, cur);
    }
    CHECK(!spring.isActive());
    CHECK(std::fabs(cur.position.x - 1.0f) < 0.001f);
  }
}

void testGripGrabAndDraggableGlow() {
  using namespace wd::domain;
  using namespace wd::ui;
  // 1. Grip grabs anywhere (DesktopContent, Button, KeyButton, GrabHandle, Occluded disabled button)
  {
    auto makeHit = [](HitOutcome outcome, PanelKind panel, ControlKind ck, ActionId act = ActionId::None) {
      Hit h{};
      h.outcome = outcome;
      h.panel = panel;
      h.controlKind = ck;
      h.actionId = act;
      h.distance = 1.0f;
      h.panelUv = {0.5f, 0.5f};
      h.layoutRevision = LayoutRevision{1};
      return h;
    };

    const Hit targets[] = {
        makeHit(HitOutcome::Actionable, PanelKind::Desktop, ControlKind::DesktopContent),
        makeHit(HitOutcome::Actionable, PanelKind::Settings, ControlKind::Button, ActionId::SettingsClose),
        makeHit(HitOutcome::Actionable, PanelKind::Keyboard, ControlKind::KeyButton, ActionId::KbKey),
        makeHit(HitOutcome::Actionable, PanelKind::Desktop, ControlKind::GrabHandle),
        makeHit(HitOutcome::Occluded, PanelKind::Keyboard, ControlKind::None),
    };

    for (const auto& target : targets) {
      PointerRouter router;
      PointerRouter::Context ctx{};
      ctx.desktopFrameReady = true;
      ctx.watchHand = Hand::Left;

      HandActionState left{};
      left.hand = Hand::Left;
      left.connected = true;
      left.poseValid = true;

      HandActionState right{};
      right.hand = Hand::Right;
      right.connected = true;
      right.poseValid = true;
      right.grabDown = true;
      right.grabJustPressed = true;

      auto r1 = router.step(ctx, left, right, std::nullopt, target);
      CHECK(r1.phase == PointerPhase::GrabPanel);
      CHECK(r1.ownerHand == Hand::Right);
      CHECK(r1.commands.size() == 1);
      CHECK(r1.commands[0].kind == InputCommandKind::GrabBegin);
      CHECK(r1.commands[0].emitHaptic);

      // Releasing Trigger while holding Grip MUST NOT end grab.
      right.grabJustPressed = false;
      right.selectJustReleased = true;
      right.selectDown = false;
      auto r2 = router.step(ctx, left, right, std::nullopt, target);
      CHECK(r2.phase == PointerPhase::GrabPanel);
      CHECK(r2.commands.size() == 1);
      CHECK(r2.commands[0].kind == InputCommandKind::GrabUpdate);

      // Releasing Grip ends grab and emits GrabEnd with haptic.
      right.grabDown = false;
      right.grabJustReleased = true;
      auto r3 = router.step(ctx, left, right, std::nullopt, target);
      CHECK(r3.phase == PointerPhase::Idle);
      CHECK(r3.commands.size() == 1);
      CHECK(r3.commands[0].kind == InputCommandKind::GrabEnd);
      CHECK(r3.commands[0].emitHaptic);
    }
  }

  // 2. Trigger no longer initiates GrabPanel; UI buttons and DesktopContent still work.
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.inputMode = InputMode::Touch;
    ctx.watchHand = Hand::Left;

    HandActionState left{};
    left.hand = Hand::Left;
    left.connected = true;
    left.poseValid = true;

    HandActionState right{};
    right.hand = Hand::Right;
    right.connected = true;
    right.poseValid = true;
    right.selectDown = true;
    right.selectJustPressed = true;

    Hit grabHit{};
    grabHit.outcome = HitOutcome::Actionable;
    grabHit.panel = PanelKind::Desktop;
    grabHit.controlKind = ControlKind::GrabHandle;
    grabHit.distance = 1.0f;
    grabHit.panelUv = {0.5f, 0.05f};
    grabHit.layoutRevision = LayoutRevision{1};

    auto rGrab = router.step(ctx, left, right, std::nullopt, grabHit);
    CHECK(rGrab.phase == PointerPhase::Hover);
    CHECK(rGrab.commands.empty());

    Hit btnHit = grabHit;
    btnHit.controlKind = ControlKind::Button;
    btnHit.actionId = ActionId::DesktopCollapse;
    auto rBtn = router.step(ctx, left, right, std::nullopt, btnHit);
    CHECK(rBtn.phase == PointerPhase::PressUi);
    CHECK(rBtn.commands.size() == 1 && rBtn.commands[0].kind == InputCommandKind::UiPress);

    router.releaseAll("reset");
    right.selectDown = false;
    right.selectJustPressed = false;
    router.step(ctx, left, right, std::nullopt, std::nullopt);

    Hit contentHit = grabHit;
    contentHit.controlKind = ControlKind::DesktopContent;
    right.selectDown = true;
    right.selectJustPressed = true;
    auto rContent = router.step(ctx, left, right, std::nullopt, contentHit);
    CHECK(rContent.phase == PointerPhase::TouchContact);
    CHECK(rContent.commands.size() == 1 && rContent.commands[0].kind == InputCommandKind::TouchDown);
  }

  // 3. Fresh-release gate covers Grip.
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.watchHand = Hand::Left;
    router.requireFreshRelease();

    HandActionState left{};
    left.hand = Hand::Left;
    left.connected = true;
    left.poseValid = true;

    HandActionState right{};
    right.hand = Hand::Right;
    right.connected = true;
    right.poseValid = true;
    right.grabDown = true;
    right.grabJustPressed = true;

    Hit h{};
    h.outcome = HitOutcome::Actionable;
    h.panel = PanelKind::Desktop;
    h.controlKind = ControlKind::GrabHandle;
    h.distance = 1.0f;
    h.layoutRevision = LayoutRevision{1};

    auto rHeld = router.step(ctx, left, right, std::nullopt, h);
    CHECK(rHeld.phase == PointerPhase::Hover);
    CHECK(rHeld.commands.empty());

    // Release grip -> clears gate.
    right.grabDown = false;
    right.grabJustPressed = false;
    router.step(ctx, left, right, std::nullopt, h);

    // Subsequent press succeeds.
    right.grabDown = true;
    right.grabJustPressed = true;
    auto rAfter = router.step(ctx, left, right, std::nullopt, h);
    CHECK(rAfter.phase == PointerPhase::GrabPanel);
  }

  // 4. Watch wearing-hand protection for Grip.
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.watchHand = Hand::Left;

    Hit watchHit{};
    watchHit.outcome = HitOutcome::Actionable;
    watchHit.panel = PanelKind::Watch;
    watchHit.controlKind = ControlKind::GrabHandle;
    watchHit.distance = 0.5f;
    watchHit.layoutRevision = LayoutRevision{1};

    HandActionState left{};
    left.hand = Hand::Left;
    left.connected = true;
    left.poseValid = true;
    left.grabDown = true;
    left.grabJustPressed = true;

    HandActionState right{};
    right.hand = Hand::Right;
    right.connected = true;
    right.poseValid = true;

    auto rWear = router.step(ctx, left, right, watchHit, std::nullopt);
    CHECK(rWear.phase == PointerPhase::Idle);
    CHECK(rWear.commands.empty());

    right.grabDown = true;
    right.grabJustPressed = true;
    auto rOther = router.step(ctx, left, right, std::nullopt, watchHit);
    CHECK(rOther.phase == PointerPhase::GrabPanel);
    CHECK(rOther.ownerHand == Hand::Right);

    // Floating/Calibrating Watch (watchHand == None): either hand can grab.
    PointerRouter floatRouter;
    ctx.watchHand = Hand::None;
    auto rFloat = floatRouter.step(ctx, left, HandActionState{}, watchHit, std::nullopt);
    CHECK(rFloat.phase == PointerPhase::GrabPanel);
    CHECK(rFloat.ownerHand == Hand::Left);
  }

  // 5. Z01 invariance: toggling draggableHover/grabbing does NOT change computeInteractionSignature.
  {
    LayoutEngine eng;
    wd::app::WatchViewModel w1{}, w2{};
    w2.draggableHover = true;
    w2.grabbing = true;
    CHECK(computeInteractionSignature(eng.buildWatchLayout(w1, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildWatchLayout(w2, LayoutRevision{1})));

    wd::app::DesktopChromeViewModel d1{}, d2{};
    d2.draggableHover = true;
    d2.grabbing = true;
    CHECK(computeInteractionSignature(eng.buildDesktopLayout(d1, 1280, 720, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildDesktopLayout(d2, 1280, 720, LayoutRevision{1})));

    wd::app::KeyboardViewModel k1{}, k2{};
    k2.draggableHover = true;
    k2.grabbing = true;
    CHECK(computeInteractionSignature(eng.buildKeyboardLayout(k1, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildKeyboardLayout(k2, LayoutRevision{1})));

    wd::app::SettingsViewModel s1{}, s2{};
    s2.draggableHover = true;
    s2.grabbing = true;
    CHECK(computeInteractionSignature(eng.buildSettingsLayout(s1, LayoutRevision{1})) ==
          computeInteractionSignature(eng.buildSettingsLayout(s2, LayoutRevision{1})));
  }

  // 6. Animator dragGlowT: hover -> 0.65 (160ms), grab -> 1.0 (160ms), leave -> 0.0 (220ms), zero idle redraw.
  {
    PanelAnimator anim;
    CHECK(!anim.hasActive());
    CHECK(std::fabs(anim.snapshot().dragGlowT) < 1e-4f);

    anim.setTargets(nullptr, nullptr, true, false, true);
    CHECK(anim.hasActive());
    CHECK(anim.advance(0.080));
    CHECK(anim.snapshot().dragGlowT > 0.0f && anim.snapshot().dragGlowT < 0.65f);
    CHECK(anim.advance(0.080));
    CHECK(std::fabs(anim.snapshot().dragGlowT - 0.65f) < 1e-3f);
    CHECK(!anim.hasActive());
    CHECK(!anim.advance(0.016));

    anim.setTargets(nullptr, nullptr, true, true, true);
    CHECK(anim.hasActive());
    CHECK(anim.advance(0.080));
    CHECK(anim.advance(0.080));
    CHECK(std::fabs(anim.snapshot().dragGlowT - 1.0f) < 1e-3f);
    CHECK(!anim.hasActive());
    CHECK(!anim.advance(0.016));

    anim.setTargets(nullptr, nullptr, false, false, false);
    CHECK(anim.hasActive());
    CHECK(anim.advance(0.100));
    CHECK(anim.advance(0.100));
    CHECK(anim.advance(0.020));
    CHECK(std::fabs(anim.snapshot().dragGlowT) < 1e-3f);
    CHECK(!anim.hasActive());
    CHECK(!anim.advance(0.016));

    anim.setTargets(nullptr, nullptr, true, true, true);
    CHECK(anim.advance(0.050));
    CHECK(anim.snapshot().dragGlowT > 0.0f);
    anim.resetImmediate();
    CHECK(anim.snapshot().dragGlowT == 0.0f);
    CHECK(!anim.hasActive());
  }
}

void testSceneBlockTouchScrollAndWatchClamp() {
  using namespace wd::domain;

  // 1. SceneInputBlockGate state machine
  {
    SceneInputBlockGate gate;
    const TimePoint t0 = fromMilliseconds(1000.0);

    // Idle -> both free
    SceneInputBlockGate::Input in{};
    in.now = t0;
    in.runtimeActive = true;
    auto d = gate.update(in);
    CHECK(!d.blockLeft && !d.blockRight && !d.blockScrollRight && !d.keepPanelSetActive());

    // Right hand hover -> right blocked (including scroll), left free
    in.panelVisible = true;
    in.rightHovering = true;
    d = gate.update(in);
    CHECK(!d.blockLeft && d.blockRight && d.blockScrollRight && d.keepPanelSetActive());

    // Reset gate so prior right-hand hover tail doesn't mask left-only desktop hover assertion
    gate.reset();
    // Left hand hovering Desktop content -> left blocked, right Grip/Trigger/B free, right scroll blocked
    in.leftHovering = true;
    in.rightHovering = false;
    in.hoveringDesktopContent = true;
    d = gate.update(in);
    CHECK(d.blockLeft && !d.blockRight && d.blockScrollRight && d.keepPanelSetActive());

    // Hover leaves while buttons still held -> stays blocked up to 350ms after close
    in.leftHovering = false;
    in.hoveringDesktopContent = false;
    in.leftButtonsHeld = true;
    in.rightButtonsHeld = true;
    in.panelVisible = false;
    in.now = t0 + fromMilliseconds(200.0);
    d = gate.update(in);
    CHECK(d.blockLeft && !d.blockRight && d.blockScrollRight);

    // Exceeds 350ms max post-close hold -> releases even if buttons still held
    in.now = t0 + fromMilliseconds(360.0);
    d = gate.update(in);
    CHECK(!d.blockLeft && !d.blockRight && !d.blockScrollRight && !d.keepPanelSetActive());

    // Re-enter direct hover, then leave with buttons released & panel still visible -> 100ms tail
    in.panelVisible = true;
    in.rightHovering = true;
    in.leftButtonsHeld = false;
    in.rightButtonsHeld = false;
    in.now = t0 + fromMilliseconds(500.0);
    d = gate.update(in);
    CHECK(!d.blockLeft && d.blockRight && d.blockScrollRight);

    in.rightHovering = false;
    in.now = t0 + fromMilliseconds(550.0);
    d = gate.update(in);
    CHECK(d.blockRight && d.blockScrollRight);

    in.now = t0 + fromMilliseconds(610.0);
    d = gate.update(in);
    CHECK(!d.blockRight && !d.blockScrollRight && !d.keepPanelSetActive());

    // runtimeActive == false (Dashboard/Pause) clears immediately in 0ms
    in.rightHovering = true;
    in.now = t0 + fromMilliseconds(700.0);
    d = gate.update(in);
    CHECK(d.blockRight && d.blockScrollRight);

    in.runtimeActive = false;
    d = gate.update(in);
    CHECK(!d.blockLeft && !d.blockRight && !d.blockScrollRight && !d.keepPanelSetActive());
  }

  // 2. Touch-mode right-joystick scroll on DesktopContent
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.inputMode = InputMode::Touch;
    ctx.watchHand = Hand::Left;

    Hit contentHit{};
    contentHit.outcome = HitOutcome::Actionable;
    contentHit.panel = PanelKind::Desktop;
    contentHit.controlKind = ControlKind::DesktopContent;
    contentHit.distance = 1.0f;
    contentHit.panelUv = {0.5f, 0.5f};
    contentHit.layoutRevision = LayoutRevision{1};

    HandActionState left{};
    left.hand = Hand::Left;
    left.connected = true;
    left.poseValid = true;

    HandActionState right{};
    right.hand = Hand::Right;
    right.connected = true;
    right.poseValid = true;
    right.axis = {0.0f, 0.8f};

    // Right hand hovering DesktopContent + right.axis.y = 0.8 -> emits MouseWheel from Right
    auto r1 = router.step(ctx, left, right, std::nullopt, contentHit);
    CHECK(r1.commands.size() == 1);
    CHECK(r1.commands[0].kind == InputCommandKind::MouseWheel);
    CHECK(r1.commands[0].hand == Hand::Right);
    CHECK(near(r1.commands[0].axis.y, 0.8f));

    // Left hand hovering DesktopContent + right.axis.y = 0.8 -> still emits MouseWheel from Right
    auto r2 = router.step(ctx, left, right, contentHit, std::nullopt);
    CHECK(r2.commands.size() == 1);
    CHECK(r2.commands[0].kind == InputCommandKind::MouseWheel);
    CHECK(r2.commands[0].hand == Hand::Right);

    // ONLY left.axis.y = 0.8 -> emits NO MouseWheel in Touch mode
    right.axis = {0.0f, 0.0f};
    left.axis = {0.0f, 0.8f};
    auto r3 = router.step(ctx, left, right, contentHit, std::nullopt);
    CHECK(r3.commands.empty());

    // Hovering Button + right.axis.y = 0.8 -> emits NO MouseWheel
    Hit btnHit = contentHit;
    btnHit.controlKind = ControlKind::Button;
    btnHit.actionId = ActionId::DesktopCollapse;
    right.axis = {0.0f, 0.8f};
    left.axis = {0.0f, 0.0f};
    auto r4 = router.step(ctx, left, right, std::nullopt, btnHit);
    CHECK(r4.commands.empty());
  }

  // 3. clampWatchArmOffset
  {
    const auto qDot = [](const Quat& a, const Quat& b) {
      return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    };
    const Quat rot = fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.7f);
    // Offset at 0.28m (forearm) preserved verbatim
    Pose forearm{{0.0f, 0.0f, 0.28f}, rot};
    auto r1 = clampWatchArmOffset(forearm, 0.45f);
    CHECK(r1.has_value());
    CHECK(isValidCalibrationPose(*r1));
    CHECK(near(length(r1->position), 0.28f));
    CHECK(near(r1->position.z, 0.28f));
    CHECK(near(std::fabs(qDot(r1->rotation, rot)), 1.0f));

    // Offset at 0.75m clamped radially to 0.45m with rotation preserved
    Pose farPose{{0.45f, 0.0f, 0.60f}, rot};  // length = 0.75m
    auto r2 = clampWatchArmOffset(farPose, 0.45f);
    CHECK(r2.has_value());
    CHECK(isValidCalibrationPose(*r2));
    CHECK(near(length(r2->position), 0.45f));
    CHECK(near(r2->position.x, 0.27f));
    CHECK(near(r2->position.z, 0.36f));
    CHECK(near(std::fabs(qDot(r2->rotation, rot)), 1.0f));

    // Invalid NaN pose returns nullopt
    Pose nanPose{{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.1f}, Quat::identity()};
    CHECK(!clampWatchArmOffset(nanPose, 0.45f).has_value());
  }
}

void testLastActiveHandAndDualCursorArbitration() {
  using namespace wd::domain;

  PointerRouter router;
  PointerRouter::Context ctx{};
  ctx.interactiveAllowed = true;
  ctx.desktopFrameReady = true;
  ctx.watchHand = Hand::Left;
  ctx.inputMode = InputMode::Touch;
  ctx.currentSourceEpoch = SourceEpoch{1};

  CHECK(router.lastActiveHand() == Hand::None);

  Hit deskRight{};
  deskRight.outcome = HitOutcome::Actionable;
  deskRight.panel = PanelKind::Desktop;
  deskRight.controlKind = ControlKind::DesktopContent;
  deskRight.distance = 1.2f;
  deskRight.panelUv = {0.75f, 0.25f};
  deskRight.layoutRevision = LayoutRevision{1};

  Hit deskLeft = deskRight;
  deskLeft.distance = 0.5f;  // Closer than Right
  deskLeft.panelUv = {0.25f, 0.75f};

  HandActionState left{};
  left.hand = Hand::Left;
  left.connected = true;
  left.poseValid = true;
  left.neutralSampleValid = true;

  HandActionState right{};
  right.hand = Hand::Right;
  right.connected = true;
  right.poseValid = true;
  right.neutralSampleValid = true;

  // Fresh router with watchHand=Left and both hands hovering Desktop -> hoverHand == Right
  auto r0 = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(r0.hoverHand == Hand::Right);
  CHECK(r0.hoverHit.has_value());
  CHECK(near(r0.hoverHit->panelUv.x, 0.75f));

  // Right clicks Desktop (TouchContact) -> lastActiveHand becomes Right
  right.selectDown = true;
  right.selectJustPressed = true;
  auto rDown = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(rDown.phase == PointerPhase::TouchContact);
  CHECK(router.lastActiveHand() == Hand::Right);

  right.selectDown = false;
  right.selectJustPressed = false;
  right.selectJustReleased = true;
  (void)router.step(ctx, left, right, deskLeft, deskRight);
  right.selectJustReleased = false;

  // After release, both hover (Left closer) -> hoverHand still Right with Right's UV
  auto rBoth = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(rBoth.hoverHand == Hand::Right);
  CHECK(rBoth.hoverHit.has_value());
  CHECK(near(rBoth.hoverHit->panelUv.x, 0.75f));
  CHECK(near(rBoth.hoverHit->panelUv.y, 0.25f));

  // Right leaves while Left stays hovering -> hoverHand == Left, lastActiveHand MUST stay Right
  auto rLeftOnly = router.step(ctx, left, right, deskLeft, std::nullopt);
  CHECK(rLeftOnly.hoverHand == Hand::Left);
  CHECK(rLeftOnly.hoverHit.has_value());
  CHECK(near(rLeftOnly.hoverHit->panelUv.x, 0.25f));
  CHECK(router.lastActiveHand() == Hand::Right);

  // Right re-enters while Left is still hovering -> hoverHand immediately returns to Right
  auto rReenter = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(rReenter.hoverHand == Hand::Right);
  CHECK(rReenter.hoverHit.has_value());
  CHECK(near(rReenter.hoverHit->panelUv.x, 0.75f));

  // Left grabs Desktop with Grip -> lastActiveHand switches to Left
  left.grabDown = true;
  left.grabJustPressed = true;
  auto rGrab = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(rGrab.phase == PointerPhase::GrabPanel);
  CHECK(rGrab.ownerHand == Hand::Left);
  CHECK(router.lastActiveHand() == Hand::Left);

  // Left-hand grab + right-hand stick axis.y = 0.8 -> GrabUpdate carries axis.y == 0.8
  left.grabJustPressed = false;
  right.axis = {0.0f, 0.8f};
  auto rGrabMove = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(rGrabMove.phase == PointerPhase::GrabPanel);
  bool sawGrabUpdate = false;
  for (const auto& cmd : rGrabMove.commands) {
    if (cmd.kind == InputCommandKind::GrabUpdate) {
      sawGrabUpdate = true;
      CHECK(near(cmd.axis.y, 0.8f));
    }
  }
  CHECK(sawGrabUpdate);

  // SceneInputBlockGate with left grabActive = true keeps Right Grip/Trigger/B free
  // and blocks ONLY Right joystick (blockScrollRight)
  {
    SceneInputBlockGate gate;
    SceneInputBlockGate::Input bi{};
    bi.now = TimePoint{1000000};
    bi.runtimeActive = true;
    bi.panelVisible = true;
    bi.leftHovering = false;
    bi.rightHovering = false;
    bi.hoveringDesktopContent = false;
    bi.grabActive = true;
    bi.ownerHand = Hand::Left;
    bi.leftButtonsHeld = true;
    bi.rightButtonsHeld = false;
    auto dec = gate.update(bi);
    CHECK(dec.blockLeft);
    CHECK(!dec.blockRight);
    CHECK(dec.blockScrollRight);
    CHECK(dec.keepPanelSetActive());
  }

  // Release Left grab -> both hover -> hoverHand == Left
  left.grabDown = false;
  left.grabJustReleased = true;
  right.axis = {0.0f, 0.0f};
  (void)router.step(ctx, left, right, deskLeft, deskRight);
  left.grabJustReleased = false;

  auto rAfterLeftGrab = router.step(ctx, left, right, deskLeft, deskRight);
  CHECK(rAfterLeftGrab.hoverHand == Hand::Left);
  CHECK(rAfterLeftGrab.hoverHit.has_value());
  CHECK(near(rAfterLeftGrab.hoverHit->panelUv.x, 0.25f));
}

void testScreenFrontNormalPushPull() {
  using namespace wd::domain;

  const Quat yaw45 = fromAxisAngle({0.0f, 1.0f, 0.0f}, 45.0f * 3.1415926535f / 180.0f);
  const Quat pitch25 = fromAxisAngle({1.0f, 0.0f, 0.0f}, 25.0f * 3.1415926535f / 180.0f);
  const Quat panelRot = normalize(mul(yaw45, pitch25)).value();
  const Vec3 panelFront = rotate(panelRot, {0.0f, 0.0f, 1.0f});

  const Pose panelStart{{0.8f, 0.2f, -1.2f}, panelRot};
  const Quat handRot = normalize(mul(fromAxisAngle({0.0f, 1.0f, 0.0f}, -15.0f * 3.1415926535f / 180.0f),
                                     fromAxisAngle({1.0f, 0.0f, 0.0f}, -40.0f * 3.1415926535f / 180.0f)))
                           .value();
  const Pose handPose{{0.25f, -0.15f, -0.35f}, handRot};
  const Vec3 eyePos{0.0f, 0.0f, 0.0f};
  const float dt = 0.05f;
  const PanelSizeLimits limits{};

  // Push away: axis.y = +1.0 -> delta strictly aligned with -panelFront
  {
    GrabManipulator grab;
    grab.begin(Hand::Left, handPose, panelStart, 1.0f, 0.5625f, {0.5f, 0.5f});
    auto res = grab.update(handPose, {0.0f, 1.0f}, dt, eyePos, limits, 1.0f);
    CHECK(res.has_value());
    const Vec3 delta = res->worldFromPanel.position - panelStart.position;
    const float mag = length(delta);
    CHECK(near(mag, 0.8f * dt, 1e-3f));
    const Vec3 dir = delta * (1.0f / mag);
    CHECK(dot(dir, panelFront) < -0.999f);
    const Vec3 perp = delta - panelFront * dot(delta, panelFront);
    CHECK(length(perp) < 1e-4f);
  }

  // Pull closer: axis.y = -1.0 -> delta strictly aligned with +panelFront
  {
    GrabManipulator grab;
    grab.begin(Hand::Left, handPose, panelStart, 1.0f, 0.5625f, {0.5f, 0.5f});
    auto res = grab.update(handPose, {0.0f, -1.0f}, dt, eyePos, limits, 1.0f);
    CHECK(res.has_value());
    const Vec3 delta = res->worldFromPanel.position - panelStart.position;
    const float mag = length(delta);
    CHECK(near(mag, 0.8f * dt, 1e-3f));
    const Vec3 dir = delta * (1.0f / mag);
    CHECK(dot(dir, panelFront) > 0.999f);
    const Vec3 perp = delta - panelFront * dot(delta, panelFront);
    CHECK(length(perp) < 1e-4f);
  }

  // Out-of-range recovery: closer than minDistanceFromEye allows push away (+1), rejects pull closer (-1)
  {
    const Pose tooClose{{0.0f, 0.0f, -0.15f}, Quat::identity()};
    const Pose neutralHand{{0.0f, -0.1f, -0.25f}, Quat::identity()};

    GrabManipulator grabPull;
    grabPull.begin(Hand::Left, neutralHand, tooClose, 1.0f, 0.5625f, {0.5f, 0.5f});
    auto resPull = grabPull.update(neutralHand, {0.0f, -1.0f}, dt, eyePos, limits, 1.0f);
    CHECK(resPull.has_value());
    CHECK(length(resPull->worldFromPanel.position - eyePos) >= length(tooClose.position - eyePos) - 1e-5f);

    GrabManipulator grabPush;
    grabPush.begin(Hand::Left, neutralHand, tooClose, 1.0f, 0.5625f, {0.5f, 0.5f});
    auto resPush = grabPush.update(neutralHand, {0.0f, 1.0f}, dt, eyePos, limits, 1.0f);
    CHECK(resPush.has_value());
    CHECK(length(resPush->worldFromPanel.position - eyePos) > length(tooClose.position - eyePos) + 0.01f);
  }
}

void testCustomDesktopFpsAndResolution() {
  using namespace wd::app;
  using namespace wd::domain;
  using namespace wd::ui;

  // 1. clampSettings snaps invalid custom values and disables adaptive
  {
    Settings s = makeDefaultSettings();
    s.performance.customFps = 50;
    s.performance.customMaxLongEdgePx = 2000;
    s.performance.adaptive = true;
    s = clampSettings(s);
    CHECK(s.performance.customFps == 45);
    CHECK(s.performance.customMaxLongEdgePx == 1920);
    CHECK(!s.performance.adaptive);
  }

  // 2. stepDesktopFps / stepDesktopLongEdge full range and clamping
  {
    CHECK(stepDesktopFps(15, -1) == 15);
    CHECK(stepDesktopFps(15, 1) == 24);
    CHECK(stepDesktopFps(24, 1) == 30);
    CHECK(stepDesktopFps(30, 1) == 45);
    CHECK(stepDesktopFps(45, 1) == 60);
    CHECK(stepDesktopFps(60, 1) == 72);
    CHECK(stepDesktopFps(72, 1) == 90);
    CHECK(stepDesktopFps(90, 1) == 90);
    CHECK(stepDesktopFps(90, -1) == 72);

    CHECK(stepDesktopLongEdge(1280, -1) == 1280);
    CHECK(stepDesktopLongEdge(1280, 1) == 1600);
    CHECK(stepDesktopLongEdge(1600, 1) == 1920);
    CHECK(stepDesktopLongEdge(1920, 1) == 2560);
    CHECK(stepDesktopLongEdge(2560, 1) == 3840);
    CHECK(stepDesktopLongEdge(3840, 1) == 3840);
    CHECK(stepDesktopLongEdge(3840, -1) == 2560);
  }

  // 3. JsonSettingsStore round-trip + legacy backward compatibility
  {
    const auto dir = makeUniqueTempDir("wd_custom_perf");
    const auto cfgPath = dir / "settings.json";
    wd::platform::JsonSettingsStore store(cfgPath);

    Settings s = makeDefaultSettings();
    s.performance.customFps = 72;
    s.performance.customMaxLongEdgePx = 3840;
    s.performance.adaptive = false;
    auto saved = store.save(s);
    CHECK(static_cast<bool>(saved));

    auto loaded = store.load();
    CHECK(static_cast<bool>(loaded));
    CHECK(loaded.value().performance.customFps == 72);
    CHECK(loaded.value().performance.customMaxLongEdgePx == 3840);
    CHECK(!loaded.value().performance.adaptive);

    // Legacy JSON without customFps / customMaxLongEdgePx defaults to 0
    const auto legacyPath = dir / "legacy.json";
    {
      std::ofstream out(legacyPath, std::ios::binary | std::ios::trunc);
      out << R"({"schemaVersion":1,"performance":{"preset":"balanced","adaptive":true}})";
    }
    wd::platform::JsonSettingsStore legacyStore(legacyPath);
    auto legacyLoaded = legacyStore.load();
    CHECK(static_cast<bool>(legacyLoaded));
    CHECK(legacyLoaded.value().performance.customFps == 0);
    CHECK(legacyLoaded.value().performance.customMaxLongEdgePx == 0);
    CHECK(legacyLoaded.value().performance.adaptive);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  // 4. AdaptiveQualityController::setCustomTarget disables adaptive degradation
  {
    AdaptiveQualityController q;
    q.setCustomTarget(72, 3840);
    CHECK(q.currentLevel() == (RuntimeQualityLevel{72, 3840}));
    CHECK(!q.shouldEvaluate(TimePoint{5'000'000'000LL}));
    CHECK(!q.evaluate(TimePoint{5'000'000'000LL}, 50.0, 50.0, 200.0));
    CHECK(!q.evaluate(TimePoint{10'000'000'000LL}, 50.0, 50.0, 200.0));
    CHECK(!q.evaluate(TimePoint{15'000'000'000LL}, 50.0, 50.0, 200.0));
    CHECK(q.currentLevel() == (RuntimeQualityLevel{72, 3840}));
  }

  // 5. LayoutEngine::buildSettingsLayout for Desktop steppers & System custom indicator
  {
    LayoutEngine engine;
    auto findAction = [](const PanelLayout& layout, ActionId id) -> const LayoutItem* {
      for (const auto& it : layout.items) {
        if (it.actionId == id) return &it;
      }
      return nullptr;
    };

    SettingsViewModel vmMin{};
    vmMin.visible = true;
    vmMin.tab = SettingsTab::Desktop;
    vmMin.desktopTargetFps = 15;
    vmMin.desktopMaxLongEdgePx = 1280;
    auto lMin = engine.buildSettingsLayout(vmMin, LayoutRevision{1});
    const auto* fpsDownMin = findAction(lMin, ActionId::SettingsDesktopFpsDown);
    const auto* fpsUpMin = findAction(lMin, ActionId::SettingsDesktopFpsUp);
    const auto* resDownMin = findAction(lMin, ActionId::SettingsDesktopResDown);
    const auto* resUpMin = findAction(lMin, ActionId::SettingsDesktopResUp);
    CHECK(fpsDownMin && !fpsDownMin->enabled);
    CHECK(fpsUpMin && fpsUpMin->enabled);
    CHECK(resDownMin && !resDownMin->enabled);
    CHECK(resUpMin && resUpMin->enabled);

    bool hasLegacyPresetSecondary = false;
    for (const auto& it : lMin.items) {
      if (it.secondaryLabel == "跟随预设" || it.secondaryLabel == "手动锁定") {
        hasLegacyPresetSecondary = true;
      }
    }
    CHECK(!hasLegacyPresetSecondary);

    SettingsViewModel vmMax{};
    vmMax.visible = true;
    vmMax.tab = SettingsTab::Desktop;
    vmMax.desktopTargetFps = 90;
    vmMax.desktopMaxLongEdgePx = 3840;
    auto lMax = engine.buildSettingsLayout(vmMax, LayoutRevision{2});
    const auto* fpsDownMax = findAction(lMax, ActionId::SettingsDesktopFpsDown);
    const auto* fpsUpMax = findAction(lMax, ActionId::SettingsDesktopFpsUp);
    const auto* resDownMax = findAction(lMax, ActionId::SettingsDesktopResDown);
    const auto* resUpMax = findAction(lMax, ActionId::SettingsDesktopResUp);
    CHECK(fpsDownMax && fpsDownMax->enabled);
    CHECK(fpsUpMax && !fpsUpMax->enabled);
    CHECK(resDownMax && resDownMax->enabled);
    CHECK(resUpMax && !resUpMax->enabled);

    SettingsViewModel vmSys{};
    vmSys.visible = true;
    vmSys.tab = SettingsTab::System;
    auto lSys = engine.buildSettingsLayout(vmSys, LayoutRevision{3});
    CHECK(findAction(lSys, ActionId::SettingsPresetSaver) == nullptr);
    CHECK(findAction(lSys, ActionId::SettingsPresetBalanced) == nullptr);
    CHECK(findAction(lSys, ActionId::SettingsPresetClear) == nullptr);
    CHECK(findAction(lSys, ActionId::SettingsPauseAll) == nullptr);

    const auto* autoLaunch = findAction(lSys, ActionId::SettingsToggleAutoLaunch);
    const auto* quitBtn = findAction(lSys, ActionId::SettingsQuit);
    CHECK(autoLaunch != nullptr);
    CHECK(quitBtn != nullptr);
    CHECK(near(quitBtn->rect.y, 232.0f));
    CHECK(near(quitBtn->rect.height, 52.0f));
  }
}

void testWristPreviewCalibrationPersistenceAndFreeArmClamp() {
  using namespace wd::app;
  using namespace wd::domain;

  const auto qDot = [](const Quat& a, const Quat& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
  };

  // 1. Round-trip persistence of previewCalibrationByController (position + normalized quat + modelVersion)
  {
    const auto dir = makeUniqueTempDir("wd_preview_calib");
    const auto cfgPath = dir / "settings.json";
    wd::platform::JsonSettingsStore store(cfgPath);

    Settings s = makeDefaultSettings();
    const std::string key = makeCalibrationKey("oculus_touch", Hand::Left);
    // Slightly drifted quaternion to verify normalization on save/load (isValidPose allows |norm^2-1| < 0.05)
    const Quat rawRot = fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.5f);
    const Quat driftRot{rawRot.x * 1.01f, rawRot.y * 1.01f, rawRot.z * 1.01f, rawRot.w * 1.01f};
    s.watch.previewCalibrationByController[key] = {
        Pose{{0.05f, 0.12f, 0.25f}, driftRot},
        3u};
    CHECK(store.save(s).ok());

    auto loaded = store.load();
    CHECK(loaded.ok());
    const auto& map = loaded.value().watch.previewCalibrationByController;
    CHECK(map.size() == 1);
    auto it = map.find(key);
    CHECK(it != map.end());
    CHECK(it->second.modelVersion == 3u);
    CHECK(near(it->second.wristFromPanel.position.x, 0.05f));
    CHECK(near(it->second.wristFromPanel.position.y, 0.12f));
    CHECK(near(it->second.wristFromPanel.position.z, 0.25f));
    CHECK(near(std::fabs(qDot(it->second.wristFromPanel.rotation, rawRot)), 1.0f));

    // 2. Backward compatibility: legacy settings.json without previewCalibrationByController loads empty map
    const auto legacyPath = dir / "legacy.json";
    {
      std::ofstream out(legacyPath, std::ios::binary | std::ios::trunc);
      out << R"({"schemaVersion":1,"watch":{"hand":"left","widthMeters":0.145,"previewWidthMeters":0.22}})";
    }
    wd::platform::JsonSettingsStore legacyStore(legacyPath);
    auto legacyLoaded = legacyStore.load();
    CHECK(legacyLoaded.ok());
    CHECK(legacyLoaded.value().watch.previewCalibrationByController.empty());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  // 3. clampSettings drops invalid previewCalibrationByController entries and retains/normalizes valid arm offsets
  {
    Settings s = makeDefaultSettings();
    const Quat rawRot = fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.35f);
    const Quat scaledRot{rawRot.x * 1.01f, rawRot.y * 1.01f, rawRot.z * 1.01f, rawRot.w * 1.01f};
    s.watch.previewCalibrationByController["valid_arm:left"] = {
        Pose{{0.0f, 0.10f, 0.30f}, scaledRot}, 1u};   // length ~0.316m (> old 0.12m pull threshold)
    s.watch.previewCalibrationByController["too_far:left"] = {
        Pose{{0.50f, 0.0f, 0.50f}, Quat::identity()}, 1u};  // length > 0.45m -> invalid
    s.watch.previewCalibrationByController["zero_quat:left"] = {
        Pose{{0.0f, 0.0f, 0.15f}, Quat{0.0f, 0.0f, 0.0f, 0.0f}}, 1u};
    s.watch.previewCalibrationByController[""] = {
        Pose{{0.0f, 0.0f, 0.15f}, Quat::identity()}, 1u};

    s = clampSettings(std::move(s));
    const auto& map = s.watch.previewCalibrationByController;
    CHECK(map.size() == 1);
    auto it = map.find("valid_arm:left");
    CHECK(it != map.end());
    CHECK(near(it->second.wristFromPanel.position.y, 0.10f));
    CHECK(near(it->second.wristFromPanel.position.z, 0.30f));
    CHECK(near(std::fabs(qDot(it->second.wristFromPanel.rotation, rawRot)), 1.0f));
  }

  // 4. clampWatchArmOffset allows free dragging at 0.25m and clamps 0.80m cleanly to 0.45m
  {
    const Quat rot = fromAxisAngle({0.0f, 0.0f, 1.0f}, 0.4f);
    const Pose arm25{{0.0f, 0.0f, 0.25f}, rot};
    auto ok25 = clampWatchArmOffset(arm25, 0.45f);
    CHECK(ok25.has_value());
    CHECK(near(length(ok25->position), 0.25f));
    CHECK(near(ok25->position.z, 0.25f));
    CHECK(near(std::fabs(qDot(ok25->rotation, rot)), 1.0f));

    const Pose arm80{{0.48f, 0.0f, 0.64f}, rot};  // length = 0.80m
    auto clamped = clampWatchArmOffset(arm80, 0.45f);
    CHECK(clamped.has_value());
    CHECK(near(length(clamped->position), 0.45f));
    CHECK(near(clamped->position.x, 0.27f));
    CHECK(near(clamped->position.z, 0.36f));
    CHECK(near(std::fabs(qDot(clamped->rotation, rot)), 1.0f));
  }
}

void testOscCodecBinaryFormatAndUtf8Limits() {
  using namespace wd::domain;

  // Exact binary layout of encodeOscChatboxInput("Hi", true, true):
  // 16B "/chatbox/input\0\0" + 8B ",sTT\0\0\0\0" + 4B "Hi\0\0" = 28 bytes.
  const auto hiPkt = encodeOscChatboxInput("Hi", true, true);
  const std::vector<std::uint8_t> expectedHi = {
      '/', 'c', 'h', 'a', 't', 'b', 'o', 'x', '/', 'i', 'n', 'p', 'u', 't', 0, 0,
      ',', 's', 'T', 'T', 0, 0, 0, 0,
      'H', 'i', 0, 0,
  };
  CHECK(hiPkt.size() == 28u);
  CHECK(hiPkt == expectedHi);

  // UTF-8 CJK + ",sTF" + 4-byte alignment.
  const std::string cjk = reinterpret_cast<const char*>(u8"你好VR");
  const auto cjkPkt = encodeOscChatboxInput(cjk, true, false);
  CHECK(cjkPkt.size() % 4u == 0u);
  CHECK(cjkPkt.size() == 16u + 8u + 12u);  // 8 bytes "你好VR" -> +4 null bytes = 12B.
  CHECK(cjkPkt[16] == ',' && cjkPkt[17] == 's' && cjkPkt[18] == 'T' && cjkPkt[19] == 'F');
  CHECK(cjkPkt[20] == 0 && cjkPkt[21] == 0 && cjkPkt[22] == 0 && cjkPkt[23] == 0);
  CHECK(std::string(reinterpret_cast<const char*>(cjkPkt.data() + 24), cjk.size()) == cjk);
  CHECK(cjkPkt[32] == 0 && cjkPkt[33] == 0 && cjkPkt[34] == 0 && cjkPkt[35] == 0);

  // Exact 20-byte /chatbox/typing packets.
  const auto typingOn = encodeOscChatboxTyping(true);
  const auto typingOff = encodeOscChatboxTyping(false);
  const std::vector<std::uint8_t> expectedTypingOn = {
      '/', 'c', 'h', 'a', 't', 'b', 'o', 'x', '/', 't', 'y', 'p', 'i', 'n', 'g', 0,
      ',', 'T', 0, 0,
  };
  const std::vector<std::uint8_t> expectedTypingOff = {
      '/', 'c', 'h', 'a', 't', 'b', 'o', 'x', '/', 't', 'y', 'p', 'i', 'n', 'g', 0,
      ',', 'F', 0, 0,
  };
  CHECK(typingOn.size() == 20u && typingOn == expectedTypingOn);
  CHECK(typingOff.size() == 20u && typingOff == expectedTypingOff);

  // 144 Unicode code point limit with multi-byte Chinese characters.
  std::string longCjk;
  for (int i = 0; i < 200; ++i) {
    longCjk += reinterpret_cast<const char*>(u8"你");
  }
  const std::string clampedCjk = clampVrcChatboxUtf8(longCjk);
  CHECK(countUtf8CodePoints(clampedCjk) == kVrcChatboxMaxCodePoints);
  CHECK(clampedCjk.size() == kVrcChatboxMaxCodePoints * 3u);
  CHECK(decodeUtf8ToUtf16(clampedCjk).ok());

  // 9-line limit + strip \r and embedded \0.
  std::string manyLines;
  for (int i = 1; i <= 12; ++i) {
    manyLines += "L" + std::to_string(i);
    if (i < 12) {
      manyLines.push_back('\r');
      manyLines.push_back('\0');
      manyLines.push_back('\n');
    }
  }
  const std::string clampedLines = clampVrcChatboxUtf8(manyLines);
  CHECK(clampedLines.find('\r') == std::string::npos);
  CHECK(clampedLines.find('\0') == std::string::npos);
  std::size_t nlCount = 0;
  for (char ch : clampedLines) {
    if (ch == '\n') ++nlCount;
  }
  CHECK(nlCount == kVrcChatboxMaxLines - 1u);
  CHECK(clampedLines == "L1\nL2\nL3\nL4\nL5\nL6\nL7\nL8\nL9");
}

void testKeyboardVrcOscModeDraftEditingAndIme() {
  using namespace wd::domain;

  KeyboardStateMachine kb;
  kb.setImeAvailable(true);
  kb.setImeSessionId(7);
  kb.setOutputTarget(KeyboardOutputTarget::VrcOsc);
  kb.show(std::nullopt, true);
  CHECK(kb.outputTarget() == KeyboardOutputTarget::VrcOsc);
  CHECK(kb.phase() == KeyboardPhase::Ready);

  // Typing Chinese forwards to Rime without a desktop FocusTicket.
  auto outN = kb.handleKey({KeyIntentKind::Char, "n"});
  CHECK(outN.forwardToIme);
  CHECK(kb.phase() == KeyboardPhase::Composing);

  ImeResult snap{};
  snap.imeSessionId = 7;
  snap.snapshot.compositionId = CompositionId{1};
  snap.snapshot.editSequence = 1;
  snap.snapshot.preeditUtf8 = "ni hao";
  snap.snapshot.candidates = {{reinterpret_cast<const char*>(u8"你好"), ""}};
  CHECK(!kb.onImeResult(snap).has_value());

  // Desktop focus changes / clearFocus do NOT disrupt VRC Composing state.
  kb.onFocusChanged(FocusTicket{FocusEpoch{2}, 500, 501, 88, 89, "other", false});
  CHECK(kb.phase() == KeyboardPhase::Composing);
  CHECK(kb.hasPendingComposition());
  kb.clearFocus();
  CHECK(kb.phase() == KeyboardPhase::Composing);

  // Rime commit inserts into VRC draft and emits VrcChatboxTyping(true), never Win32 UnicodeText.
  ImeResult commit{};
  commit.imeSessionId = 7;
  commit.commitId = CommitId{10};
  commit.commitUtf8 = reinterpret_cast<const char*>(u8"你好");
  commit.snapshot.compositionId = CompositionId{1};
  commit.snapshot.editSequence = 2;
  auto cmdCommit = kb.onImeResult(commit);
  CHECK(cmdCommit.has_value());
  CHECK(cmdCommit->kind == TextDispatchKind::VrcChatboxTyping);
  CHECK(cmdCommit->typingActive);
  CHECK(kb.vrcDraftUtf8() == reinterpret_cast<const char*>(u8"你好"));
  CHECK(kb.vrcCaretCodePoints() == 2u);

  // Switch to English and insert punctuation, ArrowLeft, mid-string insert, Backspace, Delete.
  auto toggleEn = kb.handleKey({KeyIntentKind::ToggleChinese});
  CHECK(!toggleEn.needModeSwitchConfirm);
  CHECK(!kb.chineseMode());

  auto outBang = kb.handleKey({KeyIntentKind::Char, "!"});
  CHECK(outBang.textCommands.size() == 1u &&
        outBang.textCommands[0].kind == TextDispatchKind::VrcChatboxTyping &&
        outBang.textCommands[0].typingActive);
  CHECK(kb.vrcDraftUtf8() == reinterpret_cast<const char*>(u8"你好!"));

  kb.handleKey({KeyIntentKind::ArrowLeft});  // caret = 2 (before '!')
  CHECK(kb.vrcCaretCodePoints() == 2u);
  kb.handleKey({KeyIntentKind::Char, "A"});
  kb.handleKey({KeyIntentKind::Char, "B"});
  CHECK(kb.vrcDraftUtf8() == reinterpret_cast<const char*>(u8"你好AB!"));
  CHECK(kb.vrcCaretCodePoints() == 4u);

  kb.handleKey({KeyIntentKind::Backspace});  // deletes 'B'
  CHECK(kb.vrcDraftUtf8() == reinterpret_cast<const char*>(u8"你好A!"));
  kb.handleKey({KeyIntentKind::Delete});  // deletes '!'
  CHECK(kb.vrcDraftUtf8() == reinterpret_cast<const char*>(u8"你好A"));

  // Enter emits VrcChatboxSend while preserving draft until onVrcSendCompleted(true).
  auto sendOut = kb.handleKey({KeyIntentKind::Enter});
  CHECK(sendOut.textCommands.size() == 1u);
  CHECK(sendOut.textCommands[0].kind == TextDispatchKind::VrcChatboxSend);
  CHECK(sendOut.textCommands[0].textUtf8 == reinterpret_cast<const char*>(u8"你好A"));
  CHECK(sendOut.textCommands[0].playNotificationSfx);
  CHECK(kb.vrcDraftUtf8() == reinterpret_cast<const char*>(u8"你好A"));

  kb.onVrcSendCompleted(true);
  CHECK(kb.vrcDraftUtf8().empty());
  CHECK(kb.vrcCaretCodePoints() == 0u);
  CHECK(kb.statusHint() == "vrc_chatbox_sent");

  // Enter on empty draft emits VrcChatboxSend with "" and playNotificationSfx == false.
  auto clearSend = kb.handleKey({KeyIntentKind::Enter});
  CHECK(clearSend.textCommands.size() == 1u);
  CHECK(clearSend.textCommands[0].kind == TextDispatchKind::VrcChatboxSend);
  CHECK(clearSend.textCommands[0].textUtf8.empty());
  CHECK(!clearSend.textCommands[0].playNotificationSfx);

  // 144-char limit beep.
  for (std::size_t i = 0; i < KeyboardStateMachine::kVrcDraftMaxCodePoints; ++i) {
    auto r = kb.handleKey({KeyIntentKind::Char, "x"});
    CHECK(!r.beepLimit);
  }
  CHECK(kb.vrcDraftCodePointCount() == KeyboardStateMachine::kVrcDraftMaxCodePoints);
  auto over = kb.handleKey({KeyIntentKind::Char, "y"});
  CHECK(over.beepLimit);
  CHECK(kb.statusHint() == "vrc_draft_limit_reached");
  CHECK(kb.vrcDraftCodePointCount() == KeyboardStateMachine::kVrcDraftMaxCodePoints);

  // Clear draft emits typing false.
  auto clr = kb.clearVrcDraft();
  CHECK(kb.vrcDraftUtf8().empty());
  CHECK(clr.textCommands.size() == 1u &&
        clr.textCommands[0].kind == TextDispatchKind::VrcChatboxTyping &&
        !clr.textCommands[0].typingActive);

  // Switching back to Desktop without a valid ticket transitions to AwaitTarget.
  kb.setOutputTarget(KeyboardOutputTarget::Desktop);
  CHECK(kb.phase() == KeyboardPhase::AwaitTarget);
}

void testVrcOscClientLoopbackSendAndRateLimit() {
  using namespace wd::app;
  using namespace wd::domain;
  using namespace wd::platform;

  WSADATA wsaData{};
  CHECK(WSAStartup(MAKEWORD(2, 2), &wsaData) == 0);

  SOCKET rxSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  CHECK(rxSock != INVALID_SOCKET);

  sockaddr_in bindAddr{};
  bindAddr.sin_family = AF_INET;
  bindAddr.sin_port = 0;
  inet_pton(AF_INET, "127.0.0.1", &bindAddr.sin_addr);
  CHECK(bind(rxSock, reinterpret_cast<const sockaddr*>(&bindAddr), sizeof(bindAddr)) == 0);

  sockaddr_in localAddr{};
  int localLen = sizeof(localAddr);
  CHECK(getsockname(rxSock, reinterpret_cast<sockaddr*>(&localAddr), &localLen) == 0);
  const std::uint16_t testPort = ntohs(localAddr.sin_port);
  CHECK(testPort >= 1024u);

  DWORD rxTimeoutMs = 500;
  setsockopt(rxSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rxTimeoutMs), sizeof(rxTimeoutMs));

  auto recvPacket = [rxSock]() -> std::vector<std::uint8_t> {
    std::vector<std::uint8_t> buf(512);
    sockaddr_in from{};
    int fromLen = sizeof(from);
    const int n = recvfrom(
        rxSock,
        reinterpret_cast<char*>(buf.data()),
        static_cast<int>(buf.size()),
        0,
        reinterpret_cast<sockaddr*>(&from),
        &fromLen);
    if (n <= 0) return {};
    buf.resize(static_cast<std::size_t>(n));
    return buf;
  };

  {
    VrcOscClient client;
    client.configure("127.0.0.1", testPort, false);
    const auto ep = client.activeEndpoint();
    CHECK(ep.host == "127.0.0.1" && ep.port == testPort && !ep.discoveredViaDnsSd);

    const std::string msg = reinterpret_cast<const char*>(u8"你好世界");
    const auto t0 = fromMilliseconds(10000);
    CHECK(client.sendChatboxInput(msg, true, true, t0) == VrcOscSendStatus::Sent);
    const auto got1 = recvPacket();
    CHECK(got1 == encodeOscChatboxInput(msg, true, true));

    // Rapid second send within 1200ms is rate-limited.
    CHECK(client.sendChatboxInput("fast", true, true, t0 + fromMilliseconds(500)) ==
          VrcOscSendStatus::RateLimited);
    CHECK(client.sendChatboxInput("ok", true, true, t0 + fromMilliseconds(1300)) ==
          VrcOscSendStatus::Sent);
    const auto got2 = recvPacket();
    CHECK(got2 == encodeOscChatboxInput("ok", true, true));

    // Typing indicator sends true immediately and auto-sends false after inactivity timeout.
    const auto tTyping = t0 + fromMilliseconds(2000);
    client.setTypingIndicator(true, tTyping);
    CHECK(recvPacket() == encodeOscChatboxTyping(true));

    client.tick(tTyping + fromMilliseconds(11000));
    CHECK(recvPacket() == encodeOscChatboxTyping(false));

    client.shutdown();
  }

  closesocket(rxSock);
  WSACleanup();
}

void testSettingsVrcOscPersistenceRoundTrip() {
  using namespace wd::app;
  using namespace wd::domain;

  const auto dir = makeUniqueTempDir("wd_vrc_osc_settings");
  const auto cfgPath = dir / "settings.json";
  wd::platform::JsonSettingsStore store(cfgPath);

  Settings s = makeDefaultSettings();
  s.keyboard.outputTarget = KeyboardOutputTarget::VrcOsc;
  s.keyboard.vrcOscHost = "127.0.0.2";
  s.keyboard.vrcOscPort = 9055;
  s.keyboard.vrcOscAutoDiscover = false;
  CHECK(store.save(s).ok());

  auto loaded = store.load();
  CHECK(loaded.ok());
  CHECK(loaded.value().schemaVersion == 1u);
  CHECK(loaded.value().keyboard.outputTarget == KeyboardOutputTarget::VrcOsc);
  CHECK(loaded.value().keyboard.vrcOscHost == "127.0.0.2");
  CHECK(loaded.value().keyboard.vrcOscPort == 9055u);
  CHECK(!loaded.value().keyboard.vrcOscAutoDiscover);

  // Clamping invalid port < 1024 and invalid host.
  Settings bad = makeDefaultSettings();
  bad.keyboard.vrcOscHost = "bad host";
  bad.keyboard.vrcOscPort = 80;
  bad = clampSettings(std::move(bad));
  CHECK(bad.keyboard.vrcOscHost == "127.0.0.1");
  CHECK(bad.keyboard.vrcOscPort == 9000u);

  // Backward-compatible load of old JSON missing VRC keys.
  const auto oldPath = dir / "old_settings.json";
  {
    std::ofstream ofs(oldPath, std::ios::binary | std::ios::trunc);
    ofs << R"({"schemaVersion":1,"keyboard":{"widthMeters":0.9,"language":"zh-Hans","schema":"wristdesk_pinyin","learnPersonalWords":false}})";
  }
  wd::platform::JsonSettingsStore oldStore(oldPath);
  auto oldLoaded = oldStore.load();
  CHECK(oldLoaded.ok());
  CHECK(oldLoaded.value().keyboard.outputTarget == KeyboardOutputTarget::Desktop);
  CHECK(oldLoaded.value().keyboard.vrcOscHost == "127.0.0.1");
  CHECK(oldLoaded.value().keyboard.vrcOscPort == 9000u);
  CHECK(oldLoaded.value().keyboard.vrcOscAutoDiscover);

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

void testKeyboardVrcOscLayoutAndHitTest() {
  using namespace wd::app;
  using namespace wd::domain;
  using namespace wd::ui;

  LayoutEngine engine;

  auto isInteractive = [](const LayoutItem& it) {
    return it.kind == ControlKind::Button ||
           it.kind == ControlKind::KeyButton ||
           it.kind == ControlKind::CandidateItem;
  };
  auto rectsOverlap = [](const RectF& a, const RectF& b) {
    return a.x < b.right() && a.right() > b.x && a.y < b.bottom() && a.bottom() > b.y;
  };
  auto findByAction = [](const PanelLayout& layout, ActionId action) -> const LayoutItem* {
    for (const auto& it : layout.items) {
      if (it.actionId == action) return &it;
    }
    return nullptr;
  };
  auto hitCenter = [](const PanelLayout& layout, const LayoutItem& it) {
    const Vec2 uv{
        (it.rect.x + it.rect.width * 0.5f) / layout.logicalSize.x,
        (it.rect.y + it.rect.height * 0.5f) / layout.logicalSize.y,
    };
    return hitTestLayout(layout, uv, 0.5f);
  };

  // Desktop keyboard layout
  KeyboardViewModel deskVm{};
  deskVm.outputTarget = KeyboardOutputTarget::Desktop;
  const PanelLayout deskLayout = engine.buildKeyboardLayout(deskVm, LayoutRevision{1});
  CHECK(deskLayout.logicalSize.x == 1200.0f);
  CHECK(deskLayout.logicalSize.y == 336.0f);
  CHECK(!deskLayout.vrcDraftRect.valid());
  CHECK(deskLayout.preeditRect.y == 16.0f);

  const LayoutItem* deskToggle = findByAction(deskLayout, ActionId::KbToggleOutputTarget);
  CHECK(deskToggle != nullptr);
  if (deskToggle) {
    CHECK(deskToggle->label == "输到桌面");
    auto h = hitCenter(deskLayout, *deskToggle);
    CHECK(h.has_value() && h->actionId == ActionId::KbToggleOutputTarget);
  }
  for (std::size_t i = 0; i < deskLayout.items.size(); ++i) {
    if (!isInteractive(deskLayout.items[i])) continue;
    for (std::size_t j = i + 1; j < deskLayout.items.size(); ++j) {
      if (!isInteractive(deskLayout.items[j])) continue;
      CHECK(!rectsOverlap(deskLayout.items[i].rect, deskLayout.items[j].rect));
    }
  }

  // VRC OSC keyboard layout
  KeyboardViewModel vrcVm{};
  vrcVm.outputTarget = KeyboardOutputTarget::VrcOsc;
  vrcVm.vrcDraftUtf8 = "你好VR";
  vrcVm.vrcCaretCodePoints = 4;
  vrcVm.vrcDraftCodePointCount = 4;
  const PanelLayout vrcLayout = engine.buildKeyboardLayout(vrcVm, LayoutRevision{2});
  CHECK(vrcLayout.logicalSize.x == 1200.0f);
  CHECK(vrcLayout.logicalSize.y == 396.0f);
  CHECK(vrcLayout.vrcDraftRect.valid());
  CHECK(vrcLayout.vrcDraftDisplayUtf8 == "你好VR|");
  CHECK(vrcLayout.preeditRect.y == 76.0f);

  const LayoutItem* vrcToggle = findByAction(vrcLayout, ActionId::KbToggleOutputTarget);
  const LayoutItem* vrcClear = findByAction(vrcLayout, ActionId::KbVrcClear);
  const LayoutItem* vrcSend = findByAction(vrcLayout, ActionId::KbVrcSend);
  CHECK(vrcToggle != nullptr);
  CHECK(vrcClear != nullptr);
  CHECK(vrcSend != nullptr);
  if (vrcToggle) {
    CHECK(vrcToggle->label == "VRC聊天");
    auto h = hitCenter(vrcLayout, *vrcToggle);
    CHECK(h.has_value() && h->actionId == ActionId::KbToggleOutputTarget);
  }
  if (vrcClear) {
    auto h = hitCenter(vrcLayout, *vrcClear);
    CHECK(h.has_value() && h->actionId == ActionId::KbVrcClear);
  }
  if (vrcSend) {
    auto h = hitCenter(vrcLayout, *vrcSend);
    CHECK(h.has_value() && h->actionId == ActionId::KbVrcSend);
  }
  for (std::size_t i = 0; i < vrcLayout.items.size(); ++i) {
    if (!isInteractive(vrcLayout.items[i])) continue;
    for (std::size_t j = i + 1; j < vrcLayout.items.size(); ++j) {
      if (!isInteractive(vrcLayout.items[j])) continue;
      CHECK(!rectsOverlap(vrcLayout.items[i].rect, vrcLayout.items[j].rect));
    }
  }

  // New Lucide icons exist
  CHECK(icons::findIcon("message-square") != nullptr);
  CHECK(icons::findIcon("send") != nullptr);

  // All 5 new VRC status hint translations are non-fallback Chinese strings
  const std::string fallback = translateStatusHint("__unknown_code__");
  const char* vrcCodes[] = {
      "vrc_chatbox_sent",
      "vrc_chatbox_cleared",
      "vrc_draft_limit_reached",
      "vrc_osc_rate_limited",
      "vrc_osc_send_failed",
  };
  for (const char* code : vrcCodes) {
    const std::string msg = translateStatusHint(code);
    CHECK(!msg.empty() && msg != fallback);
  }
}

void testTrilingualLocalizationAndSettingsLanguageSwitcher() {
  using namespace wd::domain;
  using namespace wd::app;
  using namespace wd::ui;

  // 1. clampSettings preserves zh-CN / zh-TW / en-US and resets unknown locales to zh-CN.
  {
    Settings s = makeDefaultSettings();
    s.locale = "zh-CN";
    CHECK(clampSettings(s).locale == "zh-CN");
    s.locale = "zh-TW";
    CHECK(clampSettings(s).locale == "zh-TW");
    s.locale = "en-US";
    CHECK(clampSettings(s).locale == "en-US");
    s.locale = "fr-FR";
    CHECK(clampSettings(s).locale == "zh-CN");
    s.locale = "";
    CHECK(clampSettings(s).locale == "zh-CN");
  }

  // 2. JsonSettingsStore saves and reloads zh-TW and en-US cleanly (schemaVersion == 1).
  {
    const auto tempDir = makeUniqueTempDir("wd_i18n_store");
    const auto settingsPath = tempDir / "settings.json";
    wd::platform::JsonSettingsStore store(settingsPath);

    Settings s = makeDefaultSettings();
    s.locale = "zh-TW";
    CHECK(store.save(s).ok());
    auto loadedTw = store.load();
    CHECK(loadedTw.ok());
    if (loadedTw) {
      CHECK(loadedTw.value().schemaVersion == 1);
      CHECK(loadedTw.value().locale == "zh-TW");
    }

    s.locale = "en-US";
    CHECK(store.save(s).ok());
    auto loadedEn = store.load();
    CHECK(loadedEn.ok());
    if (loadedEn) {
      CHECK(loadedEn.value().schemaVersion == 1);
      CHECK(loadedEn.value().locale == "en-US");
    }

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
  }

  // Helpers for overlap and hit-test checks.
  auto rectsOverlap = [](const RectF& a, const RectF& b) {
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
  };
  auto isInteractive = [](const LayoutItem& it) {
    return it.kind == ControlKind::Button || it.kind == ControlKind::KeyButton ||
           it.kind == ControlKind::CandidateItem || it.kind == ControlKind::GrabHandle;
  };
  auto checkNoOverlap = [&](const PanelLayout& layout, bool enabledOnly = false) {
    for (std::size_t i = 0; i < layout.items.size(); ++i) {
      if (!isInteractive(layout.items[i])) continue;
      if (enabledOnly && !layout.items[i].enabled) continue;
      for (std::size_t j = i + 1; j < layout.items.size(); ++j) {
        if (!isInteractive(layout.items[j])) continue;
        if (enabledOnly && !layout.items[j].enabled) continue;
        CHECK(!rectsOverlap(layout.items[i].rect, layout.items[j].rect));
      }
    }
  };
  auto findByAction = [](const PanelLayout& layout, ActionId id) -> const LayoutItem* {
    for (const auto& it : layout.items) {
      if (it.actionId == id) return &it;
    }
    return nullptr;
  };
  auto hitCenter = [](const PanelLayout& layout, const LayoutItem& it) {
    const Vec2 uv{
        (it.rect.x + it.rect.width * 0.5f) / layout.logicalSize.x,
        (it.rect.y + it.rect.height * 0.5f) / layout.logicalSize.y,
    };
    return hitTestLayout(layout, uv, 1.0f);
  };

  // 3. All panels produce distinct localized labels across zh-CN / zh-TW / en-US with zero overlaps.
  LayoutEngine engine;
  const char* locales[3] = {"zh-CN", "zh-TW", "en-US"};
  std::string watchDesktopLabels[3];
  std::string deskTouchLabels[3];
  std::string kbHideLabels[3];
  std::string kbVrcPlaceholder[3];
  std::string settingsHeaderLabels[3];
  std::string settingsSysTabLabels[3];
  std::string settingsPausedLabels[3];
  std::string settingsConfirmLabels[3];

  for (int li = 0; li < 3; ++li) {
    const std::string loc = locales[li];

    // Watch
    WatchViewModel wvm{};
    wvm.locale = loc;
    auto wl = engine.buildWatchLayout(wvm, LayoutRevision{1});
    checkNoOverlap(wl);
    auto* wDesk = findByAction(wl, ActionId::WatchToggleDesktop);
    CHECK(wDesk != nullptr);
    if (wDesk) watchDesktopLabels[li] = wDesk->label;

    // Desktop (normal Mouse mode so once-right-click is shown + preview mode)
    DesktopChromeViewModel dvm{};
    dvm.locale = loc;
    dvm.inputMode = InputMode::Mouse;
    dvm.monitorLabel = formatMonitorLabel(parseUiLocale(loc), 1);
    auto dl = engine.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    checkNoOverlap(dl);
    auto* dTouch = findByAction(dl, ActionId::SettingsInputTouch);
    CHECK(dTouch != nullptr);
    if (dTouch) deskTouchLabels[li] = dTouch->label;

    DesktopChromeViewModel pvm = dvm;
    pvm.isPreview = true;
    auto pl = engine.buildDesktopLayout(pvm, 1920, 1080, LayoutRevision{1});
    checkNoOverlap(pl);

    // Keyboard (Desktop mode)
    KeyboardViewModel kvm{};
    kvm.locale = loc;
    kvm.phase = KeyboardPhase::Ready;
    kvm.outputTarget = KeyboardOutputTarget::Desktop;
    auto kl = engine.buildKeyboardLayout(kvm, LayoutRevision{1});
    checkNoOverlap(kl);
    auto* kClose = findByAction(kl, ActionId::KbClose);
    CHECK(kClose != nullptr);
    if (kClose) kbHideLabels[li] = kClose->label;

    // Keyboard (VRC mode)
    KeyboardViewModel vkvm = kvm;
    vkvm.outputTarget = KeyboardOutputTarget::VrcOsc;
    auto vkl = engine.buildKeyboardLayout(vkvm, LayoutRevision{1});
    checkNoOverlap(vkl);
    kbVrcPlaceholder[li] = vkl.vrcDraftPlaceholderUtf8;

    // Settings (all 4 tabs)
    const SettingsTab tabs[4] = {
        SettingsTab::Wear, SettingsTab::Desktop, SettingsTab::Keyboard, SettingsTab::System};
    for (SettingsTab tab : tabs) {
      SettingsViewModel svm{};
      svm.locale = loc;
      svm.visible = true;
      svm.tab = tab;
      svm.registrationStatusText = "not_registered";
      auto sl = engine.buildSettingsLayout(svm, LayoutRevision{1});
      checkNoOverlap(sl);
      if (tab == SettingsTab::System) {
        settingsHeaderLabels[li] = sl.headerText;
        auto* sysTab = findByAction(sl, ActionId::SettingsTabSystem);
        CHECK(sysTab != nullptr);
        if (sysTab) settingsSysTabLabels[li] = sysTab->label;

        // 4. Verify hitting the 3 Language segments returns the exact ActionIds.
        auto* zhCnBtn = findByAction(sl, ActionId::SettingsLocaleZhCn);
        auto* zhTwBtn = findByAction(sl, ActionId::SettingsLocaleZhTw);
        auto* enUsBtn = findByAction(sl, ActionId::SettingsLocaleEnUs);
        CHECK(zhCnBtn != nullptr && zhTwBtn != nullptr && enUsBtn != nullptr);
        if (zhCnBtn) {
          CHECK(zhCnBtn->selected == (li == 0));
          auto h = hitCenter(sl, *zhCnBtn);
          CHECK(h.has_value() && h->actionId == ActionId::SettingsLocaleZhCn);
        }
        if (zhTwBtn) {
          CHECK(zhTwBtn->selected == (li == 1));
          auto h = hitCenter(sl, *zhTwBtn);
          CHECK(h.has_value() && h->actionId == ActionId::SettingsLocaleZhTw);
        }
        if (enUsBtn) {
          CHECK(enUsBtn->selected == (li == 2));
          auto h = hitCenter(sl, *enUsBtn);
          CHECK(h.has_value() && h->actionId == ActionId::SettingsLocaleEnUs);
        }
      }
    }

    // Settings paused view
    SettingsViewModel pausedVm{};
    pausedVm.locale = loc;
    pausedVm.suspended = true;
    auto pausedLayout = engine.buildSettingsLayout(pausedVm, LayoutRevision{1});
    checkNoOverlap(pausedLayout);
    settingsPausedLabels[li] = pausedLayout.headerText;

    // Settings confirm clear learn dialog
    SettingsViewModel confirmVm{};
    confirmVm.locale = loc;
    confirmVm.tab = SettingsTab::Keyboard;
    confirmVm.confirmClearLearnOpen = true;
    auto confirmLayout = engine.buildSettingsLayout(confirmVm, LayoutRevision{1});
    checkNoOverlap(confirmLayout, true);
    auto* confirmOk = findByAction(confirmLayout, ActionId::SettingsClearLearnData);
    CHECK(confirmOk != nullptr);
    if (confirmOk) settingsConfirmLabels[li] = confirmOk->label;
  }

  // Verify distinctness across all 3 locales
  CHECK(watchDesktopLabels[0] != watchDesktopLabels[1]);
  CHECK(watchDesktopLabels[1] != watchDesktopLabels[2]);
  CHECK(watchDesktopLabels[0] != watchDesktopLabels[2]);

  CHECK(deskTouchLabels[0] != deskTouchLabels[1]);
  CHECK(deskTouchLabels[1] != deskTouchLabels[2]);
  CHECK(deskTouchLabels[0] != deskTouchLabels[2]);

  CHECK(kbHideLabels[0] == "收起" && kbHideLabels[1] == "收起" && kbHideLabels[2] == "Hide");

  CHECK(kbVrcPlaceholder[0] != kbVrcPlaceholder[1]);
  CHECK(kbVrcPlaceholder[1] != kbVrcPlaceholder[2]);
  CHECK(kbVrcPlaceholder[0] != kbVrcPlaceholder[2]);

  CHECK(settingsHeaderLabels[0] != settingsHeaderLabels[1]);
  CHECK(settingsHeaderLabels[1] != settingsHeaderLabels[2]);
  CHECK(settingsHeaderLabels[0] != settingsHeaderLabels[2]);

  CHECK(settingsSysTabLabels[0] != settingsSysTabLabels[1]);
  CHECK(settingsSysTabLabels[1] != settingsSysTabLabels[2]);
  CHECK(settingsSysTabLabels[0] != settingsSysTabLabels[2]);

  CHECK(settingsPausedLabels[0] != settingsPausedLabels[1]);
  CHECK(settingsPausedLabels[1] != settingsPausedLabels[2]);
  CHECK(settingsPausedLabels[0] != settingsPausedLabels[2]);

  CHECK(settingsConfirmLabels[0] != settingsConfirmLabels[1]);
  CHECK(settingsConfirmLabels[1] != settingsConfirmLabels[2]);
  CHECK(settingsConfirmLabels[0] != settingsConfirmLabels[2]);

  // 5. translateStatusHint returns distinct non-fallback translations for zh-CN / zh-TW / en-US.
  const std::string fbCn = translateStatusHint("__unknown__", UiLocale::ZhCn);
  const std::string fbTw = translateStatusHint("__unknown__", UiLocale::ZhTw);
  const std::string fbEn = translateStatusHint("__unknown__", UiLocale::EnUs);
  CHECK(fbCn != fbTw && fbTw != fbEn && fbCn != fbEn);

  const char* sampleCodes[] = {
      "click_target_input",
      "touch.init_failed",
      "monitor_disconnected",
      "settings.save_failed",
      "vrc_chatbox_sent",
      "vrc_osc_send_failed",
  };
  for (const char* code : sampleCodes) {
    const std::string cn = translateStatusHint(code, UiLocale::ZhCn);
    const std::string tw = translateStatusHint(code, UiLocale::ZhTw);
    const std::string en = translateStatusHint(code, UiLocale::EnUs);
    CHECK(!cn.empty() && cn != fbCn);
    CHECK(!tw.empty() && tw != fbTw);
    CHECK(!en.empty() && en != fbEn);
    CHECK(cn != tw && tw != en && cn != en);
  }
}

void testSteamVrAppConfigStaleManifestDiscovery() {
  using namespace wd::platform;

  const auto root = makeUniqueTempDir("appcfg_repair");
  const auto oldDir = root / L"old_中文路径";
  const auto curDir = root / L"Program Files" / L"WristDesk";
  const auto devDir = root / L"dev";
  const auto thirdDir = root / L"VRCFaceTracking";
  const auto goneDir = root / L"deleted_old";

  std::error_code ec;
  std::filesystem::create_directories(oldDir, ec);
  std::filesystem::create_directories(curDir, ec);
  std::filesystem::create_directories(devDir, ec);
  std::filesystem::create_directories(thirdDir, ec);

  auto writeText = [](const std::filesystem::path& p, const std::string& content) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
  };

  const auto oldManifest = oldDir / L"wristdesk.vrmanifest";
  const auto curManifest = curDir / L"wristdesk.vrmanifest";
  const auto devManifest = devDir / L"wristdesk.vrmanifest";
  const auto thirdManifest = thirdDir / L"app.vrmanifest";
  const auto goneManifest = goneDir / L"wristdesk.vrmanifest";

  writeText(oldManifest, R"({"applications":[{"app_key":"org.wristdesk.overlay","binary_path_windows":"WristDesk.exe"}]})");
  writeText(curManifest, R"({"applications":[{"app_key":"org.wristdesk.overlay","binary_path_windows":"WristDesk.exe"}]})");
  writeText(devManifest, R"({"applications":[{"app_key":"org.wristdesk.dev","binary_path_windows":"WristDesk.exe"}]})");
  writeText(thirdManifest, R"({"applications":[{"app_key":"benaclejames.vrcfacetracking","binary_path_windows":"VRCFaceTracking.exe"}]})");

  auto escapeJson = [](const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
      if (c == '\\' || c == '"') out.push_back('\\');
      out.push_back(c);
    }
    return out;
  };

  const std::string oldUtf8 = wideToUtf8(oldManifest.wstring());
  const std::string curUtf8 = wideToUtf8(curManifest.wstring());
  const std::string devUtf8 = wideToUtf8(devManifest.wstring());
  const std::string thirdUtf8 = wideToUtf8(thirdManifest.wstring());
  const std::string goneUtf8 = wideToUtf8(goneManifest.wstring());

  const auto appCfgPath = root / L"appconfig.json";
  const std::string cfgJson =
      "{\n"
      "  \"manifest_paths\": [\n"
      "    \"" + escapeJson(thirdUtf8) + "\",\n"
      "    \"" + escapeJson(oldUtf8) + "\",\n"
      "    \"" + escapeJson(devUtf8) + "\",\n"
      "    \"" + escapeJson(goneUtf8) + "\",\n"
      "    \"" + escapeJson(curUtf8) + "\"\n"
      "  ]\n"
      "}\n";
  writeText(appCfgPath, cfgJson);

  // Repairing production org.wristdesk.overlay targeting curManifest:
  const auto prodMatches = findManifestEntriesInAppConfig(appCfgPath, curUtf8, "org.wristdesk.overlay");
  CHECK(prodMatches.staleManifestPaths.size() == 2);
  CHECK(prodMatches.matchingTargetPaths.size() == 1);
  if (prodMatches.staleManifestPaths.size() == 2) {
    CHECK(prodMatches.staleManifestPaths[0] == oldUtf8);
    CHECK(prodMatches.staleManifestPaths[1] == goneUtf8);
  }
  if (prodMatches.matchingTargetPaths.size() == 1) {
    CHECK(prodMatches.matchingTargetPaths[0] == curUtf8);
  }

  // Repairing org.wristdesk.dev must NEVER touch production, orphaned prod, or third-party manifests:
  const auto devMatches = findManifestEntriesInAppConfig(appCfgPath, devUtf8, "org.wristdesk.dev");
  CHECK(devMatches.staleManifestPaths.empty());
  CHECK(devMatches.matchingTargetPaths.size() == 1);

  // Verify vrappconfig autolaunch readback and full uninstall cleanup on disk:
  const auto vrAppDir = root / L"vrappconfig";
  std::filesystem::create_directories(vrAppDir, ec);
  const auto prodVrApp = vrAppDir / L"org.wristdesk.overlay.vrappconfig";
  const auto thirdVrApp = vrAppDir / L"benaclejames.vrcft.vrappconfig";
  writeText(prodVrApp, "{\n   \"autolaunch\" : true,\n   \"last_launch_time\" : \"0\"\n}\n");
  writeText(thirdVrApp, "{\n   \"autolaunch\" : true,\n   \"last_launch_time\" : \"0\"\n}\n");

  auto alTrue = readSteamVrAutoLaunchFromConfigDir(root, "org.wristdesk.overlay");
  CHECK(alTrue.has_value() && *alTrue == true);
  writeText(prodVrApp, "{\n   \"autolaunch\" : false,\n   \"last_launch_time\" : \"0\"\n}\n");
  auto alFalse = readSteamVrAutoLaunchFromConfigDir(root, "org.wristdesk.overlay");
  CHECK(alFalse.has_value() && *alFalse == false);
  CHECK(!readSteamVrAutoLaunchFromConfigDir(root, "org.wristdesk.nonexistent").has_value());

  // Run uninstall cleanup for org.wristdesk.overlay: must delete prodVrApp and strip prod/orphaned
  // manifests from appconfig.json while preserving third-party and dev entries!
  const bool cleaned = cleanupSteamVrRegistrationInConfigDir(root, curUtf8, "org.wristdesk.overlay");
  CHECK(cleaned);
  CHECK(!std::filesystem::exists(prodVrApp, ec));
  CHECK(std::filesystem::exists(thirdVrApp, ec));

  const auto afterCleanup = findManifestEntriesInAppConfig(appCfgPath, curUtf8, "org.wristdesk.overlay");
  CHECK(afterCleanup.staleManifestPaths.empty());
  CHECK(afterCleanup.matchingTargetPaths.empty());

  // Verify dev and third-party entries remain intact in appconfig.json:
  const auto afterDev = findManifestEntriesInAppConfig(appCfgPath, devUtf8, "org.wristdesk.dev");
  CHECK(afterDev.matchingTargetPaths.size() == 1);
  const auto afterThird = findManifestEntriesInAppConfig(appCfgPath, thirdUtf8, "benaclejames.vrcfacetracking");
  CHECK(afterThird.matchingTargetPaths.size() == 1);

  std::filesystem::remove_all(root, ec);
}

void testTextSelectCopyGestureAndHintBubble() {
  using namespace wd::domain;
  using namespace wd::ui;
  using namespace wd::app;

  // 1. Touch mode + Right A held -> MouseDrag primary with textSelectCopy=true, even if A releases early.
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.currentSourceEpoch = SourceEpoch{1};
    ctx.inputMode = InputMode::Touch;
    ctx.watchHand = Hand::Left;

    Hit deskHit{};
    deskHit.outcome = HitOutcome::Actionable;
    deskHit.panel = PanelKind::Desktop;
    deskHit.controlKind = ControlKind::DesktopContent;
    deskHit.panelUv = {0.25f, 0.40f};

    HandActionState left{Hand::Left, true, true};
    HandActionState right{Hand::Right, true, true};
    right.textSelectDown = true;
    right.selectDown = true;
    right.selectJustPressed = true;

    auto s1 = router.step(ctx, left, right, std::nullopt, deskHit);
    CHECK(s1.phase == PointerPhase::MouseDrag);
    CHECK(s1.commands.size() == 2);
    if (s1.commands.size() == 2) {
      CHECK(s1.commands[0].kind == InputCommandKind::MouseMove);
      CHECK(s1.commands[0].textSelectCopy);
      CHECK(s1.commands[1].kind == InputCommandKind::MouseButtonDown);
      CHECK(s1.commands[1].mouseButton == MouseButton::Primary);
      CHECK(s1.commands[1].textSelectCopy);
    }

    // Release Right A while still dragging with trigger: must remain text-select drag!
    right.textSelectDown = false;
    right.selectJustPressed = false;
    deskHit.panelUv = {0.60f, 0.40f};
    auto s2 = router.step(ctx, left, right, std::nullopt, deskHit);
    CHECK(s2.phase == PointerPhase::MouseDrag);
    CHECK(s2.commands.size() == 1 && s2.commands[0].kind == InputCommandKind::MouseMove);
    CHECK(s2.commands[0].textSelectCopy);

    // Release trigger: MouseButtonUp must carry textSelectCopy=true.
    right.selectDown = false;
    right.selectJustReleased = true;
    auto s3 = router.step(ctx, left, right, std::nullopt, deskHit);
    CHECK(s3.phase == PointerPhase::Idle);
    bool gotUpCopy = false;
    for (const auto& c : s3.commands) {
      if (c.kind == InputCommandKind::MouseButtonUp && c.textSelectCopy) gotUpCopy = true;
    }
    CHECK(gotUpCopy);

    // Subsequent normal drag in Touch mode (without Right A) must remain TouchContact.
    right.selectDown = true;
    right.selectJustPressed = true;
    right.selectJustReleased = false;
    auto s4 = router.step(ctx, left, right, std::nullopt, deskHit);
    CHECK(s4.phase == PointerPhase::TouchContact);
    CHECK(s4.commands.size() == 1 && s4.commands[0].kind == InputCommandKind::TouchDown);
  }

  // 2. Right A + Left trigger drag in Mouse mode also selects & copies; cancel suppresses copy.
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.currentSourceEpoch = SourceEpoch{2};
    ctx.inputMode = InputMode::Mouse;
    ctx.watchHand = Hand::Left;

    Hit deskHit{};
    deskHit.outcome = HitOutcome::Actionable;
    deskHit.panel = PanelKind::Desktop;
    deskHit.controlKind = ControlKind::DesktopContent;
    deskHit.panelUv = {0.30f, 0.30f};

    HandActionState left{Hand::Left, true, true};
    HandActionState right{Hand::Right, true, true};
    right.textSelectDown = true;
    left.selectDown = true;
    left.selectJustPressed = true;

    auto s1 = router.step(ctx, left, right, deskHit, std::nullopt);
    CHECK(s1.phase == PointerPhase::MouseDrag);
    CHECK(s1.ownerHand == Hand::Left);
    CHECK(s1.commands.size() == 2 && s1.commands[1].textSelectCopy);

    // Owner hand lost -> releaseAll MUST NOT request copy!
    left.poseValid = false;
    auto s2 = router.step(ctx, left, right, deskHit, std::nullopt);
    for (const auto& c : s2.commands) {
      CHECK(!c.textSelectCopy);
    }

    // Normal Mouse drag without Right A -> textSelectCopy=false.
    left.poseValid = true;
    left.selectDown = false;
    left.selectJustPressed = false;
    right.textSelectDown = false;
    router.step(ctx, left, right, deskHit, std::nullopt);
    right.selectDown = true;
    right.selectJustPressed = true;
    auto s3 = router.step(ctx, left, right, std::nullopt, deskHit);
    CHECK(s3.phase == PointerPhase::MouseDrag);
    CHECK(s3.commands.size() == 2 && !s3.commands[1].textSelectCopy);
  }

  // 3. LayoutEngine info toast bubble: non-interactive, stable signature, error takes precedence.
  {
    LayoutEngine eng;
    DesktopChromeViewModel dvm{};
    dvm.frameReady = true;
    dvm.locale = "zh-CN";
    auto baseLayout = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    const auto baseSig = computeInteractionSignature(baseLayout);

    dvm.infoToast = "text_select_hint";
    auto hintLayout = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    CHECK(computeInteractionSignature(hintLayout) == baseSig);
    bool foundHintToast = false;
    for (const auto& it : hintLayout.items) {
      if (it.style == ItemStyle::Toast) {
        foundHintToast = true;
        CHECK(it.kind == ControlKind::None);
        CHECK(it.iconName == "mouse-pointer-2");
        CHECK(it.label == translateStatusHint("text_select_hint", UiLocale::ZhCn));
      }
    }
    CHECK(foundHintToast);

    // Copied confirmation uses check icon + green color.
    dvm.infoToast = "text_copied_to_clipboard";
    auto copiedLayout = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    bool foundCopiedToast = false;
    for (const auto& it : copiedLayout.items) {
      if (it.style == ItemStyle::Toast) {
        foundCopiedToast = true;
        CHECK(it.iconName == "check");
        CHECK(it.fg.g > it.fg.r);
      }
    }
    CHECK(foundCopiedToast);

    // Error statusBanner overrides infoToast so two bubbles never overlap.
    dvm.statusBanner = "touch_down";
    auto errLayout = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    int toastCount = 0;
    for (const auto& it : errLayout.items) {
      if (it.style == ItemStyle::Toast) {
        ++toastCount;
        CHECK(it.iconName == "triangle-alert");
      }
    }
    CHECK(toastCount == 1);

    // Verify trilingual localization is distinct and non-empty.
    CHECK(translateStatusHint("text_select_hint", UiLocale::ZhCn) !=
          translateStatusHint("text_select_hint", UiLocale::EnUs));
    CHECK(translateStatusHint("text_select_hint", UiLocale::ZhCn) !=
          translateStatusHint("text_select_hint", UiLocale::ZhTw));
    CHECK(translateStatusHint("text_copied_to_clipboard", UiLocale::EnUs) == "Copied to clipboard");
    CHECK(translateStatusHint("pasted_from_clipboard", UiLocale::EnUs) == "Pasted");

    // Pasted confirmation uses check icon + green color.
    dvm.statusBanner.clear();
    dvm.infoToast = "pasted_from_clipboard";
    auto pastedLayout = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});
    bool foundPastedToast = false;
    for (const auto& it : pastedLayout.items) {
      if (it.style == ItemStyle::Toast) {
        foundPastedToast = true;
        CHECK(it.iconName == "check");
        CHECK(it.fg.g > it.fg.r);
      }
    }
    CHECK(foundPastedToast);
  }

  // 5. Copy & Paste ONLY work on the floating window (desktopIsPreview=false) with focus on DesktopContent.
  {
    PointerRouter router;
    PointerRouter::Context ctx{};
    ctx.desktopFrameReady = true;
    ctx.currentSourceEpoch = SourceEpoch{3};
    ctx.inputMode = InputMode::Mouse;
    ctx.allowPreviewInput = true;
    ctx.watchHand = Hand::Left;

    Hit deskHit{};
    deskHit.outcome = HitOutcome::Actionable;
    deskHit.panel = PanelKind::Desktop;
    deskHit.controlKind = ControlKind::DesktopContent;
    deskHit.panelUv = {0.50f, 0.50f};

    Hit kbHit{};
    kbHit.outcome = HitOutcome::Actionable;
    kbHit.panel = PanelKind::Keyboard;
    kbHit.controlKind = ControlKind::KeyButton;
    kbHit.panelUv = {0.50f, 0.50f};

    HandActionState left{Hand::Left, true, true};
    HandActionState right{Hand::Right, true, true};

    // Floating window + right focus on DesktopContent + Right B tap -> PasteShortcut (NOT right-click!).
    ctx.desktopIsPreview = false;
    right.secondaryDown = true;
    right.secondaryJustPressed = true;
    auto p1 = router.step(ctx, left, right, std::nullopt, deskHit);
    CHECK(p1.commands.size() == 1 && p1.commands[0].kind == InputCommandKind::PasteShortcut);
    CHECK(p1.phase == PointerPhase::Hover);

    // No focus on floating window -> Right B tap does NOT paste!
    auto p2 = router.step(ctx, left, right, std::nullopt, std::nullopt);
    for (const auto& c : p2.commands) CHECK(c.kind != InputCommandKind::PasteShortcut);

    // Right hand focused on Keyboard (even if left hand hovers Desktop) -> Right B tap does NOT paste!
    auto p3 = router.step(ctx, left, right, deskHit, kbHit);
    for (const auto& c : p3.commands) CHECK(c.kind != InputCommandKind::PasteShortcut);

    // Wrist preview (desktopIsPreview=true) -> Right B tap does NOT paste AND Right A drag does NOT copy!
    ctx.desktopIsPreview = true;
    auto p4 = router.step(ctx, left, right, std::nullopt, deskHit);
    for (const auto& c : p4.commands) CHECK(c.kind != InputCommandKind::PasteShortcut);

    right.secondaryDown = false;
    right.secondaryJustPressed = false;
    right.textSelectDown = true;
    right.selectDown = true;
    right.selectJustPressed = true;
    auto p5 = router.step(ctx, left, right, std::nullopt, deskHit);
    for (const auto& c : p5.commands) CHECK(!c.textSelectCopy);

    // Floating window + left focus on DesktopContent (right hand idle in space) + Right B tap -> PasteShortcut!
    ctx.desktopIsPreview = false;
    right.textSelectDown = false;
    right.selectDown = false;
    right.selectJustPressed = false;
    router.step(ctx, left, right, std::nullopt, std::nullopt);
    right.secondaryDown = true;
    right.secondaryJustPressed = true;
    auto p6 = router.step(ctx, left, right, deskHit, std::nullopt);
    CHECK(p6.commands.size() == 1 && p6.commands[0].kind == InputCommandKind::PasteShortcut);
  }
}

void testCtrlKeyEnterRawAndVoiceIsland() {
  using namespace wd::app;
  using namespace wd::domain;
  using namespace wd::ui;

  const FocusTicket t1{FocusEpoch{1}, 100, 101, 42, 43, "notepad", false};

  auto rectsOverlap = [](const RectF& a, const RectF& b) {
    return a.x < b.right() && a.right() > b.x && a.y < b.bottom() && a.bottom() > b.y;
  };
  auto findByAction = [](const PanelLayout& layout, ActionId action) -> const LayoutItem* {
    for (const auto& it : layout.items) {
      if (it.actionId == action) return &it;
    }
    return nullptr;
  };
  auto hitCenter = [](const PanelLayout& layout, const LayoutItem& it) {
    const Vec2 uv{
        (it.rect.x + it.rect.width * 0.5f) / layout.logicalSize.x,
        (it.rect.y + it.rect.height * 0.5f) / layout.logicalSize.y,
    };
    return hitTestLayout(layout, uv, 0.5f);
  };
  auto isInteractive = [](const LayoutItem& it) {
    return it.kind == ControlKind::Button ||
           it.kind == ControlKind::KeyButton ||
           it.kind == ControlKind::CandidateItem;
  };

  // Test 1: Two-state one-shot Ctrl modifier
  {
    KeyboardStateMachine kb;
    kb.show(t1, true);
    kb.setChineseModeDirect(true);

    // Toggle ON then OFF
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(!kb.ctrlArmed());

    // Ctrl + 'c' in Chinese mode emits VirtualKey 'C' with ctrlModifier and auto-disarms
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    auto outCtrlC = kb.handleKey({KeyIntentKind::Char, "c"});
    CHECK(!outCtrlC.forwardToIme);
    CHECK(outCtrlC.textCommands.size() == 1u);
    CHECK(outCtrlC.textCommands[0].kind == TextDispatchKind::VirtualKey);
    CHECK(outCtrlC.textCommands[0].vkCode == static_cast<std::uint16_t>('C'));
    CHECK(outCtrlC.textCommands[0].ctrlModifier);
    CHECK(!kb.ctrlArmed());

    // Ctrl + 'a' while composing pinyin "ni" clears composition and emits Ctrl+A
    kb.handleKey({KeyIntentKind::Char, "n"});
    kb.handleKey({KeyIntentKind::Char, "i"});
    ImeResult snap{};
    snap.snapshot.compositionId = CompositionId{1};
    snap.snapshot.editSequence = 1;
    snap.snapshot.preeditUtf8 = "ni";
    snap.snapshot.candidates = {{"你", ""}};
    CHECK(!kb.onImeResult(snap).has_value());
    CHECK(kb.hasPendingComposition());

    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    auto outCtrlA = kb.handleKey({KeyIntentKind::Char, "a"});
    CHECK(outCtrlA.clearImeComposition && !kb.hasPendingComposition());
    CHECK(kb.phase() == KeyboardPhase::Ready);
    CHECK(!outCtrlA.forwardToIme);
    CHECK(outCtrlA.textCommands.size() == 1u);
    CHECK(outCtrlA.textCommands[0].kind == TextDispatchKind::VirtualKey);
    CHECK(outCtrlA.textCommands[0].vkCode == static_cast<std::uint16_t>('A'));
    CHECK(outCtrlA.textCommands[0].ctrlModifier);
    CHECK(!kb.ctrlArmed());

    // Ctrl + ArrowLeft emits extended VK_LEFT (0x25) with ctrlModifier
    kb.handleKey({KeyIntentKind::CtrlToggle});
    auto outCtrlLeft = kb.handleKey({KeyIntentKind::ArrowLeft});
    CHECK(outCtrlLeft.textCommands.size() == 1u);
    CHECK(outCtrlLeft.textCommands[0].kind == TextDispatchKind::VirtualKey);
    CHECK(outCtrlLeft.textCommands[0].vkCode == 0x25u);
    CHECK(outCtrlLeft.textCommands[0].extendedKey);
    CHECK(outCtrlLeft.textCommands[0].ctrlModifier);
    CHECK(!kb.ctrlArmed());

    // Ctrl + Backspace in VRC OSC mode clears draft and resets ctrlArmed
    kb.setOutputTarget(KeyboardOutputTarget::VrcOsc);
    kb.setChineseModeDirect(false);
    for (char ch : std::string("hello")) {
      kb.handleKey({KeyIntentKind::Char, std::string(1, ch)});
    }
    CHECK(kb.vrcDraftUtf8() == "hello");
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    auto outCtrlBs = kb.handleKey({KeyIntentKind::Backspace});
    CHECK(kb.vrcDraftUtf8().empty());
    CHECK(outCtrlBs.textCommands.size() == 1u);
    CHECK(outCtrlBs.textCommands[0].kind == TextDispatchKind::VrcChatboxTyping);
    CHECK(!outCtrlBs.textCommands[0].typingActive);
    CHECK(!kb.ctrlArmed());

    // ctrlArmed resets on setOutputTarget(), clearFocus(), and hide()
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    kb.setOutputTarget(KeyboardOutputTarget::Desktop);
    CHECK(!kb.ctrlArmed());

    kb.setFocusTicket(t1);
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    kb.clearFocus();
    CHECK(!kb.ctrlArmed());

    kb.setFocusTicket(t1);
    kb.handleKey({KeyIntentKind::CtrlToggle});
    CHECK(kb.ctrlArmed());
    kb.hide();
    CHECK(!kb.ctrlArmed());
  }

  // Test 2: Enter while composing in Desktop and VRC OSC modes
  {
    KeyboardStateMachine kb;
    kb.show(t1, true);
    kb.setOutputTarget(KeyboardOutputTarget::Desktop);
    kb.setChineseModeDirect(true);

    for (char ch : std::string("hello")) {
      kb.handleKey({KeyIntentKind::Char, std::string(1, ch)});
    }
    ImeResult deskSnap{};
    deskSnap.snapshot.compositionId = CompositionId{10};
    deskSnap.snapshot.editSequence = 5;
    deskSnap.snapshot.preeditUtf8 = "he llo";
    deskSnap.snapshot.candidates = {{"喝", ""}};
    CHECK(!kb.onImeResult(deskSnap).has_value());
    CHECK(kb.hasPendingComposition());

    auto deskEnter = kb.handleKey({KeyIntentKind::Enter});
    CHECK(!deskEnter.forwardToIme && deskEnter.clearImeComposition);
    CHECK(!kb.hasPendingComposition() && kb.phase() == KeyboardPhase::Ready);
    CHECK(deskEnter.textCommands.size() == 1u);
    CHECK(deskEnter.textCommands[0].kind == TextDispatchKind::UnicodeText);
    CHECK(deskEnter.textCommands[0].textUtf8 == "hello");

    // VRC OSC mode: first Enter commits raw letters to draft; second Enter sends chatbox
    kb.setOutputTarget(KeyboardOutputTarget::VrcOsc);
    kb.setChineseModeDirect(true);
    for (char ch : std::string("vrchat")) {
      kb.handleKey({KeyIntentKind::Char, std::string(1, ch)});
    }
    ImeResult vrcSnap{};
    vrcSnap.snapshot.compositionId = CompositionId{11};
    vrcSnap.snapshot.editSequence = 6;
    vrcSnap.snapshot.preeditUtf8 = "vrchat";
    vrcSnap.snapshot.candidates = {{"无", ""}};
    CHECK(!kb.onImeResult(vrcSnap).has_value());
    CHECK(kb.hasPendingComposition());

    auto vrcEnter1 = kb.handleKey({KeyIntentKind::Enter});
    CHECK(!vrcEnter1.forwardToIme && vrcEnter1.clearImeComposition);
    CHECK(!kb.hasPendingComposition());
    CHECK(kb.vrcDraftUtf8() == "vrchat");
    CHECK(vrcEnter1.textCommands.size() == 1u);
    CHECK(vrcEnter1.textCommands[0].kind == TextDispatchKind::VrcChatboxTyping);
    CHECK(vrcEnter1.textCommands[0].typingActive);

    auto vrcEnter2 = kb.handleKey({KeyIntentKind::Enter});
    CHECK(vrcEnter2.textCommands.size() == 1u);
    CHECK(vrcEnter2.textCommands[0].kind == TextDispatchKind::VrcChatboxSend);
    CHECK(vrcEnter2.textCommands[0].textUtf8 == "vrchat");
    CHECK(vrcEnter2.textCommands[0].playNotificationSfx);
  }

  // Test 3: injectVoiceText
  {
    const std::string voiceSample = reinterpret_cast<const char*>(u8"你好 WristDesk！");

    KeyboardStateMachine kb;
    kb.setOutputTarget(KeyboardOutputTarget::Desktop);
    kb.show(t1, true);

    auto v1 = kb.injectVoiceText(voiceSample);
    CHECK(!v1.clearImeComposition);
    CHECK(v1.textCommands.size() == 1u);
    CHECK(v1.textCommands[0].kind == TextDispatchKind::UnicodeText);
    CHECK(v1.textCommands[0].textUtf8 == voiceSample);

    // Active pinyin composition cleared before committing voice text
    kb.setChineseModeDirect(true);
    kb.handleKey({KeyIntentKind::Char, "n"});
    kb.handleKey({KeyIntentKind::Char, "i"});
    ImeResult snap{};
    snap.snapshot.compositionId = CompositionId{20};
    snap.snapshot.editSequence = 1;
    snap.snapshot.preeditUtf8 = "ni";
    snap.snapshot.candidates = {{"你", ""}};
    CHECK(!kb.onImeResult(snap).has_value());
    CHECK(kb.hasPendingComposition());

    auto v2 = kb.injectVoiceText(voiceSample);
    CHECK(v2.clearImeComposition && !kb.hasPendingComposition());
    CHECK(kb.phase() == KeyboardPhase::Ready);
    CHECK(v2.textCommands.size() == 1u);
    CHECK(v2.textCommands[0].kind == TextDispatchKind::UnicodeText);
    CHECK(v2.textCommands[0].textUtf8 == voiceSample);

    // VRC OSC mode appends and enforces 144-codepoint clamp with beepLimit
    kb.setOutputTarget(KeyboardOutputTarget::VrcOsc);
    kb.show(std::nullopt, true);
    auto v3 = kb.injectVoiceText(voiceSample);
    CHECK(!v3.beepLimit);
    CHECK(v3.textCommands.size() == 1u);
    CHECK(v3.textCommands[0].kind == TextDispatchKind::VrcChatboxTyping);
    CHECK(v3.textCommands[0].typingActive);
    CHECK(kb.vrcDraftUtf8() == voiceSample);

    const std::string overflow(160u, 'z');
    auto v4 = kb.injectVoiceText(overflow);
    CHECK(v4.beepLimit);
    CHECK(kb.vrcDraftCodePointCount() == KeyboardStateMachine::kVrcDraftMaxCodePoints);
  }

  // Test 4: Keyboard Row 4 layout (Ctrl + Mic), VoiceIsland layout + hit-test, DynamicIslandTrack
  {
    LayoutEngine eng;

    // Desktop keyboard Row 4
    KeyboardViewModel deskVm{};
    deskVm.outputTarget = KeyboardOutputTarget::Desktop;
    const PanelLayout deskLayout = eng.buildKeyboardLayout(deskVm, LayoutRevision{1});
    const LayoutItem* ctrlItem = findByAction(deskLayout, ActionId::KbCtrlToggle);
    const LayoutItem* micItem = findByAction(deskLayout, ActionId::KbVoiceToggle);
    CHECK(ctrlItem != nullptr);
    CHECK(micItem != nullptr);
    const RectF expectedDeskMic = LayoutEngine::keyboardMicButtonRect(false);
    if (micItem) {
      CHECK(near(micItem->rect.x, expectedDeskMic.x));
      CHECK(near(micItem->rect.y, expectedDeskMic.y));
      CHECK(near(micItem->rect.width, expectedDeskMic.width));
      CHECK(near(micItem->rect.height, expectedDeskMic.height));
    }

    // All 37 KbKey indices (0..36) preserved
    std::vector<bool> seenKeys(37u, false);
    std::size_t keyCount = 0;
    for (const auto& it : deskLayout.items) {
      if (it.kind == ControlKind::KeyButton) {
        ++keyCount;
        CHECK(it.param < 37u);
        if (it.param < 37u) seenKeys[it.param] = true;
      }
    }
    CHECK(keyCount == 37u);
    for (bool seen : seenKeys) CHECK(seen);

    // Zero overlap on Row 4
    std::vector<LayoutItem> row4Items;
    for (const auto& it : deskLayout.items) {
      if (isInteractive(it) && it.rect.y >= 260.0f) {
        row4Items.push_back(it);
      }
    }
    for (std::size_t i = 0; i < row4Items.size(); ++i) {
      for (std::size_t j = i + 1; j < row4Items.size(); ++j) {
        CHECK(!rectsOverlap(row4Items[i].rect, row4Items[j].rect));
      }
    }

    // VoiceIsland compact mode
    VoiceIslandViewModel vvm{};
    vvm.visible = true;
    vvm.state = VoiceUiState::Listening;
    vvm.micPickerOpen = false;
    const PanelLayout compact = eng.buildVoiceIslandLayout(vvm, LayoutRevision{1});
    CHECK(compact.isDynamicIsland);
    CHECK(near(compact.logicalSize.y, LayoutEngine::kVoiceIslandCompactHeight));

    const LayoutItem* listenBtn = findByAction(compact, ActionId::VoiceToggleListen);
    const LayoutItem* micListBtn = findByAction(compact, ActionId::VoiceToggleMicList);
    const LayoutItem* bsBtn = findByAction(compact, ActionId::VoiceBackspace);
    const LayoutItem* closeBtn = findByAction(compact, ActionId::VoiceClose);
    CHECK(listenBtn != nullptr);
    CHECK(micListBtn != nullptr);
    CHECK(bsBtn != nullptr);
    CHECK(closeBtn != nullptr);
    if (bsBtn) {
      auto h = hitCenter(compact, *bsBtn);
      CHECK(h.has_value() && h->actionId == ActionId::VoiceBackspace);
    }
    if (micListBtn) {
      auto h = hitCenter(compact, *micListBtn);
      CHECK(h.has_value() && h->actionId == ActionId::VoiceToggleMicList);
    }

    // VoiceIsland expanded mic-picker mode (3 devices)
    vvm.micPickerOpen = true;
    vvm.devices = {
        {"mic-0", "Default Mic", true, true},
        {"mic-1", "Valve Index Mic", false, false},
        {"mic-2", "USB Condenser", false, false},
    };
    const PanelLayout expanded = eng.buildVoiceIslandLayout(vvm, LayoutRevision{2});
    CHECK(expanded.isDynamicIsland);
    CHECK(expanded.logicalSize.y > compact.logicalSize.y);
    const LayoutItem* sel0 = findByAction(expanded, ActionId::VoiceSelectMic0);
    const LayoutItem* sel1 = findByAction(expanded, ActionId::VoiceSelectMic1);
    const LayoutItem* sel2 = findByAction(expanded, ActionId::VoiceSelectMic2);
    CHECK(sel0 != nullptr);
    CHECK(sel1 != nullptr);
    CHECK(sel2 != nullptr);
    if (sel1) {
      auto h = hitCenter(expanded, *sel1);
      CHECK(h.has_value() && h->actionId == ActionId::VoiceSelectMic1);
    }

    // VoiceIsland ModelMissing state shows VoiceDownloadModel
    VoiceIslandViewModel missingVm{};
    missingVm.visible = true;
    missingVm.state = VoiceUiState::ModelMissing;
    missingVm.micPickerOpen = false;
    const PanelLayout missing = eng.buildVoiceIslandLayout(missingVm, LayoutRevision{3});
    CHECK(missing.isDynamicIsland);
    CHECK(findByAction(missing, ActionId::VoiceDownloadModel) != nullptr);

    // DynamicIslandTrack smooth open and clean close
    DynamicIslandTrack track;
    CHECK(!track.isVisible() && !track.isActive() && track.progress() == 0.0f);
    track.open();
    CHECK(track.isVisible() && track.isActive());
    CHECK(track.advance(0.016));
    const float midProgress = track.progress();
    CHECK(midProgress > 0.0f);
    for (int i = 0; i < 60; ++i) {
      track.advance(0.016);
    }
    CHECK(track.isVisible());
    CHECK(!track.isActive());
    CHECK(near(track.progress(), 1.0f, 1e-3f));

    track.close();
    CHECK(track.isActive());
    for (int i = 0; i < 30; ++i) {
      track.advance(0.016);
    }
    CHECK(!track.isVisible());
    CHECK(!track.isActive());
    CHECK(track.progress() == 0.0f);
  }

  // Test 5: Settings round-trip for voiceMicDeviceId
  {
    const auto tmpDir = makeUniqueTempDir("wristdesk_voice_mic");
    const auto cfgPath = tmpDir / "settings.json";
    wd::platform::JsonSettingsStore store(cfgPath);

    Settings s = makeDefaultSettings();
    s.keyboard.voiceMicDeviceId = "{0.0.1.00000000}.{12345678-1234-1234-1234-1234567890ab}";
    CHECK(store.save(s).ok());
    auto loaded = store.load();
    CHECK(loaded.ok());
    CHECK(loaded.value().keyboard.voiceMicDeviceId == s.keyboard.voiceMicDeviceId);

    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
  }
}

}  // namespace

int main() {
  testPoseMathAndRayPlane();
  testGrabAndHysteresis();
  testDesktopMappingMultiMonitor();
  testPointerRouterInvariants();
  testKeyboardAndUtf8();
  testLayoutAndSettingsAndMetrics();
  testAuditRegressions();
  testU5MotionSystem();
  testGripGrabAndDraggableGlow();
  testSceneBlockTouchScrollAndWatchClamp();
  testLastActiveHandAndDualCursorArbitration();
  testScreenFrontNormalPushPull();
  testCustomDesktopFpsAndResolution();
  testWristPreviewCalibrationPersistenceAndFreeArmClamp();
  testOscCodecBinaryFormatAndUtf8Limits();
  testKeyboardVrcOscModeDraftEditingAndIme();
  testVrcOscClientLoopbackSendAndRateLimit();
  testSettingsVrcOscPersistenceRoundTrip();
  testKeyboardVrcOscLayoutAndHitTest();
  testTrilingualLocalizationAndSettingsLanguageSwitcher();
  testSteamVrAppConfigStaleManifestDiscovery();
  testTextSelectCopyGestureAndHintBubble();
  testCtrlKeyEnterRawAndVoiceIsland();

  std::cout << "Unit tests finished: passed=" << g_passed << " failed=" << g_failed << "\n";
  return g_failed == 0 ? 0 : 1;
}
