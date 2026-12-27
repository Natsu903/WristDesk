#include "platform/win32/win32_utils.hpp"
#include "ui/i18n.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace wd::platform {

namespace {
constexpr std::uint32_t kTouchPointerId = 0;  // 0-based! Must be strictly < maxCount passed to InitializeTouchInjection.
constexpr std::uint32_t kTouchMaxContacts = 2;
constexpr UINT kTrayCallbackMsg = WM_APP + 101;
constexpr UINT kMenuRecall = 1001;
constexpr UINT kMenuPause = 1002;
constexpr UINT kMenuSettings = 1003;
constexpr UINT kMenuExit = 1004;
constexpr const wchar_t* kWindowClassName = L"WristDeskHiddenShellClass";

std::string processShortNameFromPid(DWORD pid) {
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!proc) return "app";
  wchar_t pathBuf[MAX_PATH]{};
  DWORD len = MAX_PATH;
  std::string out = "app";
  if (QueryFullProcessImageNameW(proc, 0, pathBuf, &len) && len > 0) {
    std::filesystem::path p(std::wstring(pathBuf, len));
    out = wideToUtf8(p.stem().wstring());
  }
  CloseHandle(proc);
  return out;
}

bool isEditPasswordStyle(HWND hwnd) {
  if (!hwnd) return false;
  wchar_t cls[64]{};
  if (GetClassNameW(hwnd, cls, 64) > 0) {
    if (_wcsicmp(cls, L"Edit") == 0) {
      const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
      if ((style & ES_PASSWORD) != 0) return true;
    }
  }
  return false;
}

HICON loadTrayIconHandle() {
  HINSTANCE hInst = GetModuleHandleW(nullptr);
  const int cx = GetSystemMetrics(SM_CXSMICON);
  const int cy = GetSystemMetrics(SM_CYSMICON);
  HICON icon = static_cast<HICON>(
      LoadImageW(hInst, MAKEINTRESOURCEW(102), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
  if (!icon) {
    icon = static_cast<HICON>(
        LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
  }
  return icon;
}

bool addTrayIconHelper(HWND hwnd, void** ownedIconSlot) {
  HICON newIcon = loadTrayIconHandle();
  NOTIFYICONDATAW nid{};
  nid.cbSize = sizeof(nid);
  nid.hWnd = hwnd;
  nid.uID = 1;
  nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  nid.uCallbackMessage = kTrayCallbackMsg;
  nid.hIcon = newIcon ? newIcon : LoadIconW(nullptr, IDI_APPLICATION);
  wcscpy_s(nid.szTip, L"WristDesk");
  const bool added = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
  if (ownedIconSlot) {
    if (*ownedIconSlot) {
      DestroyIcon(static_cast<HICON>(*ownedIconSlot));
    }
    *ownedIconSlot = newIcon;
  } else if (newIcon) {
    DestroyIcon(newIcon);
  }
  return added;
}

}  // namespace

std::wstring utf8ToWide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) return {};
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

std::string wideToUtf8(const std::wstring& wide) {
  if (wide.empty()) return {};
  const int needed = WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
  if (needed <= 0) return {};
  std::string out(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
  return out;
}

std::filesystem::path executableDir() {
  wchar_t buf[MAX_PATH]{};
  const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0) return std::filesystem::current_path();
  return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

std::filesystem::path localAppDataDir(const std::wstring& subFolder) {
  wchar_t buf[MAX_PATH]{};
  const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
  if (n > 0 && n < MAX_PATH) {
    return std::filesystem::path(std::wstring(buf, n)) / subFolder;
  }
  return executableDir() / L"data";
}

SingleInstanceGuard::SingleInstanceGuard(const std::wstring& mutexName) {
  HANDLE h = CreateMutexW(nullptr, TRUE, mutexName.c_str());
  const DWORD err = GetLastError();
  handle_ = h;
  primary_ = (h != nullptr && err != ERROR_ALREADY_EXISTS);
}

SingleInstanceGuard::~SingleInstanceGuard() {
  if (handle_) {
    if (primary_) ReleaseMutex(static_cast<HANDLE>(handle_));
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
  }
}

Win32InputBackend::Win32InputBackend(domain::InputMode initialMode) : mode_(initialMode) {}

Win32InputBackend::~Win32InputBackend() {
  releaseAll("backend_destroyed");
}

void Win32InputBackend::setMode(domain::InputMode mode) {
  if (mode_ == mode) return;
  releaseAll("mode_switch");
  mode_ = mode;
}

domain::VoidResult Win32InputBackend::ensureInitialized() {
  if (touchInitialized_) return domain::okVoid();
  if (!InitializeTouchInjection(kTouchMaxContacts, TOUCH_FEEDBACK_DEFAULT)) {
    const auto err = static_cast<std::int32_t>(GetLastError());
    return domain::Error::make(
        domain::ErrorDomain::Input, "touch.init_failed", err, domain::RecoveryKind::FallbackMode);
  }
  touchInitialized_ = true;
  return domain::okVoid();
}

domain::InputReceipt Win32InputBackend::injectTouchState(
    std::uint32_t flags, std::int32_t x, std::int32_t y, const char* op) {
  domain::InputReceipt rc{};
  rc.requested = 1;
  rc.operation = op;

  if (!touchInitialized_) {
    auto init = ensureInitialized();
    if (!init) {
      rc.errorDomain = domain::ErrorDomain::Input;
      rc.nativeError = init.error().nativeCode;
      rc.fatalFault = true;
      return rc;
    }
  }

  // Clamp contact rectangle to valid virtual desktop bounds & omit out-of-range pressure (fixes B03!).
  // Microsoft docs specify POINTER_TOUCH_INFO.pressure must be in [0..1024] when TOUCH_MASK_PRESSURE is set.
  POINTER_TOUCH_INFO contact{};
  contact.pointerInfo.pointerType = PT_TOUCH;
  contact.pointerInfo.pointerId = kTouchPointerId;
  contact.pointerInfo.ptPixelLocation.x = x;
  contact.pointerInfo.ptPixelLocation.y = y;
  // Note: Win32 InjectTouchInput rejects non-zero ptPixelLocationRaw / rcContactRaw with ERROR_INVALID_PARAMETER (87).
  contact.pointerInfo.pointerFlags = flags;
  contact.touchFlags = TOUCH_FLAG_NONE;
  contact.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_ORIENTATION;
  contact.orientation = 90;
  contact.pressure = 0;

  if (virtualBounds_.valid()) {
    contact.rcContact.left = std::clamp<LONG>(x - 2, virtualBounds_.left, virtualBounds_.right - 1);
    contact.rcContact.top = std::clamp<LONG>(y - 2, virtualBounds_.top, virtualBounds_.bottom - 1);
    contact.rcContact.right = std::clamp<LONG>(x + 2, contact.rcContact.left + 1, virtualBounds_.right);
    contact.rcContact.bottom = std::clamp<LONG>(y + 2, contact.rcContact.top + 1, virtualBounds_.bottom);
  } else {
    contact.rcContact.left = x - 2;
    contact.rcContact.top = y - 2;
    contact.rcContact.right = x + 2;
    contact.rcContact.bottom = y + 2;
  }

  for (int attempt = 0; attempt < 3; ++attempt) {
    if (InjectTouchInput(1, &contact)) {
      rc.succeeded = 1;
      lastTouchUpdateTime_ = domain::SystemClock{}.now();
      return rc;
    }
    const DWORD err = GetLastError();
    if (err != ERROR_NOT_READY || attempt == 2) {
      rc.errorDomain = domain::ErrorDomain::Input;
      rc.nativeError = static_cast<std::int32_t>(err);
      rc.fatalFault = true;
      return rc;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::touchDown(std::int32_t screenX, std::int32_t screenY) {
  if (ledger_.touchActive()) {
    auto cancelRc = touchCancel(ledger_.lastTouchX(), ledger_.lastTouchY());
    if (cancelRc.errorDomain != domain::ErrorDomain::None) {
      return cancelRc;
    }
  }
  auto rc = injectTouchState(
      POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_DOWN,
      screenX, screenY, "touch_down");
  if (rc.succeeded == 1) {
    ledger_.recordTouchDown(kTouchPointerId, screenX, screenY);
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::touchMove(std::int32_t screenX, std::int32_t screenY) {
  if (!ledger_.touchActive()) return {};
  auto rc = injectTouchState(
      POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE,
      screenX, screenY, "touch_update");
  if (rc.succeeded == 1) {
    ledger_.recordTouchUpdate(screenX, screenY);
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::touchUp(std::int32_t screenX, std::int32_t screenY) {
  if (!ledger_.touchActive()) return {};
  if (!ledger_.hasTouchUpdate() || ledger_.lastTouchX() != screenX || ledger_.lastTouchY() != screenY) {
    auto upd = injectTouchState(
        POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT | POINTER_FLAG_UPDATE,
        screenX, screenY, "touch_final_update");
    if (upd.succeeded == 1) {
      ledger_.recordTouchUpdate(screenX, screenY);
    } else {
      return upd;
    }
  }
  auto rc = injectTouchState(POINTER_FLAG_UP, ledger_.lastTouchX(), ledger_.lastTouchY(), "touch_up");
  if (rc.succeeded == 1) {
    ledger_.clearTouch();
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::touchCancel(std::int32_t screenX, std::int32_t screenY) {
  if (!ledger_.touchActive()) return {};
  const std::int32_t x = ledger_.hasTouchUpdate() ? ledger_.lastTouchX() : screenX;
  const std::int32_t y = ledger_.hasTouchUpdate() ? ledger_.lastTouchY() : screenY;
  auto rc = injectTouchState(POINTER_FLAG_CANCELED | POINTER_FLAG_UP, x, y, "touch_cancel");
  // Do NOT falsely clear touch ledger if cancel failed! (fixes B04)
  if (rc.succeeded == 1) {
    ledger_.clearTouch();
  }
  return rc;
}

std::uint32_t Win32InputBackend::mapButtonFlag(domain::MouseButton button, bool down) const {
  const bool swapped = (GetSystemMetrics(SM_SWAPBUTTON) != 0);
  const bool physicalLeft = (button == domain::MouseButton::Primary) ? !swapped : swapped;
  if (physicalLeft) return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
  return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
}

domain::InputReceipt Win32InputBackend::mouseMove(std::int32_t absX, std::int32_t absY) {
  INPUT inp{};
  inp.type = INPUT_MOUSE;
  inp.mi.dx = std::clamp(absX, 0, 65535);
  inp.mi.dy = std::clamp(absY, 0, 65535);
  inp.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;

  domain::InputReceipt rc{};
  rc.requested = 1;
  rc.operation = "mouse_move";
  rc.succeeded = SendInput(1, &inp, sizeof(INPUT));
  if (rc.succeeded == 1) {
    lastAbsMouseX_ = inp.mi.dx;
    lastAbsMouseY_ = inp.mi.dy;
    hasMousePos_ = true;
  } else {
    hasMousePos_ = false;  // Do not reuse stale coordinates after failed move (fixes Z02!).
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.nativeError = static_cast<std::int32_t>(GetLastError());
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::mouseButtonDown(domain::MouseButton button) {
  INPUT inp{};
  inp.type = INPUT_MOUSE;
  inp.mi.dwFlags = mapButtonFlag(button, true);
  if (hasMousePos_) {
    inp.mi.dx = lastAbsMouseX_;
    inp.mi.dy = lastAbsMouseY_;
    inp.mi.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  }

  domain::InputReceipt rc{};
  rc.requested = 1;
  rc.operation = "mouse_down";
  rc.succeeded = SendInput(1, &inp, sizeof(INPUT));
  if (rc.succeeded == 1) {
    ledger_.recordMouseDown(button);
  } else {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.nativeError = static_cast<std::int32_t>(GetLastError());
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::mouseButtonUp(domain::MouseButton button) {
  const bool isDown = (button == domain::MouseButton::Primary)
                          ? ledger_.mousePrimaryDown()
                          : ledger_.mouseSecondaryDown();
  if (!isDown) return {};

  INPUT inp{};
  inp.type = INPUT_MOUSE;
  inp.mi.dwFlags = mapButtonFlag(button, false);

  domain::InputReceipt rc{};
  rc.requested = 1;
  rc.operation = "mouse_up";
  rc.succeeded = SendInput(1, &inp, sizeof(INPUT));
  if (rc.succeeded == 1) {
    ledger_.clearMouse(button);
  } else {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.nativeError = static_cast<std::int32_t>(GetLastError());
    rc.fatalFault = true;
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::mouseWheel(std::int32_t wheelDelta) {
  if (wheelDelta == 0) return {};
  INPUT inp{};
  inp.type = INPUT_MOUSE;
  inp.mi.dwFlags = MOUSEEVENTF_WHEEL;
  inp.mi.mouseData = static_cast<DWORD>(wheelDelta);

  domain::InputReceipt rc{};
  rc.requested = 1;
  rc.operation = "mouse_wheel";
  rc.succeeded = SendInput(1, &inp, sizeof(INPUT));
  if (rc.succeeded != 1) {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.nativeError = static_cast<std::int32_t>(GetLastError());
  }
  return rc;
}

domain::InputReceipt Win32InputBackend::tick(domain::TimePoint now) {
  if (ledger_.touchActive() && domain::toMilliseconds(now - lastTouchUpdateTime_) >= 16.0) {
    return touchMove(ledger_.lastTouchX(), ledger_.lastTouchY());
  }
  return {};
}

domain::InputReceipt Win32InputBackend::releaseAll(const std::string& /*reason*/) {
  domain::InputReceipt result{};
  if (ledger_.touchActive()) {
    auto rc = touchCancel(ledger_.lastTouchX(), ledger_.lastTouchY());
    if (rc.errorDomain != domain::ErrorDomain::None) result = rc;
  }
  if (ledger_.mousePrimaryDown()) {
    auto rc = mouseButtonUp(domain::MouseButton::Primary);
    if (rc.errorDomain != domain::ErrorDomain::None) result = rc;
  }
  if (ledger_.mouseSecondaryDown()) {
    auto rc = mouseButtonUp(domain::MouseButton::Secondary);
    if (rc.errorDomain != domain::ErrorDomain::None) result = rc;
  }
  // Never clear ledger if any release failed! (fixes B04)
  return result;
}

void Win32InputBackend::onSystemDisplayChange() {
  // Windows automatically cancels active touch contacts on WM_DISPLAYCHANGE.
  // Mouse buttons MUST remain in the ledger so releaseAll explicitly sends mouse UP! (fixes B04)
  ledger_.clearTouch();
  hasMousePos_ = false;
}

std::optional<domain::FocusTicket> Win32FocusProbe::probeCurrentFocus(domain::FocusEpoch epoch) {
  HWND fg = GetForegroundWindow();
  if (!fg) return std::nullopt;

  DWORD pid = 0;
  const DWORD tid = GetWindowThreadProcessId(fg, &pid);
  if (tid == 0 || pid == 0) return std::nullopt;

  GUITHREADINFO gti{};
  gti.cbSize = sizeof(GUITHREADINFO);
  if (!GetGUIThreadInfo(tid, &gti)) {
    return std::nullopt;
  }
  if ((gti.flags & (GUI_INMENUMODE | GUI_INMOVESIZE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) != 0) {
    return std::nullopt;
  }

  domain::FocusTicket t{};
  t.epoch = epoch;
  t.topHwnd = reinterpret_cast<std::uint64_t>(fg);
  t.focusChildHwnd = reinterpret_cast<std::uint64_t>(gti.hwndFocus);
  t.processId = pid;
  t.threadId = tid;
  t.appShortName = processShortNameFromPid(pid);
  t.isPasswordField = isEditPasswordStyle(gti.hwndFocus);
  return t;
}

bool Win32FocusProbe::validateTicket(const domain::FocusTicket& ticket) const {
  if (!ticket.valid() || ticket.isPasswordField) return false;
  HWND fg = GetForegroundWindow();
  if (reinterpret_cast<std::uint64_t>(fg) != ticket.topHwnd) return false;
  DWORD pid = 0;
  const DWORD tid = GetWindowThreadProcessId(fg, &pid);
  if (pid != ticket.processId || tid != ticket.threadId) return false;
  if (ticket.focusChildHwnd != 0) {
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(GUITHREADINFO);
    if (!GetGUIThreadInfo(tid, &gti) ||
        reinterpret_cast<std::uint64_t>(gti.hwndFocus) != ticket.focusChildHwnd) {
      return false;
    }
  }
  return true;
}

bool Win32FocusProbe::hasHostModifierHeld() const {
  return ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
         ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) ||
         ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
         ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
}

domain::InputReceipt Win32TextCommitter::commit(
    const domain::TextDispatchCommand& cmd, const app::IFocusProbe& focus) {
  domain::InputReceipt rc{};
  rc.operation = (cmd.kind == domain::TextDispatchKind::UnicodeText) ? "commit_unicode" : "commit_vk";

  if (!focus.validateTicket(cmd.ticket)) {
    rc.errorDomain = domain::ErrorDomain::Focus;
    rc.operation = "focus_ticket_invalid";
    return rc;
  }
  if (focus.hasHostModifierHeld()) {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.operation = "modifier_conflict";
    return rc;
  }

  std::vector<INPUT> inputs;
  if (cmd.kind == domain::TextDispatchKind::UnicodeText) {
    auto utf16Res = domain::decodeUtf8ToUtf16(cmd.textUtf8);
    if (!utf16Res) {
      rc.errorDomain = domain::ErrorDomain::Ime;
      rc.operation = "utf8_decode_failed";
      return rc;
    }
    const auto& utf16 = utf16Res.value();
    inputs.reserve(utf16.size() * 2);
    for (char16_t unit : utf16) {
      INPUT down{};
      down.type = INPUT_KEYBOARD;
      down.ki.wVk = 0;
      down.ki.wScan = static_cast<WORD>(unit);
      down.ki.dwFlags = KEYEVENTF_UNICODE;
      inputs.push_back(down);

      INPUT up = down;
      up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
      inputs.push_back(up);
    }
  } else if (cmd.kind == domain::TextDispatchKind::VirtualKey) {
    const DWORD ext = cmd.extendedKey ? KEYEVENTF_EXTENDEDKEY : 0;
    if (cmd.ctrlModifier) {
      inputs.reserve(4);
      INPUT ctrlDown{};
      ctrlDown.type = INPUT_KEYBOARD;
      ctrlDown.ki.wVk = VK_CONTROL;
      inputs.push_back(ctrlDown);

      INPUT keyDown{};
      keyDown.type = INPUT_KEYBOARD;
      keyDown.ki.wVk = cmd.vkCode;
      keyDown.ki.dwFlags = ext;
      inputs.push_back(keyDown);

      INPUT keyUp = keyDown;
      keyUp.ki.dwFlags = ext | KEYEVENTF_KEYUP;
      inputs.push_back(keyUp);

      INPUT ctrlUp = ctrlDown;
      ctrlUp.ki.dwFlags = KEYEVENTF_KEYUP;
      inputs.push_back(ctrlUp);
    } else {
      INPUT down{};
      down.type = INPUT_KEYBOARD;
      down.ki.wVk = cmd.vkCode;
      down.ki.dwFlags = ext;
      inputs.push_back(down);

      INPUT up = down;
      up.ki.dwFlags = ext | KEYEVENTF_KEYUP;
      inputs.push_back(up);
    }
  }

  if (inputs.empty()) return rc;
  rc.requested = static_cast<std::uint32_t>(inputs.size());
  rc.succeeded = SendInput(rc.requested, inputs.data(), sizeof(INPUT));
  if (rc.succeeded != rc.requested) {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.nativeError = static_cast<std::int32_t>(GetLastError());
    rc.operation = (rc.succeeded > 0) ? "text_partial_failed" : "text_send_failed";
    if (cmd.kind == domain::TextDispatchKind::VirtualKey && cmd.ctrlModifier) {
      // Release any keys left down in reverse order so Ctrl/key cannot stay stuck.
      if (rc.succeeded == 2) {
        if (SendInput(2, &inputs[2], sizeof(INPUT)) != 2) {
          rc.fatalFault = true;
        }
      } else if (rc.succeeded == 1 || rc.succeeded == 3) {
        if (SendInput(1, &inputs[3], sizeof(INPUT)) != 1) {
          rc.fatalFault = true;
        }
      }
    } else if ((rc.succeeded % 2) == 1 && rc.succeeded < inputs.size()) {
      // If an odd number of events succeeded, send ONLY the paired KEYUP for the unpaired DOWN (fixes B04/R07!).
      INPUT pairingUp = inputs[rc.succeeded];
      pairingUp.ki.dwFlags |= KEYEVENTF_KEYUP;
      if (SendInput(1, &pairingUp, sizeof(INPUT)) != 1) {
        rc.fatalFault = true;
      }
    }
  }
  return rc;
}

std::uint32_t clipboardSequenceNumber() {
  return static_cast<std::uint32_t>(GetClipboardSequenceNumber());
}

bool hasClipboardContent() {
  return CountClipboardFormats() > 0;
}

namespace {

domain::InputReceipt sendCtrlKeyShortcut(std::uint16_t vk, const char* op) {
  domain::InputReceipt rc{};
  rc.operation = op;

  if (((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
      ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) ||
      ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
      ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0)) {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.operation = "modifier_conflict";
    return rc;
  }

  INPUT inputs[4]{};
  inputs[0].type = INPUT_KEYBOARD;
  inputs[0].ki.wVk = VK_CONTROL;
  inputs[1].type = INPUT_KEYBOARD;
  inputs[1].ki.wVk = vk;
  inputs[2].type = INPUT_KEYBOARD;
  inputs[2].ki.wVk = vk;
  inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
  inputs[3].type = INPUT_KEYBOARD;
  inputs[3].ki.wVk = VK_CONTROL;
  inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;

  rc.requested = 4;
  rc.succeeded = SendInput(4, inputs, sizeof(INPUT));
  if (rc.succeeded != rc.requested) {
    rc.errorDomain = domain::ErrorDomain::Input;
    rc.nativeError = static_cast<std::int32_t>(GetLastError());
    // Release any keys left down in reverse order so Ctrl/key can never stay stuck.
    if (rc.succeeded == 2) {
      if (SendInput(2, &inputs[2], sizeof(INPUT)) != 2) {
        rc.fatalFault = true;
      }
    } else if (rc.succeeded == 1 || rc.succeeded == 3) {
      if (SendInput(1, &inputs[3], sizeof(INPUT)) != 1) {
        rc.fatalFault = true;
      }
    }
  }
  return rc;
}

}  // namespace

domain::InputReceipt sendCopyShortcut() {
  return sendCtrlKeyShortcut('C', "copy_shortcut");
}

domain::InputReceipt sendPasteShortcut() {
  return sendCtrlKeyShortcut('V', "paste_shortcut");
}

namespace {

struct ShellThunkData {
  Win32Shell::Callbacks* callbacks{nullptr};
  void** trayIcon{nullptr};
  const std::atomic<std::uint8_t>* locale{nullptr};
  UINT activateMsg{0};
  UINT taskbarCreatedMsg{0};
};

ShellThunkData g_thunk{};

LRESULT CALLBACK ShellWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  auto* data = reinterpret_cast<ShellThunkData*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    return TRUE;
  }
  if (!data || !data->callbacks) {
    return DefWindowProcW(hwnd, msg, wParam, lParam);
  }

  if (data->taskbarCreatedMsg != 0 && msg == data->taskbarCreatedMsg) {
    addTrayIconHelper(hwnd, data->trayIcon);
    return 0;
  }

  if (data->activateMsg != 0 && msg == data->activateMsg) {
    if (data->callbacks->onShowSettings) data->callbacks->onShowSettings();
    return 0;
  }

  if (msg == kTrayCallbackMsg) {
    if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
      if (data->callbacks->onRecall) data->callbacks->onRecall();
    } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
      HMENU menu = CreatePopupMenu();
      if (menu) {
        const auto loc = data->locale
                             ? static_cast<ui::UiLocale>(data->locale->load(std::memory_order_acquire))
                             : ui::UiLocale::ZhCn;
        AppendMenuW(menu, MF_STRING, kMenuRecall, utf8ToWide(ui::tr(loc, ui::StrId::TrayRecall)).c_str());
        AppendMenuW(menu, MF_STRING, kMenuPause, utf8ToWide(ui::tr(loc, ui::StrId::TrayPauseResume)).c_str());
        AppendMenuW(menu, MF_STRING, kMenuSettings, utf8ToWide(ui::tr(loc, ui::StrId::TraySettings)).c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuExit, utf8ToWide(ui::tr(loc, ui::StrId::TrayQuit)).c_str());
        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
      }
    }
    return 0;
  }

  if (msg == WM_COMMAND) {
    switch (LOWORD(wParam)) {
      case kMenuRecall:
        if (data->callbacks->onRecall) data->callbacks->onRecall();
        break;
      case kMenuPause:
        if (data->callbacks->onTogglePause) data->callbacks->onTogglePause();
        break;
      case kMenuSettings:
        if (data->callbacks->onShowSettings) data->callbacks->onShowSettings();
        break;
      case kMenuExit:
        if (data->callbacks->onExit) data->callbacks->onExit();
        break;
      default:
        break;
    }
    return 0;
  }

  if (msg == WM_WTSSESSION_CHANGE) {
    if (wParam == WTS_SESSION_LOCK || wParam == WTS_CONSOLE_DISCONNECT) {
      if (data->callbacks->onSessionLockChanged) data->callbacks->onSessionLockChanged(true);
    } else if (wParam == WTS_SESSION_UNLOCK || wParam == WTS_CONSOLE_CONNECT) {
      if (data->callbacks->onSessionLockChanged) data->callbacks->onSessionLockChanged(false);
    }
    return 0;
  }

  if (msg == WM_DISPLAYCHANGE) {
    if (data->callbacks->onDisplayChanged) data->callbacks->onDisplayChanged();
    return 0;
  }

  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

Win32Shell::Win32Shell() = default;
Win32Shell::~Win32Shell() { destroy(); }

domain::VoidResult Win32Shell::create(Callbacks callbacks, const std::wstring& activateMsgName) {
  callbacks_ = std::move(callbacks);
  activateMsg_ = RegisterWindowMessageW(activateMsgName.c_str());
  taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
  g_thunk.callbacks = &callbacks_;
  g_thunk.trayIcon = &trayIcon_;
  g_thunk.locale = &locale_;
  g_thunk.activateMsg = activateMsg_;
  g_thunk.taskbarCreatedMsg = taskbarCreatedMsg_;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = ShellWndProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = kWindowClassName;
  RegisterClassExW(&wc);

  // Hidden TOP-LEVEL window (NOT HWND_MESSAGE!) so WM_DISPLAYCHANGE, TaskbarCreated,
  // and single-instance broadcasts actually arrive (fixes B06, H06).
  HWND hwnd = CreateWindowExW(
      WS_EX_TOOLWINDOW, kWindowClassName, L"WristDesk", WS_POPUP,
      0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), &g_thunk);
  if (!hwnd) {
    return domain::Error::make(domain::ErrorDomain::Io, "shell.hwnd_failed", static_cast<std::int32_t>(GetLastError()));
  }
  hwnd_ = hwnd;

  wtsRegistered_ = (WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION) != FALSE);

  trayAdded_ = addTrayIconHelper(hwnd, &trayIcon_);
  return domain::okVoid();
}

void Win32Shell::destroy() {
  if (hwnd_) {
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (trayAdded_) {
      NOTIFYICONDATAW nid{};
      nid.cbSize = sizeof(nid);
      nid.hWnd = hwnd;
      nid.uID = 1;
      Shell_NotifyIconW(NIM_DELETE, &nid);
      trayAdded_ = false;
    }
    if (wtsRegistered_) {
      WTSUnRegisterSessionNotification(hwnd);
      wtsRegistered_ = false;
    }
    DestroyWindow(hwnd);
    hwnd_ = nullptr;
  }
  if (trayIcon_) {
    DestroyIcon(static_cast<HICON>(trayIcon_));
    trayIcon_ = nullptr;
  }
  g_thunk.trayIcon = nullptr;
}

void Win32Shell::pumpMessages() {
  MSG msg{};
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

void Win32Shell::setTooltip(const std::wstring& tooltip) {
  if (!hwnd_ || !trayAdded_) return;
  NOTIFYICONDATAW nid{};
  nid.cbSize = sizeof(nid);
  nid.hWnd = static_cast<HWND>(hwnd_);
  nid.uID = 1;
  nid.uFlags = NIF_TIP;
  wcsncpy_s(nid.szTip, tooltip.c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void Win32Shell::setLocale(const std::string& locale) {
  locale_.store(static_cast<std::uint8_t>(ui::parseUiLocale(locale)), std::memory_order_release);
}

void Win32Shell::postQuit() {
  if (hwnd_) PostMessageW(static_cast<HWND>(hwnd_), WM_CLOSE, 0, 0);
}

}  // namespace wd::platform
