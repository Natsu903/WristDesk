#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "application/ports.hpp"

namespace wd::platform {

std::wstring utf8ToWide(const std::string& utf8);
std::string wideToUtf8(const std::wstring& wide);
std::filesystem::path executableDir();
std::filesystem::path localAppDataDir(const std::wstring& subFolder = L"WristDesk");

class SingleInstanceGuard {
 public:
  explicit SingleInstanceGuard(const std::wstring& mutexName);
  ~SingleInstanceGuard();

  SingleInstanceGuard(const SingleInstanceGuard&) = delete;
  SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

  bool isPrimary() const { return primary_; }

 private:
  void* handle_{nullptr};
  bool primary_{false};
};

// Real Win32 Touch + Mouse backend enforcing InputLedger invariants (fixes B03, B04).
class Win32InputBackend final : public app::IInputBackend {
 public:
  explicit Win32InputBackend(domain::InputMode initialMode = domain::InputMode::Touch);
  ~Win32InputBackend() override;

  domain::InputMode mode() const override { return mode_; }
  void setMode(domain::InputMode mode);

  domain::VoidResult ensureInitialized() override;
  domain::InputReceipt touchDown(std::int32_t screenX, std::int32_t screenY) override;
  domain::InputReceipt touchMove(std::int32_t screenX, std::int32_t screenY) override;
  domain::InputReceipt touchUp(std::int32_t screenX, std::int32_t screenY) override;
  domain::InputReceipt touchCancel(std::int32_t screenX, std::int32_t screenY) override;
  domain::InputReceipt mouseMove(std::int32_t absX, std::int32_t absY) override;
  domain::InputReceipt mouseButtonDown(domain::MouseButton button) override;
  domain::InputReceipt mouseButtonUp(domain::MouseButton button) override;
  domain::InputReceipt mouseWheel(std::int32_t wheelDelta) override;
  domain::InputReceipt tick(domain::TimePoint now) override;
  domain::InputReceipt releaseAll(const std::string& reason) override;
  bool isLedgerEmpty() const override { return ledger_.isEmpty(); }

  void onSystemDisplayChange();
  void setLastUpdateTime(domain::TimePoint now) { lastTouchUpdateTime_ = now; }
  void setVirtualDesktopBounds(const domain::RectI& bounds) { virtualBounds_ = bounds; }

 private:
  domain::InputReceipt injectTouchState(std::uint32_t flags, std::int32_t x, std::int32_t y, const char* op);
  std::uint32_t mapButtonFlag(domain::MouseButton button, bool down) const;

  domain::InputMode mode_{domain::InputMode::Touch};
  bool touchInitialized_{false};
  domain::InputLedger ledger_{};
  domain::TimePoint lastTouchUpdateTime_{};
  domain::RectI virtualBounds_{0, 0, 1920, 1080};
  std::int32_t lastAbsMouseX_{0};
  std::int32_t lastAbsMouseY_{0};
  bool hasMousePos_{false};
};

class Win32FocusProbe final : public app::IFocusProbe {
 public:
  std::optional<domain::FocusTicket> probeCurrentFocus(domain::FocusEpoch epoch) override;
  bool validateTicket(const domain::FocusTicket& ticket) const override;
  bool hasHostModifierHeld() const override;
};

class Win32TextCommitter final : public app::ITextCommitter {
 public:
  domain::InputReceipt commit(const domain::TextDispatchCommand& cmd, const app::IFocusProbe& focus) override;
};

// Zero-lock privacy-safe clipboard checks (never reads clipboard content).
std::uint32_t clipboardSequenceNumber();
bool hasClipboardContent();

// Sends Ctrl+C / Ctrl+V via SendInput with host modifier conflict check and paired KEYUP recovery.
domain::InputReceipt sendCopyShortcut();
domain::InputReceipt sendPasteShortcut();

// Hidden top-level window (NOT HWND_MESSAGE!) so WM_DISPLAYCHANGE, TaskbarCreated,
// and single-instance broadcast messages are all delivered properly (fixes B06, H06).
class Win32Shell {
 public:
  struct Callbacks {
    std::function<void()> onRecall;
    std::function<void()> onTogglePause;
    std::function<void()> onShowSettings;
    std::function<void()> onExit;
    std::function<void(bool locked)> onSessionLockChanged;
    std::function<void()> onDisplayChanged;
  };

  Win32Shell();
  ~Win32Shell();

  domain::VoidResult create(Callbacks callbacks, const std::wstring& activateMsgName = L"WristDesk_Activate_Existing_Instance");
  void destroy();
  void pumpMessages();
  void setTooltip(const std::wstring& tooltip);
  void setLocale(const std::string& locale);
  void postQuit();
  bool hasTrayIcon() const { return trayAdded_; }
  bool hasSessionNotification() const { return wtsRegistered_; }

  std::uint32_t activateMessageId() const { return activateMsg_; }

 private:
  void* hwnd_{nullptr};
  void* trayIcon_{nullptr};
  Callbacks callbacks_{};
  std::uint32_t activateMsg_{0};
  std::uint32_t taskbarCreatedMsg_{0};
  bool trayAdded_{false};
  bool wtsRegistered_{false};
  std::atomic<std::uint8_t> locale_{0};
};

}  // namespace wd::platform
