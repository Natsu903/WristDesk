#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include "application/ports.hpp"

struct rime_api_t;

namespace wd::platform {

// Offline librime 1.18.0 C API adapter (spec Ch. 13.3).
// Dynamically loads rime.dll from the application directory so missing DLLs degrade cleanly
// to English-only mode without crashing or blocking startup.
class RimeEngine final : public app::IPinyinEngine {
 public:
  explicit RimeEngine(std::filesystem::path dllPath = {});
  ~RimeEngine() override;

  RimeEngine(const RimeEngine&) = delete;
  RimeEngine& operator=(const RimeEngine&) = delete;

  domain::VoidResult initialize(
      const std::string& sharedDataDirUtf8,
      const std::string& userDataDirUtf8,
      const std::string& schemaId,
      bool enableUserDict) override;

  void shutdown() override;
  bool isAvailable() const override { return available_; }
  std::string engineVersion() const override { return version_; }
  std::uint64_t sessionId() const { return sessionId_; }

  domain::ImeResult processIntent(const domain::KeyIntent& intent) override;
  void clearComposition() override;
  domain::VoidResult clearUserData(const std::string& userDataDirUtf8) override;

 private:
  domain::ImeResult readState(bool emitCommit);

  std::filesystem::path dllPath_;
  void* module_{nullptr};
  rime_api_t* api_{nullptr};
  std::uintptr_t session_{0};
  bool initialized_{false};
  bool available_{false};
  std::string version_;
  std::string sharedDir_;
  std::string userDir_;
  domain::CompositionId compId_{1};
  std::uint64_t editSeq_{0};
  domain::CommitId nextCommitId_{1};
  std::uint64_t sessionId_{0};
  std::uint64_t nextSessionId_{1};
};

}  // namespace wd::platform
