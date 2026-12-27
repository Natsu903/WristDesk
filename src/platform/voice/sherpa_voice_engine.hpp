#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "platform/voice/wasapi_capture.hpp"

namespace wd::platform {

enum class VoiceEngineState : std::uint8_t {
  Idle = 0,
  LoadingModel,
  Listening,
  Paused,
  Recognizing,
  ModelMissing,
  DownloadingModel,
  ExtractingModel,
  Error,
};

struct VoiceStatusSnapshot {
  VoiceEngineState state{VoiceEngineState::Idle};
  bool modelReady{false};
  bool dllAvailable{false};
  float downloadProgress{0.0f};
  float inputLevel{0.0f};
  std::array<float, 7> waveBars{0.15f, 0.15f, 0.15f, 0.15f, 0.15f, 0.15f, 0.15f};
  bool speechDetected{false};
  std::string activeMicId;
  std::string activeMicName;
  std::string errorId;
  std::string lastPreviewUtf8;
  std::vector<MicDeviceInfo> devices;
};

class SherpaVoiceEngine {
 public:
  explicit SherpaVoiceEngine(std::wstring dataSubFolder = L"WristDesk");
  ~SherpaVoiceEngine();

  SherpaVoiceEngine(const SherpaVoiceEngine&) = delete;
  SherpaVoiceEngine& operator=(const SherpaVoiceEngine&) = delete;

  void refreshDevices();
  void startSession(const std::string& preferredMicId);
  void stopSession();
  void setPaused(bool paused);
  void togglePaused();
  void selectMicrophone(const std::string& deviceIdUtf8);
  void startModelDownload();
  void cancelModelDownload();
  // Requests immediate asynchronous release of cached ASR/VAD models when session is closed.
  void unloadModelsAsync();

  // Drains finalized UTF-8 utterances ready to commit into Desktop or VRC draft.
  std::vector<std::string> pollCommittedTexts();
  VoiceStatusSnapshot snapshot() const;
  bool isSessionOpen() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace wd::platform
