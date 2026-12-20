// WristDeskSpikes: P0-A..E non-destructive verification CLI harness (spec Ch. 18 P0).
// Exit codes (audit 7.1 / E04):
//   0 = all automatable checks requested passed
//   1 = invalid usage
//   2 = OpenVR runtime unavailable / init failed
//   3 = D3D11 / D2D / DWrite init or render failed
//   4 = WGC unsupported
//   5 = librime init or corpus mismatch
//   6 = overlay create or texture submit failed

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winrt/base.h>

#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "platform/capture/wgc_capture.hpp"
#include "platform/graphics/d3d11_renderer.hpp"
#include "platform/ime/rime_engine.hpp"
#include "platform/openvr/openvr_backend.hpp"
#include "platform/win32/win32_utils.hpp"

namespace {

int runProbe() {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  std::cout << "=== WristDesk P0 Environment Probe ===\n";

  wd::platform::Win32MonitorCatalog cat;
  const auto mons = cat.enumerate();
  std::cout << "Monitors detected: " << mons.size() << "\n";
  for (const auto& m : mons) {
    std::cout << "  " << m.friendlyName << (m.isPrimary ? " [PRIMARY]" : "")
              << " bounds=[" << m.boundsPx.left << "," << m.boundsPx.top
              << "," << m.boundsPx.right << "," << m.boundsPx.bottom << ")"
              << " dpi=" << m.dpiX << "x" << m.dpiY
              << " hdr=" << (m.isHdr ? "YES" : "NO")
              << " luid=0x" << std::hex << m.adapterLuid << std::dec << "\n";
  }

  const bool wgcOk = wd::platform::WgcCaptureSource::isSupported();
  std::cout << "WGC IsSupported: " << (wgcOk ? "YES" : "NO") << "\n";

  int exitCode = 0;
  if (!wgcOk) exitCode = 4;

  wd::platform::OpenVrSession vr;
  auto vrRes = vr.initialize();
  if (vrRes) {
    auto idx = vr.getRecommendedAdapterIndex();
    std::cout << "SteamVR VR_Init(Overlay): OK, epoch=" << vr.runtimeEpoch().value
              << ", recommendedDXGIAdapter=" << (idx ? std::to_string(*idx) : "none") << "\n";
    auto poses = vr.samplePoses();
    std::cout << "  HMD valid=" << poses.hmdValid << " refreshHz=" << poses.hmdRefreshHz << "\n";
    std::cout << "  Left connected=" << poses.leftConnected << " poseValid=" << poses.leftPoseValid
              << " type=" << poses.leftControllerType << "\n";
    std::cout << "  Right connected=" << poses.rightConnected << " poseValid=" << poses.rightPoseValid
              << " type=" << poses.rightControllerType << "\n";

    wd::platform::D3D11Renderer gfx;
    auto gfxRes = gfx.initialize(idx);
    if (gfxRes) {
      std::cout << "  D3D11+D2D1.1+DWrite init: OK, adapterLuid=0x"
                << std::hex << gfx.adapterLuid() << std::dec << "\n";
      auto card = gfx.renderTestCard(1280, 720, 1);
      if (card) {
        std::cout << "  Test card render: OK\n";
      } else {
        std::cout << "  Test card render FAILED: " << card.error().messageId << "\n";
        if (exitCode == 0) exitCode = 3;
      }
      gfx.shutdown();
    } else {
      std::cout << "  D3D11 init FAILED: " << gfxRes.error().messageId
                << " code=" << gfxRes.error().nativeCode << "\n";
      if (exitCode == 0) exitCode = 3;
    }
    vr.shutdown();
  } else {
    std::cout << "SteamVR VR_Init(Overlay): FAILED (" << vrRes.error().messageId
              << " code=" << vrRes.error().nativeCode << " detail=" << vrRes.error().detail << ")\n";
    exitCode = 2;
  }

  winrt::uninit_apartment();
  return exitCode;
}

int runImeTest() {
  std::cout << "=== WristDesk P0-D Offline librime Pinyin Test ===\n";
  const auto exeDir = wd::platform::executableDir();
  const auto sharedDir = exeDir / L"assets" / L"ime";
  const auto tempUser = wd::platform::localAppDataDir(L"WristDesk_P0D_Test");

  wd::platform::RimeEngine engine;
  auto res = engine.initialize(
      wd::platform::wideToUtf8(sharedDir.wstring()),
      wd::platform::wideToUtf8(tempUser.wstring()),
      "wristdesk_pinyin",
      false);
  if (!res) {
    std::cout << "librime init FAILED: " << res.error().messageId
              << " code=" << res.error().nativeCode << "\n";
    return 5;
  }
  std::cout << "librime version: " << engine.engineVersion() << "\n";

  const std::vector<std::pair<std::string, std::string>> corpus = {
      {"nihao", "你好"},
      {"shijie", "世界"},
      {"zhongguo", "中国"},
      {"gongyuan", "公园"},
      {"xi'an", "西安"},
      {"nv", "女"},
  };
  bool allOk = true;
  for (const auto& [input, expected] : corpus) {
    engine.clearComposition();
    wd::domain::ImeResult last{};
    for (char ch : input) {
      wd::domain::KeyIntent ki{};
      ki.kind = wd::domain::KeyIntentKind::Char;
      ki.textUtf8 = std::string(1, ch);
      last = engine.processIntent(ki);
    }
    std::cout << "  [" << input << "] preedit='" << last.snapshot.preeditUtf8
              << "' candidates(" << last.snapshot.candidates.size() << "): ";
    for (const auto& c : last.snapshot.candidates) {
      std::cout << c.textUtf8 << " ";
    }
    std::cout << "\n";
    if (last.snapshot.candidates.empty()) {
      std::cout << "    ERROR: empty candidates\n";
      allOk = false;
      continue;
    }

    wd::domain::KeyIntent sel{};
    sel.kind = wd::domain::KeyIntentKind::SelectCandidate;
    sel.candidateIndex = 0;
    auto committed = engine.processIntent(sel);
    const std::string got = committed.commitUtf8.value_or("");
    const bool match = (got == expected);
    std::cout << "    -> commit(0): '" << got << "' expected='" << expected
              << "' [" << (match ? "OK" : "MISMATCH") << "]\n";
    if (!match) allOk = false;
  }
  engine.shutdown();
  return allOk ? 0 : 5;
}

int runP0ACard() {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  wd::platform::OpenVrSession vr;
  auto vrRes = vr.initialize();
  if (!vrRes) {
    std::cerr << "OpenVR init failed: " << vrRes.error().messageId
              << " code=" << vrRes.error().nativeCode << "\n";
    winrt::uninit_apartment();
    return 2;
  }
  wd::platform::D3D11Renderer gfx;
  auto gfxRes = gfx.initialize(vr.getRecommendedAdapterIndex());
  if (!gfxRes) {
    std::cerr << "D3D11 init failed: " << gfxRes.error().messageId << "\n";
    vr.shutdown();
    winrt::uninit_apartment();
    return 3;
  }
  wd::platform::OpenVrOverlayHost ov("org.wristdesk.spike");
  auto ovRes = ov.createOverlays();
  if (!ovRes) {
    std::cerr << "Overlay create failed: " << ovRes.error().messageId << "\n";
    gfx.shutdown();
    vr.shutdown();
    winrt::uninit_apartment();
    return 6;
  }

  auto poses = vr.samplePoses();
  wd::domain::Vec3 fwd{0.0f, 0.0f, -1.0f};
  if (poses.hmdValid) fwd = wd::domain::transformVector(poses.hmdPose, {0.0f, 0.0f, -1.0f});
  const auto pose = wd::domain::makeFacingPose(poses.hmdPose.position, fwd, 1.2f, 0.0f, 0.0f);

  ov.setWidthMeters(wd::app::OverlaySlot::Desktop, 1.05f);
  ov.setTransformAbsolute(wd::app::OverlaySlot::Desktop, pose);
  ov.setVisible(wd::app::OverlaySlot::Desktop, true);

  int submitErrors = 0;
  int submitOk = 0;
  for (std::uint64_t i = 1; i <= 25; ++i) {
    auto card = gfx.renderTestCard(1280, 720, i);
    if (!card) {
      ++submitErrors;
    } else {
      auto sr = ov.submitD3D11Texture(wd::app::OverlaySlot::Desktop, card.value().texture);
      if (sr) ++submitOk;
      else ++submitErrors;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }

  ov.destroyOverlays();
  gfx.shutdown();
  vr.shutdown();
  winrt::uninit_apartment();
  std::cout << "P0-A card: submitted_ok=" << submitOk << " errors=" << submitErrors
            << " (headset visibility still requires manual confirmation).\n";
  return (submitErrors == 0 && submitOk > 0) ? 0 : 6;
}

}  // namespace

int main(int argc, char** argv) {
  SetConsoleOutputCP(CP_UTF8);
  std::string mode = (argc > 1) ? argv[1] : "--probe";
  if (mode == "--probe") return runProbe();
  if (mode == "--test-ime") return runImeTest();
  if (mode == "--p0a-card") return runP0ACard();
  std::cout << "Usage: WristDeskSpikes [--probe | --test-ime | --p0a-card]\n";
  return 1;
}
