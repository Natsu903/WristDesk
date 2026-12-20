#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "application/ports.hpp"
#include "domain/input_state.hpp"
#include "domain/keyboard_state.hpp"
#include "platform/graphics/d3d11_renderer.hpp"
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

#define CHECK(cond) check((cond), #cond, __LINE__)

class FakeInputBackend final : public wd::app::IInputBackend {
 public:
  wd::domain::InputMode mode() const override { return mode_; }
  wd::domain::VoidResult ensureInitialized() override {
    if (failInit) return wd::domain::Error::make(wd::domain::ErrorDomain::Input, "fake.init_fail");
    return wd::domain::okVoid();
  }
  wd::domain::InputReceipt touchDown(std::int32_t x, std::int32_t y) override {
    events.push_back("touch_down:" + std::to_string(x) + "," + std::to_string(y));
    ledger.recordTouchDown(1, x, y);
    return {1, 1};
  }
  wd::domain::InputReceipt touchMove(std::int32_t x, std::int32_t y) override {
    events.push_back("touch_move:" + std::to_string(x) + "," + std::to_string(y));
    ledger.recordTouchUpdate(x, y);
    return {1, 1};
  }
  wd::domain::InputReceipt touchUp(std::int32_t x, std::int32_t y) override {
    events.push_back("touch_up:" + std::to_string(x) + "," + std::to_string(y));
    ledger.clearTouch();
    return {1, 1};
  }
  wd::domain::InputReceipt touchCancel(std::int32_t x, std::int32_t y) override {
    events.push_back("touch_cancel:" + std::to_string(x) + "," + std::to_string(y));
    ledger.clearTouch();
    return {1, 1};
  }
  wd::domain::InputReceipt mouseMove(std::int32_t x, std::int32_t y) override {
    events.push_back("mouse_move:" + std::to_string(x) + "," + std::to_string(y));
    return {1, 1};
  }
  wd::domain::InputReceipt mouseButtonDown(wd::domain::MouseButton b) override {
    events.push_back(b == wd::domain::MouseButton::Primary ? "mouse_down_p" : "mouse_down_s");
    ledger.recordMouseDown(b);
    return {1, 1};
  }
  wd::domain::InputReceipt mouseButtonUp(wd::domain::MouseButton b) override {
    events.push_back(b == wd::domain::MouseButton::Primary ? "mouse_up_p" : "mouse_up_s");
    ledger.clearMouse(b);
    return {1, 1};
  }
  wd::domain::InputReceipt mouseWheel(std::int32_t d) override {
    events.push_back("mouse_wheel:" + std::to_string(d));
    return {1, 1};
  }
  wd::domain::InputReceipt tick(wd::domain::TimePoint) override { return {}; }
  wd::domain::InputReceipt releaseAll(const std::string& reason) override {
    events.push_back("release_all:" + reason);
    if (ledger.touchActive()) ledger.clearTouch();
    if (ledger.mousePrimaryDown()) ledger.clearMouse(wd::domain::MouseButton::Primary);
    if (ledger.mouseSecondaryDown()) ledger.clearMouse(wd::domain::MouseButton::Secondary);
    return {1, 1};
  }
  bool isLedgerEmpty() const override { return ledger.isEmpty(); }

  wd::domain::InputMode mode_{wd::domain::InputMode::Touch};
  wd::domain::InputLedger ledger{};
  bool failInit{false};
  std::vector<std::string> events;
};

class FakePinyinEngine final : public wd::app::IPinyinEngine {
 public:
  wd::domain::VoidResult initialize(const std::string&, const std::string&, const std::string&, bool) override {
    ready = !failInit;
    return ready ? wd::domain::okVoid()
                 : wd::domain::Error::make(wd::domain::ErrorDomain::Ime, "fake.ime_fail");
  }
  void shutdown() override { ready = false; }
  bool isAvailable() const override { return ready; }
  std::string engineVersion() const override { return "fake-1.0"; }
  wd::domain::ImeResult processIntent(const wd::domain::KeyIntent& intent) override {
    wd::domain::ImeResult res{};
    if (intent.kind == wd::domain::KeyIntentKind::Char) {
      buf += intent.textUtf8;
      res.snapshot.compositionId = cid;
      res.snapshot.editSequence = ++seq;
      res.snapshot.preeditUtf8 = buf;
      res.snapshot.candidates = {{"你好", ""}, {"泥嚎", ""}};
    } else if (intent.kind == wd::domain::KeyIntentKind::SelectCandidate && !buf.empty()) {
      res.commitUtf8 = (intent.candidateIndex == 0) ? "你好" : "泥嚎";
      res.commitId = nextCommit;
      nextCommit = nextCommit.next();
      buf.clear();
      // Tag the committing result with the active compositionId BEFORE advancing (matches RimeEngine!).
      res.snapshot.compositionId = cid;
      res.snapshot.editSequence = ++seq;
      cid = cid.next();
    }
    return res;
  }
  void clearComposition() override { buf.clear(); }
  wd::domain::VoidResult clearUserData(const std::string&) override { return wd::domain::okVoid(); }

  bool ready{false};
  bool failInit{false};
  std::string buf;
  wd::domain::CompositionId cid{1};
  std::uint64_t seq{0};
  wd::domain::CommitId nextCommit{1};
};

void testFrameLeaseRaiiContract() {
  int releaseCount = 0;
  {
    wd::app::FrameLease lease{};
    lease.frameId = wd::domain::FrameId{1};
    lease.width = 1920;
    lease.height = 1080;
    lease.releaseFn = [&]() { ++releaseCount; };
    wd::app::FrameLease moved = std::move(lease);
    CHECK(releaseCount == 0);
    CHECK(!lease.releaseFn);
  }
  CHECK(releaseCount == 1);
}

void testPointerToFakeBackendReplay() {
  using namespace wd::domain;
  FakeInputBackend backend;
  PointerRouter router;
  PointerRouter::Context ctx{};
  ctx.desktopFrameReady = true;
  ctx.currentSourceEpoch = SourceEpoch{1};
  ctx.watchHand = Hand::Left;

  Hit deskHit{};
  deskHit.outcome = HitOutcome::Actionable;
  deskHit.panel = PanelKind::Desktop;
  deskHit.controlKind = ControlKind::DesktopContent;
  deskHit.panelUv = {0.5f, 0.5f};

  HandActionState left{Hand::Left, true, true};
  HandActionState right{Hand::Right, true, true};

  // Press -> Move -> Owner hand lost -> ledger MUST be empty!
  right.selectDown = true; right.selectJustPressed = true;
  auto s1 = router.step(ctx, left, right, std::nullopt, deskHit);
  for (const auto& c : s1.commands) {
    if (c.kind == InputCommandKind::TouchDown) backend.touchDown(100, 100);
  }
  CHECK(!backend.isLedgerEmpty());

  right.selectJustPressed = false;
  right.poseValid = false;
  auto s2 = router.step(ctx, left, right, std::nullopt, deskHit);
  for (const auto& c : s2.commands) {
    if (c.kind == InputCommandKind::TouchCancel) backend.touchCancel(100, 100);
    if (c.kind == InputCommandKind::ReleaseAll) backend.releaseAll(c.reason);
  }
  CHECK(backend.isLedgerEmpty());
}

void testKeyboardToFakeImeReplay() {
  using namespace wd::domain;
  FakePinyinEngine ime;
  CHECK(ime.initialize("", "", "wristdesk_pinyin", false).ok());

  KeyboardStateMachine kb;
  FocusTicket t{FocusEpoch{1}, 10, 11, 100, 101, "notepad", false};
  kb.show(t, ime.isAvailable());

  for (char c : std::string("nihao")) {
    auto out = kb.handleKey({KeyIntentKind::Char, std::string(1, c)});
    CHECK(out.forwardToIme);
    auto r = ime.processIntent(out.imeIntent);
    CHECK(!kb.onImeResult(r).has_value());
  }
  CHECK(kb.phase() == KeyboardPhase::Composing);
  CHECK(kb.snapshot().candidates.size() == 2);

  KeyIntent sel{};
  sel.kind = KeyIntentKind::SelectCandidate;
  sel.candidateIndex = 0;
  sel.expectedPage = 0;
  sel.expectedEditSeq = kb.snapshot().editSequence;
  auto outSel = kb.handleKey(sel);
  CHECK(outSel.forwardToIme);
  auto rCommit = ime.processIntent(outSel.imeIntent);
  auto cmd = kb.onImeResult(rCommit);
  CHECK(cmd.has_value() && cmd->textUtf8 == "你好");
  CHECK(kb.phase() == KeyboardPhase::Ready);
}

void testCoplanarPriorityHitTest() {
  using namespace wd::ui;
  using namespace wd::domain;
  LayoutEngine eng;
  wd::app::DesktopChromeViewModel dvm{};
  dvm.frameReady = true;
  auto desk = eng.buildDesktopLayout(dvm, 1920, 1080, LayoutRevision{1});

  wd::app::KeyboardViewModel kvm{};
  kvm.phase = KeyboardPhase::Ready;
  auto kb = eng.buildKeyboardLayout(kvm, LayoutRevision{1});

  // Coplanar desktop & keyboard at z=-1: keyboard (priority 40) must beat desktop (priority 10).
  Pose p{{0, 0, -1}, Quat::identity()};
  std::vector<PanelHitCandidate> panels{
      {&desk, p, 1.0f, 0.6f, 10},
      {&kb, p, 0.85f, 0.25f, 40},
  };
  Ray r{{0, 0, 0}, {0, 0, -1}};
  auto hit = hitTestPanels(panels, r);
  CHECK(hit.has_value() && hit->panel == PanelKind::Keyboard);
}

static int g_skipped = 0;

void testStaticDesktopRetentionR03() {
  // Exact replay of Audit E10 / B02 + Q04 oversized pool texture UV clamping:
  // 1. Render test card #7 into desktop with valid FrameLease (epoch 1)
  // 2. Re-compose desktop with Mode=Mouse and latestFrame=nullptr (toolbar-only refresh)
  // 3. Read back all 4 quadrant RGB samples: MUST remain test card colors (NOT dark #091320 placeholder!)
  // 4. Epoch 2 MUST NOT reuse epoch 1 cache!
  // 5. Oversized pool surface (1536x864) with contentSize (1280x720) MUST NOT leak garbage border pixels!
  wd::platform::D3D11Renderer gfx;
  if (!gfx.initialize(std::nullopt)) {
    ++g_skipped;
    std::cout << "SKIP R03 D3D11 test (no GPU device)\n";
    return;
  }

  auto card = gfx.renderTestCard(1280, 720, 7);
  CHECK(card.ok());
  if (!card.ok()) return;

  wd::ui::LayoutEngine eng;
  wd::app::DesktopChromeViewModel dvm{};
  dvm.frameReady = true;
  auto layoutTouch = eng.buildDesktopLayout(dvm, 1280, 720, wd::domain::LayoutRevision{1});
  dvm.inputMode = wd::domain::InputMode::Mouse;
  auto layoutMouse = eng.buildDesktopLayout(dvm, 1280, 720, wd::domain::LayoutRevision{2});

  wd::app::FrameLease lease{};
  lease.frameId = wd::domain::FrameId{7};
  lease.sourceEpoch = wd::domain::SourceEpoch{1};
  lease.width = 1280;
  lease.height = 720;
  lease.nativeSurface = card.value().texture;

  std::optional<double> gpuMs;
  auto s1 = gfx.composeDesktop(&lease, wd::domain::SourceEpoch{1}, layoutTouch, 1280, 773, false, gpuMs);
  CHECK(s1.ok());
  CHECK(gfx.hasValidDesktopCache(wd::domain::SourceEpoch{1}));

  // Toolbar-only refresh with NO new frame
  auto s2 = gfx.composeDesktop(nullptr, wd::domain::SourceEpoch{1}, layoutMouse, 1280, 773, false, gpuMs);
  CHECK(s2.ok());
  CHECK(gfx.hasValidDesktopCache(wd::domain::SourceEpoch{1}));

  // Read back pixel samples via staging texture (test-only!)
  D3D11_TEXTURE2D_DESC td{};
  s2.value().texture->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
  CHECK(SUCCEEDED(gfx.d3dDevice()->CreateTexture2D(&td, nullptr, &staging)));
  if (staging) {
    gfx.d3dContext()->CopyResource(staging.Get(), s2.value().texture);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (SUCCEEDED(gfx.d3dContext()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
      auto sample = [&](int x, int y) {
        const auto* row = static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch;
        return std::tuple<int, int, int>{row[x * 4 + 2], row[x * 4 + 1], row[x * 4 + 0]};  // RGB from BGRA
      };
      auto [r0, g0, b0] = sample(240, 222);  // Red quadrant
      auto [r1, g1, b1] = sample(1010, 222); // Green quadrant
      auto [r2, g2, b2] = sample(240, 570);  // Blue quadrant
      auto [r3, g3, b3] = sample(1010, 570); // Yellow quadrant
      CHECK(r0 > 150 && g0 < 100 && b0 < 100);
      CHECK(g1 > 120 && r1 < 100);
      CHECK(b2 > 150 && r2 < 100);
      CHECK(r3 > 150 && g3 > 140 && b3 < 100);
      gfx.d3dContext()->Unmap(staging.Get(), 0);
    }
  }

  // Epoch 2 MUST NOT reuse epoch 1 cache!
  CHECK(!gfx.hasValidDesktopCache(wd::domain::SourceEpoch{2}));

  // Q04: Oversized pool texture (1536x864) holding 1280x720 valid content (magenta in padding margin)
  {
    D3D11_TEXTURE2D_DESC pd{};
    pd.Width = 1536;
    pd.Height = 864;
    pd.MipLevels = 1;
    pd.ArraySize = 1;
    pd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    pd.SampleDesc.Count = 1;
    pd.Usage = D3D11_USAGE_DEFAULT;
    pd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<std::uint8_t> pixels(1536 * 864 * 4, 0);
    for (int y = 0; y < 864; ++y) {
      for (int x = 0; x < 1536; ++x) {
        auto* p = &pixels[(static_cast<std::size_t>(y) * 1536 + x) * 4];
        if (x < 1280 && y < 720) {
          p[0] = 200; p[1] = 180; p[2] = 20; p[3] = 255;  // Teal/cyan valid region (BGR)
        } else {
          p[0] = 255; p[1] = 0; p[2] = 255; p[3] = 255;   // Magenta padding garbage
        }
      }
    }
    D3D11_SUBRESOURCE_DATA initData{pixels.data(), 1536 * 4, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> poolTex;
    CHECK(SUCCEEDED(gfx.d3dDevice()->CreateTexture2D(&pd, &initData, &poolTex)));
    if (poolTex) {
      wd::app::FrameLease pl{};
      pl.frameId = wd::domain::FrameId{99};
      pl.sourceEpoch = wd::domain::SourceEpoch{3};
      pl.width = 1280;
      pl.height = 720;
      pl.nativeSurface = poolTex.Get();
      auto sp = gfx.composeDesktop(&pl, wd::domain::SourceEpoch{3}, layoutTouch, 1280, 773, false, gpuMs);
      CHECK(sp.ok());
      if (sp.ok()) {
        D3D11_TEXTURE2D_DESC sd{};
        sp.value().texture->GetDesc(&sd);
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> st;
        if (SUCCEEDED(gfx.d3dDevice()->CreateTexture2D(&sd, nullptr, &st))) {
          gfx.d3dContext()->CopyResource(st.Get(), sp.value().texture);
          D3D11_MAPPED_SUBRESOURCE m{};
          if (SUCCEEDED(gfx.d3dContext()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) {
            // Check right edge inside valid content rect (x=1250, y=400) -> MUST NOT be magenta!
            const auto* row = static_cast<const std::uint8_t*>(m.pData) + 400 * m.RowPitch;
            const int r = row[1250 * 4 + 2];
            const int g = row[1250 * 4 + 1];
            const int b = row[1250 * 4 + 0];
            CHECK(g > 120 && r < 80 && b > 140);
            gfx.d3dContext()->Unmap(st.Get(), 0);
          }
        }
      }
    }
  }
  gfx.shutdown();
}

}  // namespace

int main() {
  testFrameLeaseRaiiContract();
  testPointerToFakeBackendReplay();
  testKeyboardToFakeImeReplay();
  testCoplanarPriorityHitTest();
  testStaticDesktopRetentionR03();
  std::cout << "Contract tests finished: passed=" << g_passed
            << " skipped=" << g_skipped
            << " failed=" << g_failed << "\n";
  return g_failed == 0 ? 0 : 1;
}
