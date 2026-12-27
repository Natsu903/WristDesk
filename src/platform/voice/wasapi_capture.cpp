#include "platform/voice/wasapi_capture.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <audioclient.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "platform/win32/win32_utils.hpp"

namespace wd::platform {

using Microsoft::WRL::ComPtr;

namespace {

constexpr std::uint32_t kTargetSampleRate = 16000;
constexpr REFERENCE_TIME kCaptureBufferDuration100ns = 1000000;  // 100 ms
constexpr DWORD kPollIntervalMs = 10;
constexpr DWORD kEventWaitTimeoutMs = 100;
constexpr auto kStartupTimeout = std::chrono::seconds(5);
constexpr float kRmsVisualGain = 4.5f;

// Standard KS audio subformat GUIDs defined locally to avoid linking ksguid.lib.
constexpr GUID kSubFormatPcm = {
    0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr GUID kSubFormatIeeeFloat = {
    0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

class ComInitGuard {
 public:
  ComInitGuard() {
    hr_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    needsUninit_ = (hr_ == S_OK || hr_ == S_FALSE);
  }
  ~ComInitGuard() {
    if (needsUninit_) {
      CoUninitialize();
    }
  }
  ComInitGuard(const ComInitGuard&) = delete;
  ComInitGuard& operator=(const ComInitGuard&) = delete;

  bool ok() const { return needsUninit_ || hr_ == RPC_E_CHANGED_MODE; }
  HRESULT hr() const { return hr_; }

 private:
  HRESULT hr_{E_FAIL};
  bool needsUninit_{false};
};

class ScopedHandle {
 public:
  explicit ScopedHandle(HANDLE h = nullptr) : handle_(h) {}
  ~ScopedHandle() { reset(); }
  ScopedHandle(const ScopedHandle&) = delete;
  ScopedHandle& operator=(const ScopedHandle&) = delete;

  HANDLE get() const { return handle_; }
  bool valid() const { return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE; }
  void reset(HANDLE h = nullptr) {
    if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
    }
    handle_ = h;
  }

 private:
  HANDLE handle_{nullptr};
};

struct CoTaskWaveFormatDeleter {
  void operator()(WAVEFORMATEX* p) const {
    if (p != nullptr) {
      CoTaskMemFree(p);
    }
  }
};

using WaveFormatPtr = std::unique_ptr<WAVEFORMATEX, CoTaskWaveFormatDeleter>;

enum class SampleEncoding : std::uint8_t {
  Unsupported = 0,
  Float32,
  PcmInt8,
  PcmInt16,
  PcmInt24,
  PcmInt32,
};

struct AudioFormatDesc {
  SampleEncoding encoding{SampleEncoding::Unsupported};
  std::uint32_t sampleRate{0};
  std::uint16_t channels{0};
  std::uint16_t blockAlign{0};
  std::uint16_t bitsPerSample{0};
};

AudioFormatDesc parseMixFormat(const WAVEFORMATEX* wfx) {
  AudioFormatDesc desc{};
  if (wfx == nullptr || wfx->nChannels == 0 || wfx->nSamplesPerSec == 0 || wfx->nBlockAlign == 0) {
    return desc;
  }

  desc.sampleRate = wfx->nSamplesPerSec;
  desc.channels = wfx->nChannels;
  desc.blockAlign = wfx->nBlockAlign;
  desc.bitsPerSample = wfx->wBitsPerSample;

  bool isFloat = false;
  bool isPcm = false;

  if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
    isFloat = true;
  } else if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
    isPcm = true;
  } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
             wfx->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
    const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
    if (InlineIsEqualGUID(ext->SubFormat, kSubFormatIeeeFloat)) {
      isFloat = true;
    } else if (InlineIsEqualGUID(ext->SubFormat, kSubFormatPcm)) {
      isPcm = true;
    }
  }

  if (isFloat) {
    if (wfx->wBitsPerSample == 32) {
      desc.encoding = SampleEncoding::Float32;
    }
  } else if (isPcm) {
    switch (wfx->wBitsPerSample) {
      case 8:
        desc.encoding = SampleEncoding::PcmInt8;
        break;
      case 16:
        desc.encoding = SampleEncoding::PcmInt16;
        break;
      case 24:
        desc.encoding = SampleEncoding::PcmInt24;
        break;
      case 32:
        desc.encoding = SampleEncoding::PcmInt32;
        break;
      default:
        break;
    }
  }

  return desc;
}

float decodeSample(const BYTE* ptr, SampleEncoding encoding) {
  switch (encoding) {
    case SampleEncoding::Float32: {
      float v = 0.0f;
      std::memcpy(&v, ptr, sizeof(float));
      if (!std::isfinite(v)) return 0.0f;
      return std::clamp(v, -1.0f, 1.0f);
    }
    case SampleEncoding::PcmInt8: {
      // 8-bit PCM is unsigned [0..255] centered at 128.
      const int centered = static_cast<int>(ptr[0]) - 128;
      return std::clamp(static_cast<float>(centered) / 128.0f, -1.0f, 1.0f);
    }
    case SampleEncoding::PcmInt16: {
      std::int16_t v = 0;
      std::memcpy(&v, ptr, sizeof(std::int16_t));
      return std::clamp(static_cast<float>(v) / 32768.0f, -1.0f, 1.0f);
    }
    case SampleEncoding::PcmInt24: {
      std::int32_t v = static_cast<std::int32_t>(ptr[0]) |
                       (static_cast<std::int32_t>(ptr[1]) << 8) |
                       (static_cast<std::int32_t>(ptr[2]) << 16);
      if ((v & 0x00800000) != 0) {
        v |= static_cast<std::int32_t>(0xFF000000);
      }
      return std::clamp(static_cast<float>(v) / 8388608.0f, -1.0f, 1.0f);
    }
    case SampleEncoding::PcmInt32: {
      std::int32_t v = 0;
      std::memcpy(&v, ptr, sizeof(std::int32_t));
      // Works for both full 32-bit PCM and MSB-aligned 24-in-32 PCM.
      return std::clamp(static_cast<float>(static_cast<double>(v) / 2147483648.0), -1.0f, 1.0f);
    }
    case SampleEncoding::Unsupported:
    default:
      return 0.0f;
  }
}

class LinearResampler {
 public:
  explicit LinearResampler(std::uint32_t srcRate = kTargetSampleRate) {
    reset(srcRate);
  }

  void reset(std::uint32_t srcRate) {
    srcRate_ = srcRate;
    ratio_ = (srcRate > 0) ? (static_cast<double>(srcRate) / static_cast<double>(kTargetSampleRate)) : 1.0;
    srcPos_ = 0.0;
    prevMono_ = 0.0f;
    hasPrev_ = false;
  }

  void process(const std::vector<float>& input, std::vector<float>& output) {
    output.clear();
    if (input.empty()) return;

    if (srcRate_ == kTargetSampleRate) {
      output.assign(input.begin(), input.end());
      prevMono_ = input.back();
      hasPrev_ = true;
      return;
    }

    const std::size_t n = input.size();
    const std::size_t approxOut = static_cast<std::size_t>(std::ceil(static_cast<double>(n) / ratio_)) + 2;
    output.reserve(approxOut);

    if (!hasPrev_) {
      prevMono_ = input[0];
      hasPrev_ = true;
    }

    const double lastValid = static_cast<double>(n - 1);
    while (srcPos_ <= lastValid) {
      float sample = 0.0f;
      if (srcPos_ < 0.0) {
        const float frac = static_cast<float>(srcPos_ + 1.0);
        sample = prevMono_ + (input[0] - prevMono_) * frac;
      } else {
        const std::size_t idx0 = static_cast<std::size_t>(srcPos_);
        const float frac = static_cast<float>(srcPos_ - static_cast<double>(idx0));
        const float s0 = input[idx0];
        const float s1 = (idx0 + 1 < n) ? input[idx0 + 1] : s0;
        sample = s0 + (s1 - s0) * frac;
      }
      output.push_back(sample);
      srcPos_ += ratio_;
    }

    srcPos_ -= static_cast<double>(n);
    prevMono_ = input[n - 1];
  }

 private:
  std::uint32_t srcRate_{kTargetSampleRate};
  double ratio_{1.0};
  double srcPos_{0.0};
  float prevMono_{0.0f};
  bool hasPrev_{false};
};

std::string queryDeviceId(IMMDevice* device) {
  if (device == nullptr) return {};
  LPWSTR rawId = nullptr;
  if (FAILED(device->GetId(&rawId)) || rawId == nullptr) {
    return {};
  }
  std::string out = wideToUtf8(std::wstring(rawId));
  CoTaskMemFree(rawId);
  return out;
}

std::string queryDeviceFriendlyName(IMMDevice* device) {
  if (device == nullptr) return {};
  ComPtr<IPropertyStore> store;
  if (FAILED(device->OpenPropertyStore(STGM_READ, &store)) || !store) {
    return {};
  }
  PROPVARIANT var;
  PropVariantInit(&var);
  std::string name;
  if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &var)) && var.vt == VT_LPWSTR && var.pwszVal != nullptr) {
    name = wideToUtf8(std::wstring(var.pwszVal));
  }
  PropVariantClear(&var);
  return name;
}

float computeRmsLevel(const std::vector<float>& samples) {
  if (samples.empty()) return 0.0f;
  double sumSq = 0.0;
  for (float s : samples) {
    sumSq += static_cast<double>(s) * static_cast<double>(s);
  }
  const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(samples.size())));
  return std::clamp(rms * kRmsVisualGain, 0.0f, 1.0f);
}

void decodeToMono(
    const BYTE* data,
    UINT32 frames,
    DWORD flags,
    const AudioFormatDesc& fmt,
    std::vector<float>& monoOut) {
  monoOut.resize(frames);
  if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
    std::fill(monoOut.begin(), monoOut.end(), 0.0f);
    return;
  }

  const std::size_t bytesPerSample = static_cast<std::size_t>(fmt.bitsPerSample / 8);
  const float invChannels = 1.0f / static_cast<float>(fmt.channels);

  for (UINT32 f = 0; f < frames; ++f) {
    const BYTE* framePtr = data + static_cast<std::size_t>(f) * fmt.blockAlign;
    float sum = 0.0f;
    for (std::uint16_t ch = 0; ch < fmt.channels; ++ch) {
      sum += decodeSample(framePtr + static_cast<std::size_t>(ch) * bytesPerSample, fmt.encoding);
    }
    monoOut[f] = std::clamp(sum * invChannels, -1.0f, 1.0f);
  }
}

struct StartupState {
  std::mutex mutex;
  std::condition_variable cv;
  bool done{false};
  domain::VoidResult result{domain::okVoid()};

  void complete(domain::VoidResult res) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (done) return;
      result = std::move(res);
      done = true;
    }
    cv.notify_all();
  }
};

}  // namespace

struct WasapiMicCapture::Impl {
  std::atomic<bool> running{false};
  mutable std::mutex stateMutex;
  std::string activeDeviceId;
  std::string activeDeviceName;

  ScopedHandle stopEvent;
  std::thread thread;

  void setActiveDevice(std::string id, std::string name) {
    std::lock_guard<std::mutex> lock(stateMutex);
    activeDeviceId = std::move(id);
    activeDeviceName = std::move(name);
  }

  void clearActiveDevice() {
    std::lock_guard<std::mutex> lock(stateMutex);
    activeDeviceId.clear();
    activeDeviceName.clear();
  }

  void runCaptureLoop(
      std::string requestedDeviceId,
      AudioChunkCallback onChunk,
      ErrorCallback onError,
      std::shared_ptr<StartupState> startup) {
    ComInitGuard com;
    if (!com.ok()) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.com_init_failed", static_cast<std::int32_t>(com.hr())));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(hr) || !enumerator) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.enumerator_failed", static_cast<std::int32_t>(hr)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    ComPtr<IMMDevice> device;
    if (requestedDeviceId.empty()) {
      hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
    } else {
      const std::wstring wideId = utf8ToWide(requestedDeviceId);
      hr = enumerator->GetDevice(wideId.c_str(), &device);
    }
    if (FAILED(hr) || !device) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.no_mic_device", static_cast<std::int32_t>(hr)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    const std::string resolvedName = queryDeviceFriendlyName(device.Get());
    setActiveDevice(requestedDeviceId, resolvedName);

    ComPtr<IAudioClient> audioClient;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient.GetAddressOf()));
    if (FAILED(hr) || !audioClient) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.mic_open_failed", static_cast<std::int32_t>(hr)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    WAVEFORMATEX* rawMixFormat = nullptr;
    hr = audioClient->GetMixFormat(&rawMixFormat);
    if (FAILED(hr) || rawMixFormat == nullptr) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.mic_format_failed", static_cast<std::int32_t>(hr)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }
    WaveFormatPtr mixFormat(rawMixFormat);

    const AudioFormatDesc fmt = parseMixFormat(mixFormat.get());
    if (fmt.encoding == SampleEncoding::Unsupported) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.unsupported_format", static_cast<std::int32_t>(mixFormat->wFormatTag)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    bool useEventCallback = false;
    ScopedHandle audioEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (audioEvent.valid()) {
      hr = audioClient->Initialize(
          AUDCLNT_SHAREMODE_SHARED,
          AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
          kCaptureBufferDuration100ns,
          0,
          mixFormat.get(),
          nullptr);
      if (SUCCEEDED(hr)) {
        hr = audioClient->SetEventHandle(audioEvent.get());
        if (SUCCEEDED(hr)) {
          useEventCallback = true;
        }
      }
    }

    if (!useEventCallback) {
      // Reactivate a clean IAudioClient before retrying in polling mode for virtual/VR drivers.
      audioClient.Reset();
      hr = device->Activate(
          __uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient.GetAddressOf()));
      if (SUCCEEDED(hr) && audioClient) {
        hr = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            0,
            kCaptureBufferDuration100ns,
            0,
            mixFormat.get(),
            nullptr);
      }
      if (FAILED(hr) || !audioClient) {
        startup->complete(domain::Error::make(
            domain::ErrorDomain::Capture, "voice.mic_init_failed", static_cast<std::int32_t>(hr)));
        running.store(false, std::memory_order_release);
        clearActiveDevice();
        return;
      }
    }

    ComPtr<IAudioCaptureClient> captureClient;
    hr = audioClient->GetService(IID_PPV_ARGS(&captureClient));
    if (FAILED(hr) || !captureClient) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.capture_client_failed", static_cast<std::int32_t>(hr)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
      startup->complete(domain::Error::make(
          domain::ErrorDomain::Capture, "voice.mic_start_failed", static_cast<std::int32_t>(hr)));
      running.store(false, std::memory_order_release);
      clearActiveDevice();
      return;
    }

    startup->complete(domain::okVoid());

    LinearResampler resampler(fmt.sampleRate);
    std::vector<float> monoBuf;
    std::vector<float> out16k;
    bool invalidated = false;

    while (running.load(std::memory_order_acquire)) {
      if (useEventCallback) {
        HANDLE waitHandles[2] = {stopEvent.get(), audioEvent.get()};
        const DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, kEventWaitTimeoutMs);
        if (waitRes == WAIT_OBJECT_0) {
          break;
        }
        if (waitRes == WAIT_FAILED) {
          break;
        }
      } else {
        const DWORD waitRes = WaitForSingleObject(stopEvent.get(), kPollIntervalMs);
        if (waitRes == WAIT_OBJECT_0 || waitRes == WAIT_FAILED) {
          break;
        }
      }

      UINT32 packetFrames = 0;
      hr = captureClient->GetNextPacketSize(&packetFrames);
      if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
        invalidated = true;
        break;
      }
      if (FAILED(hr)) {
        continue;
      }

      while (packetFrames > 0 && running.load(std::memory_order_acquire)) {
        BYTE* data = nullptr;
        UINT32 numFrames = 0;
        DWORD flags = 0;
        hr = captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
          invalidated = true;
          break;
        }
        if (FAILED(hr)) {
          break;
        }

        if (numFrames > 0) {
          decodeToMono(data, numFrames, flags, fmt, monoBuf);
          resampler.process(monoBuf, out16k);
        }

        const HRESULT releaseHr = captureClient->ReleaseBuffer(numFrames);
        if (releaseHr == AUDCLNT_E_DEVICE_INVALIDATED) {
          invalidated = true;
          break;
        }

        if (!out16k.empty() && onChunk) {
          const float rmsLevel = computeRmsLevel(out16k);
          onChunk(out16k.data(), out16k.size(), rmsLevel);
        }

        hr = captureClient->GetNextPacketSize(&packetFrames);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
          invalidated = true;
          break;
        }
        if (FAILED(hr)) {
          break;
        }
      }

      if (invalidated) {
        break;
      }
    }

    audioClient->Stop();
    running.store(false, std::memory_order_release);
    clearActiveDevice();

    if (invalidated && onError) {
      onError("voice.mic_disconnected");
    }
  }
};

WasapiMicCapture::WasapiMicCapture() : impl_(std::make_unique<Impl>()) {}

WasapiMicCapture::~WasapiMicCapture() {
  stop();
}

std::vector<MicDeviceInfo> WasapiMicCapture::enumerateDevices() {
  std::vector<MicDeviceInfo> result;
  ComInitGuard com;
  if (!com.ok()) {
    return result;
  }

  ComPtr<IMMDeviceEnumerator> enumerator;
  if (FAILED(CoCreateInstance(
          __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
      !enumerator) {
    return result;
  }

  std::string defaultName;
  bool hasDefault = false;
  ComPtr<IMMDevice> defaultDev;
  if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &defaultDev)) && defaultDev) {
    defaultName = queryDeviceFriendlyName(defaultDev.Get());
    hasDefault = true;
  }

  std::vector<MicDeviceInfo> concrete;
  ComPtr<IMMDeviceCollection> collection;
  if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection)) && collection) {
    UINT count = 0;
    if (SUCCEEDED(collection->GetCount(&count))) {
      concrete.reserve(count);
      for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (SUCCEEDED(collection->Item(i, &dev)) && dev) {
          MicDeviceInfo info;
          info.idUtf8 = queryDeviceId(dev.Get());
          info.nameUtf8 = queryDeviceFriendlyName(dev.Get());
          info.isDefault = false;
          if (!info.idUtf8.empty()) {
            concrete.push_back(std::move(info));
          }
        }
      }
    }
  }

  if (!hasDefault && concrete.empty()) {
    return result;
  }

  result.reserve(concrete.size() + 1);
  MicDeviceInfo defaultEntry;
  defaultEntry.idUtf8.clear();
  defaultEntry.nameUtf8 = std::move(defaultName);
  defaultEntry.isDefault = true;
  result.push_back(std::move(defaultEntry));

  for (auto& entry : concrete) {
    result.push_back(std::move(entry));
  }
  return result;
}

domain::VoidResult WasapiMicCapture::start(
    const std::string& deviceIdUtf8,
    AudioChunkCallback onChunk,
    ErrorCallback onError) {
  stop();

  impl_->stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!impl_->stopEvent.valid()) {
    return domain::Error::make(
        domain::ErrorDomain::Capture, "voice.event_create_failed", static_cast<std::int32_t>(GetLastError()));
  }

  auto startup = std::make_shared<StartupState>();
  impl_->running.store(true, std::memory_order_release);

  impl_->thread = std::thread(
      [this, deviceIdUtf8, chunkCb = std::move(onChunk), errCb = std::move(onError), startup]() mutable {
        impl_->runCaptureLoop(std::move(deviceIdUtf8), std::move(chunkCb), std::move(errCb), startup);
      });

  std::unique_lock<std::mutex> lock(startup->mutex);
  const bool finished = startup->cv.wait_for(lock, kStartupTimeout, [&startup]() { return startup->done; });
  if (!finished) {
    lock.unlock();
    stop();
    return domain::Error::make(
        domain::ErrorDomain::Capture, "voice.mic_start_timeout", 0, domain::RecoveryKind::RetryTransient);
  }

  domain::VoidResult res = startup->result;
  lock.unlock();

  if (!res) {
    stop();
    return res;
  }
  return domain::okVoid();
}

void WasapiMicCapture::stop() {
  if (!impl_) return;
  impl_->running.store(false, std::memory_order_release);
  if (impl_->stopEvent.valid()) {
    SetEvent(impl_->stopEvent.get());
  }
  if (impl_->thread.joinable()) {
    impl_->thread.join();
  }
  impl_->stopEvent.reset();
  impl_->clearActiveDevice();
}

bool WasapiMicCapture::isRunning() const {
  return impl_ && impl_->running.load(std::memory_order_acquire);
}

std::string WasapiMicCapture::activeDeviceId() const {
  if (!impl_) return {};
  std::lock_guard<std::mutex> lock(impl_->stateMutex);
  return impl_->activeDeviceId;
}

std::string WasapiMicCapture::activeDeviceName() const {
  if (!impl_) return {};
  std::lock_guard<std::mutex> lock(impl_->stateMutex);
  return impl_->activeDeviceName;
}

}  // namespace wd::platform
