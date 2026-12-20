#include "platform/capture/wgc_capture.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <shellscalingapi.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <thread>

#include "platform/win32/win32_utils.hpp"

namespace wd::platform {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;
namespace wgd3d = winrt::Windows::Graphics::DirectX::Direct3D11;

namespace {

struct MonitorEnumContext {
  std::vector<domain::MonitorDescriptor>* out{nullptr};
  std::map<std::wstring, std::string>* gdiToDevicePath{nullptr};
  std::map<std::wstring, std::uint64_t>* gdiToLuid{nullptr};
  std::map<std::wstring, bool>* gdiToHdr{nullptr};
  int index{1};
};

domain::DisplayRotation mapOrientation(DWORD orientation) {
  switch (orientation) {
    case DMDO_90: return domain::DisplayRotation::Deg90;
    case DMDO_180: return domain::DisplayRotation::Deg180;
    case DMDO_270: return domain::DisplayRotation::Deg270;
    case DMDO_DEFAULT:
    default: return domain::DisplayRotation::Deg0;
  }
}

void queryDxgiHdrMap(std::map<std::wstring, bool>& gdiToHdr) {
  Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
  for (UINT ai = 0;; ++ai) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;
    for (UINT oi = 0;; ++oi) {
      Microsoft::WRL::ComPtr<IDXGIOutput> output;
      if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) break;
      Microsoft::WRL::ComPtr<IDXGIOutput6> out6;
      if (SUCCEEDED(output.As(&out6))) {
        DXGI_OUTPUT_DESC1 desc{};
        if (SUCCEEDED(out6->GetDesc1(&desc))) {
          gdiToHdr[std::wstring(desc.DeviceName)] =
              (desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
        }
      }
    }
  }
}

void queryDisplayConfigMaps(
    std::map<std::wstring, std::string>& gdiToDevicePath,
    std::map<std::wstring, std::uint64_t>& gdiToLuid) {
  UINT32 pathCount = 0;
  UINT32 modeCount = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) {
    return;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) !=
      ERROR_SUCCESS) {
    return;
  }

  for (UINT32 i = 0; i < pathCount; ++i) {
    const auto& p = paths[i];
    DISPLAYCONFIG_SOURCE_DEVICE_NAME srcName{};
    srcName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    srcName.header.size = sizeof(srcName);
    srcName.header.adapterId = p.sourceInfo.adapterId;
    srcName.header.id = p.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&srcName.header) != ERROR_SUCCESS) continue;

    DISPLAYCONFIG_TARGET_DEVICE_NAME tgtName{};
    tgtName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    tgtName.header.size = sizeof(tgtName);
    tgtName.header.adapterId = p.targetInfo.adapterId;
    tgtName.header.id = p.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&tgtName.header) != ERROR_SUCCESS) continue;

    const std::wstring gdiName(srcName.viewGdiDeviceName);
    gdiToDevicePath[gdiName] = wideToUtf8(tgtName.monitorDevicePath);
    std::uint64_t luid = 0;
    std::memcpy(&luid, &p.sourceInfo.adapterId, sizeof(luid));
    gdiToLuid[gdiName] = luid;
  }
}

BOOL CALLBACK enumMonProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
  auto* ctx = reinterpret_cast<MonitorEnumContext*>(lParam);
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(hMon, &mi)) return TRUE;

  domain::MonitorDescriptor d{};
  d.sessionHandle = reinterpret_cast<std::uint64_t>(hMon);
  d.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
  d.boundsPx = {mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom};

  const std::wstring gdiName(mi.szDevice);
  if (auto it = ctx->gdiToDevicePath->find(gdiName); it != ctx->gdiToDevicePath->end() && !it->second.empty()) {
    d.devicePath = it->second;
  } else {
    d.devicePath = wideToUtf8(gdiName);
  }
  if (auto it = ctx->gdiToLuid->find(gdiName); it != ctx->gdiToLuid->end()) {
    d.adapterLuid = it->second;
  }
  if (auto it = ctx->gdiToHdr->find(gdiName); it != ctx->gdiToHdr->end()) {
    d.isHdr = it->second;
  }

  DEVMODEW dm{};
  dm.dmSize = sizeof(dm);
  if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
    d.rotation = mapOrientation(dm.dmDisplayOrientation);
  }

  UINT dx = 96, dy = 96;
  if (SUCCEEDED(GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dx, &dy))) {
    d.dpiX = dx;
    d.dpiY = dy;
  }

  d.friendlyName = "显示器 " + std::to_string(ctx->index++);
  ctx->out->push_back(std::move(d));
  return TRUE;
}

}  // namespace

std::vector<domain::MonitorDescriptor> Win32MonitorCatalog::enumerate() {
  std::vector<domain::MonitorDescriptor> out;
  std::map<std::wstring, std::string> gdiToPath;
  std::map<std::wstring, std::uint64_t> gdiToLuid;
  std::map<std::wstring, bool> gdiToHdr;
  queryDisplayConfigMaps(gdiToPath, gdiToLuid);
  queryDxgiHdrMap(gdiToHdr);

  MonitorEnumContext ctx{&out, &gdiToPath, &gdiToLuid, &gdiToHdr, 1};
  EnumDisplayMonitors(nullptr, nullptr, enumMonProc, reinterpret_cast<LPARAM>(&ctx));

  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
    if (a.isPrimary != b.isPrimary) return a.isPrimary > b.isPrimary;
    if (a.boundsPx.left != b.boundsPx.left) return a.boundsPx.left < b.boundsPx.left;
    return a.boundsPx.top < b.boundsPx.top;
  });
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[i].friendlyName = "显示器 " + std::to_string(i + 1);
  }

  std::lock_guard<std::mutex> lock(mutex_);
  cached_ = out;
  return out;
}

std::optional<domain::MonitorDescriptor> Win32MonitorCatalog::findByDevicePath(const std::string& path) const {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& m : cached_) {
    if (m.devicePath == path) return m;
  }
  return std::nullopt;
}

std::optional<domain::MonitorDescriptor> Win32MonitorCatalog::findPrimary() const {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& m : cached_) {
    if (m.isPrimary) return m;
  }
  if (!cached_.empty()) return cached_.front();
  return std::nullopt;
}

void LatestFrameSlot::publish(app::FrameLease lease) {
  arrived_.fetch_add(1, std::memory_order_relaxed);
  std::optional<app::FrameLease> evicted;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slot_) {
      evicted = std::move(slot_);
      replaced_.fetch_add(1, std::memory_order_relaxed);
    }
    slot_ = std::move(lease);
  }
  evicted.reset();
}

std::optional<app::FrameLease> LatestFrameSlot::take() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!slot_) return std::nullopt;
  auto out = std::move(slot_);
  slot_.reset();
  return out;
}

void LatestFrameSlot::clear() {
  std::optional<app::FrameLease> evicted;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    evicted = std::move(slot_);
    slot_.reset();
  }
  evicted.reset();
}

void LatestFrameSlot::resetCounters() {
  arrived_.store(0, std::memory_order_relaxed);
  replaced_.store(0, std::memory_order_relaxed);
}

// Per-session isolated box captured via std::weak_ptr by WinRT callbacks (fixes B07!).
// Prevents stale FrameArrived or Closed callbacks from mutating a newer capture session.
struct CaptureSessionBox {
  domain::SourceEpoch epoch{};
  bool isHdr{false};
  winrt::Windows::Graphics::SizeInt32 lastSize{};
  wgd3d::IDirect3DDevice winrtDevice{nullptr};
  wgc::GraphicsCaptureItem item{nullptr};
  wgc::Direct3D11CaptureFramePool framePool{nullptr};
  wgc::GraphicsCaptureSession session{nullptr};
  wgc::Direct3D11CaptureFramePool::FrameArrived_revoker frameArrivedRevoker{};
  wgc::GraphicsCaptureItem::Closed_revoker closedRevoker{};

  LatestFrameSlot latestSlot{};
  std::mutex stateMutex;
  app::CaptureStatus status{};
  std::atomic<bool> stopping{false};
  std::atomic<bool> lost{false};
  std::atomic<std::int32_t> inFlightCallbacks{0};
  std::atomic<std::uint64_t> nextFrameId{1};

  bool beginShutdownNonBlocking() {
    stopping.store(true, std::memory_order_release);
    try {
      frameArrivedRevoker.revoke();
      closedRevoker.revoke();
      if (session) {
        session.Close();
        session = nullptr;
      }
    } catch (...) {
    }
    latestSlot.clear();
    return tryFinalize();
  }

  // Non-blocking final cleanup once all in-flight callbacks have drained (fixes Q04!).
  bool tryFinalize() {
    if (inFlightCallbacks.load(std::memory_order_acquire) > 0) {
      return false;
    }
    latestSlot.clear();
    try {
      if (framePool) {
        framePool.Close();
        framePool = nullptr;
      }
      item = nullptr;
      winrtDevice = nullptr;
    } catch (...) {
    }
    std::lock_guard<std::mutex> lock(stateMutex);
    status.state = app::CaptureStatus::State::Stopped;
    return true;
  }

  void shutdown() {
    if (!beginShutdownNonBlocking()) {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
      while (!tryFinalize() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
      }
    }
  }
};

struct InFlightGuard {
  std::atomic<std::int32_t>& counter;
  explicit InFlightGuard(std::atomic<std::int32_t>& c) : counter(c) {
    counter.fetch_add(1, std::memory_order_acq_rel);
  }
  ~InFlightGuard() {
    counter.fetch_sub(1, std::memory_order_acq_rel);
  }
};

struct WgcCaptureSource::Impl {
  ID3D11Device* d3dDevice{nullptr};
  std::shared_ptr<CaptureSessionBox> activeSession;
  std::vector<std::shared_ptr<CaptureSessionBox>> retiredSessions;

  void pumpRetired() {
    for (auto it = retiredSessions.begin(); it != retiredSessions.end();) {
      if (!*it || (*it)->tryFinalize()) {
        it = retiredSessions.erase(it);
      } else {
        ++it;
      }
    }
  }
};

WgcCaptureSource::WgcCaptureSource(ID3D11Device* d3dDevice) : impl_(std::make_unique<Impl>()) {
  impl_->d3dDevice = d3dDevice;
}

WgcCaptureSource::~WgcCaptureSource() {
  stop();
}

void WgcCaptureSource::setD3DDevice(ID3D11Device* d3dDevice) {
  stop();
  impl_->d3dDevice = d3dDevice;
}

bool WgcCaptureSource::isSupported() {
  try {
    return wgc::GraphicsCaptureSession::IsSupported();
  } catch (...) {
    return false;
  }
}

domain::VoidResult WgcCaptureSource::start(
    const domain::MonitorDescriptor& monitor,
    domain::SourceEpoch epoch,
    bool captureCursor,
    std::uint32_t minIntervalMs) {
  stop();
  if (!impl_->d3dDevice) {
    return domain::Error::make(domain::ErrorDomain::Capture, "wgc.no_d3d_device");
  }
  if (!isSupported()) {
    return domain::Error::make(domain::ErrorDomain::Capture, "wgc.unsupported");
  }
  if (monitor.sessionHandle == 0 || !monitor.boundsPx.valid()) {
    return domain::Error::make(domain::ErrorDomain::Capture, "wgc.invalid_monitor");
  }

  auto box = std::make_shared<CaptureSessionBox>();
  box->epoch = epoch;
  box->isHdr = monitor.isHdr;

  try {
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
    if (FAILED(impl_->d3dDevice->QueryInterface(IID_PPV_ARGS(&dxgiDev)))) {
      return domain::Error::make(domain::ErrorDomain::Capture, "wgc.dxgi_device_failed");
    }

    winrt::com_ptr<IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.Get(), inspectable.put()));
    box->winrtDevice = inspectable.as<wgd3d::IDirect3DDevice>();

    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    winrt::check_hresult(interop->CreateForMonitor(
        reinterpret_cast<HMONITOR>(monitor.sessionHandle),
        winrt::guid_of<wgc::GraphicsCaptureItem>(),
        winrt::put_abi(box->item)));

    const auto size = box->item.Size();
    if (size.Width <= 0 || size.Height <= 0) {
      box->shutdown();
      return domain::Error::make(domain::ErrorDomain::Capture, "wgc.zero_size");
    }
    box->lastSize = size;

    const auto fmt = monitor.isHdr
                         ? wgd::DirectXPixelFormat::R16G16B16A16Float
                         : wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized;

    box->framePool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        box->winrtDevice, fmt, 3, size);
    box->session = box->framePool.CreateCaptureSession(box->item);

    try {
      if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
              L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
        box->session.IsCursorCaptureEnabled(captureCursor);
      }
    } catch (...) {
    }

    if (minIntervalMs > 0) {
      try {
        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval")) {
          box->session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs));
        }
      } catch (...) {
      }
    }

    {
      std::lock_guard<std::mutex> lock(box->stateMutex);
      box->status.state = app::CaptureStatus::State::Starting;
      box->status.sourceEpoch = epoch;
      box->status.contentWidth = static_cast<std::uint32_t>(size.Width);
      box->status.contentHeight = static_cast<std::uint32_t>(size.Height);
      box->status.isHdr = monitor.isHdr;
    }

    std::weak_ptr<CaptureSessionBox> weakBox = box;

    box->closedRevoker = box->item.Closed(
        winrt::auto_revoke,
        [weakBox](const wgc::GraphicsCaptureItem&, const winrt::Windows::Foundation::IInspectable&) {
          try {
            auto s = weakBox.lock();
            if (!s || s->stopping.load(std::memory_order_acquire)) return;
            InFlightGuard guard(s->inFlightCallbacks);
            if (s->stopping.load(std::memory_order_acquire)) return;
            s->lost.store(true, std::memory_order_release);
            s->latestSlot.clear();
            std::lock_guard<std::mutex> lock(s->stateMutex);
            s->status.state = app::CaptureStatus::State::Lost;
            s->status.lastErrorId = "wgc.item_closed";
          } catch (...) {
          }
        });

    box->frameArrivedRevoker = box->framePool.FrameArrived(
        winrt::auto_revoke,
        [weakBox, epoch](const wgc::Direct3D11CaptureFramePool& sender,
                         const winrt::Windows::Foundation::IInspectable&) {
          std::shared_ptr<CaptureSessionBox> s;
          try {
            s = weakBox.lock();
            if (!s || s->stopping.load(std::memory_order_acquire) || s->lost.load(std::memory_order_acquire)) {
              return;
            }
            InFlightGuard guard(s->inFlightCallbacks);
            if (s->stopping.load(std::memory_order_acquire) || s->lost.load(std::memory_order_acquire)) {
              return;
            }

            wgc::Direct3D11CaptureFrame frame = sender.TryGetNextFrame();
            if (!frame) return;

            const auto contentSize = frame.ContentSize();
            if (contentSize.Width <= 0 || contentSize.Height <= 0) {
              frame.Close();
              return;
            }

            if (contentSize.Width != s->lastSize.Width ||
                contentSize.Height != s->lastSize.Height) {
              // Never overwrite Lost with Resizing (fixes Q04!).
              if (s->lost.load(std::memory_order_acquire)) {
                frame.Close();
                return;
              }
              s->lastSize = contentSize;
              std::lock_guard<std::mutex> lock(s->stateMutex);
              if (s->status.state != app::CaptureStatus::State::Lost) {
                s->status.state = app::CaptureStatus::State::Resizing;
                s->status.contentWidth = static_cast<std::uint32_t>(contentSize.Width);
                s->status.contentHeight = static_cast<std::uint32_t>(contentSize.Height);
              }
              frame.Close();
              return;
            }

            auto surface = frame.Surface();
            auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
            if (FAILED(access->GetInterface(IID_PPV_ARGS(&tex))) || !tex) {
              frame.Close();
              return;
            }

            if (s->stopping.load(std::memory_order_acquire) || s->lost.load(std::memory_order_acquire)) {
              frame.Close();
              return;
            }

            app::FrameLease lease{};
            lease.frameId = domain::FrameId{s->nextFrameId.fetch_add(1, std::memory_order_relaxed)};
            lease.sourceEpoch = epoch;
            // Record monotonic arrival time without mixing OS time bases.
            lease.systemRelativeTime = domain::SystemClock{}.now();
            lease.width = static_cast<std::uint32_t>(contentSize.Width);
            lease.height = static_cast<std::uint32_t>(contentSize.Height);
            lease.isHdr = s->isHdr;
            lease.nativeSurface = tex.Get();

            auto keptFrame = frame;
            auto keptTex = tex;
            lease.releaseFn = [keptFrame, keptTex]() mutable {
              keptTex.Reset();
              if (keptFrame) {
                try {
                  keptFrame.Close();
                } catch (...) {
                }
                keptFrame = nullptr;
              }
            };

            s->latestSlot.publish(std::move(lease));

            if (s->stopping.load(std::memory_order_acquire) || s->lost.load(std::memory_order_acquire)) {
              s->latestSlot.clear();
              return;
            }
            std::lock_guard<std::mutex> lock(s->stateMutex);
            if (s->status.state != app::CaptureStatus::State::Lost &&
                s->status.state != app::CaptureStatus::State::Resizing) {
              s->status.state = app::CaptureStatus::State::Live;
            }
            s->status.framesArrived = s->latestSlot.arrivedCount();
            s->status.framesReplaced = s->latestSlot.replacedCount();
          } catch (...) {
            if (s) {
              std::lock_guard<std::mutex> lock(s->stateMutex);
              if (s->status.state != app::CaptureStatus::State::Lost) {
                s->status.lastErrorId = "wgc.callback_error";
              }
            }
          }
        });

    box->session.StartCapture();
    impl_->activeSession = std::move(box);
    return domain::okVoid();
  } catch (const winrt::hresult_error& e) {
    box->shutdown();
    return domain::Error::make(
        domain::ErrorDomain::Capture, "wgc.winrt_error", static_cast<std::int32_t>(e.code()),
        domain::RecoveryKind::RebuildResource);
  } catch (...) {
    box->shutdown();
    return domain::Error::make(domain::ErrorDomain::Capture, "wgc.unknown_error");
  }
}

void WgcCaptureSource::stop() {
  if (!impl_) return;
  auto old = std::move(impl_->activeSession);
  if (old && !old->beginShutdownNonBlocking()) {
    // Quarantine slow in-flight session instead of blocking the VR loop (fixes Q04!).
    impl_->retiredSessions.push_back(std::move(old));
  }
  impl_->pumpRetired();
}

void WgcCaptureSource::setCaptureCursor(bool captureCursor) {
  if (!impl_ || !impl_->activeSession || !impl_->activeSession->session) return;
  try {
    if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
      impl_->activeSession->session.IsCursorCaptureEnabled(captureCursor);
    }
  } catch (...) {
  }
}

void WgcCaptureSource::setMinUpdateIntervalMs(std::uint32_t minIntervalMs) {
  if (!impl_ || !impl_->activeSession || !impl_->activeSession->session || minIntervalMs == 0) return;
  try {
    if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Graphics.Capture.GraphicsCaptureSession", L"MinUpdateInterval")) {
      impl_->activeSession->session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs));
    }
  } catch (...) {
  }
}

std::optional<app::FrameLease> WgcCaptureSource::takeLatestFrame() {
  if (!impl_) return std::nullopt;
  impl_->pumpRetired();
  if (!impl_->activeSession) return std::nullopt;
  return impl_->activeSession->latestSlot.take();
}

app::CaptureStatus WgcCaptureSource::status() const {
  if (!impl_ || !impl_->activeSession) return {};
  std::lock_guard<std::mutex> lock(impl_->activeSession->stateMutex);
  return impl_->activeSession->status;
}

}  // namespace wd::platform
