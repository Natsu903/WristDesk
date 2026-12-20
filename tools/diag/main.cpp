// WristDeskDiag: standalone Win32 input diagnostic window (spec Ch. 9.4)
// Shows WM_POINTER*, WM_MOUSE*, WM_CHAR event types, coordinates, order, and counters.
// Includes 3x3 target grid, scrollable list, draggable rect, two edit boxes, and foreground button.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <deque>
#include <string>

namespace {

constexpr int kIdEdit1 = 201;
constexpr int kIdEdit2 = 202;
constexpr int kIdList = 203;
constexpr int kIdBtnClear = 204;

HWND g_logBox = nullptr;
std::deque<std::wstring> g_events;
int g_eventCounter = 0;

RECT g_dragRect{520, 120, 620, 200};
bool g_dragging = false;
POINT g_dragOffset{};

void appendLog(const std::wstring& line) {
  ++g_eventCounter;
  g_events.push_back(L"#" + std::to_wstring(g_eventCounter) + L" " + line);
  while (g_events.size() > 18) g_events.pop_front();
  if (g_logBox) {
    std::wstring all;
    for (const auto& s : g_events) {
      all += s + L"\r\n";
    }
    SetWindowTextW(g_logBox, all.c_str());
  }
}

LRESULT CALLBACK DiagWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  switch (msg) {
    case WM_CREATE: {
      CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                      20, 320, 320, 32, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdEdit1)), nullptr, nullptr);
      CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                      360, 320, 320, 32, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdEdit2)), nullptr, nullptr);
      HWND list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", nullptr,
                                  WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                                  700, 20, 240, 280, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdList)), nullptr, nullptr);
      for (int i = 1; i <= 40; ++i) {
        std::wstring item = L"列表项 " + std::to_wstring(i);
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.c_str()));
      }
      CreateWindowExW(0, L"BUTTON", L"清空日志", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                      700, 320, 120, 32, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnClear)), nullptr, nullptr);
      g_logBox = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                 WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
                                 20, 370, 920, 240, hwnd, nullptr, nullptr, nullptr);
      return 0;
    }

    case WM_COMMAND:
      if (LOWORD(wParam) == kIdBtnClear) {
        g_events.clear();
        g_eventCounter = 0;
        SetWindowTextW(g_logBox, L"");
      } else if (HIWORD(wParam) == EN_CHANGE && (LOWORD(wParam) == kIdEdit1 || LOWORD(wParam) == kIdEdit2)) {
        // Log control ID and text length ONLY (no plaintext saved/leaked - audit 7.1).
        HWND edit = reinterpret_cast<HWND>(lParam);
        const int len = GetWindowTextLengthW(edit);
        appendLog(L"EN_CHANGE ctrl=" + std::to_wstring(LOWORD(wParam)) + L" len=" + std::to_wstring(len));
      }
      return 0;

    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP: {
      POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      ScreenToClient(hwnd, &pt);
      const wchar_t* tag = (msg == WM_POINTERDOWN) ? L"WM_POINTERDOWN"
                           : (msg == WM_POINTERUP) ? L"WM_POINTERUP"
                                                   : L"WM_POINTERUPDATE";
      appendLog(std::wstring(tag) + L" id=" + std::to_wstring(GET_POINTERID_WPARAM(wParam)) +
                L" x=" + std::to_wstring(pt.x) + L" y=" + std::to_wstring(pt.y));
      break;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP: {
      const int x = GET_X_LPARAM(lParam);
      const int y = GET_Y_LPARAM(lParam);
      POINT pt{x, y};
      if (msg == WM_LBUTTONDOWN && PtInRect(&g_dragRect, pt)) {
        g_dragging = true;
        g_dragOffset = {x - g_dragRect.left, y - g_dragRect.top};
        SetCapture(hwnd);
      } else if (msg == WM_LBUTTONUP && g_dragging) {
        g_dragging = false;
        ReleaseCapture();
      }
      const wchar_t* tag = (msg == WM_LBUTTONDOWN) ? L"LBUTTONDOWN"
                           : (msg == WM_LBUTTONUP) ? L"LBUTTONUP"
                           : (msg == WM_RBUTTONDOWN) ? L"RBUTTONDOWN" : L"RBUTTONUP";
      appendLog(std::wstring(tag) + L" x=" + std::to_wstring(x) + L" y=" + std::to_wstring(y));
      break;
    }

    case WM_MOUSEMOVE:
      if (g_dragging) {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        const int w = g_dragRect.right - g_dragRect.left;
        const int h = g_dragRect.bottom - g_dragRect.top;
        g_dragRect = {x - g_dragOffset.x, y - g_dragOffset.y,
                      x - g_dragOffset.x + w, y - g_dragOffset.y + h};
        InvalidateRect(hwnd, nullptr, TRUE);
      }
      break;

    case WM_MOUSEWHEEL:
      appendLog(L"WM_MOUSEWHEEL delta=" + std::to_wstring(GET_WHEEL_DELTA_WPARAM(wParam)));
      break;

    case WM_CHAR:
      appendLog(L"WM_CHAR len=1 (non-plaintext)");
      break;

    case WM_PAINT: {
      PAINTSTRUCT ps{};
      HDC hdc = BeginPaint(hwnd, &ps);
      // 3x3 target grid
      for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
          RECT cell{20 + c * 150, 20 + r * 92, 160 + c * 150, 102 + r * 92};
          FillRect(hdc, &cell, static_cast<HBRUSH>(GetStockObject(LTGRAY_BRUSH)));
          FrameRect(hdc, &cell, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
          std::wstring label = L"靶点 " + std::to_wstring(r * 3 + c + 1);
          DrawTextW(hdc, label.c_str(), -1, &cell, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
      }
      // Draggable box
      HBRUSH dragBr = CreateSolidBrush(RGB(97, 227, 195));
      FillRect(hdc, &g_dragRect, dragBr);
      DeleteObject(dragBr);
      DrawTextW(hdc, L"可拖动方块", -1, &g_dragRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      EndPaint(hwnd, &ps);
      return 0;
    }

    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = DiagWndProc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = L"WristDeskDiagClass";
  RegisterClassExW(&wc);

  HWND hwnd = CreateWindowExW(
      0, wc.lpszClassName, L"WristDesk 输入诊断工具 (T06-T12)",
      WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 980, 680,
      nullptr, nullptr, hInst, nullptr);
  if (!hwnd) return 1;

  ShowWindow(hwnd, nCmdShow);
  UpdateWindow(hwnd);

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}
