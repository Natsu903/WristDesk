#pragma once

#include <filesystem>
#include <mutex>
#include <string>

#include "application/ports.hpp"

namespace wd::platform {

class RotatingLogger final : public app::ILogger {
 public:
  explicit RotatingLogger(std::filesystem::path logDir, bool verbose = false);
  ~RotatingLogger() override = default;

  void setVerbose(bool verbose);
  void log(app::LogLevel level, const char* category, const std::string& message) override;
  const std::filesystem::path& currentLogPath() const { return logPath_; }

 private:
  void rotateIfNeeded(std::uintmax_t incomingBytes);

  static constexpr std::uintmax_t kMaxFileBytes = 2ULL * 1024ULL * 1024ULL;  // 2 MiB
  static constexpr int kMaxFiles = 3;

  std::filesystem::path logDir_;
  std::filesystem::path logPath_;
  bool verbose_{false};
  std::mutex mutex_;
};

class JsonSettingsStore final : public app::ISettingsStore {
 public:
  static constexpr std::uintmax_t kMaxSettingsBytes = 256ULL * 1024ULL;  // 256 KiB

  explicit JsonSettingsStore(std::filesystem::path filePath);

  domain::Result<app::Settings, domain::Error> load() override;
  domain::VoidResult save(const app::Settings& settings) override;
  bool loadedFromBackup() const { return loadedFromBackup_; }

  const std::filesystem::path& filePath() const { return filePath_; }

 private:
  std::filesystem::path filePath_;
  std::filesystem::path backupPath_;
  bool loadedFromBackup_{false};
};

}  // namespace wd::platform
