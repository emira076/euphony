// Native Windows 10/11 Frameless / Borderless Desktop Chrome for InnerTune-Blood.
// Removes the native gray Windows title bar via WM_NCCALCSIZE while preserving:
//   - Native Windows 11 rounded corners & DWM drop shadow
//   - Native Aero Snap, Win+Arrow tiling, double-click titlebar to maximize
//   - Smooth 6px edge & corner resizing
//   - Native drag-to-move on empty top-bar regions (HTCAPTION)

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif

static HWND g_hwnd = NULL;
static WNDPROC g_orig_proc = NULL;
static volatile LONG g_is_ambient = 0;
static volatile LONG g_applied = 0;
static volatile LONG g_nav_back_pending = 0;
static volatile LONG g_nav_fwd_pending = 0;

static float get_dpi_scale(HWND hwnd) {
    // Dynamically resolve GetDpiForWindow (Win10 1607+) so we stay compatible everywhere
    typedef UINT (WINAPI *GetDpiForWindowFn)(HWND);
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        GetDpiForWindowFn fn = (GetDpiForWindowFn)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT dpi = fn(hwnd);
            if (dpi >= 72 && dpi <= 480) return (float)dpi / 96.0f;
        }
    }
    return 1.0f;
}

static LRESULT CALLBACK frameless_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                NCCALCSIZE_PARAMS *ncp = (NCCALCSIZE_PARAMS *)lParam;
                if (IsZoomed(hwnd)) {
                    // Prevent maximized content from overflowing past the monitor work area
                    int fx = GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                    int fy = GetSystemMetrics(SM_CYFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                    ncp->rgrc[0].left   += fx;
                    ncp->rgrc[0].top    += fy;
                    ncp->rgrc[0].right  -= fx;
                    ncp->rgrc[0].bottom -= fy;
                }
                return 0;
            }
            return 0;
        }

        case WM_NCHITTEST: {
            POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            RECT wr;
            GetWindowRect(hwnd, &wr);
            int x = pt.x - wr.left;
            int y = pt.y - wr.top;
            int w = wr.right - wr.left;
            int h = wr.bottom - wr.top;

            float scale = get_dpi_scale(hwnd);
            int border = (int)(6.0f * scale);
            if (border < 5) border = 5;

            // Resize borders when not maximized
            if (!IsZoomed(hwnd)) {
                bool left   = x < border;
                bool right  = x >= w - border;
                bool top    = y < border;
                bool bottom = y >= h - border;
                if (top && left)     return HTTOPLEFT;
                if (top && right)    return HTTOPRIGHT;
                if (bottom && left)  return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left)            return HTLEFT;
                if (right)           return HTRIGHT;
                if (top)             return HTTOP;
                if (bottom)          return HTBOTTOM;
            }

            // Native OS drag / double-click-maximize on empty top bar areas
            int top_h = (int)(50.0f * scale);
            if (y >= 0 && y < top_h) {
                float lx = (float)x / scale;
                float lw = (float)w / scale;
                if (InterlockedCompareExchange(&g_is_ambient, 0, 0) != 0) {
                    // Ambient Now Playing header: right ~240pt has search/account/close + min/max/close
                    if (lx < lw - 245.0f) {
                        return HTCAPTION;
                    }
                } else {
                    // Main top bar:
                    //   Left 0..92pt: Back/Forward buttons
                    //   Center search bar: width clamp(lw * 0.36, 260, 460)
                    //   Right ~340pt: Account + Queue + Settings + Min/Max/Close
                    float sw = lw * 0.36f;
                    if (sw < 260.0f) sw = 260.0f;
                    if (sw > 460.0f) sw = 460.0f;
                    float search_l = (lw - sw) * 0.5f - 10.0f;
                    float search_r = (lw + sw) * 0.5f + 10.0f;
                    float right_controls_l = lw - 350.0f;
                    bool in_left_gap  = (lx > 92.0f && lx < search_l);
                    bool in_right_gap = (lx > search_r && lx < right_controls_l);
                    if (in_left_gap || in_right_gap) {
                        return HTCAPTION;
                    }
                }
            }
            return HTCLIENT;
        }

        case WM_NCACTIVATE: {
            // Avoid Win32 painting a white/gray legacy titlebar frame on focus change
            return TRUE;
        }

        case WM_XBUTTONDOWN: {
            WORD xbtn = GET_XBUTTON_WPARAM(wParam);
            if (xbtn == XBUTTON1) {
                InterlockedIncrement(&g_nav_back_pending);
                return TRUE;
            } else if (xbtn == XBUTTON2) {
                InterlockedIncrement(&g_nav_fwd_pending);
                return TRUE;
            }
            break;
        }

        case WM_APPCOMMAND: {
            UINT cmd = GET_APPCOMMAND_LPARAM(lParam);
            if (cmd == APPCOMMAND_BROWSER_BACKWARD) {
                InterlockedIncrement(&g_nav_back_pending);
                return TRUE;
            } else if (cmd == APPCOMMAND_BROWSER_FORWARD) {
                InterlockedIncrement(&g_nav_fwd_pending);
                return TRUE;
            }
            break;
        }

        default:
            break;
    }
    if (g_orig_proc) {
        return CallWindowProcW(g_orig_proc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static BOOL CALLBACK find_main_hwnd_cb(HWND hwnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    RECT rc;
    GetWindowRect(hwnd, &rc);
    if ((rc.right - rc.left) < 200 || (rc.bottom - rc.top) < 200) return TRUE;
    *(HWND *)lParam = hwnd;
    return FALSE;
}

int32_t it_win_apply_frameless(void) {
    if (InterlockedCompareExchange(&g_applied, 0, 0) != 0) return 1;

    HWND found = NULL;
    EnumWindows(find_main_hwnd_cb, (LPARAM)&found);
    if (!found) return 0;

    g_hwnd = found;
    g_orig_proc = (WNDPROC)SetWindowLongPtrW(found, GWLP_WNDPROC, (LONG_PTR)frameless_wnd_proc);

    // Ensure resizable/snappable styles stay intact while WM_NCCALCSIZE removes the titlebar
    LONG_PTR style = GetWindowLongPtrW(found, GWL_STYLE);
    style |= (WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
    SetWindowLongPtrW(found, GWL_STYLE, style);

    // Windows 11 dark mode + crisp rounded corners + 1px DWM shadow margin
    BOOL dark = TRUE;
    DwmSetWindowAttribute(found, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(found, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    MARGINS m = { 0, 0, 1, 0 };
    DwmExtendFrameIntoClientArea(found, &m);

    // Trigger WM_NCCALCSIZE immediately so the gray titlebar vanishes cleanly
    SetWindowPos(
        found, NULL, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
    );

    InterlockedExchange(&g_applied, 1);
    return 1;
}

void it_win_set_ambient(int32_t is_ambient) {
    InterlockedExchange(&g_is_ambient, is_ambient ? 1 : 0);
}

void it_win_minimize(void) {
    if (g_hwnd && IsWindow(g_hwnd)) {
        ShowWindow(g_hwnd, SW_MINIMIZE);
    }
}

void it_win_toggle_maximize(void) {
    if (g_hwnd && IsWindow(g_hwnd)) {
        ShowWindow(g_hwnd, IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    }
}

int32_t it_win_is_maximized(void) {
    if (g_hwnd && IsWindow(g_hwnd)) {
        return IsZoomed(g_hwnd) ? 1 : 0;
    }
    return 0;
}

void it_win_close(void) {
    if (g_hwnd && IsWindow(g_hwnd)) {
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }
}

int32_t it_win_poll_nav(void) {
    if (InterlockedCompareExchange(&g_nav_back_pending, 0, 0) > 0) {
        InterlockedDecrement(&g_nav_back_pending);
        return -1;
    }
    if (InterlockedCompareExchange(&g_nav_fwd_pending, 0, 0) > 0) {
        InterlockedDecrement(&g_nav_fwd_pending);
        return 1;
    }
    return 0;
}
