#include "platform/voice/sherpa_voice_engine.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <sherpa-onnx/c-api/c-api.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "platform/voice/voice_model_manager.hpp"
#include "platform/win32/win32_utils.hpp"

namespace wd::platform {

namespace {

constexpr std::int32_t kSampleRate = 16000;
constexpr std::int32_t kFeatureDim = 80;
constexpr std::int32_t kVadWindowSize = 512;
constexpr std::size_t kVadWindowSizeSz = static_cast<std::size_t>(kVadWindowSize);
constexpr std::size_t kMaxAudioQueueSamples = static_cast<std::size_t>(kSampleRate) * 30u;
constexpr float kWaveRestLevel = 0.15f;
constexpr float kWaveMinLevel = 0.14f;
constexpr float kWaveMaxLevel = 1.0f;
constexpr auto kDownloadPollInterval = std::chrono::milliseconds(100);
constexpr auto kIdleUnloadDelay = std::chrono::seconds(45);
constexpr auto kIdlePollInterval = std::chrono::seconds(5);

constexpr std::array<float, 7> kBarWeights = {0.42f, 0.68f, 0.88f, 1.00f, 0.88f, 0.68f, 0.42f};
constexpr std::array<float, 7> kBarFreqs = {1.30f, 1.75f, 1.15f, 1.50f, 1.95f, 1.40f, 1.65f};
constexpr std::array<float, 7> kBarPhases = {0.0f, 1.1f, 2.2f, 0.5f, 1.7f, 2.8f, 0.9f};

template <typename FnPtr>
bool resolveProc(HMODULE mod, const char* name, FnPtr& out) {
  FARPROC proc = GetProcAddress(mod, name);
  if (!proc) {
    out = nullptr;
    return false;
  }
  out = reinterpret_cast<FnPtr>(proc);
  return true;
}

struct SherpaApi {
  HMODULE module{nullptr};
  bool loaded{false};

  decltype(&::SherpaOnnxCreateOfflineRecognizer) createOfflineRecognizer{nullptr};
  decltype(&::SherpaOnnxDestroyOfflineRecognizer) destroyOfflineRecognizer{nullptr};
  decltype(&::SherpaOnnxCreateOfflineStream) createOfflineStream{nullptr};
  decltype(&::SherpaOnnxAcceptWaveformOffline) acceptWaveformOffline{nullptr};
  decltype(&::SherpaOnnxDecodeOfflineStream) decodeOfflineStream{nullptr};
  decltype(&::SherpaOnnxGetOfflineStreamResult) getOfflineStreamResult{nullptr};
  decltype(&::SherpaOnnxDestroyOfflineRecognizerResult) destroyOfflineRecognizerResult{nullptr};
  decltype(&::SherpaOnnxDestroyOfflineStream) destroyOfflineStream{nullptr};

  decltype(&::SherpaOnnxCreateVoiceActivityDetector) createVad{nullptr};
  decltype(&::SherpaOnnxDestroyVoiceActivityDetector) destroyVad{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorAcceptWaveform) vadAcceptWaveform{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorEmpty) vadEmpty{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorDetected) vadDetected{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorPop) vadPop{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorFront) vadFront{nullptr};
  decltype(&::SherpaOnnxDestroySpeechSegment) destroySpeechSegment{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorFlush) vadFlush{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorReset) vadReset{nullptr};
  decltype(&::SherpaOnnxVoiceActivityDetectorClear) vadClear{nullptr};

  bool load(const std::filesystem::path& dllPath) {
    if (loaded) return true;
    unload();

    std::error_code ec;
    if (!std::filesystem::exists(dllPath, ec)) {
      return false;
    }

    HMODULE mod = LoadLibraryExW(
        dllPath.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!mod) {
      mod = LoadLibraryW(dllPath.c_str());
    }
    if (!mod) {
      return false;
    }

    const bool ok =
        resolveProc(mod, "SherpaOnnxCreateOfflineRecognizer", createOfflineRecognizer) &&
        resolveProc(mod, "SherpaOnnxDestroyOfflineRecognizer", destroyOfflineRecognizer) &&
        resolveProc(mod, "SherpaOnnxCreateOfflineStream", createOfflineStream) &&
        resolveProc(mod, "SherpaOnnxAcceptWaveformOffline", acceptWaveformOffline) &&
        resolveProc(mod, "SherpaOnnxDecodeOfflineStream", decodeOfflineStream) &&
        resolveProc(mod, "SherpaOnnxGetOfflineStreamResult", getOfflineStreamResult) &&
        resolveProc(mod, "SherpaOnnxDestroyOfflineRecognizerResult", destroyOfflineRecognizerResult) &&
        resolveProc(mod, "SherpaOnnxDestroyOfflineStream", destroyOfflineStream) &&
        resolveProc(mod, "SherpaOnnxCreateVoiceActivityDetector", createVad) &&
        resolveProc(mod, "SherpaOnnxDestroyVoiceActivityDetector", destroyVad) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorAcceptWaveform", vadAcceptWaveform) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorEmpty", vadEmpty) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorDetected", vadDetected) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorPop", vadPop) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorFront", vadFront) &&
        resolveProc(mod, "SherpaOnnxDestroySpeechSegment", destroySpeechSegment) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorFlush", vadFlush) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorReset", vadReset) &&
        resolveProc(mod, "SherpaOnnxVoiceActivityDetectorClear", vadClear);

    if (!ok) {
      FreeLibrary(mod);
      resetPointers();
      return false;
    }

    module = mod;
    loaded = true;
    return true;
  }

  void unload() {
    if (module) {
      FreeLibrary(module);
      module = nullptr;
    }
    resetPointers();
    loaded = false;
  }

  void resetPointers() {
    createOfflineRecognizer = nullptr;
    destroyOfflineRecognizer = nullptr;
    createOfflineStream = nullptr;
    acceptWaveformOffline = nullptr;
    decodeOfflineStream = nullptr;
    getOfflineStreamResult = nullptr;
    destroyOfflineRecognizerResult = nullptr;
    destroyOfflineStream = nullptr;
    createVad = nullptr;
    destroyVad = nullptr;
    vadAcceptWaveform = nullptr;
    vadEmpty = nullptr;
    vadDetected = nullptr;
    vadPop = nullptr;
    vadFront = nullptr;
    destroySpeechSegment = nullptr;
    vadFlush = nullptr;
    vadReset = nullptr;
    vadClear = nullptr;
  }
};

// Strips SenseVoice <|...|> control tags and trims ASCII whitespace/newlines.
std::string cleanTranscript(std::string_view raw) {
  std::string stripped;
  stripped.reserve(raw.size());

  std::size_t i = 0;
  while (i < raw.size()) {
    if (raw[i] == '<' && (i + 1) < raw.size() && raw[i + 1] == '|') {
      const std::size_t closePos = raw.find("|>", i + 2);
      if (closePos != std::string_view::npos) {
        i = closePos + 2;
        continue;
      }
      // Unclosed tag marker: skip marker itself to avoid stalling.
      i += 2;
      continue;
    }
    stripped.push_back(raw[i]);
    ++i;
  }

  auto isTrimChar = [](char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };

  std::size_t start = 0;
  while (start < stripped.size() && isTrimChar(stripped[start])) {
    ++start;
  }
  std::size_t end = stripped.size();
  while (end > start && isTrimChar(stripped[end - 1])) {
    --end;
  }
  return stripped.substr(start, end - start);
}

std::array<float, 7> makeRestingWaveBars() {
  std::array<float, 7> bars{};
  bars.fill(kWaveRestLevel);
  return bars;
}

}  // namespace

struct SherpaVoiceEngine::Impl {
  explicit Impl(std::wstring dataSubFolder)
      : modelManager_(std::move(dataSubFolder)),
        dllPath_(executableDir() / L"sherpa-onnx-c-api.dll") {
    std::error_code ec;
    dllAvailable_ = std::filesystem::exists(dllPath_, ec) && !ec;
    modelReady_ = modelManager_.resolvePaths().allReady();
    state_ = VoiceEngineState::Idle;
    waveBars_ = makeRestingWaveBars();
  }

  ~Impl() {
    shutdown();
  }

  void shutdown() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopWorker_ = true;
      sessionOpen_ = false;
      paused_ = false;
      pendingStopFlush_ = false;
      pendingPauseFlush_ = false;
      pendingMicSwitch_ = false;
      audioQueue_.clear();
    }
    cv_.notify_all();

    if (worker_.joinable()) {
      worker_.join();
    }

    // All handles are exclusively owned by worker_/destructor after join.
    capture_.stop();
    destroySherpaHandles();
    api_.unload();
  }

  void ensureWorkerStarted() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!worker_.joinable() && !stopWorker_) {
      worker_ = std::thread([this]() { workerLoop(); });
    }
  }

  void destroySherpaHandles() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      modelsLoaded_ = false;
    }
    if (vad_ && api_.destroyVad) {
      api_.destroyVad(vad_);
      vad_ = nullptr;
    }
    if (recognizer_ && api_.destroyOfflineRecognizer) {
      api_.destroyOfflineRecognizer(recognizer_);
      recognizer_ = nullptr;
    }
    std::vector<float>().swap(vadResidual_);
    vadReadPos_ = 0;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      std::deque<float>().swap(audioQueue_);
    }
  }

  // Called exclusively on worker thread without mutex_ held.
  bool ensureModelsLoaded() {
    if (recognizer_ && vad_) {
      return true;
    }

    if (!api_.loaded) {
      if (!api_.load(dllPath_)) {
        std::lock_guard<std::mutex> lock(mutex_);
        dllAvailable_ = false;
        state_ = VoiceEngineState::Error;
        errorId_ = "voice.dll_missing";
        return false;
      }
      std::lock_guard<std::mutex> lock(mutex_);
      dllAvailable_ = true;
    }

    const VoiceModelPaths paths = modelManager_.resolvePaths();
    if (!paths.allReady()) {
      std::lock_guard<std::mutex> lock(mutex_);
      modelReady_ = false;
      state_ = VoiceEngineState::ModelMissing;
      return false;
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      modelReady_ = true;
      state_ = VoiceEngineState::LoadingModel;
      errorId_.clear();
    }

    // Keep UTF-8 strings alive across C API calls.
    const std::string modelUtf8 = wideToUtf8(paths.senseVoiceModel.wstring());
    const std::string tokensUtf8 = wideToUtf8(paths.senseVoiceTokens.wstring());
    const std::string vadUtf8 = wideToUtf8(paths.sileroVad.wstring());

    if (!recognizer_) {
      SherpaOnnxOfflineRecognizerConfig recCfg{};
      recCfg.feat_config.sample_rate = kSampleRate;
      recCfg.feat_config.feature_dim = kFeatureDim;
      recCfg.model_config.sense_voice.model = modelUtf8.c_str();
      recCfg.model_config.sense_voice.language = "auto";
      recCfg.model_config.sense_voice.use_itn = 1;
      recCfg.model_config.tokens = tokensUtf8.c_str();
      recCfg.model_config.num_threads = 2;
      recCfg.model_config.provider = "cpu";
      recCfg.decoding_method = "greedy_search";

      recognizer_ = api_.createOfflineRecognizer(&recCfg);
      if (!recognizer_) {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = VoiceEngineState::Error;
        errorId_ = "voice.recognizer_init_failed";
        return false;
      }
    }

    if (!vad_) {
      SherpaOnnxVadModelConfig vadCfg{};
      vadCfg.silero_vad.model = vadUtf8.c_str();
      vadCfg.silero_vad.threshold = 0.45f;
      vadCfg.silero_vad.min_silence_duration = 0.45f;
      vadCfg.silero_vad.min_speech_duration = 0.20f;
      vadCfg.silero_vad.window_size = kVadWindowSize;
      vadCfg.silero_vad.max_speech_duration = 12.0f;
      vadCfg.sample_rate = kSampleRate;
      vadCfg.num_threads = 1;
      vadCfg.provider = "cpu";

      vad_ = api_.createVad(&vadCfg, 30.0f);
      if (!vad_) {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = VoiceEngineState::Error;
        errorId_ = "voice.vad_init_failed";
        return false;
      }
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      modelsLoaded_ = true;
    }
    return true;
  }

  // Called exclusively on worker thread without mutex_ held.
  bool startCaptureFor(const std::string& preferredMicId) {
    capture_.stop();

    auto onChunk = [this](const float* samples, std::size_t count, float rmsLevel) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopWorker_ || !sessionOpen_ || paused_) {
        return;
      }

      updateWaveformLocked(rmsLevel);

      if (samples && count > 0) {
        if (count >= kMaxAudioQueueSamples) {
          audioQueue_.assign(samples + (count - kMaxAudioQueueSamples), samples + count);
        } else {
          const std::size_t overflow =
              (audioQueue_.size() + count > kMaxAudioQueueSamples)
                  ? (audioQueue_.size() + count - kMaxAudioQueueSamples)
                  : 0u;
          if (overflow > 0) {
            audioQueue_.erase(
                audioQueue_.begin(),
                audioQueue_.begin() + static_cast<std::ptrdiff_t>(overflow));
          }
          audioQueue_.insert(audioQueue_.end(), samples, samples + count);
        }
        cv_.notify_one();
      }
    };

    auto onError = [this](const std::string& errId) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!stopWorker_) {
        errorId_ = errId.empty() ? "voice.mic_error" : errId;
        state_ = VoiceEngineState::Error;
        speechDetected_ = false;
        inputLevel_ = 0.0f;
        waveBars_ = makeRestingWaveBars();
      }
      cv_.notify_one();
    };

    const auto res = capture_.start(preferredMicId, std::move(onChunk), std::move(onError));
    if (!res.ok()) {
      std::lock_guard<std::mutex> lock(mutex_);
      activeMicId_.clear();
      activeMicName_.clear();
      errorId_ = res.error().messageId.empty() ? "voice.mic_unavailable" : res.error().messageId;
      state_ = VoiceEngineState::Error;
      speechDetected_ = false;
      inputLevel_ = 0.0f;
      waveBars_ = makeRestingWaveBars();
      return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    activeMicId_ = capture_.activeDeviceId();
    activeMicName_ = capture_.activeDeviceName();
    errorId_.clear();
    if (sessionOpen_ && !paused_) {
      state_ = VoiceEngineState::Listening;
    }
    return true;
  }

  void updateWaveformLocked(float rmsLevel) {
    const float clampedRms = std::max(0.0f, rmsLevel);
    const float boosted = std::clamp(std::sqrt(clampedRms) * 2.1f, 0.0f, 1.0f);
    const float levelAlpha = (boosted > inputLevel_) ? 0.45f : 0.18f;
    inputLevel_ += (boosted - inputLevel_) * levelAlpha;

    wavePhase_ += 0.55f;
    if (wavePhase_ > 628.3185f) {
      wavePhase_ = std::fmod(wavePhase_, 6.2831853f);
    }

    for (std::size_t i = 0; i < waveBars_.size(); ++i) {
      const float organic = 0.65f + 0.35f * std::sin(wavePhase_ * kBarFreqs[i] + kBarPhases[i]);
      const float rest =
          kWaveMinLevel + 0.03f * (0.5f + 0.5f * std::sin(wavePhase_ * 0.35f + static_cast<float>(i) * 0.8f));
      const float target = std::clamp(rest + inputLevel_ * kBarWeights[i] * organic * 0.86f, kWaveMinLevel, kWaveMaxLevel);
      const float alpha = (target > waveBars_[i]) ? 0.50f : 0.22f;
      waveBars_[i] += (target - waveBars_[i]) * alpha;
    }
  }

  void resetWaveformLocked() {
    inputLevel_ = 0.0f;
    speechDetected_ = false;
    waveBars_ = makeRestingWaveBars();
  }

  // Called exclusively on worker thread without mutex_ held.
  void feedAudioToVad(const std::vector<float>& samples) {
    if (!vad_ || samples.empty()) return;

    vadResidual_.insert(vadResidual_.end(), samples.begin(), samples.end());

    while ((vadResidual_.size() - vadReadPos_) >= kVadWindowSizeSz) {
      api_.vadAcceptWaveform(vad_, vadResidual_.data() + vadReadPos_, kVadWindowSize);
      vadReadPos_ += kVadWindowSizeSz;
      drainVadSegments();
    }

    compactVadResidual();

    const bool detected = (api_.vadDetected(vad_) != 0);
    std::lock_guard<std::mutex> lock(mutex_);
    if (sessionOpen_ && !paused_) {
      speechDetected_ = detected;
    }
  }

  void compactVadResidual() {
    if (vadReadPos_ == 0) return;
    if (vadReadPos_ >= vadResidual_.size()) {
      vadResidual_.clear();
      vadReadPos_ = 0;
    } else if (vadReadPos_ >= kVadWindowSizeSz * 8u) {
      vadResidual_.erase(
          vadResidual_.begin(),
          vadResidual_.begin() + static_cast<std::ptrdiff_t>(vadReadPos_));
      vadReadPos_ = 0;
    }
  }

  // Called exclusively on worker thread without mutex_ held.
  void flushAndDecodeTrailingVad() {
    if (!vad_) {
      vadResidual_.clear();
      vadReadPos_ = 0;
      return;
    }

    // Feed remaining samples as a zero-padded final 512-sample window so Silero can close speech cleanly.
    const std::size_t rem = vadResidual_.size() - vadReadPos_;
    if (rem > 0) {
      std::array<float, kVadWindowSizeSz> tail{};
      std::copy_n(vadResidual_.data() + vadReadPos_, std::min(rem, kVadWindowSizeSz), tail.data());
      api_.vadAcceptWaveform(vad_, tail.data(), kVadWindowSize);
    }
    vadResidual_.clear();
    vadReadPos_ = 0;

    api_.vadFlush(vad_);
    drainVadSegments();
    api_.vadReset(vad_);
  }

  // Called exclusively on worker thread without mutex_ held.
  void drainVadSegments() {
    if (!vad_ || !recognizer_) return;

    while (!api_.vadEmpty(vad_)) {
      const SherpaOnnxSpeechSegment* seg = api_.vadFront(vad_);
      api_.vadPop(vad_);
      if (!seg) {
        continue;
      }

      if (seg->samples && seg->n > 0) {
        {
          std::lock_guard<std::mutex> lock(mutex_);
          if (!stopWorker_) {
            state_ = VoiceEngineState::Recognizing;
          }
        }

        const SherpaOnnxOfflineStream* stream = api_.createOfflineStream(recognizer_);
        if (stream) {
          api_.acceptWaveformOffline(stream, kSampleRate, seg->samples, seg->n);
          api_.decodeOfflineStream(recognizer_, stream);

          const SherpaOnnxOfflineRecognizerResult* res = api_.getOfflineStreamResult(stream);
          if (res) {
            if (res->text) {
              // Privacy invariant: never log recognized text.
              std::string cleaned = cleanTranscript(res->text);
              if (!cleaned.empty()) {
                std::lock_guard<std::mutex> lock(mutex_);
                lastPreviewUtf8_ = cleaned;
                committedQueue_.push_back(std::move(cleaned));
              }
            }
            api_.destroyOfflineRecognizerResult(res);
          }
          api_.destroyOfflineStream(stream);
        }
      }

      api_.destroySpeechSegment(seg);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!stopWorker_ && state_ == VoiceEngineState::Recognizing) {
      if (sessionOpen_ && !paused_ && capture_.isRunning()) {
        state_ = VoiceEngineState::Listening;
      } else if (sessionOpen_ && paused_) {
        state_ = VoiceEngineState::Paused;
      } else if (sessionOpen_) {
        state_ = VoiceEngineState::LoadingModel;
      } else {
        state_ = modelReady_ ? VoiceEngineState::Idle : VoiceEngineState::ModelMissing;
      }
    }
  }

  // Returns true if download is currently active and worker should keep polling.
  bool syncModelDownloadStatus() {
    const VoiceModelDownloadStatus ds = modelManager_.status();
    if (ds.state == VoiceModelDownloadState::Downloading) {
      std::lock_guard<std::mutex> lock(mutex_);
      downloadActive_ = true;
      downloadProgress_ = ds.progress;
      state_ = VoiceEngineState::DownloadingModel;
      errorId_.clear();
      return true;
    }
    if (ds.state == VoiceModelDownloadState::Extracting) {
      std::lock_guard<std::mutex> lock(mutex_);
      downloadActive_ = true;
      downloadProgress_ = ds.progress;
      state_ = VoiceEngineState::ExtractingModel;
      errorId_.clear();
      return true;
    }
    if (ds.state == VoiceModelDownloadState::Ready) {
      bool wasDownloading = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        wasDownloading = downloadActive_;
        downloadActive_ = false;
        downloadProgress_ = 1.0f;
        modelReady_ = true;
        errorId_.clear();
        if (wasDownloading) {
          state_ = sessionOpen_ ? VoiceEngineState::LoadingModel : VoiceEngineState::Idle;
        }
      }
      return false;
    }
    if (ds.state == VoiceModelDownloadState::Failed) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (downloadActive_) {
        downloadActive_ = false;
        state_ = VoiceEngineState::Error;
        errorId_ = ds.errorId.empty() ? "voice.download_failed" : ds.errorId;
      }
      return false;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      downloadActive_ = false;
    }
    return false;
  }

  void workerLoop() {
    while (true) {
      bool downloading = syncModelDownloadStatus();

      bool shouldStop = false;
      bool sessionOpen = false;
      bool paused = false;
      bool pendingStopFlush = false;
      bool pendingPauseFlush = false;
      bool pendingMicSwitch = false;
      bool pendingDeviceRefresh = false;
      bool pendingSessionInit = false;
      bool pendingUnload = false;
      bool shouldIdleWait = false;
      std::string preferredMicId;
      std::vector<float> audioBatch;
      bool isErrorState = false;

      {
        std::unique_lock<std::mutex> lock(mutex_);
        auto hasWork = [&]() {
          const bool idleTimerExpired =
              !sessionOpen_ && modelsLoaded_ && hasLastSessionClosedTime_ && !downloadActive_ &&
              (std::chrono::steady_clock::now() - lastSessionClosedTime_) >= kIdleUnloadDelay;
          return stopWorker_ || pendingStopFlush_ || pendingPauseFlush_ ||
                 pendingMicSwitch_ || pendingDeviceRefresh_ || pendingSessionInit_ ||
                 (!sessionOpen_ && (pendingUnloadModels_ || idleTimerExpired)) ||
                 !audioQueue_.empty() ||
                 (sessionOpen_ && !paused_ && !capture_.isRunning() && state_ != VoiceEngineState::Error &&
                  state_ != VoiceEngineState::ModelMissing && !downloadActive_);
        };

        if (!hasWork()) {
          shouldIdleWait = (!sessionOpen_ && modelsLoaded_ && hasLastSessionClosedTime_ && !downloadActive_);
          if (downloading) {
            cv_.wait_for(lock, kDownloadPollInterval);
          } else if (shouldIdleWait) {
            cv_.wait_for(lock, kIdlePollInterval);
          } else {
            cv_.wait(lock);
          }
        }

        if (stopWorker_) {
          shouldStop = true;
        } else {
          sessionOpen = sessionOpen_;
          paused = paused_;
          pendingStopFlush = std::exchange(pendingStopFlush_, false);
          pendingPauseFlush = std::exchange(pendingPauseFlush_, false);
          pendingMicSwitch = std::exchange(pendingMicSwitch_, false);
          pendingDeviceRefresh = std::exchange(pendingDeviceRefresh_, false);
          pendingSessionInit = std::exchange(pendingSessionInit_, false);
          if (!sessionOpen_) {
            const bool idleTimerExpired =
                modelsLoaded_ && hasLastSessionClosedTime_ && !downloadActive_ &&
                (std::chrono::steady_clock::now() - lastSessionClosedTime_) >= kIdleUnloadDelay;
            if (pendingUnloadModels_ || idleTimerExpired) {
              pendingUnload = true;
              pendingUnloadModels_ = false;
              hasLastSessionClosedTime_ = false;
            }
          } else {
            pendingUnloadModels_ = false;
          }
          preferredMicId = preferredMicId_;
          isErrorState = (state_ == VoiceEngineState::Error);
          if (!audioQueue_.empty()) {
            audioBatch.assign(audioQueue_.begin(), audioQueue_.end());
            audioQueue_.clear();
          }
        }
      }

      if (shouldStop) {
        capture_.stop();
        vadResidual_.clear();
        vadReadPos_ = 0;
        break;
      }

      // Re-check download state after wake so completion triggers immediate model load.
      downloading = syncModelDownloadStatus();

      if (pendingDeviceRefresh) {
        auto devs = WasapiMicCapture::enumerateDevices();
        std::lock_guard<std::mutex> lock(mutex_);
        devices_ = std::move(devs);
      }

      if (pendingStopFlush) {
        capture_.stop();
        if (!audioBatch.empty()) {
          feedAudioToVad(audioBatch);
          audioBatch.clear();
        }
        flushAndDecodeTrailingVad();

        std::lock_guard<std::mutex> lock(mutex_);
        if (!sessionOpen_) {
          activeMicId_.clear();
          activeMicName_.clear();
          resetWaveformLocked();
          lastSessionClosedTime_ = std::chrono::steady_clock::now();
          hasLastSessionClosedTime_ = true;
          if (!downloadActive_ && state_ != VoiceEngineState::Error) {
            state_ = modelReady_ ? VoiceEngineState::Idle : VoiceEngineState::ModelMissing;
          }
          if (pendingUnload) {
            pendingUnloadModels_ = true;
          }
        }
        continue;
      }

      if (pendingUnload && !sessionOpen) {
        bool stillClosed = false;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          stillClosed = !sessionOpen_ && !stopWorker_;
        }
        if (stillClosed) {
          if (capture_.isRunning()) {
            capture_.stop();
          }
          destroySherpaHandles();
          std::lock_guard<std::mutex> lock(mutex_);
          if (!sessionOpen_ && !downloadActive_ && state_ != VoiceEngineState::Error) {
            state_ = modelReady_ ? VoiceEngineState::Idle : VoiceEngineState::ModelMissing;
          }
        }
        continue;
      }

      if (pendingPauseFlush) {
        capture_.stop();
        if (!audioBatch.empty()) {
          feedAudioToVad(audioBatch);
          audioBatch.clear();
        }
        flushAndDecodeTrailingVad();

        std::lock_guard<std::mutex> lock(mutex_);
        resetWaveformLocked();
        if (sessionOpen_ && paused_ && state_ != VoiceEngineState::Error && !downloadActive_) {
          state_ = VoiceEngineState::Paused;
        }
        continue;
      }

      if (!sessionOpen) {
        if (capture_.isRunning()) {
          capture_.stop();
        }
        continue;
      }

      if (downloading) {
        continue;
      }

      if (paused) {
        if (capture_.isRunning()) {
          capture_.stop();
        }
        continue;
      }

      if (isErrorState && !pendingSessionInit && !pendingMicSwitch) {
        continue;
      }

      if (pendingSessionInit || !recognizer_ || !vad_) {
        if (!ensureModelsLoaded()) {
          continue;
        }
      }

      if (pendingMicSwitch) {
        if (vad_) {
          api_.vadReset(vad_);
        }
        vadResidual_.clear();
        vadReadPos_ = 0;
        startCaptureFor(preferredMicId);
        continue;
      }

      if (!capture_.isRunning()) {
        if (vad_) {
          api_.vadReset(vad_);
        }
        vadResidual_.clear();
        vadReadPos_ = 0;
        if (!startCaptureFor(preferredMicId)) {
          continue;
        }
      }

      if (!audioBatch.empty()) {
        feedAudioToVad(audioBatch);
      }
    }
  }

  VoiceModelManager modelManager_;
  std::filesystem::path dllPath_;

  // Exclusively owned by worker_ (and destructor after join).
  SherpaApi api_;
  const SherpaOnnxOfflineRecognizer* recognizer_{nullptr};
  const SherpaOnnxVoiceActivityDetector* vad_{nullptr};
  WasapiMicCapture capture_;
  std::vector<float> vadResidual_;
  std::size_t vadReadPos_{0};

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::thread worker_;

  bool stopWorker_{false};
  bool sessionOpen_{false};
  bool paused_{false};
  bool downloadActive_{false};
  bool pendingStopFlush_{false};
  bool pendingPauseFlush_{false};
  bool pendingMicSwitch_{false};
  bool pendingDeviceRefresh_{false};
  bool pendingSessionInit_{false};
  bool pendingUnloadModels_{false};
  bool hasLastSessionClosedTime_{false};
  std::chrono::steady_clock::time_point lastSessionClosedTime_{};

  VoiceEngineState state_{VoiceEngineState::Idle};
  bool modelReady_{false};
  bool modelsLoaded_{false};
  bool dllAvailable_{false};
  float downloadProgress_{0.0f};
  float inputLevel_{0.0f};
  std::array<float, 7> waveBars_{};
  float wavePhase_{0.0f};
  bool speechDetected_{false};
  std::string preferredMicId_;
  std::string activeMicId_;
  std::string activeMicName_;
  std::string errorId_;
  std::string lastPreviewUtf8_;
  std::vector<MicDeviceInfo> devices_;
  std::deque<float> audioQueue_;
  std::vector<std::string> committedQueue_;
};

SherpaVoiceEngine::SherpaVoiceEngine(std::wstring dataSubFolder)
    : impl_(std::make_unique<Impl>(std::move(dataSubFolder))) {}

SherpaVoiceEngine::~SherpaVoiceEngine() = default;

void SherpaVoiceEngine::refreshDevices() {
  auto devices = WasapiMicCapture::enumerateDevices();
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  impl_->devices_ = std::move(devices);
}

void SherpaVoiceEngine::startSession(const std::string& preferredMicId) {
  const bool ready = impl_->modelManager_.resolvePaths().allReady();
  const VoiceModelDownloadStatus ds = impl_->modelManager_.status();
  const bool downloading =
      (ds.state == VoiceModelDownloadState::Downloading ||
       ds.state == VoiceModelDownloadState::Extracting);

  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    impl_->preferredMicId_ = preferredMicId;
    impl_->sessionOpen_ = true;
    impl_->paused_ = false;
    impl_->pendingStopFlush_ = false;
    impl_->pendingPauseFlush_ = false;
    impl_->pendingSessionInit_ = true;
    impl_->pendingMicSwitch_ = false;
    impl_->pendingUnloadModels_ = false;
    impl_->hasLastSessionClosedTime_ = false;
    impl_->errorId_.clear();
    impl_->audioQueue_.clear();
    impl_->modelReady_ = ready;
    if (impl_->devices_.empty()) {
      impl_->pendingDeviceRefresh_ = true;
    }

    if (downloading) {
      impl_->downloadActive_ = true;
      impl_->downloadProgress_ = ds.progress;
      impl_->state_ = (ds.state == VoiceModelDownloadState::Extracting)
                          ? VoiceEngineState::ExtractingModel
                          : VoiceEngineState::DownloadingModel;
    } else if (!ready) {
      impl_->state_ = VoiceEngineState::ModelMissing;
    } else if (impl_->modelsLoaded_) {
      impl_->state_ = VoiceEngineState::Listening;
    } else {
      impl_->state_ = VoiceEngineState::LoadingModel;
    }
  }

  impl_->ensureWorkerStarted();
  impl_->cv_.notify_all();
}

void SherpaVoiceEngine::stopSession() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    const bool hadSession = impl_->sessionOpen_;
    impl_->sessionOpen_ = false;
    impl_->paused_ = false;
    impl_->pendingSessionInit_ = false;
    impl_->pendingMicSwitch_ = false;
    impl_->pendingPauseFlush_ = false;
    impl_->resetWaveformLocked();
    if (hadSession) {
      impl_->pendingStopFlush_ = true;
    } else if (!impl_->downloadActive_ && impl_->state_ != VoiceEngineState::Error) {
      impl_->state_ = impl_->modelReady_ ? VoiceEngineState::Idle : VoiceEngineState::ModelMissing;
    }
  }
  impl_->cv_.notify_all();
}

void SherpaVoiceEngine::setPaused(bool paused) {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    if (!impl_->sessionOpen_) {
      impl_->paused_ = paused;
      return;
    }
    if (impl_->paused_ == paused) {
      return;
    }
    impl_->paused_ = paused;
    if (paused) {
      impl_->pendingPauseFlush_ = true;
      impl_->resetWaveformLocked();
      if (impl_->state_ == VoiceEngineState::Listening) {
        impl_->state_ = VoiceEngineState::Paused;
      }
    } else {
      impl_->pendingPauseFlush_ = false;
      impl_->pendingSessionInit_ = true;
      if (impl_->modelReady_ && !impl_->downloadActive_) {
        impl_->state_ = impl_->modelsLoaded_
                            ? VoiceEngineState::Listening
                            : VoiceEngineState::LoadingModel;
      }
    }
  }
  impl_->ensureWorkerStarted();
  impl_->cv_.notify_all();
}

void SherpaVoiceEngine::togglePaused() {
  bool nextPaused = false;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    nextPaused = !impl_->paused_;
  }
  setPaused(nextPaused);
}

void SherpaVoiceEngine::selectMicrophone(const std::string& deviceIdUtf8) {
  bool shouldWake = false;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    impl_->preferredMicId_ = deviceIdUtf8;
    if (impl_->sessionOpen_ && !impl_->paused_) {
      impl_->pendingMicSwitch_ = true;
      impl_->errorId_.clear();
      shouldWake = true;
    }
  }
  if (shouldWake) {
    impl_->ensureWorkerStarted();
    impl_->cv_.notify_all();
  }
}

void SherpaVoiceEngine::startModelDownload() {
  impl_->modelManager_.startDownloadAsync();
  const VoiceModelDownloadStatus ds = impl_->modelManager_.status();
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    impl_->errorId_.clear();
    if (ds.state == VoiceModelDownloadState::Ready) {
      impl_->modelReady_ = true;
      impl_->downloadActive_ = false;
      impl_->downloadProgress_ = 1.0f;
      if (impl_->sessionOpen_) {
        impl_->pendingSessionInit_ = true;
        impl_->state_ = VoiceEngineState::LoadingModel;
      } else {
        impl_->state_ = VoiceEngineState::Idle;
      }
    } else if (ds.state == VoiceModelDownloadState::Extracting) {
      impl_->downloadActive_ = true;
      impl_->downloadProgress_ = ds.progress;
      impl_->state_ = VoiceEngineState::ExtractingModel;
    } else {
      impl_->downloadActive_ = true;
      impl_->downloadProgress_ = ds.progress;
      impl_->state_ = VoiceEngineState::DownloadingModel;
    }
  }
  impl_->ensureWorkerStarted();
  impl_->cv_.notify_all();
}

void SherpaVoiceEngine::cancelModelDownload() {
  impl_->modelManager_.cancelDownload();
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    impl_->downloadActive_ = false;
    impl_->downloadProgress_ = 0.0f;
    if (impl_->state_ == VoiceEngineState::DownloadingModel ||
        impl_->state_ == VoiceEngineState::ExtractingModel) {
      impl_->state_ = impl_->modelReady_ ? VoiceEngineState::Idle : VoiceEngineState::ModelMissing;
    }
  }
  impl_->cv_.notify_all();
}

void SherpaVoiceEngine::unloadModelsAsync() {
  bool notify = false;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    if (!impl_->sessionOpen_ &&
        (impl_->modelsLoaded_ || impl_->pendingStopFlush_ || !impl_->audioQueue_.empty())) {
      impl_->pendingUnloadModels_ = true;
      notify = true;
    }
  }
  if (notify) {
    impl_->cv_.notify_all();
  }
}

std::vector<std::string> SherpaVoiceEngine::pollCommittedTexts() {
  std::vector<std::string> out;
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  if (!impl_->committedQueue_.empty()) {
    out.swap(impl_->committedQueue_);
  }
  return out;
}

VoiceStatusSnapshot SherpaVoiceEngine::snapshot() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  VoiceStatusSnapshot snap{};
  snap.state = impl_->state_;
  snap.modelReady = impl_->modelReady_;
  snap.dllAvailable = impl_->dllAvailable_;
  snap.downloadProgress = impl_->downloadProgress_;
  snap.inputLevel = impl_->inputLevel_;
  snap.waveBars = impl_->waveBars_;
  snap.speechDetected = impl_->speechDetected_;
  snap.activeMicId = impl_->activeMicId_;
  snap.activeMicName = impl_->activeMicName_;
  snap.errorId = impl_->errorId_;
  snap.lastPreviewUtf8 = impl_->lastPreviewUtf8_;
  snap.devices = impl_->devices_;
  return snap;
}

bool SherpaVoiceEngine::isSessionOpen() const {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  return impl_->sessionOpen_;
}

}  // namespace wd::platform
