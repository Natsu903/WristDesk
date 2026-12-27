#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace wd::platform {

struct VoiceModelPaths {
  std::filesystem::path senseVoiceModel;   // model.int8.onnx
  std::filesystem::path senseVoiceTokens;  // tokens.txt
  std::filesystem::path sileroVad;         // silero_vad.onnx
  bool senseVoiceReady() const;
  bool vadReady() const;
  bool allReady() const { return senseVoiceReady() && vadReady(); }
};

enum class VoiceModelDownloadState : std::uint8_t {
  Idle = 0,
  Downloading,
  Extracting,
  Ready,
  Failed,
};

struct VoiceModelDownloadStatus {
  VoiceModelDownloadState state{VoiceModelDownloadState::Idle};
  float progress{0.0f};        // 0.0 .. 1.0
  std::uint64_t bytesDone{0};
  std::uint64_t bytesTotal{0};
  std::string errorId;         // e.g. "voice.download_failed", "voice.extract_failed"
};

class VoiceModelManager {
 public:
  explicit VoiceModelManager(std::wstring dataSubFolder = L"WristDesk");
  ~VoiceModelManager();

  VoiceModelManager(const VoiceModelManager&) = delete;
  VoiceModelManager& operator=(const VoiceModelManager&) = delete;

  // Dual-path lookup:
  // 1) Bundled/portable: <exeDir>/assets/asr/sense-voice/ (and <exeDir>/assets/asr/silero_vad.onnx)
  // 2) User persistent:  %LOCALAPPDATA%/<dataSubFolder>/models/sense-voice/ (and .../models/silero_vad.onnx)
  VoiceModelPaths resolvePaths() const;
  std::filesystem::path userModelsDir() const;

  // Starts asynchronous HTTPS download via WinHTTP + extraction via hidden System32\tar.exe.
  // Safe to call if already ready (sets Ready immediately) or already downloading (no-op).
  bool startDownloadAsync();
  void cancelDownload();
  VoiceModelDownloadStatus status() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace wd::platform
